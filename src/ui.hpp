#pragma once

#include "mapview.hpp"
#include "sftp.hpp"
#include "store.hpp"
#include "world.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

void setUpStyle(float scale);

class Ui {
public:
    Ui(SDL_Window* window, SDL_Renderer* renderer, std::string configDir);
    ~Ui();

    void draw();
    bool animating() const { return busy_.load() || update_->state.load() == UpdateState::Downloading; }
    bool quitRequested() const { return quitRequested_; }
    bool shutDown();

private:
    enum class UpdateState { None, Available, Downloading, Ready, Failed };

    struct UpdateMailbox {
        std::atomic<UpdateState> state{UpdateState::None};
        std::atomic<std::uint64_t> done{0};
        std::atomic<std::uint64_t> total{0};
        std::string tag;
        std::string error;
    };

    struct FolderPickMailbox {
        std::mutex mu;
        std::string folder;
        bool hasFolder = false;
    };

    struct StagedWorld {
        std::shared_ptr<Store> store;
        std::unique_ptr<WorldState> world;
        std::string activeDimId;
        bool fitMap = false;
        bool clearDeleteBoxes = true;
    };

    struct StagedTickets {
        std::string dimId;
        std::vector<std::pair<std::int32_t, std::int32_t>> tickets;
        int parseErrors = 0;
    };

    struct StagedHeader {
        std::string dimId;
        RegionKey key;
        mccleaner::RegionHeaderStats header;
    };

    struct StagedScan {
        std::string dimId;
        RegionKey key;
        mccleaner::RegionScanResult scan;
        std::uint32_t tileSize = 0;
        std::vector<std::uint8_t> rgba;
    };

    struct StagedAux {
        std::string dimId;
        RegionKey key;
        std::array<std::uint16_t, 1024> flags{};
        std::uint32_t parseErrors = 0;
    };

    struct StagedPhaseDone {
        std::string dimId;
        bool headersDone = false;
        bool deepDone = false;
    };

    void loadSettings();
    void saveSettings();
    std::string keepBoxStorageKey() const;
    void loadKeepBoxesForActiveDim();
    void persistKeepBoxesForActiveDim();

    void startOpenLocal(const std::string& path);
    void startOpenSftp(const std::string& trustFingerprint);
    void startScanActiveDim();
    void startClean(CleanPlan planCopy, CleanOptions optCopy);
    void startInspectRestore();
    void startRestoreConfirmed();
    void cancelWorker();
    void drainPending();
    void checkForUpdate();
    void startUpdate();
    void drawUpdate();
    void recomputePlan();
    void drawOpenDialog();
    void drawWorkspace();
    void drawSidebar();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    std::string configDir_;
    MapView map_;
    std::shared_ptr<FolderPickMailbox> folderMailbox_;
    std::shared_ptr<UpdateMailbox> update_;

    // Open connection form state (UI thread only)
    int openTab_ = 0; // 0 = Local, 1 = SFTP
    std::string localPath_;
    std::string sftpHost_;
    int sftpPort_ = 22;
    std::string sftpUser_;
    std::string sftpPass_;
    std::string sftpPath_ = "/world";
    bool showUnknownHostModal_ = false;
    sftp::UnknownHost unknownHost_;

    // Persisted keep boxes per "worldDisplayName:dimId" (UI thread only)
    std::map<std::string, std::vector<ChunkBox>> savedKeepBoxes_;

    // Live world state (owned EXCLUSIVELY by UI thread; worker only publishes staged copies)
    std::shared_ptr<Store> store_;
    std::unique_ptr<WorldState> world_;
    std::string activeDimId_;
    CleanOptions options_;
    CleanPlan plan_;
    MapTool tool_ = MapTool::SelectDelete;
    std::string hoverText_;
    bool needFit_ = false;
    bool showConfirmModal_ = false;
    CleanPlan pendingCleanPlan_;
    CleanOptions pendingCleanOpt_;
    bool showRestoreModal_ = false;
    TrashBatchInfo pendingRestoreInfo_;
    std::chrono::steady_clock::time_point lastPlanRecompute_{};

    // Coordinate box inputs (UI thread only)
    int boxX0_ = -512, boxZ0_ = -512, boxX1_ = 512, boxZ1_ = 512;

    // Background worker synchronization & staged mailboxes (guarded by mu_)
    std::thread worker_;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> busy_{false};
    std::atomic<int> progDone_{0};
    std::atomic<int> progTotal_{0};
    std::mutex mu_;
    std::string statusText_;
    std::string errorText_;
    std::optional<StagedWorld> stagedWorld_;
    std::vector<StagedTickets> stagedTickets_;
    std::vector<StagedHeader> stagedHeaders_;
    std::vector<StagedScan> stagedScans_;
    std::vector<StagedAux> stagedAux_;
    std::vector<StagedPhaseDone> stagedDone_;
    std::optional<sftp::UnknownHost> stagedUnknownHost_;
    std::optional<TrashBatchInfo> stagedRestoreInfo_;
    bool planDirty_ = false;

    bool quitRequested_ = false;
};
