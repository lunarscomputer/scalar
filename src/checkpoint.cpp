#include "checkpoint.hpp"

#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef __has_include
#if __has_include(<filesystem>)
#include <filesystem>
namespace fs = std::filesystem;
#endif
#endif

namespace scalar {

namespace {

// Serialized sizes (no padding), distinct from sizeof(CheckpointHeader).
constexpr std::size_t SERIALIZED_HEADER_SIZE = 8 + 4 + 4 + 8 + 8 + 1 + 1;
constexpr std::size_t SERIALIZED_COMMON_PAYLOAD_SIZE = 8 + 8;

// ---------------------------------------------------------------------------
// Little-endian helpers
// ---------------------------------------------------------------------------

void write_u8(std::vector<std::uint8_t>& buf, std::uint8_t v) {
    buf.push_back(v);
}

void write_u32le(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

void write_u64le(std::vector<std::uint8_t>& buf, std::uint64_t v) {
    for (int i = 0; i < 8; ++i)
        buf.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

std::uint8_t read_u8(const std::uint8_t*& p) {
    return *p++;
}

std::uint32_t read_u32le(const std::uint8_t*& p) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
        v |= static_cast<std::uint32_t>(*p++) << (8 * i);
    return v;
}

std::uint64_t read_u64le(const std::uint8_t*& p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v |= static_cast<std::uint64_t>(*p++) << (8 * i);
    return v;
}

// ---------------------------------------------------------------------------
// CRC32 (ISO 3309, same as zlib)
// ---------------------------------------------------------------------------

std::uint32_t crc32_compute(const std::uint8_t* data, std::size_t len) {
    static std::uint32_t table[256];
    static bool initialized = false;
    if (!initialized) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        initialized = true;
    }
    std::uint32_t crc = 0xFFFFFFFFUL;
    for (std::size_t i = 0; i < len; ++i)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFUL;
}

// ---------------------------------------------------------------------------
// BigInt serialization
// ---------------------------------------------------------------------------

void write_bigint(std::vector<std::uint8_t>& buf, const BigInt& value) {
    const auto& limbs = value.magnitude_limbs();
    write_u64le(buf, static_cast<std::uint64_t>(limbs.size()));
    for (auto limb : limbs)
        write_u32le(buf, limb);
    write_u8(buf, value.is_negative() ? 1 : 0);
}

void write_split_stack(
    std::vector<std::uint8_t>& buf,
    const std::vector<CheckpointSplitPartial>& stack
) {
    write_u64le(buf, static_cast<std::uint64_t>(stack.size()));
    for (const auto& partial : stack) {
        write_u64le(buf, partial.rank);
        write_bigint(buf, partial.P);
        write_bigint(buf, partial.Q);
        write_bigint(buf, partial.T);
    }
}

BigInt read_bigint(const std::uint8_t*& p, const std::uint8_t* end) {
    if (static_cast<std::size_t>(end - p) < 8)
        throw std::runtime_error("checkpoint: truncated BigInt limb count");
    std::uint64_t limb_count = read_u64le(p);
    // Sanity limit: no single value should exceed 1 GiB of limbs.
    if (limb_count > (1ull << 28))
        throw std::runtime_error("checkpoint: BigInt limb count is implausibly large");
    std::size_t needed = static_cast<std::size_t>(limb_count) * 4 + 1;
    if (static_cast<std::size_t>(end - p) < needed)
        throw std::runtime_error("checkpoint: truncated BigInt limbs");
    std::vector<BigInt::Limb> limbs;
    limbs.reserve(limb_count);
    for (std::uint64_t i = 0; i < limb_count; ++i)
        limbs.push_back(read_u32le(p));
    bool negative = read_u8(p) != 0;
    BigInt result = BigInt::from_limbs(std::move(limbs));
    if (negative && !result.is_zero())
        result.negate();
    return result;
}

std::vector<CheckpointSplitPartial> read_split_stack(
    const std::uint8_t*& p,
    const std::uint8_t* end
) {
    if (static_cast<std::size_t>(end - p) < 8)
        throw std::runtime_error("checkpoint: truncated split-stack count");
    const std::uint64_t count = read_u64le(p);
    if (count > static_cast<std::size_t>(end - p) / 35)
        throw std::runtime_error("checkpoint: implausible split-stack count");
    std::vector<CheckpointSplitPartial> stack;
    stack.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        if (static_cast<std::size_t>(end - p) < 8)
            throw std::runtime_error("checkpoint: truncated split-stack rank");
        CheckpointSplitPartial partial;
        partial.rank = read_u64le(p);
        partial.P = read_bigint(p, end);
        partial.Q = read_bigint(p, end);
        partial.T = read_bigint(p, end);
        stack.push_back(std::move(partial));
    }
    return stack;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// default_checkpoint_path
// ---------------------------------------------------------------------------

std::string default_checkpoint_path(const std::string& output_path) {
    if (output_path.empty())
        return "./scalar-checkpoint.ckpt";
    return output_path + ".ckpt";
}

// ---------------------------------------------------------------------------
// write_checkpoint
// ---------------------------------------------------------------------------

bool write_checkpoint(
    const std::string& path,
    const CheckpointHeader& header,
    const CheckpointPayload& payload
) {
    // Serialize everything into a memory buffer first.
    std::vector<std::uint8_t> buf;

    // Header
    write_u64le(buf, header.magic);
    write_u32le(buf, header.version);
    write_u32le(buf, header.algorithm);
    write_u64le(buf, header.fractional_digits);
    write_u64le(buf, header.guard_digits);
    write_u8(buf, header.parallel);
    write_u8(buf, header.round_nearest);

    // Common payload fields.
    write_u64le(buf, payload.parallel_depth);
    write_u64le(buf, payload.guard_digits);

    // Algorithm-specific payload
    std::uint32_t algorithm = header.algorithm;

    if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Chudnovsky)) {
        write_u64le(buf, payload.chunk_size);
        write_u64le(buf, payload.total_chunks);
        write_u64le(buf, payload.next_chunk);
        write_bigint(buf, payload.P);
        write_bigint(buf, payload.Q);
        write_bigint(buf, payload.T);
        write_split_stack(buf, payload.chunk_stack);
    } else if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Agm)) {
        write_u64le(buf, payload.iteration);
        write_bigint(buf, payload.a_raw);
        write_bigint(buf, payload.b_raw);
        write_bigint(buf, payload.t_raw);
        write_bigint(buf, payload.weight_raw);
    } else if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Master)) {
        write_u64le(buf, payload.master_phase);
        // Chudnovsky field set.
        write_u64le(buf, payload.chunk_size);
        write_u64le(buf, payload.total_chunks);
        write_u64le(buf, payload.next_chunk);
        write_bigint(buf, payload.P);
        write_bigint(buf, payload.Q);
        write_bigint(buf, payload.T);
        write_split_stack(buf, payload.chunk_stack);
    } else {
        return false; // Unknown algorithm
    }

    // CRC32 over everything written so far
    std::uint32_t crc = crc32_compute(buf.data(), buf.size());
    write_u32le(buf, crc);

    // Determine temporary path in the same directory as the target.
    std::string tmp_path;
