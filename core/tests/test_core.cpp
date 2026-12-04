#include "mccleaner/compress.hpp"
#include "mccleaner/mapcolor.hpp"
#include "mccleaner/nbt.hpp"
#include "mccleaner/planner.hpp"
#include "mccleaner/region.hpp"

#include "lz4.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define CHECK(expr)                                                                     \
    do {                                                                                \
        if (!(expr)) {                                                                  \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "      \
                      << #expr << "\n";                                                 \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)

namespace fs = std::filesystem;
using namespace mccleaner;

namespace {

std::vector<std::uint8_t> readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    CHECK(in.good());
    auto sz = in.tellg();
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

void writeU32BE(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

void writeU32LE(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

// Build minimal valid flattened chunk NBT (uncompressed) for synthetic LZ4 & .mcc tests.
std::vector<std::uint8_t> makeSyntheticChunkNbt(std::int32_t cx, std::int32_t cz, std::int64_t inhabited) {
    std::vector<std::uint8_t> b;
    auto pushU16 = [&](std::uint16_t v) { b.push_back(v >> 8); b.push_back(v & 0xFF); };
    auto pushI32 = [&](std::int32_t v) {
        b.push_back((v >> 24) & 0xFF); b.push_back((v >> 16) & 0xFF);
        b.push_back((v >> 8) & 0xFF); b.push_back(v & 0xFF);
    };
    auto pushI64 = [&](std::int64_t v) {
        pushI32(static_cast<std::int32_t>(static_cast<std::uint64_t>(v) >> 32));
        pushI32(static_cast<std::int32_t>(static_cast<std::uint64_t>(v) & 0xFFFFFFFFu));
    };
    auto pushStr = [&](std::string_view s) {
        pushU16(static_cast<std::uint16_t>(s.size()));
        b.insert(b.end(), s.begin(), s.end());
    };
    b.push_back(10); pushStr(""); // root compound
    b.push_back(3); pushStr("DataVersion"); pushI32(5023);
    b.push_back(3); pushStr("xPos"); pushI32(cx);
    b.push_back(3); pushStr("zPos"); pushI32(cz);
    b.push_back(4); pushStr("InhabitedTime"); pushI64(inhabited);
    b.push_back(8); pushStr("status"); pushStr("minecraft:full");
    b.push_back(0); // end root
    return b;
}

std::vector<std::uint8_t> encodeLz4JavaBlock(std::span<const std::uint8_t> raw, bool compress) {
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> payload;
    std::uint8_t token = compress ? 0x26u : 0x16u;
    if (compress) {
        int maxDst = LZ4_compressBound(static_cast<int>(raw.size()));
        payload.resize(static_cast<std::size_t>(maxDst));
        int n = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()),
                                     reinterpret_cast<char*>(payload.data()),
                                     static_cast<int>(raw.size()), maxDst);
        CHECK(n > 0);
        payload.resize(static_cast<std::size_t>(n));
    } else {
        payload.assign(raw.begin(), raw.end());
    }
    std::uint32_t check = lz4JavaBlockChecksum(raw);

    std::uint8_t hdr[21];
    std::memcpy(hdr, "LZ4Block", 8);
    hdr[8] = token;
    writeU32LE(hdr + 9, static_cast<std::uint32_t>(payload.size()));
    writeU32LE(hdr + 13, static_cast<std::uint32_t>(raw.size()));
    writeU32LE(hdr + 17, check);
    out.insert(out.end(), hdr, hdr + 21);
    out.insert(out.end(), payload.begin(), payload.end());

    // End-of-stream block (compLen=0, decompLen=0)
    std::uint8_t eof[21]{};
    std::memcpy(eof, "LZ4Block", 8);
    eof[8] = 0x16u;
    out.insert(out.end(), eof, eof + 21);
    return out;
}

void testRegionFilename() {
    std::int32_t rx = 0, rz = 0;
    CHECK(parseRegionFilename("r.0.0.mca", rx, rz) && rx == 0 && rz == 0);
    CHECK(parseRegionFilename("r.-12.45.mca", rx, rz) && rx == -12 && rz == 45);
    CHECK(!parseRegionFilename("r.0.0 (1).mca", rx, rz));
    CHECK(!parseRegionFilename("c.0.0.mcc", rx, rz));
    CHECK(!parseRegionFilename("r.0.mca", rx, rz));
    std::cout << "[PASS] parseRegionFilename\n";
}

void testLz4BlockAndExternalMccAndCompact() {
    auto nbt0 = makeSyntheticChunkNbt(0, 0, 12345);
    auto nbt1 = makeSyntheticChunkNbt(1, 0, 99999);
    auto lz4Compressed = encodeLz4JavaBlock(nbt0, true);
    auto lz4Raw = encodeLz4JavaBlock(nbt1, false);

    // Verify checksum corruption is rejected
    auto badLz4 = lz4Compressed;
    badLz4[17] ^= 0x01u;
    Decompressor dec;
    std::vector<std::uint8_t> out;
    CHECK(dec.decompressChunk(4, badLz4, out).status == DecompressStatus::CorruptData);

    // Build synthetic .mca with:
    // - slot 0 (cx=0,cz=0) at sector 4 (leaving sectors 2..3 as dead space!), scheme 4 (LZ4)
    // - slot 1 (cx=1,cz=0) at sector 6 (leaving sector 5 as dead space!), scheme 0x84 (external .mcc LZ4)
    // - slot 2 (cx=2,cz=0) at sector 7, scheme 127 (CUSTOM)
    // - trailing unreferenced orphan sector 8!
    std::vector<std::uint8_t> mca(9 * 4096, 0u);
    writeU32BE(mca.data() + 0 * 4, (4u << 8) | 1u);
    writeU32BE(mca.data() + 4096 + 0 * 4, 1700000001u);
    writeU32BE(mca.data() + 4 * 4096, static_cast<std::uint32_t>(lz4Compressed.size() + 1u));
    mca[4 * 4096 + 4] = 4u;
    std::memcpy(mca.data() + 4 * 4096 + 5, lz4Compressed.data(), lz4Compressed.size());

    writeU32BE(mca.data() + 1 * 4, (6u << 8) | 1u);
    writeU32BE(mca.data() + 4096 + 1 * 4, 1700000002u);
    writeU32BE(mca.data() + 6 * 4096, 1u);
    mca[6 * 4096 + 4] = 0x84u; // external .mcc using scheme 4

    writeU32BE(mca.data() + 2 * 4, (7u << 8) | 1u);
    writeU32BE(mca.data() + 4096 + 2 * 4, 1700000003u);
    writeU32BE(mca.data() + 7 * 4096, 5u);
    mca[7 * 4096 + 4] = 127u;
    mca[7 * 4096 + 5] = 0xDE; mca[7 * 4096 + 6] = 0xAD; mca[7 * 4096 + 7] = 0xBE; mca[7 * 4096 + 8] = 0xEF;

    auto hdr = inspectRegionHeader(mca, mca.size(), 0, 0);
    CHECK(hdr.populatedChunks == 3);
    CHECK(hdr.allocatedBytes == 3 * 4096);
    CHECK(hdr.deadSpaceBytes == 4 * 4096); // sectors 2, 3, 5, 8

    auto scan = scanRegion(mca, 0, 0, false, 8, dec, [&](std::int32_t cx, std::int32_t cz, std::vector<std::uint8_t>& raw) {
        if (cx == 1 && cz == 0) {
            raw = lz4Raw;
            return true;
        }
        return false;
    });
    CHECK(scan.chunks.size() == 3);
    CHECK(scan.chunks[0].compScheme == 4 && scan.chunks[0].inhabitedTime == 12345 && (scan.chunks[0].flags & kFlagFullStatus));
    CHECK(scan.chunks[1].compScheme == 4 && (scan.chunks[1].flags & kFlagExternalMcc) && scan.chunks[1].inhabitedTime == 99999);
    CHECK(scan.chunks[2].compScheme == 127 && (scan.chunks[2].flags & kFlagCustomCompression));

    // Compact with deleteMask deleting slot 1 (external .mcc) and keeping slot 0 & slot 2 (custom!)
    std::array<std::uint32_t, 32> delMask{};
    delMask[0] = (1u << 1);
    auto cmp = compactRegion(mca, 0, 0, delMask);
    CHECK(!cmp.deleteWholeFile);
    CHECK(cmp.keptChunks == 2 && cmp.deletedChunks == 1);
    CHECK(cmp.bytesBefore == 9 * 4096 && cmp.bytesAfter == 4 * 4096); // 2 header + 2 chunk sectors
    CHECK(cmp.mccToDelete.size() == 1 && cmp.mccToDelete[0].first == 1 && cmp.mccToDelete[0].second == 0);

    // Verify compacted output re-scans identically and preserves timestamps & custom scheme bytes verbatim
    auto rescan = scanRegion(cmp.outputBytes, 0, 0, false, 0, dec);
    CHECK(rescan.header.deadSpaceBytes == 0);
    CHECK(rescan.chunks.size() == 2);
    CHECK(rescan.chunks[0].timestamp == 1700000001u && rescan.chunks[0].inhabitedTime == 12345);
    CHECK(rescan.chunks[1].timestamp == 1700000003u && (rescan.chunks[1].flags & kFlagCustomCompression));

    // Delete all remaining chunks -> deleteWholeFile must be true
    delMask[0] = 0x7u;
    auto cmpAll = compactRegion(mca, 0, 0, delMask);
    CHECK(cmpAll.deleteWholeFile && cmpAll.outputBytes.empty() && cmpAll.keptChunks == 0);

    std::cout << "[PASS] LZ4Block + external .mcc + custom scheme 127 + raw-sector compactor\n";
}

void testRealSavesIfPresent() {
    fs::path base = "/mnt/data/games/minecraft-saves";
    if (!fs::exists(base)) {
        std::cout << "[SKIP] Real saves not present at " << base << "\n";
        return;
    }

    Decompressor dec;

    // 1. BlockParty4 (26.3 Paper: modern spawn.pos compound)
    {
        fs::path bp = base / "BlockParty4/BlockParty4";
        auto lvlRaw = readAll(bp / "level.dat");
        std::vector<std::uint8_t> nbt;
        CHECK(dec.decompressGzipOrRaw(lvlRaw, nbt).status == DecompressStatus::Ok);
        WorldMeta wm;
        CHECK(parseLevelDatNbt(nbt, wm));
        CHECK(wm.dataVersion == 5023 && wm.versionName == "26.3");
        CHECK(wm.hasSpawn && wm.spawnX == 427 && wm.spawnZ == -409);

        auto mca = readAll(bp / "dimensions/minecraft/overworld/region/r.0.0.mca");
        auto scan = scanRegion(mca, 0, 0, false, 8, dec);
        CHECK(scan.header.populatedChunks > 0 && scan.corruptChunks == 0);
        CHECK(scan.tileSize == 256 && scan.tileRgba.size() == 256 * 256 * 4);
        std::size_t nonZeroPx = 0;
        for (std::size_t i = 3; i < scan.tileRgba.size(); i += 4) {
            if (scan.tileRgba[i] != 0) nonZeroPx++;
        }
        CHECK(nonZeroPx > 10000);
        std::cout << "[PASS] BlockParty4 level.dat + r.0.0.mca (" << scan.chunks.size()
                  << " chunks, " << nonZeroPx << " rendered px)\n";
    }

    // 2. Pyralis (1.20.1 Fabric: legacy SpawnX/Y/Z + huge dead-space compaction)
    {
        fs::path py = base / "Pyralis/Pyralis";
        auto lvlRaw = readAll(py / "level.dat");
        std::vector<std::uint8_t> nbt;
        CHECK(dec.decompressGzipOrRaw(lvlRaw, nbt).status == DecompressStatus::Ok);
        WorldMeta wm;
        CHECK(parseLevelDatNbt(nbt, wm));
        CHECK(wm.dataVersion == 3465 && wm.hasSpawn && wm.spawnX == -240 && wm.spawnZ == 864);
        CHECK(wm.modpackName.find("Prominence") != std::string::npos);

        fs::path bestPy;
        std::uint64_t bestSz = 0;
        for (auto& e : fs::directory_iterator(py / "region")) {
            if (e.is_regular_file() && e.path().extension() == ".mca" && e.file_size() > bestSz) {
                bestSz = e.file_size(); bestPy = e.path();
            }
        }
        CHECK(bestSz > 8192);
        auto mca = readAll(bestPy);
        std::array<std::uint32_t, 32> noDelete{};
        auto cmp = compactRegion(mca, 0, 0, noDelete);
        CHECK(cmp.keptChunks > 0 && cmp.deletedChunks == 0);
        CHECK(cmp.bytesAfter < cmp.bytesBefore);
        auto before = scanRegion(mca, 0, 0, false, 0, dec);
        auto after = scanRegion(cmp.outputBytes, 0, 0, false, 0, dec);
        CHECK(before.chunks.size() == after.chunks.size());
        CHECK(after.header.deadSpaceBytes == 0);
        std::cout << "[PASS] Pyralis level.dat + lossless compact r.0.0.mca ("
                  << cmp.bytesBefore << " -> " << cmp.bytesAfter << " B, " << cmp.keptChunks << " chunks preserved)\n";
    }

    // 3. Eternia (1.20.1 Forge: 8 MiB level.dat!)
    {
        fs::path et = base / "Eternia/Eternia";
        auto lvlRaw = readAll(et / "level.dat");
        std::vector<std::uint8_t> nbt;
        CHECK(dec.decompressGzipOrRaw(lvlRaw, nbt).status == DecompressStatus::Ok);
        CHECK(nbt.size() > 5 * 1024 * 1024);
        WorldMeta wm;
        CHECK(parseLevelDatNbt(nbt, wm));
        CHECK(wm.dataVersion == 3465);
        std::cout << "[PASS] Eternia 8 MiB level.dat (" << nbt.size() << " B raw, " << wm.dimensions.size() << " dims)\n";
    }

    // 4. Block Dynasty (multi-version 1.15.2..26.3 mixed chunks)
    {
        fs::path bd = base / "BlockDynasty/Block Dynasty";
        auto mca = readAll(bd / "dimensions/minecraft/overworld/region/r.0.0.mca");
        auto scan = scanRegion(mca, 0, 0, false, 8, dec);
        CHECK(scan.chunks.size() > 500);
        std::cout << "[PASS] Block Dynasty r.0.0.mca (" << scan.chunks.size()
                  << " chunks, DataVersion " << scan.minDataVersion << ".." << scan.maxDataVersion << ")\n";
    }

    // 5. IBServer1 (1.21.10 Paper: entities/ + poi/ + playerdata/)
    {
        fs::path ib = base / "IBServer1/Indifferent_Broccoli_Minecraft_Server";
        auto entMca = readAll(ib / "entities/r.0.0.mca");
        auto entScan = scanAuxRegion(entMca, 0, 0, false, dec);
        CHECK(!entScan.chunks.empty());
        auto poiMca = readAll(ib / "poi/r.0.0.mca");
        auto poiScan = scanAuxRegion(poiMca, 0, 0, true, dec);
        CHECK(!poiScan.chunks.empty());
        std::cout << "[PASS] IBServer1 aux scans (entities=" << entScan.chunks.size()
                  << " chunks, poi=" << poiScan.chunks.size() << " chunks)\n";
    }
}

void testPlannerFailClosedAndSafetyGuards() {
    // 1. Dimension normalization
    CHECK(normalizeDimensionId("0") == "minecraft:overworld");
    CHECK(normalizeDimensionId("overworld") == "minecraft:overworld");
    CHECK(normalizeDimensionId("-1") == "minecraft:the_nether");
    CHECK(normalizeDimensionId("the_nether") == "minecraft:the_nether");
    CHECK(normalizeDimensionId("1") == "minecraft:the_end");
    CHECK(normalizeDimensionId("minecraft:the_end") == "minecraft:the_end");

    // 2. Fail-closed planner: unparsed, corrupt, custom, aux-unreadable chunks MUST NOT be deleted
    RegionHeaderStats hdr;
    hdr.regionX = 0; hdr.regionZ = 0;
    hdr.fileSize = 8192 + 6 * 4096;
    hdr.populatedChunks = 5;

    std::vector<ChunkMeta> chunks(5);
    // chunk 0: normal cold full chunk (inhabitedTime=0) -> SHOULD be deleted in Tier 3
    chunks[0].chunkX = 0; chunks[0].chunkZ = 0; chunks[0].flags = kFlagFullStatus; chunks[0].sectorCount = 1;
    // chunk 1: unparsed external .mcc (inhabitedTime=0) -> MUST be protected!
    chunks[1].chunkX = 1; chunks[1].chunkZ = 0; chunks[1].flags = kFlagExternalMcc | kFlagUnparsed; chunks[1].sectorCount = 1;
    // chunk 2: custom scheme 127 (inhabitedTime=0) -> MUST be protected!
    chunks[2].chunkX = 2; chunks[2].chunkZ = 0; chunks[2].flags = kFlagCustomCompression | kFlagUnparsed; chunks[2].sectorCount = 1;
    // chunk 3: corrupt chunk -> MUST be protected!
    chunks[3].chunkX = 3; chunks[3].chunkZ = 0; chunks[3].flags = kFlagCorrupt | kFlagUnparsed; chunks[3].sectorCount = 1;
    // chunk 4: cold full chunk with aux unreadable in entities/ -> MUST be protected!
    chunks[4].chunkX = 4; chunks[4].chunkZ = 0; chunks[4].flags = kFlagFullStatus; chunks[4].sectorCount = 1;

    std::array<std::uint16_t, 1024> aux{};
    aux[4] = kFlagAuxUnreadable;
    std::array<std::uint32_t, 32> extProt{};
    PlanPolicy pol;
    pol.tier = PlanTier::Tier3Custom;
    pol.useInhabited = true;
    pol.maxInhabitedTicks = 1200;

    auto plan = evaluateRegionPlan(hdr, chunks, aux, extProt, {}, pol);
    CHECK(plan.deleteCount == 1);
    CHECK((plan.deleteMask[0] & (1u << 0)) != 0);
    CHECK((plan.deleteMask[0] & (1u << 1)) == 0);
    CHECK((plan.deleteMask[0] & (1u << 2)) == 0);
    CHECK((plan.deleteMask[0] & (1u << 3)) == 0);
    CHECK((plan.deleteMask[0] & (1u << 4)) == 0);
    CHECK((plan.unparsedMask[0] & 0x1Eu) == 0x1Eu);

    // 3. 255-sector corrupt storedLen clamp: MUST NOT overflow outputBytes!
    std::vector<std::uint8_t> hostileMca(300 * 4096, 0u);
    writeU32BE(hostileMca.data(), (2u << 8) | 1u); // claims 1 sector at offset 2
    writeU32BE(hostileMca.data() + 2 * 4096, 260u * 4096u); // corrupt storedLen > 255 sectors!
    hostileMca[2 * 4096 + 4] = 2u;
    std::array<std::uint32_t, 32> noDel{};
    auto cmp = compactRegion(hostileMca, 0, 0, noDel);
    CHECK(!cmp.deleteWholeFile && cmp.keptChunks == 1);
    CHECK(cmp.outputBytes.size() == 3 * 4096); // 2 header + 1 clamped sector, zero overflow!

    // 4. Real Mojang 1.21.11 LZ4 server fixture if present in /tmp/mc-lz4-gen
    if (fs::exists("/tmp/mc-lz4-gen/world/region/r.-1.-1.mca")) {
        Decompressor dec;
        auto mca = readAll("/tmp/mc-lz4-gen/world/region/r.-1.-1.mca");
        auto sc = scanRegion(mca, -1, -1, false, 8, dec);
        CHECK(sc.header.populatedChunks > 0 && sc.corruptChunks == 0 && sc.unparsedChunks == 0);
        std::cout << "[PASS] Real Mojang 1.21.11 LZ4 r.-1.-1.mca (" << sc.chunks.size() << " chunks, 0 corrupt)\n";
    }

    std::cout << "[PASS] planner fail-closed + 255-sector clamp + dimension normalization\n";
}

} // namespace

int main() {
    testRegionFilename();
    testLz4BlockAndExternalMccAndCompact();
    testPlannerFailClosedAndSafetyGuards();
    testRealSavesIfPresent();
    std::cout << "ALL MCCLEANER-CORE TESTS PASSED!\n";
    return 0;
}
