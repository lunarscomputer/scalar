#include "bigint.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

int passed = 0;

std::vector<BigInt::Limb> normalized(std::vector<BigInt::Limb> limbs) {
    while (!limbs.empty() && limbs.back() == 0)
        limbs.pop_back();
    return limbs;
}

std::vector<BigInt::Limb> reference_multiply(
    const std::vector<BigInt::Limb>& left,
    const std::vector<BigInt::Limb>& right
) {
    const std::vector<BigInt::Limb> a = normalized(left);
    const std::vector<BigInt::Limb> b = normalized(right);

    if (a.empty() || b.empty())
        return {};

    std::vector<BigInt::Limb> result(a.size() + b.size(), 0);

    for (std::size_t i = 0; i < a.size(); ++i) {
        std::uint64_t carry = 0;

        for (std::size_t j = 0; j < b.size(); ++j) {
            const std::uint64_t current =
                static_cast<std::uint64_t>(a[i]) * b[j]
                + result[i + j]
                + carry;

            result[i + j] = static_cast<BigInt::Limb>(current & 0xFFFFFFFFULL);
            carry = current >> 32;
        }

        result[i + b.size()] = static_cast<BigInt::Limb>(carry);
    }

    return normalized(std::move(result));
}

[[noreturn]] void fail(const std::string& message) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

void expect(bool condition, const std::string& message) {
    if (!condition)
        fail(message);
    ++passed;
}

void expect_equal(const BigInt& actual, const BigInt& expected,
                  const std::string& message) {
    if (actual != expected) {
        std::cerr << message << '\n'
                  << "  actual:   " << actual.to_string() << '\n'
                  << "  expected: " << expected.to_string() << '\n';
        std::exit(1);
    }
    ++passed;
}

void expect_zero_canonical(const BigInt& value, const std::string& message) {
    if (!value.is_zero())
        return;

    if (value.is_negative())
        fail(message + ": negative zero");
    if (value.limb_count() != 0)
        fail(message + ": zero has limbs");
    if (value.to_string() != "0")
        fail(message + ": zero formats as " + value.to_string());
    ++passed;
}

void expect_product(
    const std::vector<BigInt::Limb>& left,
    const std::vector<BigInt::Limb>& right,
    const std::string& message
) {
    const BigInt actual = BigInt::from_limbs(left) * BigInt::from_limbs(right);
    const BigInt expected =
        BigInt::from_limbs(reference_multiply(left, right));
    expect_equal(actual, expected, message);
}

std::vector<BigInt::Limb> random_limbs(std::size_t count,
                                      std::mt19937_64& rng) {
    std::vector<BigInt::Limb> limbs(count);

    for (auto& limb : limbs)
        limb = static_cast<BigInt::Limb>(rng());

    if (!limbs.empty())
        limbs.back() |= 0x80000000U;

    return limbs;
}

std::vector<BigInt::Limb> all_ones(std::size_t count) {
    return std::vector<BigInt::Limb>(count, 0xFFFFFFFFU);
}

// (B^n - 1)^2 = B^{2n} - 2 B^n + 1
std::vector<BigInt::Limb> all_ones_square(std::size_t count) {
    if (count == 0)
        return {};

    std::vector<BigInt::Limb> limbs(count * 2, 0);
    limbs[0] = 1;
    limbs[count] = 0xFFFFFFFEU;

    for (std::size_t i = count + 1; i < limbs.size(); ++i)
        limbs[i] = 0xFFFFFFFFU;

    return normalized(std::move(limbs));
}

BigInt random_bigint(std::size_t count, std::mt19937_64& rng) {
    BigInt value = BigInt::from_limbs(random_limbs(count, rng));

    if (count != 0 && (rng() & 1) != 0)
        value = -value;

    return value;
}

