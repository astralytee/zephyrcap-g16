#include "encode/Mp4Muxer.hpp"
#include "core/Logger.hpp"

#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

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
    bool hasAudio = !snap.audioPackets.empty();
    if (hasAudio) {
        ComPtr<IMFMediaType> audioType;
        MFCreateMediaType(&audioType);
        configureAudioMediaType(audioType.Get(), snap.audioSampleRate, snap.audioChannels,
                                snap.audioBitrateBps, snap.aacUserData);
        if (FAILED(writer->AddStream(audioType.Get(), &audioStreamIdx)) ||
            FAILED(writer->SetInputMediaType(audioStreamIdx, audioType.Get(), nullptr))) {
            hasAudio = false;
            Logger::warn("Mp4Muxer: AAC stream rejected by SinkWriter; saving video-only MP4.");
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
    const int64_t defaultAudioDur = 1024LL * 10000000LL / std::max(1u, snap.audioSampleRate);

    while (vi < snap.videoPackets.size() || (hasAudio && ai < snap.audioPackets.size())) {
        bool pickVideo = false;
        if (!hasAudio || ai >= snap.audioPackets.size()) {
            pickVideo = true;
        } else if (vi >= snap.videoPackets.size()) {
            pickVideo = false;
        } else {
            pickVideo = (snap.videoPackets[vi].pts100ns <= snap.audioPackets[ai].pts100ns);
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
            const auto& ap = snap.audioPackets[ai++];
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

    if (!MoveFileExW(tmpPath.c_str(), outputPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmpPath, ec);
        return fail("Failed to move finalized MP4 into place.");
    }

    char msg[256];
    std::snprintf(msg, sizeof(msg), "Saved MP4 (%s %ux%u@%ufps, %zu video, %zu audio packets)",
                  codecToString(snap.videoCodec).c_str(), snap.videoWidth, snap.videoHeight, snap.videoFps,
                  snap.videoPackets.size(), hasAudio ? snap.audioPackets.size() : 0);
    Logger::info(msg);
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

    constexpr DWORD kFirstVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    constexpr DWORD kFirstAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

    ComPtr<IMFMediaType> nativeVid;
    if (FAILED(reader->GetNativeMediaType(kFirstVideo, 0, &nativeVid)) || !nativeVid) {
        res.errorMessage = "No video stream found in MP4";
        return res;
    }

    MFGetAttributeSize(nativeVid.Get(), MF_MT_FRAME_SIZE, &res.width, &res.height);
    MFGetAttributeRatio(nativeVid.Get(), MF_MT_FRAME_RATE, &res.fpsNum, &res.fpsDen);

    ComPtr<IMFMediaType> nativeAud;
    res.hasAudioStream = SUCCEEDED(reader->GetNativeMediaType(kFirstAudio, 0, &nativeAud)) && nativeAud != nullptr;

    ComPtr<IMFMediaType> decType;
    if (SUCCEEDED(MFCreateMediaType(&decType))) {
        decType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        decType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        reader->SetCurrentMediaType(kFirstVideo, nullptr, decType.Get());
    }

    for (uint32_t i = 0; i < 300; ++i) {
        DWORD streamIdx = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(kFirstVideo, 0, &streamIdx, &flags, &ts, &sample);
        if (FAILED(hr)) {
            res.errorMessage = "ReadSample failed while decoding MP4";
            return res;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (sample) {
            ++res.decodedVideoFrames;
        }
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

bool ManualMp4Recorder::start(const std::filesystem::path& outputPath,
                              VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t videoBitrateBps,
                              const std::vector<uint8_t>& videoSeqHeader,
                              bool hasAudio, uint32_t audioSampleRate, uint32_t audioBitrateBps,
                              const std::vector<uint8_t>& aacUserData,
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

    m_hasAudio = hasAudio;
    if (m_hasAudio) {
        ComPtr<IMFMediaType> at;
        MFCreateMediaType(&at);
        configureAudioMediaType(at.Get(), audioSampleRate, 2, audioBitrateBps, aacUserData);
        if (FAILED(m_writer->AddStream(at.Get(), &m_audioStreamIdx)) ||
            FAILED(m_writer->SetInputMediaType(m_audioStreamIdx, at.Get(), nullptr))) {
            m_hasAudio = false;
        }
    }

    if (FAILED(m_writer->BeginWriting())) {
        m_writer.Reset();
        if (outError) *outError = "Manual recording BeginWriting failed.";
        return false;
    }

    m_sawKeyFrame = false;
    m_basePts100ns = -1;
    m_lastVideoPts = -1;
    m_lastAudioPts = -1;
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

void ManualMp4Recorder::pushAudio(const EncodedPacket& pkt) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active || !m_writer || !m_hasAudio || !m_sawKeyFrame) return;
    if (pkt.pts100ns < m_basePts100ns) return;
    int64_t pts = std::max<int64_t>(0, pkt.pts100ns - m_basePts100ns);
    if (pts <= m_lastAudioPts) pts = m_lastAudioPts + 1;
    m_lastAudioPts = pts;
    writePacketToSink(m_writer.Get(), m_audioStreamIdx, pkt, pts, pkt.duration100ns, false);
}

bool ManualMp4Recorder::stop(std::string* outError) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) return false;
    m_active = false;

    HRESULT hr = m_writer ? m_writer->Finalize() : E_FAIL;
    m_writer.Reset();

    std::error_code ec;
    if (FAILED(hr) || !m_sawKeyFrame) {
        std::filesystem::remove(m_tmpPath, ec);
        if (outError) *outError = "Manual recording finalize failed.";
        return false;
    }

    if (!MoveFileExW(m_tmpPath.c_str(), m_finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(m_tmpPath, ec);
        if (outError) *outError = "Failed to rename manual recording MP4.";
        return false;
    }
    return true;
}

} // namespace zephyrcap
