#include "bigint.hpp"
#include "ntt.hpp"
#include "parallel_control.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t LIMB_MASK = 0xFFFFFFFFULL;
constexpr std::uint64_t LIMB_BASE = 1ULL << 32;
constexpr std::uint32_t DECIMAL_BASE = 1'000'000'000U;
constexpr std::size_t DECIMAL_CHUNK_DIGITS = 9;
constexpr std::size_t DECIMAL_DNC_THRESHOLD_CHUNKS = 64;

std::vector<BigInt> make_decimal_powers(std::size_t max_chunks) {
    std::vector<BigInt> powers;
    powers.emplace_back(DECIMAL_BASE);
    for (std::size_t span = 1; span <= max_chunks / 2; span *= 2)
        powers.push_back(powers.back() * powers.back());
    return powers;
}

BigInt decimal_power_for_chunks(
    std::size_t chunks,
    const std::vector<BigInt>& powers
) {
    BigInt result(1);
    std::size_t bit = 0;
    while (chunks != 0) {
        if (chunks & 1U)
            result *= powers[bit];
        chunks >>= 1;
        ++bit;
    }
    return result;
}

#ifndef BIGINT_KARATSUBA_THRESHOLD
#define BIGINT_KARATSUBA_THRESHOLD 96
#endif

#ifndef BIGINT_UNBALANCED_FACTOR
#define BIGINT_UNBALANCED_FACTOR 2
#endif

#ifndef BIGINT_TOOM_THRESHOLD
#define BIGINT_TOOM_THRESHOLD 1024
#endif

#ifndef BIGINT_NTT_THRESHOLD
#define BIGINT_NTT_THRESHOLD 0
#endif

#ifndef BIGINT_PARALLEL_MULTIPLY_THRESHOLD
#define BIGINT_PARALLEL_MULTIPLY_THRESHOLD 8192
#endif
#ifndef BIGINT_FAST_DIVISION_THRESHOLD
#define BIGINT_FAST_DIVISION_THRESHOLD 65536
#endif

constexpr std::size_t KARATSUBA_THRESHOLD =
    static_cast<std::size_t>(BIGINT_KARATSUBA_THRESHOLD);

constexpr std::size_t UNBALANCED_FACTOR =
    static_cast<std::size_t>(BIGINT_UNBALANCED_FACTOR);

constexpr std::size_t TOOM_THRESHOLD =
    static_cast<std::size_t>(BIGINT_TOOM_THRESHOLD);

constexpr std::size_t NTT_THRESHOLD =
    static_cast<std::size_t>(BIGINT_NTT_THRESHOLD);

constexpr std::size_t PARALLEL_MULTIPLY_THRESHOLD =
    static_cast<std::size_t>(BIGINT_PARALLEL_MULTIPLY_THRESHOLD);
constexpr std::size_t FAST_DIVISION_THRESHOLD =
    static_cast<std::size_t>(BIGINT_FAST_DIVISION_THRESHOLD);

#ifdef BIGINT_ENABLE_MUL_STATS
struct AtomicBigIntMulStats {
    std::atomic<std::uint64_t> top_level_calls{0};
    std::atomic<std::uint64_t> recursive_calls{0};
    std::atomic<std::uint64_t> schoolbook_calls{0};
    std::atomic<std::uint64_t> karatsuba_calls{0};
    std::atomic<std::uint64_t> chunked_calls{0};
    std::atomic<std::uint64_t> toom_calls{0};
    std::atomic<std::uint64_t> ntt_calls{0};
    std::atomic<std::uint64_t> max_depth{0};
};
AtomicBigIntMulStats g_mul_stats;

void note_call(std::size_t depth, bool top_level) {
    if (top_level)
        g_mul_stats.top_level_calls.fetch_add(1, std::memory_order_relaxed);
    else
        g_mul_stats.recursive_calls.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t maximum = g_mul_stats.max_depth.load(std::memory_order_relaxed);
    while (maximum < depth &&
           !g_mul_stats.max_depth.compare_exchange_weak(
               maximum, depth, std::memory_order_relaxed)) {}
}

#define SCALAR_MUL_CALL(depth, top) note_call((depth), (top))
#define SCALAR_MUL_SCHOOLBOOK() (g_mul_stats.schoolbook_calls.fetch_add(1, std::memory_order_relaxed))
#define SCALAR_MUL_KARATSUBA() (g_mul_stats.karatsuba_calls.fetch_add(1, std::memory_order_relaxed))
#define SCALAR_MUL_CHUNKED() (g_mul_stats.chunked_calls.fetch_add(1, std::memory_order_relaxed))
#define SCALAR_MUL_TOOM() (g_mul_stats.toom_calls.fetch_add(1, std::memory_order_relaxed))
#define SCALAR_MUL_NTT() (g_mul_stats.ntt_calls.fetch_add(1, std::memory_order_relaxed))
#else
#define SCALAR_MUL_CALL(depth, top) ((void)0)
#define SCALAR_MUL_SCHOOLBOOK() ((void)0)
#define SCALAR_MUL_KARATSUBA() ((void)0)
#define SCALAR_MUL_CHUNKED() ((void)0)
#define SCALAR_MUL_TOOM() ((void)0)
#define SCALAR_MUL_NTT() ((void)0)
#endif

std::uint64_t magnitude_of(std::int64_t value) {
    if (value >= 0)
        return static_cast<std::uint64_t>(value);

    // Avoid signed overflow for INT64_MIN.
    return static_cast<std::uint64_t>(-(value + 1)) + 1;
}

#ifndef BIGINT_FORCE_SCHOOLBOOK
std::size_t trim_length(const BigInt::Limb* limbs, std::size_t count) {
    while (count > 0 && limbs[count - 1] == 0)
        --count;
    return count;
}
#endif

int compare_magnitude_vectors(
    const std::vector<BigInt::Limb>& a,
    const std::vector<BigInt::Limb>& b
) noexcept {
    if (a.size() != b.size())
        return a.size() < b.size() ? -1 : 1;

    for (std::size_t i = a.size(); i-- > 0;) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }

    return 0;
}

std::vector<BigInt::Limb> add_magnitude_vectors(
    const std::vector<BigInt::Limb>& a,
    const std::vector<BigInt::Limb>& b
) {
    const std::size_t count = std::max(a.size(), b.size());
    std::vector<BigInt::Limb> result(count);

    std::uint64_t carry = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t av = i < a.size() ? a[i] : 0;
        const std::uint64_t bv = i < b.size() ? b[i] : 0;
        const std::uint64_t sum = av + bv + carry;

        result[i] = static_cast<BigInt::Limb>(sum);
        carry = sum >> 32;
    }

    if (carry != 0)
        result.push_back(static_cast<BigInt::Limb>(carry));

    return result;
}

// Requires: larger >= smaller as magnitudes.
void add_magnitude_in_place(
    std::vector<BigInt::Limb>& larger,
    const std::vector<BigInt::Limb>& other
) {
    const std::size_t count = std::max(larger.size(), other.size());
    if (larger.size() < count)
        larger.resize(count, 0);
    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t sum = static_cast<std::uint64_t>(larger[i]) +
            (i < other.size() ? other[i] : 0) + carry;
        larger[i] = static_cast<BigInt::Limb>(sum);
        carry = sum >> 32;
    }
    if (carry != 0)
        larger.push_back(static_cast<BigInt::Limb>(carry));
}

void subtract_magnitude_in_place(
    std::vector<BigInt::Limb>& larger,
    const std::vector<BigInt::Limb>& smaller
) {
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < larger.size(); ++i) {
        const std::uint64_t sub =
            (i < smaller.size() ? smaller[i] : 0) + borrow;
        const std::uint64_t value = larger[i];
        larger[i] = static_cast<BigInt::Limb>(value - sub);
        borrow = value < sub ? 1 : 0;
    }
    while (!larger.empty() && larger.back() == 0)
        larger.pop_back();
}

