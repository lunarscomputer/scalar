#include "bigint.hpp"
#include "fixed_point.hpp"
#include "pi.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {
void check(bool condition, const char* what) {
    if (!condition) { std::cerr << "FAIL: " << what << '\n'; std::exit(1); }
}
}

int main() {
    check(BigInt::gcd(BigInt(-84), BigInt(30)) == BigInt(6), "gcd signs");
    check(BigInt::gcd(BigInt(0), BigInt(0)).is_zero(), "gcd zero");
    auto [g,x,y] = BigInt::extended_gcd(BigInt(-240), BigInt(46));
    check(g == BigInt(2), "extended gcd value");
    check(BigInt(-240)*x + BigInt(46)*y == g, "Bezout identity");
    check(BigInt::mod_pow(BigInt(-2), BigInt(101), BigInt(13)) == BigInt(7),
          "modular exponentiation and negative base");
    check(BigInt::mod_pow(BigInt(7), BigInt(0), BigInt(1)).is_zero(),
          "modular exponent zero and unit modulus");
    try { (void)BigInt::mod_pow(BigInt(2), BigInt(-1), BigInt(5));
          check(false,"negative modular exponent accepted"); }
    catch(const std::domain_error&) {}
    try { (void)BigInt::mod_pow(BigInt(2), BigInt(3), BigInt(0));
          check(false,"zero modular modulus accepted"); }
    catch(const std::domain_error&) {}

    FixedPoint a = FixedPoint::parse("12.50", 4);
    FixedPoint b = FixedPoint::parse("2", 4);
    check((a+b).to_string() == "14.5000", "fixed-point addition");
    check((a*b).to_string() == "25.0000", "fixed-point multiplication");
    check((a/b).to_string() == "6.2500", "fixed-point division");
    check(FixedPoint::parse("1.256", 3).rounded(2,
              FixedPoint::RoundingMode::NearestTiesAwayFromZero).to_string() == "1.26",
          "fixed-point nearest rounding");
    check(FixedPoint::parse("-1.255", 3).rounded(2,
              FixedPoint::RoundingMode::NearestTiesAwayFromZero).to_string() == "-1.26",
          "fixed-point negative tie rounding");
    check(FixedPoint::parse("2.25", 4).isqrt().to_string() == "1.5000",
          "fixed-point square root");
    check(FixedPoint::parse("-1.25", 3).to_string(true) == "-1.25",
          "fixed-point formatting trims zeros");
    try { (void)(a + FixedPoint::parse("1", 2));
          check(false,"fixed-point precision mismatch accepted"); }
    catch(const std::invalid_argument&) {}

    check(compute_pi(0) == "3", "pi zero digits");
    check(compute_pi(10) == "3.1415926535", "pi ten digits");
    check(compute_pi_rounded(10) == "3.1415926536", "pi rounded to ten digits");
    check(scalar::round_pi_string("9.99", 1) == "10.0",
          "string rounding carries through all nines");
    check(scalar::round_pi_string("3.6", 0) == "4",
          "string rounding to zero fractional digits");
    check(compute_pi(50) == "3.14159265358979323846264338327950288419716939937510",
          "pi fifty digits");
    check(compute_pi_agm(50) == compute_pi(50),
          "independent AGM agrees with Chudnovsky");
    check(compute_pi_agm_rounded(10) == "3.1415926536",
          "AGM rounded to ten digits");
    check(compute_pi_agm(1000) == compute_pi(1000),
          "AGM and Chudnovsky agree at 1000 digits");
    check(compute_pi(2000, true) == compute_pi(2000),
          "parallel binary splitting matches sequential result");
    std::cout << "Math and pi tests passed.\n";
}
