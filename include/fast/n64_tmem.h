#pragma once

#include <cmath>
#include <cstdint>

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
    uint64_t generation = 0; // monotonic load order for overwrite priority
    uint8_t legacy_slot = 0; // legacy loaded_texture[0/1] mirror (tmem != 0)
};

struct N64TmemRegionTable {
    N64TmemRegion regions[N64_TMEM_MAX_LOADED_REGIONS]{};
    uint64_t next_generation = 1;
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
    int region_index = -1;  // resolved loaded region
    uint8_t resolution = 0; // 0=covering/exact, 1=same-slot fallback, 2=other-slot fallback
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

// Record a LoadBlock/LoadTile destination as a bounded TMEM region.
// A reload at the same TMEM base reuses its entry; otherwise a free entry is
// used, or the oldest generation is evicted when the table is full.
inline int n64_tmem_record_load(N64TmemRegionTable& table, uint16_t base_word, uint32_t span_bytes,
                                uint8_t legacy_slot) {
    int slot = -1;
    for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS; ++i) {
        if (table.regions[i].valid && table.regions[i].base_word == base_word) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS; ++i) {
            if (!table.regions[i].valid) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        uint64_t oldest_generation = UINT64_MAX;
        for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS; ++i) {
            if (table.regions[i].generation < oldest_generation) {
                oldest_generation = table.regions[i].generation;
                slot = i;
            }
        }
    }
    N64TmemRegion& region = table.regions[slot];
    region.valid = true;
    region.base_word = base_word;
    region.span_bytes = span_bytes;
    region.generation = table.next_generation++;
    region.legacy_slot = legacy_slot & 1u;
    return slot;
}

// Newest usable load whose TMEM byte range covers the tile's base address.
template <typename RegionUsable>
inline int n64_tmem_find_covering_if(const N64TmemRegionTable& table, uint16_t tile_tmem_word,
                                     RegionUsable usable) {
    const uint64_t tile_byte = static_cast<uint64_t>(tile_tmem_word) * 8ull;
    int best = -1;
    uint64_t best_generation = 0;
    for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS; ++i) {
        const N64TmemRegion& region = table.regions[i];
        if (!region.valid || !usable(i)) {
            continue;
        }
        const uint64_t start = static_cast<uint64_t>(region.base_word) * 8ull;
        const uint64_t end = start + region.span_bytes;
        if (tile_byte >= start && tile_byte < end) {
            if (best < 0 || region.generation > best_generation) {
                best = i;
                best_generation = region.generation;
            }
        }
    }
    return best;
}

inline int n64_tmem_find_covering(const N64TmemRegionTable& table, uint16_t tile_tmem_word) {
    return n64_tmem_find_covering_if(table, tile_tmem_word, [](int) { return true; });
}

template <typename RegionUsable>
inline int n64_tmem_find_latest_for_legacy_slot_if(const N64TmemRegionTable& table, uint8_t legacy_slot,
                                                   RegionUsable usable) {
    int best = -1;
    uint64_t best_generation = 0;
    for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS; ++i) {
        const N64TmemRegion& region = table.regions[i];
        if (region.valid && region.legacy_slot == (legacy_slot & 1u) && usable(i)) {
            if (best < 0 || region.generation > best_generation) {
                best = i;
                best_generation = region.generation;
            }
        }
    }
    return best;
}

inline int n64_tmem_find_latest_for_legacy_slot(const N64TmemRegionTable& table, uint8_t legacy_slot) {
    return n64_tmem_find_latest_for_legacy_slot_if(table, legacy_slot, [](int) { return true; });
}

inline uint32_t n64_get_tile_size_from_coordinates(float low, float high) {
    // Clamp-region sizing: an equal or reversed range contributes no clamp
    // region, so return 0 instead of the phantom 1-texel result of the +4
    // formula. Zero-mask explicit tile extents handle equality separately in
    // n64_tmem_level_axis_extent. Reject non-finite/out-of-range 10.2 spans
    // before lround so interpolated tile state cannot trigger UB.
    if (!std::isfinite(low) || !std::isfinite(high) || !(high > low)) {
        return 0;
    }
    const float span = high - low;
    if (!(span > 0.0f) || span > 4095.0f) {
        return 0;
    }
    const long rounded = std::lround((span + 4.0f) / 4.0f);
    if (rounded <= 0 || rounded > 4096) {
        return 0;
    }
    return static_cast<uint32_t>(rounded);
}

