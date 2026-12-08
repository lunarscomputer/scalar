#include "ntt.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace scalar_detail {
namespace {
using Word = std::uint32_t;
using Wide = std::uint64_t;
constexpr Word P1 = 998'244'353U;
constexpr Word P2 = 469'762'049U;
constexpr Word ROOT = 3U;
constexpr unsigned DIGIT_BITS = 15;
constexpr Word DIGIT_MASK = (1U << DIGIT_BITS) - 1;

Word power_mod(Word a, std::uint64_t e, Word mod) {
    Wide r=1, x=a;
    while(e) { if(e&1) r=r*x%mod; x=x*x%mod; e>>=1; }
    return static_cast<Word>(r);
}

void ntt(std::vector<Word>& a, bool inverse, Word mod) {
    const std::size_t n=a.size();
    for(std::size_t i=1,j=0;i<n;++i) {
        std::size_t bit=n>>1;
        for(;j&bit;bit>>=1) j^=bit;
        j^=bit;
        if(i<j) std::swap(a[i],a[j]);
    }
    for(std::size_t len=2;len<=n;len<<=1) {
        Word wlen=power_mod(ROOT,(mod-1)/len,mod);
        if(inverse) wlen=power_mod(wlen,mod-2,mod);
        for(std::size_t i=0;i<n;i+=len) {
            Wide w=1;
            for(std::size_t j=0;j<len/2;++j) {
                const Word u=a[i+j];
                const Word v=static_cast<Word>(w*a[i+j+len/2]%mod);
                Word sum=u+v; if(sum>=mod) sum-=mod;
                Word diff=u>=v?u-v:u+mod-v;
                a[i+j]=sum; a[i+j+len/2]=diff;
                w=w*wlen%mod;
            }
        }
    }
    if(inverse) {
        const Word inv=power_mod(static_cast<Word>(n%mod),mod-2,mod);
        for(Word& x:a) x=static_cast<Word>(static_cast<Wide>(x)*inv%mod);
    }
}

std::vector<Word> to_digits(std::span<const BigInt::Limb> limbs) {
    std::vector<Word> digits;
    digits.reserve((limbs.size()*32 + DIGIT_BITS-1)/DIGIT_BITS);
    Wide acc=0; unsigned bits=0;
    for(Word limb:limbs) {
        acc |= static_cast<Wide>(limb)<<bits;
        bits += 32;
        while(bits>=DIGIT_BITS) {
            digits.push_back(static_cast<Word>(acc)&DIGIT_MASK);
            acc >>= DIGIT_BITS; bits-=DIGIT_BITS;
        }
    }
    if(bits) digits.push_back(static_cast<Word>(acc)&DIGIT_MASK);
    while(!digits.empty() && digits.back()==0) digits.pop_back();
    return digits;
}

std::vector<Word> convolution(const std::vector<Word>& a,
                              const std::vector<Word>& b,
                              std::size_t n, Word mod) {
    std::vector<Word> x(n), y(n);
    std::copy(a.begin(),a.end(),x.begin());
    std::copy(b.begin(),b.end(),y.begin());
    ntt(x,false,mod); ntt(y,false,mod);
    for(std::size_t i=0;i<n;++i) x[i]=static_cast<Word>(static_cast<Wide>(x[i])*y[i]%mod);
    ntt(x,true,mod);
    x.resize(a.size()+b.size()-1);
    return x;
}
}

std::vector<BigInt::Limb> multiply_ntt(std::span<const BigInt::Limb> a,
                                      std::span<const BigInt::Limb> b) {
    if(a.empty()||b.empty()) return {};
    const auto ad=to_digits(a), bd=to_digits(b);
    if(ad.empty()||bd.empty()) return {};
    const std::size_t needed=ad.size()+bd.size()-1;
    const Wide coefficient_bound =
        static_cast<Wide>(std::min(ad.size(),bd.size())) * DIGIT_MASK * DIGIT_MASK;
    if (coefficient_bound >= static_cast<Wide>(P1)*P2)
        throw std::length_error("NTT CRT moduli are too small for exact reconstruction");
    std::size_t n=1;
    while(n<needed) {
        if(n>(std::size_t{1}<<23))
            throw std::length_error("NTT product exceeds supported transform length");
        n<<=1;
    }
    if(n>(std::size_t{1}<<23))
        throw std::length_error("NTT product exceeds supported transform length");

    const auto c1=convolution(ad,bd,n,P1);
    const auto c2=convolution(ad,bd,n,P2);
    static const Word inverse_p1_mod_p2=power_mod(P1%P2,P2-2,P2);
    std::vector<BigInt::Limb> result;
    result.reserve((needed*DIGIT_BITS+31)/32+4);
    Wide carry=0, acc=0; unsigned bits=0;
    for(std::size_t i=0;i<needed;++i) {
        const Word r1=c1[i], r2=c2[i];
        const Word delta=static_cast<Word>((static_cast<Wide>(r2)+P2-r1%P2)%P2);
        const Word k=static_cast<Word>(static_cast<Wide>(delta)*inverse_p1_mod_p2%P2);
        const Wide coefficient=static_cast<Wide>(r1)+static_cast<Wide>(P1)*k;
        const Wide value=coefficient+carry;
        const Word digit=static_cast<Word>(value)&DIGIT_MASK;
        carry=value>>DIGIT_BITS;
        acc |= static_cast<Wide>(digit)<<bits;
        bits+=DIGIT_BITS;
        if(bits>=32) {
            result.push_back(static_cast<BigInt::Limb>(acc));
            acc>>=32; bits-=32;
        }
    }
    while(carry) {
        const Word digit=static_cast<Word>(carry)&DIGIT_MASK;
        carry>>=DIGIT_BITS;
        acc |= static_cast<Wide>(digit)<<bits;
        bits+=DIGIT_BITS;
        if(bits>=32) {
            result.push_back(static_cast<BigInt::Limb>(acc));
            acc>>=32; bits-=32;
        }
    }
    if(bits) result.push_back(static_cast<BigInt::Limb>(acc));
    while(!result.empty() && result.back()==0) result.pop_back();
    return result;
}
}
