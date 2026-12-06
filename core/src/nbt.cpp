#include "mccleaner/nbt.hpp"

#include "mccleaner/mapcolor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace mccleaner {

namespace {

enum TagType : std::uint8_t {
    kTagEnd = 0,
    kTagByte = 1,
    kTagShort = 2,
    kTagInt = 3,
    kTagLong = 4,
    kTagFloat = 5,
    kTagDouble = 6,
    kTagByteArray = 7,
    kTagString = 8,
    kTagList = 9,
    kTagCompound = 10,
    kTagIntArray = 11,
    kTagLongArray = 12,
};

constexpr int kMaxDepth = 128;
constexpr std::size_t kMaxCollectedEntries = 4096;

class NbtCursor {
public:
    explicit NbtCursor(std::span<const std::uint8_t> data) : data_(data) {}

    bool ok() const { return ok_; }
    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return ok_ && pos_ <= data_.size() ? data_.size() - pos_ : 0; }
    const std::uint8_t* ptr() const { return data_.data() + pos_; }

    bool need(std::size_t n) {
        if (!ok_ || n > data_.size() - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    bool needScaled(std::int32_t count, std::size_t elemSize) {
        if (!ok_ || count < 0) {
            ok_ = false;
            return false;
        }
        std::size_t c = static_cast<std::size_t>(count);
        if (elemSize > 0 && c > (data_.size() - pos_) / elemSize) {
            ok_ = false;
            return false;
        }
        return true;
    }

    std::uint8_t readU8() {
        if (!need(1)) return 0;
        return data_[pos_++];
    }

    std::int8_t readI8() { return static_cast<std::int8_t>(readU8()); }

    std::uint16_t readU16() {
        if (!need(2)) return 0;
        std::uint16_t v = (static_cast<std::uint16_t>(data_[pos_]) << 8) | data_[pos_ + 1];
        pos_ += 2;
        return v;
    }

    std::int16_t readI16() { return static_cast<std::int16_t>(readU16()); }

    std::uint32_t readU32() {
        if (!need(4)) return 0;
        std::uint32_t v = (static_cast<std::uint32_t>(data_[pos_]) << 24) |
                          (static_cast<std::uint32_t>(data_[pos_ + 1]) << 16) |
                          (static_cast<std::uint32_t>(data_[pos_ + 2]) << 8) |
                          static_cast<std::uint32_t>(data_[pos_ + 3]);
        pos_ += 4;
        return v;
    }

    std::int32_t readI32() { return static_cast<std::int32_t>(readU32()); }

    std::uint64_t readU64() {
        std::uint64_t hi = readU32();
        std::uint64_t lo = readU32();
        return (hi << 32) | lo;
    }

    std::int64_t readI64() { return static_cast<std::int64_t>(readU64()); }

    double readF64() {
        std::uint64_t bits = readU64();
        double d = 0.0;
        std::memcpy(&d, &bits, sizeof(d));
        return d;
    }

    std::string_view readString() {
        std::uint16_t len = readU16();
        if (!need(len)) return {};
        std::string_view sv(reinterpret_cast<const char*>(data_.data() + pos_), len);
        pos_ += len;
        return sv;
    }

    bool skip(std::size_t n) {
        if (!need(n)) return false;
        pos_ += n;
        return true;
    }

    bool skipPayload(std::uint8_t type, int depth = 0) {
        if (!ok_ || depth > kMaxDepth) {
            ok_ = false;
            return false;
        }
        switch (type) {
        case kTagEnd:
            ok_ = false;
            return false;
        case kTagByte:
            return skip(1);
        case kTagShort:
            return skip(2);
        case kTagInt:
        case kTagFloat:
            return skip(4);
        case kTagLong:
        case kTagDouble:
            return skip(8);
        case kTagByteArray: {
            std::int32_t n = readI32();
            return needScaled(n, 1u) && skip(static_cast<std::size_t>(n));
        }
        case kTagString: {
            std::uint16_t n = readU16();
            return skip(n);
        }
        case kTagList: {
            std::uint8_t elemType = readU8();
            std::int32_t count = readI32();
            if (!ok_ || count < 0) {
                ok_ = false;
                return false;
            }
            if (count == 0) return true;
            if (elemType == kTagByte) return needScaled(count, 1u) && skip(static_cast<std::size_t>(count));
            if (elemType == kTagShort) return needScaled(count, 2u) && skip(static_cast<std::size_t>(count) * 2u);
            if (elemType == kTagInt || elemType == kTagFloat) return needScaled(count, 4u) && skip(static_cast<std::size_t>(count) * 4u);
            if (elemType == kTagLong || elemType == kTagDouble) return needScaled(count, 8u) && skip(static_cast<std::size_t>(count) * 8u);
            for (std::int32_t i = 0; i < count; ++i) {
                if (!skipPayload(elemType, depth + 1)) return false;
            }
            return true;
        }
        case kTagCompound: {
            while (ok_) {
                std::uint8_t childType = readU8();
                if (!ok_) return false;
                if (childType == kTagEnd) return true;
                readString();
                if (!ok_) return false;
                if (!skipPayload(childType, depth + 1)) return false;
            }
            return false;
        }
        case kTagIntArray: {
            std::int32_t n = readI32();
            return needScaled(n, 4u) && skip(static_cast<std::size_t>(n) * 4u);
        }
        case kTagLongArray: {
            std::int32_t n = readI32();
            return needScaled(n, 8u) && skip(static_cast<std::size_t>(n) * 8u);
        }
        default:
            ok_ = false;
            return false;
        }
    }

    bool beginRootCompound() {
        std::uint8_t type = readU8();
        if (!ok_ || type != kTagCompound) {
            ok_ = false;
            return false;
        }
        readString();
        return ok_;
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

std::uint64_t readU64BE(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(p[0]) << 56) |
           (static_cast<std::uint64_t>(p[1]) << 48) |
           (static_cast<std::uint64_t>(p[2]) << 40) |
           (static_cast<std::uint64_t>(p[3]) << 32) |
           (static_cast<std::uint64_t>(p[4]) << 24) |
           (static_cast<std::uint64_t>(p[5]) << 16) |
           (static_cast<std::uint64_t>(p[6]) << 8) |
           static_cast<std::uint64_t>(p[7]);
}

std::int32_t readI32BE(const std::uint8_t* p) {
    return static_cast<std::int32_t>(
        (static_cast<std::uint32_t>(p[0]) << 24) |
        (static_cast<std::uint32_t>(p[1]) << 16) |
        (static_cast<std::uint32_t>(p[2]) << 8) |
        static_cast<std::uint32_t>(p[3]));
}

// Legacy 1.8.8 numeric block ID -> MapColor ID (subset covering all common terrain blocks).
std::uint8_t legacyBlockIdToMapColor(std::uint8_t id) {
    switch (id) {
    case 0: case 6: case 20: case 31: case 32: case 37: case 38: case 39: case 40:
    case 50: case 51: case 55: case 59: case 63: case 65: case 66: case 68: case 69:
    case 75: case 76: case 77: case 83: case 90: case 104: case 105: case 106: case 115:
    case 141: case 142: case 175: return 0; // transparent/air
    case 2: return 1;  // grass
    case 12: case 24: case 128: return 2; // sand / sandstone
    case 10: case 11: return 4; // lava
    case 79: case 174: return 5; // ice
    case 18: case 161: return 7; // leaves
    case 78: case 80: return 8; // snow
    case 82: return 9; // clay
    case 3: case 60: return 10; // dirt
    case 1: case 4: case 7: case 13: case 14: case 15: case 16: case 21: case 48:
    case 56: case 67: case 73: case 74: case 97: case 98: case 129: return 11; // stone
    case 8: case 9: return 12; // water
    case 5: case 17: case 53: case 85: case 125: case 126: case 162: return 13; // wood
    case 155: return 14; // quartz
    case 159: case 172: return 15; // terracotta
    case 49: case 112: return 29; // obsidian / nether brick
    case 87: case 88: return 35; // netherrack / soul sand
    case 121: return 2; // end stone
    case 110: return 24; // mycelium
    default: return 11;
    }
}

struct SectionView {
    std::int32_t y = 0;
    std::vector<std::uint8_t> paletteColors;
    const std::uint8_t* dataBytes = nullptr; // pointer to big-endian uint64_t array
    std::uint32_t dataLongCount = 0;
    const std::uint8_t* legacyBlocks = nullptr; // 4096 bytes for 1.8.8
    bool spanning = false;
    std::uint8_t bitsPerEntry = 0;

    std::uint8_t sampleColor(int lx, int ly, int lz) const {
        int idx = ((ly & 15) << 8) | ((lz & 15) << 4) | (lx & 15);
        if (legacyBlocks) {
            return legacyBlockIdToMapColor(legacyBlocks[idx]);
        }
        if (paletteColors.empty()) {
            return 0;
        }
        if (paletteColors.size() == 1 || dataLongCount == 0 || bitsPerEntry == 0) {
            return paletteColors[0];
        }
        std::uint32_t pIdx = 0;
        std::uint64_t mask = (1ULL << bitsPerEntry) - 1ULL;
        if (spanning) {
            std::uint32_t bitPos = static_cast<std::uint32_t>(idx) * bitsPerEntry;
            std::uint32_t longIdx = bitPos >> 6;
            std::uint32_t bitOff = bitPos & 63u;
            if (longIdx >= dataLongCount) return 0;
            std::uint64_t word = readU64BE(dataBytes + static_cast<std::size_t>(longIdx) * 8u);
            if (bitOff + bitsPerEntry <= 64u) {
                pIdx = static_cast<std::uint32_t>((word >> bitOff) & mask);
            } else {
                std::uint64_t lo = word >> bitOff;
                std::uint64_t hi = (longIdx + 1u < dataLongCount)
                    ? readU64BE(dataBytes + static_cast<std::size_t>(longIdx + 1u) * 8u)
                    : 0ULL;
                pIdx = static_cast<std::uint32_t>((lo | (hi << (64u - bitOff))) & mask);
            }
        } else {
            std::uint32_t perLong = 64u / bitsPerEntry;
            if (perLong == 0) return 0;
            std::uint32_t longIdx = static_cast<std::uint32_t>(idx) / perLong;
            std::uint32_t bitOff = (static_cast<std::uint32_t>(idx) % perLong) * bitsPerEntry;
            if (longIdx >= dataLongCount) return 0;
            std::uint64_t word = readU64BE(dataBytes + static_cast<std::size_t>(longIdx) * 8u);
            pIdx = static_cast<std::uint32_t>((word >> bitOff) & mask);
        }
        return pIdx < paletteColors.size() ? paletteColors[pIdx] : 0u;
    }
};

struct HeightmapView {
    const std::uint8_t* bytes = nullptr;
    std::uint32_t count = 0;
    bool isIntArray = false;
    bool spanning = false;
    std::uint8_t bits = 9;
    int priority = 0; // 3 = WORLD_SURFACE, 2 = MOTION_BLOCKING, 1 = OCEAN_FLOOR / legacy

    int sample(int lx, int lz) const {
        if (!bytes || count == 0) return -1;
        std::uint32_t idx = static_cast<std::uint32_t>((lz & 15) * 16 + (lx & 15));
        if (isIntArray) {
            if (idx >= count) return -1;
            return readI32BE(bytes + static_cast<std::size_t>(idx) * 4u);
        }
        std::uint64_t mask = (1ULL << bits) - 1ULL;
        if (spanning) {
            std::uint32_t bitPos = idx * bits;
            std::uint32_t longIdx = bitPos >> 6;
            std::uint32_t bitOff = bitPos & 63u;
            if (longIdx >= count) return -1;
            std::uint64_t w = readU64BE(bytes + static_cast<std::size_t>(longIdx) * 8u);
            if (bitOff + bits <= 64u) {
                return static_cast<int>((w >> bitOff) & mask);
            }
            std::uint64_t hi = (longIdx + 1u < count)
                ? readU64BE(bytes + static_cast<std::size_t>(longIdx + 1u) * 8u)
                : 0ULL;
            return static_cast<int>(((w >> bitOff) | (hi << (64u - bitOff))) & mask);
        }
        std::uint32_t perLong = 64u / bits;
        if (perLong == 0) return -1;
        std::uint32_t longIdx = idx / perLong;
        std::uint32_t bitOff = (idx % perLong) * bits;
        if (longIdx >= count) return -1;
        std::uint64_t w = readU64BE(bytes + static_cast<std::size_t>(longIdx) * 8u);
        return static_cast<int>((w >> bitOff) & mask);
    }
};

std::uint8_t calcBitsPerEntry(std::size_t paletteSize, std::uint32_t longCount, bool& outSpanning, std::int32_t dataVersion) {
    if (paletteSize <= 1 || longCount == 0) {
        outSpanning = false;
        return 0;
    }
    std::uint8_t minBits = 4;
    while ((1ULL << minBits) < paletteSize && minBits < 16) {
        minBits++;
    }
    // Check if non-spanning matches longCount exactly:
    std::uint32_t perLong = 64u / minBits;
    std::uint32_t expectedNonSpan = (4096u + perLong - 1u) / perLong;
    std::uint32_t expectedSpan = (4096u * minBits + 63u) / 64u;
    if (longCount == expectedNonSpan && (dataVersion == 0 || dataVersion >= 2529 || expectedNonSpan != expectedSpan)) {
        outSpanning = false;
        return minBits;
    }
    if (longCount == expectedSpan) {
        outSpanning = (dataVersion > 0 && dataVersion < 2529);
        return minBits;
    }
    // Infer directly from longCount when modded/unusual bits-per-entry is used:
    if (dataVersion > 0 && dataVersion < 2529) {
        std::uint32_t b = (longCount * 64u) / 4096u;
        outSpanning = true;
        return static_cast<std::uint8_t>(std::clamp<std::uint32_t>(b, 4u, 16u));
    }
    for (std::uint8_t b = minBits; b <= 16; ++b) {
        std::uint32_t pl = 64u / b;
        if ((4096u + pl - 1u) / pl == longCount) {
            outSpanning = false;
            return b;
        }
    }
    outSpanning = false;
    return minBits;
}

void parsePaletteList(NbtCursor& c, std::vector<std::uint8_t>& outColors) {
    std::uint8_t elemType = c.readU8();
    std::int32_t count = c.readI32();
    if (!c.ok() || count < 0) return;
    if (elemType != kTagCompound) {
        for (std::int32_t i = 0; i < count && c.ok(); ++i) c.skipPayload(elemType);
        return;
    }
    outColors.reserve(std::min<std::size_t>(static_cast<std::size_t>(count), c.remaining()));
    for (std::int32_t i = 0; i < count && c.ok(); ++i) {
        std::uint8_t colorId = 0;
        while (c.ok()) {
            std::uint8_t t = c.readU8();
            if (!c.ok() || t == kTagEnd) break;
            std::string_view key = c.readString();
            if (t == kTagString && key == "Name") {
                colorId = blockNameToMapColorId(c.readString());
            } else {
                c.skipPayload(t);
            }
        }
        outColors.push_back(colorId);
    }
}

void parseSectionCompound(NbtCursor& c, std::int32_t dataVersion, std::vector<SectionView>& sections) {
    SectionView sv;
    bool hasY = false;
    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "Y" && t == kTagByte) {
            sv.y = c.readI8();
            hasY = true;
        } else if (key == "Y" && t == kTagInt) {
            sv.y = std::clamp<std::int32_t>(c.readI32(), -2048, 2048);
            hasY = true;
        } else if (key == "block_states" && t == kTagCompound) {
            while (c.ok()) {
                std::uint8_t bt = c.readU8();
                if (!c.ok() || bt == kTagEnd) break;
                std::string_view bk = c.readString();
                if (bk == "palette" && bt == kTagList) {
                    parsePaletteList(c, sv.paletteColors);
                } else if (bk == "data" && bt == kTagLongArray) {
                    std::int32_t n = c.readI32();
                    if (c.needScaled(n, 8u)) {
                        sv.dataBytes = c.ptr();
                        sv.dataLongCount = static_cast<std::uint32_t>(n);
                        c.skip(static_cast<std::size_t>(n) * 8u);
                    }
                } else {
                    c.skipPayload(bt);
                }
            }
        } else if (key == "Palette" && t == kTagList) {
            parsePaletteList(c, sv.paletteColors);
        } else if (key == "BlockStates" && t == kTagLongArray) {
            std::int32_t n = c.readI32();
            if (c.needScaled(n, 8u)) {
                sv.dataBytes = c.ptr();
                sv.dataLongCount = static_cast<std::uint32_t>(n);
                c.skip(static_cast<std::size_t>(n) * 8u);
            }
        } else if (key == "Blocks" && t == kTagByteArray) {
            std::int32_t n = c.readI32();
            if (n == 4096 && c.need(4096)) {
                sv.legacyBlocks = c.ptr();
                c.skip(4096);
            } else if (c.needScaled(n, 1u)) {
                c.skip(static_cast<std::size_t>(n));
            }
        } else {
            c.skipPayload(t);
        }
    }
    if (!hasY) return;
    if (sv.legacyBlocks || !sv.paletteColors.empty()) {
        if (!sv.legacyBlocks) {
            sv.bitsPerEntry = calcBitsPerEntry(sv.paletteColors.size(), sv.dataLongCount, sv.spanning, dataVersion);
        }
        sections.push_back(std::move(sv));
    }
}

void parseBlockEntitiesList(NbtCursor& c, ChunkMeta& meta) {
    std::uint8_t elemType = c.readU8();
    std::int32_t count = c.readI32();
    if (!c.ok() || count <= 0) return;
    if (elemType != kTagCompound) {
        for (std::int32_t i = 0; i < count && c.ok(); ++i) c.skipPayload(elemType);
        return;
    }

    std::uint32_t nonDummy = 0;
    std::uint32_t realBe = 0;
    std::uint32_t lootOnlyBe = 0;

    for (std::int32_t i = 0; i < count && c.ok(); ++i) {
        bool isDummy = false;
        bool hasLootTable = false;
        bool hasNonEmptyItems = false;
        while (c.ok()) {
            std::uint8_t t = c.readU8();
            if (!c.ok() || t == kTagEnd) break;
            std::string_view key = c.readString();
            if (key == "id" && t == kTagString) {
                std::string_view id = c.readString();
                if (id == "DUMMY" || id == "minecraft:dummy") {
                    isDummy = true;
                }
            } else if (key == "LootTable" && t == kTagString) {
                std::string_view lt = c.readString();
                if (!lt.empty()) hasLootTable = true;
            } else if (key == "Items" && t == kTagList) {
                std::uint8_t it = c.readU8();
                std::int32_t ic = c.readI32();
                if (ic > 0) hasNonEmptyItems = true;
                for (std::int32_t k = 0; k < ic && c.ok(); ++k) c.skipPayload(it);
            } else {
                c.skipPayload(t);
            }
        }
        if (isDummy) continue;
        nonDummy++;
        if (hasLootTable && !hasNonEmptyItems) {
            lootOnlyBe++;
        } else {
            realBe++;
        }
    }

    meta.blockEntityCount = static_cast<std::uint16_t>(std::min<std::uint32_t>(nonDummy, 65535u));
    if (nonDummy > 0) {
        meta.flags |= kFlagHasBlockEntity;
        if (realBe > 0) {
            meta.flags |= kFlagHasRealBlockEntity;
        } else if (lootOnlyBe > 0) {
            meta.flags |= kFlagLootTableOnlyBe;
        }
    }
}

void parseHeightmapsCompound(NbtCursor& c, std::int32_t /*dataVersion*/, HeightmapView& best) {
    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        int prio = 0;
        if (key == "WORLD_SURFACE") prio = 3;
        else if (key == "MOTION_BLOCKING") prio = 2;
        else if (key == "OCEAN_FLOOR") prio = 1;

        if (prio > best.priority && t == kTagLongArray) {
            std::int32_t n = c.readI32();
            if (n > 0 && c.needScaled(n, 8u)) {
                HeightmapView hv;
                hv.bytes = c.ptr();
                hv.count = static_cast<std::uint32_t>(n);
                hv.isIntArray = false;
                hv.priority = prio;
                bool knownWidth = true;
                if (n == 32) {
                    hv.bits = 8;
                    hv.spanning = false;
                } else if (n == 36) {
                    hv.bits = 9;
                    hv.spanning = true;
                } else if (n == 37) {
                    hv.bits = 9;
                    hv.spanning = false;
                } else {
                    // Derive exact non-spanning bits if possible; otherwise fall back to full vertical scan.
                    knownWidth = false;
                    for (std::uint8_t b = 5; b <= 12; ++b) {
                        std::uint32_t perLong = 64u / b;
                        if ((256u + perLong - 1u) / perLong == static_cast<std::uint32_t>(n)) {
                            hv.bits = b;
                            hv.spanning = false;
                            knownWidth = true;
                            break;
                        }
                    }
                }
                if (knownWidth) {
                    best = hv;
                }
                c.skip(static_cast<std::size_t>(n) * 8u);
            } else if (c.needScaled(n, 8u)) {
                c.skip(static_cast<std::size_t>(n) * 8u);
            }
        } else {
            c.skipPayload(t);
        }
    }
}