// Axis extent for a render tile. A nonzero mask exponent wraps every 2^mask
// texels. Per N64 Programming Manual 13.4.7/13.4.11 a mask of 0 forces
// clamping to the inclusive explicit tile coordinate range (SL,TL)-(SH,TH),
// so equal coordinates describe a 1-texel axis and a larger span describes the
// clamped extent instead of collapsing to 1x1.
inline bool n64_tmem_level_axis_extent(uint8_t mask, float low, float high, uint32_t* out) {
    if (out == nullptr) {
        return false;
    }
    if (mask != 0) {
        if (mask > 15) {
            return false;
        }
        *out = 1u << mask;
        return true;
    }
    if (!std::isfinite(low) || !std::isfinite(high) || high < low) {
        return false;
    }
    if (high == low) {
        *out = 1u;
        return true;
    }
    const float span = high - low;
    if (!(span > 0.0f) || span > 4095.0f) {
        return false;
    }
    const uint32_t extent = n64_get_tile_size_from_coordinates(low, high);
    if (extent == 0 || extent > 4096u) {
        return false;
    }
    *out = extent;
    return true;
}

// Bits per texel for the formats supported by the interior TMEM view resolver.
// CI 16b/32b follow ImportTexture's RGBA fallback.
inline uint32_t n64_tmem_format_bits(uint8_t fmt, uint8_t siz) {
    switch (fmt) {
        case G_IM_FMT_RGBA:
            if (siz == G_IM_SIZ_16b) {
                return 16;
            }
            if (siz == G_IM_SIZ_32b) {
                return 32;
            }
            break;
        case G_IM_FMT_IA:
            if (siz == G_IM_SIZ_4b) {
                return 4;
            }
            if (siz == G_IM_SIZ_8b) {
                return 8;
            }
            if (siz == G_IM_SIZ_16b) {
                return 16;
            }
            break;
        case G_IM_FMT_I:
            if (siz == G_IM_SIZ_4b) {
                return 4;
            }
            if (siz == G_IM_SIZ_8b) {
                return 8;
            }
            break;
        case G_IM_FMT_CI:
            if (siz == G_IM_SIZ_4b) {
                return 4;
            }
            if (siz == G_IM_SIZ_8b) {
                return 8;
            }
            if (siz == G_IM_SIZ_16b) {
                return 16;
            }
            if (siz == G_IM_SIZ_32b) {
                return 32;
            }
            break;
        default:
            break;
    }
    return 0;
}

// Contiguous N64-layout level geometry for a tile/mip level loaded as a linear
// block: nonzero mask exponents give the 2^mask wrap period, while a zero mask
// clamps to the explicit tile coordinates (defaults preserve the legacy 1x1
// result for callers without geometry). Row stride is the format's packed bytes
// per texel row. CI 16b/32b follow ImportTexture's RGBA fallback.
inline bool n64_tmem_level_layout(uint8_t fmt, uint8_t siz, uint8_t masks, uint8_t maskt,
                                  N64TmemLevelLayout* out, float uls = 0.0f, float ult = 0.0f,
                                  float lrs = 0.0f, float lrt = 0.0f) {
    if (out == nullptr) {
        return false;
    }
    const uint32_t bits = n64_tmem_format_bits(fmt, siz);
    if (bits == 0 || masks > 15 || maskt > 15) {
        return false;
    }
    uint32_t width = 0;
    uint32_t height = 0;
    if (!n64_tmem_level_axis_extent(masks, uls, lrs, &width) ||
        !n64_tmem_level_axis_extent(maskt, ult, lrt, &height)) {
        return false;
    }
    const uint64_t row_bytes = (static_cast<uint64_t>(width) * bits + 7ull) / 8ull;
    const uint64_t level_bytes = row_bytes * height;
    if (row_bytes == 0 || level_bytes > 0xFFFFFFFFull) {
        return false;
    }
    out->width = width;
    out->height = height;
    out->row_bytes = static_cast<uint32_t>(row_bytes);
    out->level_bytes = static_cast<uint32_t>(level_bytes);
    return true;
}

