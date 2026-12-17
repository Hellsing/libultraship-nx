// Host regression for Fast3D mutable-texture cache coherence.
//
// Synthetic RGBA16 texture data only (no game ROM/assets). Uses the real
// production Fast::GfxTextureCache / MakeTextureCacheKey logic and the real
// RGBA16 import/decoder helpers from include/fast/n64_tmem.h.
//
// The test models the two producer paths that read a mutable image buffer:
//   * chunked RGBA16 tiles at base + 0x800 * k (G_LOADBLOCK keys),
//   * Sprite2D subragions at base + 0x280 * y (G_LOADTILE keys).
// Importing texture A and then overwriting the same address with B must not
// reuse the cached A GPU texture once a range invalidation covers the buffer.

#include "fast/n64_tmem.h"
#include "fast/texture_cache.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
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

// G_IM_FMT_RGBA=0, G_IM_SIZ_16b=2, G_INVALTEXCACHE=0x34.
constexpr uint8_t kFmtRgba = 0;
constexpr uint8_t kSiz16b = 2;
constexpr uint8_t kInvalTexCache = 0x34;
constexpr uint32_t kImageBytes = 0x28000; // 320x256 RGBA16 / 320x240 fits
constexpr uint32_t kSpriteBytes = 0x25800; // 320x240 RGBA16
constexpr uint32_t kChunkBytes = 0x800;    // 32x32 RGBA16 block

void FillImage(std::vector<uint8_t>& buffer, size_t offset, size_t length,
               uint16_t rgba16_texel) {
    const uint8_t hi = static_cast<uint8_t>(rgba16_texel >> 8);
    const uint8_t lo = static_cast<uint8_t>(rgba16_texel & 0xFF);
    for (size_t i = 0; i < length; ++i) {
        buffer[offset + 2 * i + 0] = hi;
        buffer[offset + 2 * i + 1] = lo;
    }
}

struct FakeGpuTexture {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba8;
    bool uploaded = false;
};

struct FakeRenderer {
    std::unordered_map<uint32_t, FakeGpuTexture> textures;
    uint32_t next_id = 1;
    uint32_t uploads = 0;

    uint32_t Allocate(GfxTextureCache& cache) {
        if (!cache.free_texture_ids.empty()) {
            uint32_t id = cache.free_texture_ids.back();
            cache.free_texture_ids.pop_back();
            return id;
        }
        return next_id++;
    }

    void ImportRgba16(uint32_t id, const uint8_t* addr, uint32_t width,
                      uint32_t height) {
        N64Rgba16ImportParams params{};
        const uint32_t line_bytes = width * 2;
        params.size_bytes = width * height * 2;
        params.line_size_bytes = line_bytes;
        params.full_image_line_size_bytes = line_bytes;
        params.fallback_line_size_bytes = line_bytes;
        params.uls = 0.0f;
        params.ult = 0.0f;
        params.lrs = static_cast<float>(width - 1) * 4.0f;
        params.lrt = static_cast<float>(height - 1) * 4.0f;
        params.cms = 2; // clamp
        params.cmt = 2; // clamp
        params.masks = 0;
        params.maskt = 0;
        params.h_byte_scale = 1.0f;
        params.v_pixel_scale = 1.0f;
        const N64Rgba16ImportPlan plan = n64_plan_rgba16_import(params);
        FakeGpuTexture& tex = textures[id];
        tex.width = plan.width;
        tex.height = plan.height;
        tex.rgba8.assign(static_cast<size_t>(plan.width) * plan.height * 4, 0);
        n64_decode_rgba16_texels(addr, plan, tex.rgba8.data());
        tex.uploaded = true;
        ++uploads;
    }

