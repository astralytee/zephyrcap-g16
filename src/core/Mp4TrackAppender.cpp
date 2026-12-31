#include "core/Mp4TrackAppender.hpp"
#include "core/Logger.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace zephyrcap {

namespace {

constexpr uint32_t kChunkSamples = 48; // ~1 second of 48kHz AAC-LC frames per chunk

uint16_t readBE16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t readBE64(const uint8_t* p) {
    return (static_cast<uint64_t>(readBE32(p)) << 32) | readBE32(p + 4);
}

void writeBE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

void writeBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

void writeBE64(uint8_t* p, uint64_t v) {
    writeBE32(p, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
    writeBE32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

void appendBE16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendBE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendBE64(std::vector<uint8_t>& out, uint64_t v) {
    appendBE32(out, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
    appendBE32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

void appendFourCC(std::vector<uint8_t>& out, const char type[4]) {
    out.push_back(static_cast<uint8_t>(type[0]));
    out.push_back(static_cast<uint8_t>(type[1]));
    out.push_back(static_cast<uint8_t>(type[2]));
    out.push_back(static_cast<uint8_t>(type[3]));
}

std::vector<uint8_t> wrapBox(const char type[4], const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> box;
    const uint64_t total = 8ull + payload.size();
    if (total <= 0xFFFFFFFFull) {
        box.reserve(static_cast<size_t>(total));
        appendBE32(box, static_cast<uint32_t>(total));
        appendFourCC(box, type);
    } else {
        box.reserve(static_cast<size_t>(total + 8));
        appendBE32(box, 1u);
        appendFourCC(box, type);
        appendBE64(box, total + 8);
    }
    box.insert(box.end(), payload.begin(), payload.end());
    return box;
}

bool fourCCEquals(const uint8_t* p, const char type[4]) {
    return p[0] == static_cast<uint8_t>(type[0]) &&
           p[1] == static_cast<uint8_t>(type[1]) &&
           p[2] == static_cast<uint8_t>(type[2]) &&
           p[3] == static_cast<uint8_t>(type[3]);
}

bool seekFile64(HANDLE h, int64_t pos) {
    LARGE_INTEGER li{};
    li.QuadPart = pos;
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) != FALSE;
}

bool readExact(HANDLE h, void* dst, size_t bytes) {
    auto* p = static_cast<uint8_t*>(dst);
    size_t remaining = bytes;
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 16u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(h, p, chunk, &got, nullptr) || got == 0) return false;
        p += got;
        remaining -= got;
    }
    return true;
}

bool writeExact(HANDLE h, const void* src, size_t bytes) {
    const auto* p = static_cast<const uint8_t*>(src);
    size_t remaining = bytes;
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 16u * 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written != chunk) return false;
        p += written;
        remaining -= written;
    }
    return true;
}

struct BoxView {
    size_t offset = 0;
    size_t headerSize = 8;
    size_t size = 0;
    char type[4]{};
};

std::vector<BoxView> parseChildBoxes(const uint8_t* data, size_t len) {
    std::vector<BoxView> boxes;
    size_t pos = 0;
    while (pos + 8 <= len) {
        uint32_t sz32 = readBE32(data + pos);
        BoxView bv{};
        bv.offset = pos;
        std::memcpy(bv.type, data + pos + 4, 4);
        if (sz32 == 1) {
            if (pos + 16 > len) break;
            uint64_t sz64 = readBE64(data + pos + 8);
            if (sz64 < 16 || pos + sz64 > len) break;
            bv.headerSize = 16;
            bv.size = static_cast<size_t>(sz64);
        } else if (sz32 == 0) {
            bv.headerSize = 8;
            bv.size = len - pos;
        } else {
            if (sz32 < 8 || pos + sz32 > len) break;
            bv.headerSize = 8;
            bv.size = sz32;
        }
        boxes.push_back(bv);
        pos += bv.size;
    }
    return boxes;
}

std::vector<uint8_t> buildHdlrBox(const std::string& trackName) {
    std::vector<uint8_t> p;
    p.reserve(24 + trackName.size() + 1);
    appendBE32(p, 0); // version(0) + flags(0)
    appendBE32(p, 0); // pre_defined
    appendFourCC(p, "soun");
    appendBE32(p, 0); // reserved[0]
    appendBE32(p, 0); // reserved[1]
    appendBE32(p, 0); // reserved[2]
    p.insert(p.end(), trackName.begin(), trackName.end());
    p.push_back(0); // null-terminated UTF-8
    return wrapBox("hdlr", p);
}

