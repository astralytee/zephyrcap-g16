#include "encode/Mp4Muxer.hpp"
#include "core/Logger.hpp"

#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

GUID codecToMfSubtype(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return MFVideoFormat_HEVC;
        case VideoCodec::H264: return MFVideoFormat_H264;
        case VideoCodec::AV1:  return MFVideoFormat_AV1;
    }
    return MFVideoFormat_HEVC;
}

bool configureVideoMediaType(IMFMediaType* mt, VideoCodec codec, uint32_t width, uint32_t height,
                             uint32_t fps, uint32_t bitrateBps, const std::vector<uint8_t>& seqHeader) {
    if (!mt) return false;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, codecToMfSubtype(codec));
    mt->SetUINT32(MF_MT_AVG_BITRATE, bitrateBps);
    mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, std::max(1u, fps), 1);
    MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (!seqHeader.empty()) {
        mt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqHeader.data(), static_cast<UINT32>(seqHeader.size()));
    }
    return true;
}

bool configureAudioMediaType(IMFMediaType* mt, uint32_t sampleRate, uint32_t channels,
                             uint32_t bitrateBps, const std::vector<uint8_t>& aacUserData) {
    if (!mt) return false;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
    mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    mt->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bitrateBps / 8u);
    mt->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    mt->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    if (!aacUserData.empty()) {
        mt->SetBlob(MF_MT_USER_DATA, aacUserData.data(), static_cast<UINT32>(aacUserData.size()));
    }
    return true;
}

bool writePacketToSink(IMFSinkWriter* writer, DWORD streamIdx, const EncodedPacket& pkt,
                       int64_t rebasedPts, int64_t dur, bool isVideo) {
    if (!writer || !pkt.data || pkt.data->empty()) return true;

    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buf;
    const DWORD len = static_cast<DWORD>(pkt.data->size());
    if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(len, &buf))) return false;

    BYTE* dst = nullptr;
    if (FAILED(buf->Lock(&dst, nullptr, nullptr)) || !dst) return false;
    std::memcpy(dst, pkt.data->data(), len);
    buf->Unlock();
    buf->SetCurrentLength(len);

    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(rebasedPts);
    sample->SetSampleDuration(dur);
    if (isVideo && pkt.isKeyFrame) {
        sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    }
    return SUCCEEDED(writer->WriteSample(streamIdx, sample.Get()));
}

} // namespace

double Mp4Muxer::queryFreeDiskGB(const std::filesystem::path& dir) {
    std::filesystem::path checkDir = dir;
    std::error_code ec;
    while (!checkDir.empty() && !std::filesystem::exists(checkDir, ec)) {
        auto parent = checkDir.parent_path();
        if (parent == checkDir) break;
        checkDir = parent;
    }
    ULARGE_INTEGER avail{};
    if (!GetDiskFreeSpaceExW(checkDir.empty() ? L"C:\\" : checkDir.c_str(), &avail, nullptr, nullptr)) {
        return -1.0;
    }
    return static_cast<double>(avail.QuadPart) / (1024.0 * 1024.0 * 1024.0);
}