std::vector<BigInt::Limb> subtract_magnitude_vectors(
    const std::vector<BigInt::Limb>& larger,
    const std::vector<BigInt::Limb>& smaller
) {
    std::vector<BigInt::Limb> result(larger.size());
    std::uint64_t borrow = 0;

    for (std::size_t i = 0; i < larger.size(); ++i) {
        const std::uint64_t av = larger[i];
        const std::uint64_t bv =
            (i < smaller.size() ? smaller[i] : 0) + borrow;

        result[i] = static_cast<BigInt::Limb>(av - bv);
        borrow = av < bv ? 1 : 0;
    }

    while (!result.empty() && result.back() == 0)
        result.pop_back();

    return result;
}

// ---------------------------------------------------------------------------
// Scratch arena
// ---------------------------------------------------------------------------
//
// Karatsuba and chunked multiplication allocate many short-lived limb
// buffers.  A single top-level multiplication owns a block arena; recursive
// calls allocate and rewind with mark/rewind semantics.  Blocks are never
// moved once allocated, so raw limb pointers remain valid for the lifetime of
// the enclosing operation.  There is no global mutable state.

class ScratchArena {
public:
    struct Mark {
        std::size_t block;
        std::size_t offset;
    };

    explicit ScratchArena(std::size_t block_limbs) noexcept
        : block_limbs_(std::max<std::size_t>(block_limbs, 64)) {}

    Mark mark() const noexcept {
        return Mark{block_index_, offset_};
    }

    void rewind(Mark mark) noexcept {
        block_index_ = mark.block;
        offset_ = mark.offset;
    }

    BigInt::Limb* allocate(std::size_t count) {
        if (count == 0)
            return nullptr;

        if (block_index_ < blocks_.size()
            && offset_ + count <= capacities_[block_index_]) {
            BigInt::Limb* result =
                blocks_[block_index_].get() + offset_;
            offset_ += count;
            return result;
        }

        if (block_index_ < blocks_.size()) {
            ++block_index_;
            offset_ = 0;
        }

        if (block_index_ == blocks_.size()) {
            blocks_.push_back(nullptr);
            capacities_.push_back(0);
        }

        if (capacities_[block_index_] < count) {
            capacities_[block_index_] =
                std::max(block_limbs_, count);
            blocks_[block_index_] =
                std::make_unique<BigInt::Limb[]>(capacities_[block_index_]);
        }

        BigInt::Limb* result = blocks_[block_index_].get();
        offset_ = count;
        return result;
    }

private:
    std::size_t block_limbs_;
    std::vector<std::unique_ptr<BigInt::Limb[]>> blocks_;
    std::vector<std::size_t> capacities_;
    std::size_t block_index_ = 0;
    std::size_t offset_ = 0;
};

// ---------------------------------------------------------------------------
// Multiplication
// ---------------------------------------------------------------------------

#ifndef BIGINT_FORCE_SCHOOLBOOK
// Adds `value[0..value_count)` into `out[offset..)` in place.
void add_at(
    BigInt::Limb* out,
    std::size_t out_count,
    const BigInt::Limb* value,
    std::size_t value_count,
    std::size_t offset
) {
    if (value_count == 0)
        return;

    std::uint64_t carry = 0;
    std::size_t i = 0;

    for (; i < value_count; ++i) {
        const std::uint64_t sum =
            static_cast<std::uint64_t>(out[offset + i])
            + value[i]
            + carry;

        out[offset + i] = static_cast<BigInt::Limb>(sum);
        carry = sum >> 32;
    }

    while (carry != 0 && offset + i < out_count) {
        const std::uint64_t sum =
            static_cast<std::uint64_t>(out[offset + i]) + carry;
        out[offset + i] = static_cast<BigInt::Limb>(sum);
        carry = sum >> 32;
        ++i;
    }
}

// Adds two magnitudes into `out`, which must hold max(na, nb) + 1 limbs.
// Returns the trimmed length of the sum.
std::size_t add_raw(
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out
) {
    const std::size_t count = std::max(na, nb);
    std::uint64_t carry = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t av = i < na ? a[i] : 0;
        const std::uint64_t bv = i < nb ? b[i] : 0;
        const std::uint64_t sum = av + bv + carry;

        out[i] = static_cast<BigInt::Limb>(sum);
        carry = sum >> 32;
    }

    std::size_t result_count = count;

    if (carry != 0) {
        out[result_count++] = static_cast<BigInt::Limb>(carry);
    }

    return trim_length(out, result_count);
}

// Subtracts b from a in place.  Requires a >= b.
// Returns the trimmed length of the result.
std::size_t subtract_raw(
    BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb
) {
    if (na < nb)
        throw std::logic_error("BigInt internal magnitude subtraction underflow");

    std::uint64_t borrow = 0;

    for (std::size_t i = 0; i < na; ++i) {
        const std::uint64_t av = a[i];
        const std::uint64_t bv =
            (i < nb ? static_cast<std::uint64_t>(b[i]) : 0) + borrow;

        a[i] = static_cast<BigInt::Limb>(av - bv);
        borrow = av < bv ? 1 : 0;
    }

    if (borrow != 0)
        throw std::logic_error("BigInt internal magnitude subtraction underflow");

    return trim_length(a, na);
}
#endif

// Schoolbook multiplication.
//
// The final total intermediate is
//   (B-1)*(B-1) + (B-1) + (B-1) = B^2 - 1 < 2^64,
// so every accumulation fits in uint64_t without overflow.
void schoolbook_multiply(
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out
) {
    // Shorter outer operand: fewer row setups, same arithmetic work.
    if (na > nb) {
        std::swap(a, b);
        std::swap(na, nb);
    }

    for (std::size_t i = 0; i < na; ++i) {
        const std::uint64_t ai = a[i];
        std::uint64_t carry = 0;

        for (std::size_t j = 0; j < nb; ++j) {
            const std::uint64_t current =
                ai * b[j]
                + out[i + j]
                + carry;

            out[i + j] = static_cast<BigInt::Limb>(current);
            carry = current >> 32;
        }

        // This limb has not been written by any previous row.
        out[i + nb] = static_cast<BigInt::Limb>(carry);
    }
}

void multiply_recursive(
    ScratchArena& workspace,
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out,
    std::size_t depth,
    bool top_level
);

// For severely unbalanced operands, split the longer operand into pieces the
// size of the shorter one and accumulate shifted products.  This avoids
// Karatsuba recursion where one high half is empty.
#ifndef BIGINT_FORCE_SCHOOLBOOK
void multiply_chunked(
    ScratchArena& workspace,
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out,
    std::size_t depth
) {
    SCALAR_MUL_CHUNKED();

    const std::size_t chunk = nb;

    for (std::size_t offset = 0; offset < na; offset += chunk) {
        const std::size_t count = std::min(chunk, na - offset);
        const std::size_t product_count = count + nb;

        const ScratchArena::Mark mark = workspace.mark();
        BigInt::Limb* product = workspace.allocate(product_count);

        multiply_recursive(
            workspace,
            a + offset,
            count,
            b,
            nb,
            product,
            depth + 1,
            false
        );

        const std::size_t trimmed = trim_length(product, product_count);
        add_at(out, na + nb, product, trimmed, offset);

        workspace.rewind(mark);
    }
}