void renderChunkPixels(const ChunkRenderTarget& target,
                       const std::vector<SectionView>& sections,
                       const HeightmapView& hm,
                       std::int32_t chunkMinY) {
    if (sections.empty() || !target.rgba) return;

    std::int32_t minSecY = sections[0].y;
    std::int32_t maxSecY = sections[0].y;
    for (const auto& s : sections) {
        if (s.y < minSecY) minSecY = s.y;
        if (s.y > maxSecY) maxSecY = s.y;
    }

    // Index sections in a compact direct lookup array.
    std::int32_t spanSec = maxSecY - minSecY + 1;
    if (spanSec <= 0 || spanSec > 128) return;
    std::array<const SectionView*, 128> secByIdx{};
    for (const auto& s : sections) {
        secByIdx[static_cast<std::size_t>(s.y - minSecY)] = &s;
    }

    auto sampleAt = [&](int lx, int worldY, int lz) -> std::uint8_t {
        std::int32_t sy = (worldY >= 0) ? (worldY >> 4) : ((worldY - 15) / 16);
        if (sy < minSecY || sy > maxSecY) return 0;
        const SectionView* s = secByIdx[static_cast<std::size_t>(sy - minSecY)];
        if (!s) return 0;
        return s->sampleColor(lx, worldY & 15, lz);
    };

    std::int32_t worldMinY = std::min(chunkMinY, minSecY * 16);
    std::int32_t worldMaxY = maxSecY * 16 + 15;
    std::uint32_t step = 16u / target.pxPerChunk;
    std::array<int, 16> prevRowY{};
    prevRowY.fill(0);
    bool havePrevRow = false;

    for (std::uint32_t pz = 0; pz < target.pxPerChunk; ++pz) {
        int lz = static_cast<int>(pz * step);
        std::uint32_t outY = target.localZ * target.pxPerChunk + pz;
        std::uint8_t* rowPtr = target.rgba + (static_cast<std::size_t>(outY) * target.tileSize +
                                              target.localX * target.pxPerChunk) * 4u;

        for (std::uint32_t px = 0; px < target.pxPerChunk; ++px) {
            int lx = static_cast<int>(px * step);
            std::uint8_t hitColor = 0;
            int hitY = worldMinY;
            int waterDepth = 0;

            if (target.isNether) {
                int y = std::min(122, worldMaxY);
                // Pierce Nether bedrock roof until finding an air pocket, then drop to the floor.
                bool foundAir = false;
                for (; y >= worldMinY; --y) {
                    std::uint8_t c = sampleAt(lx, y, lz);
                    if (!foundAir) {
                        if (c == 0) foundAir = true;
                        else if (y <= 96) {
                            hitColor = c;
                            hitY = y;
                            break;
                        }
                    } else if (c != 0) {
                        hitColor = c;
                        hitY = y;
                        break;
                    }
                }
            } else {
                int startY = worldMaxY;
                if (hm.bytes != nullptr) {
                    int h = hm.sample(lx, lz);
                    if (h > 0) {
                        int candY = (hm.isIntArray ? (h - 1) : (chunkMinY + h - 1));
                        if (candY >= worldMinY && candY <= worldMaxY) {
                            startY = candY;
                        }
                    }
                }
                for (int y = startY; y >= worldMinY; --y) {
                    std::uint8_t c = sampleAt(lx, y, lz);
                    if (c != 0) {
                        hitColor = c;
                        hitY = y;
                        if (isWaterMapColor(c)) {
                            for (int wy = y - 1; wy >= worldMinY && waterDepth < 12; --wy) {
                                if (isWaterMapColor(sampleAt(lx, wy, lz))) waterDepth++;
                                else break;
                            }
                        }
                        break;
                    }
                }
            }

            std::uint8_t shade = 1;
            if (isWaterMapColor(hitColor)) {
                if (waterDepth <= 2) shade = 2;
                else if (waterDepth <= 6) shade = 1;
                else shade = 0;
            } else if (havePrevRow) {
                int diff = hitY - prevRowY[px];
                if (diff > 0) shade = 2;
                else if (diff < 0) shade = 0;
            }
            prevRowY[px] = hitY;

            std::uint32_t rgba = mapColorShadeRgba(hitColor, shade);
            std::memcpy(rowPtr + px * 4u, &rgba, 4u);
        }
        havePrevRow = true;
    }
}

