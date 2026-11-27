#pragma once
// Small radix-2 FFT. No dependencies, so the core can be tested anywhere.
#include <complex>
#include <vector>
#include <cmath>
#include <cassert>

namespace sjam
{
class FFT
{
public:
    explicit FFT (int sizeIn) : n (sizeIn)
    {
        assert ((n & (n - 1)) == 0 && "FFT size must be a power of two");
        bits = 0;
        while ((1 << bits) < n) ++bits;
        rev.resize ((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            rev[(size_t) i] = r;
        }
        tw.resize ((size_t) n / 2);
        const double pi = 3.14159265358979323846;
        for (int k = 0; k < n / 2; ++k)
            tw[(size_t) k] = std::polar (1.0f, (float) (-2.0 * pi * k / n));
    }

    int size() const { return n; }

    // In-place forward transform.
    void forward (std::vector<std::complex<float>>& x) const
    {
        for (int i = 0; i < n; ++i)
            if (i < rev[(size_t) i]) std::swap (x[(size_t) i], x[(size_t) rev[(size_t) i]]);

        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len / 2;
            const int step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j)
                {
                    auto t = tw[(size_t) (j * step)] * x[(size_t) (i + j + half)];
                    auto u = x[(size_t) (i + j)];
                    x[(size_t) (i + j)] = u + t;
                    x[(size_t) (i + j + half)] = u - t;
                }
        }
    }

private:
    int n, bits;
    std::vector<int> rev;
    std::vector<std::complex<float>> tw;
};
} // namespace sjam