template <typename RegionUsable>
inline N64TmemResolution n64_tmem_resolve_tile_if(const N64TmemRegionTable& table, const N64TmemTileConfig& tile,
                                                  RegionUsable usable) {
    N64TmemResolution result{};
    const uint8_t legacy_slot = tile.tmem_index & 1u;
    const int covering = n64_tmem_find_covering_if(table, tile.tmem, usable);
    if (covering >= 0) {
        const N64TmemRegion& region = table.regions[covering];
        const uint32_t base_bytes = static_cast<uint32_t>(region.base_word) * 8u;
        const uint32_t tile_bytes = static_cast<uint32_t>(tile.tmem) * 8u;
        const uint32_t offset = tile_bytes >= base_bytes ? tile_bytes - base_bytes : 0u;
        N64TmemLevelLayout layout{};
        const bool have_layout = n64_tmem_level_layout(tile.fmt, tile.siz, tile.masks, tile.maskt,
                                                       &layout, tile.uls, tile.ult, tile.lrs, tile.lrt);
        if (offset == 0) {
            result.found = true;
            result.region_index = covering;
            result.resolution = 0;
            if (have_layout) {
                result.layout = layout;
            }
            return result;
        }
        if (!have_layout) {
            // An interior TMEM level of an unsupported format or invalid geometry
            // cannot be mapped safely.
            return result;
        }
        if (tile.masks == 0 && tile.line_size_bytes > 0 &&
            tile.line_size_bytes < layout.row_bytes) {
            // A zero-mask interior tile whose explicit SL/SH register span is
            // wider than its TMEM Line register (e.g. stale shared tile-size
            // registers) is still addressed per row at the Line stride by the
            // hardware. Derive the view width from the line capacity and keep
            // the explicit/mask T height clamp. Explicit-mask layouts keep the
            // pre-existing mask-period convention.
            const uint32_t bits = n64_tmem_format_bits(tile.fmt, tile.siz);
            const uint64_t line_bits = static_cast<uint64_t>(tile.line_size_bytes) * 8ull;
            if (bits == 0 || line_bits % bits != 0) {
                return result;
            }
            const uint64_t line_texels = line_bits / bits;
            const uint64_t level_bytes = static_cast<uint64_t>(tile.line_size_bytes) * layout.height;
            if (line_texels == 0 || line_texels > 0xFFFFFFFFull || level_bytes > 0xFFFFFFFFull) {
                return result;
            }
            layout.width = static_cast<uint32_t>(line_texels);
            layout.row_bytes = tile.line_size_bytes;
            layout.level_bytes = static_cast<uint32_t>(level_bytes);
        }
        const uint32_t remaining = region.span_bytes > offset ? region.span_bytes - offset : 0u;
        if (remaining < layout.row_bytes) {
            // Partial-row remainder: fail closed instead of producing a zero-height level.
            return result;
        }
        const uint32_t max_rows = remaining / layout.row_bytes;
        const uint32_t rows = layout.height < max_rows ? layout.height : max_rows;
        if (rows == 0) {
            return result;
        }
        const uint32_t level_bytes = layout.row_bytes * rows;
        result.found = true;
        result.region_index = covering;
        result.resolution = 0;
        result.interior_level = true;
        result.level_offset_bytes = offset;
        result.level_bytes = level_bytes;
        result.layout = layout;
        result.layout.height = rows;
        result.layout.level_bytes = level_bytes;
        return result;
    }

    // No covering load: preserve the legacy same-slot/other-slot whole-region fallback.
    const int own = n64_tmem_find_latest_for_legacy_slot_if(table, legacy_slot, usable);
    const int other = n64_tmem_find_latest_for_legacy_slot_if(table, legacy_slot ^ 1u, usable);
    int chosen = -1;
    uint8_t resolution = 0;
    if (own >= 0) {
        chosen = own;
        resolution = 1;
    } else if (other >= 0) {
        chosen = other;
        resolution = 2;
    }
    if (chosen < 0) {
        return result;
    }
    result.found = true;
    result.region_index = chosen;
    result.resolution = resolution;
    return result;
}