    // Mirrors the Interpreter import/cache sequence for one RGBA16 source:
    // lookup key; on hit reuse cached texture_id (no upload), on miss allocate
    // an id, insert the key and upload from the source bytes.
    uint32_t Sample(GfxTextureCache& cache, TextureCacheNode** slots, uint32_t slot,
                    const uint8_t* addr, uint32_t width, uint32_t height,
                    uint32_t key_size_bytes, bool* was_hit) {
        const TextureCacheKey key = MakeTextureCacheKey(
            addr, kFmtRgba, kSiz16b, 0, nullptr, nullptr, key_size_bytes);
        if (TextureCacheNode* node = cache.Find(key)) {
            slots[slot] = node;
            *was_hit = true;
            return node->second.texture_id;
        }
        const uint32_t id = Allocate(cache);
        TextureCacheNode* node = cache.Insert(key, id);
        slots[slot] = node;
        ImportRgba16(id, addr, width, height);
        *was_hit = false;
        return id;
    }

    uint8_t Red(uint32_t id) const {
        auto it = textures.find(id);
        if (it == textures.end() || it->second.rgba8.empty()) {
            return 0;
        }
        return it->second.rgba8[0];
    }

    uint8_t Green(uint32_t id) const {
        auto it = textures.find(id);
        if (it == textures.end() || it->second.rgba8.empty()) {
            return 0;
        }
        return it->second.rgba8[1];
    }

    uint8_t Blue(uint32_t id) const {
        auto it = textures.find(id);
        if (it == textures.end() || it->second.rgba8.empty()) {
            return 0;
        }
        return it->second.rgba8[2];
    }
};

constexpr uint16_t kRed = 0xF801;   // r5=31, a=1 -> R=255
constexpr uint16_t kBlue = 0x003F;  // b5=31, a=1 -> B=255

struct SampleKey {
    uint32_t offset;
    uint32_t key_size_bytes;
    uint32_t width;
    uint32_t height;
};

void TestLegacyStaleReuse() {
    // Controlled legacy negative case: without invalidation, overwriting the
    // same mutable buffer with B leaves every cached A key reusable.
    std::vector<uint8_t> buffer(kImageBytes, 0);
    FillImage(buffer, 0, kImageBytes / 2, kRed);
    GfxTextureCache cache;
    FakeRenderer renderer;
    TextureCacheNode* slots[6] = {};
    const SampleKey keys[] = {
        { 0, kChunkBytes, 32, 32 },
        { 0x800, kChunkBytes, 32, 32 },
        { 0x280, kSpriteBytes, 32, 32 },
        { 0x500, kSpriteBytes, 32, 32 },
    };
    for (const SampleKey& key : keys) {
        bool hit = false;
        const uint32_t id = renderer.Sample(cache, slots, 0, buffer.data() + key.offset,
                                            key.width, key.height, key.key_size_bytes, &hit);
        Check(!hit && renderer.Red(id) == 255 && renderer.Green(id) == 0,
              "legacy setup imports A");
    }
    const uint32_t uploads_before = renderer.uploads;

    FillImage(buffer, 0, kImageBytes / 2, kBlue);
    for (const SampleKey& key : keys) {
        bool hit = false;
        const uint32_t id = renderer.Sample(cache, slots, 0, buffer.data() + key.offset,
                                            key.width, key.height, key.key_size_bytes, &hit);
        Check(hit, "legacy no-invalidation lookup hits stale cache");
        Check(renderer.Red(id) == 255 && renderer.Green(id) == 0,
              "legacy no-invalidation still renders stale A (B not uploaded)");
    }
    Check(renderer.uploads == uploads_before,
          "legacy stale cache suppresses every B upload");
}

