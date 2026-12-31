#include "core/BitstreamParser.hpp"
#include "core/Config.hpp"
#include "core/CoreOptimizer.hpp"
#include "core/FramePacer.hpp"
#include "core/HotkeyParser.hpp"
#include "core/Mp4TrackAppender.hpp"
#include "core/ReplayBuffer.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

using namespace zephyrcap;

#define CHECK(cond) do { if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; std::exit(1); } } while (0)

namespace {

void testConfigRoundTrip() {
    AppConfig orig = AppConfig::defaultConfig();
    orig.resolutionMode = ResolutionMode::Custom;
    orig.width = 2560;
    orig.height = 1280;
    orig.fps = 240;
    orig.codec = VideoCodec::HEVC;
    orig.rateControl = RateControlMode::CBR;
    orig.videoBitrateKbps = 45000;
    orig.qualityVsSpeed = 20;
    orig.gopSeconds = 2;
    orig.bufferSeconds = 1200; // 20 minutes
    orig.maxBufferMB = 8192;
    orig.minFreeDiskGB = 15;
    orig.audioBitrateKbps = 192;
    orig.micDevice = "Microphone Array (Realtek(R) Audio)";
    orig.audioTrackMode = AudioTrackMode::MixedAndSeparate;
    orig.systemVolumePct = 125;
    orig.micVolumePct = 85;
    orig.micNoiseGateDb = -45;
    orig.hotkeySaveReplay = "Ctrl+Shift+S";
    orig.hotkeyOpenSettings = "Alt+Z";
    orig.pauseOnBattery = true;

    std::string ini = orig.serializeIni();
    AppConfig parsed = AppConfig::parseIni(ini);

    CHECK(parsed.resolutionMode == ResolutionMode::Custom);
    CHECK(parsed.width == 2560);
    CHECK(parsed.height == 1280);
    CHECK(parsed.fps == 240);
    CHECK(parsed.codec == VideoCodec::HEVC);
    CHECK(parsed.rateControl == RateControlMode::CBR);
    CHECK(parsed.videoBitrateKbps == 45000);
    CHECK(parsed.bufferSeconds == 1200);
    CHECK(parsed.maxBufferMB == 8192);
    CHECK(parsed.minFreeDiskGB == 15);
    CHECK(parsed.micDevice == "Microphone Array (Realtek(R) Audio)");
    CHECK(parsed.audioTrackMode == AudioTrackMode::MixedAndSeparate);
    CHECK(parsed.systemVolumePct == 125);
    CHECK(AppConfig::defaultConfig().audioTrackMode == AudioTrackMode::Separate);
    CHECK(AppConfig::defaultConfig().micDevice == "Microphone Array");
    CHECK(parsed.micVolumePct == 85);
    CHECK(parsed.micNoiseGateDb == -45);
    CHECK(parsed.hotkeySaveReplay == "Ctrl+Shift+S");
    CHECK(parsed.hotkeyOpenSettings == "Alt+Z");
    CHECK(parsed.pauseOnBattery == true);
    std::cout << "[PASS] testConfigRoundTrip\n";
}

void testHotkeyParser() {
    auto b1 = HotkeyParser::parse("Alt+F10");
    CHECK(b1.valid && b1.modifiers == MOD_ALT && b1.vk == VK_F10);
    CHECK(HotkeyParser::format(b1) == "Alt+F10");

    auto b2 = HotkeyParser::parse("ctrl + shift + m");
    CHECK(b2.valid && b2.modifiers == (MOD_CONTROL | MOD_SHIFT) && b2.vk == 'M');
    CHECK(HotkeyParser::format(b2) == "Ctrl+Shift+M");

    auto b3 = HotkeyParser::parse("invalid_key_combo");
    CHECK(!b3.valid);
    CHECK(HotkeyParser::normalize("bad", "Alt+F10") == "Alt+F10");
    std::cout << "[PASS] testHotkeyParser\n";
}

void testArrowLakeCoreTopology() {
    // Exact Intel Core Ultra 9 285H (ROG Zephyrus G16 GU605CR) topology:
    // P-cores (EffClass=1): 0, 1, 10, 11, 12, 13 -> 0x3C03
    // E-cores (EffClass=0): 2..9 (compute 0x03FC) and 14..15 (LPE bg 0xC000)
    std::vector<CoreDescriptor> cores;
    for (int i = 0; i < 16; ++i) {
        uint8_t eff = (i == 0 || i == 1 || (i >= 10 && i <= 13)) ? 1 : 0;
        cores.push_back({ static_cast<DWORD_PTR>(1ULL) << i, eff });
    }
    auto plan = CoreOptimizer::buildPlanFromCores(cores);
    CHECK(plan.isHybrid);
    CHECK(plan.physicalCoreCount == 16);
    CHECK(plan.pCoreCount == 6);
    CHECK(plan.eCoreCount == 10);
    CHECK(plan.pCoreMask == 0x3C03);
    CHECK(plan.eCoreComputeMask == 0x03FC);
    CHECK(plan.eCoreBackgroundMask == 0xC000);
    CHECK((plan.pCoreMask & plan.eCoreComputeMask) == 0);
    CHECK((plan.pCoreMask & plan.eCoreBackgroundMask) == 0);

    // Homogeneous fallback
    std::vector<CoreDescriptor> uniform = { {1, 0}, {2, 0}, {4, 0}, {8, 0} };
    auto uplan = CoreOptimizer::buildPlanFromCores(uniform);
    CHECK(!uplan.isHybrid);
    CHECK(uplan.eCoreComputeMask == 8);
    std::cout << "[PASS] testArrowLakeCoreTopology\n";
}

void testFramePacerRational240() {
    // 240 frames at 240 FPS must equal EXACTLY 10,000,000 (1.0000000s), zero drift!
    int64_t t240 = FramePacer::rationalTick100ns(0, 240, 240);
    CHECK(t240 == 10000000LL);
    // 20 minutes (288,000 frames @ 240 FPS) = 12,000,000,000 100ns ticks exactly
    int64_t t20m = FramePacer::rationalTick100ns(0, 288000, 240);
    CHECK(t20m == 1200LL * 10000000LL);
    // Spike clamping
    int64_t clamped = FramePacer::advanceTick100ns(100000, 5000000, 41667);
    CHECK(clamped == 5000000 + 41667);
    std::cout << "[PASS] testFramePacerRational240\n";
}

void testBitstreamParser() {
    // HEVC VPS (32 -> 0x40), SPS (33 -> 0x42), PPS (34 -> 0x44), IDR_W_RADL (19 -> 0x26)
    std::vector<uint8_t> hevcBuf = {
        0,0,0,1, 0x40, 0x01, 0xAA,
        0,0,0,1, 0x42, 0x01, 0xBB,
        0,0,0,1, 0x44, 0x01, 0xCC,
        0,0,0,1, 0x26, 0x01, 0xDD
    };
    auto hi = BitstreamParser::inspect(VideoCodec::HEVC, hevcBuf.data(), hevcBuf.size());
    CHECK(hi.isKeyFrame);
    CHECK(!hi.vps.empty() && !hi.sps.empty() && !hi.pps.empty());
    auto hSeq = BitstreamParser::buildSequenceHeader(VideoCodec::HEVC, hi.vps, hi.sps, hi.pps, {});
    CHECK(hSeq.size() == 21);

    // H.264 SPS (7), PPS (8), IDR (5)
    std::vector<uint8_t> h264Buf = {
        0,0,0,1, 0x67, 0x42, 0x00,
        0,0,0,1, 0x68, 0xCE,
        0,0,0,1, 0x65, 0x88
    };
    auto ai = BitstreamParser::inspect(VideoCodec::H264, h264Buf.data(), h264Buf.size());
    CHECK(ai.isKeyFrame);
    CHECK(!ai.sps.empty() && !ai.pps.empty());

    // AV1 Sequence Header OBU (type=1, has_size=1 -> (1<<3)|2 = 0x0A, size=2, payload)
    std::vector<uint8_t> av1Buf = { 0x0A, 0x02, 0x11, 0x22 };
    auto av = BitstreamParser::inspect(VideoCodec::AV1, av1Buf.data(), av1Buf.size());
    CHECK(av.isKeyFrame);
    CHECK(av.av1SeqHeaderObu.size() == 4);
    std::cout << "[PASS] testBitstreamParser\n";
}

void testZeroCopyReplayBuffer() {
    ReplayBuffer rb(1200, 64ull * 1024 * 1024); // 20-minute window
    rb.setVideoFormat(VideoCodec::HEVC, 2560, 1600, 240, 35000000);

    auto keyPayload = std::make_shared<std::vector<uint8_t>>(1024, static_cast<uint8_t>(0xAB));
    const uint8_t* rawPtr = keyPayload->data();

    for (int sec = 0; sec < 1210; ++sec) {
        EncodedPacket p{};
        p.data = (sec == 10) ? keyPayload : std::make_shared<std::vector<uint8_t>>(512, static_cast<uint8_t>(0x11));
        p.pts100ns = static_cast<int64_t>(sec) * 10000000LL;
        p.duration100ns = 10000000LL;
        p.isKeyFrame = (sec % 2 == 0);
        rb.pushVideo(std::move(p));
    }

    auto snap = rb.snapshot();
    CHECK(!snap.videoPackets.empty());
    CHECK(snap.videoPackets.front().isKeyFrame);
    int64_t span = snap.videoPackets.back().pts100ns - snap.videoPackets.front().pts100ns;
    CHECK(span >= 1198LL * 10000000LL);
    // Verify zero-copy shared_ptr identity when sec==10 is in snapshot
    bool foundSamePtr = false;
    for (const auto& vp : snap.videoPackets) {
        if (vp.data && vp.data->data() == rawPtr) {
            foundSamePtr = true;
            break;
        }
    }
    CHECK(foundSamePtr);
    std::cout << "[PASS] testZeroCopyReplayBuffer\n";
}

void testMultiTrackReplayBuffer() {
    ReplayBuffer rb(30, 64ull * 1024 * 1024);
    rb.setVideoFormat(VideoCodec::HEVC, 2560, 1600, 240, 35000000);
    rb.setAudioTrackFormat(0, "System Audio", 48000, 2, 192000, { 0,0,0,0,0,0,0,0,0,0,0,0, 0x11, 0x90 });
    rb.setAudioTrackFormat(1, "Microphone", 48000, 2, 192000, { 0,0,0,0,0,0,0,0,0,0,0,0, 0x11, 0x90 });

    for (int sec = 0; sec < 40; ++sec) {
        EncodedPacket vp{};
        vp.data = std::make_shared<std::vector<uint8_t>>(512, 0x22);
        vp.pts100ns = static_cast<int64_t>(sec) * 10000000LL;
        vp.duration100ns = 10000000LL;
        vp.isKeyFrame = (sec % 2 == 0);
        rb.pushVideo(std::move(vp));

        for (uint32_t t = 0; t < 2; ++t) {
            EncodedPacket ap{};
            ap.data = std::make_shared<std::vector<uint8_t>>(256, static_cast<uint8_t>(0xA0 + t));
            ap.pts100ns = static_cast<int64_t>(sec) * 10000000LL;
            ap.duration100ns = 213333LL;
            ap.isKeyFrame = true;
            rb.pushAudio(t, std::move(ap));
        }
    }

    auto st = rb.stats();
    CHECK(st.audioTrackCount == 2);
    auto snap = rb.snapshot();
    CHECK(snap.audioTracks.size() == 2);
    CHECK(snap.audioTracks[0].name == "System Audio");
    CHECK(snap.audioTracks[1].name == "Microphone");
    CHECK(!snap.audioTracks[0].packets.empty());
    CHECK(snap.audioTracks[0].packets.size() == snap.audioTracks[1].packets.size());
    std::cout << "[PASS] testMultiTrackReplayBuffer\n";
}

void testMp4TrackAppender() {
    // 1. ASC extraction from MF_MT_USER_DATA and fallback synthesis
    std::vector<uint8_t> mfUserData(14, 0);
    mfUserData[12] = 0x11;
    mfUserData[13] = 0x90;
    auto asc1 = Mp4TrackAppender::extractAudioSpecificConfig(mfUserData, 48000, 2);
    CHECK(asc1.size() == 2 && asc1[0] == 0x11 && asc1[1] == 0x90);

    auto asc2 = Mp4TrackAppender::extractAudioSpecificConfig({}, 48000, 2);
    CHECK(asc2.size() == 2 && asc2[0] == 0x11 && asc2[1] == 0x90);

    auto asc441 = Mp4TrackAppender::extractAudioSpecificConfig({}, 44100, 2);
    CHECK(asc441.size() == 2 && asc441[0] == 0x12 && asc441[1] == 0x10);

    // 2. Build a minimal synthetic MP4 ([ftyp][mdat][moov(mvhd + soun trak)]) and append a 2nd audio track
    auto pushBE32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
        v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
        v.push_back(static_cast<uint8_t>(x & 0xFF));
    };
    auto makeBox = [&](const char t[4], const std::vector<uint8_t>& p) {
        std::vector<uint8_t> out;
        pushBE32(out, static_cast<uint32_t>(8 + p.size()));
        out.insert(out.end(), t, t + 4);
        out.insert(out.end(), p.begin(), p.end());
        return out;
    };