bool isValuableEntityId(std::string_view id);

void parseEntitiesList(NbtCursor& c, std::uint32_t& entityCount, bool& valuable) {
    std::uint8_t et = c.readU8();
    std::int32_t count = c.readI32();
    if (!c.ok() || count <= 0) return;
    if (et != kTagCompound) {
        for (std::int32_t i = 0; i < count && c.ok(); ++i) c.skipPayload(et);
        return;
    }
    entityCount += static_cast<std::uint32_t>(count);
    for (std::int32_t i = 0; i < count && c.ok(); ++i) {
        while (c.ok()) {
            std::uint8_t ft = c.readU8();
            if (!c.ok() || ft == kTagEnd) break;
            std::string_view fk = c.readString();
            if (fk == "id" && ft == kTagString) {
                if (isValuableEntityId(c.readString())) valuable = true;
            } else if (fk == "CustomName" && (ft == kTagString || ft == kTagCompound)) {
                valuable = true;
                c.skipPayload(ft);
            } else if (fk == "Owner" && (ft == kTagIntArray || ft == kTagString)) {
                valuable = true;
                c.skipPayload(ft);
            } else if (fk == "PersistenceRequired" && ft == kTagByte) {
                if (c.readI8() != 0) valuable = true;
            } else if (fk == "Items" && ft == kTagList) {
                std::uint8_t it = c.readU8();
                std::int32_t ic = c.readI32();
                if (ic > 0) valuable = true;
                for (std::int32_t k = 0; k < ic && c.ok(); ++k) c.skipPayload(it);
            } else {
                c.skipPayload(ft);
            }
        }
    }
}

