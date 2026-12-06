#include "store.hpp"

#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kChunk = 32768;
constexpr std::size_t kInFlight = 32; // bounded per-file pipeline (32 * 32 KiB = 1 MiB)
constexpr std::uint32_t kReadFlag = 0x01;
constexpr std::uint32_t kWriteFlags = 0x02 | 0x08 | 0x10;
constexpr int kMaxTreeDepth = 64;

bool isSafeEntryName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.find('/') != std::string::npos) return false;
    if (name.find('\\') != std::string::npos) return false;
    return name.find('\0') == std::string::npos;
}

[[noreturn]] void throwStatus(const sftp::Reply& reply, const std::string& path) {
    if (reply.type != sftp::kStatus) {
        throw FsError("unexpected sftp reply for " + path, false);
    }
    sftp::Reader reader(reply.body);
    std::uint32_t code = reader.u32();
    std::string message;
    try {
        message = reader.str();
    } catch (const std::exception&) {
    }
    if (message.empty()) {
        message = code == sftp::kNoSuchFile ? "no such file" : "failed";
    }
    throw FsError(path + ": " + message, code == sftp::kNoSuchFile);
}

void expectOk(const sftp::Reply& reply, const std::string& path) {
    if (reply.type == sftp::kStatus) {
        sftp::Reader reader(reply.body);
        if (reader.u32() == sftp::kOk) {
            return;
        }
    }
    throwStatus(reply, path);
}

std::uint32_t statusCode(const sftp::Reply& reply) {
    if (reply.type != sftp::kStatus) {
        return 0xffffffffu;
    }
    sftp::Reader reader(reply.body);
    return reader.u32();
}

Entry readAttrs(sftp::Reader& reader, const std::string& name, const std::string& longName) {
    Entry entry;
    entry.name = name;
    std::uint32_t flags = reader.u32();
    bool hasPermissions = false;
    if (flags & 0x01) {
        entry.size = static_cast<std::int64_t>(reader.u64());
    }
    if (flags & 0x02) {
        reader.u32();
        reader.u32();
    }
    if (flags & 0x04) {
        entry.dir = (reader.u32() & 0170000) == 0040000;
        hasPermissions = true;
    }
    if (flags & 0x08) {
        reader.u32(); // atime
        entry.mtime = reader.u32();
    }
    if (flags & 0x80000000u) {
        std::uint32_t count = reader.u32();
        for (std::uint32_t i = 0; i < count; ++i) {
            reader.str();
            reader.str();
        }
    }
    if (!hasPermissions && !longName.empty()) {
        entry.dir = longName[0] == 'd';
    }
    return entry;
}

fs::path localPath(const std::string& path) {
    return fs::path(std::u8string(path.begin(), path.end()));
}

