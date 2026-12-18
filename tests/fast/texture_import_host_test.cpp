// Host regression for Fast3D TMEM loaded-region tracking and texture import.
//
// Synthetic fixtures only (no game ROM or extracted assets):
//   * one 0xAB8-byte RGBA16 mip chain loaded linearly at TMEM word 0
//     (32x32, 16x16, 8x8, 4x4, 2x2, 1x1 levels),
//   * one 16x32 I8 load at TMEM 0x180 exposed as a 32x32 I4 tile,
//   * one 8x16 I8 load at TMEM 0x1C0 exposed as a 16x16 I4 tile,
//   * six render tiles at TMEM words 0/0x100/0x140/0x150/0x154/0x156,
//   * one synthetic 32x192 I8 source image whose 16-bit LoadBlock loads
//     2048 texels (4096 bytes) at TMEM word 0 from source byte 0x400; an I8
//     render tile at TMEM word 0x100 resolves the 2048-byte interior view
//     (32x64 at row stride 32), with zero-mask and explicit-mask variants,
//   * one synthetic 4096-byte I4 source loaded as two 2048-byte regions at
//     TMEM 0 and 0x100; a 16x256 tile 0 and stale 32x32 tile 1 (Line=1 word)
//     at TMEM 0xC0..0xF0 resolve per-row line strides of 16 texels.
//
// The fixture is designed to catch:
//   * two-slot (tmem != 0) collapse where the 0x1C0 load shadows the mip chain,
//   * missing interior level offset/layout (16x16 level at byte 0x800),
//   * fallback slot loss when a tile's own slot is empty,
//   * RGBA16 stride drift (level 0 must decode 32x32 with a 32-texel stride),
//   * overwrite priority and bounded-region eviction,
//   * zero-mask interior tiles collapsing to 1x1 instead of clamping to their
//     explicit tile geometry (N64 Programming Manual 13.4.7/13.4.11).

#include "fast/n64_tmem.h"
#include "fast/texture_cache.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {

using namespace Fast;

int g_checks = 0;
int g_failures = 0;
int g_negative_control_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

template <typename A, typename B>
void CheckEq(A actual, B expected, const char* what) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s (expected %llu, got %llu)\n", what,
                     static_cast<unsigned long long>(expected),
                     static_cast<unsigned long long>(actual));
    }
}

bool PointerInRange(const uint8_t* ptr, const uint8_t* base, size_t size) {
    if (ptr == nullptr || base == nullptr) {
        return false;
    }
    const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t b = reinterpret_cast<uintptr_t>(base);
    return p >= b && p - b <= size;
}

uintptr_t ByteOffset(const uint8_t* base, const uint8_t* ptr) {
    return static_cast<uintptr_t>(reinterpret_cast<uintptr_t>(ptr) -
                                  reinterpret_cast<uintptr_t>(base));
}

struct Payload {
    uint32_t size_bytes = 0;
    uint32_t line_bytes = 0;
    uint32_t full_line_bytes = 0;
    uint32_t source_offset = 0;
};

N64TmemTileConfig MakeTile(uint16_t tmem, uint8_t fmt, uint8_t siz, uint8_t masks, uint8_t maskt,
                           uint32_t line_words, uint32_t width, uint32_t height) {
    N64TmemTileConfig tile{};
    tile.tmem = tmem;
    tile.fmt = fmt;
    tile.siz = siz;
    tile.masks = masks;
    tile.maskt = maskt;
    tile.line_size_bytes = line_words * 8;
    tile.tmem_index = tmem != 0 ? 1 : 0;
    tile.uls = 0.0f;
    tile.ult = 0.0f;
    tile.lrs = (width - 1) * 4.0f;
    tile.lrt = (height - 1) * 4.0f;
    return tile;
}

struct Fixture {
    N64TmemRegionTable table{};
    std::array<Payload, N64_TMEM_MAX_LOADED_REGIONS> payloads{};
    int water_index = -1;
    int sparkle_index = -1;
    int chain_index = -1;

    int RecordLoad(uint16_t base_word, uint32_t span_bytes, uint8_t legacy_slot, const Payload& payload) {
        const int index = n64_tmem_record_load(table, base_word, span_bytes, legacy_slot);
        if (index >= 0 && index < N64_TMEM_MAX_LOADED_REGIONS) {
            payloads[index] = payload;
        }
        return index;
    }
};

// Mirrors GfxDpLoadBlock's raw span computation for a 16b block load.
uint32_t LoadBlockRgba16Span(uint32_t lrs) {
    return (lrs + 1) * 2;
}

// Mirrors Interpreter::ResolveTextureSource view construction used by the
// format import helpers. The resolver exposes the interior-level layout; the
// legacy refactor baseline leaves those fields zero.
struct View {
    const uint8_t* addr = nullptr;
    uint32_t size_bytes = 0;
    uint32_t line_bytes = 0;
    uint32_t full_line_bytes = 0;
    uint32_t fallback_line_bytes = 0;
    uint32_t orig_size_bytes = 0;
    uint32_t level_offset_bytes = 0;
    bool interior_level = false;
    bool apply_address_offset = false;
};

View BuildView(const Fixture& fixture, const N64TmemTileConfig& tile, const N64TmemResolution& resolution,
               const uint8_t* chain, bool hd_scaled = false, bool has_addr = true) {
    View view{};
    view.fallback_line_bytes = tile.line_size_bytes;
    if (!resolution.found || resolution.region_index < 0 ||
        resolution.region_index >= N64_TMEM_MAX_LOADED_REGIONS) {
        return view;
    }
    const Payload& payload = fixture.payloads[resolution.region_index];
    N64TmemViewPlanParams params{};
    params.hd_scaled = hd_scaled;
    params.has_addr = has_addr;
    params.payload_size_bytes = payload.size_bytes;
    params.payload_line_size_bytes = payload.line_bytes;
    params.payload_full_line_size_bytes = payload.full_line_bytes;
    params.payload_orig_size_bytes = payload.size_bytes;
    params.tile_line_size_bytes = tile.line_size_bytes;
    const N64TmemViewPlan plan = n64_tmem_make_view_plan(resolution, params);
    view.addr = has_addr ? chain + payload.source_offset +
                                  (plan.apply_address_offset ? plan.level_offset_bytes : 0)
                         : nullptr;
    view.size_bytes = plan.size_bytes;
    view.line_bytes = plan.line_size_bytes;
    view.full_line_bytes = plan.full_image_line_size_bytes;
    view.fallback_line_bytes = plan.fallback_line_size_bytes;
    view.orig_size_bytes = plan.orig_size_bytes;
    view.level_offset_bytes = plan.level_offset_bytes;
    view.interior_level = plan.interior_level;
    view.apply_address_offset = plan.apply_address_offset;
    return view;
}

N64Rgba16ImportPlan PlanRgba16View(const View& view, const N64TmemTileConfig& tile) {
    N64Rgba16ImportParams params{};
    params.size_bytes = view.size_bytes;
    params.line_size_bytes = view.line_bytes;
    params.full_image_line_size_bytes = view.full_line_bytes;
    params.fallback_line_size_bytes = view.fallback_line_bytes;
    params.uls = tile.uls;
    params.ult = tile.ult;
    params.lrs = tile.lrs;
    params.lrt = tile.lrt;
    params.cms = 0; // G_TX_WRAP / G_TX_NOMIRROR
    params.cmt = 0;
    params.masks = tile.masks;
    params.maskt = tile.maskt;
    params.h_byte_scale = 1.0f;
    params.v_pixel_scale = 1.0f;
    return n64_plan_rgba16_import(params);
}

struct ExpectedLevel {
    uint16_t tmem;
    uint32_t offset;
    uint32_t width;
    uint32_t height;
    uint32_t row_bytes;
    uint32_t level_bytes;
    uint16_t texel;
};

// RGBA16 texel patterns (r5 g5 b5 a1) unique per mip level.
constexpr std::array<ExpectedLevel, 6> kChainLevels = {{
    { 0x000, 0x000, 32, 32, 64, 2048, 0xF800 }, // red, opaque=0
    { 0x100, 0x800, 16, 16, 32, 512, 0x07C0 },  // green
    { 0x140, 0xA00, 8, 8, 16, 128, 0x003E },    // blue
    { 0x150, 0xA80, 4, 4, 8, 32, 0x8421 },      // mid grey + alpha
    { 0x154, 0xAA0, 2, 2, 4, 8, 0xF801 },       // red + alpha
    { 0x156, 0xAB0, 1, 1, 2, 2, 0x07C1 },       // green + alpha
}};

void WriteTexel(std::vector<uint8_t>& buffer, uint32_t offset, uint16_t texel) {
    buffer[offset] = static_cast<uint8_t>(texel >> 8);
    buffer[offset + 1] = static_cast<uint8_t>(texel & 0xFF);
}

std::vector<uint8_t> MakeSyntheticChain() {
    std::vector<uint8_t> chain(0xAB8, 0);
    for (const auto& level : kChainLevels) {
        for (uint32_t i = 0; i < level.level_bytes; i += 2) {
            WriteTexel(chain, level.offset + i, level.texel);
        }
    }
    // Gap between the 2x2 level and the 1x1 level, and trailing bytes.
    for (uint32_t i = 0xAA8; i < 0xAB0; i += 2) {
        WriteTexel(chain, i, 0xBEEF);
    }
    for (uint32_t i = 0xAB2; i < 0xAB8; i += 2) {
        WriteTexel(chain, i, 0xCAFE);
    }
    return chain;
}

uint32_t ExpectedRgba(uint16_t texel, int channel) {
    uint8_t a = texel & 1;
    uint32_t r = texel >> 11;
    uint32_t g = (texel >> 6) & 0x1f;
    uint32_t b = (texel >> 1) & 0x1f;
    if (channel == 0) return n64_scale_5_8(r);
    if (channel == 1) return n64_scale_5_8(g);
    if (channel == 2) return n64_scale_5_8(b);
    return a ? 255 : 0;
}

void SetupWorldCellFixture(Fixture& fixture) {
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    // Prologue: 16x32 I8 load at TMEM 0x180, 8x16 I8 load at TMEM 0x1C0.
    fixture.water_index = fixture.RecordLoad(0x0180, 16 * 32, 1, Payload{ 512, 16, 16 });
    fixture.sparkle_index = fixture.RecordLoad(0x01C0, 8 * 16, 1, Payload{ 128, 8, 8 });
    // Cell texture chain: RGBA16 LoadBlock lrs=1372 at TMEM 0.
    fixture.chain_index = fixture.RecordLoad(0x0000, LoadBlockRgba16Span(1372), 0, Payload{ 2746, 2746, 2746 });
}

void TestWorldCellMipChainResolution() {
    Fixture fixture{};
    SetupWorldCellFixture(fixture);
    const int expected_chain = fixture.chain_index;

    for (size_t i = 0; i < kChainLevels.size(); ++i) {
        const auto& level = kChainLevels[i];
        const N64TmemTileConfig tile = MakeTile(level.tmem, G_IM_FMT_RGBA, G_IM_SIZ_16b, static_cast<uint8_t>(5 - i),
                                                static_cast<uint8_t>(5 - i), i == 0 ? 8u : (i == 1 ? 4u : (i == 2 ? 2u : 1u)),
                                                level.width, level.height);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found, "chain tile resolves a loaded region");
        Check(res.region_index >= 0 && res.region_index < N64_TMEM_MAX_LOADED_REGIONS, "resolved region index in range");
        if (res.region_index >= 0 && res.region_index < N64_TMEM_MAX_LOADED_REGIONS) {
            const N64TmemRegion& region = fixture.table.regions[res.region_index];
            Check(region.base_word == 0, "chain tile resolves the TMEM-0 chain region");
            Check(region.span_bytes == 2746, "chain tile resolves the 2746-byte chain span");
            Check(res.region_index == expected_chain, "chain region index matches load");
        }
        Check(res.level_offset_bytes == level.offset, "chain level byte offset from TMEM word delta");
        Check(res.interior_level == (i != 0), "only nonzero TMEM offsets use interior level layout");
        Check(res.layout.width == level.width, "chain level width");
        Check(res.layout.height == level.height, "chain level height");
        Check(res.layout.row_bytes == level.row_bytes, "chain level row stride bytes");
        Check(res.layout.level_bytes == level.level_bytes, "chain level byte size");
    }

    // The prologue loads must resolve independently and must not shadow the chain.
    const N64TmemTileConfig water_tile = MakeTile(0x0180, G_IM_FMT_I, G_IM_SIZ_4b, 5, 5, 2, 32, 32);
    const N64TmemTileConfig sparkle_tile = MakeTile(0x01C0, G_IM_FMT_I, G_IM_SIZ_4b, 4, 4, 1, 16, 16);
    const N64TmemResolution water = n64_tmem_resolve_tile(fixture.table, water_tile);
    const N64TmemResolution sparkle = n64_tmem_resolve_tile(fixture.table, sparkle_tile);
    Check(water.found && water.region_index >= 0, "water tile resolves");
    if (water.region_index >= 0) {
        Check(fixture.table.regions[water.region_index].base_word == 0x0180, "water tile resolves TMEM 0x180");
        Check(fixture.table.regions[water.region_index].span_bytes == 512, "water region span is 512 bytes");
    }
    Check(sparkle.found && sparkle.region_index >= 0, "sparkle tile resolves");
    if (sparkle.region_index >= 0) {
        Check(fixture.table.regions[sparkle.region_index].base_word == 0x01C0,
              "sparkle tile resolves TMEM 0x1C0");
        Check(fixture.table.regions[sparkle.region_index].span_bytes == 128, "sparkle region span is 128 bytes");
    }
    Check(water.region_index != sparkle.region_index, "prologue regions coexist");
    Check(water.region_index == fixture.water_index && sparkle.region_index == fixture.sparkle_index,
          "prologue tiles resolve their own regions");
    Check(water.region_index != expected_chain && sparkle.region_index != expected_chain,
          "prologue regions do not replace the chain region");
}