// Patches an existing 'soun' trak box: ensures tkhd flags=0x03 & alternate_group=0,
// and optionally replaces its mdia->hdlr track name.
bool patchExistingAudioTrak(std::vector<uint8_t>& trakBox,
                            const std::string& newTrackName,
                            uint32_t& outTrackId,
                            bool& outIsAudio) {
    outTrackId = 0;
    outIsAudio = false;
    if (trakBox.size() < 8) return false;
    size_t trakHdr = (readBE32(trakBox.data()) == 1) ? 16 : 8;
    if (trakHdr >= trakBox.size()) return false;

    auto children = parseChildBoxes(trakBox.data() + trakHdr, trakBox.size() - trakHdr);
    const uint8_t* base = trakBox.data() + trakHdr;

    // First pass: inspect tkhd (track_ID) and mdia->hdlr (handler_type)
    for (const auto& c : children) {
        const uint8_t* cp = base + c.offset + c.headerSize;
        size_t clen = c.size - c.headerSize;
        if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "tkhd")) {
            if (clen >= 24) {
                uint8_t ver = cp[0];
                outTrackId = (ver == 1 && clen >= 24) ? readBE32(cp + 20) : readBE32(cp + 12);
            }
        } else if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "mdia")) {
            auto mdiaKids = parseChildBoxes(cp, clen);
            for (const auto& mc : mdiaKids) {
                if (fourCCEquals(reinterpret_cast<const uint8_t*>(mc.type), "hdlr")) {
                    const uint8_t* hp = cp + mc.offset + mc.headerSize;
                    size_t hlen = mc.size - mc.headerSize;
                    if (hlen >= 12 && fourCCEquals(hp + 8, "soun")) {
                        outIsAudio = true;
                    }
                }
            }
        }
    }

    if (!outIsAudio) return true;

    // Rebuild trak payload with patched tkhd and optional renamed mdia->hdlr
    std::vector<uint8_t> newTrakPayload;
    newTrakPayload.reserve(trakBox.size() + newTrackName.size() + 16);

    for (const auto& c : children) {
        const uint8_t* boxStart = base + c.offset;
        if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "tkhd")) {
            std::vector<uint8_t> tkhd(boxStart, boxStart + c.size);
            size_t ph = c.headerSize;
            size_t pl = c.size - ph;
            if (pl >= 48) {
                uint8_t ver = tkhd[ph];
                // Ensure track_enabled (0x01) | track_in_movie (0x02)
                tkhd[ph + 3] = static_cast<uint8_t>(tkhd[ph + 3] | 0x03u);
                // Ensure alternate_group = 0 so NLEs load all audio tracks simultaneously
                size_t altGroupOff = (ver == 1) ? (ph + 46) : (ph + 34);
                if (altGroupOff + 2 <= tkhd.size()) {
                    writeBE16(tkhd.data() + altGroupOff, 0);
                }
            }
            newTrakPayload.insert(newTrakPayload.end(), tkhd.begin(), tkhd.end());
        } else if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "mdia") && !newTrackName.empty()) {
            const uint8_t* mp = boxStart + c.headerSize;
            size_t mlen = c.size - c.headerSize;
            auto mdiaKids = parseChildBoxes(mp, mlen);
            std::vector<uint8_t> newMdiaPayload;
            newMdiaPayload.reserve(mlen + newTrackName.size() + 16);
            for (const auto& mc : mdiaKids) {
                if (fourCCEquals(reinterpret_cast<const uint8_t*>(mc.type), "hdlr")) {
                    auto h = buildHdlrBox(newTrackName);
                    newMdiaPayload.insert(newMdiaPayload.end(), h.begin(), h.end());
                } else {
                    newMdiaPayload.insert(newMdiaPayload.end(), mp + mc.offset, mp + mc.offset + mc.size);
                }
            }
            auto newMdia = wrapBox("mdia", newMdiaPayload);
            newTrakPayload.insert(newTrakPayload.end(), newMdia.begin(), newMdia.end());
        } else {
            newTrakPayload.insert(newTrakPayload.end(), boxStart, boxStart + c.size);
        }
    }

    trakBox = wrapBox("trak", newTrakPayload);
    return true;
}