template <typename RegionUsable>
inline N64TmemResolution n64_tmem_resolve_tile(const N64TmemRegionTable& table, const N64TmemTileConfig& tile,
                                               RegionUsable usable) {
    return n64_tmem_resolve_tile_if(table, tile, usable);
}

inline N64TmemResolution n64_tmem_resolve_tile(const N64TmemRegionTable& table, const N64TmemTileConfig& tile) {
    return n64_tmem_resolve_tile_if(table, tile, [](int) { return true; });
}

inline uint32_t n64_get_effective_line_size(uint32_t lineSizeBytes, uint32_t fullImageLineSizeBytes,
                                            uint32_t sizeBytes, uint32_t tileLineSizeBytes) {
    if ((lineSizeBytes != sizeBytes || fullImageLineSizeBytes != sizeBytes) && lineSizeBytes > 0) {
        return lineSizeBytes;
    }
    return tileLineSizeBytes;
}

inline bool n64_is_pyramid_like(uint32_t width, uint32_t height, uint32_t tileW, uint32_t tileH,
                                float hByteScale, float vPixelScale) {
    const float hs = (std::isfinite(hByteScale) && hByteScale > 0.0f) ? hByteScale : 1.0f;
    const float vs = (std::isfinite(vPixelScale) && vPixelScale > 0.0f) ? vPixelScale : 1.0f;
    const double widthScaled = static_cast<double>(width) / static_cast<double>(hs);
    const double heightScaled = static_cast<double>(height) / static_cast<double>(vs);
    if (!std::isfinite(widthScaled) || !std::isfinite(heightScaled) ||
        widthScaled < 0.0 || heightScaled < 0.0) {
        return false;
    }
    const double loadedPixels =
        (widthScaled > 4294967295.0 ? 4294967295.0 : widthScaled) *
        (heightScaled > 4294967295.0 ? 4294967295.0 : heightScaled);
    const double renderedPixels = static_cast<double>(tileW) * static_cast<double>(tileH);
    return renderedPixels > 0.0 && loadedPixels > renderedPixels &&
           loadedPixels * 8.0 < renderedPixels * 13.0;
}

struct N64TmemImportDimensions {
    uint32_t width = 0;
    uint32_t height = 0;
};

// Shared wrap-period/pyramid/clamp trim for imported textures and tri UV
// sizing. Both paths must agree on the effective dimensions so normalized UVs
// map to the rows actually uploaded.
inline N64TmemImportDimensions n64_tmem_trim_import_dimensions(
    uint32_t width, uint32_t height, uint32_t tile_w, uint32_t tile_h,
    uint8_t masks, uint8_t maskt, uint8_t cms, uint8_t cmt,
    float h_byte_scale = 1.0f, float v_pixel_scale = 1.0f) {
    N64TmemImportDimensions out{ width, height };
    const bool pyramid_like =
        n64_is_pyramid_like(width, height, tile_w, tile_h, h_byte_scale, v_pixel_scale);
    // A masked axis wraps every 2^mask texels, so trim an over-loaded texture
    // back to that. Skip a mask smaller than the tile region (stale tile state).
    if (masks != 0 && masks <= 15 && (1u << masks) >= tile_w && (1u << masks) < out.width) {
        out.width = 1u << masks;
    }
    if (maskt != 0 && maskt <= 15 && (1u << maskt) >= tile_h && (1u << maskt) < out.height) {
        out.height = 1u << maskt;
    }
    if ((pyramid_like || (cms & G_TX_CLAMP) != 0) && tile_w > 0 && tile_w < out.width) {
        out.width = tile_w;
    }
    if ((pyramid_like || (cmt & G_TX_CLAMP) != 0) && tile_h > 0 && tile_h < out.height) {
        out.height = tile_h;
    }
    return out;
}

