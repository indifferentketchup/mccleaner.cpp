#pragma once

#include "mccleaner/types.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace mccleaner {

struct ChunkRenderTarget {
    std::uint8_t* rgba = nullptr; // full region tile RGBA buffer
    std::uint32_t tileSize = 0;   // pxPerChunk * 32
    std::uint32_t pxPerChunk = 8; // 4, 8, or 16
    std::uint32_t localX = 0;     // 0..31
    std::uint32_t localZ = 0;     // 0..31
    bool isNether = false;
};

// Parses a single decompressed region chunk NBT payload into `meta`,
// and optionally paints its pixels into `render` (when render != nullptr).
bool parseRegionChunkNbt(std::span<const std::uint8_t> nbt,
                         ChunkMeta& meta,
                         const ChunkRenderTarget* render = nullptr);

// Parses a decompressed `entities/` chunk NBT payload.
bool parseEntityChunkNbt(std::span<const std::uint8_t> nbt, AuxChunkFlags& out);

// Parses a decompressed `poi/` chunk NBT payload.
bool parsePoiChunkNbt(std::span<const std::uint8_t> nbt, AuxChunkFlags& out);

// Parses a decompressed `level.dat` NBT payload.
bool parseLevelDatNbt(std::span<const std::uint8_t> nbt, WorldMeta& out);

// Parses a decompressed player `.dat` NBT payload.
bool parsePlayerDatNbt(std::span<const std::uint8_t> nbt, PlayerPos& out);

// Parses a decompressed `data/chunks.dat` or `data/minecraft/chunk_tickets.dat` NBT payload.
bool parseTicketsDatNbt(std::span<const std::uint8_t> nbt, std::vector<TicketChunk>& out);

} // namespace mccleaner