void karatsuba_multiply(
    ScratchArena& workspace,
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out,
    std::size_t depth
) {
    SCALAR_MUL_KARATSUBA();

    const std::size_t split = na / 2;

    const BigInt::Limb* a0 = a;
    const std::size_t a0_count = trim_length(a, split);
    const BigInt::Limb* a1 = a + split;
    const std::size_t a1_count = na - split;

    const BigInt::Limb* b0 = b;
    const std::size_t b0_count = trim_length(b, split);
    const BigInt::Limb* b1 = b + split;
    const std::size_t b1_count = nb - split;

    const std::size_t z0_count = a0_count + b0_count;
    const std::size_t z2_count = a1_count + b1_count;

    const ScratchArena::Mark mark = workspace.mark();

    BigInt::Limb* z0 = workspace.allocate(z0_count);
    BigInt::Limb* z2 = workspace.allocate(z2_count);

    if (z0_count != 0) {
        multiply_recursive(
            workspace, a0, a0_count, b0, b0_count, z0, depth + 1, false
        );
    }

    if (z2_count != 0) {
        multiply_recursive(
            workspace, a1, a1_count, b1, b1_count, z2, depth + 1, false
        );
    }

    const std::size_t sum_a_capacity = std::max(a0_count, a1_count) + 1;
    const std::size_t sum_b_capacity = std::max(b0_count, b1_count) + 1;

    BigInt::Limb* sum_a = workspace.allocate(sum_a_capacity);
    BigInt::Limb* sum_b = workspace.allocate(sum_b_capacity);

    const std::size_t sum_a_count =
        add_raw(a0, a0_count, a1, a1_count, sum_a);
    const std::size_t sum_b_count =
        add_raw(b0, b0_count, b1, b1_count, sum_b);

    const std::size_t z1_capacity = sum_a_count + sum_b_count;
    BigInt::Limb* z1 = workspace.allocate(z1_capacity);

    multiply_recursive(
        workspace,
        sum_a,
        sum_a_count,
        sum_b,
        sum_b_count,
        z1,
        depth + 1,
        false
    );

    std::size_t z1_count = trim_length(z1, z1_capacity);
    z1_count = subtract_raw(z1, z1_count, z0, trim_length(z0, z0_count));
    z1_count = subtract_raw(z1, z1_count, z2, trim_length(z2, z2_count));

    add_at(out, na + nb, z0, trim_length(z0, z0_count), 0);
    add_at(out, na + nb, z1, z1_count, split);
    add_at(out, na + nb, z2, trim_length(z2, z2_count), split * 2);

    workspace.rewind(mark);
}
#endif

// Toom-3 evaluates the two three-part polynomials at 0, 1, -1, 2 and
// infinity. Signed BigInt intermediates keep interpolation valid when the
// evaluation at -1 or intermediate coefficients are negative.

#ifndef BIGINT_FORCE_SCHOOLBOOK

// Toom-3 multiplication
void toom3_multiply(
    ScratchArena& workspace [[maybe_unused]],
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out,
    std::size_t depth [[maybe_unused]]
) {
    SCALAR_MUL_CALL(depth, false);
    SCALAR_MUL_TOOM();

    // Evaluate in signed arbitrary precision: the values at -1 and the
    // intermediate interpolation coefficients can be negative even though
    // the final product is non-negative.
    const std::size_t m = (std::max(na, nb) + 2) / 3;
    auto part = [m](const BigInt::Limb* limbs, std::size_t count, std::size_t i) {
        const std::size_t offset = i * m;
        if (offset >= count) return BigInt(0);
        const std::size_t length = std::min(m, count - offset);
        return BigInt::from_limbs(std::vector<BigInt::Limb>(limbs + offset,
                                                              limbs + offset + length));
    };
    const BigInt a0=part(a,na,0), a1=part(a,na,1), a2=part(a,na,2);
    const BigInt b0=part(b,nb,0), b1=part(b,nb,1), b2=part(b,nb,2);

    const BigInt eval1_a=a0+a1+a2, eval1_b=b0+b1+b2;
    const BigInt evalm1_a=a0-a1+a2, evalm1_b=b0-b1+b2;
    const BigInt eval2_a=a0+(a1<<1)+(a2<<2);
    const BigInt eval2_b=b0+(b1<<1)+(b2<<2);
    BigInt p0, p1, p4, pm1, p2;

#if !defined(BIGINT_ENABLE_MUL_STATS)
    // Limit each top-level Toom node to at most four CPU workers. A size
    // window keeps its child products below the parallel threshold so they
    // do not fan out into nested worker pools.
    if (scalar_detail::parallel_multiply_allowed &&
        PARALLEL_MULTIPLY_THRESHOLD != 0 &&
        nb >= PARALLEL_MULTIPLY_THRESHOLD &&
        nb - PARALLEL_MULTIPLY_THRESHOLD < PARALLEL_MULTIPLY_THRESHOLD) {
        auto f0=std::async(std::launch::async,[&]{return a0*b0;});
        auto f1=std::async(std::launch::async,[&]{return eval1_a*eval1_b;});
        auto f4=std::async(std::launch::async,[&]{return a2*b2;});
        pm1=evalm1_a*evalm1_b;
        p2=eval2_a*eval2_b;
        p0=f0.get(); p1=f1.get(); p4=f4.get();
    } else
#endif
    {
        p0=a0*b0;
        p1=eval1_a*eval1_b;
        p4=a2*b2;
        pm1=evalm1_a*evalm1_b;
        p2=eval2_a*eval2_b;
    }

    const BigInt c0 = p0;
    const BigInt c4 = p4;
    BigInt e = p1 - pm1;
    e >>= 1;
    BigInt f = p1 + pm1;
    f >>= 1;
    f -= c0;
    f -= c4;
    BigInt c3 = p2 - c0 - (e << 1) - (f << 2) - (c4 << 4);
    if (c3.divide_small(6) != 0)
        throw std::logic_error("Toom-3 interpolation was not exactly divisible");
    const BigInt c1 = e - c3;
    const BigInt c2 = f;

    BigInt result = c0 + (c1 << (32 * m)) +
                    (c2 << (64 * m)) + (c3 << (96 * m)) +
                    (c4 << (128 * m));
    if (result.is_negative())
        throw std::logic_error("Toom-3 produced a negative product");
    std::fill(out, out + na + nb, BigInt::Limb{0});
    const auto& limbs = result.magnitude_limbs();
    std::copy_n(limbs.begin(), std::min(limbs.size(), na + nb), out);
}
#endif

void multiply_recursive(
    ScratchArena& workspace [[maybe_unused]],
    const BigInt::Limb* a,
    std::size_t na,
    const BigInt::Limb* b,
    std::size_t nb,
    BigInt::Limb* out,
    std::size_t depth [[maybe_unused]],
    bool top_level [[maybe_unused]]
) {
    SCALAR_MUL_CALL(depth, top_level);

    if (na < nb) {
        std::swap(a, b);
        std::swap(na, nb);
    }

    std::fill(out, out + na + nb, BigInt::Limb{0});

    if (nb == 0)
        return;

#ifdef BIGINT_FORCE_SCHOOLBOOK
    SCALAR_MUL_SCHOOLBOOK();
    schoolbook_multiply(a, na, b, nb, out);
    return;
#else
    if (nb <= KARATSUBA_THRESHOLD) {
        SCALAR_MUL_SCHOOLBOOK();
        schoolbook_multiply(a, na, b, nb, out);
        return;
    }

    if (na >= nb * UNBALANCED_FACTOR) {
        multiply_chunked(workspace, a, na, b, nb, out, depth);
        return;
    }

    if (NTT_THRESHOLD != 0 && nb >= NTT_THRESHOLD) {
        SCALAR_MUL_NTT();
        const auto product = scalar_detail::multiply_ntt(
            std::span<const BigInt::Limb>(a, na),
            std::span<const BigInt::Limb>(b, nb)
        );
        std::copy(product.begin(), product.end(), out);
        return;
    }

    if (nb <= TOOM_THRESHOLD) {
        karatsuba_multiply(workspace, a, na, b, nb, out, depth);
        return;
    }

    toom3_multiply(workspace, a, na, b, nb, out, depth);
#endif
}

std::vector<BigInt::Limb> multiply_magnitude(
    const std::vector<BigInt::Limb>& a,
    const std::vector<BigInt::Limb>& b
) {
    if (a.empty() || b.empty())
        return {};

#ifdef BIGINT_ENABLE_MUL_STATS
    SCALAR_MUL_CALL(0, true);
#endif

    if (std::min(a.size(), b.size()) <= KARATSUBA_THRESHOLD) {
        SCALAR_MUL_SCHOOLBOOK();
        std::vector<BigInt::Limb> result(a.size() + b.size());
        schoolbook_multiply(
            a.data(), a.size(), b.data(), b.size(), result.data()
        );
        while (!result.empty() && result.back() == 0)
            result.pop_back();
        return result;
    }

    std::vector<BigInt::Limb> result(a.size() + b.size());

    // Bound the arena block size so small Karatsuba products do not allocate
    // a disproportionately large block, while large products still reuse
    // memory across the recursion.
    const std::size_t block_limbs =
        std::clamp<std::size_t>((a.size() + b.size()) * 2, 512, 65536);

    ScratchArena workspace(block_limbs);

    multiply_recursive(
        workspace,
        a.data(),
        a.size(),
        b.data(),
        b.size(),
        result.data(),
        0,
        false
    );

    while (!result.empty() && result.back() == 0)
        result.pop_back();

    return result;
}

