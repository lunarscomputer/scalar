#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>

namespace scalar {

class ComputationInterrupted : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/**
 * Compute pi with checkpointing support (Chudnovsky algorithm).
 *
 * The term range [0, terms) is divided into chunks of roughly equal size.
 * After each chunk, the running (P, Q, T) accumulator is saved to a
 * checkpoint file if the interval has elapsed or an interruption was
 * requested.  On resume, the accumulator is restored and computation
 * continues from the next chunk.
 *
 * @param fractional_digits   Requested number of fractional digits.
 * @param parallel            Use parallel binary splitting within chunks.
 * @param checkpoint_path     Path to the checkpoint file.
 * @param checkpoint_interval Save a checkpoint every N chunks
 *                            (0 means only when interrupted).
 * @param resumed_from_checkpoint Set to true if a checkpoint was loaded.
 * @return                    The computed pi string (truncated, not rounded).
 */
std::string compute_pi_checkpointed(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
);

/**
 * Compute pi with checkpointing support (AGM algorithm).
 *
 * The AGM iteration state is saved after each iteration (or every
 * N iterations when interval > 1).
 *
 * @param fractional_digits   Requested number of fractional digits.
 * @param checkpoint_path     Path to the checkpoint file.
 * @param checkpoint_interval Save a checkpoint every N iterations
 *                            (0 means only when interrupted).
 * @param resumed_from_checkpoint Set to true if a checkpoint was loaded.
 * @return                    The computed pi string (truncated, not rounded).
 */
std::string compute_pi_agm_checkpointed(
    std::size_t fractional_digits,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
);

/**
 * Compute pi with checkpointing support in "master" mode.
 *
 * Master is the automatic Chudnovsky pipeline: binary splitting evaluates
 * the series, multiplication dispatch selects the arithmetic method from
 * operand sizes, and parallel splitting is used when requested. It avoids
 * the slower sequential AGM path. Its checkpoints use the Master algorithm
 * identifier so interrupted Master runs remain resumable.
 */
std::string compute_pi_master_checkpointed(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
);

/**
 * Round a previously computed (truncated) pi string to the requested
 * number of fractional digits, using one extra guard digit.
 */
std::string round_pi_string(std::string value, std::size_t digits);

/** Check whether an interruption has been requested (e.g. SIGINT). */
bool checkpoint_interrupted();

/** Request an interruption (intended to be called from a signal handler). */
void checkpoint_request_interruption();

/** Clear any pending interruption request (mainly useful for tests). */
void checkpoint_clear_interruption();

} // namespace scalar

/** Compute pi rounded down to the requested number of fractional digits. */
std::string compute_pi(std::size_t fractional_digits, bool parallel = false);
std::string compute_pi_rounded(std::size_t fractional_digits, bool parallel = false);

/** Independent Gauss-Legendre/AGM pi computation for comparison. */
std::string compute_pi_agm(std::size_t fractional_digits);
std::string compute_pi_agm_rounded(std::size_t fractional_digits);
