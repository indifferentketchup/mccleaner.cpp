#pragma once

#include "sftp.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// Cap concurrent SFTP open handles / 8 KiB range reads (24 * 8 KiB = 192 KiB << OpenSSH 2 MiB queue).
constexpr int kSftpScanWorkers = 24;

struct Entry {
    std::string name;
    bool dir = false;
    std::int64_t size = 0;
    std::uint32_t mtime = 0;
};

class FsError : public std::runtime_error {
public:
    FsError(const std::string& message, bool notFound) : std::runtime_error(message), notFound(notFound) {}
    bool notFound;
};

class Store {
public:
    virtual ~Store() = default;
    virtual bool isRemote() const = 0;
    virtual bool supportsAtomicReplace() const = 0;
    virtual int recommendedScanWorkers() const = 0;
    virtual std::vector<Entry> readDir(const std::string& dir) = 0;
    virtual Entry stat(const std::string& path) = 0;
    virtual std::vector<std::uint8_t> readFile(const std::string& path) = 0;
    virtual std::vector<std::uint8_t> readRange(const std::string& path, std::uint64_t offset, std::uint32_t maxLen) = 0;
    virtual void writeFile(const std::string& path, const std::vector<std::uint8_t>& data) = 0;
    virtual void remove(const std::string& path) = 0;
    virtual void rename(const std::string& from, const std::string& to) = 0;
    virtual void replace(const std::string& from, const std::string& to, bool hasTrashBackup) = 0;
    virtual void mkdirAll(const std::string& dir) = 0;
    virtual void removeDirRecursive(const std::string& dir) = 0;
};

class RemoteStore : public Store {
public:
    explicit RemoteStore(std::unique_ptr<sftp::Link> link) : link_(std::move(link)) {}
    bool isRemote() const override { return true; }
    bool supportsAtomicReplace() const override { return link_->posixRename(); }
    int recommendedScanWorkers() const override { return kSftpScanWorkers; }
    std::vector<Entry> readDir(const std::string& dir) override;
    Entry stat(const std::string& path) override;
    std::vector<std::uint8_t> readFile(const std::string& path) override;
    std::vector<std::uint8_t> readRange(const std::string& path, std::uint64_t offset, std::uint32_t maxLen) override;
    void writeFile(const std::string& path, const std::vector<std::uint8_t>& data) override;
    void remove(const std::string& path) override;
    void rename(const std::string& from, const std::string& to) override;
    void replace(const std::string& from, const std::string& to, bool hasTrashBackup) override;
    void mkdirAll(const std::string& dir) override;
    void removeDirRecursive(const std::string& dir) override;

private:
    std::string open(const std::string& path, std::uint32_t flags);
    void close(const std::string& handle);
    std::unique_ptr<sftp::Link> link_;
};

class LocalStore : public Store {
public:
    bool isRemote() const override { return false; }
    bool supportsAtomicReplace() const override { return true; }
    int recommendedScanWorkers() const override {
        unsigned hc = std::thread::hardware_concurrency();
        return static_cast<int>(std::clamp<unsigned>(hc ? hc : 4u, 2u, 16u));
    }
    std::vector<Entry> readDir(const std::string& dir) override;
    Entry stat(const std::string& path) override;
    std::vector<std::uint8_t> readFile(const std::string& path) override;
    std::vector<std::uint8_t> readRange(const std::string& path, std::uint64_t offset, std::uint32_t maxLen) override;
    void writeFile(const std::string& path, const std::vector<std::uint8_t>& data) override;
    void remove(const std::string& path) override;
    void rename(const std::string& from, const std::string& to) override;
    void replace(const std::string& from, const std::string& to, bool hasTrashBackup) override;
    void mkdirAll(const std::string& dir) override;
    void removeDirRecursive(const std::string& dir) override;
};

std::string joinPath(const std::string& a, const std::string& b);
std::string parentPath(const std::string& path);
std::string baseName(const std::string& path);

template <typename T>
void runPool(const std::vector<T>& items, int workers, const std::atomic<bool>& cancel,
             const std::function<void(const T&)>& task) {
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr first;
    std::mutex mutex;
    std::vector<std::thread> threads;
    int count = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(std::max(1, workers)), items.size()));
    threads.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        threads.emplace_back([&] {
            for (;;) {
                if (cancel.load(std::memory_order_relaxed) || failed.load(std::memory_order_relaxed)) {
                    return;
                }
                std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= items.size()) {
                    return;
                }
                try {
                    task(items[index]);
                } catch (...) {
                    std::lock_guard lock(mutex);
                    if (!first) {
                        first = std::current_exception();
                    }
                    failed.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    if (first) {
        std::rethrow_exception(first);
    }
}