std::vector<uint8_t> buildEsdsBox(uint32_t trackId, uint32_t bitrateBps, const std::vector<uint8_t>& asc) {
    // ISO/IEC 14496-14 esds box with 1-byte descriptor lengths (ASC is typically 2 bytes)
    const uint8_t ascLen = static_cast<uint8_t>(std::min<size_t>(asc.size(), 64));
    const uint8_t dcdPayloadLen = static_cast<uint8_t>(13 + 2 + ascLen);
    const uint8_t esdPayloadLen = static_cast<uint8_t>(3 + (2 + dcdPayloadLen) + 3);

    std::vector<uint8_t> p;
    p.reserve(4 + 2 + esdPayloadLen);
    appendBE32(p, 0); // version(0) + flags(0)

    // ES_Descriptor (tag 0x03)
    p.push_back(0x03);
    p.push_back(esdPayloadLen);
    appendBE16(p, static_cast<uint16_t>(trackId & 0xFFFFu));
    p.push_back(0x00); // flags

    // DecoderConfigDescriptor (tag 0x04)
    p.push_back(0x04);
    p.push_back(dcdPayloadLen);
    p.push_back(0x40); // objectTypeIndication = MPEG-4 Audio
    p.push_back(0x15); // streamType = AudioStream (5 << 2 | 1)
    p.push_back(0x00); // bufferSizeDB (24-bit)
    p.push_back(0x00);
    p.push_back(0x00);
    appendBE32(p, bitrateBps); // maxBitrate
    appendBE32(p, bitrateBps); // avgBitrate

    // DecoderSpecificInfo (tag 0x05)
    p.push_back(0x05);
    p.push_back(ascLen);
    p.insert(p.end(), asc.begin(), asc.begin() + ascLen);

    // SLConfigDescriptor (tag 0x06)
    p.push_back(0x06);
    p.push_back(0x01);
    p.push_back(0x02); // predefined = MP4

    return wrapBox("esds", p);
}