std::string utf8(const fs::path& path) {
    std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::uint32_t toUnixMtime(fs::file_time_type ftime) {
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    auto secs = std::chrono::duration_cast<std::chrono::seconds>(sctp.time_since_epoch()).count();
    return secs > 0 ? static_cast<std::uint32_t>(secs) : 0u;
}

[[noreturn]] void throwLocal(const std::error_code& error, const std::string& path) {
    throw FsError(path + ": " + error.message(), error == std::errc::no_such_file_or_directory);
}

} // namespace

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string parentPath(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

std::string baseName(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string RemoteStore::open(const std::string& path, std::uint32_t flags) {
    sftp::Writer fields;
    fields.str(path).u32(flags).u32(0);
    sftp::Reply reply = link_->call(sftp::kOpen, fields.bytes());
    if (reply.type != sftp::kHandle) {
        throwStatus(reply, path);
    }
    sftp::Reader reader(reply.body);
    return reader.str();
}

void RemoteStore::close(const std::string& handle) {
    sftp::Writer fields;
    fields.str(handle);
    link_->call(sftp::kClose, fields.bytes());
}

std::vector<Entry> RemoteStore::readDir(const std::string& dir) {
    sftp::Writer openFields;
    openFields.str(dir);
    sftp::Reply opened = link_->call(sftp::kOpenDir, openFields.bytes());
    if (opened.type != sftp::kHandle) {
        throwStatus(opened, dir);
    }
    sftp::Reader handleReader(opened.body);
    std::string handle = handleReader.str();
    std::vector<Entry> entries;
    sftp::Writer readFields;
    readFields.str(handle);
    try {
        for (;;) {
            sftp::Reply reply = link_->call(sftp::kReadDir, readFields.bytes());
            if (reply.type == sftp::kStatus) {
                if (statusCode(reply) == sftp::kEof) {
                    break;
                }
                throwStatus(reply, dir);
            }
            sftp::Reader reader(reply.body);
            std::uint32_t count = reader.u32();
            for (std::uint32_t i = 0; i < count; ++i) {
                std::string name = reader.str();
                std::string longName = reader.str();
                Entry entry = readAttrs(reader, name, longName);
                if (isSafeEntryName(name)) {
                    entries.push_back(std::move(entry));
                }
            }
        }
    } catch (...) {
        try { close(handle); } catch (...) {}
        throw;
    }
    close(handle);
    return entries;
}

Entry RemoteStore::stat(const std::string& path) {
    sftp::Writer fields;
    fields.str(path);
    sftp::Reply reply = link_->call(sftp::kStat, fields.bytes());
    if (reply.type != sftp::kAttrs) {
        throwStatus(reply, path);
    }
    sftp::Reader reader(reply.body);
    return readAttrs(reader, baseName(path), "");
}

std::vector<std::uint8_t> RemoteStore::readRange(const std::string& path, std::uint64_t offset, std::uint32_t maxLen) {
    std::string handle = open(path, kReadFlag);
    std::vector<std::uint8_t> out;
    out.reserve(maxLen);
    try {
        std::uint64_t pos = offset;
        while (out.size() < maxLen) {
            std::uint32_t ask = std::min<std::uint32_t>(kChunk, maxLen - static_cast<std::uint32_t>(out.size()));
            sftp::Writer fields;
            fields.str(handle).u64(pos).u32(ask);
            sftp::Reply reply = link_->call(sftp::kRead, fields.bytes());
            if (reply.type == sftp::kData) {
                sftp::Reader reader(reply.body);
                std::string chunk = reader.str();
                if (chunk.empty()) {
                    break;
                }
                out.insert(out.end(), chunk.begin(), chunk.end());
                pos += chunk.size();
            } else if (statusCode(reply) == sftp::kEof) {
                break;
            } else {
                throwStatus(reply, path);
            }
        }
    } catch (...) {
        close(handle);
        throw;
    }
    close(handle);
    return out;
}

std::vector<std::uint8_t> RemoteStore::readFile(const std::string& path) {
    std::uint64_t size = static_cast<std::uint64_t>(std::max<std::int64_t>(0, stat(path).size));
    if (size == 0) {
        return {};
    }
    std::string handle = open(path, kReadFlag);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size), 0u);
    std::uint64_t got = 0;
    std::deque<std::pair<std::uint64_t, std::future<sftp::Reply>>> inFlight;
    std::uint64_t nextOffset = 0;
    auto issue = [&] {
        sftp::Writer fields;
        fields.str(handle).u64(nextOffset).u32(kChunk);
        inFlight.emplace_back(nextOffset, link_->send(sftp::kRead, fields.bytes()));
        nextOffset += kChunk;
    };
    try {
        while (nextOffset < size && inFlight.size() < kInFlight) {
            issue();
        }
        while (!inFlight.empty()) {
            auto [offset, future] = std::move(inFlight.front());
            inFlight.pop_front();
            sftp::Reply reply = future.get();
            if (reply.type == sftp::kData) {
                sftp::Reader reader(reply.body);
                std::string chunk = reader.str();
                std::uint64_t want = std::min<std::uint64_t>(kChunk, size - offset);
                std::uint64_t pos = offset;
                while (true) {
                    std::uint64_t take = std::min<std::uint64_t>(chunk.size(), size - pos);
                    if (take > 0) {
                        std::memcpy(data.data() + pos, chunk.data(), static_cast<std::size_t>(take));
                    }
                    got += take;
                    pos += take;
                    if (pos >= offset + want || chunk.empty()) {
                        break;
                    }
                    sftp::Writer more;
                    more.str(handle).u64(pos).u32(static_cast<std::uint32_t>(offset + want - pos));
                    sftp::Reply extra = link_->call(sftp::kRead, more.bytes());
                    if (extra.type != sftp::kData) {
                        break;
                    }
                    sftp::Reader extraReader(extra.body);
                    chunk = extraReader.str();
                }
            } else if (statusCode(reply) != sftp::kEof) {
                throwStatus(reply, path);
            }
            if (nextOffset < size) {
                issue();
            }
        }
    } catch (...) {
        for (auto& pending : inFlight) {
            try { pending.second.get(); } catch (...) {}
        }
        close(handle);
        throw;
    }
    close(handle);
    data.resize(static_cast<std::size_t>(std::min<std::uint64_t>(got, size)));
    return data;
}