bool Mp4Muxer::writeSnapshotToMp4(const ReplaySnapshot& snap,
                                  const std::filesystem::path& outputPath,
                                  uint32_t minFreeDiskGB,
                                  std::string* outError) {
    auto fail = [&](const std::string& err) {
        if (outError) *outError = err;
        Logger::error("Mp4Muxer: " + err);
        return false;
    };

    if (snap.videoPackets.empty()) {
        return fail("Replay buffer has no video keyframes yet.");
    }

    std::error_code ec;
    if (outputPath.has_parent_path()) {
        std::filesystem::create_directories(outputPath.parent_path(), ec);
    }

    // Disk-space preflight guard (important on 1 TB laptop SSDs when saving 20-min high-bitrate clips)
    double freeGB = queryFreeDiskGB(outputPath.parent_path());
    double neededGB = (static_cast<double>(snap.estimatedPayloadBytes) * 1.05) / (1024.0 * 1024.0 * 1024.0);
    if (freeGB >= 0.0 && freeGB < neededGB + static_cast<double>(minFreeDiskGB)) {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "Low disk space: %.2f GB free, need %.2f GB + %u GB safety margin.",
                      freeGB, neededGB, minFreeDiskGB);
        return fail(buf);
    }

    std::filesystem::path tmpPath = outputPath;
    tmpPath += L".tmp.mp4";
    std::filesystem::remove(tmpPath, ec);

    ComPtr<IMFAttributes> sinkAttrs;
    MFCreateAttributes(&sinkAttrs, 2);
    if (sinkAttrs) {
        sinkAttrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        sinkAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
    }

    ComPtr<IMFSinkWriter> writer;
    HRESULT hr = MFCreateSinkWriterFromURL(tmpPath.c_str(), nullptr, sinkAttrs.Get(), &writer);
    if (FAILED(hr) || !writer) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "MFCreateSinkWriterFromURL failed: 0x%08X", static_cast<unsigned>(hr));
        return fail(buf);
    }

    ComPtr<IMFMediaType> videoType;
    MFCreateMediaType(&videoType);
    configureVideoMediaType(videoType.Get(), snap.videoCodec, snap.videoWidth, snap.videoHeight,
                            snap.videoFps, snap.videoBitrateBps, snap.videoSequenceHeader);

    DWORD videoStreamIdx = 0;
    hr = writer->AddStream(videoType.Get(), &videoStreamIdx);
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "SinkWriter AddStream(%s) failed: 0x%08X",
                      codecToString(snap.videoCodec).c_str(), static_cast<unsigned>(hr));
        std::filesystem::remove(tmpPath, ec);
        return fail(buf);
    }

    hr = writer->SetInputMediaType(videoStreamIdx, videoType.Get(), nullptr);
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "SinkWriter SetInputMediaType(video) failed: 0x%08X", static_cast<unsigned>(hr));
        std::filesystem::remove(tmpPath, ec);
        return fail(buf);
    }

    DWORD audioStreamIdx = 0;
    bool hasPrimaryAudio = !snap.audioTracks.empty() && !snap.audioTracks[0].packets.empty();
    if (hasPrimaryAudio) {
        const auto& t0 = snap.audioTracks[0];
        ComPtr<IMFMediaType> audioType;
        MFCreateMediaType(&audioType);
        configureAudioMediaType(audioType.Get(), t0.sampleRate, t0.channels, t0.bitrateBps, t0.aacUserData);
        if (FAILED(writer->AddStream(audioType.Get(), &audioStreamIdx)) ||
            FAILED(writer->SetInputMediaType(audioStreamIdx, audioType.Get(), nullptr))) {
            hasPrimaryAudio = false;
            Logger::warn("Mp4Muxer: Primary AAC stream rejected by SinkWriter; saving video-only MP4.");
        }
    }

    hr = writer->BeginWriting();
    if (FAILED(hr)) {
        std::filesystem::remove(tmpPath, ec);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "SinkWriter BeginWriting failed: 0x%08X", static_cast<unsigned>(hr));
        return fail(buf);
    }

    size_t vi = 0;
    size_t ai = 0;
    int64_t lastVideoPts = -1;
    int64_t lastAudioPts = -1;
    const int64_t defaultVideoDur = 10000000LL / std::max(1u, snap.videoFps);
    const uint32_t primarySampleRate = hasPrimaryAudio ? snap.audioTracks[0].sampleRate : 48000u;
    const int64_t defaultAudioDur = 1024LL * 10000000LL / std::max(1u, primarySampleRate);
    const auto* primaryAudioPkts = hasPrimaryAudio ? &snap.audioTracks[0].packets : nullptr;

    while (vi < snap.videoPackets.size() || (primaryAudioPkts && ai < primaryAudioPkts->size())) {
        bool pickVideo = false;
        if (!primaryAudioPkts || ai >= primaryAudioPkts->size()) {
            pickVideo = true;
        } else if (vi >= snap.videoPackets.size()) {
            pickVideo = false;
        } else {
            pickVideo = (snap.videoPackets[vi].pts100ns <= (*primaryAudioPkts)[ai].pts100ns);
        }

        if (pickVideo) {
            const auto& vp = snap.videoPackets[vi++];
            int64_t pts = std::max<int64_t>(0, vp.pts100ns - snap.basePts100ns);
            if (pts <= lastVideoPts) pts = lastVideoPts + 1;
            lastVideoPts = pts;
            int64_t dur = vp.duration100ns > 0 ? vp.duration100ns : defaultVideoDur;
            if (!writePacketToSink(writer.Get(), videoStreamIdx, vp, pts, dur, true)) {
                std::filesystem::remove(tmpPath, ec);
                return fail("WriteSample(video) failed.");
            }
        } else {
            const auto& ap = (*primaryAudioPkts)[ai++];
            int64_t pts = std::max<int64_t>(0, ap.pts100ns - snap.basePts100ns);
            if (pts <= lastAudioPts) pts = lastAudioPts + 1;
            lastAudioPts = pts;
            int64_t dur = ap.duration100ns > 0 ? ap.duration100ns : defaultAudioDur;
            if (!writePacketToSink(writer.Get(), audioStreamIdx, ap, pts, dur, false)) {
                std::filesystem::remove(tmpPath, ec);
                return fail("WriteSample(audio) failed.");
            }
        }
    }

    hr = writer->Finalize();
    writer.Reset();
    if (FAILED(hr)) {
        std::filesystem::remove(tmpPath, ec);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "SinkWriter Finalize failed: 0x%08X", static_cast<unsigned>(hr));
        return fail(buf);
    }

    // Append Track 2..N (and set clean hdlr track names + alternate_group=0) via ISO-BMFF post-pass
    if (hasPrimaryAudio && (snap.audioTracks.size() >= 2 || !snap.audioTracks[0].name.empty())) {
        std::vector<ExtraAudioTrackInput> extras;
        for (size_t ti = 1; ti < snap.audioTracks.size(); ++ti) {
            const auto& t = snap.audioTracks[ti];
            if (t.packets.empty()) continue;
            ExtraAudioTrackInput inp{};
            inp.name = t.name;
            inp.sampleRate = t.sampleRate;
            inp.channels = t.channels;
            inp.bitrateBps = t.bitrateBps;
            inp.aacUserData = t.aacUserData;
            inp.packets = &t.packets;
            inp.basePts100ns = snap.basePts100ns;
            extras.push_back(std::move(inp));
        }

        std::string appendErr;
        if (!Mp4TrackAppender::appendAudioTracksToMp4(tmpPath, snap.audioTracks[0].name, extras, &appendErr)) {
            std::filesystem::remove(tmpPath, ec);
            return fail("Multi-track audio append failed: " + appendErr);
        }
    }

    if (!MoveFileExW(tmpPath.c_str(), outputPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmpPath, ec);
        return fail("Failed to move finalized MP4 into place.");
    }

    std::ostringstream oss;
    oss << "Saved MP4 (" << codecToString(snap.videoCodec) << " "
        << snap.videoWidth << "x" << snap.videoHeight << "@" << snap.videoFps << "fps, "
        << snap.videoPackets.size() << " video, "
        << (hasPrimaryAudio ? snap.audioTracks.size() : 0) << " audio tracks";
    if (hasPrimaryAudio) {
        oss << " [";
        for (size_t i = 0; i < snap.audioTracks.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << snap.audioTracks[i].name << ": " << snap.audioTracks[i].packets.size();
        }
        oss << "]";
    }
    oss << ")";
    Logger::info(oss.str());
    return true;
}

