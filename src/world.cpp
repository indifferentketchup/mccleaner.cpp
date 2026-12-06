#include "world.hpp"

#include "mccleaner/compress.hpp"
#include "mccleaner/nbt.hpp"
#include "mccleaner/planner.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <random>

namespace {

constexpr const char* kTrashDir = "_chunkcleaner_trash";
constexpr std::int64_t kLiveServerWindowSec = 10 * 60;
constexpr std::size_t kLargeWorldTileThreshold = 512;
constexpr int kMaxTreeDepth = 64;

int floorDiv(int a, int b) {
    int q = a / b;
    int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) {
        --q;
    }
    return q;
}

bool isDuplicateMca(const std::string& name) {
    return name.size() > 10 && name.starts_with("r.") && name.ends_with(").mca") && name.find('(') != std::string::npos;
}

std::string makeTimestamp() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::random_device rd;
    unsigned int suffix = rd() & 0xFFFFu;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d_%02d-%02d-%02d_%04x",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, suffix);
    return buf;
}

std::vector<Entry> tryReadDir(Store& store, const std::string& dir) {
    try {
        return store.readDir(dir);
    } catch (const FsError&) {
        return {};
    }
}

bool tryExists(Store& store, const std::string& path, Entry* out = nullptr) {
    try {
        Entry e = store.stat(path);
        if (out) *out = e;
        return true;
    } catch (const FsError&) {
        return false;
    }
}

mccleaner::ExternalMccLoader makeStoreMccLoader(Store& store, const std::string& dir) {
    if (dir.empty()) {
        return nullptr;
    }
    return [&store, dir](std::int32_t cx, std::int32_t cz, std::vector<std::uint8_t>& out) -> bool {
        std::string mccPath = joinPath(dir, "c." + std::to_string(cx) + "." + std::to_string(cz) + ".mcc");
        try {
            out = store.readFile(mccPath);
            return !out.empty();
        } catch (const std::exception&) {
            return false;
        }
    };
}

bool inspectDimDir(Store& store,
                   const std::string& dimId,
                   const std::string& relBase,
                   const std::string& basePath,
                   bool flatRoot,
                   DimensionState& out) {
    out = DimensionState{};
    out.id = dimId;
    out.relBase = relBase;
    out.isNether = (dimId == "minecraft:the_nether" || dimId.find("nether") != std::string::npos);
    out.regionDir = flatRoot ? basePath : joinPath(basePath, "region");
    out.regionRel = flatRoot ? relBase : (relBase.empty() ? "region" : joinPath(relBase, "region"));
    if (!flatRoot) {
        out.entitiesDir = joinPath(basePath, "entities");
        out.entitiesRel = relBase.empty() ? "entities" : joinPath(relBase, "entities");
        out.poiDir = joinPath(basePath, "poi");
        out.poiRel = relBase.empty() ? "poi" : joinPath(relBase, "poi");
    }

    auto regEntries = tryReadDir(store, out.regionDir);
    for (const auto& e : regEntries) {
        if (e.dir) continue;
        std::int32_t rx = 0, rz = 0;
        if (mccleaner::parseRegionFilename(e.name, rx, rz)) {
            RegionState rs;
            rs.key = {rx, rz};
            rs.filename = e.name;
            rs.fullPath = joinPath(out.regionDir, e.name);
            rs.listedSize = static_cast<std::uint64_t>(std::max<std::int64_t>(0, e.size));
            rs.listedMtime = e.mtime;
            if (!out.hasBounds) {
                out.minRx = out.maxRx = rx;
                out.minRz = out.maxRz = rz;
                out.hasBounds = true;
            } else {
                out.minRx = std::min(out.minRx, rx);
                out.maxRx = std::max(out.maxRx, rx);
                out.minRz = std::min(out.minRz, rz);
                out.maxRz = std::max(out.maxRz, rz);
            }
            out.regions[rs.key] = std::move(rs);
        } else if (isDuplicateMca(e.name)) {
            out.duplicateFiles++;
        }
    }
    if (out.regions.empty() && out.duplicateFiles == 0) {
        return false;
    }

    if (!out.entitiesDir.empty()) {
        for (const auto& e : tryReadDir(store, out.entitiesDir)) {
            if (e.dir) continue;
            std::int32_t rx = 0, rz = 0;
            if (mccleaner::parseRegionFilename(e.name, rx, rz)) {
                out.entitiesFiles[{rx, rz}] = joinPath(out.entitiesDir, e.name);
            } else if (isDuplicateMca(e.name)) {
                out.duplicateFiles++;
            }
        }
    }
    if (!out.poiDir.empty()) {
        for (const auto& e : tryReadDir(store, out.poiDir)) {
            if (e.dir) continue;
            std::int32_t rx = 0, rz = 0;
            if (mccleaner::parseRegionFilename(e.name, rx, rz)) {
                out.poiFiles[{rx, rz}] = joinPath(out.poiDir, e.name);
            } else if (isDuplicateMca(e.name)) {
                out.duplicateFiles++;
            }
        }
    }

    std::string legacyTickets = joinPath(basePath, "data/chunks.dat");
    if (tryExists(store, legacyTickets)) out.ticketsPaths.push_back(legacyTickets);
    std::string modernTickets = joinPath(basePath, "data/minecraft/chunk_tickets.dat");
    if (tryExists(store, modernTickets)) out.ticketsPaths.push_back(modernTickets);
    return true;
}

