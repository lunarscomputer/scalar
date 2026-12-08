#include "pi.hpp"
#include "checkpoint.hpp"

#include "bigint.hpp"
#include "fixed_point.hpp"
#include "parallel_control.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

struct Split { BigInt p, q, t; };

Split merge_splits(const Split& left, const Split& right) {
    return {left.p * right.p, left.q * right.q,
            left.t * right.q + left.p * right.t};
}

Split collapse_split_stack(
    const std::vector<scalar::CheckpointSplitPartial>& stack
) {
    Split result;
    bool have_result = false;
    for (const auto& partial : stack) {
        const Split next{partial.P, partial.Q, partial.T};
        if (!have_result) {
            result = next;
            have_result = true;
        } else {
            result = merge_splits(result, next);
        }
    }
    return result;
}

std::atomic<bool> g_interrupted{false};

Split binary_split(std::size_t a, std::size_t b, unsigned parallel_depth = 0) {
    if (b - a == 1) {
        if (a == 0) return {BigInt(1), BigInt(1), BigInt(13'591'409)};
        const BigInt k(a);
        BigInt p = BigInt(6 * a - 5) * BigInt(2 * a - 1) * BigInt(6 * a - 1);
        BigInt q = k * k * k * BigInt(10'939'058'860'032'000LL);
        BigInt t = p * (BigInt(13'591'409) + BigInt(545'140'134) * k);
        if (a & 1U) t.negate();
        return {std::move(p), std::move(q), std::move(t)};
    }
    const std::size_t m = a + (b-a)/2;
    Split left, right;
    if (parallel_depth != 0 && b-a >= 16) {
        auto left_future = std::async(std::launch::async,
            [=] {
                scalar_detail::ParallelMultiplyGuard no_nested_multiply(false);
                return binary_split(a,m,parallel_depth-1);
            });
        right = binary_split(m,b,parallel_depth-1);
        left = left_future.get();
    } else {
        left = binary_split(a,m,parallel_depth);
        right = binary_split(m,b,parallel_depth);
    }
    return {left.p*right.p, left.q*right.q,
            left.t*right.q + left.p*right.t};
}

std::string fixed_decimal(BigInt scaled, std::size_t digits) {
    std::string s = scaled.to_string();
    if (digits == 0) return s;
    if (s.size() <= digits) s.insert(0, digits + 1 - s.size(), '0');
    const std::size_t split = s.size() - digits;
    return s.substr(0,split) + "." + s.substr(split);
}

std::string round_extra_digit(std::string value, std::size_t digits) {
    const std::size_t decimal = value.find('.');
    if (decimal == std::string::npos || decimal + 1 + digits >= value.size())
        throw std::invalid_argument("pi rounding requires one extra fractional digit");

    const std::size_t guard_position = decimal + 1 + digits;
    const bool round_up = value[guard_position] >= '5';
    value.erase(guard_position);

    if (round_up) {
        bool carry = true;
        for (std::size_t i = guard_position; i-- > 0 && carry;) {
            if (value[i] == '.')
                continue;
            if (value[i] == '-')
                break;
            if (value[i] == '9') {
                value[i] = '0';
            } else {
                ++value[i];
                carry = false;
            }
        }
        if (carry) {
            const std::size_t sign = !value.empty() && value.front() == '-' ? 1 : 0;
            value.insert(sign, 1, '1');
        }
    }

    const std::size_t updated_decimal = value.find('.');
    if (digits == 0) {
        if (updated_decimal != std::string::npos)
            value.erase(updated_decimal);
    } else if (updated_decimal != std::string::npos) {
        value.resize(updated_decimal + 1 + digits);
    }
    return value;
}

BigInt compute_pi_work_from_qt(
    std::size_t fractional_digits,
    std::size_t guard,
    const BigInt& Q,
    const BigInt& T
) {
    const std::size_t work = fractional_digits + guard;
    const auto root_start = std::chrono::steady_clock::now();
    BigInt scale = BigInt(10).pow(static_cast<std::uint64_t>(work));
    BigInt sqrt_scaled = (BigInt(10'005) * scale * scale).isqrt();
    const auto root_done = std::chrono::steady_clock::now();
    BigInt pi_work = BigInt(426'880) * sqrt_scaled * Q / T;
    const auto division_done = std::chrono::steady_clock::now();
    BigInt result = pi_work / BigInt(10).pow(static_cast<std::uint64_t>(guard));
    const auto done = std::chrono::steady_clock::now();
    if (std::getenv("SCALAR_PROFILE")) {
        const auto seconds = [](auto begin, auto end) {
            return std::chrono::duration<double>(end - begin).count();
        };
        std::cerr << "PROFILE final-root=" << seconds(root_start, root_done)
                  << " final-division=" << seconds(root_done, division_done)
                  << " guard-trim=" << seconds(division_done, done) << '\n';
    }
    return result;
}

void throw_if_interrupted(const std::string& checkpoint_path, bool checkpoint_saved) {
    if (!g_interrupted.load(std::memory_order_relaxed))
        return;
    if (checkpoint_saved) {
        throw scalar::ComputationInterrupted(
            "computation interrupted; checkpoint saved at " + checkpoint_path);
    }
    throw scalar::ComputationInterrupted(
        "computation interrupted before the first checkpoint; no checkpoint was saved");
}

std::string stabilize_pi_from_qt(
    std::size_t fractional_digits,
    const BigInt& Q,
    const BigInt& T,
    const std::string& checkpoint_path,
    bool checkpoint_saved
) {
    constexpr std::size_t first_guard = 12;
    throw_if_interrupted(checkpoint_path, checkpoint_saved);
    BigInt previous = compute_pi_work_from_qt(
        fractional_digits, first_guard, Q, T);
    for (std::size_t guard = first_guard * 2; guard <= 192; guard *= 2) {
        throw_if_interrupted(checkpoint_path, checkpoint_saved);
        BigInt candidate = compute_pi_work_from_qt(
            fractional_digits, guard, Q, T);
        if (candidate == previous)
            return fixed_decimal(std::move(previous), fractional_digits);
        previous = std::move(candidate);
    }
    throw std::runtime_error("pi result did not stabilize with additional guard digits");
}

bool certify_pi_from_qt(
    std::size_t fractional_digits,
    std::size_t terms,
    const BigInt& P,
    const BigInt& Q,
    const BigInt& T,
    std::string& result
) {
    constexpr std::size_t guard = 12;
    const std::size_t work = fractional_digits + guard;
    const BigInt scale = BigInt(10).pow(static_cast<std::uint64_t>(work));
    const BigInt sqrt_floor = (BigInt(10'005) * scale * scale).isqrt();

    // Chudnovsky terms alternate and decrease in magnitude. The exact first
    // omitted term bounds the remaining tail, so the finite series lies in
    // this rational interval.
    const Split omitted = binary_split(terms, terms + 1);
    const BigInt omitted_abs = (P * omitted.t).abs();
    const BigInt lower_sum = T * omitted.q - omitted_abs;
    const BigInt upper_sum = T * omitted.q + omitted_abs;
    if (lower_sum <= BigInt(0))
        return false;

    if (Q <= BigInt(0) || omitted.q <= BigInt(0))
        return false;

    const BigInt lower_pi_numerator =
        BigInt(426'880) * sqrt_floor * omitted.q;
    const BigInt upper_pi_numerator =
        (BigInt(426'880) * sqrt_floor +
         BigInt(426'880)) * omitted.q;
    const BigInt guard_scale =
        BigInt(10).pow(static_cast<std::uint64_t>(guard));
    const BigInt lower_pi_denominator = upper_sum * guard_scale;
    const BigInt upper_pi_denominator = lower_sum * guard_scale;

    // Truncate the divisions to enough leading bits for the requested decimal
    // precision. Use one shared binary shift so it cancels in each ratio, and
    // widen each endpoint outward with floor/ceil rounding to retain a rigorous
    // certificate interval.
    constexpr std::size_t extra_decimal_digits = 32;
    if (work > (std::numeric_limits<std::size_t>::max() / 4) -
                   extra_decimal_digits)
        throw std::length_error("certificate precision is too large");
    const std::size_t target_bits =
        (work + extra_decimal_digits) * 4;
    const BigInt lower_numerator = lower_pi_numerator * Q;
    const BigInt upper_numerator = upper_pi_numerator * Q;
    const std::size_t smallest_bits = std::min({
        lower_numerator.bit_length(), upper_numerator.bit_length(),
        lower_pi_denominator.bit_length(), upper_pi_denominator.bit_length()});
    const std::size_t drop_bits = smallest_bits > target_bits
        ? smallest_bits - target_bits : 0;
    const auto floor_shift = [drop_bits](const BigInt& value) {
        return value >> drop_bits;
    };
    const auto ceil_shift = [drop_bits](const BigInt& value) {
        BigInt truncated = value >> drop_bits;
        if ((truncated << drop_bits) != value)
            truncated.add_small(1);
        return truncated;
    };

    const BigInt lower_digits =
        floor_shift(lower_numerator) / ceil_shift(lower_pi_denominator);
    const BigInt upper_digits =
        ceil_shift(upper_numerator) / floor_shift(upper_pi_denominator);
    if (lower_digits != upper_digits) {
        if (std::getenv("SCALAR_PROFILE"))
            std::cerr << "PROFILE certificate-ambiguous lower="
                      << lower_digits.to_string() << " upper="
                      << upper_digits.to_string() << '\n';
        return false;
    }
    result = fixed_decimal(lower_digits, fractional_digits);
    return true;
}

BigInt scaled_pi(std::size_t fractional_digits, std::size_t guard,
                const BigInt& Q, const BigInt& T) {
    return compute_pi_work_from_qt(fractional_digits, guard, Q, T);
}

void run_chunked_binary_split(
    std::size_t terms,
    std::size_t chunk_size,
    unsigned parallel_depth,
    std::size_t checkpoint_interval,
    const std::string& checkpoint_path,
    std::size_t fractional_digits,
    std::size_t guard_digits,
    Split& accumulator,
    bool& have_accumulator,
    std::size_t& next_chunk,
    std::size_t& next_chunk_out,
    bool& resumed_from_checkpoint,
    bool& checkpoint_saved,
    scalar::CheckpointAlgorithm checkpoint_algorithm =
        scalar::CheckpointAlgorithm::Chudnovsky
) {
    std::size_t total_chunks = (terms + chunk_size - 1) / chunk_size;
    std::size_t chunks_since_checkpoint = 0;
    std::size_t completed_next = next_chunk;
    std::size_t last_saved_next = next_chunk;
    std::vector<scalar::CheckpointSplitPartial> split_stack;

    // Try to load an existing checkpoint if we haven't already loaded one.
    if (!have_accumulator) {
        auto load_result = scalar::load_checkpoint(
            checkpoint_path,
            static_cast<std::int64_t>(checkpoint_algorithm),
            fractional_digits,
            static_cast<std::int64_t>(parallel_depth),
            static_cast<std::uint64_t>(guard_digits)
        );
        if (load_result.found) {
            if (!load_result.valid) {
                throw std::runtime_error(
                    "checkpoint is invalid or corrupted: " + load_result.error);
            }
            if (!load_result.compatible) {
                throw std::runtime_error(
                    "checkpoint is incompatible with requested computation: " +
                    load_result.error);
            }
            split_stack = load_result.payload.chunk_stack;
            next_chunk = load_result.payload.next_chunk;
            completed_next = next_chunk;
            last_saved_next = next_chunk;
            chunk_size = load_result.payload.chunk_size;
            total_chunks = load_result.payload.total_chunks;
            parallel_depth = static_cast<unsigned>(load_result.payload.parallel_depth);
            if (next_chunk != 0 && split_stack.empty())
                throw std::runtime_error("checkpoint is missing its split stack");
            have_accumulator = !split_stack.empty();
            resumed_from_checkpoint = true;
            checkpoint_saved = true;
        } else {
            resumed_from_checkpoint = false;
        }
    }

    for (std::size_t ci = next_chunk; ci < total_chunks; ++ci) {
        if (g_interrupted.load(std::memory_order_relaxed))
            break;

        std::size_t a = ci * chunk_size;
        std::size_t b = std::min(a + chunk_size, terms);

        Split chunk = binary_split(a, b, parallel_depth);

        scalar::CheckpointSplitPartial partial{
            0, std::move(chunk.p), std::move(chunk.q), std::move(chunk.t)};
        while (!split_stack.empty() &&
               split_stack.back().rank == partial.rank) {
            const auto& left = split_stack.back();
            const Split merged = merge_splits(
                Split{left.P, left.Q, left.T},
                Split{partial.P, partial.Q, partial.T});
            partial = {partial.rank + 1, merged.p, merged.q, merged.t};
            split_stack.pop_back();
        }
        split_stack.push_back(std::move(partial));
        have_accumulator = true;

        completed_next = ci + 1;
        ++chunks_since_checkpoint;

        bool time_to_checkpoint = false;
        if (checkpoint_interval > 0 &&
            chunks_since_checkpoint >= checkpoint_interval) {
            time_to_checkpoint = true;
        }

        bool interrupted_now = g_interrupted.load(std::memory_order_relaxed);
        if (time_to_checkpoint || interrupted_now) {
            scalar::CheckpointHeader header{
                scalar::CHECKPOINT_MAGIC,
                scalar::CHECKPOINT_FORMAT_VERSION,
                static_cast<std::uint32_t>(checkpoint_algorithm),
                static_cast<std::uint64_t>(fractional_digits),
                static_cast<std::uint64_t>(guard_digits),
                static_cast<std::uint8_t>(parallel_depth != 0 ? 1 : 0),
                0  // round_nearest
            };
            scalar::CheckpointPayload payload;
            payload.master_phase = static_cast<std::uint64_t>(
                scalar::MasterPhase::ChudnovskySplit);
            payload.parallel_depth = parallel_depth;
            payload.guard_digits = guard_digits;
            payload.chunk_size = chunk_size;
            payload.total_chunks = total_chunks;
            payload.next_chunk = completed_next;
            payload.chunk_stack = split_stack;

            if (!scalar::write_checkpoint(checkpoint_path, header, payload)) {
                throw std::runtime_error("failed to write checkpoint");
            }
            checkpoint_saved = true;
            last_saved_next = completed_next;

            chunks_since_checkpoint = 0;

            if (interrupted_now) {
                next_chunk_out = completed_next;
                return;
            }
        }
    }

    // If we were interrupted between chunks (before a periodic checkpoint),
    // save the accumulator now so progress is not lost.
    if (g_interrupted.load(std::memory_order_relaxed) && have_accumulator) {
        scalar::CheckpointHeader header{
            scalar::CHECKPOINT_MAGIC,
            scalar::CHECKPOINT_FORMAT_VERSION,
            static_cast<std::uint32_t>(checkpoint_algorithm),
            static_cast<std::uint64_t>(fractional_digits),
            static_cast<std::uint64_t>(guard_digits),
            static_cast<std::uint8_t>(parallel_depth != 0 ? 1 : 0),
            0  // round_nearest
        };
        scalar::CheckpointPayload payload;
        payload.master_phase = static_cast<std::uint64_t>(
            scalar::MasterPhase::ChudnovskySplit);
        payload.parallel_depth = parallel_depth;
        payload.guard_digits = guard_digits;
        payload.chunk_size = chunk_size;
        payload.total_chunks = total_chunks;
        payload.next_chunk = completed_next;
        payload.chunk_stack = split_stack;

        if (!scalar::write_checkpoint(checkpoint_path, header, payload)) {
            throw std::runtime_error("failed to write checkpoint");
        }
        checkpoint_saved = true;
        last_saved_next = completed_next;
        next_chunk_out = completed_next;
        return;
    }

    // If the final chunk did not coincide with a periodic save, persist the
    // completed split so the (potentially expensive) guard-digit phase can be
    // resumed without redoing any binary splitting.
    if (completed_next == total_chunks && last_saved_next != total_chunks &&
        (checkpoint_interval > 0 || checkpoint_saved)) {
        scalar::CheckpointHeader header{
            scalar::CHECKPOINT_MAGIC,
            scalar::CHECKPOINT_FORMAT_VERSION,
            static_cast<std::uint32_t>(checkpoint_algorithm),
            static_cast<std::uint64_t>(fractional_digits),
            static_cast<std::uint64_t>(guard_digits),
            static_cast<std::uint8_t>(parallel_depth != 0 ? 1 : 0),
            0  // round_nearest
        };
        scalar::CheckpointPayload payload;
        payload.master_phase = static_cast<std::uint64_t>(
            scalar::MasterPhase::ChudnovskySplit);
        payload.parallel_depth = parallel_depth;
        payload.guard_digits = guard_digits;
        payload.chunk_size = chunk_size;
        payload.total_chunks = total_chunks;
        payload.next_chunk = total_chunks;
        payload.chunk_stack = split_stack;

        if (!scalar::write_checkpoint(checkpoint_path, header, payload)) {
            throw std::runtime_error("failed to write checkpoint");
        }
        checkpoint_saved = true;
        last_saved_next = total_chunks;
    }

    if (split_stack.empty()) {
        if (g_interrupted.load(std::memory_order_relaxed)) {
            next_chunk_out = completed_next;
            return;
        }
        throw std::runtime_error("binary split produced an empty partial stack");
    }
    accumulator = collapse_split_stack(split_stack);
    have_accumulator = true;
    next_chunk_out = total_chunks;
}

} // anonymous namespace

std::string compute_pi(std::size_t fractional_digits, bool parallel) {
    constexpr std::size_t first_guard = 12;
    if (fractional_digits > std::numeric_limits<std::size_t>::max()-192)
        throw std::length_error("requested pi precision is too large");
    const std::size_t terms = (fractional_digits + 192) / 14 + 2;
    Split split;
    {
        scalar_detail::ParallelMultiplyGuard split_multiply_guard(parallel);
        split = binary_split(0, terms, parallel ? 2U : 0U);
    }
    scalar_detail::ParallelMultiplyGuard final_multiply_guard(parallel);
    BigInt previous = scaled_pi(
        fractional_digits, first_guard, split.q, split.t);
    for (std::size_t guard = first_guard * 2; guard <= 192; guard *= 2) {
        BigInt candidate = scaled_pi(
            fractional_digits, guard, split.q, split.t);
        if (candidate == previous)
            return fixed_decimal(std::move(candidate), fractional_digits);
        previous = std::move(candidate);
    }
    throw std::runtime_error("pi result did not stabilize with additional guard digits");
}

std::string compute_pi_rounded(std::size_t fractional_digits,bool parallel) {
    if(fractional_digits==std::numeric_limits<std::size_t>::max())
        throw std::length_error("requested pi precision is too large");
    return round_extra_digit(compute_pi(fractional_digits+1,parallel),fractional_digits);
}

std::string compute_pi_agm(std::size_t fractional_digits) {
    constexpr std::size_t guard=32;
    if (fractional_digits > std::numeric_limits<std::size_t>::max()-guard)
        throw std::length_error("requested pi precision is too large");
    const std::size_t precision=fractional_digits+guard;
    const FixedPoint one=FixedPoint::from_integer(BigInt(1),precision);
    const FixedPoint two=FixedPoint::from_integer(BigInt(2),precision);
    const FixedPoint four=FixedPoint::from_integer(BigInt(4),precision);
    FixedPoint a=one;
    FixedPoint b=(one/two).isqrt();
    FixedPoint t=one/four;
    FixedPoint weight=one;
    bool converged=false;
    for(unsigned i=0;i<32;++i) {
        const FixedPoint old_a=a;
        a=(a+b)/two;
        b=(old_a*b).isqrt();
        const FixedPoint delta=old_a-a;
        t=t-weight*delta*delta;
        weight=weight*two;
        if((old_a.raw()-a.raw()).abs()<=BigInt(1)) { converged=true; break; }
    }
    if(!converged) throw std::runtime_error("AGM pi iteration did not converge");
    const FixedPoint pi=(a+b)*(a+b)/(four*t);
    const BigInt scaled=pi.raw()/BigInt(10).pow(static_cast<std::uint64_t>(guard));
    return fixed_decimal(scaled,fractional_digits);
}

std::string compute_pi_agm_rounded(std::size_t fractional_digits) {
    if(fractional_digits==std::numeric_limits<std::size_t>::max())
        throw std::length_error("requested pi precision is too large");
    return round_extra_digit(compute_pi_agm(fractional_digits+1),fractional_digits);
}

// ===========================================================================
// Checkpoint-aware Chudnovsky computation
// ===========================================================================

namespace scalar {

namespace {

/**
 * Concrete plan for the master mix pipeline:
 *   Chudnovsky -> binary-split chunks -> BigInt's size-based multiply dispatch.
 *
 * Parallel depth controls the split tree; BigInt chooses schoolbook,
 * Karatsuba, Toom-3, or NTT (if enabled) from the actual operand limb counts.
 */
struct MixAlgoPlan {
    std::size_t terms;
    std::size_t chunk_size;
    unsigned parallel_depth;
    static constexpr std::size_t guard_digits = 12;
};

MixAlgoPlan make_mix_algo_plan(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth
) {
    if (fractional_digits > std::numeric_limits<std::size_t>::max() - 192)
        throw std::length_error("requested pi precision is too large");
    if (parallel && parallel_depth == 0)
        parallel_depth = 2;
    if (!parallel)
        parallel_depth = 0;

    const std::size_t work = fractional_digits + MixAlgoPlan::guard_digits;
    const std::size_t terms = work / 14 + 2;
    // Target roughly 64 chunks; each chunk is at least 1 term.
    std::size_t chunk_size = terms / 64;
    if (chunk_size == 0)
        chunk_size = 1;
    return {terms, chunk_size, parallel_depth};
}

std::string run_mix_algo_pipeline(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint,
    scalar::CheckpointAlgorithm checkpoint_algorithm
) {
    resumed_from_checkpoint = false;
    const MixAlgoPlan plan =
        make_mix_algo_plan(fractional_digits, parallel, parallel_depth);

    Split accumulator;
    bool have_accumulator = false;
    bool checkpoint_saved = false;
    std::size_t next_chunk = 0;
    const auto split_start = std::chrono::steady_clock::now();
    {
        scalar_detail::ParallelMultiplyGuard split_multiply_guard(parallel);
        run_chunked_binary_split(
            plan.terms, plan.chunk_size, plan.parallel_depth, checkpoint_interval,
            checkpoint_path, fractional_digits, MixAlgoPlan::guard_digits,
            accumulator, have_accumulator, next_chunk, next_chunk,
            resumed_from_checkpoint, checkpoint_saved, checkpoint_algorithm
        );
    }
    const auto split_done = std::chrono::steady_clock::now();
    if (std::getenv("SCALAR_PROFILE"))
        std::cerr << "PROFILE binary-split="
                  << std::chrono::duration<double>(split_done - split_start).count()
                  << '\n';

    if (g_interrupted.load(std::memory_order_relaxed))
        throw_if_interrupted(checkpoint_path, checkpoint_saved);

    const auto final_start = std::chrono::steady_clock::now();
    std::string result;
    bool certified = false;
    {
        scalar_detail::ParallelMultiplyGuard final_multiply_guard(parallel);
        certified = certify_pi_from_qt(
            fractional_digits, plan.terms, accumulator.p, accumulator.q,
            accumulator.t, result);
        if (!certified) {
            result = stabilize_pi_from_qt(
                fractional_digits, accumulator.q, accumulator.t,
                checkpoint_path, checkpoint_saved);
        }
    }
    if (std::getenv("SCALAR_PROFILE"))
        std::cerr << "PROFILE stabilization-and-format="
                  << std::chrono::duration<double>(
                         std::chrono::steady_clock::now() - final_start).count()
                  << " certified=" << (certified ? "yes" : "no") << '\n';
    scalar::remove_checkpoint(checkpoint_path);
    return result;
}

} // namespace

std::string compute_pi_checkpointed(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
) {
    return run_mix_algo_pipeline(
        fractional_digits, parallel, parallel_depth, checkpoint_path,
        checkpoint_interval, resumed_from_checkpoint,
        scalar::CheckpointAlgorithm::Chudnovsky);
}

std::string compute_pi_agm_checkpointed(
    std::size_t fractional_digits,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
) {
    resumed_from_checkpoint = false;

    constexpr std::size_t guard = 32;
    if (fractional_digits > std::numeric_limits<std::size_t>::max()-guard)
        throw std::length_error("requested pi precision is too large");
    const std::size_t precision = fractional_digits + guard;

    const FixedPoint one = FixedPoint::from_integer(BigInt(1), precision);
    const FixedPoint two = FixedPoint::from_integer(BigInt(2), precision);
    const FixedPoint four = FixedPoint::from_integer(BigInt(4), precision);

    FixedPoint a = one;
    FixedPoint b = (one / two).isqrt();
    FixedPoint t = one / four;
    FixedPoint weight = one;
    std::uint64_t iteration = 0;

    bool checkpoint_saved = false;

    // Try to resume from checkpoint.
    auto load_result = scalar::load_checkpoint(
        checkpoint_path,
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Agm),
        fractional_digits,
        0,
        static_cast<std::uint64_t>(guard)
    );

    if (load_result.found) {
        if (!load_result.valid) {
            throw std::runtime_error(
                "checkpoint is invalid or corrupted: " + load_result.error);
        }
        if (!load_result.compatible) {
            throw std::runtime_error(
                "checkpoint is incompatible with requested computation: " +
                load_result.error);
        }
        const auto& payload = load_result.payload;
        a = FixedPoint(payload.a_raw, precision);
        b = FixedPoint(payload.b_raw, precision);
        t = FixedPoint(payload.t_raw, precision);
        weight = FixedPoint(payload.weight_raw, precision);
        iteration = payload.iteration;
        resumed_from_checkpoint = true;
        checkpoint_saved = true;
    }

    bool converged = false;
    for (; iteration < 32; ++iteration) {
        if (g_interrupted.load(std::memory_order_relaxed))
            break;

        const FixedPoint old_a = a;
        a = (a + b) / two;
        b = (old_a * b).isqrt();
        const FixedPoint delta = old_a - a;
        t = t - weight * delta * delta;
        weight = weight * two;

        if ((old_a.raw() - a.raw()).abs() <= BigInt(1)) {
            converged = true;
            break;
        }

        bool time_to_checkpoint = false;
        if (checkpoint_interval > 0 &&
            (iteration + 1) % checkpoint_interval == 0) {
            time_to_checkpoint = true;
        }

        if (time_to_checkpoint || g_interrupted.load(std::memory_order_relaxed)) {
            scalar::CheckpointHeader header{
                scalar::CHECKPOINT_MAGIC,
                scalar::CHECKPOINT_FORMAT_VERSION,
                static_cast<std::uint32_t>(scalar::CheckpointAlgorithm::Agm),
                static_cast<std::uint64_t>(fractional_digits),
                static_cast<std::uint64_t>(guard),
                0, // parallel not applicable to AGM
                0  // round_nearest
            };
            scalar::CheckpointPayload payload;
            payload.guard_digits = guard;
            payload.iteration = iteration + 1;
            payload.a_raw = a.raw();
            payload.b_raw = b.raw();
            payload.t_raw = t.raw();
            payload.weight_raw = weight.raw();

            if (!scalar::write_checkpoint(checkpoint_path, header, payload)) {
                throw std::runtime_error("failed to write checkpoint");
            }
            checkpoint_saved = true;

            if (g_interrupted.load(std::memory_order_relaxed)) {
                throw scalar::ComputationInterrupted(
                    "computation interrupted; checkpoint saved at " + checkpoint_path);
            }
        }
    }

    if (g_interrupted.load(std::memory_order_relaxed)) {
        if (checkpoint_saved) {
            throw scalar::ComputationInterrupted(
                "computation interrupted; checkpoint saved at " + checkpoint_path);
        }
        throw scalar::ComputationInterrupted(
            "computation interrupted before the first checkpoint; no checkpoint was saved");
    }

    if (!converged)
        throw std::runtime_error("AGM pi iteration did not converge");

    scalar::remove_checkpoint(checkpoint_path);

    const FixedPoint pi = (a + b) * (a + b) / (four * t);
    const BigInt scaled = pi.raw() / BigInt(10).pow(
        static_cast<std::uint64_t>(guard));
    return fixed_decimal(scaled, fractional_digits);
}

std::string compute_pi_master_checkpointed(
    std::size_t fractional_digits,
    bool parallel,
    unsigned parallel_depth,
    const std::string& checkpoint_path,
    std::size_t checkpoint_interval,
    bool& resumed_from_checkpoint
) {
    return run_mix_algo_pipeline(
        fractional_digits, parallel, parallel_depth, checkpoint_path,
        checkpoint_interval, resumed_from_checkpoint,
        scalar::CheckpointAlgorithm::Master);
}

} // namespace scalar

namespace scalar {

bool checkpoint_interrupted() {
    return g_interrupted.load(std::memory_order_relaxed);
}

void checkpoint_request_interruption() {
    g_interrupted.store(true, std::memory_order_relaxed);
}

void checkpoint_clear_interruption() {
    g_interrupted.store(false, std::memory_order_relaxed);
}

std::string round_pi_string(std::string value, std::size_t digits) {
    return round_extra_digit(std::move(value), digits);
}

} // namespace scalar
