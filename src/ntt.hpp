#pragma once

#include "bigint.hpp"

#include <span>
#include <vector>

namespace scalar_detail {
std::vector<BigInt::Limb> multiply_ntt(std::span<const BigInt::Limb> a,
                                      std::span<const BigInt::Limb> b);
}