// Guarded horizontal byte-scale application for CI4/CI8 importers and planner.
// Non-finite/non-positive/identity scales leave the line unchanged; oversized
// products saturate instead of hitting float-to-uint UB.
inline uint32_t n64_scale_ci_line_bytes(uint32_t line, float h_byte_scale) {
    if (!std::isfinite(h_byte_scale) || h_byte_scale <= 0.0f || h_byte_scale == 1.0f) {
        return line;
    }
    const double scaled = static_cast<double>(line) * static_cast<double>(h_byte_scale);
    if (!std::isfinite(scaled) || scaled < 0.0) {
        return line;
    }
    if (scaled > 4294967295.0) {
        return 4294967295u;
    }
    return static_cast<uint32_t>(scaled);
}

struct N64ImportDimensionParams {
    uint8_t fmt = 0;
    uint8_t siz = 0;
    uint32_t size_bytes = 0;
    uint32_t line_size_bytes = 0;
    uint32_t full_image_line_size_bytes = 0;
    uint32_t fallback_line_size_bytes = 0;
    float uls = 0.0f;
    float ult = 0.0f;
    float lrs = 0.0f;
    float lrt = 0.0f;
    uint8_t masks = 0;
    uint8_t maskt = 0;
    uint8_t cms = 0;
    uint8_t cmt = 0;
    float h_byte_scale = 1.0f;
    float v_pixel_scale = 1.0f;
};

// Portable import-dimension planner shared by the raw texture importers and
// the texture cache key. It mirrors the importer's effective-line selection,
// format pixel packing, CI horizontal byte scale, and clamp/mask/pyramid trim.
inline N64TmemImportDimensions n64_plan_import_dimensions(const N64ImportDimensionParams& p) {
    const uint32_t line =
        ((p.line_size_bytes != p.size_bytes ||
          p.full_image_line_size_bytes != p.size_bytes) && p.line_size_bytes > 0)
            ? p.line_size_bytes
            : p.fallback_line_size_bytes;
    uint32_t width = 0;
    uint32_t height = 0;
    auto set_from_line = [&](uint32_t widthMul, uint32_t widthDiv) {
        const uint32_t base = widthDiv != 0 ? line / widthDiv : 0u;
        width = base * widthMul;
        height = line > 0 ? p.size_bytes / line : 0u;
    };
    switch (p.fmt) {
        case G_IM_FMT_RGBA:
            if (p.siz == G_IM_SIZ_16b) {
                set_from_line(1, 2);
            } else if (p.siz == G_IM_SIZ_32b) {
                set_from_line(1, 4);
            }
            break;
        case G_IM_FMT_IA:
            if (p.siz == G_IM_SIZ_4b) {
                set_from_line(2, 1);
            } else if (p.siz == G_IM_SIZ_8b) {
                set_from_line(1, 1);
            } else if (p.siz == G_IM_SIZ_16b) {
                set_from_line(1, 2);
            }
            break;
        case G_IM_FMT_I:
            if (p.siz == G_IM_SIZ_4b) {
                set_from_line(2, 1);
            } else if (p.siz == G_IM_SIZ_8b) {
                set_from_line(1, 1);
            }
            break;
        case G_IM_FMT_CI:
            if (p.siz == G_IM_SIZ_4b || p.siz == G_IM_SIZ_8b) {
                const uint32_t scaledLine = n64_scale_ci_line_bytes(line, p.h_byte_scale);
                width = p.siz == G_IM_SIZ_4b ? scaledLine * 2u : scaledLine;
                height = scaledLine > 0 ? p.size_bytes / scaledLine : 0u;
            } else if (p.siz == G_IM_SIZ_16b) {
                set_from_line(1, 2);
            } else if (p.siz == G_IM_SIZ_32b) {
                set_from_line(1, 4);
            }
            break;
        default:
            break;
    }
    if (width == 0 || height == 0) {
        return {};
    }
    const uint32_t tile_w = n64_get_tile_size_from_coordinates(p.uls, p.lrs);
    const uint32_t tile_h = n64_get_tile_size_from_coordinates(p.ult, p.lrt);
    return n64_tmem_trim_import_dimensions(width, height, tile_w, tile_h, p.masks, p.maskt,
                                           p.cms, p.cmt, p.h_byte_scale, p.v_pixel_scale);
}

