#include "core/ReplayBuffer.hpp"

#include <algorithm>

namespace zephyrcap {

ReplayBuffer::ReplayBuffer(uint32_t bufferSeconds, size_t maxBytes) {
    configure(bufferSeconds, maxBytes);
}

void ReplayBuffer::configure(uint32_t bufferSeconds, size_t maxBytes) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_targetSeconds = std::clamp(bufferSeconds, 15u, 1200u);
    m_targetDuration100ns = static_cast<int64_t>(m_targetSeconds) * 10000000LL;
    m_keepDuration100ns = static_cast<int64_t>(m_targetSeconds + 5u) * 10000000LL;
    m_maxBytes = std::max<size_t>(maxBytes, 64ull * 1024 * 1024);
    evictLocked();
}

void ReplayBuffer::setVideoFormat(VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrateBps) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_codec = codec;
    m_width = width;
    m_height = height;
    m_fps = fps;
    m_videoBitrateBps = bitrateBps;
}

void ReplayBuffer::setVideoSequenceHeader(std::vector<uint8_t> seqHeader) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_videoSeqHeader = std::move(seqHeader);
}

void ReplayBuffer::setAudioTrackFormat(uint32_t trackIndex, std::string name,
                                       uint32_t sampleRate, uint32_t channels, uint32_t bitrateBps,
                                       std::vector<uint8_t> aacUserData) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (trackIndex >= m_audioTracks.size()) {
        m_audioTracks.resize(static_cast<size_t>(trackIndex) + 1);
    }
    auto& t = m_audioTracks[trackIndex];
    t.name = std::move(name);
    t.sampleRate = sampleRate;
    t.channels = channels;
    t.bitrateBps = bitrateBps;
    t.aacUserData = std::move(aacUserData);
}

void ReplayBuffer::pushVideo(EncodedPacket pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_currentBytes += pkt.byteSize();
    m_video.push_back(std::move(pkt));
    evictLocked();
}

void ReplayBuffer::pushAudio(uint32_t trackIndex, EncodedPacket pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (trackIndex >= m_audioTracks.size()) {
        m_audioTracks.resize(static_cast<size_t>(trackIndex) + 1);
    }
    m_currentBytes += pkt.byteSize();
    m_audioTracks[trackIndex].packets.push_back(std::move(pkt));
    evictLocked();
}

void ReplayBuffer::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_video.clear();
    m_audioTracks.clear();
    m_currentBytes = 0;
}

void ReplayBuffer::evictLocked() {
    if (m_video.empty()) {
        for (auto& track : m_audioTracks) {
            while (track.packets.size() > 1 &&
                   (track.packets.back().pts100ns - track.packets.front().pts100ns > m_keepDuration100ns ||
                    m_currentBytes > m_maxBytes)) {
                m_currentBytes -= track.packets.front().byteSize();
                track.packets.pop_front();
            }
        }
        return;
    }

    const int64_t latestVideoPts = m_video.back().pts100ns;
    const int64_t minAllowedPts = latestVideoPts - m_keepDuration100ns;

    while (m_video.size() > 1 &&
           (m_video.front().pts100ns < minAllowedPts || m_currentBytes > m_maxBytes)) {
        size_t nextIdr = 0;
        for (size_t i = 1; i < m_video.size(); ++i) {
            if (m_video[i].isKeyFrame) {
                nextIdr = i;
                break;
            }
        }

        if (nextIdr == 0) {
            if (m_currentBytes > m_maxBytes) {
                m_currentBytes -= m_video.front().byteSize();
                m_video.pop_front();
                continue;
            }
            break;
        }

        bool overRam = m_currentBytes > m_maxBytes;
        bool nextIdrStillCoversTarget = (latestVideoPts - m_video[nextIdr].pts100ns) >= m_targetDuration100ns;
        if (overRam || nextIdrStillCoversTarget) {
            for (size_t i = 0; i < nextIdr; ++i) {
                m_currentBytes -= m_video.front().byteSize();
                m_video.pop_front();
            }
        } else {
            break;
        }
    }

    if (!m_video.empty()) {
        int64_t oldestVideoPts = m_video.front().pts100ns;
        for (auto& track : m_audioTracks) {
            while (!track.packets.empty() && track.packets.front().pts100ns < oldestVideoPts) {
                m_currentBytes -= track.packets.front().byteSize();
                track.packets.pop_front();
            }
        }
    }
}

ReplaySnapshot ReplayBuffer::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    ReplaySnapshot snap{};
    snap.videoSequenceHeader = m_videoSeqHeader;
    snap.videoCodec = m_codec;
    snap.videoWidth = m_width;
    snap.videoHeight = m_height;
    snap.videoFps = m_fps;
    snap.videoBitrateBps = m_videoBitrateBps;

    if (m_video.empty()) return snap;

    const int64_t latestPts = m_video.back().pts100ns;
    const int64_t desiredStartPts = latestPts - m_targetDuration100ns;

    size_t startIdx = m_video.size();
    size_t earliestIdr = m_video.size();
    for (size_t i = 0; i < m_video.size(); ++i) {
        if (m_video[i].isKeyFrame) {
            if (earliestIdr == m_video.size()) {
                earliestIdr = i;
            }
            if (m_video[i].pts100ns <= desiredStartPts) {
                startIdx = i;
            }
        }
    }

    if (startIdx == m_video.size()) {
        startIdx = earliestIdr;
    }
    if (startIdx == m_video.size()) {
        return snap;
    }

    snap.basePts100ns = m_video[startIdx].pts100ns;
    snap.videoPackets.reserve(m_video.size() - startIdx);
    size_t totalBytes = 0;
    for (size_t i = startIdx; i < m_video.size(); ++i) {
        totalBytes += m_video[i].byteSize();
        snap.videoPackets.push_back(m_video[i]); // Zero-copy shared_ptr refcount bump!
    }

    snap.audioTracks.reserve(m_audioTracks.size());
    for (const auto& track : m_audioTracks) {
        AudioTrackSnapshot ts{};
        ts.name = track.name;
        ts.aacUserData = track.aacUserData;
        ts.sampleRate = track.sampleRate;
        ts.channels = track.channels;
        ts.bitrateBps = track.bitrateBps;
        ts.packets.reserve(track.packets.size());
        for (const auto& ap : track.packets) {
            if (ap.pts100ns >= snap.basePts100ns) {
                totalBytes += ap.byteSize();
                ts.packets.push_back(ap);
            }
        }
        if (!ts.packets.empty()) {
            snap.audioTracks.push_back(std::move(ts));
        }
    }

    snap.estimatedPayloadBytes = totalBytes;
    return snap;
}

ReplayBufferStats ReplayBuffer::stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    ReplayBufferStats s{};
    s.videoPacketCount = m_video.size();
    s.audioTrackCount = m_audioTracks.size();
    for (const auto& track : m_audioTracks) {
        s.audioPacketCount += track.packets.size();
    }
    s.totalBytes = m_currentBytes;
    s.maxBytes = m_maxBytes;
    s.targetSeconds = m_targetSeconds;
    if (m_video.size() >= 2) {
        int64_t span = m_video.back().pts100ns - m_video.front().pts100ns;
        s.bufferedSeconds = span > 0 ? static_cast<double>(span) / 10000000.0 : 0.0;
    }
    return s;
}

} // namespace zephyrcap