void TestRgba16MipDecodeAndStride() {
    Fixture fixture{};
    SetupWorldCellFixture(fixture);
    const std::vector<uint8_t> chain = MakeSyntheticChain();
    std::vector<uint8_t> upload(32 * 32 * 4, 0);

    for (size_t i = 0; i < kChainLevels.size(); ++i) {
        const auto& level = kChainLevels[i];
        const uint8_t mask = static_cast<uint8_t>(5 - i);
        const N64TmemTileConfig tile = MakeTile(level.tmem, G_IM_FMT_RGBA, G_IM_SIZ_16b, mask, mask,
                                                i == 0 ? 8u : (i == 1 ? 4u : (i == 2 ? 2u : 1u)), level.width,
                                                level.height);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        const View view = BuildView(fixture, tile, res, chain.data());
        const N64Rgba16ImportPlan plan = PlanRgba16View(view, tile);
        Check(plan.width == level.width, "RGBA16 plan width matches mip level");
        Check(plan.height == level.height, "RGBA16 plan height matches mip level");
        Check(plan.stride_texels == level.width, "RGBA16 plan row stride matches level width");
        Check(view.size_bytes == (i == 0 ? 2746u : level.level_bytes), "RGBA16 view size matches import source");

        const bool planOk = plan.width == level.width && plan.height == level.height &&
                            plan.stride_texels == level.width;
        if (planOk) {
            std::fill(upload.begin(), upload.end(), 0);
            n64_decode_rgba16_texels(view.addr, plan, upload.data());
            bool pixels_ok = true;
            for (uint32_t p = 0; p < plan.width * plan.height; ++p) {
                for (int c = 0; c < 4; ++c) {
                    if (upload[4 * p + c] != ExpectedRgba(level.texel, c)) {
                        pixels_ok = false;
                    }
                }
            }
            Check(pixels_ok, "RGBA16 decoded pixels match the selected mip level");
        } else {
            Check(false, "RGBA16 decoded pixels match the selected mip level (plan invalid)");
        }
    }
}

void TestFallbackPreservation() {
    Fixture fixture{};
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    const int loaded = fixture.RecordLoad(0x0000, 64, 0, Payload{ 64, 8, 8 });
    const N64TmemTileConfig stray_tile = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 2, 2, 2, 4, 4);
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, stray_tile);
    Check(res.found, "empty tile slot falls back to the loaded slot");
    Check(res.resolution == 2, "other-slot fallback is classified");
    Check(res.region_index == loaded, "fallback resolves the loaded region");
    Check(res.region_index >= 0 && res.region_index < N64_TMEM_MAX_LOADED_REGIONS &&
              fixture.table.regions[res.region_index].valid,
          "fallback payload region is valid");
    Check(res.level_offset_bytes == 0 && !res.interior_level, "fallback uses the whole loaded region");

    // Same-legacy-slot fallback when the tile TMEM lies outside the loaded span.
    Fixture own_fixture{};
    n64_tmem_reset(own_fixture.table);
    own_fixture.payloads.fill({});
    const int own_loaded = own_fixture.RecordLoad(0x0180, 512, 1, Payload{ 512, 16, 16 });
    const N64TmemTileConfig own_tile = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 4, 16, 16);
    const N64TmemResolution own_res = n64_tmem_resolve_tile(own_fixture.table, own_tile);
    Check(own_res.found, "same-slot legacy fallback resolves");
    Check(own_res.resolution == 1, "same-slot fallback is classified separately");
    Check(own_res.region_index == own_loaded, "same-slot fallback preserving payload region");
    Check(own_res.level_offset_bytes == 0 && !own_res.interior_level, "same-slot fallback has no level offset");
}

void TestRegionPriorityAndBoundedTable() {
    Fixture fixture{};
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    const int chain = fixture.RecordLoad(0x0000, 2746, 0, Payload{ 2746, 2746, 2746 });
    const int override_region = fixture.RecordLoad(0x0100, 64, 1, Payload{ 64, 8, 8 });

    const N64TmemTileConfig tile1 = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 4, 16, 16);
    const N64TmemResolution res1 = n64_tmem_resolve_tile(fixture.table, tile1);
    Check(res1.found && res1.region_index == override_region, "newer covering region wins at its exact base");
    Check(res1.level_offset_bytes == 0 && !res1.interior_level, "exact base override has no interior offset");

    const N64TmemTileConfig tile0 = MakeTile(0x0000, G_IM_FMT_RGBA, G_IM_SIZ_16b, 5, 5, 8, 32, 32);
    const N64TmemResolution res0 = n64_tmem_resolve_tile(fixture.table, tile0);
    Check(res0.found && res0.region_index == chain, "older chain region still resolves outside the override span");

    const N64TmemTileConfig tile2 = MakeTile(0x0140, G_IM_FMT_RGBA, G_IM_SIZ_16b, 3, 3, 2, 8, 8);
    const N64TmemResolution res2 = n64_tmem_resolve_tile(fixture.table, tile2);
    Check(res2.found && res2.region_index == chain, "lower mip still resolves the chain region");
    Check(res2.level_offset_bytes == 0xA00, "lower mip offset from chain base");
    Check(res2.layout.width == 8 && res2.layout.height == 8, "lower mip layout dims");

    // Repeated loads of the same base must reuse an entry instead of consuming capacity.
    Fixture repeat{};
    n64_tmem_reset(repeat.table);
    for (int i = 0; i < 40; ++i) {
        repeat.RecordLoad(0x0000, 2746, 0, Payload{ 2746, 2746, 2746 });
    }
    int valid_after_repeat = 0;
    for (const auto& region : repeat.table.regions) {
        if (region.valid) ++valid_after_repeat;
    }
    Check(valid_after_repeat == 1, "same-base reload reuses one region entry");

    // Distinct bases are bounded by N64_TMEM_MAX_LOADED_REGIONS and evict the oldest.
    Fixture bounded{};
    n64_tmem_reset(bounded.table);
    for (int i = 0; i < N64_TMEM_MAX_LOADED_REGIONS + 4; ++i) {
        const uint16_t base = static_cast<uint16_t>(0x20 * i); // 0x20 words = 256 bytes stride
        bounded.RecordLoad(base, 64, static_cast<uint8_t>(i & 1), Payload{ 64, 8, 8 });
    }
    int valid_bounded = 0;
    for (const auto& region : bounded.table.regions) {
        if (region.valid) ++valid_bounded;
    }
    Check(valid_bounded <= N64_TMEM_MAX_LOADED_REGIONS, "region table stays bounded");
    Check(valid_bounded == N64_TMEM_MAX_LOADED_REGIONS, "region table fills to its bound");
    Check(n64_tmem_find_covering(bounded.table, 0x0000) == -1, "oldest region evicted after overflow");
    const uint16_t newest_base = static_cast<uint16_t>(0x20 * (N64_TMEM_MAX_LOADED_REGIONS + 3));
    const int newest = n64_tmem_find_covering(bounded.table, newest_base);
    Check(newest >= 0 && bounded.table.regions[newest].base_word == newest_base, "newest region retained");
}

void TestLevelLayoutFormats() {
    struct FormatCase {
        uint8_t fmt;
        uint8_t siz;
        uint8_t masks;
        uint8_t maskt;
        uint32_t width;
        uint32_t height;
        uint32_t row_bytes;
        uint32_t level_bytes;
    };
    const std::array<FormatCase, 12> cases = {{
        { G_IM_FMT_RGBA, G_IM_SIZ_16b, 3, 3, 8, 8, 16, 128 },
        { G_IM_FMT_RGBA, G_IM_SIZ_32b, 2, 2, 4, 4, 16, 64 },
        { G_IM_FMT_IA, G_IM_SIZ_4b, 2, 2, 4, 4, 2, 8 },
        { G_IM_FMT_IA, G_IM_SIZ_8b, 3, 3, 8, 8, 8, 64 },
        { G_IM_FMT_IA, G_IM_SIZ_16b, 2, 2, 4, 4, 8, 32 },
        { G_IM_FMT_I, G_IM_SIZ_4b, 2, 2, 4, 4, 2, 8 },
        { G_IM_FMT_I, G_IM_SIZ_8b, 3, 3, 8, 8, 8, 64 },
        { G_IM_FMT_CI, G_IM_SIZ_4b, 4, 3, 16, 8, 8, 64 },
        { G_IM_FMT_CI, G_IM_SIZ_8b, 3, 3, 8, 8, 8, 64 },
        { G_IM_FMT_CI, G_IM_SIZ_16b, 2, 2, 4, 4, 8, 32 },
        { G_IM_FMT_CI, G_IM_SIZ_32b, 1, 1, 2, 2, 8, 16 },
        { G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, 0, 1, 1, 2, 2 },
    }};
    for (const auto& c : cases) {
        Fixture fixture{};
        n64_tmem_reset(fixture.table);
        fixture.payloads.fill({});
        fixture.RecordLoad(0x0000, 8192, 0, Payload{ 8192, 8192, 8192 });
        const N64TmemTileConfig tile = MakeTile(0x0200, c.fmt, c.siz, c.masks, c.maskt, 1, c.width, c.height);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found, "format level resolves");
        Check(res.level_offset_bytes == 0x0200 * 8, "format level offset from TMEM delta");
        Check(res.layout.width == c.width, "format level width");
        Check(res.layout.height == c.height, "format level height");
        Check(res.layout.row_bytes == c.row_bytes, "format level row bytes");
        Check(res.layout.level_bytes == c.level_bytes, "format level byte size");
    }
}

void TestFailClosedWithoutLoad() {
    N64TmemRegionTable empty{};
    n64_tmem_reset(empty);
    const N64TmemTileConfig tile = MakeTile(0x0000, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 4, 16, 16);
    const N64TmemResolution res = n64_tmem_resolve_tile(empty, tile);
    Check(!res.found, "empty table resolves no source");
    Check(res.region_index == -1, "empty table leaves region index unset");
    Check(res.layout.width == 0 && res.layout.height == 0 && res.level_offset_bytes == 0,
          "empty table leaves layout unset");
}

void TestTriTextureSizingInteriorLevels() {
    Fixture fixture{};
    SetupWorldCellFixture(fixture);
    const auto check_level = [&](const N64TmemTileConfig& tile, uint32_t expectedW, uint32_t expectedH,
                                 const char* label) {
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, label);
        const Payload& payload = fixture.payloads[res.region_index];
        N64TmemViewPlanParams viewParams{};
        viewParams.hd_scaled = false;
        viewParams.has_addr = true;
        viewParams.payload_size_bytes = payload.size_bytes;
        viewParams.payload_line_size_bytes = payload.line_bytes;
        viewParams.payload_full_line_size_bytes = payload.full_line_bytes;
        viewParams.payload_orig_size_bytes = payload.size_bytes;
        viewParams.tile_line_size_bytes = tile.line_size_bytes;
        const N64TmemViewPlan view = n64_tmem_make_view_plan(res, viewParams);
        N64TmemTriSizeParams params{};
        params.interior_level = view.interior_level;
        params.loaded_line_size_bytes = view.line_size_bytes;
        params.loaded_size_bytes = view.size_bytes;
        params.loaded_full_line_size_bytes = view.full_image_line_size_bytes;
        params.loaded_orig_size_bytes = view.orig_size_bytes;
        params.fallback_line_size_bytes = view.fallback_line_size_bytes;
        params.tile_line_size_bytes = tile.line_size_bytes;
        params.tile_siz = tile.siz;
        params.cms = 0;
        params.cmt = 0;
        params.masks = tile.masks;
        params.maskt = tile.maskt;
        params.uls = tile.uls;
        params.ult = tile.ult;
        params.lrs = tile.lrs;
        params.lrt = tile.lrt;
        params.h_byte_scale = 1.0f;
        params.v_pixel_scale = 1.0f;
        const N64TmemTriTextureSizes sizes = n64_tmem_compute_tri_texture_sizes(params);
        Check(sizes.width == expectedW, "interior level tri width");
        Check(sizes.height == expectedH, "interior level tri height");
        Check(sizes.height != 0, "interior level tri height is nonzero (no UV divide by zero)");
    };

    // 1x1 level at TMEM word 0x156 with tile line 8 bytes (SSSV level 5).
    check_level(MakeTile(0x0156, G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, 0, 1, 1, 1), 1, 1,
                "1x1 interior mip level resolves");
    // 2x1 single-row interior level (row_bytes 4, level_bytes 4, tile line 8).
    check_level(MakeTile(0x0156, G_IM_FMT_RGBA, G_IM_SIZ_16b, 1, 0, 1, 2, 1), 2, 1,
                "2x1 single-row interior mip level resolves");

    // Legacy control: exact-base 32x32 chain level keeps its 32x32 tri size.
    const N64TmemTileConfig tile0 = MakeTile(0x0000, G_IM_FMT_RGBA, G_IM_SIZ_16b, 5, 5, 8, 32, 32);
    const N64TmemResolution res0 = n64_tmem_resolve_tile(fixture.table, tile0);
    const Payload& payload0 = fixture.payloads[res0.region_index];
    N64TmemViewPlanParams viewParams{};
    viewParams.has_addr = true;
    viewParams.payload_size_bytes = payload0.size_bytes;
    viewParams.payload_line_size_bytes = payload0.line_bytes;
    viewParams.payload_full_line_size_bytes = payload0.full_line_bytes;
    viewParams.payload_orig_size_bytes = payload0.size_bytes;
    viewParams.tile_line_size_bytes = tile0.line_size_bytes;
    const N64TmemViewPlan view0 = n64_tmem_make_view_plan(res0, viewParams);
    N64TmemTriSizeParams params0{};
    params0.interior_level = view0.interior_level;
    params0.loaded_line_size_bytes = view0.line_size_bytes;
    params0.loaded_size_bytes = view0.size_bytes;
    params0.loaded_full_line_size_bytes = view0.full_image_line_size_bytes;
    params0.loaded_orig_size_bytes = view0.orig_size_bytes;
    params0.fallback_line_size_bytes = view0.fallback_line_size_bytes;
    params0.tile_line_size_bytes = tile0.line_size_bytes;
    params0.tile_siz = tile0.siz;
    params0.masks = tile0.masks;
    params0.maskt = tile0.maskt;
    params0.uls = tile0.uls;
    params0.ult = tile0.ult;
    params0.lrs = tile0.lrs;
    params0.lrt = tile0.lrt;
    const N64TmemTriTextureSizes sizes0 = n64_tmem_compute_tri_texture_sizes(params0);
    Check(sizes0.width == 32 && sizes0.height == 32, "exact-base chain level tri size stays 32x32");
}

void TestPartialRowFailClosed() {
    Fixture fixture{};
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    fixture.RecordLoad(0x0000, 20, 0, Payload{ 20, 8, 8 });
    // Tile at TMEM word 1 (byte offset 0x8) uses an 8x8 RGBA16 mask layout
    // (row_bytes 16) while only 12 bytes remain in the region span.
    const N64TmemTileConfig tile = MakeTile(0x0001, G_IM_FMT_RGBA, G_IM_SIZ_16b, 3, 3, 2, 8, 8);
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
    Check(!res.found, "partial-row interior level fails closed");
    Check(res.region_index == -1, "partial-row failure leaves region index unset");
    Check(!res.interior_level && res.level_bytes == 0, "partial-row failure clears interior layout");

    // One whole row remains (offset 8, span 24 -> remaining 16 == row_bytes).
    Fixture rowFixture{};
    n64_tmem_reset(rowFixture.table);
    rowFixture.payloads.fill({});
    rowFixture.RecordLoad(0x0000, 24, 0, Payload{ 24, 8, 8 });
    const N64TmemResolution rowRes = n64_tmem_resolve_tile(rowFixture.table, tile);
    Check(rowRes.found && rowRes.interior_level, "whole-row remainder resolves");
    Check(rowRes.level_bytes == 16 && rowRes.layout.level_bytes == 16, "whole-row remainder clamps to one row");
    Check(rowRes.layout.row_bytes == 16, "whole-row remainder keeps row stride");
    CheckEq(rowRes.layout.height, 1u, "whole-row remainder clamps layout height to one row");

    Check(!n64_texture_upload_dimensions_valid(0, 1, 4096), "zero width upload rejected");
    Check(!n64_texture_upload_dimensions_valid(1, 0, 4096), "zero height upload rejected");
    Check(n64_texture_upload_dimensions_valid(4096, 4096, 4096), "max texture size accepted");
    Check(!n64_texture_upload_dimensions_valid(4097, 32, 4096), "oversized width upload rejected");
    Check(!n64_texture_upload_dimensions_valid(32, 4097, 4096), "oversized height upload rejected");
}

