#pragma once
// PsfFft — a small in-place 2-D radix-2 FFT for the pupil PSF (PupilPsf.cpp). CPU only, no dependency.
// Forward transform uses exp(-2 pi i k n / N), the same sign as numpy.fft.fft2; neither direction scales,
// so inverse(forward(x)) = N * N * x.

#include <complex>
#include <functional>
#include <vector>

namespace photo
{

// Runs fn(i) for i in [0, n) on a few threads (at most 8); fn must be safe to call concurrently for distinct i.
void psfParallelFor(int n, const std::function<void(int)> &fn);

class PsfFft2D
{
public:
    // n must be a power of two (>= 2).
    explicit PsfFft2D(int n);
    int size() const { return m_n; }
    // data is n * n, row-major.
    void forward(std::complex<double> *data) const { transform(data, false); }
    void inverse(std::complex<double> *data) const { transform(data, true); }

private:
    void transform(std::complex<double> *data, bool inverse) const;
    void fft1d(std::complex<double> *a, bool inverse) const;
    int m_n = 0;
    std::vector<int> m_rev;
    std::vector<std::complex<double>> m_tw; // exp(-2 pi i k / n), k < n / 2
};

inline bool psfIsPow2(int n) { return n >= 2 && (n & (n - 1)) == 0; }

} // namespace photo