void RemoteStore::writeFile(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::string handle = open(path, kWriteFlags);
    std::deque<std::future<sftp::Reply>> inFlight;
    std::exception_ptr error;
    auto settle = [&] {
        try {
            expectOk(inFlight.front().get(), path);
        } catch (...) {
            if (!error) error = std::current_exception();
        }
        inFlight.pop_front();
    };
    const char* ptr = reinterpret_cast<const char*>(data.data());
    try {
        for (std::size_t offset = 0; offset < data.size() && !error; offset += kChunk) {
            std::size_t len = std::min<std::size_t>(kChunk, data.size() - offset);
            sftp::Writer fields;
            fields.str(handle).u64(offset).str(std::string_view(ptr + offset, len));
            inFlight.push_back(link_->send(sftp::kWrite, fields.bytes()));
            if (inFlight.size() >= kInFlight) {
                settle();
            }
        }
    } catch (...) {
        if (!error) error = std::current_exception();
    }
    while (!inFlight.empty()) {
        settle();
    }
    sftp::Writer fields;
    fields.str(handle);
    sftp::Reply closed = link_->call(sftp::kClose, fields.bytes());
    if (error) {
        std::rethrow_exception(error);
    }
    expectOk(closed, path);
}

void RemoteStore::remove(const std::string& path) {
    sftp::Writer fields;
    fields.str(path);
    sftp::Reply removed = link_->call(sftp::kRemove, fields.bytes());
    std::uint32_t code = statusCode(removed);
    if (code == sftp::kOk || code == sftp::kNoSuchFile) {
        return;
    }
    throwStatus(removed, path);
}

void RemoteStore::rename(const std::string& from, const std::string& to) {
    sftp::Writer fields;
    fields.str(from).str(to);
    expectOk(link_->call(sftp::kRename, fields.bytes()), to);
}

void RemoteStore::replace(const std::string& from, const std::string& to, bool hasTrashBackup) {
    if (link_->posixRename()) {
        sftp::Writer fields;
        fields.str("posix-rename@openssh.com").str(from).str(to);
        expectOk(link_->call(sftp::kExtended, fields.bytes()), to);
        return;
    }
    if (!hasTrashBackup) {
        throw FsError("SFTP server does not support posix-rename@openssh.com; enable Trash backup before overwriting " + to, false);
    }
    remove(to);
    rename(from, to);
}

void RemoteStore::mkdirAll(const std::string& dir) {
    if (dir.empty() || dir == "/" || dir == ".") return;
    std::vector<std::string> parts;
    std::string cur = dir;
    while (!cur.empty() && cur != "/" && cur != ".") {
        parts.push_back(cur);
        std::string next = parentPath(cur);
        if (next == cur) break;
        cur = next;
    }
    std::reverse(parts.begin(), parts.end());
    for (const auto& p : parts) {
        sftp::Writer fields;
        fields.str(p).u32(0);
        sftp::Reply reply = link_->call(sftp::kMkdir, fields.bytes());
        if (statusCode(reply) != sftp::kOk) {
            // Verify directory already exists (OpenSSH returns kFailure for existing dir).
            Entry existing = stat(p);
            if (!existing.dir) {
                throwStatus(reply, p);
            }
        }
    }
}