void TestSourceKeyInvalidation() {
    N64TmemRegionTable table{};
    n64_tmem_reset(table);
    n64_tmem_record_load(table, 0x0000, 64, 0);
    const N64TmemTileConfig tile0 = MakeTile(0x0000, G_IM_FMT_RGBA, G_IM_SIZ_16b, 2, 2, 2, 4, 4);
    const N64TmemResolution baseline = n64_tmem_resolve_tile(table, tile0);
    const N64TmemSourceKey key0 = n64_tmem_make_source_key(baseline, table);
    Check(baseline.found && key0.found, "baseline source key found");
    Check(!n64_tmem_needs_import(false, key0, true, key0), "unchanged source does not import");
    Check(n64_tmem_needs_import(true, key0, true, key0), "explicit invalidation still imports");

    // Eviction: fill the 16-entry table, then add a 17th region so the tile's
    // original region is evicted and resolution falls back to another slot.
    N64TmemRegionTable evict{};
    n64_tmem_reset(evict);
    n64_tmem_record_load(evict, 0x0000, 64, 0);
    for (int i = 1; i <= N64_TMEM_MAX_LOADED_REGIONS; ++i) {
        n64_tmem_record_load(evict, static_cast<uint16_t>(0x10 * i), 64, 1);
    }
    const N64TmemResolution evictedRes = n64_tmem_resolve_tile(evict, tile0);
    const N64TmemSourceKey evictedKey = n64_tmem_make_source_key(evictedRes, evict);
    Check(evictedRes.found && evictedRes.resolution == 2, "evicted tile resolves another slot fallback");
    Check(!n64_tmem_source_key_equal(key0, evictedKey), "eviction changes the source key");
    Check(n64_tmem_needs_import(false, evictedKey, true, key0),
          "eviction invalidates a previously imported shader slot");

    // Same-base reload with a smaller span: interior level no longer covered.
    N64TmemRegionTable shrink{};
    n64_tmem_reset(shrink);
    n64_tmem_record_load(shrink, 0x0000, 2746, 0);
    const N64TmemTileConfig tile1 = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 4, 16, 16);
    const N64TmemResolution beforeShrink = n64_tmem_resolve_tile(shrink, tile1);
    const N64TmemSourceKey shrinkKey = n64_tmem_make_source_key(beforeShrink, shrink);
    Check(beforeShrink.found && beforeShrink.interior_level, "interior level initially resolves");
    n64_tmem_record_load(shrink, 0x0000, 64, 0);
    const N64TmemResolution afterShrink = n64_tmem_resolve_tile(shrink, tile1);
    const N64TmemSourceKey shrunkKey = n64_tmem_make_source_key(afterShrink, shrink);
    Check(afterShrink.found && afterShrink.resolution == 2 && !afterShrink.interior_level,
          "span shrink moves tile to fallback");
    Check(!n64_tmem_source_key_equal(shrinkKey, shrunkKey), "span shrink changes the source key");
    Check(n64_tmem_needs_import(false, shrunkKey, true, shrinkKey),
          "span shrink invalidates a previously imported shader slot");

    // Fallback change: new load in the fallback legacy slot changes source.
    N64TmemRegionTable fb{};
    n64_tmem_reset(fb);
    n64_tmem_record_load(fb, 0x0000, 64, 0);
    const N64TmemTileConfig stray = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 2, 2, 2, 4, 4);
    const N64TmemResolution fb0 = n64_tmem_resolve_tile(fb, stray);
    const N64TmemSourceKey fbKey0 = n64_tmem_make_source_key(fb0, fb);
    Check(fb0.found && fb0.resolution == 2, "initial fallback resolves other legacy slot");
    n64_tmem_record_load(fb, 0x0180, 512, 1);
    const N64TmemResolution fb1 = n64_tmem_resolve_tile(fb, stray);
    const N64TmemSourceKey fbKey1 = n64_tmem_make_source_key(fb1, fb);
    Check(fb1.found && fb1.resolution == 1, "new legacy-slot load changes fallback source");
    Check(!n64_tmem_source_key_equal(fbKey0, fbKey1), "fallback change alters the source key");
    Check(n64_tmem_needs_import(false, fbKey1, true, fbKey0),
          "fallback source change invalidates a previously imported shader slot");
}

void TestNullAddressUsablePredicate() {
    N64TmemRegionTable table{};
    n64_tmem_reset(table);
    const int nullRegion = n64_tmem_record_load(table, 0x0000, 2746, 0);
    const int otherRegion = n64_tmem_record_load(table, 0x0180, 512, 1);
    const N64TmemTileConfig tile = MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 4, 4, 4, 16, 16);
    bool usable[N64_TMEM_MAX_LOADED_REGIONS] = {};
    usable[otherRegion] = true;
    const N64TmemResolution res =
        n64_tmem_resolve_tile_if(table, tile, [&](int index) { return usable[index]; });
    Check(res.found && res.region_index == otherRegion, "null-address covering region is skipped");
    Check(res.resolution == 1 && !res.interior_level, "usable fallback region selected");
    Check(nullRegion != otherRegion, "distinct region indices");
}

void TestLoadTileSpan() {
    Check(n64_tmem_load_tile_span_bytes(G_IM_SIZ_4b, 16, 16) == 128, "4b LoadTile span is half of 8b bytes");
    Check(n64_tmem_load_tile_span_bytes(G_IM_SIZ_4b, 3, 3) == 6, "4b odd-width LoadTile span rounds up per row");
    Check(n64_tmem_load_tile_span_bytes(G_IM_SIZ_8b, 16, 16) == 256, "8b LoadTile span");
    Check(n64_tmem_load_tile_span_bytes(G_IM_SIZ_16b, 16, 16) == 512, "16b LoadTile span");
    Check(n64_tmem_load_tile_span_bytes(G_IM_SIZ_32b, 16, 16) == 1024, "32b LoadTile span");
}

void TestImageRectangleGeometry() {
    const N64TmemImageRectRegion valid = n64_tmem_image_rect_region(4, 4);
    Check(valid.valid && valid.line_bytes == 4 && valid.span_bytes == 16, "valid ImageRectangle geometry");
    const N64TmemImageRectRegion zeroW = n64_tmem_image_rect_region(0, 4);
    Check(!zeroW.valid && zeroW.span_bytes == 0, "zero-width ImageRectangle rejected");
    const N64TmemImageRectRegion zeroH = n64_tmem_image_rect_region(4, 0);
    Check(!zeroH.valid && zeroH.span_bytes == 0, "zero-height ImageRectangle rejected");
    const N64TmemImageRectRegion negW = n64_tmem_image_rect_region(-1, 4);
    Check(!negW.valid && negW.span_bytes == 0, "negative-width ImageRectangle rejected");
}

// --- Synthetic zero-mask I8 interior-tile fixture (S47-V03) -----------------
//
// The fixture is game-independent and represents the load/render geometry of
// an I8 particle texture:
//   * complete synthetic source image: 32x192 I8 (6144 bytes),
//   * 16-bit LoadBlock of 2048 texels (4096 bytes) at TMEM word 0 from
//     source byte offset 0x400 (the loaded TMEM region is source 0x400..0x13FF),
//   * I8 render tile at TMEM word 0x100 (= 0x800 bytes), line = 4 words
//     (32 bytes per row), masks=0/maskt=0, explicit tile size 32x128,
//   * the addressable interior tile is the remaining 2048 bytes after the
//     0x800 TMEM offset: 32x64 at row stride 32, starting at source 0xC00.
// The source byte at 0xC00 is zero (the old 1x1 collapse sampled only that
// byte); the rest of the interior view has deliberate deterministic content.

constexpr uint32_t kI8SourceImageWidth = 32;
constexpr uint32_t kI8SourceImageHeight = 192;
constexpr uint32_t kI8SourceImageBytes = kI8SourceImageWidth * kI8SourceImageHeight;
constexpr uint32_t kI8LoadSourceOffset = 0x400;
constexpr uint32_t kI8LoadTexels = 2048;
constexpr uint32_t kI8LoadBytes = kI8LoadTexels * 2; // 0x1000
constexpr uint32_t kI8RenderTmemWord = 0x100;
constexpr uint32_t kI8RenderTmemOffset = kI8RenderTmemWord * 8; // 0x800
constexpr uint32_t kI8ResolvedSourceOffset = kI8LoadSourceOffset + kI8RenderTmemOffset; // 0xC00
constexpr uint32_t kI8TileWidth = 32;
constexpr uint32_t kI8TileHeight = 128;
constexpr uint32_t kI8TileLineBytes = 4 * 8; // 32
constexpr uint32_t kI8InteriorRows = (kI8LoadBytes - kI8RenderTmemOffset) / kI8TileLineBytes; // 64
constexpr uint32_t kI8InteriorBytes = kI8InteriorRows * kI8TileLineBytes; // 2048

uint8_t ExpectedI8SourceByte(uint32_t index) {
    if (index == kI8ResolvedSourceOffset) {
        return 0;
    }
    const uint32_t row = index / kI8SourceImageWidth;
    const uint32_t col = index % kI8SourceImageWidth;
    return static_cast<uint8_t>((row * 11u + col * 3u + 7u) & 0xFFu);
}

std::vector<uint8_t> MakeSyntheticI8Source() {
    std::vector<uint8_t> source(kI8SourceImageBytes);
    for (uint32_t i = 0; i < kI8SourceImageBytes; ++i) {
        source[i] = ExpectedI8SourceByte(i);
    }
    return source;
}

int SetupI8LoadFixture(Fixture& fixture, uint32_t span_bytes = kI8LoadBytes) {
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    return fixture.RecordLoad(0x0000, span_bytes, 0, Payload{ span_bytes, span_bytes, span_bytes });
}

N64TmemTileConfig MakeI8InteriorTile(uint32_t line_words = 4) {
    return MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, line_words,
                    kI8TileWidth, kI8TileHeight);
}

// Independent CPU reference for Interpreter::ImportTextureI8 sizing: width is
// the effective row stride in bytes (one byte per I8 texel), height is the
// number of whole rows, and the row stride comes from the full-image line.
struct RefI8Plan {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_bytes = 0;
};

RefI8Plan PlanI8FromViewReference(const View& view) {
    RefI8Plan plan{};
    uint32_t width_bytes = view.fallback_line_bytes;
    if ((view.line_bytes != view.size_bytes || view.full_line_bytes != view.size_bytes) &&
        view.line_bytes > 0) {
        width_bytes = view.line_bytes;
    }
    plan.width = width_bytes;
    plan.height = width_bytes > 0 ? view.size_bytes / width_bytes : 0;
    plan.stride_bytes = view.full_line_bytes == view.size_bytes ? width_bytes : view.full_line_bytes;
    return plan;
}

// Independent I8 decode reference: N64 I8 intensity is replicated into R, G,
// B and A (Fast3D's ImportTextureI8 uploads the same intensity byte four times).
void DecodeI8Reference(const uint8_t* addr, const RefI8Plan& plan, std::vector<uint8_t>& rgba) {
    rgba.assign(static_cast<size_t>(plan.width) * plan.height * 4, 0);
    uint32_t i = 0;
    for (uint32_t y = 0; y < plan.height; y++) {
        for (uint32_t x = 0; x < plan.width; x++) {
            const uint8_t intensity = addr[static_cast<size_t>(y) * plan.stride_bytes + x];
            rgba[4 * i + 0] = intensity;
            rgba[4 * i + 1] = intensity;
            rgba[4 * i + 2] = intensity;
            rgba[4 * i + 3] = intensity;
            i++;
        }
    }
}

N64TmemTriTextureSizes ComputeTriSizesFromView(const View& view, const N64TmemTileConfig& tile,
                                               uint8_t cms, uint8_t cmt) {
    N64TmemTriSizeParams params{};
    params.interior_level = view.interior_level;
    params.loaded_line_size_bytes = view.line_bytes;
    params.loaded_size_bytes = view.size_bytes;
    params.loaded_full_line_size_bytes = view.full_line_bytes;
    params.loaded_orig_size_bytes = view.orig_size_bytes;
    params.fallback_line_size_bytes = view.fallback_line_bytes;
    params.tile_line_size_bytes = tile.line_size_bytes;
    params.tile_siz = tile.siz;
    params.cms = cms;
    params.cmt = cmt;
    params.masks = tile.masks;
    params.maskt = tile.maskt;
    params.uls = tile.uls;
    params.ult = tile.ult;
    params.lrs = tile.lrs;
    params.lrt = tile.lrt;
    params.h_byte_scale = 1.0f;
    params.v_pixel_scale = 1.0f;
    return n64_tmem_compute_tri_texture_sizes(params);
}

