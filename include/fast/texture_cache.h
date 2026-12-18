#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Fast {

#define TEXTURE_CACHE_MAX_SIZE 1024

struct TextureCacheKey {
    const uint8_t* texture_addr;
    const uint8_t* palette_addrs[2];
    uint8_t fmt, siz;
    uint8_t palette_index;
    uint32_t size_bytes;
    // Interior TMEM tile layouts can share an address, format and total byte
    // size while importing different dimensions or row stride. Non-interior
    // keys keep these zero.
    uint32_t layout_width = 0;
    uint32_t layout_height = 0;
    uint32_t layout_row_bytes = 0;
    // Effective uploaded dimensions after clamp/mask/pyramid trim. Tile state
    // (CLAMP, TileSize, mask period) can crop the same source load to different
    // sizes; non-raw importers pass these so cached uploads cannot alias.
    uint32_t import_width = 0;
    uint32_t import_height = 0;

    bool operator==(const TextureCacheKey&) const noexcept = default;

    struct Hasher {
        size_t operator()(const TextureCacheKey& key) const noexcept {
            uintptr_t addr = (uintptr_t)key.texture_addr;
            return (size_t)(addr ^ (addr >> 5));
        }
    };
};

typedef std::unordered_map<TextureCacheKey, struct TextureCacheValue, TextureCacheKey::Hasher> TextureCacheMap;
typedef std::pair<const TextureCacheKey, struct TextureCacheValue> TextureCacheNode;

struct TextureCacheValue {
    uint32_t texture_id;
    uint8_t cms, cmt;
    bool linear_filter;

    std::list<struct TextureCacheMapIter>::iterator lru_location;
};

struct TextureCacheMapIter {
    TextureCacheMap::iterator it;
};

// Build the cache key exactly as Interpreter::ImportTexture does. CI keys use
// the original DRAM palette source addresses so the same texture drawn with a
// different palette gets a separate entry. Interior TMEM textures also carry
// their resolved layout dimensions/stride; the defaulted zero geometry keeps
// existing non-interior callers and keys unchanged.
inline TextureCacheKey MakeTextureCacheKey(const uint8_t* origAddr, uint8_t fmt, uint8_t siz,
                                           uint8_t paletteIndex, const uint8_t* paletteDram0,
                                           const uint8_t* paletteDram1, uint32_t origSizeBytes,
                                           uint32_t layoutWidth = 0, uint32_t layoutHeight = 0,
                                           uint32_t layoutRowBytes = 0, uint32_t importWidth = 0,
                                           uint32_t importHeight = 0) {
    TextureCacheKey key{};
    key.texture_addr = origAddr;
    if (fmt == 2) { // G_IM_FMT_CI
        if (siz == 0) { // G_IM_SIZ_4b
            uint8_t palSlot = paletteIndex / 8;
            key.palette_addrs[0] = palSlot == 0 ? paletteDram0 : nullptr;
            key.palette_addrs[1] = palSlot == 1 ? paletteDram1 : nullptr;
        } else {
            key.palette_addrs[0] = paletteDram0;
            key.palette_addrs[1] = paletteDram1;
        }
    }
    key.fmt = fmt;
    key.siz = siz;
    key.palette_index = paletteIndex;
    key.size_bytes = origSizeBytes;
    key.layout_width = layoutWidth;
    key.layout_height = layoutHeight;
    key.layout_row_bytes = layoutRowBytes;
    key.import_width = importWidth;
    key.import_height = importHeight;
    return key;
}

// Interior TMEM resolutions carry layout identity; exact-base, fallback and
// HD-scaled (non-interior) views keep the legacy zero geometry key. Imported
// dimensions are carried for every non-raw importer.
inline TextureCacheKey MakeTextureCacheKeyForLayout(
        const uint8_t* origAddr, uint8_t fmt, uint8_t siz, uint8_t paletteIndex,
        const uint8_t* paletteDram0, const uint8_t* paletteDram1, uint32_t origSizeBytes,
        bool interiorLevel, uint32_t layoutWidth, uint32_t layoutHeight, uint32_t layoutRowBytes,
        uint32_t importWidth = 0, uint32_t importHeight = 0) {
    return MakeTextureCacheKey(origAddr, fmt, siz, paletteIndex, paletteDram0, paletteDram1,
                               origSizeBytes, interiorLevel ? layoutWidth : 0u,
                               interiorLevel ? layoutHeight : 0u,
                               interiorLevel ? layoutRowBytes : 0u, importWidth, importHeight);
}

struct GfxTextureCache {
    TextureCacheMap map;
    std::list<TextureCacheMapIter> lru;
    std::vector<uint32_t> free_texture_ids;

    // Find a cached key and move it to the most-recently-used position.
    TextureCacheNode* Find(const TextureCacheKey& key) {
        auto it = map.find(key);
        if (it == map.end()) {
            return nullptr;
        }
        lru.splice(lru.end(), lru, it->second.lru_location);
        return &*it;
    }