inline uint8_t n64_scale_5_8(uint32_t value) {
    return static_cast<uint8_t>(((value)*0xFF) / 0x1F);
}

// Source identity used to detect resolution changes for a shader texture slot.
struct N64TmemSourceKey {
    bool found = false;
    int region_index = -1;
    uint64_t generation = 0;
    uint8_t resolution = 0;
    bool interior_level = false;
    uint32_t level_offset_bytes = 0;
    uint32_t layout_width = 0;
    uint32_t layout_height = 0;
    uint32_t layout_row_bytes = 0;
    uint32_t layout_level_bytes = 0;
};

inline N64TmemSourceKey n64_tmem_make_source_key(const N64TmemResolution& res, const N64TmemRegionTable& table) {
    N64TmemSourceKey key{};
    key.found = res.found;
    key.region_index = res.region_index;
    key.resolution = res.resolution;
    key.interior_level = res.interior_level;
    key.level_offset_bytes = res.level_offset_bytes;
    key.layout_width = res.layout.width;
    key.layout_height = res.layout.height;
    key.layout_row_bytes = res.layout.row_bytes;
    key.layout_level_bytes = res.layout.level_bytes;
    if (res.region_index >= 0 && res.region_index < N64_TMEM_MAX_LOADED_REGIONS &&
        table.regions[res.region_index].valid) {
        key.generation = table.regions[res.region_index].generation;
    }
    return key;
}

inline bool n64_tmem_source_key_equal(const N64TmemSourceKey& a, const N64TmemSourceKey& b) {
    return a.found == b.found && a.region_index == b.region_index && a.generation == b.generation &&
           a.resolution == b.resolution && a.interior_level == b.interior_level &&
           a.level_offset_bytes == b.level_offset_bytes && a.layout_width == b.layout_width &&
           a.layout_height == b.layout_height && a.layout_row_bytes == b.layout_row_bytes &&
           a.layout_level_bytes == b.layout_level_bytes;
}

inline bool n64_tmem_needs_import(bool textures_changed, const N64TmemSourceKey& current, bool last_valid,
                                  const N64TmemSourceKey& last) {
    if (textures_changed) {
        return true;
    }
    // Source-identity invalidation also catches eviction, span shrink and
    // fallback changes that the covering-index check cannot see.
    return current.found && (!last_valid || !n64_tmem_source_key_equal(current, last));
}

// Plan the scalar import view for a resolved tile payload. The interpreter copies
// these fields into its non-owning LoadedTextureView.
struct N64TmemViewPlanParams {
    bool hd_scaled = false;
    bool has_addr = false;
    uint32_t payload_size_bytes = 0;
    uint32_t payload_line_size_bytes = 0;
    uint32_t payload_full_line_size_bytes = 0;
    uint32_t payload_orig_size_bytes = 0;
    uint32_t tile_line_size_bytes = 0;
};

struct N64TmemViewPlan {
    bool found = false;
    bool interior_level = false;
    bool apply_address_offset = false;
    uint32_t level_offset_bytes = 0;
    uint32_t line_size_bytes = 0;
    uint32_t full_image_line_size_bytes = 0;
    uint32_t size_bytes = 0;
    uint32_t orig_size_bytes = 0;
    uint32_t fallback_line_size_bytes = 0;
};

inline N64TmemViewPlan n64_tmem_make_view_plan(const N64TmemResolution& res, const N64TmemViewPlanParams& p) {
    N64TmemViewPlan plan{};
    plan.found = res.found;
    plan.line_size_bytes = p.payload_line_size_bytes;
    plan.full_image_line_size_bytes = p.payload_full_line_size_bytes;
    plan.size_bytes = p.payload_size_bytes;
    plan.orig_size_bytes = p.payload_orig_size_bytes;
    plan.fallback_line_size_bytes = p.tile_line_size_bytes;
    if (res.found && res.interior_level && !p.hd_scaled) {
        plan.interior_level = true;
        plan.level_offset_bytes = res.level_offset_bytes;
        plan.line_size_bytes = res.layout.row_bytes;
        plan.full_image_line_size_bytes = res.layout.row_bytes;
        plan.size_bytes = res.layout.level_bytes;
        plan.orig_size_bytes = res.layout.level_bytes;
        plan.fallback_line_size_bytes = res.layout.row_bytes;
        plan.apply_address_offset = p.has_addr;
    }
    return plan;
}