void TestZeroMaskInteriorI8TileGeometry() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* load_addr = source.data() + kI8LoadSourceOffset;
    Fixture fixture{};
    const int region = SetupI8LoadFixture(fixture);
    const N64TmemTileConfig tile = MakeI8InteriorTile();

    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
    Check(res.found, "zero-mask I8 interior tile resolves");
    CheckEq(res.region_index, region, "zero-mask I8 interior resolves the TMEM load region");
    CheckEq(static_cast<uint32_t>(res.resolution), 0u, "zero-mask I8 interior uses covering resolution");
    Check(res.interior_level, "zero-mask I8 tile is an interior level");
    CheckEq(res.level_offset_bytes, kI8RenderTmemOffset, "zero-mask I8 interior level byte offset");
    CheckEq(res.level_bytes, kI8InteriorBytes, "zero-mask I8 interior usable bytes");
    CheckEq(res.layout.width, kI8TileWidth, "zero-mask I8 layout width from explicit tile coordinates");
    CheckEq(res.layout.height, kI8InteriorRows, "zero-mask I8 layout height clamped to remaining whole rows");
    CheckEq(res.layout.row_bytes, kI8TileLineBytes, "zero-mask I8 layout packed row stride bytes");
    CheckEq(res.layout.level_bytes, kI8InteriorBytes, "zero-mask I8 layout level bytes clamped");
    Check(!(res.layout.width == 1 && res.layout.height == 1), "zero-mask I8 tile is not a 1x1 collapse");

    const View view = BuildView(fixture, tile, res, load_addr);
    Check(view.addr != nullptr, "zero-mask I8 view has a non-null source address");
    if (!PointerInRange(view.addr, source.data(), source.size())) {
        Check(false, "zero-mask I8 view address is outside the synthetic source image");
        return;
    }
    CheckEq(ByteOffset(source.data(), view.addr), 0xC00u,
            "zero-mask I8 resolved address relative to complete source image");
    CheckEq(ByteOffset(load_addr, view.addr), 0x800u,
            "zero-mask I8 resolved address relative to loaded region");
    Check(ByteOffset(source.data(), view.addr) + view.size_bytes <= source.size(),
          "zero-mask I8 view range stays within the complete source image");
    CheckEq(view.size_bytes, kI8InteriorBytes, "zero-mask I8 view size bytes");
    CheckEq(view.line_bytes, kI8TileLineBytes, "zero-mask I8 view row stride bytes");
    CheckEq(view.full_line_bytes, kI8TileLineBytes, "zero-mask I8 view full row stride bytes");
    CheckEq(view.fallback_line_bytes, kI8TileLineBytes, "zero-mask I8 view fallback row stride bytes");
    CheckEq(view.orig_size_bytes, kI8InteriorBytes, "zero-mask I8 view original size bytes");
    CheckEq(view.level_offset_bytes, kI8RenderTmemOffset, "zero-mask I8 view level offset bytes");
    Check(view.interior_level, "zero-mask I8 view marks interior level");
    Check(view.apply_address_offset, "zero-mask I8 view applies address offset");
    CheckEq(view.line_bytes, tile.line_size_bytes, "zero-mask I8 view stride matches TMEM tile line stride");

    const RefI8Plan ref = PlanI8FromViewReference(view);
    CheckEq(ref.width, 32u, "I8 import reference width");
    CheckEq(ref.height, 64u, "I8 import reference height");
    CheckEq(ref.stride_bytes, 32u, "I8 import reference stride");
    std::vector<uint8_t> rgba;
    DecodeI8Reference(view.addr, ref, rgba);
    CheckEq(static_cast<uint32_t>(rgba.size()), 32u * 64u * 4u, "I8 decoded RGBA byte count");

    const bool refPlanValid = ref.width == 32u && ref.height == 64u &&
                              rgba.size() == static_cast<size_t>(32u * 64u * 4u);
    if (refPlanValid) {
        uint32_t nonzero_pixels = 0;
        bool pixels_ok = true;
        for (uint32_t y = 0; y < ref.height; ++y) {
            for (uint32_t x = 0; x < ref.width; ++x) {
                const uint8_t expected = ExpectedI8SourceByte(kI8ResolvedSourceOffset + y * kI8TileWidth + x);
                if (expected != 0) {
                    ++nonzero_pixels;
                }
                const size_t p = (static_cast<size_t>(y) * ref.width + x) * 4;
                if (rgba[p + 0] != expected || rgba[p + 1] != expected ||
                    rgba[p + 2] != expected || rgba[p + 3] != expected) {
                    pixels_ok = false;
                }
            }
        }
        Check(pixels_ok, "I8 interior texels match independent intensity/alpha reference");
        CheckEq(nonzero_pixels, 2040u, "I8 interior reference has nonzero texels");
        CheckEq(static_cast<uint32_t>(rgba[0]), 0u, "I8 interior first texel at old 1x1 sample is zero");
        bool sample_ok = true;
        const size_t sample = (static_cast<size_t>(31) * ref.width + 16) * 4;
        for (int c = 0; c < 4; ++c) {
            sample_ok = sample_ok && rgba[sample + c] == 172u;
        }
        Check(sample_ok, "I8 interior reference texel (16,31) is intensity 172 in RGBA");
        const size_t last = (static_cast<size_t>(63) * ref.width + 31) * 4;
        bool last_ok = true;
        for (int c = 0; c < 4; ++c) {
            last_ok = last_ok && rgba[last + c] == 57u;
        }
        Check(last_ok, "I8 interior last texel is intensity 57 in RGBA");
    } else {
        Check(false, "I8 interior reference plan is 32x64 with full RGBA decode");
    }

    const N64TmemTriTextureSizes sizes = ComputeTriSizesFromView(view, tile, G_TX_CLAMP, G_TX_CLAMP);
    CheckEq(sizes.width, ref.width, "zero-mask I8 tri width matches import width");
    CheckEq(sizes.height, ref.height, "zero-mask I8 tri height matches import height");
    CheckEq(sizes.width2, kI8TileWidth, "zero-mask I8 tri clamp width from tile coordinates");
    CheckEq(sizes.height2, kI8TileHeight, "zero-mask I8 tri clamp height from tile coordinates");
    Check(sizes.height != 0, "zero-mask I8 tri height is nonzero (no UV divide by zero)");
}

void TestZeroMaskExplicitMaskAndStarfieldPreserved() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* load_addr = source.data() + kI8LoadSourceOffset;
    Fixture fixture{};
    const int region = SetupI8LoadFixture(fixture);

    // Explicit masks (5/5) still wrap every 32 texels on each axis; tile
    // coordinates 32x128 do not expand the layout beyond the mask periods.
    const N64TmemTileConfig masked =
        MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 5, 5, 4, kI8TileWidth, kI8TileHeight);
    const N64TmemResolution maskedRes = n64_tmem_resolve_tile(fixture.table, masked);
    Check(maskedRes.found && maskedRes.region_index == region && maskedRes.interior_level,
          "explicit-mask interior tile resolves");
    CheckEq(maskedRes.level_offset_bytes, kI8RenderTmemOffset, "explicit-mask interior offset");
    CheckEq(maskedRes.layout.width, 32u, "explicit-mask layout width");
    CheckEq(maskedRes.layout.height, 32u, "explicit-mask layout height");
    CheckEq(maskedRes.layout.row_bytes, 32u, "explicit-mask layout row stride");
    CheckEq(maskedRes.layout.level_bytes, 1024u, "explicit-mask layout level bytes");
    const View maskedView = BuildView(fixture, masked, maskedRes, load_addr);
    const bool maskedAddrValid = PointerInRange(maskedView.addr, source.data(), source.size());
    Check(maskedAddrValid, "explicit-mask view address is inside the synthetic source image");
    if (maskedAddrValid) {
        CheckEq(ByteOffset(load_addr, maskedView.addr), 0x800u,
                "explicit-mask view applies interior offset");
        CheckEq(maskedView.size_bytes, 1024u, "explicit-mask view size");
        const RefI8Plan maskedRef = PlanI8FromViewReference(maskedView);
        CheckEq(maskedRef.width, 32u, "explicit-mask I8 import width");
        CheckEq(maskedRef.height, 32u, "explicit-mask I8 import height");
        CheckEq(maskedRef.stride_bytes, 32u, "explicit-mask I8 import stride");
        std::vector<uint8_t> maskedRgba;
        DecodeI8Reference(maskedView.addr, maskedRef, maskedRgba);
        const bool maskedPlanValid = maskedRef.width == 32u && maskedRef.height == 32u &&
                                     maskedRgba.size() == static_cast<size_t>(32u * 32u * 4u);
        if (maskedPlanValid) {
            bool maskedPixelsOk = true;
            for (uint32_t y = 0; y < maskedRef.height; ++y) {
                for (uint32_t x = 0; x < maskedRef.width; ++x) {
                    const uint8_t expected = ExpectedI8SourceByte(kI8ResolvedSourceOffset + y * kI8TileWidth + x);
                    const size_t p = (static_cast<size_t>(y) * maskedRef.width + x) * 4;
                    for (int c = 0; c < 4; ++c) {
                        if (maskedRgba[p + c] != expected) {
                            maskedPixelsOk = false;
                        }
                    }
                }
            }
            Check(maskedPixelsOk, "explicit-mask I8 pixels match independent reference");
            bool maskedSampleOk = true;
            const size_t maskedSample = (static_cast<size_t>(15) * maskedRef.width + 16) * 4;
            for (int c = 0; c < 4; ++c) {
                maskedSampleOk = maskedSampleOk && maskedRgba[maskedSample + c] == 252u;
            }
            Check(maskedSampleOk, "explicit-mask I8 reference texel (16,15) is intensity 252");
        } else {
            Check(false, "explicit-mask I8 reference plan is 32x32 with full RGBA decode");
        }
        const N64TmemTriTextureSizes maskedSizes =
            ComputeTriSizesFromView(maskedView, masked, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(maskedSizes.width, 32u, "explicit-mask tri width");
        CheckEq(maskedSizes.height, 32u, "explicit-mask tri height");
    }

    // Existing 32x32 starfield path: 512+1 16b LoadBlock texels (1024 bytes)
    // at TMEM word 0 exposed as a 32x32 I8 tile with masks=5/maskt=5.
    std::vector<uint8_t> stars(1024);
    for (uint32_t i = 0; i < stars.size(); ++i) {
        stars[i] = static_cast<uint8_t>((i * 29u + 3u) & 0xFFu);
    }
    Fixture starFixture{};
    n64_tmem_reset(starFixture.table);
    starFixture.payloads.fill({});
    const int starRegion = starFixture.RecordLoad(0x0000, 1024, 0, Payload{ 1024, 1024, 1024 });
    const N64TmemTileConfig starTile =
        MakeTile(0x0000, G_IM_FMT_I, G_IM_SIZ_8b, 5, 5, 4, 32, 32);
    const N64TmemResolution starRes = n64_tmem_resolve_tile(starFixture.table, starTile);
    Check(starRes.found && starRes.region_index == starRegion, "starfield tile resolves");
    Check(!starRes.interior_level && starRes.level_offset_bytes == 0, "starfield is an exact-base tile");
    CheckEq(starRes.layout.width, 32u, "starfield layout width");
    CheckEq(starRes.layout.height, 32u, "starfield layout height");
    CheckEq(starRes.layout.row_bytes, 32u, "starfield layout row bytes");
    CheckEq(starRes.layout.level_bytes, 1024u, "starfield layout level bytes");
    const View starView = BuildView(starFixture, starTile, starRes, stars.data());
    Check(!starView.interior_level && !starView.apply_address_offset, "starfield view is not interior");
    Check(starView.addr == stars.data(), "starfield view address is the load base");
    CheckEq(starView.size_bytes, 1024u, "starfield view size");
    CheckEq(starView.line_bytes, 1024u, "starfield view packed payload line");
    CheckEq(starView.fallback_line_bytes, 32u, "starfield view fallback tile line");
    const RefI8Plan starRef = PlanI8FromViewReference(starView);
    CheckEq(starRef.width, 32u, "starfield I8 import width");
    CheckEq(starRef.height, 32u, "starfield I8 import height");
    CheckEq(starRef.stride_bytes, 32u, "starfield I8 import stride");
    if (PointerInRange(starView.addr, stars.data(), stars.size())) {
        std::vector<uint8_t> starRgba;
        DecodeI8Reference(starView.addr, starRef, starRgba);
        const bool starPlanValid = starRef.width == 32u && starRef.height == 32u &&
                                   starRgba.size() == static_cast<size_t>(32u * 32u * 4u);
        if (starPlanValid) {
            bool starsOk = true;
            for (uint32_t i = 0; i < 32u * 32u; ++i) {
                for (int c = 0; c < 4; ++c) {
                    if (starRgba[4 * i + c] != stars[i]) {
                        starsOk = false;
                    }
                }
            }
            Check(starsOk, "starfield I8 pixels match independent reference");
        } else {
            Check(false, "starfield reference plan is 32x32 with full RGBA decode");
        }
    } else {
        Check(false, "starfield view address is outside the synthetic source buffer");
    }
    const N64TmemTriTextureSizes starSizes =
        ComputeTriSizesFromView(starView, starTile, G_TX_CLAMP, G_TX_CLAMP);
    CheckEq(starSizes.width, 32u, "starfield tri width stays 32");
    CheckEq(starSizes.height, 32u, "starfield tri height stays 32");
}

void TestZeroMaskLegitimateOneByOnePreserved() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* load_addr = source.data() + kI8LoadSourceOffset;
    Fixture fixture{};
    const int region = SetupI8LoadFixture(fixture, kI8RenderTmemOffset + 16);
    // Equal tile coordinates (0,0)-(0,0) are a legitimate 1x1 tile with
    // masks=0/maskt=0, matching the 1x1 slot of a mip chain.
    const N64TmemTileConfig tile =
        MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 1, 1, 1);
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
    Check(res.found && res.region_index == region && res.interior_level,
          "legitimate 1x1 zero-mask interior tile resolves");
    CheckEq(res.level_offset_bytes, kI8RenderTmemOffset, "1x1 tile offset");
    CheckEq(res.layout.width, 1u, "1x1 layout width");
    CheckEq(res.layout.height, 1u, "1x1 layout height");
    CheckEq(res.layout.row_bytes, 1u, "1x1 layout row bytes");
    CheckEq(res.layout.level_bytes, 1u, "1x1 layout level bytes");
    const View view = BuildView(fixture, tile, res, load_addr);
    const bool addrValid = PointerInRange(view.addr, source.data(), source.size());
    Check(addrValid, "1x1 view address is inside the synthetic source image");
    if (!addrValid) {
        return;
    }
    CheckEq(ByteOffset(load_addr, view.addr), 0x800u, "1x1 view offset");
    CheckEq(view.size_bytes, 1u, "1x1 view size");
    CheckEq(view.line_bytes, 1u, "1x1 view line size");
    const RefI8Plan ref = PlanI8FromViewReference(view);
    CheckEq(ref.width, 1u, "1x1 I8 import width");
    CheckEq(ref.height, 1u, "1x1 I8 import height");
    const N64TmemTriTextureSizes sizes = ComputeTriSizesFromView(view, tile, G_TX_CLAMP, G_TX_CLAMP);
    CheckEq(sizes.width, 1u, "1x1 tri width");
    CheckEq(sizes.height, 1u, "1x1 tri height");
}

