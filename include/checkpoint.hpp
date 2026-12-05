#pragma once

#include "bigint.hpp"

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <system_error>

namespace scalar {

/**
 * Checkpoint format version.  Increment whenever the on-disk layout
 * or the set of saved fields changes.
 */
constexpr std::uint32_t CHECKPOINT_FORMAT_VERSION = 3;

/**
 * Magic bytes identifying a Scalar checkpoint file.
 */
constexpr std::uint64_t CHECKPOINT_MAGIC = 0x5343414C41524331ULL; // "SCALARC1"

/**
 * Algorithm identifiers stored in checkpoints.
 */
enum class CheckpointAlgorithm : std::uint32_t {
    Chudnovsky = 0,
    Agm = 1,
    Master = 2,
};

/**
 * Phase of the Master pipeline stored in a Master checkpoint.
 *
 * Master is the Chudnovsky pipeline under a distinct checkpoint identifier.
 */
enum class MasterPhase : std::uint64_t {
    ChudnovskySplit = 0,
};

struct CheckpointSplitPartial {
    std::uint64_t rank = 0;
    BigInt P;
    BigInt Q;
    BigInt T;
};

/**
 * Header common to every checkpoint file, stored little-endian.
 * All multi-byte integer fields are little-endian.
 */
struct CheckpointHeader {
    std::uint64_t magic;              // CHECKPOINT_MAGIC
    std::uint32_t version;            // CHECKPOINT_FORMAT_VERSION
    std::uint32_t algorithm;          // CheckpointAlgorithm
    std::uint64_t fractional_digits;  // Requested precision
    std::uint64_t guard_digits;       // Guard digits used
    std::uint8_t  parallel;           // 0 or 1
    std::uint8_t  round_nearest;      // 0 or 1
    // Followed by algorithm-specific payload, then a 32-bit CRC32.
};

/**
 * Algorithm-agnostic checkpoint payload.  For Chudnovsky this holds the
 * running (P, Q, T) accumulator and chunk progress.  For AGM it holds
 * the iteration state.
 */
struct CheckpointPayload {
    // Common configuration used to reproduce the exact computation.
    std::uint64_t parallel_depth = 0;       // Chudnovsky binary-split depth (0 = serial)
    std::uint64_t guard_digits = 0;         // Guard digits used by the algorithm

    // Chudnovsky fields (valid when algorithm == Chudnovsky):
    std::uint64_t chunk_size = 0;          // Terms per chunk
    std::uint64_t total_chunks = 0;        // Total number of chunks
    std::uint64_t next_chunk = 0;          // Index of next chunk to compute
    BigInt P;                               // Running product of p values
    BigInt Q;                               // Running product of q values
    BigInt T;                               // Running accumulator for t
    std::vector<CheckpointSplitPartial> chunk_stack;

    // AGM fields (valid when algorithm == Agm):
    std::uint64_t iteration = 0;           // Current iteration index
    BigInt a_raw;                           // FixedPoint a.raw
    BigInt b_raw;                           // FixedPoint b.raw
    BigInt t_raw;                           // FixedPoint t.raw
    BigInt weight_raw;                      // FixedPoint weight.raw

    // Master fields (valid when algorithm == Master):
    // Only serialized for Master checkpoints; Chudnovsky/AGM checkpoint
    // layouts do not contain this field.
    std::uint64_t master_phase = 0;        // MasterPhase
};

/**
 * Result of a checkpoint load operation.
 */
struct CheckpointLoadResult {
    bool found = false;           // A checkpoint file exists
    bool valid = false;           // Checkpoint passed validation
    bool compatible = false;      // Parameters match the current request
    CheckpointHeader header;      // Parsed header (valid only when valid)
    CheckpointPayload payload;    // Valid only if found && valid && compatible
    std::string error;            // Human-readable error message
};

/**
 * Write a checkpoint atomically.
 *
 * The data is serialized to a temporary file in the same directory,
 * then renamed over the target path so a crash during writing cannot
 * destroy a previously valid checkpoint.
 *
 * @param path         Target checkpoint file path.
 * @param header       Checkpoint header fields.
 * @param payload      Algorithm-specific payload to serialize.
 * @return             true on success, false on failure.
 */
bool write_checkpoint(
    const std::string& path,
    const CheckpointHeader& header,
    const CheckpointPayload& payload
);

/**
 * Load and validate a checkpoint.
 *
 * Performs magic/version/CRC checks and returns a structured result.
 * Does not throw on missing or corrupt files; instead reports via
 * the result struct.
 *
 * @param path         Checkpoint file path.
 * @param expected_algorithm      Algorithm to validate against (or -1 to skip).
 * @param expected_digits         Requested digits to validate against (or 0 to skip).
 * @param expected_parallel_depth Binary-split depth to validate (or -1 to skip).
 * @param expected_guard          Guard digits to validate (or 0 to skip).
 * @return             Load result with found/valid/compatible flags.
 */
CheckpointLoadResult load_checkpoint(
    const std::string& path,
    std::int64_t expected_algorithm = -1,
    std::uint64_t expected_digits = 0,
    std::int64_t expected_parallel_depth = -1,
    std::uint64_t expected_guard = 0
);

/**
 * Remove a checkpoint file, ignoring errors if it does not exist.
 */
void remove_checkpoint(const std::string& path);

/**
 * Compute the default checkpoint path from an output path.
 * If output_path is empty, returns "./scalar-checkpoint.ckpt".
 * Otherwise returns output_path + ".ckpt".
 */
std::string default_checkpoint_path(const std::string& output_path);

} // namespace scalar