std::vector<uint8_t> buildAudioTrakBox(uint32_t trackId,
                                       uint32_t movieTimescale,
                                       const std::string& trackName,
                                       uint32_t sampleRate,
                                       uint32_t channels,
                                       uint32_t bitrateBps,
                                       const std::vector<uint8_t>& asc,
                                       const std::vector<AudioSampleMeta>& samples,
                                       const std::vector<uint64_t>& chunkOffsets,
                                       uint64_t& outTrackMovieDuration) {
    // Compute stts run-length deltas in media timescale (= sampleRate).
    // Standard AAC-LC frame = exact 1024 samples; if a pause gap > 100ms exists, adjust delta to stay synced.
    struct SttsEntry {
        uint32_t count;
        uint32_t delta;
    };
    std::vector<SttsEntry> sttsEntries;
    uint64_t totalMediaSamples = 0;

    for (size_t i = 0; i < samples.size(); ++i) {
        uint32_t delta = 1024;
        if (i + 1 < samples.size()) {
            int64_t gap100ns = samples[i + 1].pts100ns - samples[i].pts100ns;
            if (gap100ns > 1000000LL) { // > 100ms pause gap
                uint64_t gapSamples = static_cast<uint64_t>(gap100ns) * sampleRate / 10000000ull;
                delta = static_cast<uint32_t>(std::clamp<uint64_t>(gapSamples, 1024ull, 0x7FFFFFFFull));
            }
        }
        totalMediaSamples += delta;
        if (!sttsEntries.empty() && sttsEntries.back().delta == delta) {
            sttsEntries.back().count += 1;
        } else {
            sttsEntries.push_back({ 1u, delta });
        }
    }

    const int64_t firstPts100ns = samples.empty() ? 0 : std::max<int64_t>(0, samples.front().pts100ns);
    const bool needEditList = (firstPts100ns > 100000LL); // > 10ms offset from movie start
    const uint64_t emptyEditDur = needEditList
        ? (static_cast<uint64_t>(firstPts100ns) * movieTimescale / 10000000ull)
        : 0ull;
    const uint64_t mediaDurInMovieScale = (totalMediaSamples * movieTimescale) / std::max(1u, sampleRate);
    outTrackMovieDuration = emptyEditDur + mediaDurInMovieScale;

    // 1. tkhd (version 1, 96-byte payload)
    std::vector<uint8_t> tkhdPayload;
    tkhdPayload.reserve(96);
    tkhdPayload.push_back(1);    // version = 1
    tkhdPayload.push_back(0);    // flags byte 0
    tkhdPayload.push_back(0);    // flags byte 1
    tkhdPayload.push_back(0x03); // flags = track_enabled | track_in_movie
    appendBE64(tkhdPayload, 0);  // creation_time
    appendBE64(tkhdPayload, 0);  // modification_time
    appendBE32(tkhdPayload, trackId);
    appendBE32(tkhdPayload, 0);  // reserved
    appendBE64(tkhdPayload, outTrackMovieDuration);
    appendBE32(tkhdPayload, 0);  // reserved[0]
    appendBE32(tkhdPayload, 0);  // reserved[1]
    appendBE16(tkhdPayload, 0);  // layer
    appendBE16(tkhdPayload, 0);  // alternate_group = 0 (simultaneous active tracks in NLEs)
    appendBE16(tkhdPayload, 0x0100); // volume = 1.0 (8.8 fixed point)
    appendBE16(tkhdPayload, 0);  // reserved
    // Identity matrix (9 x uint32)
    appendBE32(tkhdPayload, 0x00010000u);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0x00010000u);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0);
    appendBE32(tkhdPayload, 0x40000000u);
    appendBE32(tkhdPayload, 0); // width
    appendBE32(tkhdPayload, 0); // height
    auto tkhdBox = wrapBox("tkhd", tkhdPayload);

    // 2. Optional edts -> elst (version 1)
    std::vector<uint8_t> edtsBox;
    if (needEditList) {
        std::vector<uint8_t> elstPayload;
        elstPayload.reserve(8 + 2 * 20);
        elstPayload.push_back(1); // version = 1
        elstPayload.push_back(0);
        elstPayload.push_back(0);
        elstPayload.push_back(0);
        appendBE32(elstPayload, 2); // entry_count = 2
        // Entry 0: empty edit
        appendBE64(elstPayload, emptyEditDur);
        appendBE64(elstPayload, static_cast<uint64_t>(-1LL));
        appendBE16(elstPayload, 1);
        appendBE16(elstPayload, 0);
        // Entry 1: media segment
        appendBE64(elstPayload, mediaDurInMovieScale);
        appendBE64(elstPayload, 0);
        appendBE16(elstPayload, 1);
        appendBE16(elstPayload, 0);
        edtsBox = wrapBox("edts", wrapBox("elst", elstPayload));
    }

    // 3. mdia -> mdhd (version 1)
    std::vector<uint8_t> mdhdPayload;
    mdhdPayload.reserve(36);
    mdhdPayload.push_back(1); // version = 1
    mdhdPayload.push_back(0);
    mdhdPayload.push_back(0);
    mdhdPayload.push_back(0);
    appendBE64(mdhdPayload, 0); // creation_time
    appendBE64(mdhdPayload, 0); // modification_time
    appendBE32(mdhdPayload, sampleRate);
    appendBE64(mdhdPayload, totalMediaSamples);
    appendBE16(mdhdPayload, 0x55C4u); // language = "und"
    appendBE16(mdhdPayload, 0);       // pre_defined
    auto mdhdBox = wrapBox("mdhd", mdhdPayload);

    // 4. mdia -> hdlr
    auto hdlrBox = buildHdlrBox(trackName.empty() ? "SoundHandler" : trackName);

    // 5. minf -> smhd
    std::vector<uint8_t> smhdPayload(8, 0);
    auto smhdBox = wrapBox("smhd", smhdPayload);

    // 6. minf -> dinf -> dref -> url
    std::vector<uint8_t> urlPayload = { 0, 0, 0, 1 }; // flags = self-contained
    auto urlBox = wrapBox("url ", urlPayload);
    std::vector<uint8_t> drefPayload;
    appendBE32(drefPayload, 0); // version + flags
    appendBE32(drefPayload, 1); // entry_count
    drefPayload.insert(drefPayload.end(), urlBox.begin(), urlBox.end());
    auto dinfBox = wrapBox("dinf", wrapBox("dref", drefPayload));

    // 7. stbl -> stsd -> mp4a -> esds
    auto esdsBox = buildEsdsBox(trackId, bitrateBps, asc);
    std::vector<uint8_t> mp4aPayload;
    mp4aPayload.reserve(28 + esdsBox.size());
    for (int i = 0; i < 6; ++i) mp4aPayload.push_back(0); // reserved[6]
    appendBE16(mp4aPayload, 1);                           // data_reference_index
    appendBE32(mp4aPayload, 0);                           // reserved[0]
    appendBE32(mp4aPayload, 0);                           // reserved[1]
    appendBE16(mp4aPayload, static_cast<uint16_t>(channels));
    appendBE16(mp4aPayload, 16);                          // samplesize
    appendBE16(mp4aPayload, 0);                           // pre_defined
    appendBE16(mp4aPayload, 0);                           // reserved
    appendBE32(mp4aPayload, sampleRate << 16);            // samplerate (16.16 fixed point)
    mp4aPayload.insert(mp4aPayload.end(), esdsBox.begin(), esdsBox.end());
    auto mp4aBox = wrapBox("mp4a", mp4aPayload);

    std::vector<uint8_t> stsdPayload;
    appendBE32(stsdPayload, 0); // version + flags
    appendBE32(stsdPayload, 1); // entry_count
    stsdPayload.insert(stsdPayload.end(), mp4aBox.begin(), mp4aBox.end());
    auto stsdBox = wrapBox("stsd", stsdPayload);

    // 8. stbl -> stts
    std::vector<uint8_t> sttsPayload;
    sttsPayload.reserve(8 + sttsEntries.size() * 8);
    appendBE32(sttsPayload, 0);
    appendBE32(sttsPayload, static_cast<uint32_t>(sttsEntries.size()));
    for (const auto& e : sttsEntries) {
        appendBE32(sttsPayload, e.count);
        appendBE32(sttsPayload, e.delta);
    }
    auto sttsBox = wrapBox("stts", sttsPayload);

    // 9. stbl -> stsc (kChunkSamples per chunk + optional remainder chunk)
    const uint32_t totalSamples = static_cast<uint32_t>(samples.size());
    const uint32_t fullChunks = totalSamples / kChunkSamples;
    const uint32_t remSamples = totalSamples % kChunkSamples;
    std::vector<uint8_t> stscPayload;
    appendBE32(stscPayload, 0);
    if (fullChunks == 0) {
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, remSamples);
        appendBE32(stscPayload, 1);
    } else if (remSamples == 0) {
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, kChunkSamples);
        appendBE32(stscPayload, 1);
    } else {
        appendBE32(stscPayload, 2);
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, kChunkSamples);
        appendBE32(stscPayload, 1);
        appendBE32(stscPayload, fullChunks + 1);
        appendBE32(stscPayload, remSamples);
        appendBE32(stscPayload, 1);
    }
    auto stscBox = wrapBox("stsc", stscPayload);

    // 10. stbl -> stsz
    std::vector<uint8_t> stszPayload;
    stszPayload.reserve(12 + samples.size() * 4);
    appendBE32(stszPayload, 0);
    appendBE32(stszPayload, 0); // variable sample size
    appendBE32(stszPayload, totalSamples);
    for (const auto& s : samples) {
        appendBE32(stszPayload, s.size);
    }
    auto stszBox = wrapBox("stsz", stszPayload);

    // 11. stbl -> co64 (64-bit offsets for >4 GB 20-minute clips)
    std::vector<uint8_t> co64Payload;
    co64Payload.reserve(8 + chunkOffsets.size() * 8);
    appendBE32(co64Payload, 0);
    appendBE32(co64Payload, static_cast<uint32_t>(chunkOffsets.size()));
    for (uint64_t off : chunkOffsets) {
        appendBE64(co64Payload, off);
    }
    auto co64Box = wrapBox("co64", co64Payload);

    // Assemble stbl -> minf -> mdia -> trak
    std::vector<uint8_t> stblPayload;
    stblPayload.reserve(stsdBox.size() + sttsBox.size() + stscBox.size() + stszBox.size() + co64Box.size());
    stblPayload.insert(stblPayload.end(), stsdBox.begin(), stsdBox.end());
    stblPayload.insert(stblPayload.end(), sttsBox.begin(), sttsBox.end());
    stblPayload.insert(stblPayload.end(), stscBox.begin(), stscBox.end());
    stblPayload.insert(stblPayload.end(), stszBox.begin(), stszBox.end());
    stblPayload.insert(stblPayload.end(), co64Box.begin(), co64Box.end());
    auto stblBox = wrapBox("stbl", stblPayload);

    std::vector<uint8_t> minfPayload;
    minfPayload.reserve(smhdBox.size() + dinfBox.size() + stblBox.size());
    minfPayload.insert(minfPayload.end(), smhdBox.begin(), smhdBox.end());
    minfPayload.insert(minfPayload.end(), dinfBox.begin(), dinfBox.end());
    minfPayload.insert(minfPayload.end(), stblBox.begin(), stblBox.end());
    auto minfBox = wrapBox("minf", minfPayload);

    std::vector<uint8_t> mdiaPayload;
    mdiaPayload.reserve(mdhdBox.size() + hdlrBox.size() + minfBox.size());
    mdiaPayload.insert(mdiaPayload.end(), mdhdBox.begin(), mdhdBox.end());
    mdiaPayload.insert(mdiaPayload.end(), hdlrBox.begin(), hdlrBox.end());
    mdiaPayload.insert(mdiaPayload.end(), minfBox.begin(), minfBox.end());
    auto mdiaBox = wrapBox("mdia", mdiaPayload);

    std::vector<uint8_t> trakPayload;
    trakPayload.reserve(tkhdBox.size() + edtsBox.size() + mdiaBox.size());
    trakPayload.insert(trakPayload.end(), tkhdBox.begin(), tkhdBox.end());
    trakPayload.insert(trakPayload.end(), edtsBox.begin(), edtsBox.end());
    trakPayload.insert(trakPayload.end(), mdiaBox.begin(), mdiaBox.end());
    return wrapBox("trak", trakPayload);
}

} // namespace