// ---------------------------------------------------------------------------
// Division
// ---------------------------------------------------------------------------

// Fast reciprocal division for large, similarly-sized operands.  Knuth's
// algorithm is excellent for small divisors, but quadratic for the huge
// divisions used by integer square root and final Chudnovsky scaling.
bool divide_magnitude_reciprocal(
    const std::vector<BigInt::Limb>& dividend,
    const std::vector<BigInt::Limb>& divisor,
    std::vector<BigInt::Limb>& quotient_limbs,
    std::vector<BigInt::Limb>& remainder_limbs
) {
    const BigInt a = BigInt::from_limbs(dividend);
    const BigInt b = BigInt::from_limbs(divisor);
    const std::size_t a_bits = a.bit_length();
    const std::size_t b_bits = b.bit_length();
    constexpr std::size_t seed_bits = FAST_DIVISION_THRESHOLD > 1
        ? std::min<std::size_t>(4096, (FAST_DIVISION_THRESHOLD - 1) * 32)
        : 32;
    if (a_bits < b_bits || b_bits < seed_bits ||
        a_bits > std::numeric_limits<std::size_t>::max() - seed_bits - 2)
        return false;

    // Need quotient precision plus a few safety bits. With this choice,
    // flooring the reciprocal can make the quotient at most one too small.
    const std::size_t scale_bits = a_bits + 2;
    const std::size_t quotient_bits = scale_bits - b_bits;
    if (quotient_bits > std::numeric_limits<std::size_t>::max() - seed_bits)
        return false;

    const BigInt top = b >> (b_bits - seed_bits);

    // Seed from the leading limbs; Newton iteration approximately doubles
    // the number of correct bits on every pass. The seed stays below the
    // configured fast-division threshold to avoid recursively seeding itself.
    // approximately doubles the number of correct bits on every pass.
    BigInt reciprocal =
        (BigInt(1) << (quotient_bits + seed_bits)) / top;
    const BigInt scale = BigInt(1) << scale_bits;
    const BigInt twice_scale = scale << 1;

    for (std::size_t known_bits = seed_bits; known_bits < scale_bits;) {
        const BigInt error = twice_scale - b * reciprocal;
        if (error.is_negative())
            return false;
        BigInt next = (reciprocal * error) >> scale_bits;
        if (next == reciprocal)
            break;
        reciprocal = std::move(next);
        if (known_bits > scale_bits / 2)
            known_bits = scale_bits;
        else
            known_bits *= 2;
    }

    BigInt quotient = (a * reciprocal) >> scale_bits;
    BigInt remainder = a - quotient * b;

    // Correct the fixed-point reciprocal's final rounding. Normally this is
    // zero or one adjustment; retain a small bound and fall back safely if
    // the approximation ever falls outside that proven neighborhood.
    for (unsigned correction = 0; correction < 3; ++correction) {
        if (remainder.is_negative()) {
            quotient -= BigInt(1);
            remainder += b;
            continue;
        }
        if (remainder >= b) {
            quotient += BigInt(1);
            remainder -= b;
            continue;
        }
        quotient_limbs = quotient.magnitude_limbs();
        remainder_limbs = remainder.magnitude_limbs();
        return true;
    }
    return false;
}

std::pair<std::vector<BigInt::Limb>, std::vector<BigInt::Limb>>
divide_magnitude(
    const std::vector<BigInt::Limb>& dividend,
    const std::vector<BigInt::Limb>& divisor
) {
    using Limb = BigInt::Limb;

    if (divisor.empty())
        throw std::domain_error("BigInt division by zero");

    if (dividend.empty())
        return {{}, {}};

    if (compare_magnitude_vectors(dividend, divisor) < 0)
        return {{}, dividend};

    // Single-limb divisor fast path.
    if (divisor.size() == 1) {
        const std::uint64_t d = divisor[0];
        std::vector<Limb> quotient(dividend.size());
        std::uint64_t remainder = 0;

        for (std::size_t i = dividend.size(); i-- > 0;) {
            const std::uint64_t current =
                (remainder << 32) | dividend[i];

            quotient[i] = static_cast<Limb>(current / d);
            remainder = current % d;
        }

        while (!quotient.empty() && quotient.back() == 0)
            quotient.pop_back();

        std::vector<Limb> rest;
        if (remainder != 0)
            rest.push_back(static_cast<Limb>(remainder));

        return {std::move(quotient), std::move(rest)};
    }

    if (divisor.size() >= FAST_DIVISION_THRESHOLD &&
        dividend.size() >= divisor.size()) {
        std::vector<Limb> quotient;
        std::vector<Limb> remainder;
        if (divide_magnitude_reciprocal(
                dividend, divisor, quotient, remainder))
            return {std::move(quotient), std::move(remainder)};
        if (std::getenv("SCALAR_PROFILE"))
            std::cerr << "PROFILE reciprocal-division fallback dividend-limbs="
                      << dividend.size() << " divisor-limbs="
                      << divisor.size() << '\n';
    }

    // Knuth Algorithm D.
    const std::size_t n = dividend.size();
    const std::size_t m = divisor.size();

    const int shift = std::countl_zero(divisor.back());
    const unsigned normalized_shift = static_cast<unsigned>(shift);

    std::vector<Limb> vn(m);
    std::vector<Limb> un(n + 1, 0);

    if (normalized_shift == 0) {
        vn = divisor;
        std::copy(dividend.begin(), dividend.end(), un.begin());
    } else {
        Limb carry = 0;

        for (std::size_t i = 0; i < m; ++i) {
            const std::uint64_t current =
                (static_cast<std::uint64_t>(divisor[i])
                    << normalized_shift)
                | carry;

            vn[i] = static_cast<Limb>(current);
            carry = static_cast<Limb>(current >> 32);
        }

        carry = 0;

        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t current =
                (static_cast<std::uint64_t>(dividend[i])
                    << normalized_shift)
                | carry;

            un[i] = static_cast<Limb>(current);
            carry = static_cast<Limb>(current >> 32);
        }

        un[n] = carry;
    }

    std::vector<Limb> quotient(n - m + 1, 0);

    const std::uint64_t base = LIMB_BASE;

    for (std::size_t j = n - m + 1; j-- > 0;) {
        const std::uint64_t numerator =
            (static_cast<std::uint64_t>(un[j + m]) << 32)
            | un[j + m - 1];

        std::uint64_t qhat = numerator / vn[m - 1];
        std::uint64_t rhat = numerator % vn[m - 1];

        while (qhat >= base
               || qhat * vn[m - 2]
                    > ((rhat << 32) + un[j + m - 2])) {
            --qhat;
            rhat += vn[m - 1];

            if (rhat >= base)
                break;
        }

        std::uint64_t carry = 0;
        std::uint32_t borrow = 0;

        for (std::size_t i = 0; i < m; ++i) {
            const std::uint64_t product =
                qhat * vn[i] + carry;

            carry = product >> 32;

            const std::uint64_t sub =
                static_cast<std::uint64_t>(static_cast<Limb>(product))
                + borrow;

            const std::uint64_t current = un[j + i];

            un[j + i] = static_cast<Limb>(current - sub);
            borrow = current < sub ? 1U : 0U;
        }

        const std::uint64_t sub_top = carry + borrow;
        const std::uint64_t top = un[j + m];

        un[j + m] = static_cast<Limb>(top - sub_top);

        if (top < sub_top) {
            // qhat was one too large; add the divisor back.
            --qhat;

            std::uint64_t add_carry = 0;

            for (std::size_t i = 0; i < m; ++i) {
                const std::uint64_t sum =
                    static_cast<std::uint64_t>(un[j + i])
                    + vn[i]
                    + add_carry;

                un[j + i] = static_cast<Limb>(sum);
                add_carry = sum >> 32;
            }

            un[j + m] =
                static_cast<Limb>(un[j + m] + add_carry);
        }

        quotient[j] = static_cast<Limb>(qhat);
    }

    while (!quotient.empty() && quotient.back() == 0)
        quotient.pop_back();

    std::vector<Limb> remainder(m);

    if (normalized_shift == 0) {
        std::copy(un.begin(), un.begin() + m, remainder.begin());
    } else {
        for (std::size_t i = 0; i < m; ++i) {
            const std::uint64_t current =
                static_cast<std::uint64_t>(un[i]) >> normalized_shift;

            if (i + 1 < m) {
                remainder[i] = static_cast<Limb>(
                    current
                    | (static_cast<std::uint64_t>(un[i + 1])
                        << (32 - normalized_shift))
                );
            } else {
                remainder[i] = static_cast<Limb>(current);
            }
        }
    }

    while (!remainder.empty() && remainder.back() == 0)
        remainder.pop_back();

    return {std::move(quotient), std::move(remainder)};
}

