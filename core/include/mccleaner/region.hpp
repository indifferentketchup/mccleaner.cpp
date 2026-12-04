#pragma once

#include "mccleaner/compress.hpp"
#include "mccleaner/types.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <span>

namespace mccleaner {

using ExternalMccLoader = std::function<bool(std::int32_t chunkX,
                                             std::int32_t chunkZ,
                                             std::vector<std::uint8_t>& outRaw)>;

// Fast Pass 1: inspects only the first 8,192 bytes (header + timestamps) of an `.mca` file
// alongside its reported total `fileSize`.
RegionHeaderStats inspectRegionHeader(std::span<const std::uint8_t> headerBytes,
                                      std::uint64_t fileSize,
                                      std::int32_t regionX,
                                      std::int32_t regionZ);

// Full Pass 2: scans every populated chunk in a `region/r.X.Z.mca` buffer, decompressing &
// extracting structural NBT metadata and optionally rendering a `pxPerChunk * 32` RGBA MapColor tile.
RegionScanResult scanRegion(std::span<const std::uint8_t> mcaBytes,
                            std::int32_t regionX,
                            std::int32_t regionZ,
                            bool isNether,
                            std::uint32_t pxPerChunk,
                            Decompressor& decompressor,
                            const ExternalMccLoader& mccLoader = nullptr);

// Scans an `entities/r.X.Z.mca` or `poi/r.X.Z.mca` buffer for protection flags.
AuxRegionScanResult scanAuxRegion(std::span<const std::uint8_t> mcaBytes,
                                  std::int32_t regionX,
                                  std::int32_t regionZ,
                                  bool isPoi,
                                  Decompressor& decompressor,
                                  const ExternalMccLoader& mccLoader = nullptr);

// Raw-sector copy compactor & chunk deleter.
// `deleteMask` has 1024 bits (bit `lz*32 + lx` == 1 means delete that chunk).
// Never re-serializes NBT; preserves Starlight tags, DUMMY BEs, unknown tags, mixed compression,
// and original timestamps. Drops unallocated dead-space sectors and orphan sectors outside the table.
CompactResult compactRegion(std::span<const std::uint8_t> mcaBytes,
                            std::int32_t regionX,
                            std::int32_t regionZ,
                            const std::array<std::uint32_t, 32>& deleteMask,
                            bool dropTruncated = false);

// Helper to parse `r.<x>.<z>.mca` strictly (rejecting `r.0.0 (1).mca` duplicates).
bool parseRegionFilename(std::string_view filename, std::int32_t& outRx, std::int32_t& outRz);

} // namespace mccleaner