void parseChunkFields(NbtCursor& c,
                      ChunkMeta& meta,
                      bool hasRender,
                      std::int32_t& chunkMinY,
                      bool& hasYPos,
                      bool& hasStatusField,
                      HeightmapView& hm,
                      std::vector<SectionView>& sections,
                      int depth = 0) {
    if (depth > kMaxDepth) {
        c.skip(c.remaining() + 1u); // force !ok()
        return;
    }
    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();

        if (key == "DataVersion" && t == kTagInt) {
            meta.dataVersion = c.readI32();
        } else if (key == "Level" && t == kTagCompound) {
            parseChunkFields(c, meta, hasRender, chunkMinY, hasYPos, hasStatusField, hm, sections, depth + 1);
        } else if (key == "xPos" && t == kTagInt) {
            meta.chunkX = c.readI32();
        } else if (key == "zPos" && t == kTagInt) {
            meta.chunkZ = c.readI32();
        } else if (key == "yPos" && t == kTagInt) {
            chunkMinY = std::clamp<std::int32_t>(c.readI32(), -2048, 2048) * 16;
            hasYPos = true;
        } else if (key == "InhabitedTime" && t == kTagLong) {
            meta.inhabitedTime = c.readI64();
        } else if (key == "LastUpdate" && t == kTagLong) {
            meta.lastUpdate = c.readI64();
        } else if ((key == "Status" || key == "status") && t == kTagString) {
            std::string_view st = c.readString();
            hasStatusField = true;
            if (st == "minecraft:full" || st == "full" || st == "postprocessed" || st == "mobs_spawned") {
                meta.flags |= kFlagFullStatus;
            } else if (!st.empty()) {
                meta.flags |= kFlagProtochunk;
            }
        } else if ((key == "block_entities" || key == "TileEntities") && t == kTagList) {
            parseBlockEntitiesList(c, meta);
        } else if ((key == "Entities" || key == "entities") && t == kTagList) {
            // Pre-1.17 worlds store entities inline inside region chunk NBT.
            std::uint32_t entCount = 0;
            bool valuable = false;
            parseEntitiesList(c, entCount, valuable);
            if (entCount > 0) meta.flags |= kFlagHasEntities;
            if (valuable) meta.flags |= kFlagHasValuableEntity;
        } else if (hasRender && key == "Heightmaps" && t == kTagCompound) {
            parseHeightmapsCompound(c, meta.dataVersion, hm);
        } else if (hasRender && key == "HeightMap" && t == kTagIntArray) {
            std::int32_t n = c.readI32();
            if (n == 256 && c.need(256u * 4u) && hm.priority < 1) {
                hm.bytes = c.ptr();
                hm.count = 256;
                hm.isIntArray = true;
                hm.priority = 1;
                c.skip(256u * 4u);
            } else if (c.needScaled(n, 4u)) {
                c.skip(static_cast<std::size_t>(n) * 4u);
            }
        } else if (hasRender && (key == "sections" || key == "Sections") && t == kTagList) {
            std::uint8_t elemType = c.readU8();
            std::int32_t count = c.readI32();
            if (count > 0 && elemType == kTagCompound) {
                sections.reserve(std::min<std::size_t>(static_cast<std::size_t>(count), c.remaining()));
                for (std::int32_t i = 0; i < count && c.ok(); ++i) {
                    parseSectionCompound(c, meta.dataVersion, sections);
                }
            } else {
                for (std::int32_t i = 0; i < count && c.ok(); ++i) {
                    c.skipPayload(elemType);
                }
            }
        } else {
            c.skipPayload(t);
        }
    }
}

