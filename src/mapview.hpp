#pragma once

#include "world.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <cstdint>
#include <functional>
#include <map>
#include <vector>

enum class MapTool {
    SelectDelete = 0,
    SelectKeep = 1,
    Pan = 2,
};

class MapView {
public:
    explicit MapView(SDL_Renderer* renderer);
    ~MapView();
    MapView(const MapView&) = delete;
    MapView& operator=(const MapView&) = delete;

    void clearTiles();
    void uploadTile(const RegionKey& key, std::uint32_t tileSize, const std::vector<std::uint8_t>& rgba);
    void fit(const DimensionState& dim, ImVec2 canvasSize);
    void zoomBy(float factor, ImVec2 canvasSize);

    void draw(const WorldState& world,
              const DimensionState& dim,
              const CleanPlan& plan,
              const CleanOptions& opt,
              MapTool tool,
              ImVec2 canvasSize,
              const std::function<void(MapTool, ChunkBox)>& onBox,
              std::string& hoverText);

private:
    struct TileTex {
        SDL_Texture* tex = nullptr;
        std::uint32_t size = 0;
    };

    SDL_Renderer* renderer_ = nullptr;
    std::map<RegionKey, TileTex> tiles_;
    float scale_ = 0.25f;
    float originX_ = -2048.0f;
    float originZ_ = -2048.0f;
    bool dragging_ = false;
    MapTool dragMode_ = MapTool::Pan;
    float dragStartX_ = 0.0f;
    float dragStartZ_ = 0.0f;
    float dragCurX_ = 0.0f;
    float dragCurZ_ = 0.0f;
    ImVec2 dragStartMouse_{0.0f, 0.0f};
    float dragOrigX_ = 0.0f;
    float dragOrigZ_ = 0.0f;
};