    TextureCacheNode* Insert(const TextureCacheKey& key, uint32_t texture_id) {
        auto it = map.insert(std::make_pair(key, TextureCacheValue())).first;
        TextureCacheNode* node = &*it;
        node->second.texture_id = texture_id;
        node->second.lru_location = lru.insert(lru.end(), { it });
        return node;
    }

    // Evict the least-recently-used entry. Returns its texture id, which is
    // added to free_texture_ids for reuse. Nulls rendering-state pointers that
    // referenced the removed node.
    uint32_t EvictLeastRecentlyUsed(TextureCacheNode** textures, size_t texture_count) {
        if (lru.empty()) {
            return UINT32_MAX;
        }
        auto it = lru.front().it;
        const uint32_t texture_id = it->second.texture_id;
        free_texture_ids.push_back(texture_id);
        for (size_t j = 0; j < texture_count; ++j) {
            if (textures[j] == &*it) {
                textures[j] = nullptr;
            }
        }
        map.erase(it);
        lru.pop_front();
        return texture_id;
    }

    void Clear(TextureCacheNode** textures, size_t texture_count) {
        for (const auto& entry : map) {
            free_texture_ids.push_back(entry.second.texture_id);
        }
        map.clear();
        lru.clear();
        // Pre-allocate buckets so the map never rehashes during normal operation.
        // Rehashing invalidates all iterators, including those stored in LRU entries.
        map.reserve(TEXTURE_CACHE_MAX_SIZE);
        for (size_t j = 0; j < texture_count; ++j) {
            textures[j] = nullptr;
        }
    }

    size_t DeleteExact(const uint8_t* origAddr, TextureCacheNode** textures, size_t texture_count) {
        size_t removed = 0;
        while (map.bucket_count() > 0) {
            TextureCacheKey key{}; // bucket index only depends on the address
            key.texture_addr = origAddr;
            size_t bucket = map.bucket(key);
            bool again = false;
            for (auto it = map.begin(bucket); it != map.end(bucket); ++it) {
                if (it->first.texture_addr == origAddr) {
                    for (size_t j = 0; j < texture_count; ++j) {
                        if (textures[j] == &*it) {
                            textures[j] = nullptr;
                        }
                    }
                    lru.erase(it->second.lru_location);
                    free_texture_ids.push_back(it->second.texture_id);
                    map.erase(it->first);
                    again = true;
                    ++removed;
                    break;
                }
            }
            if (!again) {
                break;
            }
        }
        return removed;
    }

    // Delete every cache entry whose source address lies in
    // [origAddr, origAddr + sizeBytes). Subranges loaded by Sprite2D G_LOADTILE
    // or chunked G_LOADBLOCK have distinct cache keys at base + offset, so an
    // exact base-address delete does not cover a mutated source buffer.
    size_t DeleteRange(const uint8_t* origAddr, size_t sizeBytes, TextureCacheNode** textures,
                       size_t texture_count) {
        if (origAddr == nullptr || sizeBytes == 0 || map.empty()) {
            return 0;
        }
        const uintptr_t begin = (uintptr_t)origAddr;
        if (sizeBytes > UINTPTR_MAX - begin) {
            return 0;
        }
        const uintptr_t end = begin + sizeBytes;
        size_t removed = 0;
        for (auto it = map.begin(); it != map.end();) {
            const uintptr_t addr = (uintptr_t)it->first.texture_addr;
            if (addr >= begin && addr < end) {
                for (size_t j = 0; j < texture_count; ++j) {
                    if (textures[j] == &*it) {
                        textures[j] = nullptr;
                    }
                }
                lru.erase(it->second.lru_location);
                free_texture_ids.push_back(it->second.texture_id);
                it = map.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    }

    // Decode OTR_G_INVALTEXCACHE. The opcode stayed in the upper byte, so the
    // existing gSPInvalidateTexCache encoding (zero low bits) keeps its exact
    // address delete / full clear meaning. A non-zero 24-bit length selects a
    // byte-range delete for mutable source buffers whose cache keys sit at
    // base + offset (G_LOADTILE / chunked G_LOADBLOCK). Returns the number of
    // entries removed (or total entries cleared).
    size_t InvalidateCommand(uintptr_t w0, uintptr_t w1, TextureCacheNode** textures,
                             size_t texture_count) {
        const uint32_t range_length = static_cast<uint32_t>(w0 & 0xFFFFFFu);
        if (w1 == 0) {
            if (range_length != 0) {
                return 0; // invalid: a range needs a base address
            }
            const size_t cleared = map.size();
            Clear(textures, texture_count);
            return cleared;
        }
        if (range_length == 0) {
            return DeleteExact((const uint8_t*)w1, textures, texture_count);
        }
        return DeleteRange((const uint8_t*)w1, range_length, textures, texture_count);
    }
};

} // namespace Fast
