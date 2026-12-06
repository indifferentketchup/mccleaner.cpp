#include "ui.hpp"

#include "update.hpp"

#include <imgui.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

int floorDiv(int a, int b) {
    int q = a / b;
    int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) --q;
    return q;
}

} // namespace

void setUpStyle(float scale) {
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);
    style.WindowRounding = 0.0f;
    style.FrameRounding = 0.0f;
    style.PopupRounding = 0.0f;
    style.ScrollbarRounding = 0.0f;
    style.GrabRounding = 0.0f;
    style.TabRounding = 0.0f;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);

    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.039f, 0.078f, 0.118f, 1.0f);       // #0A141E
    c[ImGuiCol_ChildBg] = ImVec4(0.055f, 0.106f, 0.161f, 1.0f);        // #0E1B29
    c[ImGuiCol_PopupBg] = ImVec4(0.055f, 0.106f, 0.161f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.145f, 0.227f, 0.314f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.027f, 0.067f, 0.106f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.090f, 0.165f, 0.243f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.118f, 0.212f, 0.310f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.118f, 0.212f, 0.310f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.000f, 0.314f, 1.000f, 1.0f);  // #0050FF
    c[ImGuiCol_ButtonActive] = ImVec4(0.369f, 1.000f, 0.051f, 0.85f);  // #5EFF0D
    c[ImGuiCol_CheckMark] = ImVec4(0.369f, 1.000f, 0.051f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.118f, 0.212f, 0.310f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.000f, 0.314f, 1.000f, 0.7f);
    c[ImGuiCol_PlotHistogram] = ImVec4(0.369f, 1.000f, 0.051f, 1.0f);
    style.ScaleAllSizes(scale);
}

Ui::Ui(SDL_Window* window, SDL_Renderer* renderer, std::string configDir)
    : window_(window),
      renderer_(renderer),
      configDir_(std::move(configDir)),
      map_(renderer),
      folderMailbox_(std::make_shared<FolderPickMailbox>()),
      update_(std::make_shared<UpdateMailbox>()) {
    loadSettings();
    update::cleanUp();
    if (update::isRelease()) {
        checkForUpdate();
    }
}

Ui::~Ui() {
    cancelWorker();
}

bool Ui::shutDown() {
    cancelWorker();
    saveSettings();
    return true;
}

void Ui::cancelWorker() {
    cancel_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
    cancel_.store(false);
    busy_.store(false);
    std::lock_guard lock(mu_);
    stagedWorld_.reset();
    stagedTickets_.clear();
    stagedHeaders_.clear();
    stagedScans_.clear();
    stagedAux_.clear();
    stagedDone_.clear();
    stagedUnknownHost_.reset();
    stagedRestoreInfo_.reset();
}

void Ui::loadSettings() {
    try {
        std::ifstream in(fs::path(configDir_) / "settings.json");
        if (!in) return;
        nlohmann::json j;
        in >> j;
        localPath_ = j.value("localPath", "");
        sftpHost_ = j.value("sftpHost", "");
        sftpPort_ = j.value("sftpPort", 22);
        sftpUser_ = j.value("sftpUser", "");
        sftpPath_ = j.value("sftpPath", "/world");
        if (j.contains("keepBoxes") && j["keepBoxes"].is_object()) {
            for (auto& [k, arr] : j["keepBoxes"].items()) {
                if (!arr.is_array()) continue;
                std::vector<ChunkBox> boxes;
                for (const auto& item : arr) {
                    if (item.is_array() && item.size() == 4) {
                        std::int32_t x0 = item[0].get<std::int32_t>();
                        std::int32_t z0 = item[1].get<std::int32_t>();
                        std::int32_t x1 = item[2].get<std::int32_t>();
                        std::int32_t z1 = item[3].get<std::int32_t>();
                        boxes.push_back({std::min(x0, x1), std::min(z0, z1), std::max(x0, x1), std::max(z0, z1)});
                    }
                }
                if (!boxes.empty()) {
                    savedKeepBoxes_[k] = std::move(boxes);
                }
            }
        }
    } catch (...) {
    }
}

void Ui::saveSettings() {
    try {
        fs::create_directories(configDir_);
        nlohmann::json kbJson = nlohmann::json::object();
        for (const auto& [k, boxes] : savedKeepBoxes_) {
            if (boxes.empty()) continue;
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& b : boxes) {
                arr.push_back({b.cx0, b.cz0, b.cx1, b.cz1});
            }
            kbJson[k] = std::move(arr);
        }
        nlohmann::json j = {
            {"localPath", localPath_},
            {"sftpHost", sftpHost_},
            {"sftpPort", sftpPort_},
            {"sftpUser", sftpUser_},
            {"sftpPath", sftpPath_},
            {"keepBoxes", kbJson},
        };
        std::ofstream out(fs::path(configDir_) / "settings.json", std::ios::trunc);
        out << j.dump(2);
    } catch (...) {
    }
}

std::string Ui::keepBoxStorageKey() const {
    if (!world_ || activeDimId_.empty()) return "";
    return world_->displayName + ":" + activeDimId_;
}

void Ui::loadKeepBoxesForActiveDim() {
    std::string k = keepBoxStorageKey();
    auto it = savedKeepBoxes_.find(k);
    if (it != savedKeepBoxes_.end()) {
        options_.keepBoxes = it->second;
    } else {
        options_.keepBoxes.clear();
    }
}

void Ui::persistKeepBoxesForActiveDim() {
    std::string k = keepBoxStorageKey();
    if (k.empty()) return;
    if (options_.keepBoxes.empty()) {
        savedKeepBoxes_.erase(k);
    } else {
        savedKeepBoxes_[k] = options_.keepBoxes;
    }
    saveSettings();
}