void TestZeroMaskPartialInsufficientUnsupported() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* load_addr = source.data() + kI8LoadSourceOffset;

    // Partial rows clamp to whole rows (remaining 40 bytes -> one 32-byte row).
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture, kI8RenderTmemOffset + 40);
        const N64TmemTileConfig tile = MakeI8InteriorTile();
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "single whole-row interior resolves");
        CheckEq(res.level_bytes, 32u, "single whole-row usable bytes");
        CheckEq(res.layout.height, 1u, "single whole-row clamped layout height");
        CheckEq(res.layout.level_bytes, 32u, "single whole-row layout level bytes");
        const View view = BuildView(fixture, tile, res, load_addr);
        CheckEq(view.size_bytes, 32u, "single whole-row view size");
        const RefI8Plan ref = PlanI8FromViewReference(view);
        CheckEq(ref.width, 32u, "single whole-row import width");
        CheckEq(ref.height, 1u, "single whole-row import height");
        const N64TmemTriTextureSizes sizes = ComputeTriSizesFromView(view, tile, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(sizes.width, 32u, "single whole-row tri width");
        CheckEq(sizes.height, 1u, "single whole-row tri height");
    }

    // A trailing partial row is dropped, never over-read.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture, kI8RenderTmemOffset + kI8InteriorBytes + 2);
        const N64TmemTileConfig tile = MakeI8InteriorTile();
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "trailing partial-row interior resolves");
        CheckEq(res.level_bytes, kI8InteriorBytes, "trailing partial row is dropped");
        CheckEq(res.layout.height, kI8InteriorRows, "trailing partial row keeps 64 whole rows");
    }

    // Fewer than one row remains: fail closed without fallback.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture, kI8RenderTmemOffset + 12);
        const N64TmemTileConfig tile = MakeI8InteriorTile();
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(!res.found, "insufficient interior row bytes fails closed");
        CheckEq(res.region_index, -1, "insufficient row failure leaves region unset");
        Check(!res.interior_level && res.level_bytes == 0 && res.layout.level_bytes == 0,
              "insufficient row failure clears interior layout");
    }

    // Unsupported format/size and invalid mask modes fail closed for interior tiles.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemTileConfig i16 =
            MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_16b, 0, 0, 4, kI8TileWidth, kI8TileHeight);
        const N64TmemResolution i16Res = n64_tmem_resolve_tile(fixture.table, i16);
        Check(!i16Res.found && !i16Res.interior_level, "unsupported I16 interior layout fails closed");

        N64TmemTileConfig badMask = MakeI8InteriorTile();
        badMask.masks = 16;
        const N64TmemResolution badMaskRes = n64_tmem_resolve_tile(fixture.table, badMask);
        Check(!badMaskRes.found, "mask exponent 16 fails closed");

        N64TmemTileConfig badCoords = MakeI8InteriorTile();
        badCoords.uls = 8.0f;
        badCoords.lrs = 0.0f;
        const N64TmemResolution badCoordsRes = n64_tmem_resolve_tile(fixture.table, badCoords);
        Check(!badCoordsRes.found, "reversed tile coordinate range fails closed");

        N64TmemTileConfig nanCoords = MakeI8InteriorTile();
        nanCoords.lrs = std::numeric_limits<float>::quiet_NaN();
        const N64TmemResolution nanRes = n64_tmem_resolve_tile(fixture.table, nanCoords);
        Check(!nanRes.found, "NaN tile coordinate fails closed");

        // Exact-base layout remains metadata-only even with invalid coordinates.
        N64TmemTileConfig exactBad = badCoords;
        exactBad.tmem = 0x0000;
        exactBad.tmem_index = 0;
        const N64TmemResolution exactBadRes = n64_tmem_resolve_tile(fixture.table, exactBad);
        Check(exactBadRes.found && !exactBadRes.interior_level && exactBadRes.layout.width == 0,
              "exact-base tile with invalid coordinates keeps legacy non-interior resolution");
    }

    // Single-axis zero-mask geometry: width 32 from coordinates, height 1 from
    // equal T coordinates.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemTileConfig tile =
            MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 4, 32, 1);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "single-axis zero-mask interior resolves");
        CheckEq(res.layout.width, 32u, "single-axis zero-mask layout width");
        CheckEq(res.layout.height, 1u, "single-axis zero-mask layout height");
        CheckEq(res.layout.row_bytes, 32u, "single-axis zero-mask row bytes");
        CheckEq(res.layout.level_bytes, 32u, "single-axis zero-mask level bytes");
    }

    // Mixed axes: width from zero-mask coordinates, height from explicit mask.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemTileConfig tile =
            MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 4, 3, 20, 32);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "mixed zero-mask/explicit-mask interior resolves");
        CheckEq(res.layout.width, 20u, "mixed-axis layout width from coordinates");
        CheckEq(res.layout.height, 16u, "mixed-axis layout height from mask period");
        CheckEq(res.layout.row_bytes, 20u, "mixed-axis layout packed row stride");
        CheckEq(res.layout.level_bytes, 320u, "mixed-axis layout level bytes");
    }

    // A tile line stride smaller than the coordinate-derived packed row means
    // the tile's SL/SH registers are wider than one TMEM row (stale shared
    // tile size registers). Hardware addresses rows with the Line register, so
    // the interior view uses the line stride and the texels it contains.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture, kI8LoadBytes);
        const N64TmemTileConfig smallLine = MakeI8InteriorTile(2); // 16-byte line < 32-byte packed row
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, smallLine);
        Check(res.found && res.interior_level, "tile line smaller than packed row uses line stride");
        CheckEq(res.level_offset_bytes, kI8RenderTmemOffset, "line-stride fallback keeps interior offset");
        CheckEq(res.layout.width, 16u, "line-stride fallback width from 16-byte I8 line");
        CheckEq(res.layout.row_bytes, 16u, "line-stride fallback row bytes from line");
        CheckEq(res.layout.height, 128u, "line-stride fallback keeps explicit height clamp");
        CheckEq(res.layout.level_bytes, 2048u, "line-stride fallback level bytes from line rows");
        const View view = BuildView(fixture, smallLine, res, load_addr);
        CheckEq(view.size_bytes, 2048u, "line-stride fallback view size");
        CheckEq(view.line_bytes, 16u, "line-stride fallback view line");
        const N64TmemTriTextureSizes sizes =
            ComputeTriSizesFromView(view, smallLine, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(sizes.width, 16u, "line-stride fallback tri width");
        CheckEq(sizes.height, 128u, "line-stride fallback tri height");
        CheckEq(sizes.width2, 32u, "line-stride fallback keeps coordinate clamp width");
        CheckEq(sizes.height2, 128u, "line-stride fallback keeps coordinate clamp height");

        const N64TmemTileConfig zeroLine = MakeI8InteriorTile(0);
        const N64TmemResolution zeroRes = n64_tmem_resolve_tile(fixture.table, zeroLine);
        Check(zeroRes.found && zeroRes.interior_level, "zero tile line does not reject explicit geometry");
        CheckEq(zeroRes.layout.row_bytes, 32u, "zero tile line keeps packed row bytes");

        const N64TmemTileConfig largerLine = MakeI8InteriorTile(8); // 64-byte line > 32-byte row
        const N64TmemResolution largerRes = n64_tmem_resolve_tile(fixture.table, largerLine);
        Check(largerRes.found && largerRes.interior_level, "tile line larger than packed row is accepted");
        CheckEq(largerRes.layout.row_bytes, 32u, "larger tile line keeps packed row bytes");
    }

    // Multiple whole rows plus a trailing partial row clamp to two rows.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture, kI8RenderTmemOffset + 72);
        const N64TmemTileConfig tile = MakeI8InteriorTile();
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "multi-row interior resolves");
        CheckEq(res.layout.height, 2u, "multi-row clamp keeps two whole rows");
        CheckEq(res.level_bytes, 64u, "multi-row usable bytes");
        const View view = BuildView(fixture, tile, res, load_addr);
        CheckEq(view.size_bytes, 64u, "multi-row view bytes");
        const RefI8Plan ref = PlanI8FromViewReference(view);
        CheckEq(ref.width, 32u, "multi-row import width");
        CheckEq(ref.height, 2u, "multi-row import height");
        const N64TmemTriTextureSizes sizes = ComputeTriSizesFromView(view, tile, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(sizes.width, 32u, "multi-row tri width");
        CheckEq(sizes.height, 2u, "multi-row tri height");
    }

    // Non-power-of-two 4-bit packed row width: 5 I4 texels = 3 bytes per row.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemTileConfig tile =
            MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_4b, 0, 0, 1, 5, 4);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
        Check(res.found && res.interior_level, "I4 odd-width interior tile resolves");
        CheckEq(res.layout.width, 5u, "I4 odd-width layout width");
        CheckEq(res.layout.height, 4u, "I4 odd-width layout height");
        CheckEq(res.layout.row_bytes, 3u, "I4 odd-width packed row bytes");
        CheckEq(res.layout.level_bytes, 12u, "I4 odd-width layout level bytes");
    }

    // Coordinate policy edges for the layout helper directly.
    {
        N64TmemLevelLayout layout{};
        Check(!n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, nullptr),
              "null layout output is rejected");
        CheckEq(n64_get_tile_size_from_coordinates(std::numeric_limits<float>::quiet_NaN(), 4.0f),
                0u, "non-finite coordinate helper input returns 0");
        CheckEq(n64_get_tile_size_from_coordinates(-std::numeric_limits<float>::infinity(),
                                                   std::numeric_limits<float>::infinity()),
                0u, "infinite coordinate helper input returns 0");
        Check(n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 0, 0, 4095, 0),
              "maximum finite coordinate span is accepted");
        CheckEq(layout.width, 1025u,
                "maximum coordinate span width (existing lround +4 convention)");
        CheckEq(layout.height, 1u, "maximum coordinate span height");
        Check(!n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 0, 0, 4096, 0),
              "coordinate span above 10.2 range is rejected");
        Check(n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 8, 8, 8, 8),
              "equal nonzero coordinates are a 1x1 tile");
        CheckEq(layout.width, 1u, "equal nonzero coordinates width");
        CheckEq(layout.height, 1u, "equal nonzero coordinates height");
        Check(n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 0, 0, 5, 0),
              "fractional coordinate span rounds like the tile-size helper");
        CheckEq(layout.width, 2u, "fractional coordinate span width");
        Check(n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, -16, 0, 12, 0),
              "negative low coordinate with positive high is accepted");
        CheckEq(layout.width, 8u, "negative-low coordinate span width");
        Check(!n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, -1e10f, 0, 1e10f, 0),
              "huge finite coordinate span is rejected");
        Check(!n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 0, 0,
                                     std::numeric_limits<float>::infinity(), 0),
              "positive infinity coordinate is rejected");
        Check(!n64_tmem_level_layout(G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, &layout, 0, 0,
                                     -std::numeric_limits<float>::infinity(), 0),
              "negative infinity coordinate is rejected");
        N64TmemTileConfig reversedT = MakeI8InteriorTile();
        reversedT.ult = 8.0f;
        reversedT.lrt = 0.0f;
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemResolution reversedTRes = n64_tmem_resolve_tile(fixture.table, reversedT);
        Check(!reversedTRes.found, "reversed T tile coordinate range fails closed");
    }

    // Exact-base zero-mask tiles keep coordinate-derived layout metadata for
    // source-key identity; the legacy view path still uses the payload.
    {
        Fixture fixture{};
        SetupI8LoadFixture(fixture);
        const N64TmemTileConfig exact = MakeTile(0x0000, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 4,
                                                 kI8TileWidth, kI8TileHeight);
        const View exactView =
            BuildView(fixture, exact, n64_tmem_resolve_tile(fixture.table, exact), load_addr);
        const N64TmemResolution exactRes = n64_tmem_resolve_tile(fixture.table, exact);
        Check(exactRes.found && !exactRes.interior_level, "exact-base zero-mask tile resolves");
        CheckEq(exactRes.layout.width, kI8TileWidth, "exact-base zero-mask layout width");
        CheckEq(exactRes.layout.height, kI8TileHeight, "exact-base zero-mask layout height");
        CheckEq(exactRes.layout.row_bytes, kI8TileLineBytes, "exact-base zero-mask row bytes");
        CheckEq(exactRes.layout.level_bytes, kI8LoadBytes, "exact-base zero-mask level bytes");
        CheckEq(exactView.size_bytes, kI8LoadBytes, "exact-base view keeps payload size");
        CheckEq(exactView.line_bytes, kI8LoadBytes, "exact-base view keeps payload line");

        const N64TmemTileConfig exactSmallLine = MakeTile(0x0000, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 2,
                                                           kI8TileWidth, kI8TileHeight);
        const N64TmemResolution exactSmallRes =
            n64_tmem_resolve_tile(fixture.table, exactSmallLine);
        Check(exactSmallRes.found && !exactSmallRes.interior_level,
              "exact-base zero-mask tile ignores interior line guard");
        CheckEq(exactSmallRes.layout.width, kI8TileWidth,
                "exact-base zero-mask small-line layout width");
    }
}

// --- Synthetic 4-bit two-tile interior fixture (Session 50 particle tiles) --
//
// Represents the in-game I4 particle queue geometry without ROM data:
//   * source: 4096 bytes in two 2048-byte LoadBlock regions (TMEM 0 and 0x100),
//   * render tiles are I4, masks=0/maskt=0, line = 1 word (8 bytes = 16 texels),
//   * tile 0 has the explicit tile-size registers set by LoadTextureBlock_4b
//     (16x256), so its view is 16 texels wide at 8 bytes per row,
//   * tile 1 reuses the stale 32x32 tile-size registers from the translucent
//     world pass while keeping line = 1 word. Hardware samples rows at the
//     Line stride; the old fail-closed guard dropped TEXEL1 entirely.

constexpr uint32_t kParticleSourceBytes = 4096;
constexpr uint32_t kParticleLoadBytes = 2048;
constexpr uint32_t kParticleTileLineBytes = 8;

uint8_t ExpectedParticleSourceByte(uint32_t index) {
    const uint32_t word = (index >> 3) & 0xFFu;
    const uint32_t byte_in_word = index & 0x7u;
    return static_cast<uint8_t>((byte_in_word * 0x11u + word * 0x03u + 0x07u) & 0xFFu);
}

std::vector<uint8_t> MakeSyntheticParticleSource() {
    std::vector<uint8_t> source(kParticleSourceBytes);
    for (uint32_t i = 0; i < kParticleSourceBytes; ++i) {
        source[i] = ExpectedParticleSourceByte(i);
    }
    return source;
}

struct RefI4Plan {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_bytes = 0;
};

// Independent reference for Interpreter::ImportTextureI4 sizing/address math.
RefI4Plan PlanI4FromViewReference(const View& view) {
    RefI4Plan plan{};
    uint32_t width_bytes = view.fallback_line_bytes;
    if ((view.line_bytes != view.size_bytes || view.full_line_bytes != view.size_bytes) &&
        view.line_bytes > 0) {
        width_bytes = view.line_bytes;
    }
    plan.width = width_bytes * 2;
    plan.height = width_bytes > 0 ? view.size_bytes / width_bytes : 0;
    uint32_t full = view.full_line_bytes;
    if (full == view.size_bytes) {
        full = plan.width / 2;
    }
    plan.stride_bytes = full;
    return plan;
}