Mp4VerifyResult Mp4Muxer::verifyMp4File(const std::filesystem::path& mp4Path) {
    Mp4VerifyResult res{};

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(mp4Path.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        res.errorMessage = "MFCreateSourceReaderFromURL failed";
        return res;
    }

    DWORD firstVideoStream = static_cast<DWORD>(-1);
    std::vector<DWORD> audioStreamIndices;

    for (DWORD sIdx = 0; sIdx < 16; ++sIdx) {
        ComPtr<IMFMediaType> nativeMt;
        hr = reader->GetNativeMediaType(sIdx, 0, &nativeMt);
        if (hr == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(hr) || !nativeMt) continue;

        GUID major{};
        if (FAILED(nativeMt->GetGUID(MF_MT_MAJOR_TYPE, &major))) continue;

        if (major == MFMediaType_Video && firstVideoStream == static_cast<DWORD>(-1)) {
            firstVideoStream = sIdx;
            MFGetAttributeSize(nativeMt.Get(), MF_MT_FRAME_SIZE, &res.width, &res.height);
            MFGetAttributeRatio(nativeMt.Get(), MF_MT_FRAME_RATE, &res.fpsNum, &res.fpsDen);
        } else if (major == MFMediaType_Audio) {
            audioStreamIndices.push_back(sIdx);
        }
    }

    if (firstVideoStream == static_cast<DWORD>(-1)) {
        res.errorMessage = "No video stream found in MP4";
        return res;
    }

    res.audioStreamCount = static_cast<uint32_t>(audioStreamIndices.size());
    res.hasAudioStream = (res.audioStreamCount > 0);

    // Select video stream and decode up to 300 frames
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(firstVideoStream, TRUE);

    ComPtr<IMFMediaType> decType;
    if (SUCCEEDED(MFCreateMediaType(&decType))) {
        decType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        decType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        reader->SetCurrentMediaType(firstVideoStream, nullptr, decType.Get());
    }

    for (uint32_t i = 0; i < 300; ++i) {
        DWORD streamIdx = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(firstVideoStream, 0, &streamIdx, &flags, &ts, &sample);
        if (FAILED(hr)) {
            res.errorMessage = "ReadSample failed while decoding video";
            return res;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (sample) {
            ++res.decodedVideoFrames;
        }
    }

    // Verify EVERY audio stream can be demuxed & decoded to PCM by Media Foundation
    for (DWORD aIdx : audioStreamIndices) {
        ComPtr<IMFSourceReader> audioReader;
        if (FAILED(MFCreateSourceReaderFromURL(mp4Path.c_str(), nullptr, &audioReader)) || !audioReader) {
            res.decodedAudioSamplesPerTrack.push_back(0);
            continue;
        }
        audioReader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        audioReader->SetStreamSelection(aIdx, TRUE);

        ComPtr<IMFMediaType> pcmType;
        if (SUCCEEDED(MFCreateMediaType(&pcmType))) {
            pcmType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            pcmType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            audioReader->SetCurrentMediaType(aIdx, nullptr, pcmType.Get());
        }

        uint32_t decoded = 0;
        for (uint32_t i = 0; i < 64; ++i) {
            DWORD sOut = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> sample;
            hr = audioReader->ReadSample(aIdx, 0, &sOut, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (sample) ++decoded;
        }
        res.decodedAudioSamplesPerTrack.push_back(decoded);
    }

    res.valid = (res.width > 0 && res.height > 0 && res.decodedVideoFrames > 0);
    if (!res.valid && res.errorMessage.empty()) {
        res.errorMessage = "MP4 decoded 0 video frames";
    }
    return res;
}

ManualMp4Recorder::~ManualMp4Recorder() {
    stop();
}

void ManualMp4Recorder::cleanupSidecars() {
    std::error_code ec;
    for (auto& es : m_extraAudioStreams) {
        if (es.file.is_open()) es.file.close();
        if (!es.sidecarPath.empty()) {
            std::filesystem::remove(es.sidecarPath, ec);
        }
    }
    m_extraAudioStreams.clear();
}

bool ManualMp4Recorder::start(const std::filesystem::path& outputPath,
                              VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t videoBitrateBps,
                              const std::vector<uint8_t>& videoSeqHeader,
                              const std::vector<ManualAudioTrackConfig>& audioTracks,
                              uint32_t minFreeDiskGB,
                              std::string* outError) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_active) return false;

    std::error_code ec;
    if (outputPath.has_parent_path()) {
        std::filesystem::create_directories(outputPath.parent_path(), ec);
    }

    double freeGB = Mp4Muxer::queryFreeDiskGB(outputPath.parent_path());
    if (freeGB >= 0.0 && freeGB < static_cast<double>(minFreeDiskGB)) {
        if (outError) *outError = "Insufficient free disk space to start manual recording.";
        return false;
    }

    m_finalPath = outputPath;
    m_tmpPath = outputPath;
    m_tmpPath += L".rec.mp4";
    std::filesystem::remove(m_tmpPath, ec);
    cleanupSidecars();

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 2);
    if (attrs) {
        attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
    }

    if (FAILED(MFCreateSinkWriterFromURL(m_tmpPath.c_str(), nullptr, attrs.Get(), &m_writer)) || !m_writer) {
        if (outError) *outError = "Failed to create SinkWriter for manual recording.";
        return false;
    }

    ComPtr<IMFMediaType> vt;
    MFCreateMediaType(&vt);
    configureVideoMediaType(vt.Get(), codec, width, height, fps, videoBitrateBps, videoSeqHeader);
    if (FAILED(m_writer->AddStream(vt.Get(), &m_videoStreamIdx)) ||
        FAILED(m_writer->SetInputMediaType(m_videoStreamIdx, vt.Get(), nullptr))) {
        m_writer.Reset();
        if (outError) *outError = "Manual recording video stream setup failed.";
        return false;
    }

    m_hasPrimaryAudio = !audioTracks.empty();
    m_primaryAudioName = m_hasPrimaryAudio ? audioTracks[0].name : std::string();
    if (m_hasPrimaryAudio) {
        const auto& t0 = audioTracks[0];
        ComPtr<IMFMediaType> at;
        MFCreateMediaType(&at);
        configureAudioMediaType(at.Get(), t0.sampleRate, t0.channels, t0.bitrateBps, t0.aacUserData);
        if (FAILED(m_writer->AddStream(at.Get(), &m_audioStreamIdx)) ||
            FAILED(m_writer->SetInputMediaType(m_audioStreamIdx, at.Get(), nullptr))) {
            m_hasPrimaryAudio = false;
        }
    }

    // Open streaming temp sidecar files for Track 2..N
    if (m_hasPrimaryAudio && audioTracks.size() >= 2) {
        for (size_t i = 1; i < audioTracks.size(); ++i) {
            ExtraAudioStream es{};
            es.cfg = audioTracks[i];
            es.sidecarPath = m_tmpPath;
            es.sidecarPath += L".t" + std::to_wstring(i) + L".aac";
            es.file.open(es.sidecarPath, std::ios::binary | std::ios::trunc);
            if (es.file.is_open()) {
                m_extraAudioStreams.push_back(std::move(es));
            }
        }
    }

    if (FAILED(m_writer->BeginWriting())) {
        m_writer.Reset();
        cleanupSidecars();
        if (outError) *outError = "Manual recording BeginWriting failed.";
        return false;
    }

    m_sawKeyFrame = false;
    m_basePts100ns = -1;
    m_lastVideoPts = -1;
    m_lastPrimaryAudioPts = -1;
    m_active = true;
    return true;
}