// In-place division of a limb vector by a small divisor.
// Returns the remainder.
std::uint32_t divide_small_vector(
    std::vector<BigInt::Limb>& limbs,
    std::uint32_t divisor
) {
    std::uint64_t remainder = 0;

    for (std::size_t i = limbs.size(); i-- > 0;) {
        const std::uint64_t current =
            (remainder << 32) | limbs[i];

        limbs[i] = static_cast<BigInt::Limb>(current / divisor);
        remainder = current % divisor;
    }

    while (!limbs.empty() && limbs.back() == 0)
        limbs.pop_back();

    return static_cast<std::uint32_t>(remainder);
}

} // namespace

// ---------------------------------------------------------------------------
// Construction and representation
// ---------------------------------------------------------------------------

void BigInt::assign_signed(std::int64_t value) {
    limbs_.clear();
    negative_ = false;

    const std::uint64_t magnitude = magnitude_of(value);

    if (magnitude != 0) {
        limbs_.push_back(static_cast<Limb>(magnitude & LIMB_MASK));

        const Limb high = static_cast<Limb>(magnitude >> 32);
        if (high != 0)
            limbs_.push_back(high);
    }

    negative_ = value < 0 && magnitude != 0;
}

void BigInt::assign_unsigned(std::uint64_t value) {
    limbs_.clear();
    negative_ = false;

    if (value == 0)
        return;

    limbs_.push_back(static_cast<Limb>(value & LIMB_MASK));

    const Limb high = static_cast<Limb>(value >> 32);
    if (high != 0)
        limbs_.push_back(high);
}

BigInt::BigInt(std::string_view decimal) {
    if (decimal.empty())
        throw std::invalid_argument("BigInt: empty decimal string");

    std::size_t position = 0;
    bool negative = false;

    if (decimal[position] == '+' || decimal[position] == '-') {
        negative = decimal[position] == '-';
        ++position;
    }

    if (position == decimal.size())
        throw std::invalid_argument("BigInt: decimal string has no digits");

    for (std::size_t i = position; i < decimal.size(); ++i) {
        if (decimal[i] < '0' || decimal[i] > '9')
            throw std::invalid_argument("BigInt: invalid decimal digit");
    }

    const auto parse_chunk = [&decimal](
        std::size_t begin,
        std::size_t count
    ) -> std::uint32_t {
        std::uint32_t value = 0;

        for (std::size_t i = 0; i < count; ++i)
            value = value * 10 + static_cast<std::uint32_t>(
                decimal[begin + i] - '0'
            );

        return value;
    };

    const std::size_t digits = decimal.size() - position;
    std::size_t first_count = digits % DECIMAL_CHUNK_DIGITS;
    if (first_count == 0)
        first_count = DECIMAL_CHUNK_DIGITS;

    std::vector<std::uint32_t> chunks;
    chunks.reserve((digits + DECIMAL_CHUNK_DIGITS - 1) /
                   DECIMAL_CHUNK_DIGITS);
    chunks.push_back(parse_chunk(position, first_count));
    position += first_count;
    while (position < decimal.size()) {
        chunks.push_back(parse_chunk(position, DECIMAL_CHUNK_DIGITS));
        position += DECIMAL_CHUNK_DIGITS;
    }

    if (chunks.size() <= DECIMAL_DNC_THRESHOLD_CHUNKS) {
        if (chunks.front() != 0)
            limbs_.push_back(chunks.front());
        for (std::size_t i = 1; i < chunks.size(); ++i) {
            multiply_small(DECIMAL_BASE);
            add_small(chunks[i]);
        }
    } else {
        const auto powers = make_decimal_powers(chunks.size());
        const auto parse_range = [&](auto&& self, std::size_t first,
                                     std::size_t count) -> BigInt {
            if (count == 1)
                return BigInt(chunks[first]);
            const std::size_t right_count = std::bit_floor(count - 1);
            const std::size_t left_count = count - right_count;
            BigInt left = self(self, first, left_count);
            BigInt right = self(self, first + left_count, right_count);
            const std::size_t power_index = std::countr_zero(right_count);
            return left * powers[power_index] + right;
        };
        limbs_ = parse_range(parse_range, 0, chunks.size()).limbs_;
    }

    normalize();
    negative_ = negative && !limbs_.empty();
}

void BigInt::normalize() noexcept {
    while (!limbs_.empty() && limbs_.back() == 0)
        limbs_.pop_back();

    if (limbs_.empty())
        negative_ = false;
}

BigInt BigInt::from_limbs(std::vector<Limb> limbs) {
    BigInt result;
    result.limbs_ = std::move(limbs);
    result.normalize();
    return result;
}

// ---------------------------------------------------------------------------
// Inspection
// ---------------------------------------------------------------------------

bool BigInt::is_zero() const noexcept {
    return limbs_.empty();
}

bool BigInt::is_negative() const noexcept {
    return negative_;
}

bool BigInt::is_positive() const noexcept {
    return !limbs_.empty() && !negative_;
}

std::size_t BigInt::limb_count() const noexcept {
    return limbs_.size();
}

const std::vector<BigInt::Limb>& BigInt::magnitude_limbs() const noexcept {
    return limbs_;
}

std::size_t BigInt::bit_length() const noexcept {
    if (limbs_.empty())
        return 0;

    return (limbs_.size() - 1) * 32
        + static_cast<std::size_t>(std::bit_width(limbs_.back()));
}

std::size_t BigInt::trailing_zero_count() const noexcept {
    for (std::size_t i = 0; i < limbs_.size(); ++i) {
        if (limbs_[i] != 0)
            return i * 32 + static_cast<std::size_t>(
                std::countr_zero(limbs_[i])
            );
    }

    return 0;
}

bool BigInt::bit(std::size_t index) const noexcept {
    const std::size_t limb_index = index / 32;

    if (limb_index >= limbs_.size())
        return false;

    return ((limbs_[limb_index] >> (index % 32)) & 1U) != 0;
}

BigInt BigInt::abs() const {
    BigInt result = *this;
    result.negative_ = false;
    return result;
}

BigInt BigInt::operator-() const {
    BigInt result = *this;

    if (!result.is_zero())
        result.negative_ = !result.negative_;

    return result;
}

BigInt& BigInt::negate() noexcept {
    if (!limbs_.empty())
        negative_ = !negative_;

    return *this;
}

// ---------------------------------------------------------------------------
// Comparison
// ---------------------------------------------------------------------------

int BigInt::compare(const BigInt& other) const noexcept {
    if (negative_ != other.negative_)
        return negative_ ? -1 : 1;

    const int magnitude = compare_magnitude_vectors(limbs_, other.limbs_);
    return negative_ ? -magnitude : magnitude;
}

bool operator==(const BigInt& a, const BigInt& b) noexcept {
    return a.negative_ == b.negative_ && a.limbs_ == b.limbs_;
}

bool operator!=(const BigInt& a, const BigInt& b) noexcept {
    return !(a == b);
}

bool operator<(const BigInt& a, const BigInt& b) noexcept {
    return a.compare(b) < 0;
}

bool operator>(const BigInt& a, const BigInt& b) noexcept {
    return a.compare(b) > 0;
}

