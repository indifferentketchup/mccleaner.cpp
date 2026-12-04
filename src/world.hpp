#pragma once

#include "mccleaner/planner.hpp"
#include "mccleaner/region.hpp"
#include "mccleaner/types.hpp"
#include "store.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct ChunkBox {
    std::int32_t cx0 = 0;
    std::int32_t cz0 = 0;
    std::int32_t cx1 = 0;
    std::int32_t cz1 = 0;

    bool contains(std::int32_t cx, std::int32_t cz) const {
        return cx >= cx0 && cx <= cx1 && cz >= cz0 && cz <= cz1;
    }
};

struct RegionKey {
    std::int32_t rx = 0;
    std::int32_t rz = 0;
    bool operator==(const RegionKey& o) const { return rx == o.rx && rz == o.rz; }
    bool operator<(const RegionKey& o) const { return rx != o.rx ? rx < o.rx : rz < o.rz; }
};

struct RegionState {
    RegionKey key;
    std::string filename;
    std::string fullPath;
    std::uint64_t listedSize = 0;
    std::uint32_t listedMtime = 0;
    bool hasHeader = false;
    bool hasScan = false;
    mccleaner::RegionHeaderStats header;
    mccleaner::RegionScanResult scan;
    std::array<std::uint16_t, 1024> auxFlags{};
};

struct DimensionState {
    std::string id;
    std::string relBase;
    std::string regionDir;
    std::string regionRel;
    std::string entitiesDir;
    std::string entitiesRel;
    std::string poiDir;
    std::string poiRel;
    bool isNether = false;
    bool hasBounds = false;
    std::int32_t minRx = 0, maxRx = 0, minRz = 0, maxRz = 0;
    std::map<RegionKey, RegionState> regions;
    std::map<RegionKey, std::string> entitiesFiles; // key -> fullPath
    std::map<RegionKey, std::string> poiFiles;      // key -> fullPath
    std::vector<std::string> ticketsPaths;
    std::set<std::pair<std::int32_t, std::int32_t>> tickets;
    int ticketParseErrors = 0;
    std::uint32_t auxParseErrors = 0;
    int duplicateFiles = 0;
    bool headersScanned = false;
    bool deepScanned = false;
};

struct WorldState {
    std::string rootPath;
    std::string displayName;
    std::uint32_t levelDatMtime = 0;
    bool liveWorldDetected = false;
    mccleaner::WorldMeta meta;
    std::vector<mccleaner::PlayerPos> players;
    std::map<std::string, DimensionState> dimensions;
    std::vector<std::string> warnings;
    std::vector<std::string> trashBatches;
};

enum class CleanTier {
    Tier1Compact = 0,
    Tier2Proto = 1,
    Tier3Custom = 2,
};

struct CleanOptions {
    CleanTier tier = CleanTier::Tier1Compact;
    bool protectSpawn = true;
    int spawnRadius = 8;
    bool protectPlayers = true;
    int playerRadius = 6;
    bool protectTickets = true;
    bool protectPoi = true;
    bool protectBe = true;
    bool allowLootTableOnly = false;
    bool protectEntities = true;
    bool useInhabited = true;
    int maxInhabitedSec = 60;
    bool invertBoxes = false;
    bool syncAux = true;
    bool useTrash = true;
    bool purgeStubs = true;
    bool compactDeadSpace = true;
    std::vector<ChunkBox> deleteBoxes;
    std::vector<ChunkBox> keepBoxes;
};

struct RegionAction {
    RegionKey key;
    bool deleteStub = false;
    std::array<std::uint32_t, 32> deleteMask{};
};

struct CleanPlan {
    std::uint64_t totalBytes = 0;
    std::uint64_t totalDeadSpace = 0;
    std::uint64_t stubBytes = 0;
    std::uint32_t totalChunks = 0;
    std::uint32_t totalProto = 0;
    std::uint32_t chunksToDelete = 0;
    std::uint32_t regionsToDelete = 0;
    std::uint32_t regionsToCompact = 0;
    std::uint64_t estChunkReclaim = 0;
    std::uint64_t estDeadReclaim = 0;
    std::vector<RegionAction> actions;
    std::map<RegionKey, std::array<std::uint32_t, 32>> doomedMasks;
    std::map<RegionKey, std::array<std::uint32_t, 32>> protectedMasks;
    std::map<RegionKey, std::array<std::uint32_t, 32>> protoMasks;
};