void ManualMp4Recorder::pushVideo(const EncodedPacket& pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active || !m_writer) return;
    if (!m_sawKeyFrame) {
        if (!pkt.isKeyFrame) return;
        m_sawKeyFrame = true;
        m_basePts100ns = pkt.pts100ns;
    }
    int64_t pts = std::max<int64_t>(0, pkt.pts100ns - m_basePts100ns);
    if (pts <= m_lastVideoPts) pts = m_lastVideoPts + 1;
    m_lastVideoPts = pts;
    writePacketToSink(m_writer.Get(), m_videoStreamIdx, pkt, pts, pkt.duration100ns, true);
}

void ManualMp4Recorder::pushAudio(size_t trackIndex, const EncodedPacket& pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active || !m_writer || !m_hasPrimaryAudio || !m_sawKeyFrame) return;
    if (!pkt.data || pkt.data->empty()) return;
    if (pkt.pts100ns < m_basePts100ns) return;

    if (trackIndex == 0) {
        int64_t pts = std::max<int64_t>(0, pkt.pts100ns - m_basePts100ns);
        if (pts <= m_lastPrimaryAudioPts) pts = m_lastPrimaryAudioPts + 1;
        m_lastPrimaryAudioPts = pts;
        writePacketToSink(m_writer.Get(), m_audioStreamIdx, pkt, pts, pkt.duration100ns, false);
        return;
    }

    size_t extraIdx = trackIndex - 1;
    if (extraIdx >= m_extraAudioStreams.size()) return;
    auto& es = m_extraAudioStreams[extraIdx];
    if (!es.file.is_open()) return;

    int64_t pts = std::max<int64_t>(0, pkt.pts100ns - m_basePts100ns);
    if (pts <= es.lastPts) pts = es.lastPts + 1;
    es.lastPts = pts;

    es.file.write(reinterpret_cast<const char*>(pkt.data->data()), static_cast<std::streamsize>(pkt.data->size()));
    es.samples.push_back({ static_cast<uint32_t>(pkt.data->size()), pts, pkt.duration100ns });
}