bool operator<=(const BigInt& a, const BigInt& b) noexcept {
    return a.compare(b) <= 0;
}

bool operator>=(const BigInt& a, const BigInt& b) noexcept {
    return a.compare(b) >= 0;
}

// ---------------------------------------------------------------------------
// Addition and subtraction
// ---------------------------------------------------------------------------

BigInt operator+(const BigInt& a, const BigInt& b) {
    if (a.negative_ == b.negative_) {
        BigInt result = BigInt::from_limbs(
            add_magnitude_vectors(a.limbs_, b.limbs_)
        );

        if (!result.is_zero())
            result.negative_ = a.negative_;

        return result;
    }

    const int magnitude = compare_magnitude_vectors(a.limbs_, b.limbs_);

    if (magnitude == 0)
        return BigInt{};

    BigInt result = magnitude > 0
        ? BigInt::from_limbs(
            subtract_magnitude_vectors(a.limbs_, b.limbs_)
        )
        : BigInt::from_limbs(
            subtract_magnitude_vectors(b.limbs_, a.limbs_)
        );

    result.negative_ = magnitude > 0 ? a.negative_ : b.negative_;
    return result;
}

BigInt operator-(const BigInt& a, const BigInt& b) {
    if (a.negative_ != b.negative_) {
        BigInt result = BigInt::from_limbs(
            add_magnitude_vectors(a.limbs_, b.limbs_));
        if (!result.is_zero())
            result.negative_ = a.negative_;
        return result;
    }

    const int magnitude = compare_magnitude_vectors(a.limbs_, b.limbs_);
    if (magnitude == 0)
        return BigInt{};
    BigInt result = magnitude > 0
        ? BigInt::from_limbs(subtract_magnitude_vectors(a.limbs_, b.limbs_))
        : BigInt::from_limbs(subtract_magnitude_vectors(b.limbs_, a.limbs_));
    result.negative_ = magnitude > 0 ? a.negative_ : !a.negative_;
    return result;
}

BigInt& BigInt::operator+=(const BigInt& rhs) {
    if (this == &rhs) {
        multiply_small(2);
        return *this;
    }
    if (negative_ == rhs.negative_) {
        add_magnitude_in_place(limbs_, rhs.limbs_);
        return *this;
    }

    const int magnitude = compare_magnitude_vectors(limbs_, rhs.limbs_);
    if (magnitude == 0) {
        limbs_.clear();
        negative_ = false;
    } else if (magnitude > 0) {
        subtract_magnitude_in_place(limbs_, rhs.limbs_);
    } else {
        std::vector<Limb> result = rhs.limbs_;
        subtract_magnitude_in_place(result, limbs_);
        limbs_ = std::move(result);
        negative_ = rhs.negative_;
    }
    return *this;
}

BigInt& BigInt::operator-=(const BigInt& rhs) {
    if (this == &rhs) {
        limbs_.clear();
        negative_ = false;
        return *this;
    }
    if (negative_ != rhs.negative_) {
        add_magnitude_in_place(limbs_, rhs.limbs_);
        return *this;
    }

    const int magnitude = compare_magnitude_vectors(limbs_, rhs.limbs_);
    if (magnitude == 0) {
        limbs_.clear();
        negative_ = false;
    } else if (magnitude > 0) {
        subtract_magnitude_in_place(limbs_, rhs.limbs_);
    } else {
        std::vector<Limb> result = rhs.limbs_;
        subtract_magnitude_in_place(result, limbs_);
        limbs_ = std::move(result);
        negative_ = !rhs.negative_;
    }
    return *this;
}

// ---------------------------------------------------------------------------
// Multiplication
// ---------------------------------------------------------------------------

BigInt operator*(const BigInt& a, const BigInt& b) {
    BigInt result = BigInt::from_limbs(
        multiply_magnitude(a.limbs_, b.limbs_)
    );

    result.negative_ = !result.is_zero()
        && (a.negative_ != b.negative_);

    return result;
}

BigInt& BigInt::operator*=(const BigInt& rhs) {
    *this = *this * rhs;
    return *this;
}

// ---------------------------------------------------------------------------
// Division and modulo
// ---------------------------------------------------------------------------

std::pair<BigInt, BigInt> BigInt::divmod(
    const BigInt& dividend,
    const BigInt& divisor
) {
    if (divisor.is_zero())
        throw std::domain_error("BigInt division by zero");

    auto [quotient_limbs, remainder_limbs] = divide_magnitude(
        dividend.limbs_,
        divisor.limbs_
    );

    BigInt quotient = BigInt::from_limbs(std::move(quotient_limbs));
    BigInt remainder = BigInt::from_limbs(std::move(remainder_limbs));

    quotient.negative_ = !quotient.is_zero()
        && (dividend.negative_ != divisor.negative_);

    // Truncation toward zero: the remainder has the dividend's sign.
    remainder.negative_ = !remainder.is_zero() && dividend.negative_;

    return {std::move(quotient), std::move(remainder)};
}

BigInt operator/(const BigInt& a, const BigInt& b) {
    return BigInt::divmod(a, b).first;
}

BigInt operator%(const BigInt& a, const BigInt& b) {
    return BigInt::divmod(a, b).second;
}

BigInt& BigInt::operator/=(const BigInt& rhs) {
    *this = *this / rhs;
    return *this;
}

BigInt& BigInt::operator%=(const BigInt& rhs) {
    *this = *this % rhs;
    return *this;
}

// ---------------------------------------------------------------------------
// Shifts
// ---------------------------------------------------------------------------

BigInt& BigInt::operator<<=(std::size_t bits) {
    if (is_zero() || bits == 0)
        return *this;

    const std::size_t words = bits / 32;
    const unsigned remainder = static_cast<unsigned>(bits % 32);

    if (words != 0)
        limbs_.insert(limbs_.begin(), words, Limb{0});

    if (remainder != 0) {
        Limb carry = 0;

        for (Limb& limb : limbs_) {
            const std::uint64_t current =
                (static_cast<std::uint64_t>(limb) << remainder)
                | carry;

            limb = static_cast<Limb>(current);
            carry = static_cast<Limb>(current >> 32);
        }

        if (carry != 0)
            limbs_.push_back(carry);
    }

    return *this;
}

BigInt& BigInt::operator>>=(std::size_t bits) {
    if (is_zero() || bits == 0)
        return *this;

    const std::size_t words = bits / 32;
    const unsigned remainder = static_cast<unsigned>(bits % 32);
    const bool was_negative = negative_;
    bool dropped_bits = false;

    if (words >= limbs_.size()) {
        dropped_bits = !limbs_.empty();
        limbs_.clear();

        if (was_negative && dropped_bits) {
            // floor(-m / 2^bits) == -1 when 0 < m < 2^bits.
            limbs_.push_back(1);
            negative_ = true;
        } else {
            negative_ = false;
        }

        return *this;
    }

    for (std::size_t i = 0; i < words; ++i) {
        if (limbs_[i] != 0)
            dropped_bits = true;
    }

    if (remainder != 0) {
        const Limb mask = static_cast<Limb>(
            (std::uint64_t{1} << remainder) - 1
        );

        if ((limbs_[words] & mask) != 0)
            dropped_bits = true;
    }

    std::vector<Limb> shifted(limbs_.begin() + words, limbs_.end());

    if (remainder != 0) {
        for (std::size_t i = 0; i < shifted.size(); ++i) {
            const std::uint64_t current =
                static_cast<std::uint64_t>(shifted[i]) >> remainder;

            if (i + 1 < shifted.size()) {
                const std::uint64_t high =
                    static_cast<std::uint64_t>(shifted[i + 1])
                    << (32 - remainder);

                shifted[i] = static_cast<Limb>(current | high);
            } else {
                shifted[i] = static_cast<Limb>(current);
            }
        }
    }

    limbs_ = std::move(shifted);
    normalize();

    if (was_negative && dropped_bits) {
        // Round toward negative infinity.  If normalization turned the
        // magnitude into zero, the floor is -1.
        if (limbs_.empty()) {
            limbs_.push_back(1);
            negative_ = true;
            return *this;
        }

        std::uint64_t carry = 1;

        for (Limb& limb : limbs_) {
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limb) + carry;

            limb = static_cast<Limb>(sum);
            carry = sum >> 32;

            if (carry == 0)
                break;
        }

        if (carry != 0)
            limbs_.push_back(static_cast<Limb>(carry));
    }

    return *this;
}

