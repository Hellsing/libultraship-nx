#pragma once

#include <cstdint>

namespace Fast {

// Decoded fields of the three-command wide texture rectangle packet emitted by
// gSPWideTextureRectangle:
//   cmd0: G_TEXRECT_WIDE(24..31) | xh(0..23), yh(0..23)
//   cmd1: tile(24..26) | xl(0..23), yl(0..23)
//   cmd2: s(16..31) | t(0..15), dsdx(16..31) | dtdy(0..15)
// Coordinates are signed 24-bit values. The tile index belongs to the second
// command's first word, not the first command's second word (which is yh).
struct N64WideTexRectFields {
    int32_t lrx;
    int32_t lry;
    int32_t ulx;
    int32_t uly;
    uint32_t tile;
    uint32_t uls;
    uint32_t ult;
    uint32_t dsdx;
    uint32_t dtdy;
};

inline int32_t n64_sign_extend_24(uint32_t value) {
    return static_cast<int32_t>(value << 8) >> 8;
}

inline N64WideTexRectFields n64_decode_wide_texrect(
    uint32_t cmd0_w0, uint32_t cmd0_w1,
    uint32_t cmd1_w0, uint32_t cmd1_w1,
    uint32_t cmd2_w0, uint32_t cmd2_w1) {
    N64WideTexRectFields f{};
    f.lrx = n64_sign_extend_24(cmd0_w0 & 0xFFFFFFu);
    f.lry = n64_sign_extend_24(cmd0_w1 & 0xFFFFFFu);
    f.tile = (cmd1_w0 >> 24) & 0x7u;
    f.ulx = n64_sign_extend_24(cmd1_w0 & 0xFFFFFFu);
    f.uly = n64_sign_extend_24(cmd1_w1 & 0xFFFFFFu);
    f.uls = (cmd2_w0 >> 16) & 0xFFFFu;
    f.ult = cmd2_w0 & 0xFFFFu;
    f.dsdx = (cmd2_w1 >> 16) & 0xFFFFu;
    f.dtdy = cmd2_w1 & 0xFFFFu;
    return f;
}

} // namespace Fast
