// Host regression for Fast3D TMEM loaded-region tracking and RGBA16 mip import.
//
// Synthetic fixture only (no game ROM or extracted assets):
//   * one 0xAB8-byte RGBA16 mip chain loaded linearly at TMEM word 0
//     (32x32, 16x16, 8x8, 4x4, 2x2, 1x1 levels),
//   * one 16x32 I8 load at TMEM 0x180 exposed as a 32x32 I4 tile,
//   * one 8x16 I8 load at TMEM 0x1C0 exposed as a 16x16 I4 tile,
//   * six render tiles at TMEM words 0/0x100/0x140/0x150/0x154/0x156.
//
// The fixture is designed to catch:
//   * two-slot (tmem != 0) collapse where the 0x1C0 load shadows the mip chain,
//   * missing interior level offset/layout (16x16 level at byte 0x800),
//   * fallback slot loss when a tile's own slot is empty,
//   * RGBA16 stride drift (level 0 must decode 32x32 with a 32-texel stride),
//   * overwrite priority and bounded-region eviction.

#include "fast/n64_tmem.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using namespace Fast;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

struct Payload {
    uint32_t size_bytes = 0;
    uint32_t line_bytes = 0;
    uint32_t full_line_bytes = 0;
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
};

View BuildView(const Fixture& fixture, const N64TmemTileConfig& tile, const N64TmemResolution& resolution,
               const uint8_t* chain) {
    View view{};
    view.fallback_line_bytes = tile.line_size_bytes;
    if (!resolution.found || resolution.region_index < 0 ||
        resolution.region_index >= N64_TMEM_MAX_LOADED_REGIONS) {
        return view;
    }
    const Payload& payload = fixture.payloads[resolution.region_index];
    N64TmemViewPlanParams params{};
    params.hd_scaled = false;
    params.has_addr = true;
    params.payload_size_bytes = payload.size_bytes;
    params.payload_line_size_bytes = payload.line_bytes;
    params.payload_full_line_size_bytes = payload.full_line_bytes;
    params.payload_orig_size_bytes = payload.size_bytes;
    params.tile_line_size_bytes = tile.line_size_bytes;
    const N64TmemViewPlan plan = n64_tmem_make_view_plan(resolution, params);
    view.addr = chain + (plan.apply_address_offset ? plan.level_offset_bytes : 0);
    view.size_bytes = plan.size_bytes;
    view.line_bytes = plan.line_size_bytes;
    view.full_line_bytes = plan.full_image_line_size_bytes;
    view.fallback_line_bytes = plan.fallback_line_size_bytes;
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
    TestLegacyNegativeControl();

    if (g_failures != 0) {
        std::printf("RESULT: FAIL checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    std::printf("RESULT: PASS checks=%d failures=0\n", g_checks);
    std::printf("TEXTURE_IMPORT_HOST_TEST: PASS\n");
    return 0;
}