BigInt operator<<(BigInt value, std::size_t bits) {
    value <<= bits;
    return value;
}

BigInt operator>>(BigInt value, std::size_t bits) {
    value >>= bits;
    return value;
}

// ---------------------------------------------------------------------------
// Small-integer operations
// ---------------------------------------------------------------------------

BigInt& BigInt::multiply_small(std::uint32_t value) {
    if (value == 0 || is_zero()) {
        limbs_.clear();
        negative_ = false;
        return *this;
    }

    std::uint64_t carry = 0;

    for (Limb& limb : limbs_) {
        const std::uint64_t current =
            static_cast<std::uint64_t>(limb) * value + carry;

        limb = static_cast<Limb>(current);
        carry = current >> 32;
    }

    if (carry != 0)
        limbs_.push_back(static_cast<Limb>(carry));

    return *this;
}

BigInt& BigInt::add_small(std::uint32_t value) {
    if (value == 0)
        return *this;

    if (!negative_) {
        std::uint64_t carry = value;

        for (Limb& limb : limbs_) {
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limb) + carry;

            limb = static_cast<Limb>(sum);
            carry = sum >> 32;

            if (carry == 0)
                break;
        }

        if (carry != 0)
            limbs_.push_back(static_cast<Limb>(carry));

        return *this;
    }

    const std::uint64_t magnitude =
        limbs_.empty() ? 0 : limbs_[0];

    if (limbs_.size() > 1 || magnitude > value) {
        std::uint64_t borrow = value;

        for (Limb& limb : limbs_) {
            const std::uint64_t current = limb;

            if (current < borrow) {
                limb = static_cast<Limb>(
                    current + LIMB_BASE - borrow
                );
                borrow = 1;
            } else {
                limb = static_cast<Limb>(current - borrow);
                borrow = 0;

                if (borrow == 0)
                    break;
            }
        }

        normalize();
        return *this;
    }

    // |*this| <= value: the result is positive (or zero).
    const std::uint64_t difference = static_cast<std::uint64_t>(value) - magnitude;
    limbs_.clear();
    negative_ = false;

    if (difference != 0) {
        limbs_.push_back(static_cast<Limb>(difference));

        const Limb high = static_cast<Limb>(difference >> 32);
        if (high != 0)
            limbs_.push_back(high);
    }

    return *this;
}

BigInt& BigInt::subtract_small(std::uint32_t value) {
    if (value == 0)
        return *this;

    if (negative_) {
        std::uint64_t carry = value;

        for (Limb& limb : limbs_) {
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limb) + carry;

            limb = static_cast<Limb>(sum);
            carry = sum >> 32;

            if (carry == 0)
                break;
        }

        if (carry != 0)
            limbs_.push_back(static_cast<Limb>(carry));

        return *this;
    }

    const std::uint64_t magnitude =
        limbs_.empty() ? 0 : limbs_[0];

    if (limbs_.size() > 1 || magnitude >= value) {
        std::uint64_t borrow = value;

        for (Limb& limb : limbs_) {
            const std::uint64_t current = limb;

            if (current < borrow) {
                limb = static_cast<Limb>(
                    current + LIMB_BASE - borrow
                );
                borrow = 1;
            } else {
                limb = static_cast<Limb>(current - borrow);
                borrow = 0;

                if (borrow == 0)
                    break;
            }
        }

        normalize();
        return *this;
    }

    // |*this| < value: the result is negative.
    const std::uint64_t difference = value - magnitude;
    limbs_.clear();
    negative_ = true;

    if (difference != 0) {
        limbs_.push_back(static_cast<Limb>(difference));

        const Limb high = static_cast<Limb>(difference >> 32);
        if (high != 0)
            limbs_.push_back(high);
    }

    return *this;
}

std::uint32_t BigInt::divide_small(std::uint32_t divisor) {
    if (divisor == 0)
        throw std::domain_error("BigInt division by zero");

    std::uint64_t remainder = 0;

    for (std::size_t i = limbs_.size(); i-- > 0;) {
        const std::uint64_t current =
            (remainder << 32) | limbs_[i];

        limbs_[i] = static_cast<Limb>(current / divisor);
        remainder = current % divisor;
    }

    normalize();
    return static_cast<std::uint32_t>(remainder);
}

std::uint32_t BigInt::mod_small(std::uint32_t divisor) const {
    if (divisor == 0)
        throw std::domain_error("BigInt division by zero");

    std::uint64_t remainder = 0;

    for (std::size_t i = limbs_.size(); i-- > 0;) {
        const std::uint64_t current =
            (remainder << 32) | limbs_[i];

        remainder = current % divisor;
    }

    return static_cast<std::uint32_t>(remainder);
}

// ---------------------------------------------------------------------------
// Exponentiation and integer square root
// ---------------------------------------------------------------------------

BigInt BigInt::pow(std::uint64_t exponent) const {
    BigInt result(1);
    BigInt base = *this;

    while (exponent != 0) {
        if ((exponent & 1) != 0)
            result *= base;

        exponent >>= 1;

        if (exponent != 0)
            base *= base;
    }

    return result;
}

BigInt BigInt::isqrt() const {
    if (negative_)
        throw std::domain_error("BigInt isqrt of negative value");

    if (is_zero())
        return BigInt{};

    const std::size_t bits = bit_length();
    BigInt estimate;
    if (bits > 65537) {
        // Compute a high-precision seed from the leading 65536 bits. The
        // omitted suffix is less than one unit at that scale, so adding two
        // to the truncated root makes the shifted seed an upper bound.
        constexpr std::size_t seed_bits = 65536;
        std::size_t dropped = bits - seed_bits;
        if (dropped & 1U)
            --dropped;
        const BigInt leading = *this >> dropped;
        estimate = (leading.isqrt() + BigInt(2)) << (dropped / 2);
    } else if (bits >= 126) {
        // For medium values, a long-double seed from 126 leading bits gives
        // substantially more initial precision than a power-of-two seed.
        const std::size_t dropped = bits - 126;
        const BigInt top = *this >> dropped;
        long double mantissa = 0;
        const auto& limbs = top.magnitude_limbs();
        for (std::size_t i = limbs.size(); i-- > 0;)
            mantissa = std::ldexp(mantissa, 32) + limbs[i];
        if (dropped & 1U)
            mantissa *= 2.0L;
        const auto root_seed =
            static_cast<std::uint64_t>(std::sqrt(mantissa)) + 4;
        estimate = BigInt(root_seed) << (dropped / 2);
    } else if (bits >= 64) {
        const std::size_t dropped = bits - 64;
        const std::uint64_t top = (*this >> dropped).to_uint64();
        long double mantissa = static_cast<long double>(top);
        if (dropped & 1U)
            mantissa *= 2.0L;
        const auto root_seed =
            static_cast<std::uint64_t>(std::sqrt(mantissa)) + 2;
        estimate = BigInt(root_seed) << (dropped / 2);
    } else {
        // Retain the simple exact seed for small values.
        estimate = BigInt(1) << ((bits + 1) / 2);
    }

    if (bits >= 4096 && bits <= (std::numeric_limits<std::size_t>::max() - 4) / 2) {
        const BigInt initial_estimate = estimate;
        const std::size_t precision = bits + 2;
        const BigInt scale = BigInt(1) << precision;
        const BigInt scale_squared = scale * scale;
        BigInt reciprocal = scale / estimate;
        bool iteration_failed = false;

        // Integer reciprocal-square-root Newton iteration.  Its relative error
        // approximately squares each pass; the existing estimate supplies the
        // initial precision, avoiding a sequence of full-width divisions.
        for (unsigned iteration = 0; iteration < 64; ++iteration) {
            const BigInt error = BigInt(3) * scale_squared -
                                 *this * reciprocal * reciprocal;
            if (error.is_negative()) {
                iteration_failed = true;
                break;
            }
            BigInt next = (reciprocal * error) >> (2 * precision + 1);
            if (next == reciprocal)
                break;
            if (next < reciprocal) {
                iteration_failed = true;
                break;
            }
            reciprocal = std::move(next);
            if (iteration == 63)
                iteration_failed = true;
        }

        BigInt root = (*this * reciprocal) >> precision;
        for (unsigned correction = 0; !iteration_failed && correction < 8;
             ++correction) {
            const BigInt square = root * root;
            if (square > *this) {
                root -= BigInt(1);
                continue;
            }
            const BigInt next = root + BigInt(1);
            if (next * next <= *this) {
                root = next;
                continue;
            }
            return root;
        }

        if (std::getenv("SCALAR_PROFILE"))
            std::cerr << "PROFILE isqrt reciprocal correction exceeded; using division fallback\n";

        // Preserve the exact original algorithm as a safety net if an
        // approximation or correction ever leaves its expected neighborhood.
        estimate = initial_estimate;
    }

    while (true) {
        BigInt next = (estimate + (*this / estimate)) >> 1;

        if (next >= estimate)
            return estimate;

        estimate = std::move(next);
    }
}