void TestRangeInvalidationCoherence() {
    // Real source-derived scenario: a buffer range [base, base + 0x28000)
    // with chunked offsets and Sprite2D band offsets, plus adjacent entries
    // outside the range that must stay cached.
    std::vector<uint8_t> storage(0x30000, 0);
    uint8_t* base = storage.data() + 0x1000;
    FillImage(storage, 0, storage.size() / 2, kRed);

    GfxTextureCache cache;
    FakeRenderer renderer;
    TextureCacheNode* slots[6] = {};

    const SampleKey in_range[] = {
        { 0, kChunkBytes, 32, 32 },
        { 0x800, kChunkBytes, 32, 32 },
        { 0x280, kSpriteBytes, 32, 32 },
        { 0x500, kSpriteBytes, 32, 32 },
        { kImageBytes - 0x800, kChunkBytes, 32, 32 },
        { kImageBytes - 2, kSpriteBytes, 32, 32 }, // range end - 2 is included
    };
    const int32_t below_offset = -0x100;
    const uint32_t above_offset = kImageBytes; // range end is exclusive

    auto sample_at = [&](int32_t offset, const SampleKey& key, bool* hit) {
        return renderer.Sample(cache, slots, 0,
                               base + static_cast<ptrdiff_t>(offset), key.width,
                               key.height, key.key_size_bytes, hit);
    };

    // Import A for every in-range key and both adjacent entries.
    std::vector<uint32_t> ids_before;
    for (const SampleKey& key : in_range) {
        bool hit = false;
        const uint32_t id = sample_at(static_cast<int32_t>(key.offset), key, &hit);
        Check(!hit && renderer.Red(id) == 255, "range setup imports A chunk/offset");
        ids_before.push_back(id);
    }
    bool hit = false;
    const uint32_t below_id = sample_at(below_offset,
                                        SampleKey{ 0, kSpriteBytes, 32, 32 }, &hit);
    Check(!hit && renderer.Red(below_id) == 255, "below-range immutable entry imports A");
    const uint32_t above_id = sample_at(static_cast<int32_t>(above_offset),
                                        SampleKey{ 0, kSpriteBytes, 32, 32 }, &hit);
    Check(!hit && renderer.Red(above_id) == 255, "above-range immutable entry imports A");
    const size_t entries_before = cache.map.size();
    const uint32_t uploads_before = renderer.uploads;

    // Replace only the mutable range contents with B (adjacent bytes stay A).
    FillImage(storage, 0x1000, kImageBytes / 2, kBlue);

    // Overwrite A with B at the same addresses; the display-list invalidation
    // command carries the range in w0 low 24 bits and base pointer in w1.
    const uintptr_t command_w0 = (static_cast<uintptr_t>(kInvalTexCache) << 24) |
                                 static_cast<uintptr_t>(kImageBytes);
    const size_t removed =
        cache.InvalidateCommand(command_w0, reinterpret_cast<uintptr_t>(base),
                                slots, 6);
    Check(removed == sizeof(in_range) / sizeof(in_range[0]),
          "range invalidation removes every chunk/offset entry in range");
    Check(cache.map.size() == entries_before - removed,
          "range invalidation preserves adjacent entries");
    Check(cache.free_texture_ids.size() == removed,
          "range invalidation returns evicted texture ids");

    // Every in-range key must miss and now upload B.
    for (size_t i = 0; i < sizeof(in_range) / sizeof(in_range[0]); ++i) {
        const SampleKey& key = in_range[i];
        bool now_hit = true;
        const uint32_t id = sample_at(static_cast<int32_t>(key.offset), key, &now_hit);
        Check(!now_hit, "post-invalidation lookup misses for in-range key");
        Check(renderer.Red(id) == 0 && renderer.Blue(id) == 255,
              "post-invalidation import uploads B (not stale A)");
        (void)ids_before[i];
    }
    Check(renderer.uploads == uploads_before + removed,
          "post-invalidation uploads one B texture per evicted key");

    // Adjacent outside-range keys remain cached hits and keep their A upload.
    bool below_hit = false;
    const uint32_t below_after =
        sample_at(below_offset, SampleKey{ 0, kSpriteBytes, 32, 32 }, &below_hit);
    Check(below_hit && below_after == below_id && renderer.Red(below_after) == 255,
          "entry below range remains cached");
    bool above_hit = false;
    const uint32_t above_after =
        sample_at(static_cast<int32_t>(above_offset),
                  SampleKey{ 0, kSpriteBytes, 32, 32 }, &above_hit);
    Check(above_hit && above_after == above_id && renderer.Red(above_after) == 255,
          "entry at exclusive range end remains cached");

    // Second lookup of the imported B key is a cache hit (immutable after
    // invalidation) and does not upload again.
    const uint32_t uploads_after_b = renderer.uploads;
    bool repeat_hit = false;
    const uint32_t repeat_id =
        sample_at(static_cast<int32_t>(in_range[1].offset), in_range[1], &repeat_hit);
    Check(repeat_hit && renderer.Blue(repeat_id) == 255 &&
              renderer.uploads == uploads_after_b,
          "re-imported B texture then receives normal cache hits");

    // Repeated A -> B -> A transitions invalidate and re-import each time.
    FillImage(storage, 0x1000, kImageBytes / 2, kRed);
    Check(cache.InvalidateCommand(command_w0, reinterpret_cast<uintptr_t>(base), slots, 6) ==
              sizeof(in_range) / sizeof(in_range[0]),
          "second transition invalidates all in-range B keys");
    for (const SampleKey& key : in_range) {
        bool now_hit = true;
        const uint32_t id = sample_at(static_cast<int32_t>(key.offset), key, &now_hit);
        Check(!now_hit && renderer.Red(id) == 255 && renderer.Blue(id) == 0,
              "second transition re-imports A");
    }
    FillImage(storage, 0x1000, kImageBytes / 2, kBlue);
    Check(cache.InvalidateCommand(command_w0, reinterpret_cast<uintptr_t>(base), slots, 6) ==
              sizeof(in_range) / sizeof(in_range[0]),
          "third transition invalidates all in-range A keys");
    for (const SampleKey& key : in_range) {
        bool now_hit = true;
        const uint32_t id = sample_at(static_cast<int32_t>(key.offset), key, &now_hit);
        Check(!now_hit && renderer.Blue(id) == 255,
              "third transition re-imports B");
    }
    Check(cache.free_texture_ids.empty(), "free list drained after re-imports");
}

