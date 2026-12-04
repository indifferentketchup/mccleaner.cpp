#include "mccleaner/planner.hpp"

#include <algorithm>
#include <cctype>

namespace mccleaner {

std::string normalizeDimensionId(std::string_view raw) {
    if (raw.empty()) {
        return "minecraft:overworld";
    }
    std::string lower;
    lower.reserve(raw.size());
    for (unsigned char ch : raw) {
        lower.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (lower == "0" || lower == "overworld" || lower == "minecraft:overworld") {
        return "minecraft:overworld";
    }
    if (lower == "-1" || lower == "the_nether" || lower == "nether" || lower == "minecraft:the_nether") {
        return "minecraft:the_nether";
    }
    if (lower == "1" || lower == "the_end" || lower == "end" || lower == "minecraft:the_end") {
        return "minecraft:the_end";
    }
    if (lower.find(':') == std::string::npos) {
        return "minecraft:" + lower;
    }
    return lower;
}

RegionPlanOutput evaluateRegionPlan(const RegionHeaderStats& header,
                                    std::span<const ChunkMeta> chunks,
                                    std::span<const std::uint16_t> auxFlags,
                                    const std::array<std::uint32_t, 32>& externalProtectedMask,
                                    std::span<const ChunkRect> deleteBoxes,
                                    const PlanPolicy& policy) {
    RegionPlanOutput out;

    if (header.isStub) {
        if (policy.purgeStubs) {
            out.action = RegionActionKind::DeleteStub;
            out.estDeadReclaim = header.fileSize;
        }
        return out;
    }

    const bool hasDeleteBoxes = !deleteBoxes.empty();
    std::uint64_t delBytes = 0;

    for (const auto& ch : chunks) {
        int lx = ((ch.chunkX % 32) + 32) % 32;
        int lz = ((ch.chunkZ % 32) + 32) % 32;
        std::uint32_t slot = static_cast<std::uint32_t>((lz << 5) | lx);
        std::uint32_t wIdx = slot >> 5;
        std::uint32_t bit = 1u << (slot & 31u);

        std::uint16_t aux = (auxFlags.size() == 1024u) ? auxFlags[slot] : 0u;
        std::uint16_t fl = static_cast<std::uint16_t>(ch.flags | aux);

        if (fl & kFlagProtochunk) {
            out.protoMask[wIdx] |= bit;
        }

        // Fail-closed: any unparsed, corrupt, custom-compressed, or aux-unreadable chunk
        // is ALWAYS protected from automated deletion (never treated as inhabitedTime=0).
        const bool isUnparsedOrUnsafe =
            (fl & (kFlagUnparsed | kFlagCorrupt | kFlagCustomCompression | kFlagAuxUnreadable)) != 0;
        if (isUnparsedOrUnsafe) {
            out.unparsedMask[wIdx] |= bit;
        }

        bool isProtected = ((externalProtectedMask[wIdx] & bit) != 0) || isUnparsedOrUnsafe;
        if (!isProtected && policy.protectPoi && (fl & kFlagHasPoi)) {
            isProtected = true;
        }
        if (!isProtected && policy.protectBe && (fl & kFlagHasBlockEntity)) {
            bool lootOnly = (fl & kFlagLootTableOnlyBe) != 0 && (fl & kFlagHasRealBlockEntity) == 0;
            if (!(policy.allowLootTableOnly && lootOnly)) {
                isProtected = true;
            }
        }
        if (!isProtected && policy.protectEntities && (fl & kFlagHasValuableEntity)) {
            isProtected = true;
        }
        if (isProtected) {
            out.protectedMask[wIdx] |= bit;
        }

        bool wantDelete = false;
        if (policy.tier == PlanTier::Tier1Compact) {
            wantDelete = false;
        } else if (policy.tier == PlanTier::Tier2Proto) {
            wantDelete = (fl & kFlagProtochunk) != 0 &&
                         (fl & kFlagHasBlockEntity) == 0 &&
                         (fl & kFlagHasEntities) == 0 &&
                         (fl & kFlagHasPoi) == 0;
        } else {
            bool inBox = false;
            if (hasDeleteBoxes) {
                for (const auto& db : deleteBoxes) {
                    if (db.contains(ch.chunkX, ch.chunkZ)) {
                        inBox = true;
                        break;
                    }
                }
                if (policy.invertBoxes) {
                    inBox = !inBox;
                }
            }
            bool timeMatch = policy.useInhabited && (ch.inhabitedTime <= policy.maxInhabitedTicks);
            if (hasDeleteBoxes && policy.useInhabited) {
                wantDelete = inBox && timeMatch;
            } else if (hasDeleteBoxes) {
                wantDelete = inBox;
            } else if (policy.useInhabited) {
                wantDelete = timeMatch;
            }
        }

        if (wantDelete && !isProtected) {
            out.deleteMask[wIdx] |= bit;
            out.deleteCount++;
            delBytes += static_cast<std::uint64_t>(ch.sectorCount) * 4096u;
        }
    }

    const bool deleteWhole = (out.deleteCount >= header.populatedChunks && header.populatedChunks > 0);
    const bool compactDead = policy.compactDeadSpace && header.deadSpaceBytes >= 4096u;

    if (deleteWhole) {
        out.action = RegionActionKind::DeleteWhole;
        out.estChunkReclaim = header.fileSize;
    } else if (out.deleteCount > 0 || compactDead) {
        out.action = RegionActionKind::Compact;
        out.estChunkReclaim = delBytes;
        if (compactDead) {
            out.estDeadReclaim = header.deadSpaceBytes;
        }
    }
    return out;
}

} // namespace mccleaner