std::vector<uint8_t> Mp4TrackAppender::extractAudioSpecificConfig(const std::vector<uint8_t>& mfUserData,
                                                                  uint32_t sampleRate,
                                                                  uint32_t channels) {
    // Microsoft Media Foundation MF_MT_USER_DATA for MFAudioFormat_AAC = 12-byte HEAACWAVEINFO prefix + ASC
    if (mfUserData.size() > 12) {
        return std::vector<uint8_t>(mfUserData.begin() + 12, mfUserData.end());
    }
    // Synthesize standard 2-byte ISO 14496-3 AudioSpecificConfig for AAC-LC (objectType=2)
    uint32_t sfIdx = 3; // 48000 Hz
    switch (sampleRate) {
        case 96000: sfIdx = 0; break;
        case 88200: sfIdx = 1; break;
        case 64000: sfIdx = 2; break;
        case 48000: sfIdx = 3; break;
        case 44100: sfIdx = 4; break;
        case 32000: sfIdx = 5; break;
        default: sfIdx = 3; break;
    }
    uint32_t ch = std::clamp(channels, 1u, 6u);
    uint16_t val = static_cast<uint16_t>((2u << 11) | (sfIdx << 7) | (ch << 3));
    return { static_cast<uint8_t>((val >> 8) & 0xFFu), static_cast<uint8_t>(val & 0xFFu) };
}