void TestExactDeleteAndClearCompatibility() {
    std::vector<uint8_t> buffer(kImageBytes, 0);
    FillImage(buffer, 0, kImageBytes / 2, kRed);
    GfxTextureCache cache;
    FakeRenderer renderer;
    TextureCacheNode* slots[6] = {};
    SampleKey keys[] = {
        { 0, kChunkBytes, 32, 32 },
        { 0x800, kChunkBytes, 32, 32 },
        { 0x1000, kChunkBytes, 32, 32 },
    };
    for (const SampleKey& key : keys) {
        bool hit = false;
        renderer.Sample(cache, slots, 0, buffer.data() + key.offset, key.width,
                        key.height, key.key_size_bytes, &hit);
    }
    FillImage(buffer, 0, kImageBytes / 2, kBlue);

    // Legacy upstream gSPInvalidateTexCache(ptr): w0 low bits zero -> exact
    // address only. It cannot cover chunk/subregion offsets; this is the
    // controlled negative case proving why range support is required.
    const uintptr_t exact_w0 = static_cast<uintptr_t>(kInvalTexCache) << 24;
    const size_t exact_removed =
        cache.InvalidateCommand(exact_w0, reinterpret_cast<uintptr_t>(buffer.data()),
                                slots, 6);
    Check(exact_removed == 1, "legacy exact invalidation removes only the base key");
    bool base_hit = false;
    const uint32_t base_id = renderer.Sample(cache, slots, 0, buffer.data(),
                                             32, 32, kChunkBytes, &base_hit);
    Check(!base_hit && renderer.Blue(base_id) == 255,
          "legacy exact invalidation reimports base key as B");
    bool offset_hit = false;
    const uint32_t offset_id = renderer.Sample(cache, slots, 0, buffer.data() + 0x800,
                                               32, 32, kChunkBytes, &offset_hit);
    Check(offset_hit && renderer.Red(offset_id) == 255,
          "legacy exact invalidation leaves offset key stale (negative control)");

    // Full clear compatibility: w1=0 and zero length clears all entries and
    // nulls rendering-state pointers while releasing ids.
    const size_t before_clear = cache.map.size();
    const size_t cleared =
        cache.InvalidateCommand(exact_w0, 0, slots, 6);
    Check(cleared == before_clear && cache.map.empty() && cache.lru.empty(),
          "legacy full clear removes all entries");
    Check(cache.free_texture_ids.size() == before_clear,
          "legacy full clear releases texture ids");
    for (TextureCacheNode* slot : slots) {
        Check(slot == nullptr, "full clear nulls rendering-state texture slot");
    }

    // Invalid pointer=0 with nonzero range fails closed, removes nothing.
    FillImage(buffer, 0, kImageBytes / 2, kRed);
    bool hit = false;
    renderer.Sample(cache, slots, 0, buffer.data(), 32, 32, kChunkBytes, &hit);
    const size_t before_invalid = cache.map.size();
    const uintptr_t range_w0 = exact_w0 | static_cast<uintptr_t>(kChunkBytes);
    Check(cache.InvalidateCommand(range_w0, 0, slots, 6) == 0 &&
              cache.map.size() == before_invalid,
          "null-base range invalidation fails closed");
}

