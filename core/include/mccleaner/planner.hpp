#pragma once

#include "mccleaner/types.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace mccleaner {

enum class PlanTier : std::uint8_t {
    Tier1Compact = 0,
    Tier2Proto = 1,
    Tier3Custom = 2,
};

struct ChunkRect {
    std::int32_t cx0 = 0;
    std::int32_t cz0 = 0;
    std::int32_t cx1 = 0;
    std::int32_t cz1 = 0;

    bool contains(std::int32_t cx, std::int32_t cz) const {
        return cx >= cx0 && cx <= cx1 && cz >= cz0 && cz <= cz1;
    }
};

struct PlanPolicy {
    PlanTier tier = PlanTier::Tier1Compact;
    bool protectPoi = true;
    bool protectBe = true;
    bool allowLootTableOnly = false;
    bool protectEntities = true;
    bool useInhabited = true;
    std::int64_t maxInhabitedTicks = 1200; // 60 seconds
    bool invertBoxes = false;
    bool purgeStubs = true;
    bool compactDeadSpace = true;
};

enum class RegionActionKind : std::uint8_t {
    None = 0,
    DeleteStub = 1,
    DeleteWhole = 2,
    Compact = 3,
};

struct RegionPlanOutput {
    RegionActionKind action = RegionActionKind::None;
    std::uint32_t deleteCount = 0;
    std::uint64_t estChunkReclaim = 0;
    std::uint64_t estDeadReclaim = 0;
    std::array<std::uint32_t, 32> deleteMask{};
    std::array<std::uint32_t, 32> protectedMask{};
    std::array<std::uint32_t, 32> protoMask{};
    std::array<std::uint32_t, 32> unparsedMask{};
};

// Single source of truth for chunk selection and fail-closed safety protections.
// `externalProtectedMask`: 1024-bit mask for spawn/player/ticket/keep-box protected slots in this region.
// `auxFlags`: optional 1024-entry array of merged entities/ + poi/ flags per slot (may be empty).
RegionPlanOutput evaluateRegionPlan(const RegionHeaderStats& header,
                                    std::span<const ChunkMeta> chunks,
                                    std::span<const std::uint16_t> auxFlags,
                                    const std::array<std::uint32_t, 32>& externalProtectedMask,
                                    std::span<const ChunkRect> deleteBoxes,
                                    const PlanPolicy& policy);

} // namespace mccleaner