std::string normalizeDimension(std::int32_t legacyDim) {
    if (legacyDim == -1) return "minecraft:the_nether";
    if (legacyDim == 1) return "minecraft:the_end";
    return "minecraft:overworld";
}

bool isValuableEntityId(std::string_view id) {
    return id == "minecraft:villager" ||
           id == "minecraft:chest_minecart" ||
           id == "minecraft:hopper_minecart" ||
           id == "minecraft:chest_boat" ||
           id == "minecraft:chest_raft" ||
           id == "minecraft:armor_stand" ||
           id == "minecraft:item_frame" ||
           id == "minecraft:glow_item_frame" ||
           id == "minecraft:painting" ||
           id == "minecraft:allay" ||
           id == "minecraft:sniffer" ||
           id == "minecraft:iron_golem" ||
           id == "minecraft:horse" ||
           id == "minecraft:donkey" ||
           id == "minecraft:mule" ||
           id == "minecraft:wolf" ||
           id == "minecraft:cat" ||
           id == "minecraft:parrot";
}

} // namespace

bool parseRegionChunkNbt(std::span<const std::uint8_t> nbt,
                         ChunkMeta& meta,
                         const ChunkRenderTarget* render) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    std::int32_t chunkMinY = 0;
    bool hasYPos = false;
    bool hasStatusField = false;
    HeightmapView hm;
    std::vector<SectionView> sections;

    parseChunkFields(c, meta, render != nullptr, chunkMinY, hasYPos, hasStatusField, hm, sections);
    if (!c.ok()) return false;

    // Pre-1.13 chunks (e.g. 1.8.8) have no Status field and are always complete.
    if (!hasStatusField) {
        meta.flags |= kFlagFullStatus;
    }

    if (render != nullptr && !sections.empty()) {
        if (!hasYPos) {
            std::int32_t minS = sections[0].y;
            for (const auto& s : sections) {
                if (s.y < minS) minS = s.y;
            }
            chunkMinY = (meta.dataVersion >= 2860 && minS < 0) ? (minS * 16) : 0;
        }
        renderChunkPixels(*render, sections, hm, chunkMinY);
    }
    return true;
}