uint8_t DecodeI4ViewTexel(const View& view, const RefI4Plan& plan, uint32_t x, uint32_t y) {
    const uint32_t clr_idx = y * (plan.stride_bytes * 2u) + x;
    const uint8_t byte = view.addr[clr_idx / 2u];
    return static_cast<uint8_t>((byte >> (4u - (clr_idx % 2u) * 4u)) & 0xF);
}

uint8_t ExpectedParticleNibble(const std::vector<uint8_t>& source, uint32_t block_byte_offset,
                               uint32_t x, uint32_t y) {
    const uint8_t byte = source[block_byte_offset + y * kParticleTileLineBytes + (x >> 1)];
    return static_cast<uint8_t>((byte >> (4u - (x % 2u) * 4u)) & 0xF);
}

void TestZeroMaskInteriorLineStrideParticleTiles() {
    const std::vector<uint8_t> source = MakeSyntheticParticleSource();
    Fixture fixture{};
    const int load1 = fixture.RecordLoad(0x0000, kParticleLoadBytes, 0,
                                         Payload{ kParticleLoadBytes, kParticleLoadBytes,
                                                  kParticleLoadBytes, 0 });
    const int load2 = fixture.RecordLoad(0x0100, kParticleLoadBytes, 0,
                                         Payload{ kParticleLoadBytes, kParticleLoadBytes,
                                                  kParticleLoadBytes, kParticleLoadBytes });
    Check(load1 >= 0 && load2 >= 0 && load1 != load2, "particle fixture records two load regions");

    // Tile 0 (TMEM 0xB0, 16x256 explicit coords): unchanged 16x80 view at
    // 8 bytes per row covering five 16-row sprite blocks (640 bytes).
    {
        const N64TmemTileConfig tile0 =
            MakeTile(0x00B0, G_IM_FMT_I, G_IM_SIZ_4b, 0, 0, 1, 16, 256);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile0);
        Check(res.found && res.interior_level && res.region_index == load1,
              "particle tile 0 resolves interior of first load");
        CheckEq(res.level_offset_bytes, 0x580u, "particle tile 0 interior byte offset");
        CheckEq(res.layout.width, 16u, "particle tile 0 width");
        CheckEq(res.layout.row_bytes, 8u, "particle tile 0 row stride");
        CheckEq(res.layout.height, 80u, "particle tile 0 clamped height");
        CheckEq(res.layout.level_bytes, 640u, "particle tile 0 clamped level bytes");
        const View view = BuildView(fixture, tile0, res, source.data());
        Check(view.addr == source.data() + 0x580u, "particle tile 0 view address");
        CheckEq(view.size_bytes, 640u, "particle tile 0 view size");
        CheckEq(view.line_bytes, 8u, "particle tile 0 view line");
        CheckEq(view.full_line_bytes, 8u, "particle tile 0 view full line");
        Check(view.interior_level, "particle tile 0 view is interior");
        const RefI4Plan ref = PlanI4FromViewReference(view);
        CheckEq(ref.width, 16u, "particle tile 0 import width");
        CheckEq(ref.height, 80u, "particle tile 0 import height");
        CheckEq(ref.stride_bytes, 8u, "particle tile 0 import stride");
        const N64TmemTriTextureSizes sizes =
            ComputeTriSizesFromView(view, tile0, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(sizes.width, 16u, "particle tile 0 tri width");
        CheckEq(sizes.height, 80u, "particle tile 0 tri height");
        CheckEq(sizes.width2, 16u, "particle tile 0 tri clamp width");
        CheckEq(sizes.height2, 256u, "particle tile 0 tri clamp height");
        bool texels_ok = sizes.width == 16u && ref.stride_bytes > 0u;
        for (uint32_t y = 0; y < 16u && texels_ok; ++y) {
            for (uint32_t x = 0; x < 16u; ++x) {
                if (DecodeI4ViewTexel(view, ref, x, y) !=
                    ExpectedParticleNibble(source, 0x580u, x, y)) {
                    texels_ok = false;
                    break;
                }
            }
        }
        Check(texels_ok, "particle tile 0 first 16x16 block matches source nibbles");
    }

    // Tile 1 (TMEM 0xC0..0xF0, stale 32x32 coords, line = 1 word): the line
    // stride view is 16 texels wide; height is bounded by the explicit 32-row
    // clamp and by remaining whole rows (the 0xF0 tile has 16 rows left).
    const uint16_t tile1_tmem[] = { 0x00C0, 0x00D0, 0x00E0, 0x00F0 };
    const uint32_t tile1_height[] = { 32u, 32u, 32u, 16u };
    for (size_t i = 0; i < 4; ++i) {
        const uint32_t offset = static_cast<uint32_t>(tile1_tmem[i]) * 8u;
        const N64TmemTileConfig tile1 =
            MakeTile(tile1_tmem[i], G_IM_FMT_I, G_IM_SIZ_4b, 0, 0, 1, 32, 32);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile1);
        Check(res.found && res.interior_level && res.region_index == load1,
              "particle tile 1 stale coords resolves with line stride");
        CheckEq(res.level_offset_bytes, offset, "particle tile 1 interior byte offset");
        CheckEq(res.layout.width, 16u, "particle tile 1 line-derived width");
        CheckEq(res.layout.row_bytes, 8u, "particle tile 1 line-derived row stride");
        CheckEq(res.layout.height, tile1_height[i], "particle tile 1 height clamp");
        CheckEq(res.layout.level_bytes, tile1_height[i] * 8u, "particle tile 1 level bytes");
        const N64TmemSourceKey key = n64_tmem_make_source_key(res, fixture.table);
        Check(key.interior_level, "particle tile 1 source key marks interior");
        CheckEq(key.layout_width, 16u, "particle tile 1 source key width");
        CheckEq(key.layout_height, tile1_height[i], "particle tile 1 source key height");
        CheckEq(key.layout_row_bytes, 8u, "particle tile 1 source key row stride");
        CheckEq(key.layout_level_bytes, tile1_height[i] * 8u, "particle tile 1 source key level bytes");
        const View view = BuildView(fixture, tile1, res, source.data());
        const bool addr_ok = PointerInRange(view.addr, source.data(), source.size());
        Check(addr_ok && view.addr == source.data() + offset, "particle tile 1 view address");
        CheckEq(view.size_bytes, tile1_height[i] * 8u, "particle tile 1 view size");
        CheckEq(view.line_bytes, 8u, "particle tile 1 view line");
        CheckEq(view.full_line_bytes, 8u, "particle tile 1 view full line");
        CheckEq(view.fallback_line_bytes, 8u, "particle tile 1 view fallback line");
        Check(view.interior_level, "particle tile 1 view is interior");
        if (!addr_ok) {
            continue;
        }
        const bool range_ok =
            ByteOffset(source.data(), view.addr) + view.size_bytes <= source.size();
        Check(range_ok, "particle tile 1 view range stays in source");
        if (!range_ok) {
            continue;
        }
        const RefI4Plan ref = PlanI4FromViewReference(view);
        CheckEq(ref.width, 16u, "particle tile 1 import width");
        CheckEq(ref.height, tile1_height[i], "particle tile 1 import height");
        CheckEq(ref.stride_bytes, 8u, "particle tile 1 import stride");
        const N64TmemTriTextureSizes sizes =
            ComputeTriSizesFromView(view, tile1, G_TX_CLAMP, G_TX_CLAMP);
        CheckEq(sizes.width, 16u, "particle tile 1 tri width");
        CheckEq(sizes.height, tile1_height[i], "particle tile 1 tri height");
        CheckEq(sizes.width2, 32u, "particle tile 1 tri clamp width from stale coords");
        CheckEq(sizes.height2, 32u, "particle tile 1 tri clamp height from stale coords");
        bool texels_ok = sizes.width == 16u && ref.stride_bytes > 0u;
        for (uint32_t y = 0; y < 16u && texels_ok; ++y) {
            for (uint32_t x = 0; x < 16u; ++x) {
                if (DecodeI4ViewTexel(view, ref, x, y) !=
                    ExpectedParticleNibble(source, offset, x, y)) {
                    texels_ok = false;
                    break;
                }
            }
        }
        Check(texels_ok, "particle tile 1 first 16x16 block matches source nibbles");
        // Asymmetric row check: a 32-wide packed-row import (stride 16) would
        // map (1,1) to the next block row and return a different nibble.
        const uint8_t correct = ExpectedParticleNibble(source, offset, 1u, 1u);
        const uint8_t wrong = ExpectedParticleNibble(source, offset, 1u, 2u);
        Check(correct != wrong, "particle tile 1 fixture rows are asymmetric");
        if (addr_ok && ref.stride_bytes == 8u && ref.width == 16u) {
            CheckEq(DecodeI4ViewTexel(view, ref, 1u, 1u), correct,
                    "particle tile 1 odd-row texel uses line stride");
        }
    }
    (void)load2;
}

void TestZeroMaskInteriorLineStrideFormatsAndGuards() {
    // Non-4b formats derive their texel width from the same line capacity.
    {
        Fixture fixture{};
        fixture.RecordLoad(0x0000, 4096, 0, Payload{ 4096, 4096, 4096, 0 });
        const N64TmemTileConfig rgba16 =
            MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, 0, 1, 16, 8);
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, rgba16);
        Check(res.found && res.interior_level, "RGBA16 line-stride fallback resolves");
        CheckEq(res.layout.width, 4u, "RGBA16 line-stride width from 8-byte line");
        CheckEq(res.layout.row_bytes, 8u, "RGBA16 line-stride row bytes");
        CheckEq(res.layout.height, 8u, "RGBA16 line-stride keeps explicit height");
        CheckEq(res.layout.level_bytes, 64u, "RGBA16 line-stride level bytes");

        const N64TmemTileConfig rgba32 =
            MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_32b, 0, 0, 1, 8, 4);
        const N64TmemResolution res32 = n64_tmem_resolve_tile(fixture.table, rgba32);
        Check(res32.found && res32.interior_level, "RGBA32 line-stride fallback resolves");
        CheckEq(res32.layout.width, 2u, "RGBA32 line-stride width from 8-byte line");
        CheckEq(res32.layout.row_bytes, 8u, "RGBA32 line-stride row bytes");
        CheckEq(res32.layout.height, 4u, "RGBA32 line-stride keeps explicit height");
        CheckEq(res32.layout.level_bytes, 32u, "RGBA32 line-stride level bytes");
    }

    // A line that cannot hold a whole texel on the fallback path fails closed.
    {
        Fixture fixture{};
        fixture.RecordLoad(0x0000, 4096, 0, Payload{ 4096, 4096, 4096, 0 });
        N64TmemTileConfig badLine =
            MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, 0, 1, 16, 8);
        badLine.line_size_bytes = 1; // 8 bits is not a whole RGBA16 texel
        const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, badLine);
        Check(!res.found && !res.interior_level, "non-texel-aligned line fallback fails closed");

        N64TmemTileConfig tooSmall =
            MakeTile(0x0100, G_IM_FMT_RGBA, G_IM_SIZ_32b, 0, 0, 1, 8, 4);
        tooSmall.line_size_bytes = 1; // 8 bits < one RGBA32 texel
        const N64TmemResolution res32 = n64_tmem_resolve_tile(fixture.table, tooSmall);
        Check(!res32.found && !res32.interior_level, "sub-texel line fallback fails closed");
    }
}

N64ImportDimensionParams MakeImportDimensionParams(uint8_t fmt, uint8_t siz,
                                                   const View& view, const N64TmemTileConfig& tile,
                                                   uint8_t cms, uint8_t cmt,
                                                   float h_byte_scale = 1.0f,
                                                   float v_pixel_scale = 1.0f) {
    N64ImportDimensionParams p{};
    p.fmt = fmt;
    p.siz = siz;
    p.size_bytes = view.size_bytes;
    p.line_size_bytes = view.line_bytes;
    p.full_image_line_size_bytes = view.full_line_bytes;
    p.fallback_line_size_bytes = view.fallback_line_bytes;
    p.uls = tile.uls;
    p.ult = tile.ult;
    p.lrs = tile.lrs;
    p.lrt = tile.lrt;
    p.masks = tile.masks;
    p.maskt = tile.maskt;
    p.cms = cms;
    p.cmt = cmt;
    p.h_byte_scale = h_byte_scale;
    p.v_pixel_scale = v_pixel_scale;
    return p;
}