#ifdef __has_include
#if __has_include(<filesystem>)
    try {
        fs::path p(path);
        fs::path dir = p.parent_path();
        if (dir.empty()) dir = ".";
        tmp_path = (dir / (p.filename().string() + ".tmp")).string();
    } catch (...) {
        tmp_path = path + ".tmp";
    }
#else
    tmp_path = path + ".tmp";
#endif
#else
    tmp_path = path + ".tmp";
#endif

    auto discard_tmp = [&tmp_path]() {
        std::error_code ec;
#ifdef __has_include
#if __has_include(<filesystem>)
        fs::remove(tmp_path, ec);
#else
        std::remove(tmp_path.c_str());
#endif
#else
        std::remove(tmp_path.c_str());
#endif
        (void)ec;
    };

    // Write to temporary file.
    {
        std::ofstream out(tmp_path, std::ios::binary);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(buf.data()),
                  static_cast<std::streamsize>(buf.size()));
        out.flush();
        if (!out) {
            discard_tmp();
            return false;
        }
    }

#ifndef _WIN32
    // Persist the temporary file before publishing its name.
    {
        const int fd = ::open(tmp_path.c_str(), O_RDONLY);
        if (fd < 0) {
            discard_tmp();
            return false;
        }
        const bool synced = ::fsync(fd) == 0;
        const bool closed = ::close(fd) == 0;
        if (!synced || !closed) {
            discard_tmp();
            return false;
        }
    }
#endif

    // Atomically rename over the target.
    try {
#ifdef __has_include
#if __has_include(<filesystem>)
        fs::rename(tmp_path, path);
#else
        if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
            discard_tmp();
            return false;
        }
#endif
#else
        if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
            discard_tmp();
            return false;
        }
#endif
    } catch (...) {
        discard_tmp();
        return false;
    }

#ifndef _WIN32
    // Persist the directory entry created by the rename as well.
    std::string directory = ".";
    const auto slash = path.find_last_of('/');
    if (slash != std::string::npos)
        directory = slash == 0 ? "/" : path.substr(0, slash);
    const int dir_fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (dir_fd < 0)
        return false;
    const bool dir_synced = ::fsync(dir_fd) == 0;
    const bool dir_closed = ::close(dir_fd) == 0;
    if (!dir_synced || !dir_closed)
        return false;
#endif
    return true;
}

// ---------------------------------------------------------------------------
// load_checkpoint
// ---------------------------------------------------------------------------