// Tri/UV normalization sizing for GfxSpTri1's texture slots.
struct N64TmemTriSizeParams {
    bool interior_level = false;
    uint32_t loaded_line_size_bytes = 0;
    uint32_t loaded_size_bytes = 0;
    uint32_t loaded_full_line_size_bytes = 0;
    uint32_t loaded_orig_size_bytes = 0;
    uint32_t fallback_line_size_bytes = 0;
    uint32_t tile_line_size_bytes = 0;
    uint8_t tile_siz = 0;
    uint8_t cms = 0;
    uint8_t cmt = 0;
    uint8_t masks = 0;
    uint8_t maskt = 0;
    float uls = 0.0f;
    float ult = 0.0f;
    float lrs = 0.0f;
    float lrt = 0.0f;
    float h_byte_scale = 1.0f;
    float v_pixel_scale = 1.0f;
};

struct N64TmemTriTextureSizes {
    uint32_t width = 1;
    uint32_t height = 1;
    uint32_t width2 = 0;
    uint32_t height2 = 0;
};

inline N64TmemTriTextureSizes n64_tmem_compute_tri_texture_sizes(const N64TmemTriSizeParams& p) {
    N64TmemTriTextureSizes out{};
    const uint32_t loaded_line_size = p.loaded_line_size_bytes;
    const uint32_t loaded_size = p.loaded_size_bytes;
    const uint32_t loaded_full_line = p.loaded_full_line_size_bytes;
    uint32_t tex_size_bytes = 0;
    uint32_t line_size = 0;
    const bool usesLoadedSizes =
        p.interior_level ||
        ((loaded_line_size != loaded_size || loaded_full_line != loaded_size) && loaded_line_size > 0);
    if (usesLoadedSizes) {
        const uint32_t fallback_line =
            p.interior_level ? p.fallback_line_size_bytes : p.tile_line_size_bytes;
        line_size = n64_get_effective_line_size(loaded_line_size, loaded_full_line, loaded_size, fallback_line);
        tex_size_bytes = loaded_size;
    } else {
        line_size = p.tile_line_size_bytes;
        tex_size_bytes = p.loaded_orig_size_bytes;
        // RGBA32: texture_tile stores TMEM-interleaved stride (half of actual DRAM stride).
        if (p.tile_siz == G_IM_SIZ_32b) {
            line_size *= 2;
        }
    }
    if (line_size == 0) {
        line_size = 1;
    }
    uint32_t tex_height = tex_size_bytes / line_size;
    switch (p.tile_siz) {
        case G_IM_SIZ_4b:
            line_size <<= 1;
            break;
        case G_IM_SIZ_8b:
            break;
        case G_IM_SIZ_16b:
            line_size /= G_IM_SIZ_16b_LINE_BYTES;
            break;
        case G_IM_SIZ_32b:
            line_size /= 4; // RGBA32: 4 bytes per pixel (line_size is now actual DRAM stride)
            break;
    }
    uint32_t tex_width = line_size;
    if (tex_width == 0) {
        tex_width = 1;
    }
    if (tex_height == 0) {
        tex_height = 1;
    }
    out.width2 = n64_get_tile_size_from_coordinates(p.uls, p.lrs);
    out.height2 = n64_get_tile_size_from_coordinates(p.ult, p.lrt);
    if (usesLoadedSizes) {
        const float hbs = p.h_byte_scale > 0.0f ? p.h_byte_scale : 1.0f;
        const float vps = p.v_pixel_scale > 0.0f ? p.v_pixel_scale : 1.0f;
        tex_width = static_cast<uint32_t>(std::lround(tex_width / hbs));
        tex_height = static_cast<uint32_t>(std::lround(tex_height / vps));
    }
    const N64TmemImportDimensions trimmed = n64_tmem_trim_import_dimensions(
        tex_width, tex_height, out.width2, out.height2, p.masks, p.maskt, p.cms, p.cmt,
        1.0f, 1.0f);
    out.width = trimmed.width;
    out.height = trimmed.height;
    return out;
}