    std::vector<uint8_t> ftypP = { 'i','s','o','m', 0,0,0,0, 'i','s','o','m','m','p','4','1' };
    auto ftyp = makeBox("ftyp", ftypP);
    std::vector<uint8_t> mdatP(32, 0x55);
    auto mdat = makeBox("mdat", mdatP);

    std::vector<uint8_t> mvhdP(100, 0);
    // timescale = 1000 @ offset 12, duration = 2000 @ offset 16, next_track_ID = 2 @ offset 96
    mvhdP[14] = 0x03; mvhdP[15] = 0xE8;
    mvhdP[18] = 0x07; mvhdP[19] = 0xD0;
    mvhdP[99] = 2;
    auto mvhd = makeBox("mvhd", mvhdP);

    std::vector<uint8_t> tkhdP(84, 0);
    tkhdP[3] = 0x01;  // flags
    tkhdP[15] = 1;    // track_ID = 1
    tkhdP[35] = 1;    // alternate_group = 1 (should be cleared to 0!)
    auto tkhd = makeBox("tkhd", tkhdP);

    std::vector<uint8_t> hdlrP(25, 0);
    hdlrP[8] = 's'; hdlrP[9] = 'o'; hdlrP[10] = 'u'; hdlrP[11] = 'n';
    auto hdlr = makeBox("hdlr", hdlrP);
    auto mdia = makeBox("mdia", hdlr);
    std::vector<uint8_t> trak1P;
    trak1P.insert(trak1P.end(), tkhd.begin(), tkhd.end());
    trak1P.insert(trak1P.end(), mdia.begin(), mdia.end());
    auto trak1 = makeBox("trak", trak1P);