void check_signs(const BigInt& a, const BigInt& b,
                 const std::string& message) {
    const BigInt product = a * b;
    const BigInt negative_a = -a;
    const BigInt negative_b = -b;

    expect_equal(negative_a * b, -product, message + " (-a)*b");
    expect_equal(a * negative_b, -product, message + " a*(-b)");
    expect_equal(negative_a * negative_b, product, message + " (-a)*(-b)");

    if (product.is_zero())
        expect_zero_canonical(product, message + " product zero");
}

void check_division(const BigInt& a, const BigInt& b,
                    const std::string& message) {
    if (b.is_zero())
        fail(message + ": test divisor is zero");

    const auto [q, r] = BigInt::divmod(a, b);

    expect_equal(q * b + r, a, message + ": a = q*b + r");
    expect(r.abs() < b.abs(), message + ": |r| < |b|");
    expect(r.is_zero() || r.is_negative() == a.is_negative(),
           message + ": remainder sign");
    expect_equal(a / b, q, message + ": operator /");
    expect_equal(a % b, r, message + ": operator %");
    expect_zero_canonical(q, message + ": quotient zero");
    expect_zero_canonical(r, message + ": remainder zero");
}

void check_shifts(const BigInt& value, std::size_t shift,
                  const std::string& message) {
    const BigInt power = BigInt(1) << shift;
    const BigInt left = value << shift;

    expect_equal(left, value * power, message + ": left shift is multiply");

    const BigInt right = value >> shift;

    // Arithmetic right shift is floor division by 2^shift.
    expect(right * power <= value, message + ": right shift lower bound");
    expect((right + BigInt(1)) * power > value,
           message + ": right shift upper bound");

    if (!value.is_negative())
        expect_equal((value << shift) >> shift, value,
                     message + ": positive shift round trip");
}

void check_small_operations(const BigInt& value, std::uint32_t small,
                            const std::string& message) {
    {
        BigInt actual = value;
        actual.add_small(small);
        expect_equal(actual, value + BigInt(small), message + ": add_small");
    }

    {
        BigInt actual = value;
        actual.subtract_small(small);
        expect_equal(actual, value - BigInt(small),
                     message + ": subtract_small");
    }

    {
        BigInt actual = value;
        actual.multiply_small(small);
        expect_equal(actual, value * BigInt(small),
                     message + ": multiply_small");
    }

    if (small == 0)
        return;

    {
        BigInt actual = value;
        const std::uint32_t remainder = actual.divide_small(small);
        const auto [expected_q, expected_r] =
            BigInt::divmod(value, BigInt(small));

        expect_equal(actual, expected_q, message + ": divide_small quotient");
        expect_equal(BigInt(remainder), expected_r.abs(),
                     message + ": divide_small remainder");
    }

    const auto [expected_q, expected_r] =
        BigInt::divmod(value, BigInt(small));
    (void)expected_q;
    expect_equal(BigInt(value.mod_small(small)), expected_r.abs(),
                 message + ": mod_small");
}

void check_isqrt(const BigInt& value, const std::string& message) {
    const BigInt root = value.isqrt();
    expect(root * root <= value, message + ": root^2 <= value");
    expect((root + BigInt(1)) * (root + BigInt(1)) > value,
           message + ": (root+1)^2 > value");
    expect(root >= BigInt(0), message + ": root non-negative");
}

} // namespace