bool parseEntityChunkNbt(std::span<const std::uint8_t> nbt, AuxChunkFlags& out) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    std::uint32_t entityCount = 0;
    bool valuable = false;

    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "Entities" && t == kTagList) {
            parseEntitiesList(c, entityCount, valuable);
        } else {
            c.skipPayload(t);
        }
    }

    if (!c.ok()) return false;
    out.count = static_cast<std::uint16_t>(std::min<std::uint32_t>(entityCount, 65535u));
    if (entityCount > 0) out.flags |= kFlagHasEntities;
    if (valuable) out.flags |= kFlagHasValuableEntity;
    return true;
}

bool parsePoiChunkNbt(std::span<const std::uint8_t> nbt, AuxChunkFlags& out) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    std::uint32_t recordCount = 0;
    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "Sections" && t == kTagCompound) {
            while (c.ok()) {
                std::uint8_t st = c.readU8();
                if (!c.ok() || st == kTagEnd) break;
                c.readString(); // section Y string
                if (st == kTagCompound) {
                    while (c.ok()) {
                        std::uint8_t ft = c.readU8();
                        if (!c.ok() || ft == kTagEnd) break;
                        std::string_view fk = c.readString();
                        if (fk == "Records" && ft == kTagList) {
                            std::uint8_t rt = c.readU8();
                            std::int32_t rc = c.readI32();
                            if (rc > 0) recordCount += static_cast<std::uint32_t>(rc);
                            for (std::int32_t i = 0; i < rc && c.ok(); ++i) c.skipPayload(rt);
                        } else {
                            c.skipPayload(ft);
                        }
                    }
                } else {
                    c.skipPayload(st);
                }
            }
        } else {
            c.skipPayload(t);
        }
    }
    if (!c.ok()) return false;
    out.count = static_cast<std::uint16_t>(std::min<std::uint32_t>(recordCount, 65535u));
    if (recordCount > 0) out.flags |= kFlagHasPoi;
    return true;
}

