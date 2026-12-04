#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace mccleaner {

enum class DecompressStatus : std::uint8_t {
    Ok = 0,
    UnsupportedScheme = 1,
    CustomScheme = 2,
    CorruptData = 3,
    OutputTooLarge = 4,
};

struct DecompressResult {
    DecompressStatus status = DecompressStatus::Ok;
    std::size_t size = 0;
};

// Reusable thread-local or per-worker scratch decompressor context.
class Decompressor {
public:
    Decompressor();
    ~Decompressor();
    Decompressor(const Decompressor&) = delete;
    Decompressor& operator=(const Decompressor&) = delete;

    // Decompresses a chunk payload (after the 5-byte length+scheme header) into `out`.
    // scheme: 1=GZIP, 2=ZLIB, 3=NONE, 4=LZ4Block (lz4-java), 127=CUSTOM.
    DecompressResult decompressChunk(std::uint8_t scheme,
                                     std::span<const std::uint8_t> input,
                                     std::vector<std::uint8_t>& out);

    // Decompresses a gzip-compressed or raw uncompressed NBT file (e.g. level.dat, playerdata/*.dat).
    DecompressResult decompressGzipOrRaw(std::span<const std::uint8_t> input,
                                         std::vector<std::uint8_t>& out);

private:
    void* impl_ = nullptr; // libdeflate_decompressor*
};

// Computes yawkat/lz4-java StreamingXXHash32.asChecksum(): XXH32(data, 0x9747b28c) & 0x0FFFFFFF.
std::uint32_t lz4JavaBlockChecksum(std::span<const std::uint8_t> uncompressed);

} // namespace mccleaner