bool ManualMp4Recorder::stop(std::string* outError) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) return false;
    m_active = false;

    HRESULT hr = m_writer ? m_writer->Finalize() : E_FAIL;
    m_writer.Reset();

    for (auto& es : m_extraAudioStreams) {
        if (es.file.is_open()) {
            es.file.flush();
            es.file.close();
        }
    }

    std::error_code ec;
    if (FAILED(hr) || !m_sawKeyFrame) {
        cleanupSidecars();
        std::filesystem::remove(m_tmpPath, ec);
        if (outError) *outError = "Manual recording finalize failed.";
        return false;
    }

    if (m_hasPrimaryAudio && (!m_extraAudioStreams.empty() || !m_primaryAudioName.empty())) {
        std::vector<ExtraAudioTrackInput> extras;
        for (const auto& es : m_extraAudioStreams) {
            if (es.samples.empty()) continue;
            ExtraAudioTrackInput inp{};
            inp.name = es.cfg.name;
            inp.sampleRate = es.cfg.sampleRate;
            inp.channels = es.cfg.channels;
            inp.bitrateBps = es.cfg.bitrateBps;
            inp.aacUserData = es.cfg.aacUserData;
            inp.rawDataPath = es.sidecarPath;
            inp.samples = es.samples;
            extras.push_back(std::move(inp));
        }

        std::string appendErr;
        if (!Mp4TrackAppender::appendAudioTracksToMp4(m_tmpPath, m_primaryAudioName, extras, &appendErr)) {
            cleanupSidecars();
            std::filesystem::remove(m_tmpPath, ec);
            if (outError) *outError = "Manual recording multi-track append failed: " + appendErr;
            return false;
        }
    }

    cleanupSidecars();

    if (!MoveFileExW(m_tmpPath.c_str(), m_finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(m_tmpPath, ec);
        if (outError) *outError = "Failed to rename manual recording MP4.";
        return false;
    }
    return true;
}

} // namespace zephyrcap
