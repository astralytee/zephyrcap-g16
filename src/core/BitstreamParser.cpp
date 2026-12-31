#include "core/BitstreamParser.hpp"

namespace zephyrcap {

namespace {

bool findStartCode(const uint8_t* data, size_t size, size_t from, size_t& outPos, size_t& outLen) {
    for (size_t i = from; i + 3 < size; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            if (data[i + 2] == 0x01) {
                outPos = i;
                outLen = 3;
                return true;
            }
            if (i + 3 < size && data[i + 2] == 0x00 && data[i + 3] == 0x01) {
                outPos = i;
                outLen = 4;
                return true;
            }
        }
    }
    return false;
}

std::vector<uint8_t> withAnnexBStartCode(const uint8_t* payload, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(4 + len);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
    out.insert(out.end(), payload, payload + len);
    return out;
}

bool readLeb128(const uint8_t* data, size_t size, size_t& pos, uint64_t& value) {
    value = 0;
    for (int i = 0; i < 8; ++i) {
        if (pos >= size) return false;
        uint8_t b = data[pos++];
        value |= static_cast<uint64_t>(b & 0x7Fu) << (i * 7);
        if ((b & 0x80u) == 0) return true;
    }
    return false;
}

} // namespace

BitstreamInfo BitstreamParser::inspect(VideoCodec codec, const uint8_t* data, size_t size) {
    BitstreamInfo info{};
    if (!data || size < 4) return info;

    if (codec == VideoCodec::H264 || codec == VideoCodec::HEVC) {
        size_t pos = 0;
        size_t scPos = 0;
        size_t scLen = 0;
        if (!findStartCode(data, size, pos, scPos, scLen)) {
            return info;
        }

        while (scPos + scLen < size) {
            size_t nalStart = scPos + scLen;
            size_t nextScPos = size;
            size_t nextScLen = 0;
            bool hasNext = findStartCode(data, size, nalStart, nextScPos, nextScLen);
            size_t nalEnd = hasNext ? nextScPos : size;

            if (nalEnd > nalStart) {
                if (codec == VideoCodec::H264) {
                    uint8_t nalType = data[nalStart] & 0x1Fu;
                    if (nalType == 5) {
                        info.isKeyFrame = true;
                    } else if (nalType == 7 && info.sps.empty()) {
                        info.sps = withAnnexBStartCode(data + nalStart, nalEnd - nalStart);
                    } else if (nalType == 8 && info.pps.empty()) {
                        info.pps = withAnnexBStartCode(data + nalStart, nalEnd - nalStart);
                    }
                } else {
                    // HEVC 2-byte NAL header: forbidden_zero_bit(1) | nal_unit_type(6) | ...
                    uint8_t nalType = (data[nalStart] >> 1) & 0x3Fu;
                    if (nalType == 19 || nalType == 20 || nalType == 21) {
                        info.isKeyFrame = true;
                    } else if (nalType == 32 && info.vps.empty()) {
                        info.vps = withAnnexBStartCode(data + nalStart, nalEnd - nalStart);
                    } else if (nalType == 33 && info.sps.empty()) {
                        info.sps = withAnnexBStartCode(data + nalStart, nalEnd - nalStart);
                    } else if (nalType == 34 && info.pps.empty()) {
                        info.pps = withAnnexBStartCode(data + nalStart, nalEnd - nalStart);
                    }
                }
            }

            if (!hasNext) break;
            scPos = nextScPos;
            scLen = nextScLen;
        }
        return info;
    }

    // AV1 Low-Overhead Bitstream Format (OBUs)
    size_t pos = 0;
    while (pos < size) {
        size_t obuStart = pos;
        uint8_t hdr = data[pos++];
        if ((hdr & 0x80u) != 0) break; // obu_forbidden_bit must be 0
        uint8_t obuType = (hdr >> 3) & 0x0Fu;
        bool hasExt = (hdr & 0x04u) != 0;
        bool hasSize = (hdr & 0x02u) != 0;
        if (hasExt) {
            if (pos >= size) break;
            ++pos;
        }
        uint64_t payloadSize = 0;
        if (hasSize) {
            if (!readLeb128(data, size, pos, payloadSize)) break;
        } else {
            payloadSize = size - pos;
        }
        if (pos + payloadSize > size) break;

        if (obuType == 1 && info.av1SeqHeaderObu.empty()) {
            // OBU_SEQUENCE_HEADER: store full OBU including header + size
            info.av1SeqHeaderObu.assign(data + obuStart, data + pos + payloadSize);
            // In AV1 streams, Sequence Header OBU precedes a keyframe
            info.isKeyFrame = true;
        } else if ((obuType == 3 || obuType == 6) && payloadSize > 0) {
            // OBU_FRAME_HEADER (3) or OBU_FRAME (6):
            // If show_existing_frame (bit 7) == 0, frame_type is bits 6..5 (0 = KEY_FRAME)
            uint8_t first = data[pos];
            bool showExisting = (first & 0x80u) != 0;
            uint8_t frameType = (first >> 5) & 0x03u;
            if (!showExisting && frameType == 0) {
                info.isKeyFrame = true;
            }
        }

        pos += static_cast<size_t>(payloadSize);
    }

    return info;
}

std::vector<uint8_t> BitstreamParser::buildSequenceHeader(VideoCodec codec,
                                                          const std::vector<uint8_t>& vps,
                                                          const std::vector<uint8_t>& sps,
                                                          const std::vector<uint8_t>& pps,
                                                          const std::vector<uint8_t>& av1SeqObu) {
    std::vector<uint8_t> out;
    if (codec == VideoCodec::H264) {
        if (!sps.empty() && !pps.empty()) {
            out.reserve(sps.size() + pps.size());
            out.insert(out.end(), sps.begin(), sps.end());
            out.insert(out.end(), pps.begin(), pps.end());
        }
    } else if (codec == VideoCodec::HEVC) {
        if (!vps.empty() && !sps.empty() && !pps.empty()) {
            out.reserve(vps.size() + sps.size() + pps.size());
            out.insert(out.end(), vps.begin(), vps.end());
            out.insert(out.end(), sps.begin(), sps.end());
            out.insert(out.end(), pps.begin(), pps.end());
        }
    } else if (codec == VideoCodec::AV1) {
        out = av1SeqObu;
    }
    return out;
}

} // namespace zephyrcap
