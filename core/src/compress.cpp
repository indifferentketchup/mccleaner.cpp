#include "mccleaner/compress.hpp"

#include "libdeflate.h"
#include "lz4.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#include <algorithm>
#include <cstring>

namespace mccleaner {

namespace {

constexpr std::size_t kInitialOutCap = 256u * 1024u;
constexpr std::size_t kMaxOutBytes = 64u * 1024u * 1024u; // 64 MiB cap (Eternia level.dat is 8 MiB)
constexpr std::uint32_t kLz4JavaSeed = 0x9747b28cu;
constexpr std::uint32_t kLz4JavaChecksumMask = 0x0FFFFFFFu;
constexpr std::uint8_t kLz4MethodRaw = 0x10u;
constexpr std::uint8_t kLz4MethodLz4 = 0x20u;

std::uint32_t readU32LE(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

DecompressResult decompressDeflateFamily(libdeflate_decompressor* d,
                                         bool isGzip,
                                         std::span<const std::uint8_t> input,
                                         std::vector<std::uint8_t>& out) {
    if (!d || input.empty()) {
        return {DecompressStatus::CorruptData, 0};
    }
    std::size_t cap = std::max<std::size_t>(out.capacity(), std::max(kInitialOutCap, input.size() * 6u));
    if (cap > kMaxOutBytes) {
        cap = kMaxOutBytes;
    }
    for (;;) {
        out.resize(cap);
        std::size_t actual = 0;
        enum libdeflate_result r = isGzip
            ? libdeflate_gzip_decompress(d, input.data(), input.size(), out.data(), out.size(), &actual)
            : libdeflate_zlib_decompress(d, input.data(), input.size(), out.data(), out.size(), &actual);
        if (r == LIBDEFLATE_SUCCESS) {
            out.resize(actual);
            return {DecompressStatus::Ok, actual};
        }
        if (r == LIBDEFLATE_INSUFFICIENT_SPACE) {
            if (cap >= kMaxOutBytes) {
                out.clear();
                return {DecompressStatus::OutputTooLarge, 0};
            }
            cap = std::min(cap * 2u, kMaxOutBytes);
            continue;
        }
        out.clear();
        return {DecompressStatus::CorruptData, 0};
    }
}

DecompressResult decompressLz4JavaBlocks(std::span<const std::uint8_t> input,
                                         std::vector<std::uint8_t>& out) {
    static constexpr char kMagic[8] = {'L', 'Z', '4', 'B', 'l', 'o', 'c', 'k'};
    out.clear();
    std::size_t pos = 0;
    while (pos < input.size()) {
        if (input.size() - pos < 21u) {
            out.clear();
            return {DecompressStatus::CorruptData, 0};
        }
        if (std::memcmp(input.data() + pos, kMagic, 8) != 0) {
            out.clear();
            return {DecompressStatus::CorruptData, 0};
        }
        std::uint8_t token = input[pos + 8];
        std::uint8_t method = token & 0xF0u;
        std::uint32_t compLen = readU32LE(input.data() + pos + 9);
        std::uint32_t decompLen = readU32LE(input.data() + pos + 13);
        std::uint32_t expectedCheck = readU32LE(input.data() + pos + 17);
        pos += 21u;

        if (method != kLz4MethodRaw && method != kLz4MethodLz4) {
            out.clear();
            return {DecompressStatus::CorruptData, 0};
        }
        if (compLen == 0 && decompLen == 0) {
            break;
        }
        if (compLen > input.size() - pos) {
            out.clear();
            return {DecompressStatus::CorruptData, 0};
        }
        if (decompLen > kMaxOutBytes || out.size() > kMaxOutBytes - decompLen) {
            out.clear();
            return {DecompressStatus::OutputTooLarge, 0};
        }

        std::size_t outStart = out.size();
        out.resize(outStart + decompLen);
        if (method == kLz4MethodRaw) {
            if (compLen != decompLen) {
                out.clear();
                return {DecompressStatus::CorruptData, 0};
            }
            std::memcpy(out.data() + outStart, input.data() + pos, decompLen);
        } else {
            int n = LZ4_decompress_safe(
                reinterpret_cast<const char*>(input.data() + pos),
                reinterpret_cast<char*>(out.data() + outStart),
                static_cast<int>(compLen),
                static_cast<int>(decompLen));
            if (n != static_cast<int>(decompLen)) {
                out.clear();
                return {DecompressStatus::CorruptData, 0};
            }
        }
        pos += compLen;

        std::uint32_t actualCheck = lz4JavaBlockChecksum({out.data() + outStart, decompLen});
        if (actualCheck != expectedCheck) {
            out.clear();
            return {DecompressStatus::CorruptData, 0};
        }
    }
    return {DecompressStatus::Ok, out.size()};
}

} // namespace

std::uint32_t lz4JavaBlockChecksum(std::span<const std::uint8_t> uncompressed) {
    return static_cast<std::uint32_t>(XXH32(uncompressed.data(), uncompressed.size(), kLz4JavaSeed)) &
           kLz4JavaChecksumMask;
}

Decompressor::Decompressor() {
    impl_ = libdeflate_alloc_decompressor();
}

Decompressor::~Decompressor() {
    if (impl_) {
        libdeflate_free_decompressor(static_cast<libdeflate_decompressor*>(impl_));
        impl_ = nullptr;
    }
}

DecompressResult Decompressor::decompressChunk(std::uint8_t scheme,
                                               std::span<const std::uint8_t> input,
                                               std::vector<std::uint8_t>& out) {
    auto* d = static_cast<libdeflate_decompressor*>(impl_);
    switch (scheme) {
    case 1:
        return decompressDeflateFamily(d, true, input, out);
    case 2:
        return decompressDeflateFamily(d, false, input, out);
    case 3:
        if (input.size() > kMaxOutBytes) {
            return {DecompressStatus::OutputTooLarge, 0};
        }
        out.assign(input.begin(), input.end());
        return {DecompressStatus::Ok, out.size()};
    case 4:
        return decompressLz4JavaBlocks(input, out);
    case 127:
        out.clear();
        return {DecompressStatus::CustomScheme, 0};
    default:
        out.clear();
        return {DecompressStatus::UnsupportedScheme, 0};
    }
}

DecompressResult Decompressor::decompressGzipOrRaw(std::span<const std::uint8_t> input,
                                                   std::vector<std::uint8_t>& out) {
    if (input.size() >= 2 && input[0] == 0x1Fu && input[1] == 0x8Bu) {
        return decompressDeflateFamily(static_cast<libdeflate_decompressor*>(impl_), true, input, out);
    }
    if (input.size() > kMaxOutBytes) {
        return {DecompressStatus::OutputTooLarge, 0};
    }
    out.assign(input.begin(), input.end());
    return {DecompressStatus::Ok, out.size()};
}

} // namespace mccleaner
