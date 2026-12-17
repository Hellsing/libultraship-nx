#pragma once

#include <math.h>
#include <stdint.h>

#include "fast/lus_gbi.h"

namespace Fast {

// Bounded TMEM loaded-region tracking and portable RGBA16 import planning.
// The interpreter keeps the loaded pixel metadata per TMEM region and uses
// these helpers to resolve which loaded region/level a tile refers to.
// Host tests compile this header directly (no Ship/backend dependencies).

constexpr int N64_TMEM_MAX_LOADED_REGIONS = 16;

struct N64TmemRegion {
    bool valid = false;
    uint16_t base_word = 0;  // TMEM base address in 64-bit words
    uint32_t span_bytes = 0; // raw bytes written starting at base_word * 8
    uint32_t generation = 0; // monotonic load order for overwrite priority
    uint8_t legacy_slot = 0; // legacy loaded_texture[0/1] mirror (tmem != 0)
};

struct N64TmemRegionTable {
    N64TmemRegion regions[N64_TMEM_MAX_LOADED_REGIONS]{};
    uint32_t next_generation = 1;
};

struct N64TmemTileConfig {
    uint16_t tmem = 0;       // tile TMEM address in 64-bit words
    uint8_t fmt = 0;
    uint8_t siz = 0;
    uint8_t masks = 0;
    uint8_t maskt = 0;
    uint32_t line_size_bytes = 0; // tile line * 8
    uint8_t tmem_index = 0;       // legacy slot derived from tmem != 0
    float uls = 0.0f;
    float ult = 0.0f;
    float lrs = 0.0f;
    float lrt = 0.0f;
};

struct N64TmemLevelLayout {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t row_bytes = 0;
    uint32_t level_bytes = 0;
};

struct N64TmemResolution {
    bool found = false;
    int region_index = -1;         // resolved loaded region
    int lookup_region_index = -1;  // region used for ImportTexture cache/addressing
    int payload_region_index = -1; // region whose payload ImportTexture* reads
    uint8_t resolution = 0;        // 0=covering/exact, 1=same-slot fallback, 2=other-slot fallback
    bool interior_level = false;
    uint32_t level_offset_bytes = 0;
    uint32_t level_bytes = 0; // usable byte count after clamping to the loaded span
    N64TmemLevelLayout layout{};
};

inline void n64_tmem_reset(N64TmemRegionTable& table) {
    for (auto& region : table.regions) {
        region = {};
    }
    table.next_generation = 1;
}

// Legacy refactor baseline: only the legacy tmem != 0 slot is tracked.
// base_word/span_bytes are recorded but do not participate in resolution yet.
inline int n64_tmem_record_load(N64TmemRegionTable& table, uint16_t base_word, uint32_t span_bytes,
                                uint8_t legacy_slot) {
    const int slot = legacy_slot & 1;
    N64TmemRegion& region = table.regions[slot];
    region.valid = true;
    region.base_word = base_word;
    region.span_bytes = span_bytes;
    region.generation = table.next_generation++;
    region.legacy_slot = static_cast<uint8_t>(slot);
    return slot;
}

inline int n64_tmem_find_covering(const N64TmemRegionTable& table, uint16_t tile_tmem_word) {
    const int slot = tile_tmem_word != 0 ? 1 : 0;
    if (slot < N64_TMEM_MAX_LOADED_REGIONS && table.regions[slot].valid) {
        return slot;
    }
    return -1;
}

inline int n64_tmem_find_latest_for_legacy_slot(const N64TmemRegionTable& table, uint8_t legacy_slot) {
    const int slot = legacy_slot & 1;
    if (slot < N64_TMEM_MAX_LOADED_REGIONS && table.regions[slot].valid) {
        return slot;
    }
    return -1;
}

inline N64TmemResolution n64_tmem_resolve_tile(const N64TmemRegionTable& table, const N64TmemTileConfig& tile) {
    N64TmemResolution result{};
    const uint8_t legacy_slot = tile.tmem_index & 1;
    const int own = n64_tmem_find_latest_for_legacy_slot(table, legacy_slot);
    if (own >= 0) {
        result.found = true;
        result.region_index = own;
        result.lookup_region_index = own;
        result.payload_region_index = own;
        result.resolution = 0;
        return result;
    }
    const int other = n64_tmem_find_latest_for_legacy_slot(table, legacy_slot ^ 1u);
    if (other >= 0) {
        result.found = true;
        result.region_index = other;
        result.lookup_region_index = other;
        // Legacy behaviour extracted verbatim: the format import helpers read
        // the tile's own slot again, losing the resolved fallback slot.
        result.payload_region_index = static_cast<int>(legacy_slot);
        result.resolution = 2;
    }
    return result;
}

inline uint32_t n64_get_effective_line_size(uint32_t lineSizeBytes, uint32_t fullImageLineSizeBytes,
                                            uint32_t sizeBytes, uint32_t tileLineSizeBytes) {
    if ((lineSizeBytes != sizeBytes || fullImageLineSizeBytes != sizeBytes) && lineSizeBytes > 0) {
        return lineSizeBytes;
    }
    return tileLineSizeBytes;
}

inline uint32_t n64_get_tile_size_from_coordinates(float low, float high) {
    // An unset tile (high <= low) defines no region; return 0 so callers skip the tile-region clamp
    // instead of collapsing the texture to the phantom 1-texel size the +4 formula would yield.
    if (high <= low) {
        return 0;
    }
    return static_cast<uint32_t>(lroundf((high - low + 4.0f) / 4.0f));
}

inline bool n64_is_pyramid_like(uint32_t width, uint32_t height, uint32_t tileW, uint32_t tileH,
                                float hByteScale, float vPixelScale) {
    const float hs = hByteScale > 0.0f ? hByteScale : 1.0f;
    const float vs = vPixelScale > 0.0f ? vPixelScale : 1.0f;
    const uint32_t loadedPixels = static_cast<uint32_t>(width / hs) * static_cast<uint32_t>(height / vs);
    const uint32_t renderedPixels = tileW * tileH;
    return renderedPixels > 0 && loadedPixels > renderedPixels && loadedPixels * 8 < renderedPixels * 13;
}

inline uint8_t n64_scale_5_8(uint32_t value) {
    return static_cast<uint8_t>(((value)*0xFF) / 0x1F);
}

struct N64Rgba16ImportParams {
    uint32_t size_bytes = 0;
    uint32_t line_size_bytes = 0;
    uint32_t full_image_line_size_bytes = 0;
    uint32_t fallback_line_size_bytes = 0;
    float uls = 0.0f;
    float ult = 0.0f;
    float lrs = 0.0f;
    float lrt = 0.0f;
    uint8_t cms = 0;
    uint8_t cmt = 0;
    uint8_t masks = 0;
    uint8_t maskt = 0;
    float h_byte_scale = 1.0f;
    float v_pixel_scale = 1.0f;
};

struct N64Rgba16ImportPlan {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t full_image_line_bytes = 0;
    uint32_t stride_texels = 0;
};

// Portable extraction of the RGBA16 import sizing logic used by the interpreter.
inline N64Rgba16ImportPlan n64_plan_rgba16_import(const N64Rgba16ImportParams& p) {
    N64Rgba16ImportPlan plan{};
    uint32_t widthBytes = n64_get_effective_line_size(p.line_size_bytes, p.full_image_line_size_bytes,
                                                       p.size_bytes, p.fallback_line_size_bytes);
    uint32_t width = widthBytes / 2;
    uint32_t height = widthBytes > 0 ? p.size_bytes / widthBytes : 0;

    uint32_t tile_w = n64_get_tile_size_from_coordinates(p.uls, p.lrs);
    uint32_t tile_h = n64_get_tile_size_from_coordinates(p.ult, p.lrt);
    bool pyramidLike = n64_is_pyramid_like(width, height, tile_w, tile_h, p.h_byte_scale, p.v_pixel_scale);
    bool clampS = (p.cms & G_TX_CLAMP) != 0;
    bool clampT = (p.cmt & G_TX_CLAMP) != 0;
    uint32_t maskW = p.masks;
    uint32_t maskH = p.maskt;
    if (maskW != 0 && (1u << maskW) >= tile_w && (1u << maskW) < width) {
        width = 1u << maskW;
    }
    if (maskH != 0 && (1u << maskH) >= tile_h && (1u << maskH) < height) {
        height = 1u << maskH;
    }
    if ((pyramidLike || clampS) && tile_w > 0 && tile_w < width) {
        width = tile_w;
    }
    if ((pyramidLike || clampT) && tile_h > 0 && tile_h < height) {
        height = tile_h;
    }

    // A single line of pixels should not equal the entire image (height == 1 non-withstanding)
    uint32_t fullImageLineSizeBytes = p.full_image_line_size_bytes;
    if (fullImageLineSizeBytes == p.size_bytes) {
        fullImageLineSizeBytes = width * 2;
    }

    plan.width = width;
    plan.height = height;
    plan.full_image_line_bytes = fullImageLineSizeBytes;
    plan.stride_texels = fullImageLineSizeBytes / 2;
    return plan;
}

// Portable RGBA16 pixel decode matching the interpreter import loop.
inline void n64_decode_rgba16_texels(const uint8_t* addr, const N64Rgba16ImportPlan& plan, uint8_t* upload) {
    uint32_t i = 0;
    for (uint32_t y = 0; y < plan.height; y++) {
        for (uint32_t x = 0; x < plan.width; x++) {
            uint32_t clrIdx = (y * plan.stride_texels) + x;
            uint16_t col16 = static_cast<uint16_t>((addr[2 * clrIdx] << 8) | addr[2 * clrIdx + 1]);
            uint8_t a = col16 & 1;
            uint8_t r = col16 >> 11;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            upload[4 * i + 0] = n64_scale_5_8(r);
            upload[4 * i + 1] = n64_scale_5_8(g);
            upload[4 * i + 2] = n64_scale_5_8(b);
            upload[4 * i + 3] = a ? 255 : 0;
            i++;
        }
    }
}

} // namespace Fast