void TestImportTrimDimensionsParity() {
    const std::vector<uint8_t> source = MakeSyntheticParticleSource();
    Fixture fixture{};
    fixture.RecordLoad(0x0000, kParticleLoadBytes, 0,
                       Payload{ kParticleLoadBytes, kParticleLoadBytes, kParticleLoadBytes, 0 });
    fixture.RecordLoad(0x0100, kParticleLoadBytes, 0,
                       Payload{ kParticleLoadBytes, kParticleLoadBytes, kParticleLoadBytes,
                                kParticleLoadBytes });
    // Exact-base I4 tile at TMEM 0x100 with stale 32x32 TileSize and line 1:
    // the importer planner starts from the 16x256 payload view and crops it to
    // the 16x32 size used for UV normalization by tri sizing. The stale clamp
    // must not pair an untrimmed 16x256 upload with a 16x32 UV denominator.
    const N64TmemTileConfig exact =
        MakeTile(0x0100, G_IM_FMT_I, G_IM_SIZ_4b, 0, 0, 1, 32, 32);
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, exact);
    Check(res.found && !res.interior_level, "trim parity exact-base I4 tile resolves");
    const View view = BuildView(fixture, exact, res, source.data());
    const RefI4Plan imported = PlanI4FromViewReference(view);
    CheckEq(imported.width, 16u, "trim parity raw I4 width before clamp trim");
    CheckEq(imported.height, 256u, "trim parity raw I4 height before clamp trim");
    CheckEq(imported.stride_bytes, 8u, "trim parity raw I4 stride");
    const N64ImportDimensionParams params =
        MakeImportDimensionParams(G_IM_FMT_I, G_IM_SIZ_4b, view, exact, G_TX_CLAMP, G_TX_CLAMP);
    const N64TmemImportDimensions planned = n64_plan_import_dimensions(params);
    CheckEq(planned.width, 16u, "import planner I4 trim width");
    CheckEq(planned.height, 32u, "import planner I4 trim height");
    const N64TmemTriTextureSizes sizes =
        ComputeTriSizesFromView(view, exact, G_TX_CLAMP, G_TX_CLAMP);
    CheckEq(sizes.width, planned.width, "tri width matches planned I4 upload width");
    CheckEq(sizes.height, planned.height, "tri height matches planned I4 upload height");

    // Normalized bottom V with the trimmed upload (height 32) addresses row
    // 15; the old mixed geometry (upload 256, tri denominator 32) addresses
    // row 120. The asymmetric fixture must distinguish those rows.
    const uint32_t upload_h = planned.height;
    const uint32_t norm_num = 15u;
    const uint32_t norm_den = sizes.height;
    const uint32_t trimmed_row = upload_h > 0 ? (norm_num * upload_h) / norm_den : 0u;
    const uint32_t old_row = imported.height > 0 ? (norm_num * imported.height) / norm_den : 0u;
    CheckEq(trimmed_row, 15u, "planned upload maps bottom V to row 15");
    CheckEq(old_row, 120u, "untrimmed upload would map bottom V to row 120");
    Check(ExpectedParticleNibble(source, kParticleLoadBytes, 1u, trimmed_row) !=
              ExpectedParticleNibble(source, kParticleLoadBytes, 1u, old_row),
          "asymmetric fixture distinguishes row 15 from row 120");
    // Decode the planned trimmed crop (width x height from the payload address
    // with row stride 8) and verify rows 0..15 come from the top of the block.
    bool sampled_ok = view.addr != nullptr && planned.width == 16u && planned.height == 32u;
    for (uint32_t y = 0; y < 16u && sampled_ok; ++y) {
        for (uint32_t x = 0; x < 16u; ++x) {
            const uint32_t clr_idx = y * (imported.stride_bytes * 2u) + x;
            const uint8_t byte = view.addr[clr_idx / 2u];
            const uint8_t value =
                static_cast<uint8_t>((byte >> (4u - (clr_idx % 2u) * 4u)) & 0xF);
            if (value != ExpectedParticleNibble(source, kParticleLoadBytes, x, y)) {
                sampled_ok = false;
                break;
            }
        }
    }
    Check(sampled_ok, "planned I4 crop samples rows 0..15 of payload");

    // Planner formula coverage across formats (same dimensions the importers
    // upload): RGBA16/32, IA4, CI4/CI8, plus mask-period and invalid cases.
    {
        View v = view;
        N64TmemTileConfig t = exact;
        t.uls = 0; t.ult = 0; t.lrs = 15 * 4.0f; t.lrt = 7 * 4.0f; // 16x8
        v.line_bytes = 8; v.full_line_bytes = 8; v.size_bytes = 2048; v.fallback_line_bytes = 8;
        const N64TmemImportDimensions rgba16 = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_RGBA, G_IM_SIZ_16b, v, t, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(rgba16.width, 4u, "import planner RGBA16 width");
        CheckEq(rgba16.height, 8u, "import planner RGBA16 clamp height");

        t.lrs = 7 * 4.0f; t.lrt = 3 * 4.0f; // 8x4
        const N64TmemImportDimensions rgba32 = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_RGBA, G_IM_SIZ_32b, v, t, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(rgba32.width, 2u, "import planner RGBA32 width");
        CheckEq(rgba32.height, 4u, "import planner RGBA32 clamp height");

        t.lrs = 15 * 4.0f; t.lrt = 31 * 4.0f; // 16x32
        const N64TmemImportDimensions ia4 = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_IA, G_IM_SIZ_4b, v, t, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(ia4.width, 16u, "import planner IA4 width");
        CheckEq(ia4.height, 32u, "import planner IA4 clamp height");

        const N64TmemImportDimensions ci4 = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_CI, G_IM_SIZ_4b, v, t, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(ci4.width, 16u, "import planner CI4 width");
        CheckEq(ci4.height, 32u, "import planner CI4 clamp height");

        t.lrs = 7 * 4.0f; t.lrt = 31 * 4.0f; // 8x32
        const N64TmemImportDimensions ci8 = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_CI, G_IM_SIZ_8b, v, t, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(ci8.width, 8u, "import planner CI8 width");
        CheckEq(ci8.height, 32u, "import planner CI8 clamp height");

        // Unclamped tile keeps the full 16x256 payload dimensions.
        N64TmemTileConfig unclamped = exact;
        unclamped.lrs = 15 * 4.0f; unclamped.lrt = 255 * 4.0f;
        v.size_bytes = 2048; v.line_bytes = 2048; v.full_line_bytes = 2048; v.fallback_line_bytes = 8;
        const N64TmemImportDimensions full = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_I, G_IM_SIZ_4b, v, unclamped, 0, 0));
        CheckEq(full.width, 16u, "import planner unclamped I4 width");
        CheckEq(full.height, 256u, "import planner unclamped I4 height");

        // Mask-period trim on CI8: 64x64 -> 32x32 for masks 5/5.
        N64TmemTileConfig masked = t;
        masked.lrs = 31 * 4.0f; masked.lrt = 31 * 4.0f; // 32x32
        masked.masks = 5; masked.maskt = 5;
        const N64TmemImportDimensions m = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_CI, G_IM_SIZ_8b, v, masked, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(m.width, 8u, "import planner mask/CLAMP width stays line width");
        CheckEq(m.height, 32u, "import planner mask/CLAMP height");
        {
            View v64 = v;
            v64.line_bytes = 64; v64.full_line_bytes = 64; v64.size_bytes = 4096;
            v64.fallback_line_bytes = 64;
            N64TmemTileConfig tile64 = masked;
            tile64.lrs = 31 * 4.0f; tile64.lrt = 31 * 4.0f; // clamp 32x32, masks 5
            const N64TmemImportDimensions mm = n64_plan_import_dimensions(
                MakeImportDimensionParams(G_IM_FMT_CI, G_IM_SIZ_8b, v64, tile64, G_TX_CLAMP, G_TX_CLAMP));
            CheckEq(mm.width, 32u, "import planner mask period trims width 64 to 32");
            CheckEq(mm.height, 32u, "import planner mask period trims height 64 to 32");
        }

        const N64TmemImportDimensions invalid = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_RGBA, G_IM_SIZ_4b, v, exact, G_TX_CLAMP, G_TX_CLAMP));
        CheckEq(invalid.width, 0u, "import planner unsupported format width is zero");
        CheckEq(invalid.height, 0u, "import planner unsupported format height is zero");
    }

    // CI horizontal byte-scale helper is shared by the planner and CI4/CI8
    // importers: valid positive finite scales multiply/truncate, corrupt or
    // non-finite scales leave the line unchanged instead of triggering UB,
    // and oversized products saturate.
    CheckEq(n64_scale_ci_line_bytes(8u, 1.0f), 8u, "CI line scale identity");
    CheckEq(n64_scale_ci_line_bytes(8u, 2.0f), 16u, "CI line scale double");
    CheckEq(n64_scale_ci_line_bytes(8u, 1.5f), 12u, "CI line scale fractional truncation");
    CheckEq(n64_scale_ci_line_bytes(8u, std::numeric_limits<float>::quiet_NaN()), 8u,
            "CI line scale NaN fallback");
    CheckEq(n64_scale_ci_line_bytes(8u, -1.0f), 8u, "CI line scale negative fallback");
    CheckEq(n64_scale_ci_line_bytes(0x80000000u, 4.0f), 4294967295u,
            "CI line scale saturates oversized product");
    {
        View v = view;
        v.size_bytes = 256; v.line_bytes = 8; v.full_line_bytes = 8; v.fallback_line_bytes = 8;
        N64TmemTileConfig t = exact;
        t.lrs = 15 * 4.0f; t.lrt = 15 * 4.0f; // 16x16
        const N64TmemImportDimensions scaled = n64_plan_import_dimensions(
            MakeImportDimensionParams(G_IM_FMT_CI, G_IM_SIZ_8b, v, t, G_TX_CLAMP, G_TX_CLAMP, 2.0f, 1.0f));
        CheckEq(scaled.width, 16u, "import planner CI8 h_byte_scale width");
        CheckEq(scaled.height, 16u, "import planner CI8 h_byte_scale height");
    }

    // Shared trim helper covers mask-period, CLAMP axis, and pyramid-like
    // paths consistently for importers and tri sizing.
    const N64TmemImportDimensions masked = n64_tmem_trim_import_dimensions(
        64, 64, 32, 32, 5, 5, G_TX_CLAMP, G_TX_CLAMP, 1.0f, 1.0f);
    CheckEq(masked.width, 32u, "trim helper mask period trims width");
    CheckEq(masked.height, 32u, "trim helper mask period trims height");
    const N64TmemImportDimensions clampS = n64_tmem_trim_import_dimensions(
        64, 16, 32, 16, 0, 0, G_TX_CLAMP, 0, 1.0f, 1.0f);
    CheckEq(clampS.width, 32u, "trim helper CLAMP S trims width");
    CheckEq(clampS.height, 16u, "trim helper non-CLAMP T preserves height");
    const N64TmemImportDimensions unclamped = n64_tmem_trim_import_dimensions(
        16, 256, 32, 32, 0, 0, 0, 0, 1.0f, 1.0f);
    CheckEq(unclamped.width, 16u, "trim helper unclamped preserves small width");
    CheckEq(unclamped.height, 256u, "trim helper unclamped preserves tall height");
    const N64TmemImportDimensions pyramid = n64_tmem_trim_import_dimensions(
        36, 36, 32, 32, 0, 0, 0, 0, 1.0f, 1.0f);
    CheckEq(pyramid.width, 32u, "trim helper pyramid-like trims width");
    CheckEq(pyramid.height, 32u, "trim helper pyramid-like trims height");
}

void TestZeroMaskHDAndAddressEdgeCases() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* load_addr = source.data() + kI8LoadSourceOffset;
    Fixture fixture{};
    SetupI8LoadFixture(fixture);
    const N64TmemTileConfig tile = MakeI8InteriorTile();
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
    Check(res.found && res.interior_level, "HD/address test base resolution");

    // HD-scaled payloads keep the legacy payload view and skip interior layout.
    const View hdView = BuildView(fixture, tile, res, load_addr, true);
    Check(!hdView.interior_level, "HD-scaled view disables interior layout");
    Check(!hdView.apply_address_offset, "HD-scaled view does not apply interior offset");
    CheckEq(hdView.level_offset_bytes, 0u, "HD-scaled view clears level offset");
    Check(hdView.addr == load_addr, "HD-scaled view address stays at payload base");
    CheckEq(hdView.size_bytes, 4096u, "HD-scaled view keeps payload size");
    CheckEq(hdView.line_bytes, 4096u, "HD-scaled view keeps payload line");
    CheckEq(hdView.full_line_bytes, 4096u, "HD-scaled view keeps payload full line");
    CheckEq(hdView.fallback_line_bytes, 32u, "HD-scaled view keeps tile fallback line");
    CheckEq(hdView.orig_size_bytes, 4096u, "HD-scaled view keeps payload original size");

    // Missing address suppresses only the pointer offset; interior sizing stays.
    const View noAddrView = BuildView(fixture, tile, res, load_addr, false, false);
    Check(noAddrView.addr == nullptr, "missing address yields null view address");
    Check(noAddrView.interior_level, "missing address keeps interior layout metadata");
    Check(!noAddrView.apply_address_offset, "missing address does not apply offset");
    CheckEq(noAddrView.level_offset_bytes, 0x800u, "missing address preserves level offset metadata");
    CheckEq(noAddrView.size_bytes, kI8InteriorBytes, "missing address keeps interior view size");
    CheckEq(noAddrView.line_bytes, 32u, "missing address keeps interior row stride");

    // Not-found resolution preserves payload parameters and never applies layout.
    N64TmemResolution missing{};
    N64TmemViewPlanParams params{};
    params.has_addr = true;
    params.payload_size_bytes = 123;
    params.payload_line_size_bytes = 4;
    params.payload_full_line_size_bytes = 5;
    params.payload_orig_size_bytes = 6;
    params.tile_line_size_bytes = 7;
    const N64TmemViewPlan plan = n64_tmem_make_view_plan(missing, params);
    Check(!plan.found && !plan.interior_level && !plan.apply_address_offset,
          "not-found view plan is inert");
    CheckEq(plan.size_bytes, 123u, "not-found view preserves payload size");
    CheckEq(plan.line_size_bytes, 4u, "not-found view preserves payload line");
    CheckEq(plan.full_image_line_size_bytes, 5u, "not-found view preserves payload full line");
    CheckEq(plan.orig_size_bytes, 6u, "not-found view preserves payload original size");
    CheckEq(plan.fallback_line_size_bytes, 7u, "not-found view preserves tile line fallback");
}