bool Mp4TrackAppender::appendAudioTracksToMp4(const std::filesystem::path& mp4Path,
                                              const std::string& firstAudioTrackName,
                                              const std::vector<ExtraAudioTrackInput>& extraTracks,
                                              std::string* outError) {
    auto fail = [&](const std::string& msg) {
        if (outError) *outError = msg;
        Logger::error("Mp4TrackAppender: " + msg);
        return false;
    };

    HANDLE hFile = CreateFileW(mp4Path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return fail("Failed to open MP4 for multi-track append.");
    }

    struct HandleGuard {
        HANDLE h;
        ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } guard{ hFile };

    LARGE_INTEGER fileSizeLi{};
    if (!GetFileSizeEx(hFile, &fileSizeLi) || fileSizeLi.QuadPart < 16) {
        return fail("MP4 file is too small or unreadable.");
    }
    const uint64_t fileSize = static_cast<uint64_t>(fileSizeLi.QuadPart);

    // 1. Walk top-level boxes to locate 'moov'
    uint64_t pos = 0;
    bool foundMoov = false;
    uint64_t moovOffset = 0;
    uint64_t moovSize = 0;
    uint64_t moovHdrSize = 8;

    while (pos + 8 <= fileSize) {
        if (!seekFile64(hFile, static_cast<int64_t>(pos))) return fail("Seek failed while walking MP4 boxes.");
        uint8_t hdr[16]{};
        if (!readExact(hFile, hdr, 8)) return fail("Read failed while walking MP4 boxes.");

        uint32_t sz32 = readBE32(hdr);
        uint64_t boxSize = 0;
        uint64_t hdrSize = 8;
        if (sz32 == 1) {
            if (pos + 16 > fileSize || !readExact(hFile, hdr + 8, 8)) return fail("Truncated 64-bit MP4 box.");
            boxSize = readBE64(hdr + 8);
            hdrSize = 16;
        } else if (sz32 == 0) {
            boxSize = fileSize - pos;
        } else {
            boxSize = sz32;
        }
        if (boxSize < hdrSize || pos + boxSize > fileSize) {
            return fail("Malformed top-level MP4 box size.");
        }

        if (fourCCEquals(hdr + 4, "moov")) {
            foundMoov = true;
            moovOffset = pos;
            moovSize = boxSize;
            moovHdrSize = hdrSize;
            break;
        }
        pos += boxSize;
    }

    if (!foundMoov || moovSize <= moovHdrSize) {
        return fail("MP4 missing 'moov' box.");
    }

    // 2. Read existing moov payload
    const size_t moovPayloadSize = static_cast<size_t>(moovSize - moovHdrSize);
    std::vector<uint8_t> moovPayload(moovPayloadSize);
    if (!seekFile64(hFile, static_cast<int64_t>(moovOffset + moovHdrSize)) ||
        !readExact(hFile, moovPayload.data(), moovPayloadSize)) {
        return fail("Failed to read existing 'moov' box.");
    }

    // 3. Parse mvhd & patch existing audio track (alternate_group=0, track_enabled, hdlr name)
    auto moovChildren = parseChildBoxes(moovPayload.data(), moovPayload.size());
    uint32_t movieTimescale = 1000;
    uint64_t movieDuration = 0;
    uint32_t maxTrackId = 0;
    uint32_t mvhdNextTrackId = 1;
    bool foundMvhd = false;
    bool patchedFirstAudio = false;

    std::vector<std::vector<uint8_t>> rebuiltMoovChildren;
    rebuiltMoovChildren.reserve(moovChildren.size() + extraTracks.size());
    size_t mvhdChildIdx = 0;

    for (const auto& c : moovChildren) {
        std::vector<uint8_t> box(moovPayload.begin() + static_cast<ptrdiff_t>(c.offset),
                                 moovPayload.begin() + static_cast<ptrdiff_t>(c.offset + c.size));
        if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "mvhd")) {
            const uint8_t* mp = box.data() + c.headerSize;
            size_t mlen = box.size() - c.headerSize;
            if (mlen >= 100) {
                uint8_t ver = mp[0];
                if (ver == 1 && mlen >= 112) {
                    movieTimescale = std::max(1u, readBE32(mp + 20));
                    movieDuration = readBE64(mp + 24);
                    mvhdNextTrackId = readBE32(mp + 108);
                    foundMvhd = true;
                } else {
                    movieTimescale = std::max(1u, readBE32(mp + 12));
                    movieDuration = readBE32(mp + 16);
                    mvhdNextTrackId = readBE32(mp + 96);
                    foundMvhd = true;
                }
            }
            mvhdChildIdx = rebuiltMoovChildren.size();
            rebuiltMoovChildren.push_back(std::move(box));
        } else if (fourCCEquals(reinterpret_cast<const uint8_t*>(c.type), "trak")) {
            uint32_t tid = 0;
            bool isAudio = false;
            std::string label = patchedFirstAudio ? std::string() : firstAudioTrackName;
            patchExistingAudioTrak(box, label, tid, isAudio);
            if (isAudio) patchedFirstAudio = true;
            if (tid > maxTrackId) maxTrackId = tid;
            rebuiltMoovChildren.push_back(std::move(box));
        } else {
            rebuiltMoovChildren.push_back(std::move(box));
        }
    }

    if (!foundMvhd) {
        return fail("MP4 'moov' missing 'mvhd' box.");
    }

    uint32_t nextTrackId = std::max(mvhdNextTrackId, maxTrackId + 1u);

    // 4. Position write cursor: reuse moov space if moov was at EOF, else convert old moov to 'free' and append at EOF
    uint64_t writeCursor = 0;
    if (moovOffset + moovSize == fileSize) {
        writeCursor = moovOffset;
    } else {
        const uint8_t freeType[4] = { 'f', 'r', 'e', 'e' };
        if (!seekFile64(hFile, static_cast<int64_t>(moovOffset + 4)) || !writeExact(hFile, freeType, 4)) {
            return fail("Failed to mark previous 'moov' box as 'free'.");
        }
        writeCursor = fileSize;
    }

    if (!seekFile64(hFile, static_cast<int64_t>(writeCursor))) {
        return fail("Failed to seek to append position.");
    }

    // 5. Write extra audio tracks' payloads into a new 64-bit 'mdat' box and record chunk offsets
    struct PreparedTrack {
        const ExtraAudioTrackInput* input = nullptr;
        std::vector<AudioSampleMeta> samples;
        std::vector<uint64_t> chunkOffsets;
    };
    std::vector<PreparedTrack> prepared;
    prepared.reserve(extraTracks.size());

    bool anyExtraSamples = false;
    for (const auto& t : extraTracks) {
        if ((t.packets && !t.packets->empty()) || (!t.rawDataPath.empty() && !t.samples.empty())) {
            anyExtraSamples = true;
            break;
        }
    }

    if (anyExtraSamples) {
        const uint64_t newMdatOffset = writeCursor;
        uint8_t mdatHdr[16]{};
        writeBE32(mdatHdr, 1u); // extended 64-bit size
        std::memcpy(mdatHdr + 4, "mdat", 4);
        writeBE64(mdatHdr + 8, 16ull);
        if (!writeExact(hFile, mdatHdr, 16)) {
            return fail("Failed to write new 'mdat' header.");
        }
        writeCursor += 16;

        std::vector<uint8_t> ioBuf(256 * 1024);

        for (const auto& track : extraTracks) {
            PreparedTrack pt{};
            pt.input = &track;

            if (track.packets && !track.packets->empty()) {
                pt.samples.reserve(track.packets->size());
                uint32_t sampleInChunk = 0;
                int64_t lastPts = -1;
                for (const auto& pkt : *track.packets) {
                    if (!pkt.data || pkt.data->empty()) continue;
                    if (sampleInChunk == 0) {
                        pt.chunkOffsets.push_back(writeCursor);
                    }
                    if (!writeExact(hFile, pkt.data->data(), pkt.data->size())) {
                        return fail("Failed to write extra audio track packet to 'mdat'.");
                    }
                    writeCursor += pkt.data->size();

                    int64_t rebased = std::max<int64_t>(0, pkt.pts100ns - track.basePts100ns);
                    if (rebased <= lastPts) rebased = lastPts + 1;
                    lastPts = rebased;

                    AudioSampleMeta sm{};
                    sm.size = static_cast<uint32_t>(pkt.data->size());
                    sm.pts100ns = rebased;
                    sm.duration100ns = pkt.duration100ns;
                    pt.samples.push_back(sm);

                    sampleInChunk = (sampleInChunk + 1) % kChunkSamples;
                }
            } else if (!track.rawDataPath.empty() && !track.samples.empty()) {
                HANDLE hSide = CreateFileW(track.rawDataPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (hSide == INVALID_HANDLE_VALUE) {
                    return fail("Failed to open streaming audio sidecar file.");
                }
                HandleGuard sideGuard{ hSide };

                pt.samples = track.samples;
                uint32_t sampleInChunk = 0;
                for (const auto& sm : pt.samples) {
                    if (sampleInChunk == 0) {
                        pt.chunkOffsets.push_back(writeCursor);
                    }
                    size_t rem = sm.size;
                    while (rem > 0) {
                        size_t toRead = std::min(rem, ioBuf.size());
                        if (!readExact(hSide, ioBuf.data(), toRead) || !writeExact(hFile, ioBuf.data(), toRead)) {
                            return fail("Failed to copy streaming audio sidecar into 'mdat'.");
                        }
                        writeCursor += toRead;
                        rem -= toRead;
                    }
                    sampleInChunk = (sampleInChunk + 1) % kChunkSamples;
                }
            }

            if (!pt.samples.empty()) {
                prepared.push_back(std::move(pt));
            }
        }

        // Patch final 64-bit size of the new mdat box
        const uint64_t newMdatSize = writeCursor - newMdatOffset;
        uint8_t sz64Bytes[8]{};
        writeBE64(sz64Bytes, newMdatSize);
        if (!seekFile64(hFile, static_cast<int64_t>(newMdatOffset + 8)) ||
            !writeExact(hFile, sz64Bytes, 8) ||
            !seekFile64(hFile, static_cast<int64_t>(writeCursor))) {
            return fail("Failed to finalize new 'mdat' size.");
        }
    }

    // 6. Build new 'trak' boxes and update mvhd
    uint64_t maxDuration = movieDuration;
    for (const auto& pt : prepared) {
        const auto& inp = *pt.input;
        auto asc = extractAudioSpecificConfig(inp.aacUserData, inp.sampleRate, inp.channels);
        uint64_t trackMovieDur = 0;
        auto trakBox = buildAudioTrakBox(nextTrackId++, movieTimescale, inp.name,
                                         inp.sampleRate, inp.channels, inp.bitrateBps,
                                         asc, pt.samples, pt.chunkOffsets, trackMovieDur);
        if (trackMovieDur > maxDuration) maxDuration = trackMovieDur;
        rebuiltMoovChildren.push_back(std::move(trakBox));
    }

    // Patch mvhd next_track_ID (and duration if extended)
    {
        auto& mvhdBox = rebuiltMoovChildren[mvhdChildIdx];
        size_t ph = (readBE32(mvhdBox.data()) == 1) ? 16 : 8;
        if (mvhdBox.size() >= ph + 100) {
            uint8_t ver = mvhdBox[ph];
            if (ver == 1 && mvhdBox.size() >= ph + 112) {
                writeBE64(mvhdBox.data() + ph + 24, maxDuration);
                writeBE32(mvhdBox.data() + ph + 108, nextTrackId);
            } else {
                writeBE32(mvhdBox.data() + ph + 16, static_cast<uint32_t>(std::min<uint64_t>(maxDuration, 0xFFFFFFFFull)));
                writeBE32(mvhdBox.data() + ph + 96, nextTrackId);
            }
        }
    }

    // 7. Serialize new moov box and write at writeCursor, then SetEndOfFile
    std::vector<uint8_t> newMoovPayload;
    size_t estSize = 0;
    for (const auto& c : rebuiltMoovChildren) estSize += c.size();
    newMoovPayload.reserve(estSize);
    for (const auto& c : rebuiltMoovChildren) {
        newMoovPayload.insert(newMoovPayload.end(), c.begin(), c.end());
    }
    auto newMoovBox = wrapBox("moov", newMoovPayload);

    if (!writeExact(hFile, newMoovBox.data(), newMoovBox.size())) {
        return fail("Failed to write updated 'moov' box.");
    }
    if (!SetEndOfFile(hFile)) {
        return fail("SetEndOfFile failed after writing 'moov'.");
    }
    return true;
}

} // namespace zephyrcap
