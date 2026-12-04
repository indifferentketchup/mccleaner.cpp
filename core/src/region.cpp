#include "mccleaner/region.hpp"

#include "mccleaner/nbt.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace mccleaner {

namespace {

constexpr std::uint64_t kSectorBytes = 4096u;
constexpr std::uint64_t kHeaderBytes = 8192u;

std::uint32_t readU32BE(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void writeU32BE(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

bool parseSignedInt(std::string_view sv, std::int32_t& out) {
    if (sv.empty()) return false;
    auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return res.ec == std::errc{} && res.ptr == sv.data() + sv.size();
}

} // namespace

bool parseRegionFilename(std::string_view filename, std::int32_t& outRx, std::int32_t& outRz) {
    if (filename.size() < 8 || filename.substr(0, 2) != "r." || filename.substr(filename.size() - 4) != ".mca") {
        return false;
    }
    std::string_view middle = filename.substr(2, filename.size() - 6);
    std::size_t dot = middle.find('.');
    if (dot == std::string_view::npos || middle.find('.', dot + 1) != std::string_view::npos) {
        return false;
    }
    return parseSignedInt(middle.substr(0, dot), outRx) && parseSignedInt(middle.substr(dot + 1), outRz);
}

RegionHeaderStats inspectRegionHeader(std::span<const std::uint8_t> headerBytes,
                                      std::uint64_t fileSize,
                                      std::int32_t regionX,
                                      std::int32_t regionZ) {
    RegionHeaderStats stats;
    stats.regionX = regionX;
    stats.regionZ = regionZ;
    stats.fileSize = fileSize;

    if (fileSize < kHeaderBytes || headerBytes.size() < kHeaderBytes) {
        stats.isStub = true;
        stats.unaligned = (fileSize % kSectorBytes) != 0;
        stats.deadSpaceBytes = fileSize;
        return stats;
    }

    stats.unaligned = (fileSize % kSectorBytes) != 0;
    std::uint64_t totalSectors = (fileSize + kSectorBytes - 1u) / kSectorBytes;
    std::uint64_t usedSectorCount = 0;

    // Track claimed sectors to avoid double-counting if a corrupted header has overlapping offsets.
    std::vector<std::uint8_t> claimed;
    if (totalSectors <= 262144u) { // up to 1 GiB single .mca sanity guard
        claimed.assign(static_cast<std::size_t>(totalSectors), 0u);
    }

    for (std::uint32_t slot = 0; slot < 1024u; ++slot) {
        std::uint32_t entry = readU32BE(headerBytes.data() + slot * 4u);
        std::uint32_t offset = entry >> 8;
        std::uint32_t count = entry & 0xFFu;
        if (offset == 0 || count == 0) {
            continue;
        }
        stats.populatedChunks++;
        stats.presentMask[slot >> 5] |= (1u << (slot & 31u));

        std::uint32_t ts = readU32BE(headerBytes.data() + 4096u + slot * 4u);
        if (ts > 0) {
            if (stats.minTimestamp == 0 || ts < stats.minTimestamp) stats.minTimestamp = ts;
            if (ts > stats.maxTimestamp) stats.maxTimestamp = ts;
        }

        std::uint64_t byteStart = static_cast<std::uint64_t>(offset) * kSectorBytes;
        std::uint64_t byteEnd = byteStart + static_cast<std::uint64_t>(count) * kSectorBytes;
        if (offset < 2u || byteStart >= fileSize || byteEnd > fileSize) {
            stats.truncatedChunks++;
        }

        if (!claimed.empty() && offset >= 2u && offset < totalSectors) {
            std::uint64_t endSec = std::min<std::uint64_t>(static_cast<std::uint64_t>(offset) + count, totalSectors);
            for (std::uint64_t s = offset; s < endSec; ++s) {
                if (!claimed[static_cast<std::size_t>(s)]) {
                    claimed[static_cast<std::size_t>(s)] = 1u;
                    usedSectorCount++;
                }
            }
        } else if (offset >= 2u && byteStart < fileSize) {
            usedSectorCount += count;
        }
    }

    stats.allocatedBytes = usedSectorCount * kSectorBytes;
    if (stats.populatedChunks == 0) {
        stats.isStub = true;
        stats.deadSpaceBytes = fileSize;
    } else if (fileSize > kHeaderBytes + stats.allocatedBytes) {
        stats.deadSpaceBytes = fileSize - kHeaderBytes - stats.allocatedBytes;
    } else {
        stats.deadSpaceBytes = 0;
    }
    return stats;
}

RegionScanResult scanRegion(std::span<const std::uint8_t> mcaBytes,
                            std::int32_t regionX,
                            std::int32_t regionZ,
                            bool isNether,
                            std::uint32_t pxPerChunk,
                            Decompressor& decompressor,
                            const ExternalMccLoader& mccLoader) {
    RegionScanResult result;
    result.header = inspectRegionHeader(mcaBytes, mcaBytes.size(), regionX, regionZ);
    if (result.header.populatedChunks == 0 || mcaBytes.size() < kHeaderBytes) {
        return result;
    }

    result.chunks.reserve(result.header.populatedChunks);
    if (pxPerChunk == 4u || pxPerChunk == 8u || pxPerChunk == 16u) {
        result.tileSize = pxPerChunk * 32u;
        result.tileRgba.assign(static_cast<std::size_t>(result.tileSize) * result.tileSize * 4u, 0u);
    }

    std::vector<std::uint8_t> decompBuf;
    std::vector<std::uint8_t> mccRaw;

    for (std::uint32_t slot = 0; slot < 1024u; ++slot) {
        std::uint32_t entry = readU32BE(mcaBytes.data() + slot * 4u);
        std::uint32_t offset = entry >> 8;
        std::uint32_t sectors = entry & 0xFFu;
        if (offset == 0 || sectors == 0) {
            continue;
        }

        std::uint32_t lx = slot & 31u;
        std::uint32_t lz = slot >> 5;

        ChunkMeta meta;
        meta.chunkX = regionX * 32 + static_cast<std::int32_t>(lx);
        meta.chunkZ = regionZ * 32 + static_cast<std::int32_t>(lz);
        meta.timestamp = readU32BE(mcaBytes.data() + 4096u + slot * 4u);
        meta.sectorCount = static_cast<std::uint16_t>(sectors);

        std::uint64_t pos = static_cast<std::uint64_t>(offset) * kSectorBytes;
        std::uint64_t allocEnd = pos + static_cast<std::uint64_t>(sectors) * kSectorBytes;

        if (offset < 2u || pos + 5u > mcaBytes.size()) {
            meta.flags |= kFlagCorrupt | kFlagTruncated | kFlagUnparsed;
            result.corruptChunks++;
            result.unparsedChunks++;
            result.chunks.push_back(meta);
            continue;
        }

        std::uint32_t storedLen = readU32BE(mcaBytes.data() + pos);
        std::uint8_t rawScheme = mcaBytes[pos + 4u];
        bool isExternal = (rawScheme & 0x80u) != 0;
        std::uint8_t scheme = rawScheme & 0x7Fu;
        meta.compScheme = scheme;
        meta.payloadBytes = isExternal ? 5u : (storedLen + 4u);

        if (allocEnd > mcaBytes.size()) {
            meta.flags |= kFlagTruncated;
        }
        if (isExternal) {
            meta.flags |= kFlagExternalMcc;
            result.externalMccChunks++;
        }

        std::span<const std::uint8_t> compPayload;
        if (isExternal) {
            if (mccLoader && mccLoader(meta.chunkX, meta.chunkZ, mccRaw)) {
                compPayload = mccRaw;
                meta.payloadBytes = static_cast<std::uint32_t>(mccRaw.size());
            } else {
                // Fail-closed: external .mcc file not supplied/readable -> mark unparsed so planner protects it.
                meta.flags |= kFlagUnparsed;
                result.unparsedChunks++;
                result.chunks.push_back(meta);
                continue;
            }
        } else {
            if (storedLen < 1u || pos + 4u + storedLen > mcaBytes.size()) {
                meta.flags |= kFlagCorrupt | kFlagTruncated | kFlagUnparsed;
                result.corruptChunks++;
                result.unparsedChunks++;
                result.chunks.push_back(meta);
                continue;
            }
            compPayload = mcaBytes.subspan(static_cast<std::size_t>(pos + 5u), storedLen - 1u);
        }

        result.payloadBytesTotal += meta.payloadBytes;
        std::uint64_t allocBytes = static_cast<std::uint64_t>(sectors) * kSectorBytes;
        if (!isExternal && allocBytes > meta.payloadBytes) {
            result.intraSectorSlackBytes += (allocBytes - meta.payloadBytes);
        }

        DecompressResult dr = decompressor.decompressChunk(scheme, compPayload, decompBuf);
        if (dr.status == DecompressStatus::CustomScheme) {
            meta.flags |= kFlagCustomCompression | kFlagUnparsed;
            result.unparsedChunks++;
            result.chunks.push_back(meta);
            continue;
        }
        if (dr.status != DecompressStatus::Ok) {
            meta.flags |= kFlagCorrupt | kFlagUnparsed;
            result.corruptChunks++;
            result.unparsedChunks++;
            result.chunks.push_back(meta);
            continue;
        }

        ChunkRenderTarget target;
        const ChunkRenderTarget* targetPtr = nullptr;
        if (result.tileSize > 0) {
            target.rgba = result.tileRgba.data();
            target.tileSize = result.tileSize;
            target.pxPerChunk = pxPerChunk;
            target.localX = lx;
            target.localZ = lz;
            target.isNether = isNether;
            targetPtr = &target;
        }

        if (!parseRegionChunkNbt(decompBuf, meta, targetPtr)) {
            meta.flags |= kFlagCorrupt | kFlagUnparsed;
            result.corruptChunks++;
            result.unparsedChunks++;
        } else {
            if (meta.flags & kFlagFullStatus) result.fullChunks++;
            else if (meta.flags & kFlagProtochunk) result.protoChunks++;

            if (meta.dataVersion > 0) {
                if (result.minDataVersion == 0 || meta.dataVersion < result.minDataVersion) {
                    result.minDataVersion = meta.dataVersion;
                }
                if (meta.dataVersion > result.maxDataVersion) {
                    result.maxDataVersion = meta.dataVersion;
                }
            }
        }

        result.chunks.push_back(meta);
    }

    return result;
}

AuxRegionScanResult scanAuxRegion(std::span<const std::uint8_t> mcaBytes,
                                  std::int32_t regionX,
                                  std::int32_t regionZ,
                                  bool isPoi,
                                  Decompressor& decompressor,
                                  const ExternalMccLoader& mccLoader) {
    AuxRegionScanResult out;
    out.regionX = regionX;
    out.regionZ = regionZ;
    if (mcaBytes.size() < kHeaderBytes) {
        return out;
    }

    std::vector<std::uint8_t> decompBuf;
    std::vector<std::uint8_t> mccRaw;

    for (std::uint32_t slot = 0; slot < 1024u; ++slot) {
        std::uint32_t entry = readU32BE(mcaBytes.data() + slot * 4u);
        std::uint32_t offset = entry >> 8;
        std::uint32_t sectors = entry & 0xFFu;
        if (offset < 2u || sectors == 0) {
            continue;
        }
        std::uint64_t pos = static_cast<std::uint64_t>(offset) * kSectorBytes;
        auto markAuxUnreadable = [&]() {
            out.parseErrors++;
            AuxChunkFlags cf;
            cf.slot = static_cast<std::uint16_t>(slot);
            cf.flags = kFlagAuxUnreadable;
            out.chunks.push_back(cf);
        };
        if (pos + 5u > mcaBytes.size()) {
            markAuxUnreadable();
            continue;
        }
        std::uint32_t storedLen = readU32BE(mcaBytes.data() + pos);
        std::uint8_t rawScheme = mcaBytes[pos + 4u];
        bool isExternal = (rawScheme & 0x80u) != 0;
        std::uint8_t scheme = rawScheme & 0x7Fu;

        std::span<const std::uint8_t> compPayload;
        if (isExternal) {
            std::int32_t cx = regionX * 32 + static_cast<std::int32_t>(slot & 31u);
            std::int32_t cz = regionZ * 32 + static_cast<std::int32_t>(slot >> 5);
            if (!mccLoader || !mccLoader(cx, cz, mccRaw)) {
                markAuxUnreadable();
                continue;
            }
            compPayload = mccRaw;
        } else {
            if (storedLen < 1u || pos + 4u + storedLen > mcaBytes.size()) {
                markAuxUnreadable();
                continue;
            }
            compPayload = mcaBytes.subspan(static_cast<std::size_t>(pos + 5u), storedLen - 1u);
        }

        DecompressResult dr = decompressor.decompressChunk(scheme, compPayload, decompBuf);
        if (dr.status != DecompressStatus::Ok) {
            markAuxUnreadable();
            continue;
        }

        AuxChunkFlags cf;
        cf.slot = static_cast<std::uint16_t>(slot);
        bool ok = isPoi ? parsePoiChunkNbt(decompBuf, cf) : parseEntityChunkNbt(decompBuf, cf);
        if (!ok) {
            markAuxUnreadable();
        } else if (cf.flags != 0) {
            out.chunks.push_back(cf);
        }
    }
    return out;
}

CompactResult compactRegion(std::span<const std::uint8_t> mcaBytes,
                            std::int32_t regionX,
                            std::int32_t regionZ,
                            const std::array<std::uint32_t, 32>& deleteMask,
                            bool dropTruncated) {
    CompactResult res;
    res.bytesBefore = mcaBytes.size();

    if (mcaBytes.size() < kHeaderBytes) {
        res.deleteWholeFile = true;
        return res;
    }

    struct KeptSlot {
        std::uint32_t slot;
        std::uint64_t srcPos;
        std::size_t copyBytes;
        std::uint32_t newSectors;
        std::uint32_t timestamp;
    };

    std::vector<KeptSlot> kept;
    kept.reserve(1024);
    std::uint64_t totalDataSectors = 0;

    for (std::uint32_t slot = 0; slot < 1024u; ++slot) {
        std::uint32_t entry = readU32BE(mcaBytes.data() + slot * 4u);
        std::uint32_t offset = entry >> 8;
        std::uint32_t sectors = entry & 0xFFu;
        if (offset == 0 || sectors == 0) {
            continue;
        }

        std::uint32_t lx = slot & 31u;
        std::uint32_t lz = slot >> 5;
        std::int32_t cx = regionX * 32 + static_cast<std::int32_t>(lx);
        std::int32_t cz = regionZ * 32 + static_cast<std::int32_t>(lz);

        std::uint64_t pos = static_cast<std::uint64_t>(offset) * kSectorBytes;
        bool isExternal = false;
        if (offset >= 2u && pos + 5u <= mcaBytes.size()) {
            isExternal = (mcaBytes[pos + 4u] & 0x80u) != 0;
        }

        bool wantDelete = ((deleteMask[slot >> 5] >> (slot & 31u)) & 1u) != 0;
        if (wantDelete) {
            res.deletedChunks++;
            if (isExternal) {
                res.mccToDelete.emplace_back(cx, cz);
            }
            continue;
        }

        if (offset < 2u || pos + 5u > mcaBytes.size()) {
            if (dropTruncated) {
                res.deletedChunks++;
            }
            continue;
        }

        std::uint32_t storedLen = readU32BE(mcaBytes.data() + pos);
        std::uint64_t neededBytes = static_cast<std::uint64_t>(storedLen) + 4u;
        std::uint64_t availBytes = mcaBytes.size() - pos;

        if (!isExternal && (storedLen < 1u || neededBytes > availBytes)) {
            if (dropTruncated) {
                res.deletedChunks++;
                continue;
            }
            // Preserve whatever intact bytes remain in the sector span when not dropping truncated.
            neededBytes = std::min<std::uint64_t>(static_cast<std::uint64_t>(sectors) * kSectorBytes, availBytes);
        }

        // Exact minimum sectors needed to hold 4 + storedLen (for external chunks, 1 sector holds the 5-byte stub).
        // Clamp copyBytes strictly to newSectors * 4096 so a corrupt storedLen (>255 sectors) can NEVER overflow outputBytes.
        std::uint64_t exactPayload = isExternal ? 5u : neededBytes;
        std::uint64_t maxSlotBytes = static_cast<std::uint64_t>(std::min<std::uint32_t>(sectors, 255u)) * kSectorBytes;
        if (exactPayload > 255u * kSectorBytes) {
            exactPayload = std::min<std::uint64_t>(maxSlotBytes, availBytes);
        }
        std::uint32_t newSectors = static_cast<std::uint32_t>((exactPayload + kSectorBytes - 1u) / kSectorBytes);
        if (newSectors == 0) newSectors = 1u;
        if (newSectors > 255u) newSectors = 255u;

        std::uint64_t dstCapBytes = static_cast<std::uint64_t>(newSectors) * kSectorBytes;
        std::size_t copyBytes = static_cast<std::size_t>(
            std::min<std::uint64_t>(std::min<std::uint64_t>(exactPayload, availBytes), dstCapBytes));

        KeptSlot ks;
        ks.slot = slot;
        ks.srcPos = pos;
        ks.copyBytes = copyBytes;
        ks.newSectors = newSectors;
        ks.timestamp = readU32BE(mcaBytes.data() + 4096u + slot * 4u);
        kept.push_back(ks);
        totalDataSectors += newSectors;
    }

    res.keptChunks = static_cast<std::uint32_t>(kept.size());
    if (kept.empty()) {
        res.deleteWholeFile = true;
        res.bytesAfter = 0;
        return res;
    }

    std::uint64_t outSize = kHeaderBytes + totalDataSectors * kSectorBytes;
    bool alignedBefore = (mcaBytes.size() % kSectorBytes) == 0;
    if (res.deletedChunks == 0 && alignedBefore && outSize >= mcaBytes.size()) {
        // Never write a larger file when nothing was deleted and alignment was already valid.
        res.skippedNoSavings = true;
        res.bytesAfter = mcaBytes.size();
        return res;
    }

    res.outputBytes.assign(static_cast<std::size_t>(outSize), 0u);
    res.bytesAfter = outSize;

    std::uint32_t curSector = 2u;
    for (const auto& ks : kept) {
        std::uint32_t locEntry = (curSector << 8) | (ks.newSectors & 0xFFu);
        writeU32BE(res.outputBytes.data() + ks.slot * 4u, locEntry);
        writeU32BE(res.outputBytes.data() + 4096u + ks.slot * 4u, ks.timestamp);
        std::size_t dstOff = static_cast<std::size_t>(curSector) * kSectorBytes;
        if (dstOff + ks.copyBytes <= res.outputBytes.size() && ks.srcPos + ks.copyBytes <= mcaBytes.size()) {
            std::memcpy(res.outputBytes.data() + dstOff,
                        mcaBytes.data() + static_cast<std::size_t>(ks.srcPos),
                        ks.copyBytes);
        }
        curSector += ks.newSectors;
    }

    return res;
}

} // namespace mccleaner