bool parseLevelDatNbt(std::span<const std::uint8_t> nbt, WorldMeta& out) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    auto parseDataCompound = [&]() {
        bool hasLegacyX = false, hasLegacyZ = false;
        while (c.ok()) {
            std::uint8_t t = c.readU8();
            if (!c.ok() || t == kTagEnd) break;
            std::string_view key = c.readString();
            if (key == "LevelName" && t == kTagString) {
                out.levelName = std::string(c.readString());
            } else if (key == "DataVersion" && t == kTagInt) {
                out.dataVersion = c.readI32();
            } else if (key == "Time" && t == kTagLong) {
                out.timeTicks = c.readI64();
            } else if (key == "LastPlayed" && t == kTagLong) {
                out.lastPlayedMs = c.readI64();
            } else if (key == "WasModded" && t == kTagByte) {
                out.wasModded = c.readI8() != 0;
            } else if (key == "SpawnX" && t == kTagInt) {
                out.spawnX = c.readI32();
                hasLegacyX = true;
            } else if (key == "SpawnY" && t == kTagInt) {
                out.spawnY = c.readI32();
            } else if (key == "SpawnZ" && t == kTagInt) {
                out.spawnZ = c.readI32();
                hasLegacyZ = true;
            } else if (key == "spawn" && t == kTagCompound) {
                while (c.ok()) {
                    std::uint8_t st = c.readU8();
                    if (!c.ok() || st == kTagEnd) break;
                    std::string_view sk = c.readString();
                    if (sk == "pos" && st == kTagIntArray) {
                        std::int32_t n = c.readI32();
                        if (n >= 3) {
                            out.spawnX = c.readI32();
                            out.spawnY = c.readI32();
                            out.spawnZ = c.readI32();
                            out.hasSpawn = true;
                            for (std::int32_t i = 3; i < n && c.ok(); ++i) c.readI32();
                        } else if (n > 0) {
                            c.skip(static_cast<std::size_t>(n) * 4u);
                        }
                    } else if (sk == "dimension" && st == kTagString) {
                        out.spawnDimension = normalizeDimensionId(c.readString());
                    } else {
                        c.skipPayload(st);
                    }
                }
            } else if (key == "Version" && t == kTagCompound) {
                while (c.ok()) {
                    std::uint8_t vt = c.readU8();
                    if (!c.ok() || vt == kTagEnd) break;
                    std::string_view vk = c.readString();
                    if (vk == "Name" && vt == kTagString) {
                        out.versionName = std::string(c.readString());
                    } else if (vk == "Id" && vt == kTagInt && out.dataVersion == 0) {
                        out.dataVersion = c.readI32();
                    } else {
                        c.skipPayload(vt);
                    }
                }
            } else if (key == "ServerBrands" && t == kTagList) {
                std::uint8_t bt = c.readU8();
                std::int32_t bc = c.readI32();
                for (std::int32_t i = 0; i < bc && c.ok(); ++i) {
                    if (bt == kTagString) {
                        std::string_view brand = c.readString();
                        if (out.serverBrands.size() < kMaxCollectedEntries) out.serverBrands.emplace_back(brand);
                    } else {
                        c.skipPayload(bt);
                    }
                }
            } else if (key == "modpackInfo" && t == kTagCompound) {
                while (c.ok()) {
                    std::uint8_t mt = c.readU8();
                    if (!c.ok() || mt == kTagEnd) break;
                    std::string_view mk = c.readString();
                    if (mk == "modpackName" && mt == kTagString) out.modpackName = std::string(c.readString());
                    else if (mk == "modpackVersion" && mt == kTagString) out.modpackVersion = std::string(c.readString());
                    else c.skipPayload(mt);
                }
            } else if (key == "WorldGenSettings" && t == kTagCompound) {
                while (c.ok()) {
                    std::uint8_t wt = c.readU8();
                    if (!c.ok() || wt == kTagEnd) break;
                    std::string_view wk = c.readString();
                    if (wk == "dimensions" && wt == kTagCompound) {
                        while (c.ok()) {
                            std::uint8_t dt = c.readU8();
                            if (!c.ok() || dt == kTagEnd) break;
                            std::string_view dimId = c.readString();
                            if (out.dimensions.size() < kMaxCollectedEntries) out.dimensions.emplace_back(dimId);
                            c.skipPayload(dt);
                        }
                    } else {
                        c.skipPayload(wt);
                    }
                }
            } else {
                c.skipPayload(t);
            }
        }
        if (!out.hasSpawn && hasLegacyX && hasLegacyZ) {
            out.hasSpawn = true;
        }
    };

    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "Data" && t == kTagCompound) {
            parseDataCompound();
        } else {
            c.skipPayload(t);
        }
    }
    return c.ok();
}

