#pragma once

#include "core/Config.hpp"

#include <cstdint>
#include <vector>

namespace zephyrcap {

struct BitstreamInfo {
    bool isKeyFrame = false;
    std::vector<uint8_t> vps; // HEVC only (with 4-byte Annex-B start code)
    std::vector<uint8_t> sps; // H.264 / HEVC (with 4-byte Annex-B start code)
    std::vector<uint8_t> pps; // H.264 / HEVC (with 4-byte Annex-B start code)
    std::vector<uint8_t> av1SeqHeaderObu; // AV1 Sequence Header OBU
};

class BitstreamParser {
public:
    static BitstreamInfo inspect(VideoCodec codec, const uint8_t* data, size_t size);
    static std::vector<uint8_t> buildSequenceHeader(VideoCodec codec,
                                                    const std::vector<uint8_t>& vps,
                                                    const std::vector<uint8_t>& sps,
                                                    const std::vector<uint8_t>& pps,
                                                    const std::vector<uint8_t>& av1SeqObu);
};

} // namespace zephyrcap