inline bool n64_texture_upload_dimensions_valid(uint32_t width, uint32_t height, uint32_t max_texture_size) {
    return width > 0 && height > 0 && max_texture_size > 0 && width <= max_texture_size &&
           height <= max_texture_size;
}

// Raw byte span recorded for a LoadTile command, using the format's bits per texel.
inline uint32_t n64_tmem_load_tile_span_bytes(uint8_t siz, uint32_t tile_width, uint32_t tile_height) {
    uint64_t bytes_per_row = 0;
    switch (siz) {
        case G_IM_SIZ_4b:
            bytes_per_row = (static_cast<uint64_t>(tile_width) + 1ull) / 2ull;
            break;
        case G_IM_SIZ_8b:
            bytes_per_row = tile_width;
            break;
        case G_IM_SIZ_16b:
            bytes_per_row = static_cast<uint64_t>(tile_width) * 2ull;
            break;
        case G_IM_SIZ_32b:
            bytes_per_row = static_cast<uint64_t>(tile_width) * 4ull;
            break;
        default:
            bytes_per_row = tile_width;
            break;
    }
    const uint64_t total = bytes_per_row * tile_height;
    if (total > 0xFFFFFFFFull) {
        return 0;
    }
    return static_cast<uint32_t>(total);
}

// ImageRectangle tile geometry (RGBA8 view); rejects zero/negative/overflowing regions.
struct N64TmemImageRectRegion {
    uint32_t line_bytes = 0;
    uint32_t span_bytes = 0;
    bool valid = false;
};

inline N64TmemImageRectRegion n64_tmem_image_rect_region(int32_t w, int32_t h) {
    N64TmemImageRectRegion region{};
    if (w <= 0 || h <= 0) {
        return region;
    }
    const uint32_t line = static_cast<uint32_t>(w) << (G_IM_SIZ_8b >> 1);
    const uint64_t span = static_cast<uint64_t>(line) * static_cast<uint64_t>(h);
    if (line == 0 || span == 0 || span > 0xFFFFFFFFull) {
        return region;
    }
    region.line_bytes = line;
    region.span_bytes = static_cast<uint32_t>(span);
    region.valid = true;
    return region;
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
    const uint32_t widthBytes =
        n64_get_effective_line_size(p.line_size_bytes, p.full_image_line_size_bytes,
                                    p.size_bytes, p.fallback_line_size_bytes);
    N64ImportDimensionParams dimParams{};
    dimParams.fmt = G_IM_FMT_RGBA;
    dimParams.siz = G_IM_SIZ_16b;
    dimParams.size_bytes = p.size_bytes;
    dimParams.line_size_bytes = p.line_size_bytes;
    dimParams.full_image_line_size_bytes = p.full_image_line_size_bytes;
    dimParams.fallback_line_size_bytes = p.fallback_line_size_bytes;
    dimParams.uls = p.uls;
    dimParams.ult = p.ult;
    dimParams.lrs = p.lrs;
    dimParams.lrt = p.lrt;
    dimParams.masks = p.masks;
    dimParams.maskt = p.maskt;
    dimParams.cms = p.cms;
    dimParams.cmt = p.cmt;
    dimParams.h_byte_scale = p.h_byte_scale;
    dimParams.v_pixel_scale = p.v_pixel_scale;
    const N64TmemImportDimensions dims = n64_plan_import_dimensions(dimParams);
    const uint32_t width = dims.width;
    const uint32_t height = dims.height;

    // A single line of pixels should not equal the entire image (height == 1 non-withstanding).
    // Use the untrimmed row stride so a width clamp cannot corrupt the source stride.
    uint32_t fullImageLineSizeBytes = p.full_image_line_size_bytes;
    if (fullImageLineSizeBytes == p.size_bytes) {
        fullImageLineSizeBytes = widthBytes;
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