CheckpointLoadResult load_checkpoint(
    const std::string& path,
    std::int64_t expected_algorithm,
    std::uint64_t expected_digits,
    std::int64_t expected_parallel_depth,
    std::uint64_t expected_guard
) {
    CheckpointLoadResult result;

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        result.found = false;
        return result;
    }
    result.found = true;

    // Read entire file into memory.
    std::vector<std::uint8_t> buf(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>()
    );
    if (buf.empty()) {
        result.error = "checkpoint file is empty";
        return result;
    }

    const std::uint8_t* p = buf.data();
    const std::uint8_t* end = buf.data() + buf.size();

    // Minimum size: serialized header without payload + CRC.
    if (buf.size() < SERIALIZED_HEADER_SIZE + SERIALIZED_COMMON_PAYLOAD_SIZE + 4) {
        result.error = "checkpoint file is too small";
        return result;
    }

    CheckpointHeader header;
    header.magic = read_u64le(p);
    header.version = read_u32le(p);
    header.algorithm = read_u32le(p);
    header.fractional_digits = read_u64le(p);
    header.guard_digits = read_u64le(p);
    header.parallel = read_u8(p);
    header.round_nearest = read_u8(p);

    // Validate magic.
    if (header.magic != CHECKPOINT_MAGIC) {
        result.error = "checkpoint: invalid magic number";
        return result;
    }

    // Validate version.
    if (header.version != CHECKPOINT_FORMAT_VERSION) {
        result.error = "checkpoint: unsupported format version";
        return result;
    }

    // Validate CRC32.
    std::size_t crc_offset = buf.size() - 4;
    std::uint32_t stored_crc = 0;
    {
        const std::uint8_t* crc_ptr = buf.data() + crc_offset;
        stored_crc = read_u32le(crc_ptr);
    }
    std::uint32_t computed_crc = crc32_compute(buf.data(), crc_offset);
    if (stored_crc != computed_crc) {
        result.error = "checkpoint: CRC32 mismatch (file may be corrupted)";
        return result;
    }

    result.header = header;

    // Read algorithm-specific payload.
    CheckpointPayload payload;
    std::uint32_t algorithm = header.algorithm;

    try {
        payload.parallel_depth = read_u64le(p);
        payload.guard_digits = read_u64le(p);

        if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Chudnovsky)) {
            payload.chunk_size = read_u64le(p);
            payload.total_chunks = read_u64le(p);
            payload.next_chunk = read_u64le(p);
            payload.P = read_bigint(p, end);
            payload.Q = read_bigint(p, end);
            payload.T = read_bigint(p, end);
            payload.chunk_stack = read_split_stack(p, end);
        } else if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Agm)) {
            payload.iteration = read_u64le(p);
            payload.a_raw = read_bigint(p, end);
            payload.b_raw = read_bigint(p, end);
            payload.t_raw = read_bigint(p, end);
            payload.weight_raw = read_bigint(p, end);
        } else if (algorithm == static_cast<std::uint32_t>(CheckpointAlgorithm::Master)) {
            payload.master_phase = read_u64le(p);
            // Chudnovsky field set.
            payload.chunk_size = read_u64le(p);
            payload.total_chunks = read_u64le(p);
            payload.next_chunk = read_u64le(p);
            payload.P = read_bigint(p, end);
            payload.Q = read_bigint(p, end);
            payload.T = read_bigint(p, end);
            payload.chunk_stack = read_split_stack(p, end);
        } else {
            result.error = "checkpoint: unknown algorithm identifier";
            return result;
        }
    } catch (const std::exception& e) {
        result.error = std::string("checkpoint: failed to read payload: ") + e.what();
        return result;
    }

    // Verify we consumed exactly the right amount (excluding CRC).
    if (p != buf.data() + crc_offset) {
        result.error = "checkpoint: payload size mismatch";
        return result;
    }

    // The file is structurally complete and parseable only now.
    result.valid = true;
    result.payload = std::move(payload);

    // Compatibility checks.
    if (expected_algorithm >= 0 &&
        static_cast<std::int64_t>(header.algorithm) != expected_algorithm) {
        result.compatible = false;
        result.error = "checkpoint: algorithm mismatch";
        return result;
    }

    if (expected_digits != 0 && header.fractional_digits != expected_digits) {
        result.compatible = false;
        result.error = "checkpoint: requested digits do not match";
        return result;
    }

    if (expected_parallel_depth >= 0 &&
        result.payload.parallel_depth != static_cast<std::uint64_t>(expected_parallel_depth)) {
        result.compatible = false;
        result.error = "checkpoint: parallel configuration does not match";
        return result;
    }

    if (expected_guard != 0 && result.payload.guard_digits != expected_guard) {
        result.compatible = false;
        result.error = "checkpoint: guard digits do not match";
        return result;
    }

    result.compatible = true;
    return result;
}

// ---------------------------------------------------------------------------
// remove_checkpoint
// ---------------------------------------------------------------------------

void remove_checkpoint(const std::string& path) {
    std::error_code ec;
#ifdef __has_include
#if __has_include(<filesystem>)
    fs::remove(path, ec);
#else
    std::remove(path.c_str());
#endif
#else
    std::remove(path.c_str());
#endif
    (void)ec;
}

} // namespace scalar
