#include "mapview.hpp"
#include "mccleaner/planner.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr float kRegionBlocks = 512.0f;
constexpr float kChunkBlocks = 16.0f;
constexpr float kMinScale = 0.008f;
constexpr float kMaxScale = 8.0f;

int floorDiv(int a, int b) {
    int q = a / b;
    int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) --q;
    return q;
}

} // namespace

MapView::MapView(SDL_Renderer* renderer) : renderer_(renderer) {}

MapView::~MapView() {
    clearTiles();
}

void MapView::clearTiles() {
    for (auto& [_, t] : tiles_) {
        if (t.tex) SDL_DestroyTexture(t.tex);
    }
    tiles_.clear();
}

void MapView::uploadTile(const RegionKey& key, std::uint32_t tileSize, const std::vector<std::uint8_t>& rgba) {
    if (!renderer_ || tileSize == 0 || rgba.size() < static_cast<std::size_t>(tileSize) * tileSize * 4u) {
        return;
    }
    auto it = tiles_.find(key);
    if (it != tiles_.end() && it->second.tex) {
        SDL_DestroyTexture(it->second.tex);
    }
    SDL_Texture* tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                         static_cast<int>(tileSize), static_cast<int>(tileSize));
    if (!tex) return;
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    SDL_UpdateTexture(tex, nullptr, rgba.data(), static_cast<int>(tileSize * 4u));
    tiles_[key] = {tex, tileSize};
}

void MapView::fit(const DimensionState& dim, ImVec2 size) {
    if (!dim.hasBounds || size.x <= 1.0f || size.y <= 1.0f) return;
    float minX = dim.minRx * kRegionBlocks;
    float maxX = (dim.maxRx + 1) * kRegionBlocks;
    float minZ = dim.minRz * kRegionBlocks;
    float maxZ = (dim.maxRz + 1) * kRegionBlocks;
    float ww = std::max(kRegionBlocks, maxX - minX);
    float wh = std::max(kRegionBlocks, maxZ - minZ);
    scale_ = std::clamp(std::min(size.x / ww, size.y / wh) * 0.9f, kMinScale, kMaxScale);
    originX_ = minX - (size.x / scale_ - ww) * 0.5f;
    originZ_ = minZ - (size.y / scale_ - wh) * 0.5f;
}

void MapView::zoomBy(float factor, ImVec2 size) {
    float cx = size.x * 0.5f;
    float cz = size.y * 0.5f;
    float next = std::clamp(scale_ * factor, kMinScale, kMaxScale);
    originX_ += cx / scale_ - cx / next;
    originZ_ += cz / scale_ - cz / next;
    scale_ = next;
}