BigInt BigInt::gcd(BigInt a, BigInt b) {
    a = a.abs(); b = b.abs();
    while (!b.is_zero()) {
        BigInt r = a % b;
        a = std::move(b); b = std::move(r);
    }
    return a;
}

std::tuple<BigInt, BigInt, BigInt> BigInt::extended_gcd(
    const BigInt& a, const BigInt& b
) {
    BigInt old_r = a.abs(), r = b.abs();
    BigInt old_s(1), s(0), old_t(0), t(1);
    while (!r.is_zero()) {
        BigInt q = old_r / r;
        BigInt next_r = old_r - q * r;
        old_r = std::move(r); r = std::move(next_r);
        BigInt next_s = old_s - q * s;
        old_s = std::move(s); s = std::move(next_s);
        BigInt next_t = old_t - q * t;
        old_t = std::move(t); t = std::move(next_t);
    }
    if (a.is_negative()) old_s.negate();
    if (b.is_negative()) old_t.negate();
    return {old_r, old_s, old_t};
}

BigInt BigInt::mod_pow(BigInt base, const BigInt& exponent,
                       const BigInt& modulus) {
    if (exponent.is_negative())
        throw std::domain_error("negative modular exponent");
    if (modulus <= BigInt(0))
        throw std::domain_error("modular exponentiation requires positive modulus");
    if (modulus == BigInt(1)) return BigInt(0);
    base %= modulus;
    if (base.is_negative()) base += modulus;
    BigInt e = exponent;
    BigInt result = BigInt(1) % modulus;
    while (!e.is_zero()) {
        if (e.bit(0)) result = (result * base) % modulus;
        e >>= 1;
        if (!e.is_zero()) base = (base * base) % modulus;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Fixed-width conversion
// ---------------------------------------------------------------------------

std::int64_t BigInt::to_int64() const {
    if (limbs_.size() > 2)
        throw std::overflow_error("BigInt value does not fit in int64_t");

    std::uint64_t magnitude = 0;

    if (!limbs_.empty()) {
        magnitude = limbs_[0];

        if (limbs_.size() > 1)
            magnitude |= static_cast<std::uint64_t>(limbs_[1]) << 32;
    }

    constexpr std::uint64_t positive_limit =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    constexpr std::uint64_t negative_limit =
        positive_limit + 1;

    if (negative_) {
        if (magnitude > negative_limit)
            throw std::overflow_error("BigInt value does not fit in int64_t");

        if (magnitude == negative_limit)
            return std::numeric_limits<std::int64_t>::min();

        return -static_cast<std::int64_t>(magnitude);
    }

    if (magnitude > positive_limit)
        throw std::overflow_error("BigInt value does not fit in int64_t");

    return static_cast<std::int64_t>(magnitude);
}

std::uint64_t BigInt::to_uint64() const {
    if (negative_ && !is_zero())
        throw std::overflow_error("BigInt value does not fit in uint64_t");

    if (limbs_.size() > 2)
        throw std::overflow_error("BigInt value does not fit in uint64_t");

    std::uint64_t magnitude = 0;

    if (!limbs_.empty()) {
        magnitude = limbs_[0];

        if (limbs_.size() > 1)
            magnitude |= static_cast<std::uint64_t>(limbs_[1]) << 32;
    }

    return magnitude;
}

// ---------------------------------------------------------------------------
// Decimal formatting
// ---------------------------------------------------------------------------

std::string BigInt::to_string() const {
    if (is_zero())
        return "0";

    const auto format_small = [](const BigInt& value) {
        std::vector<Limb> work = value.limbs_;
        std::vector<std::uint32_t> chunks;
        while (!work.empty())
            chunks.push_back(divide_small_vector(work, DECIMAL_BASE));
        std::string result = std::to_string(chunks.back());
        for (std::size_t i = chunks.size() - 1; i-- > 0;) {
            const std::string chunk = std::to_string(chunks[i]);
            result.append(DECIMAL_CHUNK_DIGITS - chunk.size(), '0');
            result += chunk;
        }
        return result;
    };

    BigInt magnitude = abs();
    std::string digits;
    if (magnitude.limb_count() < FAST_DIVISION_THRESHOLD * 2) {
        digits = format_small(magnitude);
    } else {
        const long double estimated = std::ceil(
            static_cast<long double>(magnitude.bit_length()) *
            std::log10(2.0L) / DECIMAL_CHUNK_DIGITS);
        std::size_t chunk_count = std::max<std::size_t>(
            1, static_cast<std::size_t>(estimated));
        const auto powers = make_decimal_powers(chunk_count + 1);
        while (chunk_count > 1 &&
               magnitude < decimal_power_for_chunks(chunk_count - 1, powers))
            --chunk_count;
        while (magnitude >= decimal_power_for_chunks(chunk_count, powers))
            ++chunk_count;

        const auto format_range = [&](auto&& self, const BigInt& value,
                                      std::size_t count) -> std::string {
            if (count <= DECIMAL_DNC_THRESHOLD_CHUNKS)
                return format_small(value);
            const std::size_t right_count = std::bit_floor(count - 1);
            const std::size_t left_count = count - right_count;
            const BigInt& divisor = powers[std::countr_zero(right_count)];
            auto [left, right] = BigInt::divmod(value, divisor);
            std::string left_text = self(self, left, left_count);
            std::string right_text = self(self, right, right_count);
            const std::size_t right_width = right_count * DECIMAL_CHUNK_DIGITS;
            if (right_text.size() < right_width)
                right_text.insert(0, right_width - right_text.size(), '0');
            return left_text + right_text;
        };
        digits = format_range(format_range, magnitude, chunk_count);
    }

    if (negative_)
        digits.insert(digits.begin(), '-');
    return digits;
}

#ifdef BIGINT_ENABLE_MUL_STATS
BigIntMulStats bigint_mul_stats() noexcept {
    BigIntMulStats stats;
    stats.top_level_calls = g_mul_stats.top_level_calls.load(std::memory_order_relaxed);
    stats.recursive_calls = g_mul_stats.recursive_calls.load(std::memory_order_relaxed);
    stats.schoolbook_calls = g_mul_stats.schoolbook_calls.load(std::memory_order_relaxed);
    stats.karatsuba_calls = g_mul_stats.karatsuba_calls.load(std::memory_order_relaxed);
    stats.chunked_calls = g_mul_stats.chunked_calls.load(std::memory_order_relaxed);
    stats.toom_calls = g_mul_stats.toom_calls.load(std::memory_order_relaxed);
    stats.ntt_calls = g_mul_stats.ntt_calls.load(std::memory_order_relaxed);
    stats.max_depth = g_mul_stats.max_depth.load(std::memory_order_relaxed);
    return stats;
}

void bigint_reset_mul_stats() noexcept {
    g_mul_stats.top_level_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.recursive_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.schoolbook_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.karatsuba_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.chunked_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.toom_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.ntt_calls.store(0, std::memory_order_relaxed);
    g_mul_stats.max_depth.store(0, std::memory_order_relaxed);
}
#endif