    std::vector<uint8_t> moovP;
    moovP.insert(moovP.end(), mvhd.begin(), mvhd.end());
    moovP.insert(moovP.end(), trak1.begin(), trak1.end());
    auto moov = makeBox("moov", moovP);

    auto tmpMp4 = std::filesystem::temp_directory_path() / L"zephyrcap_test_multitrack.mp4";
    {
        std::ofstream ofs(tmpMp4, std::ios::binary | std::ios::trunc);
        ofs.write(reinterpret_cast<const char*>(ftyp.data()), static_cast<std::streamsize>(ftyp.size()));
        ofs.write(reinterpret_cast<const char*>(mdat.data()), static_cast<std::streamsize>(mdat.size()));
        ofs.write(reinterpret_cast<const char*>(moov.data()), static_cast<std::streamsize>(moov.size()));
    }

    std::vector<EncodedPacket> micPkts;
    for (int i = 0; i < 60; ++i) {
        EncodedPacket p{};
        p.data = std::make_shared<std::vector<uint8_t>>(120, 0xCC);
        p.pts100ns = static_cast<int64_t>(i) * 213333LL;
        p.duration100ns = 213333LL;
        micPkts.push_back(std::move(p));
    }

    ExtraAudioTrackInput extra{};
    extra.name = "Microphone";
    extra.sampleRate = 48000;
    extra.channels = 2;
    extra.bitrateBps = 192000;
    extra.aacUserData = mfUserData;
    extra.packets = &micPkts;
    extra.basePts100ns = 0;

    std::string err;
    bool ok = Mp4TrackAppender::appendAudioTracksToMp4(tmpMp4, "System Audio", { extra }, &err);
    CHECK(ok);

    // Read back file and verify 2 trak boxes, both labels present, and co64 box present
    std::ifstream ifs(tmpMp4, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    std::error_code ec;
    std::filesystem::remove(tmpMp4, ec);

    std::string asStr(bytes.begin(), bytes.end());
    CHECK(asStr.find("System Audio") != std::string::npos);
    CHECK(asStr.find("Microphone") != std::string::npos);
    CHECK(asStr.find("co64") != std::string::npos);
    CHECK(asStr.find("esds") != std::string::npos);
    std::cout << "[PASS] testMp4TrackAppender\n";
}

} // namespace

int main() {
    testConfigRoundTrip();
    testHotkeyParser();
    testArrowLakeCoreTopology();
    testFramePacerRational240();
    testBitstreamParser();
    testZeroCopyReplayBuffer();
    testMultiTrackReplayBuffer();
    testMp4TrackAppender();
    std::cout << "All ZephyrCap G16 core unit tests passed!\n";
    return 0;
}
