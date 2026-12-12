#include "PsfFft.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace photo
{

void psfParallelFor(int n, const std::function<void(int)> &fn)
{
    if (n <= 0)
        return;
    int workers = static_cast<int>(std::thread::hardware_concurrency());
    workers = std::clamp(workers, 1, 8);
    workers = std::min(workers, n);
    if (workers <= 1)
    {
        for (int i = 0; i < n; ++i)
            fn(i);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(workers));
    for (int w = 0; w < workers; ++w)
    {
        pool.emplace_back([w, workers, n, &fn]() {
            // Contiguous chunks: rows of one chunk share cache lines with nobody else.
            const int lo = static_cast<int>((static_cast<long long>(n) * w) / workers);
            const int hi = static_cast<int>((static_cast<long long>(n) * (w + 1)) / workers);
            for (int i = lo; i < hi; ++i)
                fn(i);
        });
    }
    for (std::thread &t : pool)
        t.join();
}

PsfFft2D::PsfFft2D(int n) : m_n(n)
{
    const double kTwoPi = 6.283185307179586476925;
    int bits = 0;
    while ((1 << bits) < n)
        ++bits;
    m_rev.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (1 << b))
                r |= 1 << (bits - 1 - b);
        m_rev[static_cast<size_t>(i)] = r;
    }
    m_tw.resize(static_cast<size_t>(n / 2));
    for (int k = 0; k < n / 2; ++k)
    {
        const double a = -kTwoPi * k / n;
        m_tw[static_cast<size_t>(k)] = {std::cos(a), std::sin(a)};
    }
}

void PsfFft2D::fft1d(std::complex<double> *a, bool inverse) const
{
    const int n = m_n;
    for (int i = 0; i < n; ++i)
    {
        const int j = m_rev[static_cast<size_t>(i)];
        if (j > i)
            std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1)
    {
        const int half = len >> 1;
        const int step = n / len;
        for (int i = 0; i < n; i += len)
        {
            for (int k = 0; k < half; ++k)
            {
                std::complex<double> w = m_tw[static_cast<size_t>(k * step)];
                if (inverse)
                    w = std::conj(w);
                const std::complex<double> u = a[i + k];
                const std::complex<double> v = a[i + k + half];
                // Written out: MSVC's complex operator* carries NaN / Inf handling the FFT does not need.
                const std::complex<double> t(v.real() * w.real() - v.imag() * w.imag(),
                                             v.real() * w.imag() + v.imag() * w.real());
                a[i + k] = u + t;
                a[i + k + half] = u - t;
            }
        }
    }
}

void PsfFft2D::transform(std::complex<double> *data, bool inverse) const
{
    const int n = m_n;
    psfParallelFor(n, [&](int row) { fft1d(data + static_cast<size_t>(row) * n, inverse); });
    // Columns in blocks: gather a column into a contiguous buffer, transform, scatter.
    const int kBlock = 16;
    const int blocks = (n + kBlock - 1) / kBlock;
    psfParallelFor(blocks, [&](int b) {
        std::vector<std::complex<double>> col(static_cast<size_t>(n));
        const int c0 = b * kBlock;
        const int c1 = std::min(n, c0 + kBlock);
        for (int c = c0; c < c1; ++c)
        {
            for (int r = 0; r < n; ++r)
                col[static_cast<size_t>(r)] = data[static_cast<size_t>(r) * n + c];
            fft1d(col.data(), inverse);
            for (int r = 0; r < n; ++r)
                data[static_cast<size_t>(r) * n + c] = col[static_cast<size_t>(r)];
        }
    });
}

} // namespace photo