void TestDeleteRangeEdgeCases() {
    std::vector<uint8_t> storage(0x5000, 0);
    uint8_t* base = storage.data() + 0x800;
    GfxTextureCache cache;
    TextureCacheNode* slots[6] = {};
    const uint32_t offsets[] = { 0, 0x100, 0x800, 0x1000 };
    for (uint32_t i = 0; i < 4; ++i) {
        const TextureCacheKey key = MakeTextureCacheKey(
            base + offsets[i], kFmtRgba, kSiz16b, 0, nullptr, nullptr, kChunkBytes);
        cache.Insert(key, i + 1);
    }
    Check(cache.DeleteRange(base, 0, slots, 6) == 0,
          "zero-length DeleteRange removes nothing");
    Check(cache.map.size() == 4, "cache intact after zero-length DeleteRange");
    Check(cache.DeleteRange(nullptr, 16, slots, 6) == 0,
          "null DeleteRange removes nothing");
    Check(cache.DeleteRange(reinterpret_cast<const uint8_t*>(UINTPTR_MAX - 4), 16,
                            slots, 6) == 0,
          "wrapping DeleteRange fails closed");
    Check(cache.map.size() == 4, "cache intact after rejected DeleteRange");
    // Span two entries only; ensure start inclusive, end exclusive.
    Check(cache.DeleteRange(base + 0x100, 0x901, slots, 6) == 2,
          "DeleteRange removes inclusive start / exclusive end");
    Check(cache.map.size() == 2, "DeleteRange leaves outside entries");
    Check(cache.map.find(MakeTextureCacheKey(base, kFmtRgba, kSiz16b, 0, nullptr,
                                             nullptr, kChunkBytes)) != cache.map.end(),
          "entry before range remains");
    Check(cache.map.find(MakeTextureCacheKey(base + 0x1000, kFmtRgba, kSiz16b, 0,
                                             nullptr, nullptr, kChunkBytes)) !=
              cache.map.end(),
          "entry after range remains");
}

} // namespace

int main() {
    TestLegacyStaleReuse();
    TestRangeInvalidationCoherence();
    TestExactDeleteAndClearCompatibility();
    TestDeleteRangeEdgeCases();
    if (g_failures != 0) {
        std::printf("RESULT: FAIL checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    std::printf("RESULT: PASS checks=%d failures=0\n", g_checks);
    return 0;
}