void Ui::checkForUpdate() {
    std::thread([box = update_] {
        try {
            std::string latest = update::latestTag();
            if (update::isNewer(latest)) {
                box->tag = latest;
                box->state.store(UpdateState::Available);
            }
        } catch (const std::exception&) {
        }
    }).detach();
}

void Ui::startUpdate() {
    update_->done.store(0);
    update_->total.store(0);
    update_->state.store(UpdateState::Downloading);
    std::thread([box = update_] {
        try {
            update::install(box->tag, [&box](std::uint64_t done, std::uint64_t total) {
                box->done.store(done);
                box->total.store(total);
            });
            box->state.store(UpdateState::Ready);
        } catch (const std::exception& e) {
            box->error = e.what();
            box->state.store(UpdateState::Failed);
        }
    }).detach();
}

void Ui::startOpenLocal(const std::string& path) {
    cancelWorker();
    localPath_ = path;
    saveSettings();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = "Opening local world...";
    }
    map_.clearTiles();
    worker_ = std::thread([this, path] {
        try {
            auto st = std::make_shared<LocalStore>();
            auto w = std::make_unique<WorldState>(discoverWorld(*st, path));
            std::string firstDim = w->dimensions.contains("minecraft:overworld")
                ? "minecraft:overworld"
                : w->dimensions.begin()->first;
            DimScanSnapshot snap = makeDimScanSnapshot(*w, w->dimensions.at(firstDim));
            {
                std::lock_guard lock(mu_);
                stagedWorld_ = StagedWorld{st, std::move(w), firstDim, true, true};
                statusText_ = "Pass 1: reading 8 KiB region headers...";
            }

            std::vector<RegionKey> stubKeys;
            std::mutex stubMu;
            scanDimensionHeadersStaged(
                *st, snap, cancel_,
                [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
                    std::lock_guard lock(mu_);
                    stagedTickets_.push_back({firstDim, std::move(tickets), errs});
                },
                [&](const RegionKey& k, mccleaner::RegionHeaderStats hdr) {
                    if (hdr.isStub) {
                        std::lock_guard sl(stubMu);
                        stubKeys.push_back(k);
                    }
                    std::lock_guard lock(mu_);
                    stagedHeaders_.push_back({firstDim, k, std::move(hdr)});
                });
            if (!cancel_.load()) {
                {
                    std::lock_guard lock(mu_);
                    stagedDone_.push_back({firstDim, true, false});
                    statusText_ = "Pass 2: scanning chunks & rendering MapColor tiles...";
                }
                for (auto& ri : snap.regions) {
                    if (std::find(stubKeys.begin(), stubKeys.end(), ri.key) != stubKeys.end()) {
                        ri.isStub = true;
                    }
                }
                scanDimensionDeepStaged(
                    *st, snap, cancel_,
                    [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                    [&](const RegionKey& k, mccleaner::RegionScanResult scan,
                        std::uint32_t sz, std::vector<std::uint8_t> rgba) {
                        std::lock_guard lock(mu_);
                        stagedScans_.push_back({firstDim, k, std::move(scan), sz, std::move(rgba)});
                    },
                    [&](const RegionKey& k, std::array<std::uint16_t, 1024> flags, std::uint32_t errs) {
                        std::lock_guard lock(mu_);
                        stagedAux_.push_back({firstDim, k, flags, errs});
                    });
                if (!cancel_.load()) {
                    std::lock_guard lock(mu_);
                    stagedDone_.push_back({firstDim, true, true});
                    statusText_ = "Ready";
                }
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        progDone_.store(0);
        progTotal_.store(0);
        busy_.store(false);
    });
}

void Ui::startOpenSftp(const std::string& trustFingerprint) {
    cancelWorker();
    saveSettings();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = "Connecting over SFTP...";
    }
    map_.clearTiles();
    std::string host = sftpHost_;
    int port = sftpPort_;
    std::string user = sftpUser_;
    std::string pass = sftpPass_;
    std::string path = sftpPath_;
    std::string knownHosts = (fs::path(configDir_) / "known_hosts").string();

    worker_ = std::thread([this, host, port, user, pass, path, knownHosts, trustFingerprint] {
        try {
            fs::create_directories(configDir_);
            sftp::UnknownHost unk;
            auto link = sftp::Link::open(host, port, user, pass, trustFingerprint, knownHosts, unk);
            if (!link) {
                std::lock_guard lock(mu_);
                stagedUnknownHost_ = std::move(unk);
                statusText_.clear();
                busy_.store(false);
                return;
            }
            auto st = std::make_shared<RemoteStore>(std::move(link));
            {
                std::lock_guard lock(mu_);
                statusText_ = "Discovering remote world...";
            }
            auto w = std::make_unique<WorldState>(discoverWorld(*st, path));
            std::string firstDim = w->dimensions.contains("minecraft:overworld")
                ? "minecraft:overworld"
                : w->dimensions.begin()->first;
            DimScanSnapshot snap = makeDimScanSnapshot(*w, w->dimensions.at(firstDim));
            {
                std::lock_guard lock(mu_);
                stagedWorld_ = StagedWorld{st, std::move(w), firstDim, true, true};
                statusText_ = "Pass 1: peeking 8 KiB .mca headers over SFTP (24 workers)...";
            }
            scanDimensionHeadersStaged(
                *st, snap, cancel_,
                [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
                    std::lock_guard lock(mu_);
                    stagedTickets_.push_back({firstDim, std::move(tickets), errs});
                },
                [&](const RegionKey& k, mccleaner::RegionHeaderStats hdr) {
                    std::lock_guard lock(mu_);
                    stagedHeaders_.push_back({firstDim, k, std::move(hdr)});
                });
            if (!cancel_.load()) {
                std::lock_guard lock(mu_);
                stagedDone_.push_back({firstDim, true, false});
                statusText_ = "Pass 1 complete (header map ready). Click Deep Scan for InhabitedTime & terrain tiles.";
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        progDone_.store(0);
        progTotal_.store(0);
        busy_.store(false);
    });
}

void Ui::startScanActiveDim() {
    if (!store_ || !world_ || activeDimId_.empty()) return;
    auto it = world_->dimensions.find(activeDimId_);
    if (it == world_->dimensions.end()) return;

    // Build read-only snapshot on UI thread before launching worker!
    std::shared_ptr<Store> st = store_;
    std::string dimId = activeDimId_;
    bool needHeaders = !it->second.headersScanned;
    DimScanSnapshot snap = makeDimScanSnapshot(*world_, it->second);

    cancelWorker();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = needHeaders
            ? "Pass 1: reading region headers..."
            : "Pass 2: scanning chunks & rendering MapColor tiles...";
    }
    worker_ = std::thread([this, st = std::move(st), dimId = std::move(dimId), snap = std::move(snap), needHeaders]() mutable {
        try {
            if (needHeaders) {
                std::vector<RegionKey> stubKeys;
                std::mutex stubMu;
                scanDimensionHeadersStaged(
                    *st, snap, cancel_,
                    [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                    [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
                        std::lock_guard lock(mu_);
                        stagedTickets_.push_back({dimId, std::move(tickets), errs});
                    },
                    [&](const RegionKey& k, mccleaner::RegionHeaderStats hdr) {
                        if (hdr.isStub) {
                            std::lock_guard sl(stubMu);
                            stubKeys.push_back(k);
                        }
                        std::lock_guard lock(mu_);
                        stagedHeaders_.push_back({dimId, k, std::move(hdr)});
                    });
                if (cancel_.load()) {
                    progDone_.store(0);
                    progTotal_.store(0);
                    busy_.store(false);
                    return;
                }
                for (auto& ri : snap.regions) {
                    if (std::find(stubKeys.begin(), stubKeys.end(), ri.key) != stubKeys.end()) {
                        ri.isStub = true;
                    }
                }
                std::lock_guard lock(mu_);
                stagedDone_.push_back({dimId, true, false});
                statusText_ = "Pass 2: scanning chunks & rendering MapColor tiles...";
            }
            scanDimensionDeepStaged(
                *st, snap, cancel_,
                [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                [&](const RegionKey& k, mccleaner::RegionScanResult scan,
                    std::uint32_t sz, std::vector<std::uint8_t> rgba) {
                    std::lock_guard lock(mu_);
                    stagedScans_.push_back({dimId, k, std::move(scan), sz, std::move(rgba)});
                },
                [&](const RegionKey& k, std::array<std::uint16_t, 1024> flags, std::uint32_t errs) {
                    std::lock_guard lock(mu_);
                    stagedAux_.push_back({dimId, k, flags, errs});
                });
            if (!cancel_.load()) {
                std::lock_guard lock(mu_);
                stagedDone_.push_back({dimId, true, true});
                statusText_ = "Deep scan complete";
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        progDone_.store(0);
        progTotal_.store(0);
        busy_.store(false);
    });
}

void Ui::startClean(CleanPlan planCopy, CleanOptions optCopy) {
    if (!store_ || !world_ || activeDimId_.empty() || planCopy.actions.empty()) return;
    auto it = world_->dimensions.find(activeDimId_);
    if (it == world_->dimensions.end()) return;

    // Copy everything the worker needs on the UI thread (zero shared mutable access).
    std::shared_ptr<Store> st = store_;
    WorldState worldCopy;
    worldCopy.rootPath = world_->rootPath;
    worldCopy.levelDatMtime = world_->levelDatMtime;
    DimensionState dimCopy = it->second;
    std::string dimId = activeDimId_;

    cancelWorker();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = "Cleaning regions...";
    }
    worker_ = std::thread([this, st = std::move(st), worldCopy = std::move(worldCopy),
                           dimCopy = std::move(dimCopy), dimId = std::move(dimId),
                           planCopy = std::move(planCopy), optCopy = std::move(optCopy)]() mutable {
        try {
            auto sum = executeClean(*st, worldCopy, dimCopy, planCopy, optCopy, cancel_, [&](int d, int t) {
                progDone_.store(d); progTotal_.store(t);
            });
            auto refreshed = std::make_unique<WorldState>(discoverWorld(*st, worldCopy.rootPath));
            std::string nextDim = refreshed->dimensions.contains(dimId)
                ? dimId
                : refreshed->dimensions.begin()->first;
            DimScanSnapshot snap = makeDimScanSnapshot(*refreshed, refreshed->dimensions.at(nextDim));
            std::string doneMsg = "Reclaimed " + formatBytes(sum.reclaimedBytes) +
                                  " (" + std::to_string(sum.chunksDeleted) + " chunks deleted, " +
                                  std::to_string(sum.regionsCompacted) + " compacted, " +
                                  std::to_string(sum.filesRemoved) + " removed)";
            {
                std::lock_guard lock(mu_);
                stagedWorld_ = StagedWorld{st, std::move(refreshed), nextDim, false, true};
                statusText_ = doneMsg;
            }
            scanDimensionHeadersStaged(
                *st, snap, cancel_,
                [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
                    std::lock_guard lock(mu_);
                    stagedTickets_.push_back({nextDim, std::move(tickets), errs});
                },
                [&](const RegionKey& k, mccleaner::RegionHeaderStats hdr) {
                    std::lock_guard lock(mu_);
                    stagedHeaders_.push_back({nextDim, k, std::move(hdr)});
                });
            if (!cancel_.load()) {
                std::lock_guard lock(mu_);
                stagedDone_.push_back({nextDim, true, false});
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        progDone_.store(0);
        progTotal_.store(0);
        busy_.store(false);
    });
}

void Ui::startInspectRestore() {
    if (!store_ || !world_ || busy_.load()) return;
    std::shared_ptr<Store> st = store_;
    std::string rootPath = world_->rootPath;
    cancelWorker();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = "Inspecting latest backup batch...";
    }
    worker_ = std::thread([this, st = std::move(st), rootPath = std::move(rootPath)] {
        try {
            TrashBatchInfo info = inspectLatestTrash(*st, rootPath);
            std::lock_guard lock(mu_);
            if (info.batchName.empty()) {
                statusText_ = "No trash batch found";
            } else {
                stagedRestoreInfo_ = std::move(info);
                statusText_.clear();
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        busy_.store(false);
    });
}

void Ui::startRestoreConfirmed() {
    if (!store_ || !world_) return;
    std::shared_ptr<Store> st = store_;
    std::string rootPath = world_->rootPath;
    std::string dimId = activeDimId_;

    cancelWorker();
    busy_.store(true);
    {
        std::lock_guard lock(mu_);
        errorText_.clear();
        statusText_ = "Restoring latest trash batch...";
    }
    worker_ = std::thread([this, st = std::move(st), rootPath = std::move(rootPath), dimId = std::move(dimId)] {
        try {
            std::string batch;
            int n = restoreLatestTrash(*st, rootPath, batch);
            auto refreshed = std::make_unique<WorldState>(discoverWorld(*st, rootPath));
            std::string nextDim = refreshed->dimensions.contains(dimId)
                ? dimId
                : refreshed->dimensions.begin()->first;
            DimScanSnapshot snap = makeDimScanSnapshot(*refreshed, refreshed->dimensions.at(nextDim));
            {
                std::lock_guard lock(mu_);
                stagedWorld_ = StagedWorld{st, std::move(refreshed), nextDim, false, true};
                statusText_ = n > 0
                    ? ("Restored " + std::to_string(n) + " file(s) from " + batch)
                    : "No trash batch found";
            }
            scanDimensionHeadersStaged(
                *st, snap, cancel_,
                [&](int d, int t) { progDone_.store(d); progTotal_.store(t); },
                [&](std::vector<std::pair<std::int32_t, std::int32_t>> tickets, int errs) {
                    std::lock_guard lock(mu_);
                    stagedTickets_.push_back({nextDim, std::move(tickets), errs});
                },
                [&](const RegionKey& k, mccleaner::RegionHeaderStats hdr) {
                    std::lock_guard lock(mu_);
                    stagedHeaders_.push_back({nextDim, k, std::move(hdr)});
                });
            if (!cancel_.load()) {
                std::lock_guard lock(mu_);
                stagedDone_.push_back({nextDim, true, false});
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mu_);
            errorText_ = e.what();
            statusText_.clear();
        }
        progDone_.store(0);
        progTotal_.store(0);
        busy_.store(false);
    });
}

void Ui::drainPending() {
    std::optional<StagedWorld> newWorld;
    std::vector<StagedTickets> ticketsBatch;
    std::vector<StagedHeader> headersBatch;
    std::vector<StagedScan> scansBatch;
    std::vector<StagedAux> auxBatch;
    std::vector<StagedPhaseDone> doneBatch;
    std::optional<sftp::UnknownHost> unkHost;
    std::optional<TrashBatchInfo> restoreInfo;
    bool forcePlan = false;

    {
        std::lock_guard lock(mu_);
        if (stagedWorld_) {
            newWorld = std::move(stagedWorld_);
            stagedWorld_.reset();
        }
        ticketsBatch.swap(stagedTickets_);
        headersBatch.swap(stagedHeaders_);
        scansBatch.swap(stagedScans_);
        auxBatch.swap(stagedAux_);
        doneBatch.swap(stagedDone_);
        if (stagedUnknownHost_) {
            unkHost = std::move(stagedUnknownHost_);
            stagedUnknownHost_.reset();
        }
        if (stagedRestoreInfo_) {
            restoreInfo = std::move(stagedRestoreInfo_);
            stagedRestoreInfo_.reset();
        }
        forcePlan = planDirty_;
        planDirty_ = false;
    }

    if (unkHost) {
        unknownHost_ = std::move(*unkHost);
        showUnknownHostModal_ = true;
    }
    if (restoreInfo) {
        pendingRestoreInfo_ = std::move(*restoreInfo);
        showRestoreModal_ = true;
    }

    bool anyDataApplied = false;
    bool phaseCompleted = false;

    if (newWorld) {
        map_.clearTiles();
        store_ = std::move(newWorld->store);
        world_ = std::move(newWorld->world);
        activeDimId_ = std::move(newWorld->activeDimId);
        if (newWorld->clearDeleteBoxes) {
            options_.deleteBoxes.clear();
        }
        loadKeepBoxesForActiveDim();
        if (newWorld->fitMap) {
            needFit_ = true;
        }
        phaseCompleted = true;
    }

    if (world_) {
        for (const auto& t : ticketsBatch) {
            auto dit = world_->dimensions.find(t.dimId);
            if (dit == world_->dimensions.end()) continue;
            for (const auto& c : t.tickets) dit->second.tickets.insert(c);
            dit->second.ticketParseErrors += t.parseErrors;
            anyDataApplied = true;
        }
        for (auto& h : headersBatch) {
            auto dit = world_->dimensions.find(h.dimId);
            if (dit == world_->dimensions.end()) continue;
            auto rit = dit->second.regions.find(h.key);
            if (rit == dit->second.regions.end()) continue;
            rit->second.header = std::move(h.header);
            rit->second.hasHeader = true;
            anyDataApplied = true;
        }
        for (auto& s : scansBatch) {
            auto dit = world_->dimensions.find(s.dimId);
            if (dit == world_->dimensions.end()) continue;
            auto rit = dit->second.regions.find(s.key);
            if (rit == dit->second.regions.end()) continue;
            rit->second.header = s.scan.header;
            rit->second.hasHeader = true;
            rit->second.scan = std::move(s.scan);
            rit->second.hasScan = true;
            if (s.dimId == activeDimId_ && s.tileSize > 0 && !s.rgba.empty()) {
                map_.uploadTile(s.key, s.tileSize, s.rgba);
            }
            anyDataApplied = true;
        }
        for (const auto& a : auxBatch) {
            auto dit = world_->dimensions.find(a.dimId);
            if (dit == world_->dimensions.end()) continue;
            auto rit = dit->second.regions.find(a.key);
            if (rit != dit->second.regions.end()) {
                for (std::size_t i = 0; i < 1024u; ++i) {
                    rit->second.auxFlags[i] |= a.flags[i];
                }
            }
            dit->second.auxParseErrors += a.parseErrors;
            anyDataApplied = true;
        }
        for (const auto& d : doneBatch) {
            auto dit = world_->dimensions.find(d.dimId);
            if (dit == world_->dimensions.end()) continue;
            if (d.headersDone) dit->second.headersScanned = true;
            if (d.deepDone) dit->second.deepScanned = true;
            phaseCompleted = true;
        }
    }

    auto now = std::chrono::steady_clock::now();
    if (forcePlan || phaseCompleted ||
        (anyDataApplied && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPlanRecompute_).count() >= 150)) {
        recomputePlan();
        lastPlanRecompute_ = now;
    }

    std::string picked;
    bool hasPicked = false;
    {
        std::lock_guard lock(folderMailbox_->mu);
        if (folderMailbox_->hasFolder) {
            picked = folderMailbox_->folder;
            hasPicked = true;
            folderMailbox_->hasFolder = false;
        }
    }
    if (hasPicked && !picked.empty() && !busy_.load()) {
        startOpenLocal(picked);
    }
}

void Ui::recomputePlan() {
    if (!world_ || activeDimId_.empty()) return;
    auto it = world_->dimensions.find(activeDimId_);
    if (it == world_->dimensions.end()) return;
    plan_ = computeCleanPlan(*world_, it->second, options_);
}

void Ui::draw() {
    drainPending();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##root", nullptr, flags);

    // Header bar (title case per STYLE-GUIDE.md)
    ImGui::TextColored(ImVec4(0.369f, 1.0f, 0.051f, 1.0f), "Chunk Cleaner for Minecraft");
    ImGui::SameLine();
    ImGui::TextDisabled("by indifferent broccoli  |  Java 1.8.8 - 26.4  |  v%s", MCCLEANER_VERSION);
    if (world_) {
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 120.0f);
        if (ImGui::Button("Close world", ImVec2(120.0f, 0.0f)) && !busy_.load()) {
            cancelWorker();
            map_.clearTiles();
            world_.reset();
            store_.reset();
            activeDimId_.clear();
            plan_ = CleanPlan{};
        }
    }
    ImGui::Separator();
    drawUpdate();

    if (!world_) {
        drawOpenDialog();
    } else {
        drawWorkspace();
    }

    // Unknown SFTP host key trust popup
    if (showUnknownHostModal_) {
        ImGui::OpenPopup("Trust SFTP host key?");
        showUnknownHostModal_ = false;
    }
    if (ImGui::BeginPopupModal("Trust SFTP host key?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("First time connecting to %s:%d", sftpHost_.c_str(), sftpPort_);
        ImGui::Text("Key type: %s", unknownHost_.keyType.c_str());
        ImGui::Text("SHA256 fingerprint: %s", unknownHost_.fingerprint.c_str());
        ImGui::Spacing();
        if (ImGui::Button("Trust and connect")) {
            std::string fp = unknownHost_.fingerprint;
            ImGui::CloseCurrentPopup();
            startOpenSftp(fp);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Footer disclaimer (GAME-CONTENT-POLICIES.md verbatim)
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 26.0f);
    ImGui::Separator();
    ImGui::TextDisabled("NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
    ImGui::End();
}

void Ui::drawUpdate() {
    UpdateState state = update_->state.load();
    if (state == UpdateState::None) return;
    std::string version = update_->tag;
    if (!version.empty() && version[0] == 'v') {
        version.erase(0, 1);
    }
    const ImVec4 green(0.369f, 1.0f, 0.051f, 1.0f);
    const ImVec4 red(1.0f, 0.22f, 0.22f, 1.0f);
    if (state == UpdateState::Available) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(green, "Version %s is out. You have %s.", version.c_str(), update::currentVersion());
        ImGui::SameLine();
        if (ImGui::Button("Update")) {
            startUpdate();
        }
        ImGui::SameLine();
        if (ImGui::Button("What's new")) {
            SDL_OpenURL(update::releasePage(update_->tag).c_str());
        }
        ImGui::SameLine();
        if (ImGui::Button("Later")) {
            update_->state.store(UpdateState::None);
        }
    } else if (state == UpdateState::Downloading) {
        std::uint64_t done = update_->done.load();
        std::uint64_t total = update_->total.load();
        if (total > 0) {
            ImGui::Text("Downloading version %s, %.1f of %.1f MB", version.c_str(),
                        static_cast<double>(done) / (1024.0 * 1024.0), static_cast<double>(total) / (1024.0 * 1024.0));
            ImGui::ProgressBar(static_cast<float>(static_cast<double>(done) / static_cast<double>(total)));
        } else {
            ImGui::Text("Downloading version %s...", version.c_str());
        }
    } else if (state == UpdateState::Ready) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(green, "Version %s is installed and starts the next time you open the app.", version.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(busy_.load());
        if (ImGui::Button("Restart now")) {
            saveSettings();
            if (update::relaunch()) {
                quitRequested_ = true;
            } else {
                update_->error = "The new version could not be started. Close the app and open it again.";
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("What's new")) {
            SDL_OpenURL(update::releasePage(update_->tag).c_str());
        }
        if (!update_->error.empty()) ImGui::TextColored(red, "Error: %s", update_->error.c_str());
    } else {
        ImGui::TextColored(red, "Version %s is out, but this copy could not update itself: %s", version.c_str(),
                           update_->error.c_str());
        if (ImGui::Button("Open the download page")) {
            SDL_OpenURL(update::releasePage(update_->tag).c_str());
        }
    }
    ImGui::Separator();
}

void Ui::drawOpenDialog() {
    ImGui::Spacing();
    ImGui::TextWrapped("Open a local Minecraft world folder or connect directly to a game server over SFTP. "
                       "Stop the server before cleaning, and keep a backup.");
    ImGui::Spacing();

    if (ImGui::BeginTabBar("##open_tabs")) {
        if (ImGui::BeginTabItem("Local Folder")) {
            openTab_ = 0;
            ImGui::InputText("World folder (contains level.dat)", &localPath_);
            ImGui::SameLine();
            if (ImGui::Button("Browse...")) {
                // Heap-allocate a shared_ptr copy so callback stays valid even if Ui closes first.
                auto* boxHolder = new std::shared_ptr<FolderPickMailbox>(folderMailbox_);
                SDL_ShowOpenFolderDialog(
                    [](void* userdata, const char* const* filelist, int) {
                        std::unique_ptr<std::shared_ptr<FolderPickMailbox>> holder(
                            static_cast<std::shared_ptr<FolderPickMailbox>*>(userdata));
                        if (filelist && filelist[0] && *holder) {
                            std::lock_guard lock((*holder)->mu);
                            (*holder)->folder = filelist[0];
                            (*holder)->hasFolder = true;
                        }
                    },
                    boxHolder, window_, localPath_.empty() ? nullptr : localPath_.c_str(), false);
            }
            if (ImGui::Button("Open local world") && !localPath_.empty() && !busy_.load()) {
                startOpenLocal(localPath_);
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("SFTP Server")) {
            openTab_ = 1;
            ImGui::InputText("Host", &sftpHost_);
            ImGui::InputInt("Port", &sftpPort_);
            ImGui::InputText("Username", &sftpUser_);
            ImGui::InputText("Password (not saved)", &sftpPass_, ImGuiInputTextFlags_Password);
            ImGui::InputText("Remote world path (contains level.dat)", &sftpPath_);
            if (ImGui::Button("Connect & peek headers") && !sftpHost_.empty() && !sftpUser_.empty() && !busy_.load()) {
                startOpenSftp("");
            }
            ImGui::TextDisabled("Pass 1 reads only 8 KiB per .mca over SFTP (24 concurrent range reads).");
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    std::string st, err;
    {
        std::lock_guard lock(mu_);
        st = statusText_;
        err = errorText_;
    }
    if (!st.empty()) ImGui::TextColored(ImVec4(0.369f, 1.0f, 0.051f, 1.0f), "%s", st.c_str());
    if (!err.empty()) ImGui::TextColored(ImVec4(1.0f, 0.22f, 0.22f, 1.0f), "Error: %s", err.c_str());
}

void Ui::drawWorkspace() {
    auto it = world_->dimensions.find(activeDimId_);
    if (it == world_->dimensions.end()) return;
    DimensionState& dim = it->second;

    float availH = ImGui::GetContentRegionAvail().y - 32.0f;
    float sideW = 390.0f;

    ImGui::BeginChild("##sidebar", ImVec2(sideW, availH), true);
    drawSidebar();
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("##map_area", ImVec2(0.0f, availH), true);
    // Dimension tabs
    for (auto& [id, d] : world_->dimensions) {
        bool active = (id == activeDimId_);
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.314f, 1.0f, 1.0f));
        std::string label = prettyDimName(id) + " (" + std::to_string(d.regions.size()) + ")";
        if (ImGui::Button(label.c_str()) && !active && !busy_.load()) {
            activeDimId_ = id;
            options_.deleteBoxes.clear();
            loadKeepBoxesForActiveDim();
            map_.clearTiles();
            needFit_ = true;
            if (!d.headersScanned) {
                startScanActiveDim();
            } else {
                recomputePlan();
            }
        }
        if (active) ImGui::PopStyleColor();
        ImGui::SameLine();
    }
    ImGui::NewLine();

    // Map toolbar
    auto toolBtn = [&](const char* lbl, MapTool t) {
        bool on = (tool_ == t);
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.314f, 1.0f, 1.0f));
        if (ImGui::Button(lbl)) tool_ = t;
        if (on) ImGui::PopStyleColor();
        ImGui::SameLine();
    };
    toolBtn("Draw delete box", MapTool::SelectDelete);
    toolBtn("Draw keep box", MapTool::SelectKeep);
    toolBtn("Pan", MapTool::Pan);

    ImVec2 canvasSize = ImGui::GetContentRegionAvail();
    canvasSize.y -= 28.0f;
    if (canvasSize.y < 200.0f) canvasSize.y = 200.0f;

    if (ImGui::Button("-")) map_.zoomBy(0.75f, canvasSize);
    ImGui::SameLine();
    if (ImGui::Button("+")) map_.zoomBy(1.33f, canvasSize);
    ImGui::SameLine();
    if (ImGui::Button("Fit")) map_.fit(dim, canvasSize);
    ImGui::SameLine();
    if (!dim.deepScanned && ImGui::Button("Deep Scan & Render Map") && !busy_.load()) {
        startScanActiveDim();
    }

    if (needFit_) {
        map_.fit(dim, canvasSize);
        needFit_ = false;
    }

    map_.draw(*world_, dim, plan_, options_, tool_, canvasSize,
        [&](MapTool mode, ChunkBox box) {
            if (mode == MapTool::SelectKeep) {
                options_.keepBoxes.push_back(box);
                persistKeepBoxesForActiveDim();
            } else {
                options_.deleteBoxes.push_back(box);
                options_.tier = CleanTier::Tier3Custom;
            }
            recomputePlan();
        },
        hoverText_);

    ImGui::TextDisabled("%s", hoverText_.empty() ? "Drag to box, scroll to zoom, Shift/right-drag to pan" : hoverText_.c_str());
    ImGui::EndChild();
}

void Ui::drawSidebar() {
    auto dimIt = world_->dimensions.find(activeDimId_);
    if (dimIt == world_->dimensions.end()) return;
    const DimensionState& dim = dimIt->second;

    ImGui::Text("World: %s", world_->displayName.c_str());
    if (!world_->meta.versionName.empty()) {
        ImGui::TextDisabled("Version: %s (DataVersion %d) | Players: %zu",
                            world_->meta.versionName.c_str(), world_->meta.dataVersion, world_->players.size());
    }
    if (!world_->warnings.empty()) {
        for (const auto& w : world_->warnings) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.0f, 1.0f), "! %s", w.c_str());
        }
    }
    if (dim.auxParseErrors > 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.0f, 1.0f),
                           "! %u entities/poi chunk(s) unreadable (fail-closed protected).", dim.auxParseErrors);
    }
    if (dim.ticketParseErrors > 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.0f, 1.0f),
                           "! %d chunk ticket file(s) failed to parse.", dim.ticketParseErrors);
    }

    // Progress bar & status
    int d = progDone_.load();
    int t = progTotal_.load();
    if (busy_.load() && t > 0) {
        ImGui::ProgressBar(static_cast<float>(d) / static_cast<float>(t));
    }
    std::string st, err;
    {
        std::lock_guard lock(mu_);
        st = statusText_;
        err = errorText_;
    }
    if (!st.empty()) ImGui::TextColored(ImVec4(0.369f, 1.0f, 0.051f, 1.0f), "%s", st.c_str());
    if (!err.empty()) ImGui::TextColored(ImVec4(1.0f, 0.22f, 0.22f, 1.0f), "Error: %s", err.c_str());

    ImGui::Separator();
    ImGui::Text("Cleanup tier");
    bool changed = false;
    int tierIdx = static_cast<int>(options_.tier);
    changed |= ImGui::RadioButton("Tier 1: Safe Compact & Stub Purge (0 chunks deleted)", &tierIdx, 0);
    changed |= ImGui::RadioButton("Tier 2: Trim Frontier Protochunks", &tierIdx, 1);
    changed |= ImGui::RadioButton("Tier 3: Inhabited Time & Map Boxes", &tierIdx, 2);
    if (changed) {
        options_.tier = static_cast<CleanTier>(tierIdx);
    }

    if (options_.tier == CleanTier::Tier3Custom) {
        ImGui::Indent();
        changed |= ImGui::Checkbox("InhabitedTime <= limit", &options_.useInhabited);
        if (options_.useInhabited) {
            changed |= ImGui::InputInt("Max seconds", &options_.maxInhabitedSec);
            if (options_.maxInhabitedSec < 0) options_.maxInhabitedSec = 0;
        }
        changed |= ImGui::Checkbox("Invert boxes (keep inside, delete outside)", &options_.invertBoxes);
        ImGui::Unindent();
    }

    ImGui::Separator();
    ImGui::Text("Never delete (protections)");
    changed |= ImGui::Checkbox("World spawn", &options_.protectSpawn);
    if (options_.protectSpawn) { ImGui::SameLine(); ImGui::SetNextItemWidth(70); changed |= ImGui::InputInt("rad##sp", &options_.spawnRadius); }
    changed |= ImGui::Checkbox("Players", &options_.protectPlayers);
    if (options_.protectPlayers) { ImGui::SameLine(); ImGui::SetNextItemWidth(70); changed |= ImGui::InputInt("rad##pl", &options_.playerRadius); }
    changed |= ImGui::Checkbox("Force-loaded chunk tickets", &options_.protectTickets);
    changed |= ImGui::Checkbox("POIs (beds, villagers, portals, lodestones)", &options_.protectPoi);
    changed |= ImGui::Checkbox("Block entities (chests, signs, spawners)", &options_.protectBe);
    if (options_.protectBe) {
        ImGui::Indent();
        changed |= ImGui::Checkbox("Allow untouched LootTable chests", &options_.allowLootTableOnly);
        ImGui::Unindent();
    }
    changed |= ImGui::Checkbox("Valuable entities (villagers, chest minecarts, named)", &options_.protectEntities);
    if (!options_.keepBoxes.empty()) {
        ImGui::TextDisabled("Saved Keep boxes: %zu", options_.keepBoxes.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear keep")) {
            options_.keepBoxes.clear();
            persistKeepBoxesForActiveDim();
            changed = true;
        }
    }

    ImGui::Separator();
    ImGui::Text("Add delete box by block X, Z");
    ImGui::SetNextItemWidth(80); ImGui::InputInt("X0", &boxX0_); ImGui::SameLine();
    ImGui::SetNextItemWidth(80); ImGui::InputInt("Z0", &boxZ0_);
    ImGui::SetNextItemWidth(80); ImGui::InputInt("X1", &boxX1_); ImGui::SameLine();
    ImGui::SetNextItemWidth(80); ImGui::InputInt("Z1", &boxZ1_);
    if (ImGui::Button("Add box")) {
        options_.deleteBoxes.push_back({
            floorDiv(std::min(boxX0_, boxX1_), 16), floorDiv(std::min(boxZ0_, boxZ1_), 16),
            floorDiv(std::max(boxX0_, boxX1_), 16), floorDiv(std::max(boxZ0_, boxZ1_), 16),
        });
        options_.tier = CleanTier::Tier3Custom;
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear boxes")) {
        options_.deleteBoxes.clear();
        changed = true;
    }

    ImGui::Separator();
    changed |= ImGui::Checkbox("Sync deletions to entities/ & poi/", &options_.syncAux);
    changed |= ImGui::Checkbox("Back up originals to _chunkcleaner_trash/", &options_.useTrash);

    if (changed) {
        recomputePlan();
    }

    ImGui::Separator();
    ImGui::Text("Dry-run plan");
    ImGui::Text("Chunks to delete: %u", plan_.chunksToDelete);
    ImGui::Text("Regions: %u remove / %u compact", plan_.regionsToDelete, plan_.regionsToCompact);
    ImGui::TextColored(ImVec4(0.369f, 1.0f, 0.051f, 1.0f), "Est. reclaim: %s",
                       formatBytes(plan_.estDeadReclaim + plan_.estChunkReclaim).c_str());
    ImGui::TextDisabled("Dead space/stubs: %s | Chunks: %s",
                        formatBytes(plan_.estDeadReclaim).c_str(), formatBytes(plan_.estChunkReclaim).c_str());

    bool scanReady = (options_.tier == CleanTier::Tier1Compact) ? dim.headersScanned : dim.deepScanned;
    if (!scanReady && options_.tier != CleanTier::Tier1Compact) {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.0f, 1.0f), "Run Deep Scan first before Tier 2/3 deletion.");
    }
    bool canClean = !busy_.load() && scanReady && !plan_.actions.empty();
    if (!canClean) ImGui::BeginDisabled();
    if (ImGui::Button("Clean selected dimension", ImVec2(-1.0f, 34.0f))) {
        pendingCleanPlan_ = plan_;
        pendingCleanOpt_ = options_;
        showConfirmModal_ = true;
    }
    if (!canClean) ImGui::EndDisabled();

    if (!world_->trashBatches.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled("Trash batches: %zu (latest: %s)", world_->trashBatches.size(), world_->trashBatches[0].c_str());
        bool canRestore = !busy_.load();
        if (!canRestore) ImGui::BeginDisabled();
        if (ImGui::Button("Restore latest batch", ImVec2(-1.0f, 0.0f))) {
            startInspectRestore();
        }
        if (!canRestore) ImGui::EndDisabled();
    }

    if (showConfirmModal_) {
        ImGui::OpenPopup("Confirm cleanup");
        showConfirmModal_ = false;
    }
    if (ImGui::BeginPopupModal("Confirm cleanup", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete %u chunk(s), compact %u region(s), remove %u file(s)?",
                    pendingCleanPlan_.chunksToDelete, pendingCleanPlan_.regionsToCompact, pendingCleanPlan_.regionsToDelete);
        ImGui::Text("Estimated reclaim: %s",
                    formatBytes(pendingCleanPlan_.estDeadReclaim + pendingCleanPlan_.estChunkReclaim).c_str());
        ImGui::Text("%s", pendingCleanOpt_.useTrash
                    ? "Originals will be backed up in _chunkcleaner_trash/."
                    : "WARNING: Trash backup is OFF (changes are permanent).");
        if (world_->liveWorldDetected) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f),
                               "WARNING: Recent world activity detected. Ensure server/game is stopped!");
        }
        if (ImGui::Button("Proceed")) {
            CleanPlan p = std::move(pendingCleanPlan_);
            CleanOptions o = std::move(pendingCleanOpt_);
            ImGui::CloseCurrentPopup();
            startClean(std::move(p), std::move(o));
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (showRestoreModal_) {
        ImGui::OpenPopup("Confirm restore");
        showRestoreModal_ = false;
    }
    if (ImGui::BeginPopupModal("Confirm restore", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Restore %d backed-up file(s) from batch \"%s\"?",
                    pendingRestoreInfo_.fileCount, pendingRestoreInfo_.batchName.c_str());
        ImGui::Text("Current region files will be overwritten by the backup.");
        if (world_->levelDatMtime > 0 && pendingRestoreInfo_.newestMtime > 0 &&
            world_->levelDatMtime > pendingRestoreInfo_.newestMtime + 5u) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f),
                               "WARNING: level.dat is newer than this backup batch. Restoring will overwrite newer play!");
        }
        if (ImGui::Button("Restore backup")) {
            ImGui::CloseCurrentPopup();
            startRestoreConfirmed();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
