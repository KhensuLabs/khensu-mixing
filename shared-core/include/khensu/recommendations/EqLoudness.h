// shared-core/include/khensu/recommendations/EqLoudness.h
// EQ-FIT: the K-weighted loudness change an EQ makes on a track's spectrum,
// so a suggested EQ can carry a make-up gain and not win an A/B by being
// louder. The C++ twin of the service's copilot/eq_fit.py
// predict_loudness_change_db:
//
//   dL = 10 log10( sum_k |H(f_k)|^2 W(f_k) S_k / sum_k W(f_k) S_k )
//
// H the EQ (the renderer's design, IirDesign.h eqBand - matched since MH-1),
// W = |K-weighting|^2 (KWeighting.h, the one C++ BS.1770 filter) and S the
// track's average power per FFT bin (SpectralData::fft_mid_magnitudes). It is
// ungated and spectrum-only: a track's gated integrated LUFS moves within a
// few tenths of it.
#pragma once
#include <khensu/analysis/KWeighting.h>
#include <khensu/dsp/IirDesign.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

namespace khensu::eq_loudness {

/// One EQ band as the chain renders it.
struct EqBand {
    dsp::EqShape shape = dsp::EqShape::Peak;
    double frequencyHz = 1000.0;
    double q = 0.7071067811865476;
    double gainDb = 0.0;
};

/// |H_K(f)|^2 of the BS.1770 K-weighting at `hz`.
inline double kWeightingPowerAt(const analysis::KWeightingCoefficients& k, double hz, double sampleRate)
{
    const double w = 2.0 * 3.14159265358979323846 * std::min(hz, 0.5 * sampleRate) / sampleRate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    auto section = [&](const std::array<double, 5>& c) {
        return (c[0] + c[1] * z1 + c[2] * z2) / (1.0 + c[3] * z1 + c[4] * z2);
    };
    return std::norm(section(k.preFilter) * section(k.rlbFilter));
}

/// Predicted K-weighted loudness change (dB) of `bands` on a spectrum given
/// as power per bin (linear, bin k at k * binHz). 0 for silence or no bands.
inline double predictLoudnessChangeDb(const std::vector<double>& binPower, double binHz, double sampleRate,
                                      const std::vector<EqBand>& bands)
{
    if (bands.empty() || binPower.empty() || sampleRate <= 0.0 || binHz <= 0.0) return 0.0;
    std::vector<dsp::BiquadCoefficients> sections;
    for (const auto& b : bands)
        if (b.gainDb != 0.0)
            sections.push_back(dsp::eqBand(b.shape, dsp::EqDesign::Matched, sampleRate, b.frequencyHz, b.q, b.gainDb));
    if (sections.empty()) return 0.0;
    const auto k = analysis::kWeightingCoefficients(sampleRate);
    double num = 0.0, den = 0.0;
    for (size_t i = 1; i < binPower.size(); ++i) {
        if (!(binPower[i] > 0.0)) continue;
        const double f = static_cast<double>(i) * binHz;
        if (f >= 0.5 * sampleRate) break;
        const double ws = kWeightingPowerAt(k, f, sampleRate) * binPower[i];
        double h2 = 1.0;
        for (const auto& c : sections) {
            const double m = dsp::magnitudeAt(c, f, sampleRate);
            h2 *= m * m;
        }
        num += h2 * ws;
        den += ws;
    }
    return den > 0.0 && num > 0.0 ? 10.0 * std::log10(num / den) : 0.0;
}

/// The same from SpectralData::fft_mid_magnitudes (dB power per bin, the
/// bins spanning 0 .. Nyquist; -90 dB and below is silence, as TonalFixModel
/// reads them). NaN when the bins or the sample rate are missing.
inline double predictLoudnessChangeDbFromBins(const std::vector<float>& binDb, double sampleRate,
                                              const std::vector<EqBand>& bands)
{
    if (binDb.size() < 64 || sampleRate <= 0.0) return std::nan("");
    const double binHz = sampleRate * 0.5 / static_cast<double>(binDb.size());
    std::vector<double> power(binDb.size());
    for (size_t i = 0; i < binDb.size(); ++i)
        power[i] = binDb[i] <= -89.9f ? 0.0 : std::pow(10.0, static_cast<double>(binDb[i]) / 10.0);
    return predictLoudnessChangeDb(power, binHz, sampleRate, bands);
}

} // namespace khensu::eq_loudness
