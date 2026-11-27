#pragma once
// Analyzer: turns mic audio into tracked spectral peaks and a feature vector per
// peak per frame. These features are what the model learns from.
//
// The feature list is deliberately versioned. Recordings (audio.wav + events.csv)
// are the permanent asset; features are always recomputed from audio, so the
// feature set can change later without re-recording anything.
#include "FFT.h"
#include <vector>
#include <deque>
#include <array>
#include <functional>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace sjam
{
constexpr int kFeatureVersion = 1;
constexpr int kNumFeatures = 11;

inline const char* featureName (int i)
{
    static const char* names[kNumFeatures] = {
        "log_freq", "level_db", "prominence_db", "slope_short_dbps", "slope_long_dbps",
        "smooth_resid_db", "freq_std_cents", "age_s", "harmonic_db", "above_baseline_db",
        "dominance_db" };
    return (i >= 0 && i < kNumFeatures) ? names[i] : "?";
}

struct TrackFeatures
{
    int trackId = 0;
    float freqHz = 0, levelDb = -120;
    std::array<float, kNumFeatures> f {};
};

struct Frame
{
    double timeSec = 0;   // time of the END of the analysis window
    float totalDb = -120; // whole-frame level
    std::vector<TrackFeatures> tracks;
};

inline float centsBetween (float a, float b)
{
    if (a <= 0 || b <= 0) return 1e6f;
    return 1200.0f * std::fabs (std::log2 (a / b));
}

class Analyzer
{
public:
    struct Config
    {
        double sampleRate = 48000;
        float minHz = 30.0f, maxHz = 20000.0f;
        float minProminenceDb = 6.0f;
        int maxPeaks = 16;
        double baselineEndSec = 0;   // Listen step: frames before this build the room baseline
    };

    explicit Analyzer (Config c) : cfg (c), fft (chooseSize (c.sampleRate))
    {
        N = fft.size();
        hop = N / 4;
        hopSec = hop / cfg.sampleRate;
        buf.assign ((size_t) N, 0.0f);
        win.resize ((size_t) N);
        const double pi = 3.14159265358979323846;
        double wsum = 0;
        for (int i = 0; i < N; ++i)
        {
            win[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2 * pi * i / (N - 1)));
            wsum += win[(size_t) i];
        }
        ampScale = (float) (2.0 / wsum);
        spec.resize ((size_t) N);
        db.assign ((size_t) N / 2 + 1, -120.0f);
        prefix.assign ((size_t) N / 2 + 2, 0.0);
        baseAcc.assign ((size_t) N / 2 + 1, 0.0);
        baselineDb.assign ((size_t) N / 2 + 1, -120.0f);
        loBin = std::max (2, (int) std::ceil (cfg.minHz / binHz()));
        hiBin = std::min (N / 2 - 4, (int) std::floor (std::min ((double) cfg.maxHz, 0.45 * cfg.sampleRate) / binHz()));
    }

    double binHz() const { return cfg.sampleRate / N; }
    double hopSeconds() const { return hopSec; }
    int fftSize() const { return N; }
    bool hasBaseline() const { return baselineReady; }
    float baselineAt (float hz) const
    {
        int b = std::clamp ((int) std::lround (hz / binHz()), 0, N / 2);
        return baselineDb[(size_t) b];
    }
    const std::vector<float>& spectrumDb() const { return db; }

    // Feed audio. onFrame is called once per hop.
    template <typename Fn>
    void push (const float* x, int n, Fn&& onFrame)
    {
        for (int i = 0; i < n; ++i)
        {
            buf[(size_t) writePos] = x[i];
            writePos = (writePos + 1) % N;
            ++samplesSeen;
            if (++hopCount >= hop && samplesSeen >= N)
            {
                hopCount = 0;
                Frame fr;
                analyse (fr);
                onFrame (fr);
            }
        }
    }

private:
    struct Hist { float levelDb, freqHz, prom; };
    struct Track
    {
        int id = 0;
        float freq = 0;
        int missed = 0;
        int ageFrames = 0;
        std::deque<Hist> h; // newest at back
        bool matched = false;
    };
    struct Peak { float freq, levelDb, prom; int bin; };

    static int chooseSize (double fs) { return fs > 64000 ? 8192 : 4096; }

    void analyse (Frame& fr)
    {
        ++frameIndex;
        fr.timeSec = samplesSeen / cfg.sampleRate;

        double total = 0;
        for (int i = 0; i < N; ++i)
        {
            float s = buf[(size_t) ((writePos + i) % N)];
            spec[(size_t) i] = { s * win[(size_t) i], 0.0f };
        }
        fft.forward (spec);
        for (int k = 0; k <= N / 2; ++k)
        {
            float mag = std::abs (spec[(size_t) k]) * ampScale;
            double p = (double) mag * mag;
            total += p;
            db[(size_t) k] = 10.0f * (float) std::log10 (p + 1e-14);
        }
        fr.totalDb = 10.0f * (float) std::log10 (total + 1e-14);

        // Room baseline (Listen step)
        if (! baselineReady && cfg.baselineEndSec > 0)
        {
            if (fr.timeSec <= cfg.baselineEndSec)
            {
                for (int k = 0; k <= N / 2; ++k) baseAcc[(size_t) k] += db[(size_t) k];
                ++baseFrames;
            }
            else
            {
                if (baseFrames > 0)
                    for (int k = 0; k <= N / 2; ++k) baselineDb[(size_t) k] = (float) (baseAcc[(size_t) k] / baseFrames);
                baselineReady = true;
            }
        }

        // Prefix sums for fast neighbourhood means
        prefix[0] = 0;
        for (int k = 0; k <= N / 2; ++k) prefix[(size_t) k + 1] = prefix[(size_t) k] + db[(size_t) k];

        // Peak picking
        std::vector<Peak> peaks;
        for (int k = loBin; k <= hiBin; ++k)
        {
            float v = db[(size_t) k];
            if (v < -100.0f) continue;
            if (v <= db[(size_t) k - 1] || v < db[(size_t) k + 1] || v < db[(size_t) k - 2] || v < db[(size_t) k + 2]) continue;
            float prom = v - neighbourMean (k);
            if (prom < cfg.minProminenceDb) continue;
            // parabolic interpolation
            float a = db[(size_t) k - 1], b = v, c = db[(size_t) k + 1];
            float den = a - 2 * b + c;
            float d = (std::fabs (den) > 1e-9f) ? 0.5f * (a - c) / den : 0.0f;
            d = std::clamp (d, -0.5f, 0.5f);
            Peak pk { (float) ((k + d) * binHz()), b - 0.25f * (a - c) * d, prom, k };
            peaks.push_back (pk);
        }
        std::sort (peaks.begin(), peaks.end(), [] (const Peak& x, const Peak& y) { return x.levelDb > y.levelDb; });
        if ((int) peaks.size() > cfg.maxPeaks) peaks.resize ((size_t) cfg.maxPeaks);

        // Track matching
        for (auto& t : tracks) t.matched = false;
        const float maxDistHz = (float) (2.5 * binHz());
        for (auto& pk : peaks)
        {
            Track* best = nullptr;
            float bestD = 1e9f;
            for (auto& t : tracks)
            {
                if (t.matched) continue;
                float dd = std::fabs (t.freq - pk.freq);
                if (dd < std::max (maxDistHz, 0.01f * pk.freq) && dd < bestD) { bestD = dd; best = &t; }
            }
            if (! best)
            {
                Track nt;
                nt.id = nextId++;
                nt.freq = pk.freq;
                tracks.push_back (std::move (nt));
                best = &tracks.back();
            }
            best->matched = true;
            best->missed = 0;
            best->freq = pk.freq;
            best->ageFrames++;
            best->h.push_back ({ pk.levelDb, pk.freq, pk.prom });
            if (best->h.size() > kHist) best->h.pop_front();

            TrackFeatures tf;
            tf.trackId = best->id;
            tf.freqHz = pk.freq;
            tf.levelDb = pk.levelDb;
            computeFeatures (*best, pk, fr.totalDb, tf.f);
            fr.tracks.push_back (tf);
        }
        // Age out tracks that disappeared
        for (auto& t : tracks)
            if (! t.matched) t.missed++;
        tracks.erase (std::remove_if (tracks.begin(), tracks.end(), [] (const Track& t) { return t.missed > 3; }), tracks.end());
    }

    float neighbourMean (int k) const
    {
        // 1/3-octave neighbourhood, excluding the peak's own +-3 bins
        int lo = std::max (1, (int) std::floor (k / 1.12246));
        int hi = std::min (N / 2, (int) std::ceil (k * 1.12246));
        lo = std::min (lo, k - 6);
        hi = std::max (hi, k + 6);
        lo = std::max (lo, 1);
        hi = std::min (hi, N / 2);
        int cl = std::max (lo, k - 3), ch = std::min (hi, k + 3);
        double sum = (prefix[(size_t) hi + 1] - prefix[(size_t) lo]) - (prefix[(size_t) ch + 1] - prefix[(size_t) cl]);
        int cnt = (hi - lo + 1) - (ch - cl + 1);
        return cnt > 0 ? (float) (sum / cnt) : -120.0f;
    }

    // Linear regression slope (dB per second) and residual std over last m frames.
    void regress (const Track& t, int m, float& slope, float& resid) const
    {
        int n = std::min ((int) t.h.size(), m);
        slope = 0; resid = 0;
        if (n < 4) return;
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        int start = (int) t.h.size() - n;
        for (int i = 0; i < n; ++i)
        {
            double x = i * hopSec, y = t.h[(size_t) (start + i)].levelDb;
            sx += x; sy += y; sxx += x * x; sxy += x * y;
        }
        double den = n * sxx - sx * sx;
        if (den <= 0) return;
        double b = (n * sxy - sx * sy) / den;
        double a = (sy - b * sx) / n;
        double r = 0;
        for (int i = 0; i < n; ++i)
        {
            double x = i * hopSec, e = t.h[(size_t) (start + i)].levelDb - (a + b * x);
            r += e * e;
        }
        slope = (float) b;
        resid = (float) std::sqrt (r / n);
    }

    float levelAtHz (float hz) const
    {
        int b = (int) std::lround (hz / binHz());
        if (b < 1 || b >= N / 2) return -120.0f;
        return std::max ({ db[(size_t) b - 1], db[(size_t) b], db[(size_t) b + 1] });
    }

    void computeFeatures (const Track& t, const Peak& pk, float totalDb, std::array<float, kNumFeatures>& f) const
    {
        const int shortN = std::max (4, (int) std::lround (0.25 / hopSec));
        const int longN = std::max (6, (int) std::lround (1.0 / hopSec));
        const int midN = std::max (5, (int) std::lround (0.5 / hopSec));
        float sShort, rShort, sLong, rLong, sMid, rMid;
        regress (t, shortN, sShort, rShort);
        regress (t, longN, sLong, rLong);
        regress (t, midN, sMid, rMid);

        // frequency stability (cents std over ~0.5 s)
        int n = std::min ((int) t.h.size(), midN);
        float fstd = 0;
        if (n >= 3)
        {
            double mean = 0;
            for (int i = (int) t.h.size() - n; i < (int) t.h.size(); ++i) mean += t.h[(size_t) i].freqHz;
            mean /= n;
            double v = 0;
            for (int i = (int) t.h.size() - n; i < (int) t.h.size(); ++i)
            {
                double c = 1200.0 * std::log2 (t.h[(size_t) i].freqHz / mean);
                v += c * c;
            }
            fstd = (float) std::sqrt (v / n);
        }

        // Harmonic family: feedback is close to a pure tone; voices and instruments
        // have relatives above (2f, 3f) and/or below (f/2 ... f/5) the peak.
        float rel = -120.0f;
        for (float m : { 2.0f, 3.0f, 0.5f, 1.0f / 3.0f, 0.25f, 0.2f })
        {
            float hz = pk.freq * m;
            if (hz < loBin * binHz() || hz > hiBin * binHz()) continue;
            rel = std::max (rel, levelAtHz (hz));
        }
        float harm = std::clamp (rel - pk.levelDb, -60.0f, 10.0f);

        float base = baselineReady ? baselineDb[(size_t) pk.bin] : -120.0f;
        float above = std::clamp (pk.levelDb - base, -20.0f, 60.0f);

        f[0] = std::log2 (pk.freq / 1000.0f);
        f[1] = std::clamp (pk.levelDb, -120.0f, 6.0f);
        f[2] = std::clamp (pk.prom, 0.0f, 80.0f);
        f[3] = std::clamp (sShort, -200.0f, 200.0f);
        f[4] = std::clamp (sLong, -200.0f, 200.0f);
        f[5] = std::clamp (rMid, 0.0f, 30.0f);
        f[6] = std::clamp (fstd, 0.0f, 200.0f);
        f[7] = std::min (3.0f, (float) (t.ageFrames * hopSec));
        f[8] = harm;
        f[9] = above;
        f[10] = std::clamp (pk.levelDb - totalDb, -80.0f, 3.0f);
    }

    static constexpr size_t kHist = 96;

    Config cfg;
    FFT fft;
    int N = 4096, hop = 1024;
    double hopSec = 0;
    std::vector<float> buf, win, db, baselineDb;
    std::vector<std::complex<float>> spec;
    std::vector<double> prefix, baseAcc;
    float ampScale = 1;
    int writePos = 0, hopCount = 0, loBin = 2, hiBin = 100;
    long long samplesSeen = 0, frameIndex = 0;
    int baseFrames = 0;
    bool baselineReady = false;
    std::vector<Track> tracks;
    int nextId = 1;
};
} // namespace sjam