void MapView::draw(const WorldState& world,
                   const DimensionState& dim,
                   const CleanPlan& plan,
                   const CleanOptions& opt,
                   MapTool tool,
                   ImVec2 size,
                   const std::function<void(MapTool, ChunkBox)>& onBox,
                   std::string& hoverText) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##mc_map_canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(7, 17, 27, 255));

    auto toScreen = [&](float wx, float wz) -> ImVec2 {
        return ImVec2(pos.x + (wx - originX_) * scale_, pos.y + (wz - originZ_) * scale_);
    };

    ImGuiIO& io = ImGui::GetIO();
    if (hovered) {
        float px = io.MousePos.x - pos.x;
        float pz = io.MousePos.y - pos.y;
        float wx = originX_ + px / scale_;
        float wz = originZ_ + pz / scale_;
        int bx = static_cast<int>(std::floor(wx));
        int bz = static_cast<int>(std::floor(wz));
        int cx = floorDiv(bx, 16);
        int cz = floorDiv(bz, 16);
        int rx = floorDiv(cx, 32);
        int rz = floorDiv(cz, 32);
        char buf[192];
        std::snprintf(buf, sizeof(buf), "Block %d, %d | Chunk %d, %d | r.%d.%d.mca", bx, bz, cx, cz, rx, rz);
        hoverText = buf;

        if (io.MouseWheel != 0.0f) {
            float factor = io.MouseWheel > 0.0f ? 1.25f : 0.8f;
            float next = std::clamp(scale_ * factor, kMinScale, kMaxScale);
            originX_ += px / scale_ - px / next;
            originZ_ += pz / scale_ - pz / next;
            scale_ = next;
        }

        bool panPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                          ImGui::IsMouseClicked(ImGuiMouseButton_Middle) ||
                          (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && (tool == MapTool::Pan || io.KeyShift));
        if (panPressed) {
            dragging_ = true;
            dragMode_ = MapTool::Pan;
            dragStartMouse_ = io.MousePos;
            dragOrigX_ = originX_;
            dragOrigZ_ = originZ_;
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            dragging_ = true;
            dragMode_ = tool;
            dragStartX_ = dragCurX_ = wx;
            dragStartZ_ = dragCurZ_ = wz;
        }
    }

    if (dragging_) {
        if (dragMode_ == MapTool::Pan) {
            originX_ = dragOrigX_ - (io.MousePos.x - dragStartMouse_.x) / scale_;
            originZ_ = dragOrigZ_ - (io.MousePos.y - dragStartMouse_.y) / scale_;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                dragging_ = false;
            }
        } else {
            dragCurX_ = originX_ + (io.MousePos.x - pos.x) / scale_;
            dragCurZ_ = originZ_ + (io.MousePos.y - pos.y) / scale_;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                dragging_ = false;
                if (std::hypot((dragCurX_ - dragStartX_) * scale_, (dragCurZ_ - dragStartZ_) * scale_) >= 4.0f && onBox) {
                    int x0 = static_cast<int>(std::floor(std::min(dragStartX_, dragCurX_)));
                    int x1 = static_cast<int>(std::floor(std::max(dragStartX_, dragCurX_)));
                    int z0 = static_cast<int>(std::floor(std::min(dragStartZ_, dragCurZ_)));
                    int z1 = static_cast<int>(std::floor(std::max(dragStartZ_, dragCurZ_)));
                    onBox(dragMode_, {floorDiv(x0, 16), floorDiv(z0, 16), floorDiv(x1, 16), floorDiv(z1, 16)});
                }
            }
        }
    }

    float viewMinX = originX_;
    float viewMaxX = originX_ + size.x / scale_;
    float viewMinZ = originZ_;
    float viewMaxZ = originZ_ + size.y / scale_;
    float chunkPx = kChunkBlocks * scale_;
    float regionPx = kRegionBlocks * scale_;

    auto fillMask = [&](const std::array<std::uint32_t, 32>& mask, ImVec2 regPos, ImU32 col) {
        float sz = std::max(1.0f, std::ceil(chunkPx));
        for (int wi = 0; wi < 32; ++wi) {
            std::uint32_t w = mask[wi];
            if (!w) continue;
            for (int b = 0; b < 32; ++b) {
                if ((w & (1u << b)) != 0) {
                    int slot = (wi << 5) | b;
                    float x = regPos.x + (slot & 31) * chunkPx;
                    float y = regPos.y + (slot >> 5) * chunkPx;
                    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + sz, y + sz), col);
                }
            }
        }
    };

    for (const auto& [key, rs] : dim.regions) {
        float wx = key.rx * kRegionBlocks;
        float wz = key.rz * kRegionBlocks;
        if (wx + kRegionBlocks < viewMinX || wx > viewMaxX || wz + kRegionBlocks < viewMinZ || wz > viewMaxZ) {
            continue;
        }
        ImVec2 p0 = toScreen(wx, wz);
        ImVec2 p1(p0.x + regionPx, p0.y + regionPx);

        auto tit = tiles_.find(key);
        if (tit != tiles_.end() && tit->second.tex) {
            dl->AddImage(reinterpret_cast<ImTextureID>(tit->second.tex), p0, p1);
        } else if (rs.hasHeader && rs.header.populatedChunks > 0) {
            if (chunkPx < 1.5f) {
                dl->AddRectFilled(p0, ImVec2(std::max(p0.x + 1.0f, p1.x), std::max(p0.y + 1.0f, p1.y)), IM_COL32(94, 255, 13, 64));
            } else {
                fillMask(rs.header.presentMask, p0, IM_COL32(94, 255, 13, 64));
            }
        }

        if (auto pit = plan.protoMasks.find(key); pit != plan.protoMasks.end() && chunkPx >= 1.0f) {
            fillMask(pit->second, p0, IM_COL32(139, 92, 246, 110));
        }
        if (auto dit = plan.doomedMasks.find(key); dit != plan.doomedMasks.end()) {
            fillMask(dit->second, p0, IM_COL32(255, 56, 56, 145));
        }
        if (auto grit = plan.protectedMasks.find(key); grit != plan.protectedMasks.end() && chunkPx >= 3.0f) {
            fillMask(grit->second, p0, IM_COL32(56, 189, 248, 65));
        }
    }

    // Region grid
    if (regionPx >= 24.0f) {
        int r0x = floorDiv(static_cast<int>(std::floor(viewMinX)), 512);
        int r1x = floorDiv(static_cast<int>(std::ceil(viewMaxX)), 512) + 1;
        int r0z = floorDiv(static_cast<int>(std::floor(viewMinZ)), 512);
        int r1z = floorDiv(static_cast<int>(std::ceil(viewMaxZ)), 512) + 1;
        for (int rx = r0x; rx <= r1x; ++rx) {
            float sx = pos.x + (rx * kRegionBlocks - originX_) * scale_;
            dl->AddLine(ImVec2(sx, pos.y), ImVec2(sx, pos.y + size.y), IM_COL32(255, 255, 255, 32));
        }
        for (int rz = r0z; rz <= r1z; ++rz) {
            float sz = pos.y + (rz * kRegionBlocks - originZ_) * scale_;
            dl->AddLine(ImVec2(pos.x, sz), ImVec2(pos.x + size.x, sz), IM_COL32(255, 255, 255, 32));
        }
    }

    auto drawBoxes = [&](const std::vector<ChunkBox>& boxes, ImU32 stroke, ImU32 fill) {
        for (const auto& b : boxes) {
            ImVec2 a = toScreen(b.cx0 * kChunkBlocks, b.cz0 * kChunkBlocks);
            ImVec2 c = toScreen((b.cx1 + 1) * kChunkBlocks, (b.cz1 + 1) * kChunkBlocks);
            dl->AddRectFilled(a, c, fill);
            dl->AddRect(a, c, stroke, 0.0f, 0, 2.0f);
        }
    };
    drawBoxes(opt.deleteBoxes, IM_COL32(255, 56, 56, 255), IM_COL32(255, 56, 56, 32));
    drawBoxes(opt.keepBoxes, IM_COL32(94, 255, 13, 255), IM_COL32(94, 255, 13, 28));

    if (world.meta.hasSpawn && mccleaner::normalizeDimensionId(world.meta.spawnDimension) == dim.id) {
        ImVec2 sp = toScreen(static_cast<float>(world.meta.spawnX), static_cast<float>(world.meta.spawnZ));
        dl->AddCircleFilled(sp, 6.0f, IM_COL32(56, 189, 248, 255));
        dl->AddCircle(sp, 6.0f, IM_COL32(10, 20, 30, 255), 0, 2.0f);
        dl->AddText(ImVec2(sp.x + 9.0f, sp.y - 7.0f), IM_COL32(255, 255, 255, 255), "SPAWN");
    }

    for (const auto& p : world.players) {
        if (mccleaner::normalizeDimensionId(p.dimension) != dim.id) continue;
        ImVec2 pp = toScreen(static_cast<float>(p.x), static_cast<float>(p.z));
        dl->AddCircleFilled(pp, 4.5f, IM_COL32(255, 184, 0, 255));
        dl->AddCircle(pp, 4.5f, IM_COL32(10, 20, 30, 255), 0, 1.5f);
    }

    if (dragging_ && dragMode_ != MapTool::Pan) {
        ImVec2 a = toScreen(std::min(dragStartX_, dragCurX_), std::min(dragStartZ_, dragCurZ_));
        ImVec2 b = toScreen(std::max(dragStartX_, dragCurX_), std::max(dragStartZ_, dragCurZ_));
        ImU32 col = (dragMode_ == MapTool::SelectKeep) ? IM_COL32(94, 255, 13, 255) : IM_COL32(255, 56, 56, 255);
        dl->AddRect(a, b, col, 0.0f, 0, 2.0f);
    }

    dl->PopClipRect();
}