void inspectDirTreeStats(Store& store, const std::string& dir, TrashBatchInfo& info, int depth = 0) {
    if (depth > kMaxTreeDepth) {
        throw std::runtime_error(dir + ": directory tree too deep");
    }
    for (const auto& e : store.readDir(dir)) {
        std::string path = joinPath(dir, e.name);
        if (e.dir) {
            inspectDirTreeStats(store, path, info, depth + 1);
        } else {
            info.fileCount++;
            if (e.mtime > info.newestMtime) {
                info.newestMtime = e.mtime;
            }
        }
    }
}

void writeFileAndReplaceSafe(Store& store,
                             const std::string& targetPath,
                             const std::vector<std::uint8_t>& bytes,
                             bool hasTrashBackup) {
    std::string tmpPath = targetPath + ".mccleaner-tmp";
    try {
        store.writeFile(tmpPath, bytes);
        store.replace(tmpPath, targetPath, hasTrashBackup);
    } catch (...) {
        try { store.remove(tmpPath); } catch (...) {}
        throw;
    }
}

void restoreDirTree(Store& store, const std::string& srcDir, const std::string& dstDir, int& restoredCount, int depth = 0) {
    if (depth > kMaxTreeDepth) {
        throw std::runtime_error(srcDir + ": directory tree too deep");
    }
    store.mkdirAll(dstDir);
    for (const auto& e : store.readDir(srcDir)) {
        std::string sp = joinPath(srcDir, e.name);
        std::string dp = joinPath(dstDir, e.name);
        if (e.dir) {
            restoreDirTree(store, sp, dp, restoredCount, depth + 1);
        } else {
            auto bytes = store.readFile(sp);
            // Source copy in _chunkcleaner_trash/<batch> stays intact until restoreDirTree finishes.
            writeFileAndReplaceSafe(store, dp, bytes, true);
            restoredCount++;
        }
    }
}