int main() {
    constexpr std::uint64_t seed = 0x57A655E1ULL;
    std::mt19937_64 rng(seed);

    // ------------------------------------------------------------------
    // Multiplication: hand-picked and structural cases
    // ------------------------------------------------------------------
    expect_product({}, {}, "0 * 0");
    expect_product({}, {1, 2, 3}, "0 * n");
    expect_product({0, 0, 0}, {0xFFFFFFFFU, 0, 9}, "zero limbs * n");
    expect_product({0xFFFFFFFFU}, {0xFFFFFFFFU}, "max limb * max limb");

    const std::vector<BigInt::Limb> sparse =
        {1, 0, 0, 0xFFFFFFFFU, 0, 5, 0};
    expect_product(sparse, {0, 0, 7, 0, 0x80000000U}, "internal zeros");
    expect_equal(
        BigInt::from_limbs(sparse) * BigInt::from_limbs({9}),
        BigInt::from_limbs(normalized(sparse)) * BigInt(9),
        "leading zero limbs"
    );

    for (const std::size_t size : {1U, 2U, 31U, 32U, 95U, 96U, 97U,
                                   128U, 255U, 256U, 257U, 300U, 511U,
                                   1024U, 1025U, 4096U,
                                   8192U, 8193U, 16384U}) {
        const std::vector<BigInt::Limb> ones = all_ones(size);
        expect_equal(
            BigInt::from_limbs(ones) * BigInt::from_limbs(ones),
            BigInt::from_limbs(all_ones_square(size)),
            "all-ones square " + std::to_string(size)
        );
    }

    for (int trial = 0; trial < 300; ++trial) {
        const std::size_t left_count = rng() % 129;
        const std::size_t right_count = rng() % 129;
        expect_product(
            random_limbs(left_count, rng),
            random_limbs(right_count, rng),
            "random <=128 trial " + std::to_string(trial)
        );
    }

    for (int trial = 0; trial < 40; ++trial) {
        const std::size_t left_count = rng() % 513;
        const std::size_t right_count = rng() % 513;
        expect_product(
            random_limbs(left_count, rng),
            random_limbs(right_count, rng),
            "random <=512 trial " + std::to_string(trial)
        );
    }

    expect_product(random_limbs(8193, rng), random_limbs(8193, rng),
                   "random Toom-3 operands at crossover");

    for (const auto [left_count, right_count] : {
            std::pair<std::size_t, std::size_t>{1, 16384},
            {16384, 2},
            {3, 5000},
            {95, 96},
            {96, 96},
            {96, 97},
            {97, 200},
            {1000, 2500},
            {2048, 2048},
            {4096, 1536},
        }) {
        expect_product(
            random_limbs(left_count, rng),
            random_limbs(right_count, rng),
            "sized " + std::to_string(left_count) + " x "
                + std::to_string(right_count)
        );
    }

    const std::vector<BigInt::Limb> alternating_a = [] {
        std::vector<BigInt::Limb> limbs(300);

        for (std::size_t i = 0; i < limbs.size(); ++i)
            limbs[i] = (i % 2 == 0) ? 0 : 0xFFFFFFFFU;

        limbs.back() = 0xFFFFFFFFU;
        return limbs;
    }();
    const std::vector<BigInt::Limb> alternating_b(180, 0xFFFFFFFFU);
    expect_product(alternating_a, alternating_b,
                   "alternating and max limbs");

    for (const std::size_t size : {80U, 200U, 1000U}) {
        const BigInt a = BigInt::from_limbs(random_limbs(size, rng));
        const BigInt b = BigInt::from_limbs(random_limbs(size / 2 + 1, rng));
        const BigInt c = BigInt::from_limbs(random_limbs(size / 3 + 3, rng));

        expect_equal(a * (b + c), a * b + a * c,
                     "distributive " + std::to_string(size));
        check_signs(a, b, "signs " + std::to_string(size));
    }

    for (const std::size_t size : {100U, 500U, 2000U, 8192U}) {
        const BigInt a = BigInt::from_limbs(random_limbs(size, rng));
        expect_equal(
            (a + BigInt(1)) * (a - BigInt(1)),
            a * a - BigInt(1),
            "(a+1)(a-1) at " + std::to_string(size)
        );
    }

    // ------------------------------------------------------------------
    // Addition/subtraction identities on large operands
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 100; ++trial) {
        const BigInt a = random_bigint(rng() % 1024, rng);
        const BigInt b = random_bigint(rng() % 1024, rng);

        expect_equal(a + b, b + a, "addition commutativity");
        expect_equal((a + b) - b, a, "addition/subtraction inverse");
        expect_equal(a - b, -(b - a), "subtraction antisymmetry");
        expect_zero_canonical(a + (-a), "additive inverse zero");
        expect((a <= b) == (compare(a, b) <= 0), "comparison consistency");
    }

    // ------------------------------------------------------------------
    // Division and modulo
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 160; ++trial) {
        const std::size_t a_count = rng() % 700 + 1;
        const std::size_t b_count = rng() % std::min<std::size_t>(a_count, 350) + 1;
        const BigInt a = random_bigint(a_count, rng);
        const BigInt b = random_bigint(b_count, rng);

        check_division(a, b, "random division trial " + std::to_string(trial));
    }

    for (int trial = 0; trial < 24; ++trial) {
        const std::size_t a_count = rng() % 4096 + 1;
        const std::size_t b_count = rng() % 1025 + 1;
        const BigInt a = random_bigint(a_count, rng);
        const BigInt b = random_bigint(b_count, rng);

        check_division(a, b, "large division trial " + std::to_string(trial));
    }

    // Force reciprocal-division tests in the threshold-64 test binaries.
    for (const std::size_t divisor_size : {63U, 64U, 65U}) {
        const BigInt divisor = BigInt::from_limbs(random_limbs(divisor_size, rng));
        for (const std::size_t quotient_size : {
                 1U, 4U, 29U, 64U, 128U, 640U}) {
            const BigInt quotient =
                BigInt::from_limbs(random_limbs(quotient_size, rng));
            const BigInt remainder = BigInt::from_limbs(
                random_limbs(std::min<std::size_t>(divisor_size, 16), rng));
            check_division(divisor * quotient + remainder, divisor,
                           "reciprocal division quotient-size test");
        }
        const BigInt ones = BigInt::from_limbs(all_ones(divisor_size));
        const BigInt power = BigInt(1) << (divisor_size * 32);
        check_division(power - BigInt(1), ones,
                       "reciprocal division B^n-1 by all-ones");
    }

    for (const std::size_t size : {1U, 2U, 31U, 32U, 95U, 96U, 97U,
                                   127U, 128U, 255U, 256U, 511U, 512U,
                                   1023U, 1024U, 2048U}) {
        const BigInt value = BigInt::from_limbs(random_limbs(size, rng));
        const BigInt ones = BigInt::from_limbs(all_ones(size));
        const BigInt power = BigInt(1) << (size * 32);

        check_division(value, BigInt(1),
                       "divide by one at " + std::to_string(size));
        check_division(value, ones,
                       "divide by all-ones at " + std::to_string(size));
        check_division(value, value,
                       "divide by self at " + std::to_string(size));
        check_division(value, value + BigInt(1),
                       "divide by larger at " + std::to_string(size));
        check_division(power + value, value,
                       "divide by value at " + std::to_string(size));
        check_division(power - BigInt(1), ones,
                       "B^n-1 by all-ones at " + std::to_string(size));
    }

    // ------------------------------------------------------------------
    // Shifts
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 250; ++trial) {
        const BigInt value = random_bigint(rng() % 400 + 1, rng);
        const std::size_t shift = rng() % 2500;

        check_shifts(value, shift,
                     "shift trial " + std::to_string(trial));
    }

    for (const BigInt& value : {
            BigInt(0), BigInt(1), BigInt(-1), BigInt(7), BigInt(-7),
            BigInt(8), BigInt(-8), BigInt(1).pow(300),
            -(BigInt(1).pow(300))}) {
        for (const std::size_t shift : {0U, 1U, 31U, 32U, 33U, 64U,
                                        1000U, 5000U}) {
            check_shifts(value, shift, "specific shift");
        }
    }

    // ------------------------------------------------------------------
    // Small-integer operations
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 300; ++trial) {
        const BigInt value = random_bigint(rng() % 300, rng);
        const std::uint32_t small = static_cast<std::uint32_t>(rng());

        check_small_operations(
            value, small,
            "small operation trial " + std::to_string(trial)
        );
    }

    for (const std::uint32_t small : {
            0U, 1U, 2U, 3U, 0x7FFFFFFFU, 0x80000000U, 0xFFFFFFFFU}) {
        for (const BigInt& value : {
                BigInt(0), BigInt(1), BigInt(-1), BigInt(7), BigInt(-7),
                BigInt(std::numeric_limits<std::uint64_t>::max()),
                -BigInt(std::numeric_limits<std::uint64_t>::max())}) {
            check_small_operations(value, small, "specific small operation");
        }
    }

    // ------------------------------------------------------------------
    // Exponentiation and integer square root
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 80; ++trial) {
        const BigInt base = random_bigint(rng() % 24, rng);
        const std::uint64_t exponent = rng() % 20;

        BigInt reference(1);

        for (std::uint64_t i = 0; i < exponent; ++i)
            reference *= base;

        expect_equal(base.pow(exponent), reference,
                     "pow trial " + std::to_string(trial));
    }

    for (int trial = 0; trial < 120; ++trial) {
        const BigInt root = random_bigint(rng() % 260 + 1, rng).abs();
        const BigInt square = root * root;

        expect_equal(square.isqrt(), root,
                     "isqrt perfect square " + std::to_string(trial));
        check_isqrt(square, "isqrt square");
        check_isqrt(square + BigInt(1), "isqrt square+1");

        if (square > BigInt(0))
            check_isqrt(square - BigInt(1), "isqrt square-1");

        check_isqrt(random_bigint(rng() % 520 + 1, rng).abs(),
                    "isqrt random");
    }

    // Exercise both sides of the reciprocal path's 4096-bit threshold.
    for (std::size_t root_bits : {2047U, 2048U, 2049U}) {
        const BigInt root = BigInt(1) << (root_bits - 1);
        const BigInt square = root * root;
        expect_equal(square.isqrt(), root, "isqrt threshold perfect square");
        check_isqrt(square - BigInt(1), "isqrt threshold square-1");
        check_isqrt(square + BigInt(1), "isqrt threshold square+1");
    }

    // The large-seed branch starts above 65537 input bits. Include a square,
    // neighbouring values, and a dense all-ones input on either side.
    const BigInt large_root = BigInt(1) << 32768;
    const BigInt large_square = large_root * large_root;
    expect_equal(large_square.isqrt(), large_root,
                 "isqrt recursive seed perfect square");
    check_isqrt(large_square - BigInt(1), "isqrt recursive seed square-1");
    check_isqrt(large_square + BigInt(1), "isqrt recursive seed square+1");
    check_isqrt(BigInt::from_limbs(all_ones(2049)), "isqrt all-ones large");

    // ------------------------------------------------------------------
    // Decimal round trips and comparison
    // ------------------------------------------------------------------
    for (int trial = 0; trial < 150; ++trial) {
        const BigInt value = random_bigint(rng() % 512, rng);
        const std::string text = value.to_string();

        expect_equal(BigInt(text), value,
                     "decimal round trip " + std::to_string(trial));

        std::string padded;

        if (!text.empty() && text[0] == '-') {
            padded = "-000000";
            padded += text.substr(1);
        } else {
            padded = "000000";
            padded += text;
        }

        expect_equal(BigInt(padded), value,
                     "padded decimal round trip " + std::to_string(trial));
    }

    const std::string long_digits(2000, '9');
    expect(BigInt(long_digits).to_string() == long_digits,
           "long decimal round trip");

    for (int trial = 0; trial < 200; ++trial) {
        const BigInt a = random_bigint(rng() % 128, rng);
        const BigInt b = random_bigint(rng() % 128, rng);

        const int expected = a < b ? -1 : (a > b ? 1 : 0);
        expect(compare(a, b) == expected,
               "comparison trial " + std::to_string(trial));
        expect(compare(a, b) == -compare(b, a),
               "comparison antisymmetry");
        expect((a == b) == (compare(a, b) == 0),
               "equality consistency");
    }

    std::cout << "All " << passed
              << " BigInt stress checks passed (seed 0x"
              << std::hex << seed << std::dec << ").\n";
    return 0;
}
