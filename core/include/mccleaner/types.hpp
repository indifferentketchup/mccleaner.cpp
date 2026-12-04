#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mccleaner {

constexpr std::uint32_t kCoreAbiVersion = 2u;

enum ChunkFlags : std::uint16_t {
    kFlagNone = 0,
    kFlagFullStatus = 1u << 0,
    kFlagProtochunk = 1u << 1,
    kFlagHasBlockEntity = 1u << 2,
    kFlagHasRealBlockEntity = 1u << 3,
    kFlagLootTableOnlyBe = 1u << 4,
    kFlagExternalMcc = 1u << 5,
    kFlagCustomCompression = 1u << 6,
    kFlagCorrupt = 1u << 7,
    kFlagTruncated = 1u << 8,
    kFlagHasEntities = 1u << 9,
    kFlagHasValuableEntity = 1u << 10,
    kFlagHasPoi = 1u << 11,
    kFlagUnparsed = 1u << 12,      // Fail-closed: NBT was not parsed (unreadable .mcc, custom, corrupt)
    kFlagAuxUnreadable = 1u << 13, // Fail-closed: entities/ or poi/ chunk failed to parse
};

struct ChunkMeta {
    std::int32_t chunkX = 0;
    std::int32_t chunkZ = 0;
    std::int32_t dataVersion = 0;
    std::int64_t inhabitedTime = 0;
    std::int64_t lastUpdate = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t payloadBytes = 0;
    std::uint16_t sectorCount = 0;
    std::uint16_t blockEntityCount = 0;
    std::uint16_t flags = kFlagNone;
    std::uint8_t compScheme = 0;
    std::uint8_t localIndex = 0;
};

struct RegionHeaderStats {
    std::int32_t regionX = 0;
    std::int32_t regionZ = 0;
    std::uint64_t fileSize = 0;
    std::uint64_t allocatedBytes = 0;
    std::uint64_t deadSpaceBytes = 0;
    std::uint32_t populatedChunks = 0;
    std::uint32_t truncatedChunks = 0;
    std::uint32_t minTimestamp = 0;
    std::uint32_t maxTimestamp = 0;
    bool isStub = false;
    bool unaligned = false;
    std::array<std::uint32_t, 32> presentMask{};
};

struct RegionScanResult {
    RegionHeaderStats header;
    std::uint64_t payloadBytesTotal = 0;
    std::uint64_t intraSectorSlackBytes = 0;
    std::uint32_t fullChunks = 0;
    std::uint32_t protoChunks = 0;
    std::uint32_t corruptChunks = 0;
    std::uint32_t unparsedChunks = 0;
    std::uint32_t externalMccChunks = 0;
    std::int32_t minDataVersion = 0;
    std::int32_t maxDataVersion = 0;
    std::vector<ChunkMeta> chunks;
    std::uint32_t tileSize = 0;
    std::vector<std::uint8_t> tileRgba;
};

struct AuxChunkFlags {
    std::uint16_t slot = 0;
    std::uint16_t flags = 0;
    std::uint16_t count = 0;
};

struct AuxRegionScanResult {
    std::int32_t regionX = 0;
    std::int32_t regionZ = 0;
    std::uint32_t parseErrors = 0;
    std::vector<AuxChunkFlags> chunks;
};

struct CompactResult {
    std::uint64_t bytesBefore = 0;
    std::uint64_t bytesAfter = 0;
    std::uint32_t keptChunks = 0;
    std::uint32_t deletedChunks = 0;
    bool deleteWholeFile = false;
    bool skippedNoSavings = false;
    std::vector<std::pair<std::int32_t, std::int32_t>> mccToDelete;
    std::vector<std::uint8_t> outputBytes;
};

struct WorldMeta {
    std::string levelName;
    std::string versionName;
    std::int32_t dataVersion = 0;
    std::int64_t timeTicks = 0;
    std::int64_t lastPlayedMs = 0;
    bool hasSpawn = false;
    std::int32_t spawnX = 0;
    std::int32_t spawnY = 0;
    std::int32_t spawnZ = 0;
    std::string spawnDimension = "minecraft:overworld";
    bool wasModded = false;
    std::vector<std::string> serverBrands;
    std::string modpackName;
    std::string modpackVersion;
    std::vector<std::string> dimensions;
};

struct PlayerPos {
    std::string uuid;
    bool valid = false;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    std::string dimension = "minecraft:overworld";
};

struct TicketChunk {
    std::int32_t chunkX = 0;
    std::int32_t chunkZ = 0;
};

// Canonicalizes dimension identifiers ("overworld", "0", "minecraft:overworld" -> "minecraft:overworld", etc.)
std::string normalizeDimensionId(std::string_view raw);

} // namespace mccleaner