bool isBukkitFamilyServer(const std::vector<std::string>& brands) {
    for (const auto& b : brands) {
        std::string low;
        low.reserve(b.size());
        for (unsigned char ch : b) low.push_back(static_cast<char>(std::tolower(ch)));
        if (low.find("paper") != std::string::npos ||
            low.find("spigot") != std::string::npos ||
            low.find("craftbukkit") != std::string::npos ||
            low.find("purpur") != std::string::npos ||
            low.find("folia") != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

DimScanSnapshot makeDimScanSnapshot(const WorldState& world, const DimensionState& dim) {
    DimScanSnapshot snap;
    snap.dimId = dim.id;
    snap.regionDir = dim.regionDir;
    snap.entitiesDir = dim.entitiesDir;
    snap.poiDir = dim.poiDir;
    snap.isNether = dim.isNether;
    snap.ticketsPaths = dim.ticketsPaths;
    if (world.meta.hasSpawn && mccleaner::normalizeDimensionId(world.meta.spawnDimension) == dim.id) {
        snap.focusRx = floorDiv(world.meta.spawnX, 512);
        snap.focusRz = floorDiv(world.meta.spawnZ, 512);
    }
    snap.regions.reserve(dim.regions.size());
    for (const auto& [k, rs] : dim.regions) {
        snap.regions.push_back({k, rs.fullPath, rs.listedSize, rs.hasHeader && rs.header.isStub});
    }
    snap.auxFiles.reserve(dim.entitiesFiles.size() + dim.poiFiles.size());
    for (const auto& [k, p] : dim.entitiesFiles) {
        snap.auxFiles.push_back({k, p, false});
    }
    for (const auto& [k, p] : dim.poiFiles) {
        snap.auxFiles.push_back({k, p, true});
    }
    return snap;
}

std::string prettyDimName(const std::string& id) {
    if (id == "minecraft:overworld") return "Overworld";
    if (id == "minecraft:the_nether") return "The Nether";
    if (id == "minecraft:the_end") return "The End";
    return id;
}

std::string formatBytes(std::uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = static_cast<double>(bytes);
    int idx = 0;
    while (v >= 1024.0 && idx < 4) {
        v /= 1024.0;
        ++idx;
    }
    char buf[48];
    if (idx == 0) std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    else std::snprintf(buf, sizeof(buf), v >= 100.0 ? "%.1f %s" : "%.2f %s", v, kUnits[idx]);
    return buf;
}

WorldState discoverWorld(Store& store, const std::string& rootPath) {
    WorldState w;
    w.rootPath = rootPath;
    w.displayName = baseName(rootPath);

    std::string levelPath = joinPath(rootPath, "level.dat");
    Entry levelEntry;
    if (!tryExists(store, levelPath, &levelEntry)) {
        throw std::runtime_error("Folder does not contain level.dat: " + rootPath);
    }
    w.levelDatMtime = levelEntry.mtime;

    std::int64_t nowSec = static_cast<std::int64_t>(std::time(nullptr));
    if (levelEntry.mtime > 0 && (nowSec - static_cast<std::int64_t>(levelEntry.mtime)) < kLiveServerWindowSec) {
        w.liveWorldDetected = true;
        w.warnings.push_back("level.dat was modified within the last 10 minutes. Stop Minecraft or your game server before cleaning.");
    }
    Entry lockEntry;
    if (tryExists(store, joinPath(rootPath, "session.lock"), &lockEntry)) {
        if (lockEntry.mtime > 0 && (nowSec - static_cast<std::int64_t>(lockEntry.mtime)) < kLiveServerWindowSec) {
            w.liveWorldDetected = true;
            w.warnings.push_back("session.lock was modified within the last 10 minutes. Stop Minecraft or your game server before cleaning.");
        }
    }

    mccleaner::Decompressor dec;
    {
        auto raw = store.readFile(levelPath);
        std::vector<std::uint8_t> nbt;
        if (dec.decompressGzipOrRaw(raw, nbt).status == mccleaner::DecompressStatus::Ok) {
            mccleaner::parseLevelDatNbt(nbt, w.meta);
            if (!w.meta.levelName.empty()) {
                w.displayName = w.meta.levelName;
            }
        }
    }

    if (store.isRemote() && !store.supportsAtomicReplace()) {
        w.warnings.push_back("SFTP server does not advertise posix-rename@openssh.com; Trash backup is required for safe overwrites.");
    }

    const std::pair<const char*, const char*> sidecars[] = {
        {"DistantHorizons.sqlite", "DistantHorizons.sqlite detected: distant LOD cache is not cleaned."},
        {"mcmmo_regions", "mcmmo_regions/ detected: mcMMO tracks placed blocks outside .mca files."},
        {"minecolonies", "minecolonies/ detected: add Keep boxes around colonies before deleting chunks."},
        {"openpartiesandclaims", "openpartiesandclaims/ detected: protect claimed chunks with Keep boxes."},
    };
    for (const auto& [name, msg] : sidecars) {
        if (tryExists(store, joinPath(rootPath, name))) {
            w.warnings.push_back(msg);
        }
    }

    // 1. Modern 26.x / modded dimensions/<ns>/<path>
    std::string dimsRoot = joinPath(rootPath, "dimensions");
    for (const auto& ns : tryReadDir(store, dimsRoot)) {
        if (!ns.dir) continue;
        std::string nsPath = joinPath(dimsRoot, ns.name);
        for (const auto& dp : tryReadDir(store, nsPath)) {
            if (!dp.dir) continue;
            std::string dimId = ns.name + ":" + dp.name;
            std::string relBase = "dimensions/" + ns.name + "/" + dp.name;
            std::string fullDim = joinPath(nsPath, dp.name);
            DimensionState ds;
            if (inspectDimDir(store, dimId, relBase, fullDim, false, ds) ||
                inspectDimDir(store, dimId, relBase, fullDim, true, ds)) {
                w.dimensions[dimId] = std::move(ds);
            }
        }
    }

    // 2. Classic Overworld / DIM-1 / DIM1
    if (!w.dimensions.contains("minecraft:overworld")) {
        DimensionState ds;
        if (inspectDimDir(store, "minecraft:overworld", "", rootPath, false, ds)) {
            w.dimensions["minecraft:overworld"] = std::move(ds);
        }
    }
    if (!w.dimensions.contains("minecraft:the_nether")) {
        DimensionState ds;
        if (inspectDimDir(store, "minecraft:the_nether", "DIM-1", joinPath(rootPath, "DIM-1"), false, ds)) {
            w.dimensions["minecraft:the_nether"] = std::move(ds);
        }
    }
    if (!w.dimensions.contains("minecraft:the_end")) {
        DimensionState ds;
        if (inspectDimDir(store, "minecraft:the_end", "DIM1", joinPath(rootPath, "DIM1"), false, ds)) {
            w.dimensions["minecraft:the_end"] = std::move(ds);
        }
    }

    if (w.dimensions.empty()) {
        throw std::runtime_error("No region .mca files were found in " + rootPath);
    }

    if (isBukkitFamilyServer(w.meta.serverBrands) &&
        (!w.dimensions.contains("minecraft:the_nether") || !w.dimensions.contains("minecraft:the_end"))) {
        w.warnings.push_back("Paper/Spigot server detected without DIM-1/DIM1 here. Open world_nether/ and world_the_end/ separately to clean those dimensions.");
    }

    int totalDups = 0;
    for (const auto& [_, d] : w.dimensions) totalDups += d.duplicateFiles;
    if (totalDups > 0) {
        w.warnings.push_back(std::to_string(totalDups) + " Windows duplicate region file(s) like \"r.X.Z (1).mca\" ignored.");
    }

    // 3. Players (playerdata/ and players/data/)
    for (const char* pdir : {"playerdata", "players/data"}) {
        std::string fullDir = joinPath(rootPath, pdir);
        for (const auto& e : tryReadDir(store, fullDir)) {
            if (e.dir || e.name.size() < 5 || !e.name.ends_with(".dat")) continue;
            try {
                auto raw = store.readFile(joinPath(fullDir, e.name));
                std::vector<std::uint8_t> nbt;
                if (dec.decompressGzipOrRaw(raw, nbt).status == mccleaner::DecompressStatus::Ok) {
                    mccleaner::PlayerPos pos;
                    pos.uuid = e.name.substr(0, e.name.size() - 4);
                    if (mccleaner::parsePlayerDatNbt(nbt, pos)) {
                        w.players.push_back(std::move(pos));
                    }
                }
            } catch (const std::exception&) {
            }
        }
    }

    // 4. Trash batches
    for (const auto& e : tryReadDir(store, joinPath(rootPath, kTrashDir))) {
        if (e.dir) w.trashBatches.push_back(e.name);
    }
    std::sort(w.trashBatches.begin(), w.trashBatches.end(), std::greater<>());

    return w;
}

void scanDimensionHeadersStaged(
    Store& store,
    const DimScanSnapshot& snap,
    const std::atomic<bool>& cancel,
    const std::function<void(int done, int total)>& onProgress,
    const std::function<void(std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int parseErrors)>& onTickets,
    const std::function<void(const RegionKey& key, mccleaner::RegionHeaderStats header)>& onHeader) {
    // Load tickets first
    {
        mccleaner::Decompressor dec;
        std::vector<std::pair<std::int32_t, std::int32_t>> allTickets;
        int parseErrors = 0;
        for (const auto& tp : snap.ticketsPaths) {
            if (cancel.load()) return;
            try {
                auto raw = store.readFile(tp);
                std::vector<std::uint8_t> nbt;
                if (dec.decompressGzipOrRaw(raw, nbt).status == mccleaner::DecompressStatus::Ok) {
                    std::vector<mccleaner::TicketChunk> list;
                    if (mccleaner::parseTicketsDatNbt(nbt, list)) {
                        for (const auto& tc : list) allTickets.emplace_back(tc.chunkX, tc.chunkZ);
                    } else {
                        parseErrors++;
                    }
                } else {
                    parseErrors++;
                }
            } catch (const std::exception&) {
                parseErrors++;
            }
        }
        if (onTickets && (!allTickets.empty() || parseErrors > 0)) {
            onTickets(std::move(allTickets), parseErrors);
        }
    }

    std::atomic<int> done{0};
    int total = static_cast<int>(snap.regions.size());
    int workers = store.recommendedScanWorkers();

    runPool<DimScanSnapshot::RegionInput>(snap.regions, workers, cancel, [&](const DimScanSnapshot::RegionInput& in) {
        mccleaner::RegionHeaderStats hdr;
        if (in.listedSize == 0) {
            hdr = mccleaner::inspectRegionHeader({}, 0, in.key.rx, in.key.rz);
        } else {
            auto hdrBytes = store.readRange(in.fullPath, 0, 8192);
            hdr = mccleaner::inspectRegionHeader(hdrBytes, in.listedSize, in.key.rx, in.key.rz);
        }
        if (onHeader) {
            onHeader(in.key, std::move(hdr));
        }
        int d = done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (onProgress && (d % 8 == 0 || d == total)) {
            onProgress(d, total);
        }
    });
}

void scanDimensionDeepStaged(
    Store& store,
    const DimScanSnapshot& snap,
    const std::atomic<bool>& cancel,
    const std::function<void(int done, int total)>& onProgress,
    const std::function<void(const RegionKey& key, mccleaner::RegionScanResult scan,
                             std::uint32_t tileSize, std::vector<std::uint8_t> rgba)>& onRegionScan,
    const std::function<void(const RegionKey& key, std::array<std::uint16_t, 1024> auxFlags,
                             std::uint32_t parseErrors)>& onAuxScan) {
    std::vector<DimScanSnapshot::RegionInput> nonStubs;
    nonStubs.reserve(snap.regions.size());
    for (const auto& r : snap.regions) {
        if (!r.isStub) nonStubs.push_back(r);
    }
    std::sort(nonStubs.begin(), nonStubs.end(), [&](const auto& a, const auto& b) {
        std::int64_t dax = a.key.rx - snap.focusRx;
        std::int64_t daz = a.key.rz - snap.focusRz;
        std::int64_t dbx = b.key.rx - snap.focusRx;
        std::int64_t dbz = b.key.rz - snap.focusRz;
        return (dax * dax + daz * daz) < (dbx * dbx + dbz * dbz);
    });

    const std::uint32_t pxPerChunk = nonStubs.size() > kLargeWorldTileThreshold ? 4u : 8u;
    int total = static_cast<int>(nonStubs.size() + snap.auxFiles.size());
    std::atomic<int> done{0};
    int workers = store.isRemote() ? std::min(store.recommendedScanWorkers(), 8) : store.recommendedScanWorkers();

    auto regionMccLoader = makeStoreMccLoader(store, snap.regionDir);
    auto entitiesMccLoader = makeStoreMccLoader(store, snap.entitiesDir);
    auto poiMccLoader = makeStoreMccLoader(store, snap.poiDir);

    runPool<DimScanSnapshot::RegionInput>(nonStubs, workers, cancel, [&](const DimScanSnapshot::RegionInput& in) {
        auto bytes = store.readFile(in.fullPath);
        mccleaner::Decompressor dec;
        auto result = mccleaner::scanRegion(bytes, in.key.rx, in.key.rz, snap.isNether,
                                            pxPerChunk, dec, regionMccLoader);
        std::uint32_t tileSize = result.tileSize;
        std::vector<std::uint8_t> rgba = std::move(result.tileRgba);
        result.tileRgba.clear();
        result.tileRgba.shrink_to_fit();
        if (onRegionScan) {
            onRegionScan(in.key, std::move(result), tileSize, std::move(rgba));
        }
        int d = done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (onProgress && (d % 4 == 0 || d == total)) {
            onProgress(d, total);
        }
    });

    runPool<DimScanSnapshot::AuxInput>(snap.auxFiles, workers, cancel, [&](const DimScanSnapshot::AuxInput& job) {
        std::array<std::uint16_t, 1024> flags{};
        std::uint32_t parseErrors = 0;
        try {
            auto bytes = store.readFile(job.fullPath);
            mccleaner::Decompressor dec;
            auto res = mccleaner::scanAuxRegion(bytes, job.key.rx, job.key.rz, job.isPoi, dec,
                                                job.isPoi ? poiMccLoader : entitiesMccLoader);
            for (const auto& c : res.chunks) {
                if (c.slot < 1024u) {
                    flags[c.slot] |= c.flags;
                }
            }
            parseErrors = res.parseErrors;
        } catch (const std::exception&) {
            // Fail-closed: if aux region couldn't be read, protect all slots in that region.
            flags.fill(mccleaner::kFlagAuxUnreadable);
            parseErrors = 1;
        }
        if (onAuxScan) {
            onAuxScan(job.key, flags, parseErrors);
        }
        int d = done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (onProgress && (d % 8 == 0 || d == total)) {
            onProgress(d, total);
        }
    });
}

void scanDimensionHeaders(Store& store,
                          DimensionState& dim,
                          const std::atomic<bool>& cancel,
                          const std::function<void(int done, int total)>& onProgress) {
    WorldState dummy;
    DimScanSnapshot snap = makeDimScanSnapshot(dummy, dim);
    std::mutex mu;
    scanDimensionHeadersStaged(
        store, snap, cancel, onProgress,
        [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
            std::lock_guard lock(mu);
            for (const auto& t : tickets) dim.tickets.insert(t);
            dim.ticketParseErrors += errs;
        },
        [&](const RegionKey& key, mccleaner::RegionHeaderStats header) {
            std::lock_guard lock(mu);
            auto& rs = dim.regions.at(key);
            rs.header = std::move(header);
            rs.hasHeader = true;
        });
    if (!cancel.load()) {
        dim.headersScanned = true;
    }
}

void scanDimensionDeep(Store& store,
                       DimensionState& dim,
                       const std::atomic<bool>& cancel,
                       const std::function<void(int done, int total)>& onProgress,
                       const std::function<void(const RegionKey& key, std::uint32_t tileSize, const std::vector<std::uint8_t>& rgba)>& onTile) {
    WorldState dummy;
    DimScanSnapshot snap = makeDimScanSnapshot(dummy, dim);
    std::mutex mu;
    scanDimensionDeepStaged(
        store, snap, cancel, onProgress,
        [&](const RegionKey& key, mccleaner::RegionScanResult scan,
            std::uint32_t tileSize, std::vector<std::uint8_t> rgba) {
            if (onTile && tileSize > 0 && !rgba.empty()) {
                onTile(key, tileSize, rgba);
            }
            std::lock_guard lock(mu);
            auto& rs = dim.regions.at(key);
            rs.header = scan.header;
            rs.hasHeader = true;
            rs.scan = std::move(scan);
            rs.hasScan = true;
        },
        [&](const RegionKey& key, std::array<std::uint16_t, 1024> auxFlags, std::uint32_t parseErrors) {
            std::lock_guard lock(mu);
            auto it = dim.regions.find(key);
            if (it != dim.regions.end()) {
                for (std::size_t i = 0; i < 1024u; ++i) {
                    it->second.auxFlags[i] |= auxFlags[i];
                }
            }
            dim.auxParseErrors += parseErrors;
        });
    if (!cancel.load()) {
        dim.deepScanned = true;
    }
}

CleanPlan computeCleanPlan(const WorldState& world, const DimensionState& dim, const CleanOptions& opt) {
    CleanPlan plan;

    std::set<std::pair<std::int32_t, std::int32_t>> protectedSet;
    if (opt.protectSpawn && world.meta.hasSpawn &&
        mccleaner::normalizeDimensionId(world.meta.spawnDimension) == dim.id) {
        int scx = floorDiv(world.meta.spawnX, 16);
        int scz = floorDiv(world.meta.spawnZ, 16);
        int r = std::max(0, opt.spawnRadius);
        for (int dx = -r; dx <= r; ++dx)
            for (int dz = -r; dz <= r; ++dz)
                protectedSet.insert({scx + dx, scz + dz});
    }
    if (opt.protectPlayers) {
        int r = std::max(0, opt.playerRadius);
        for (const auto& p : world.players) {
            if (mccleaner::normalizeDimensionId(p.dimension) != dim.id) continue;
            int pcx = floorDiv(static_cast<int>(std::floor(p.x)), 16);
            int pcz = floorDiv(static_cast<int>(std::floor(p.z)), 16);
            for (int dx = -r; dx <= r; ++dx)
                for (int dz = -r; dz <= r; ++dz)
                    protectedSet.insert({pcx + dx, pcz + dz});
        }
    }
    if (opt.protectTickets) {
        for (const auto& t : dim.tickets) protectedSet.insert(t);
    }

    mccleaner::PlanPolicy policy;
    policy.tier = static_cast<mccleaner::PlanTier>(static_cast<int>(opt.tier));
    policy.protectPoi = opt.protectPoi;
    policy.protectBe = opt.protectBe;
    policy.allowLootTableOnly = opt.allowLootTableOnly;
    policy.protectEntities = opt.protectEntities;
    policy.useInhabited = opt.useInhabited;
    policy.maxInhabitedTicks = static_cast<std::int64_t>(std::max(0, opt.maxInhabitedSec)) * 20;
    policy.invertBoxes = opt.invertBoxes;
    policy.purgeStubs = opt.purgeStubs;
    policy.compactDeadSpace = opt.compactDeadSpace;

    std::vector<mccleaner::ChunkRect> delRects;
    delRects.reserve(opt.deleteBoxes.size());
    for (const auto& b : opt.deleteBoxes) {
        delRects.push_back({b.cx0, b.cz0, b.cx1, b.cz1});
    }

    for (const auto& [key, rs] : dim.regions) {
        if (!rs.hasHeader) continue;
        plan.totalBytes += rs.header.fileSize;
        plan.totalChunks += rs.header.populatedChunks;

        if (rs.header.isStub) {
            plan.stubBytes += rs.header.fileSize;
        } else {
            plan.totalDeadSpace += rs.header.deadSpaceBytes;
        }
        if (rs.hasScan) {
            plan.totalProto += rs.scan.protoChunks;
        }

        // Build per-region external protection bitmask (spawn + players + tickets + keepBoxes)
        std::array<std::uint32_t, 32> extProt{};
        if (rs.hasScan) {
            for (const auto& ch : rs.scan.chunks) {
                bool isProt = protectedSet.contains({ch.chunkX, ch.chunkZ});
                for (const auto& kb : opt.keepBoxes) {
                    if (isProt) break;
                    if (kb.contains(ch.chunkX, ch.chunkZ)) isProt = true;
                }
                if (isProt) {
                    int lx = ((ch.chunkX % 32) + 32) % 32;
                    int lz = ((ch.chunkZ % 32) + 32) % 32;
                    std::uint32_t slot = static_cast<std::uint32_t>((lz << 5) | lx);
                    extProt[slot >> 5] |= (1u << (slot & 31u));
                }
            }
        }

        std::span<const mccleaner::ChunkMeta> chunksSpan;
        if (rs.hasScan) {
            chunksSpan = rs.scan.chunks;
        }

        auto regOut = mccleaner::evaluateRegionPlan(
            rs.header, chunksSpan, rs.auxFlags, extProt, delRects, policy);

        if (regOut.deleteCount > 0) plan.doomedMasks[key] = regOut.deleteMask;
        plan.protectedMasks[key] = regOut.protectedMask;
        plan.protoMasks[key] = regOut.protoMask;

        if (regOut.action == mccleaner::RegionActionKind::DeleteStub) {
            plan.regionsToDelete++;
            plan.estDeadReclaim += regOut.estDeadReclaim;
            plan.actions.push_back({key, true, {}});
        } else if (regOut.action == mccleaner::RegionActionKind::DeleteWhole) {
            plan.regionsToDelete++;
            plan.chunksToDelete += rs.header.populatedChunks;
            plan.estChunkReclaim += regOut.estChunkReclaim;
            plan.actions.push_back({key, false, regOut.deleteMask});
        } else if (regOut.action == mccleaner::RegionActionKind::Compact) {
            plan.regionsToCompact++;
            plan.chunksToDelete += regOut.deleteCount;
            plan.estChunkReclaim += regOut.estChunkReclaim;
            plan.estDeadReclaim += regOut.estDeadReclaim;
            plan.actions.push_back({key, false, regOut.deleteMask});
        }
    }
    return plan;
}

CleanSummary executeClean(Store& store,
                          const WorldState& world,
                          const DimensionState& dim,
                          const CleanPlan& plan,
                          const CleanOptions& opt,
                          const std::atomic<bool>& cancel,
                          const std::function<void(int done, int total)>& onProgress) {
    // Re-check level.dat mtime right before writing to catch a live server started after opening.
    if (world.levelDatMtime > 0) {
        Entry lvlNow;
        if (tryExists(store, joinPath(world.rootPath, "level.dat"), &lvlNow) &&
            lvlNow.mtime > 0 && lvlNow.mtime != world.levelDatMtime) {
            throw std::runtime_error(
                "level.dat changed since this world was opened. Stop Minecraft or your server and reopen before cleaning.");
        }
    }

    CleanSummary sum;
    sum.batchName = makeTimestamp();
    std::string trashBase = joinPath(joinPath(world.rootPath, kTrashDir), sum.batchName);

    auto backupIfWanted = [&](const std::string& relDir, const std::string& srcPath, const std::vector<std::uint8_t>& raw) {
        if (!opt.useTrash) return;
        std::string dstDir = joinPath(trashBase, relDir);
        store.mkdirAll(dstDir);
        store.writeFile(joinPath(dstDir, baseName(srcPath)), raw);
    };

    int total = static_cast<int>(plan.actions.size());
    int done = 0;

    for (const auto& act : plan.actions) {
        if (cancel.load()) break;
        const auto& rs = dim.regions.at(act.key);

        // Revalidate file mtime/size before destructive modification (TOCTOU guard)
        Entry curStat;
        if (tryExists(store, rs.fullPath, &curStat)) {
            if (rs.listedMtime > 0 && curStat.mtime > 0 && curStat.mtime != rs.listedMtime) {
                throw std::runtime_error(
                    "Region " + rs.filename + " changed on disk since scanning (stop server and rescan first).");
            }
        }

        if (act.deleteStub) {
            if (opt.useTrash) {
                auto raw = store.readFile(rs.fullPath);
                backupIfWanted(dim.regionRel, rs.fullPath, raw);
            }
            store.remove(rs.fullPath);
            sum.reclaimedBytes += rs.header.fileSize;
            sum.filesRemoved++;
        } else {
            auto raw = store.readFile(rs.fullPath);
            auto cmp = mccleaner::compactRegion(raw, act.key.rx, act.key.rz, act.deleteMask, false);
            if (!cmp.skippedNoSavings) {
                backupIfWanted(dim.regionRel, rs.fullPath, raw);

                if (cmp.deleteWholeFile) {
                    store.remove(rs.fullPath);
                    sum.filesRemoved++;
                } else {
                    writeFileAndReplaceSafe(store, rs.fullPath, cmp.outputBytes, opt.useTrash);
                    sum.regionsCompacted++;
                }

                for (const auto& [cx, cz] : cmp.mccToDelete) {
                    std::string mccName = "c." + std::to_string(cx) + "." + std::to_string(cz) + ".mcc";
                    std::string mccPath = joinPath(dim.regionDir, mccName);
                    if (tryExists(store, mccPath)) {
                        if (opt.useTrash) backupIfWanted(dim.regionRel, mccPath, store.readFile(mccPath));
                        store.remove(mccPath);
                    }
                }

                if (opt.syncAux && cmp.deletedChunks > 0) {
                    auto syncAuxMap = [&](const std::map<RegionKey, std::string>& m,
                                          const std::string& auxDir,
                                          const std::string& rel) {
                        auto it = m.find(act.key);
                        if (it == m.end()) return;
                        auto auxRaw = store.readFile(it->second);
                        auto auxCmp = mccleaner::compactRegion(auxRaw, act.key.rx, act.key.rz, act.deleteMask, false);
                        if (!auxCmp.skippedNoSavings && (auxCmp.deletedChunks > 0 || auxCmp.bytesAfter < auxCmp.bytesBefore)) {
                            backupIfWanted(rel, it->second, auxRaw);
                            if (auxCmp.deleteWholeFile) {
                                store.remove(it->second);
                            } else {
                                writeFileAndReplaceSafe(store, it->second, auxCmp.outputBytes, opt.useTrash);
                            }
                            // Also remove deleted aux external .mcc files
                            for (const auto& [cx, cz] : auxCmp.mccToDelete) {
                                std::string mccName = "c." + std::to_string(cx) + "." + std::to_string(cz) + ".mcc";
                                std::string mccPath = joinPath(auxDir, mccName);
                                if (tryExists(store, mccPath)) {
                                    if (opt.useTrash) backupIfWanted(rel, mccPath, store.readFile(mccPath));
                                    store.remove(mccPath);
                                }
                            }
                            if (auxCmp.bytesBefore > auxCmp.bytesAfter) {
                                sum.reclaimedBytes += (auxCmp.bytesBefore - auxCmp.bytesAfter);
                            }
                        }
                    };
                    syncAuxMap(dim.entitiesFiles, dim.entitiesDir, dim.entitiesRel);
                    syncAuxMap(dim.poiFiles, dim.poiDir, dim.poiRel);
                }

                if (cmp.bytesBefore > cmp.bytesAfter) {
                    sum.reclaimedBytes += (cmp.bytesBefore - cmp.bytesAfter);
                }
                sum.chunksDeleted += cmp.deletedChunks;
            }
        }

        ++done;
        if (onProgress) onProgress(done, total);
    }

    return sum;
}

TrashBatchInfo inspectLatestTrash(Store& store, const std::string& rootPath) {
    TrashBatchInfo info;
    std::string trashRoot = joinPath(rootPath, kTrashDir);
    std::vector<std::string> batches;
    for (const auto& e : tryReadDir(store, trashRoot)) {
        if (e.dir) batches.push_back(e.name);
    }
    if (batches.empty()) return info;
    std::sort(batches.begin(), batches.end(), std::greater<>());
    info.batchName = batches.front();
    inspectDirTreeStats(store, joinPath(trashRoot, info.batchName), info);
    return info;
}

int restoreLatestTrash(Store& store, const std::string& rootPath, std::string& outBatch) {
    std::string trashRoot = joinPath(rootPath, kTrashDir);
    std::vector<std::string> batches;
    for (const auto& e : tryReadDir(store, trashRoot)) {
        if (e.dir) batches.push_back(e.name);
    }
    if (batches.empty()) return 0;
    std::sort(batches.begin(), batches.end(), std::greater<>());
    outBatch = batches.front();
    std::string batchPath = joinPath(trashRoot, outBatch);
    int restored = 0;
    restoreDirTree(store, batchPath, rootPath, restored);
    store.removeDirRecursive(batchPath);
    return restored;
}
