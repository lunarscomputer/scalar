#include "bigint.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {
using Limb=BigInt::Limb;
std::vector<Limb> reference(const std::vector<Limb>& a,const std::vector<Limb>& b) {
    if(a.empty()||b.empty()) return {};
    std::vector<Limb> out(a.size()+b.size());
    for(std::size_t i=0;i<a.size();++i) {
        std::uint64_t carry=0;
        for(std::size_t j=0;j<b.size();++j) {
            const std::uint64_t v=static_cast<std::uint64_t>(a[i])*b[j]+out[i+j]+carry;
            out[i+j]=static_cast<Limb>(v); carry=v>>32;
        }
        out[i+b.size()]=static_cast<Limb>(carry);
    }
    while(!out.empty()&&!out.back()) out.pop_back();
    return out;
}
void check_product(const std::vector<Limb>& a,const std::vector<Limb>& b,const char* label) {
    const BigInt got=BigInt::from_limbs(a)*BigInt::from_limbs(b);
    const BigInt want=BigInt::from_limbs(reference(a,b));
    if(got!=want) { std::cerr<<"NTT mismatch: "<<label<<'\n'; std::exit(1); }
}

std::uint64_t power_mod(std::uint64_t base, std::size_t exponent,
                        std::uint64_t modulus) {
    std::uint64_t result = 1;
    while (exponent != 0) {
        if (exponent & 1U)
            result = result * base % modulus;
        base = base * base % modulus;
        exponent >>= 1;
    }
    return result;
}
}

int main() {
    std::mt19937_64 rng(0x4E5454435254ULL);
    check_product(std::vector<Limb>(128,0xFFFFFFFFU),
                  std::vector<Limb>(129,0xFFFFFFFFU),"maximal limbs");
    for(std::size_t n : {128U,129U,191U,256U,511U}) {
        std::vector<Limb> a(n),b(n+1);
        for(auto& x:a) x=static_cast<Limb>(rng());
        for(auto& x:b) x=static_cast<Limb>(rng());
        a.back()|=0x80000000U; b.back()|=0x80000000U;
        check_product(a,b,"random balanced product");
    }
    check_product({1,0,0,0,0,0,0,0,1},
                  std::vector<Limb>(128,0xFFFFFFFFU),"sparse by dense");

    constexpr std::size_t large_limbs = 1U << 16;
    const std::vector<Limb> all_ones(large_limbs, 0xFFFFFFFFU);
    const BigInt large_product =
        BigInt::from_limbs(all_ones) * BigInt::from_limbs(all_ones);
    for (const std::uint64_t prime : {
             1'000'000'007ULL, 1'000'000'009ULL, 998'244'353ULL,
             1'004'535'809ULL, 469'762'049ULL, 1'224'736'769ULL}) {
        const std::uint64_t base = (std::uint64_t{1} << 32) % prime;
        const std::uint64_t a_mod =
            (power_mod(base, large_limbs, prime) + prime - 1) % prime;
        const std::uint64_t expected = a_mod * a_mod % prime;
        if (large_product.mod_small(static_cast<std::uint32_t>(prime)) != expected) {
            std::cerr << "NTT mismatch: large all-ones modular check\n";
            return 1;
        }
    }
    std::cout<<"NTT/CRT differential tests passed.\n";
}