struct CleanSummary {
    std::uint64_t reclaimedBytes = 0;
    std::uint32_t chunksDeleted = 0;
    std::uint32_t regionsCompacted = 0;
    std::uint32_t filesRemoved = 0;
    std::string batchName;
};

struct TrashBatchInfo {
    std::string batchName;
    int fileCount = 0;
    std::uint32_t newestMtime = 0;
};

// Immutable snapshot passed to background scan workers so UI-owned DimensionState is never mutated off-thread.
struct DimScanSnapshot {
    std::string dimId;
    std::string regionDir;
    std::string entitiesDir;
    std::string poiDir;
    bool isNether = false;
    std::int32_t focusRx = 0;
    std::int32_t focusRz = 0;
    std::vector<std::string> ticketsPaths;
    struct RegionInput {
        RegionKey key;
        std::string fullPath;
        std::uint64_t listedSize = 0;
        bool isStub = false;
    };
    struct AuxInput {
        RegionKey key;
        std::string fullPath;
        bool isPoi = false;
    };
    std::vector<RegionInput> regions;
    std::vector<AuxInput> auxFiles;
};

DimScanSnapshot makeDimScanSnapshot(const WorldState& world, const DimensionState& dim);

std::string prettyDimName(const std::string& id);
std::string formatBytes(std::uint64_t bytes);

WorldState discoverWorld(Store& store, const std::string& rootPath);

// Staged, thread-safe Pass 1 header scan (never mutates UI-owned DimensionState).
void scanDimensionHeadersStaged(
    Store& store,
    const DimScanSnapshot& snap,
    const std::atomic<bool>& cancel,
    const std::function<void(int done, int total)>& onProgress,
    const std::function<void(std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int parseErrors)>& onTickets,
    const std::function<void(const RegionKey& key, mccleaner::RegionHeaderStats header)>& onHeader);

// Staged, thread-safe Pass 2 deep scan (never mutates UI-owned DimensionState).
void scanDimensionDeepStaged(
    Store& store,
    const DimScanSnapshot& snap,
    const std::atomic<bool>& cancel,
    const std::function<void(int done, int total)>& onProgress,
    const std::function<void(const RegionKey& key, mccleaner::RegionScanResult scan,
                             std::uint32_t tileSize, std::vector<std::uint8_t> rgba)>& onRegionScan,
    const std::function<void(const RegionKey& key, std::array<std::uint16_t, 1024> auxFlags,
                             std::uint32_t parseErrors)>& onAuxScan);

// Convenience synchronous wrappers for CLI/E2E tools (mutate dim in-place when caller owns dim exclusively).
void scanDimensionHeaders(Store& store,
                          DimensionState& dim,
                          const std::atomic<bool>& cancel,
                          const std::function<void(int done, int total)>& onProgress);

void scanDimensionDeep(Store& store,
                       DimensionState& dim,
                       const std::atomic<bool>& cancel,
                       const std::function<void(int done, int total)>& onProgress,
                       const std::function<void(const RegionKey& key, std::uint32_t tileSize, const std::vector<std::uint8_t>& rgba)>& onTile);

CleanPlan computeCleanPlan(const WorldState& world, const DimensionState& dim, const CleanOptions& opt);

CleanSummary executeClean(Store& store,
                          const WorldState& world,
                          const DimensionState& dim,
                          const CleanPlan& plan,
                          const CleanOptions& opt,
                          const std::atomic<bool>& cancel,
                          const std::function<void(int done, int total)>& onProgress);

TrashBatchInfo inspectLatestTrash(Store& store, const std::string& rootPath);
int restoreLatestTrash(Store& store, const std::string& rootPath, std::string& outBatch);