void RemoteStore::removeDirRecursive(const std::string& dir) {
    std::function<void(const std::string&, int)> removeTree = [&](const std::string& path, int depth) {
        if (depth > kMaxTreeDepth) {
            throw std::runtime_error(path + ": directory tree too deep");
        }
        std::vector<Entry> entries;
        try {
            entries = readDir(path);
        } catch (const FsError& e) {
            if (e.notFound) return;
            throw;
        }
        for (const auto& e : entries) {
            std::string child = joinPath(path, e.name);
            if (e.dir) {
                removeTree(child, depth + 1);
            } else {
                remove(child);
            }
        }
        sftp::Writer fields;
        fields.str(path);
        sftp::Reply reply = link_->call(sftp::kRmdir, fields.bytes());
        std::uint32_t code = statusCode(reply);
        if (code != sftp::kOk && code != sftp::kNoSuchFile) {
            throwStatus(reply, path);
        }
    };
    removeTree(dir, 0);
}

std::vector<Entry> LocalStore::readDir(const std::string& dir) {
    std::error_code ec;
    fs::directory_iterator it(localPath(dir), ec);
    if (ec) {
        throwLocal(ec, dir);
    }
    std::vector<Entry> out;
    for (const auto& de : it) {
        Entry e;
        e.name = utf8(de.path().filename());
        std::error_code sec;
        e.dir = de.is_directory(sec);
        if (!e.dir) {
            e.size = static_cast<std::int64_t>(de.file_size(sec));
        }
        auto wt = de.last_write_time(sec);
        if (!sec) {
            e.mtime = toUnixMtime(wt);
        }
        out.push_back(std::move(e));
    }
    return out;
}

Entry LocalStore::stat(const std::string& path) {
    std::error_code ec;
    fs::path p = localPath(path);
    auto st = fs::status(p, ec);
    if (ec || !fs::exists(st)) {
        throw FsError(path + ": not found", true);
    }
    Entry e;
    e.name = baseName(path);
    e.dir = fs::is_directory(st);
    if (!e.dir) {
        e.size = static_cast<std::int64_t>(fs::file_size(p, ec));
    }
    std::error_code tec;
    auto wt = fs::last_write_time(p, tec);
    if (!tec) {
        e.mtime = toUnixMtime(wt);
    }
    return e;
}

std::vector<std::uint8_t> LocalStore::readRange(const std::string& path, std::uint64_t offset, std::uint32_t maxLen) {
    std::ifstream in(localPath(path), std::ios::binary);
    if (!in) {
        throw FsError(path + ": could not open for read", false);
    }
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    std::vector<std::uint8_t> buf(maxLen);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(maxLen));
    std::streamsize got = in.gcount();
    buf.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, got)));
    return buf;
}

std::vector<std::uint8_t> LocalStore::readFile(const std::string& path) {
    std::ifstream in(localPath(path), std::ios::binary | std::ios::ate);
    if (!in) {
        throw FsError(path + ": could not open for read", false);
    }
    std::streamoff sz = in.tellg();
    if (sz <= 0) {
        return {};
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

void LocalStore::writeFile(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream out(localPath(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        throw FsError(path + ": could not open for write", false);
    }
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    out.flush();
    if (!out) {
        throw FsError(path + ": write failed", false);
    }
}

void LocalStore::remove(const std::string& path) {
    std::error_code ec;
    fs::remove(localPath(path), ec);
    if (ec) {
        throwLocal(ec, path);
    }
}

void LocalStore::rename(const std::string& from, const std::string& to) {
    std::error_code ec;
    fs::rename(localPath(from), localPath(to), ec);
    if (ec) {
        throwLocal(ec, to);
    }
}

void LocalStore::replace(const std::string& from, const std::string& to, bool) {
    rename(from, to);
}

void LocalStore::mkdirAll(const std::string& dir) {
    std::error_code ec;
    fs::create_directories(localPath(dir), ec);
    if (ec) {
        throwLocal(ec, dir);
    }
}

void LocalStore::removeDirRecursive(const std::string& dir) {
    std::error_code ec;
    fs::remove_all(localPath(dir), ec);
}