bool parsePlayerDatNbt(std::span<const std::uint8_t> nbt, PlayerPos& out) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    bool hasPos = false;
    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "Pos" && t == kTagList) {
            std::uint8_t pt = c.readU8();
            std::int32_t pc = c.readI32();
            if (pt == kTagDouble && pc >= 3) {
                out.x = c.readF64();
                out.y = c.readF64();
                out.z = c.readF64();
                hasPos = std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
                for (std::int32_t i = 3; i < pc && c.ok(); ++i) c.readF64();
            } else {
                for (std::int32_t i = 0; i < pc && c.ok(); ++i) c.skipPayload(pt);
            }
        } else if (key == "Dimension" && t == kTagString) {
            out.dimension = normalizeDimensionId(c.readString());
        } else if (key == "Dimension" && t == kTagInt) {
            out.dimension = normalizeDimension(c.readI32());
        } else {
            c.skipPayload(t);
        }
    }
    out.valid = c.ok() && hasPos;
    return out.valid;
}

bool parseTicketsDatNbt(std::span<const std::uint8_t> nbt, std::vector<TicketChunk>& out) {
    NbtCursor c(nbt);
    if (!c.beginRootCompound()) return false;

    auto decodePackedChunkPos = [&](std::int64_t packed) {
        std::int32_t cx = static_cast<std::int32_t>(static_cast<std::uint64_t>(packed) & 0xFFFFFFFFULL);
        std::int32_t cz = static_cast<std::int32_t>(static_cast<std::uint64_t>(packed) >> 32);
        out.push_back({cx, cz});
    };

    auto parseInner = [&]() {
        while (c.ok()) {
            std::uint8_t t = c.readU8();
            if (!c.ok() || t == kTagEnd) break;
            std::string_view key = c.readString();
            if (key == "Forced" && t == kTagLongArray) {
                std::int32_t n = c.readI32();
                for (std::int32_t i = 0; i < n && c.ok(); ++i) {
                    decodePackedChunkPos(c.readI64());
                }
            } else if (key == "tickets" && t == kTagList) {
                std::uint8_t tt = c.readU8();
                std::int32_t tc = c.readI32();
                if (tt == kTagCompound) {
                    for (std::int32_t i = 0; i < tc && c.ok(); ++i) {
                        while (c.ok()) {
                            std::uint8_t ft = c.readU8();
                            if (!c.ok() || ft == kTagEnd) break;
                            std::string_view fk = c.readString();
                            if (fk == "chunk_pos" && ft == kTagLong) {
                                decodePackedChunkPos(c.readI64());
                            } else if (fk == "chunk_pos" && ft == kTagIntArray) {
                                std::int32_t n = c.readI32();
                                if (n >= 2) {
                                    std::int32_t cx = c.readI32();
                                    std::int32_t cz = c.readI32();
                                    out.push_back({cx, cz});
                                    for (std::int32_t j = 2; j < n && c.ok(); ++j) c.readI32();
                                } else if (n > 0) {
                                    c.skip(static_cast<std::size_t>(n) * 4u);
                                }
                            } else {
                                c.skipPayload(ft);
                            }
                        }
                    }
                } else {
                    for (std::int32_t i = 0; i < tc && c.ok(); ++i) c.skipPayload(tt);
                }
            } else {
                c.skipPayload(t);
            }
        }
    };

    while (c.ok()) {
        std::uint8_t t = c.readU8();
        if (!c.ok() || t == kTagEnd) break;
        std::string_view key = c.readString();
        if (key == "data" && t == kTagCompound) {
            parseInner();
        } else {
            c.skipPayload(t);
        }
    }
    return c.ok();
}

} // namespace mccleaner