void TestZeroMaskOverlapNullAndSourceKey() {
    std::vector<uint8_t> sourceA(4096, 0x11);
    std::vector<uint8_t> sourceB(4096, 0x22);
    Fixture fixture{};
    n64_tmem_reset(fixture.table);
    fixture.payloads.fill({});
    const int regionA = fixture.RecordLoad(0x0000, 4096, 0, Payload{ 4096, 4096, 4096 });
    const int regionB = fixture.RecordLoad(0x0080, 4096, 1, Payload{ 4096, 4096, 4096 });
    Check(regionA != regionB, "overlapping load regions use distinct table entries");
    const N64TmemTileConfig tile = MakeI8InteriorTile();
    const N64TmemResolution res = n64_tmem_resolve_tile(fixture.table, tile);
    Check(res.found && res.interior_level, "overlapping interior tile resolves");
    CheckEq(res.region_index, regionB, "newest overlapping covering region wins");
    CheckEq(res.level_offset_bytes, 0x400u, "overlapping interior offset relative to newer base");
    CheckEq(res.level_bytes, 3072u, "overlapping interior remaining bytes");
    CheckEq(res.layout.height, 96u, "overlapping interior clamped height");
    const View view = BuildView(fixture, tile, res, sourceB.data());
    const bool overlapAddrValid = PointerInRange(view.addr, sourceB.data(), sourceB.size());
    Check(overlapAddrValid, "overlapping view address is inside the newer payload");
    if (overlapAddrValid) {
        CheckEq(ByteOffset(sourceB.data(), view.addr), 0x400u,
                "overlapping view address relative to newer payload base");
        Check(view.addr != sourceA.data(),
              "overlapping view address is payload-local to the newer load");
    }

    const N64TmemResolution onlyOld = n64_tmem_resolve_tile_if(
        fixture.table, tile, [&](int index) { return index == regionA; });
    Check(onlyOld.found && onlyOld.region_index == regionA && onlyOld.interior_level,
          "usable predicate skips newer overlapping region and falls to older covering region");
    CheckEq(onlyOld.level_offset_bytes, 0x800u, "older covering region offset");
    CheckEq(onlyOld.layout.height, 64u, "older covering region clamped height");

    const N64TmemResolution noneUsable = n64_tmem_resolve_tile_if(
        fixture.table, tile, [](int) { return false; });
    Check(!noneUsable.found && noneUsable.region_index == -1,
          "no usable covering or fallback region resolves nothing");

    const N64TmemSourceKey keyBefore = n64_tmem_make_source_key(res, fixture.table);
    const int reloadB = fixture.RecordLoad(0x0080, 4096, 1, Payload{ 4096, 4096, 4096 });
    CheckEq(reloadB, regionB, "same-base reload reuses region entry");
    const N64TmemResolution afterReload = n64_tmem_resolve_tile(fixture.table, tile);
    const N64TmemSourceKey keyAfter = n64_tmem_make_source_key(afterReload, fixture.table);
    Check(!n64_tmem_source_key_equal(keyBefore, keyAfter), "same-base reload changes source key");
    Check(n64_tmem_needs_import(false, keyAfter, true, keyBefore),
          "same-base reload invalidates a previously imported slot");

    // Zero-mask tile geometry identity: two tiles over the same load with the
    // same resolved address and total byte size but different width/stride.
    Fixture keyFixture{};
    SetupI8LoadFixture(keyFixture);
    const N64TmemTileConfig tileA = MakeI8InteriorTile(4); // 32x128 -> layout 32x64 row 32
    const N64TmemTileConfig tileB = MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 2,
                                             16, 128); // -> layout 16x128 row 16
    const N64TmemResolution resA = n64_tmem_resolve_tile(keyFixture.table, tileA);
    const N64TmemResolution resB = n64_tmem_resolve_tile(keyFixture.table, tileB);
    Check(resA.found && resB.found, "geometry identity fixtures resolve");
    CheckEq(resA.layout.width, 32u, "geometry A layout width");
    CheckEq(resA.layout.height, 64u, "geometry A layout height");
    CheckEq(resA.layout.row_bytes, 32u, "geometry A layout row bytes");
    CheckEq(resB.layout.width, 16u, "geometry B layout width");
    CheckEq(resB.layout.height, 128u, "geometry B layout height");
    CheckEq(resB.layout.row_bytes, 16u, "geometry B layout row bytes");
    CheckEq(resA.level_bytes, resB.level_bytes, "geometry variants share total byte size");
    const N64TmemSourceKey keyA = n64_tmem_make_source_key(resA, keyFixture.table);
    const N64TmemSourceKey keyA2 = n64_tmem_make_source_key(resA, keyFixture.table);
    const N64TmemSourceKey keyB = n64_tmem_make_source_key(resB, keyFixture.table);
    Check(n64_tmem_source_key_equal(keyA, keyA2), "same geometry source key is stable");
    Check(!n64_tmem_source_key_equal(keyA, keyB), "tile geometry change alters source key");
    Check(n64_tmem_needs_import(false, keyB, true, keyA),
          "tile geometry change invalidates the imported slot");
    Check(!n64_tmem_needs_import(false, keyA2, true, keyA),
          "unchanged geometry does not re-import");

    // Invalid or missing region indices yield a safe zero-generation key.
    const N64TmemSourceKey missingKey = n64_tmem_make_source_key(N64TmemResolution{}, fixture.table);
    Check(!missingKey.found && missingKey.region_index == -1 && missingKey.generation == 0,
          "missing resolution yields zero source key");
    N64TmemResolution invalidIndex{};
    invalidIndex.found = true;
    invalidIndex.region_index = N64_TMEM_MAX_LOADED_REGIONS;
    const N64TmemSourceKey invalidKey = n64_tmem_make_source_key(invalidIndex, fixture.table);
    Check(invalidKey.generation == 0, "out-of-range region index yields zero generation");
    N64TmemResolution negativeIndex{};
    negativeIndex.found = true;
    negativeIndex.region_index = -1;
    const N64TmemSourceKey negativeKey = n64_tmem_make_source_key(negativeIndex, fixture.table);
    Check(negativeKey.generation == 0, "negative region index yields zero generation");
}

void TestZeroMaskTextureCacheKeyGeometry() {
    const std::vector<uint8_t> source = MakeSyntheticI8Source();
    const uint8_t* addr = source.data() + kI8ResolvedSourceOffset;
    Fixture fixture{};
    SetupI8LoadFixture(fixture);
    const N64TmemTileConfig tileA = MakeI8InteriorTile(4); // layout 32x64, row 32
    const N64TmemTileConfig tileB =
        MakeTile(kI8RenderTmemWord, G_IM_FMT_I, G_IM_SIZ_8b, 0, 0, 2, 16, 128); // layout 16x128, row 16
    const N64TmemResolution resA = n64_tmem_resolve_tile(fixture.table, tileA);
    const N64TmemResolution resB = n64_tmem_resolve_tile(fixture.table, tileB);
    Check(resA.found && resB.found, "texture cache geometry fixtures resolve");
    CheckEq(resA.layout.level_bytes, 2048u, "cache fixture geometry A byte size");
    CheckEq(resB.layout.level_bytes, 2048u, "cache fixture geometry B byte size");

    // Hard-code the key geometry arguments so this test isolates cache-key
    // behavior from the resolver under test.
    const TextureCacheKey keyA =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 32u, 64u, 32u);
    const TextureCacheKey keyA2 =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 32u, 64u, 32u);
    const TextureCacheKey keyB =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 16u, 128u, 16u);
    const TextureCacheKey keyRowOnly =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 32u, 64u, 16u);
    const TextureCacheKey keyWidthOnly =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 16u, 64u, 32u);
    const TextureCacheKey keyHeightOnly =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 32u, 128u, 32u);
    Check(keyA == keyA2, "same interior geometry produces equal texture cache keys");
    Check(!(keyA == keyB), "texture cache key distinguishes interior tile geometry");
    Check(!(keyA == keyRowOnly), "texture cache key distinguishes row stride at equal dimensions");
    Check(!(keyA == keyWidthOnly), "texture cache key distinguishes width at equal row stride");
    Check(!(keyA == keyHeightOnly), "texture cache key distinguishes height at equal row stride");
    CheckEq(keyA.layout_width, 32u, "texture cache key layout width A");
    CheckEq(keyA.layout_height, 64u, "texture cache key layout height A");
    CheckEq(keyA.layout_row_bytes, 32u, "texture cache key layout row bytes A");
    CheckEq(keyB.layout_width, 16u, "texture cache key layout width B");
    CheckEq(keyB.layout_height, 128u, "texture cache key layout height B");
    CheckEq(keyB.layout_row_bytes, 16u, "texture cache key layout row bytes B");

    const TextureCacheKey legacyA =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u);
    const TextureCacheKey legacyB =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u);
    const TextureCacheKey explicitZero =
        MakeTextureCacheKey(addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, 0u, 0u, 0u);
    Check(legacyA == legacyB, "legacy 7-argument texture cache key stays back-compatible");
    Check(legacyA == explicitZero, "legacy cache key equals explicit zero geometry key");
    CheckEq(legacyA.layout_width, 0u, "legacy cache key defaults layout width to zero");
    CheckEq(legacyA.layout_height, 0u, "legacy cache key defaults layout height to zero");
    CheckEq(legacyA.layout_row_bytes, 0u, "legacy cache key defaults layout row bytes to zero");
    CheckEq(legacyA.import_width, 0u, "legacy cache key defaults import width to zero");
    CheckEq(legacyA.import_height, 0u, "legacy cache key defaults import height to zero");
    Check(!(legacyA == keyA), "geometry-aware cache key differs from legacy key");

    const TextureCacheKey layoutInterior = MakeTextureCacheKeyForLayout(
        addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, true, 32u, 64u, 32u);
    const TextureCacheKey layoutNonInterior = MakeTextureCacheKeyForLayout(
        addr, G_IM_FMT_I, G_IM_SIZ_8b, 0, nullptr, nullptr, 2048u, false, 32u, 64u, 32u);
    Check(layoutInterior == keyA, "interior layout helper forwards geometry to key");
    Check(layoutNonInterior == legacyA, "non-interior layout helper zeroes geometry in key");

    // Trim-dependent upload dimensions are part of the cache identity even
    // when the address, format, size and interior layout are identical.
    const TextureCacheKey trimA = MakeTextureCacheKeyForLayout(
        addr, G_IM_FMT_I, G_IM_SIZ_4b, 0, nullptr, nullptr, 2048u, false, 0u, 0u, 0u, 16u, 32u);
    const TextureCacheKey trimB = MakeTextureCacheKeyForLayout(
        addr, G_IM_FMT_I, G_IM_SIZ_4b, 0, nullptr, nullptr, 2048u, false, 0u, 0u, 0u, 16u, 256u);
    const TextureCacheKey trimA2 = MakeTextureCacheKeyForLayout(
        addr, G_IM_FMT_I, G_IM_SIZ_4b, 0, nullptr, nullptr, 2048u, false, 0u, 0u, 0u, 16u, 32u);
    CheckEq(trimA.import_width, 16u, "import-dimension cache key width");
    CheckEq(trimA.import_height, 32u, "import-dimension cache key height");
    Check(trimA == trimA2, "same trimmed import dimensions produce equal keys");
    Check(!(trimA == trimB), "cache key distinguishes trimmed vs untrimmed upload height");
    Check(!(trimA == legacyA), "trimmed import key differs from legacy zero-dimension key");

    TextureCacheKey aggregate{};
    aggregate.texture_addr = addr;
    aggregate.fmt = G_IM_FMT_I;
    aggregate.siz = G_IM_SIZ_8b;
    CheckEq(aggregate.layout_width, 0u, "default TextureCacheKey layout width is zero");
    CheckEq(aggregate.layout_height, 0u, "default TextureCacheKey layout height is zero");
    CheckEq(aggregate.layout_row_bytes, 0u, "default TextureCacheKey layout row bytes is zero");
    CheckEq(aggregate.import_width, 0u, "default TextureCacheKey import width is zero");
    CheckEq(aggregate.import_height, 0u, "default TextureCacheKey import height is zero");

    {
        GfxTextureCache trimCache;
        TextureCacheNode* trimSlots[2] = { nullptr, nullptr };
        trimCache.Clear(trimSlots, 2);
        TextureCacheNode* tA = trimCache.Insert(trimA, 11);
        TextureCacheNode* tB = trimCache.Insert(trimB, 12);
        Check(tA != nullptr && tB != nullptr, "trim-dimension cache entries insert");
        CheckEq(trimCache.map.size(), size_t{ 2 }, "trim-dimension cache keeps two distinct entries");
        Check(trimCache.Find(trimA) != nullptr && trimCache.Find(trimB) != nullptr,
              "trim-dimension cache finds both dimension variants");
    }

    // Cache-map integration: same address, format, palette and byte size but
    // different interior geometry must be two distinct live entries.
    GfxTextureCache cache;
    TextureCacheNode* slots[2] = { nullptr, nullptr };
    cache.Clear(slots, 2);
    TextureCacheNode* nodeA = cache.Insert(keyA, 7);
    TextureCacheNode* nodeB = cache.Insert(keyB, 9);
    Check(nodeA != nullptr && nodeB != nullptr, "geometry cache entries insert");
    CheckEq(cache.map.size(), size_t{ 2 }, "geometry cache stores two distinct entries");
    TextureCacheNode* foundA = cache.Find(keyA);
    TextureCacheNode* foundB = cache.Find(keyB);
    Check(foundA != nullptr && foundA->second.texture_id == 7u,
          "geometry cache finds entry A by geometry key");
    Check(foundB != nullptr && foundB->second.texture_id == 9u,
          "geometry cache finds entry B by geometry key");
    Check(cache.Find(legacyA) == nullptr,
          "geometry-aware cache lookup misses legacy zero-geometry key");
    slots[0] = nodeA;
    slots[1] = nodeB;
    const size_t removed = cache.DeleteExact(addr, slots, 2);
    CheckEq(removed, size_t{ 2 }, "DeleteExact removes both layout-distinct entries at one address");
    Check(slots[0] == nullptr && slots[1] == nullptr && cache.map.empty(),
          "DeleteExact clears layout-distinct cache entries and slots");
}

void TestLegacyNegativeControl() {
    // Simulate the pre-fix two-slot rule directly: slot = tmem != 0, latest
    // nonzero-slot load wins, no interior level offset/layout.
    struct LegacySlot {
        uint16_t base = 0;
        uint32_t span = 0;
        bool valid = false;
    };
    std::array<LegacySlot, 2> slots{};
    auto legacy_load = [&](uint8_t slot, uint16_t base, uint32_t span) {
        slots[slot & 1] = LegacySlot{ base, span, true };
    };
    legacy_load(1, 0x0180, 512);
    legacy_load(1, 0x01C0, 128);
    legacy_load(0, 0x0000, 2746);
    const LegacySlot legacy_tile1 = slots[1];
    int neg_checks = 0;
    int neg_failures = 0;
    auto neg_check = [&](bool condition, const char* what) {
        ++neg_checks;
        if (!condition) {
            ++neg_failures;
            std::fprintf(stderr, "NEGATIVE_CONTROL FAIL: %s\n", what);
        }
    };
    neg_check(legacy_tile1.valid && legacy_tile1.base == 0x01C0 && legacy_tile1.span == 128,
              "legacy two-slot rule shadows the 0x100 tile with the 0x1C0 load");
    neg_check(legacy_tile1.base != 0x0000, "legacy two-slot rule does not resolve the mip chain");
    neg_check(legacy_tile1.span != 2746, "legacy two-slot rule loses the chain span");
    g_negative_control_failures = neg_failures;
    if (neg_failures == 0) {
        std::printf("NEGATIVE_CONTROL: PASS checks=%d failures=0\n", neg_checks);
    } else {
        std::printf("NEGATIVE_CONTROL: FAIL checks=%d failures=%d\n", neg_checks, neg_failures);
    }
}

} // namespace

int main() {
    TestWorldCellMipChainResolution();
    TestRgba16MipDecodeAndStride();
    TestFallbackPreservation();
    TestRegionPriorityAndBoundedTable();
    TestLevelLayoutFormats();
    TestFailClosedWithoutLoad();
    TestTriTextureSizingInteriorLevels();
    TestPartialRowFailClosed();
    TestSourceKeyInvalidation();
    TestNullAddressUsablePredicate();
    TestLoadTileSpan();
    TestImageRectangleGeometry();
    TestZeroMaskInteriorI8TileGeometry();
    TestZeroMaskExplicitMaskAndStarfieldPreserved();
    TestZeroMaskLegitimateOneByOnePreserved();
    TestZeroMaskPartialInsufficientUnsupported();
    TestZeroMaskInteriorLineStrideParticleTiles();
    TestZeroMaskInteriorLineStrideFormatsAndGuards();
    TestImportTrimDimensionsParity();
    TestZeroMaskHDAndAddressEdgeCases();
    TestZeroMaskOverlapNullAndSourceKey();
    TestZeroMaskTextureCacheKeyGeometry();
    TestLegacyNegativeControl();

    if (g_failures != 0 || g_negative_control_failures != 0) {
        std::printf("RESULT: FAIL checks=%d failures=%d\n", g_checks,
                    g_failures + g_negative_control_failures);
        return 1;
    }
    std::printf("RESULT: PASS checks=%d failures=0\n", g_checks);
    std::printf("TEXTURE_IMPORT_HOST_TEST: PASS\n");
    return 0;
}
