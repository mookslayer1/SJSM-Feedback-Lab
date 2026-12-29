#pragma once
// Flagger (rule-based buildup spotter), RunController (gain ramp / back-off)
// and SafetyStage (runs on the audio thread: gain, notches, howl pull-back, clip).
#include "Analyzer.h"
#include <atomic>
#include <string>

namespace sjam
{
// ---------------------------------------------------------------------------
// Flagger: the "automatic" half of labelling. It proposes events; you confirm
// or reject them afterwards. Deliberately simple and explainable.
class Flagger
{
public:
    struct Settings
    {
        float minProminence = 14.0f;
        float minSlopeShort = 6.0f;    // dB/s
        float minSlopeLong = 3.0f;     // dB/s
        float maxFreqStdCents = 15.0f;
        float maxHarmonicDb = -18.0f;  // pure-ish tone
        float minAboveBaseline = 12.0f;
        float minAge = 0.2f;
        // Ringing: already loud and stuck
        float ringProminence = 28.0f;
        float ringDominance = -4.0f;
        double cooldownSec = 2.0;
    };

    struct Flag { double t; float freq; float levelDb; };

    Settings s;

    bool looksLikeFeedback (const std::array<float, kNumFeatures>& f) const
    {
        bool growing = f[2] >= s.minProminence && f[3] >= s.minSlopeShort && f[4] >= s.minSlopeLong
                    && f[6] <= s.maxFreqStdCents && f[8] <= s.maxHarmonicDb && f[9] >= s.minAboveBaseline
                    && f[7] >= s.minAge;
        bool ringing = f[2] >= s.ringProminence && f[10] >= s.ringDominance && f[6] <= s.maxFreqStdCents
                    && f[8] <= s.maxHarmonicDb && f[9] >= s.minAboveBaseline && f[7] >= 0.3f;
        return growing || ringing;
    }

    // Looser test used only to slow the ramp down: a tonal peak is rising.
    static bool somethingBuilding (const Frame& fr)
    {
        for (auto& tf : fr.tracks)
        {
            const auto& f = tf.f;
            if (f[2] >= 10.0f && f[4] >= 1.5f && f[3] >= 0.0f && f[8] <= -12.0f && f[9] >= 8.0f && f[6] <= 25.0f && f[7] >= 0.15f)
                return true;
        }
        return false;
    }

    // v4.2 (same rule as Freq'd Out v7.1): a peak at 2x..24x of a peak in the same frame that is at least
    // 10 dB louder is that ring's distortion product, not a ring of its own.
    static bool isProductOfLouder (const TrackFeatures& tf, const Frame& fr)
    {
        for (auto& p : fr.tracks)
        {
            if (p.levelDb < tf.levelDb + 10.0f || p.freqHz <= 0.0f) continue;
            const double r = (double) tf.freqHz / p.freqHz;
            const double m = std::round (r);
            if (m >= 2.0 && m <= 24.0 && std::fabs (r / m - 1.0) < 0.015) return true;
        }
        return false;
    }

    bool check (const Frame& fr, Flag& out)
    {
        const TrackFeatures* best = nullptr;
        float bestScore = 0;
        for (auto& tf : fr.tracks)
        {
            if (! looksLikeFeedback (tf.f)) continue;
            if (isProductOfLouder (tf, fr)) continue;
            if (inCooldown (fr.timeSec, tf.freqHz)) continue;
            float score = tf.f[2] + tf.f[3];
            if (score > bestScore) { bestScore = score; best = &tf; }
        }
        if (! best) return false;
        out = { fr.timeSec, best->freqHz, best->levelDb };
        recent.push_back ({ fr.timeSec, best->freqHz });
        return true;
    }

    // Strongest tonal, growing-ish track: used to guess the frequency of a key tap.
    static bool strongestCandidate (const Frame& fr, float& freq)
    {
        float best = -1e9f;
        for (auto& tf : fr.tracks)
        {
            float score = tf.f[2] + 0.5f * std::max (0.0f, tf.f[3]) - 0.3f * tf.f[6];
            if (score > best) { best = score; freq = tf.freqHz; }
        }
        return best > -1e9f;
    }

    void reset() { recent.clear(); }

private:
    struct Recent { double t; float f; };
    std::vector<Recent> recent;

    bool inCooldown (double t, float f)
    {
        recent.erase (std::remove_if (recent.begin(), recent.end(), [&] (const Recent& r) { return t - r.t > s.cooldownSec; }), recent.end());
        for (auto& r : recent)
            if (centsBetween (r.f, f) < 100.0f) return true;
        return false;
    }
};

// ---------------------------------------------------------------------------
// RunController: Listen -> Ramp -> (event: back off, hold) -> Ramp ... -> Done.
// Called from the analysis thread once per frame. Produces a target gain.
//
// v2.0: two-speed ramp. While nothing in the room is building it climbs FAST;
// as soon as a peak starts to build (or the gain gets within `slowZoneDb` of the
// level where the last event happened) it switches to the careful SLOW steps.
class RunController
{
public:
    enum class State { Idle, Listening, Ramping, Holding, Done };

    struct Settings
    {
        double listenSec = 10.0;
        float startDb = -30.0f;
        float maxDb = 18.0f;
        float stepDb = 0.5f;            // slow step (near feedback)
        double stepIntervalSec = 1.5;
        float fastStepDb = 1.0f;        // fast step (nothing building)
        double fastIntervalSec = 0.5;
        float slowZoneDb = 6.0f;        // go slow within this of the last event's gain
        float backoffDb = 6.0f;
        float floorBelowStartDb = 20.0f; // v3.0: gain never backs off below start - this
        double minBackoffGapSec = 1.0;   // v3.0: at most one back-off per second while holding
        double holdSec = 3.0;
        double maxRunSec = 1800.0;       // safety backstop only; normally you press Stop
        bool fixedGain = false;          // v4.0 Freq'd Out mode: hold startDb, no ramp, no back-off
        bool startNearEdge = false;      // v4.5: treat the start as near feedback (slow steps from the first one)
    };

    Settings s;

    void start (double t)
    {
        state = State::Listening;
        t0 = t;
        gainDb = s.startDb;
        events = 0;
        // v4.5: near the edge from the start - slow steps until the first ring shows where the edge really is
        lastEventGain = s.startNearEdge ? s.startDb + s.slowZoneDb : 1e9f;
        lastBackoff = -1e9;
        fast = true;
        atMaxSince = -1;
        endReason.clear();
    }

    void stop (const std::string& why)
    {
        if (state != State::Idle && state != State::Done) endReason = why;
        state = State::Done;
    }

    // Manual nudge (+/- keys). Never above the hard cap.
    void nudge (float db)
    {
        if (state != State::Ramping && state != State::Holding) return;
        gainDb = std::clamp (gainDb + db, -80.0f, s.maxDb);
        atMaxSince = -1;
    }

    float floorDb() const { return s.startDb - s.floorBelowStartDb; }

    // nearFeedback: something in the spectrum is starting to build (see Flagger::somethingBuilding)
    // backOff: false for events the app's own loop can't be causing (it isn't sending anything),
    //          or for further events in the same moment - they are logged but don't cut the gain again.
    void onFrame (double t, bool eventHappened, bool nearFeedback = false, bool backOff = true)
    {
        switch (state)
        {
            case State::Idle:
            case State::Done:
                return;
            case State::Listening:
                if (t - t0 >= s.listenSec) { state = State::Ramping; lastStep = t; gainDb = s.startDb; }
                return;
            case State::Ramping:
            case State::Holding:
                break;
        }

        if (t - t0 > s.maxRunSec) { stop ("Reached the maximum run time"); return; }

        if (s.fixedGain)
        {
            // Freq'd Out does the ring-out itself: the Lab just holds the loop open and logs.
            if (eventHappened) ++events;
            state = State::Ramping;
            fast = false;
            return;
        }

        if (eventHappened)
        {
            ++events;
            if (backOff && (state != State::Holding || t - lastBackoff >= s.minBackoffGapSec))
            {
                lastEventGain = gainDb;
                gainDb = std::max (floorDb(), gainDb - s.backoffDb);
                lastBackoff = t;
                state = State::Holding;
                holdUntil = t + s.holdSec;
            }
            return;
        }

        if (state == State::Holding)
        {
            if (t >= holdUntil) { state = State::Ramping; lastStep = t; }
            return;
        }

        if (gainDb >= s.maxDb)
        {
            if (atMaxSince < 0) atMaxSince = t;   // v3.0: sit at the cap until you press Stop
            return;
        }
        atMaxSince = -1;

        fast = ! nearFeedback && gainDb < lastEventGain - s.slowZoneDb;
        const double interval = fast ? s.fastIntervalSec : s.stepIntervalSec;
        const float step = fast ? s.fastStepDb : s.stepDb;
        if (t - lastStep >= interval)
        {
            gainDb = std::min (s.maxDb, gainDb + step);
            lastStep = t;
        }
    }

    State getState() const { return state; }
    bool outputActive() const { return state == State::Ramping || state == State::Holding; }
    bool isFast() const { return fast; }
    float getGainDb() const { return gainDb; }
    int eventCount() const { return events; }
    const std::string& getEndReason() const { return endReason; }
    double elapsed (double t) const { return t - t0; }
    double secondsAtCap (double t) const { return atMaxSince < 0 ? 0.0 : t - atMaxSince; }

private:
    State state = State::Idle;
    double t0 = 0, lastStep = 0, holdUntil = 0, atMaxSince = -1, lastBackoff = -1e9;
    float gainDb = -30.0f, lastEventGain = 1e9f;
    bool fast = true;
    int events = 0;
    std::string endReason;
};

// ---------------------------------------------------------------------------
// Biquad notch (RBJ peaking EQ with negative gain)
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void setPeak (double fs, double f, double q, double gainDb)
    {
        const double pi = 3.14159265358979323846;
        double A = std::pow (10.0, gainDb / 40.0);
        double w = 2 * pi * f / fs, al = std::sin (w) / (2 * q), c = std::cos (w);
        double a0 = 1 + al / A;
        b0 = (float) ((1 + al * A) / a0); b1 = (float) (-2 * c / a0); b2 = (float) ((1 - al * A) / a0);
        a1 = (float) (-2 * c / a0); a2 = (float) ((1 - al / A) / a0);
    }
    float process (float x)
    {
        float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// ---------------------------------------------------------------------------
// SafetyStage: audio-thread processing of the signal that goes back to the PA.
// - gain follows the target: down instantly, up at most riseDbPerSec
// - up to kMaxNotches notches on frequencies already captured (optional)
// - howl guard: output above ceiling for holdMs -> immediate pull-back
// - hard clip at clipLevel, panic -> silence
class SafetyStage
{
public:
    static constexpr int kMaxNotches = 24;

    std::atomic<float> targetDb { -120.0f };
    std::atomic<bool> outputOn { false };
    std::atomic<bool> panic { false };
    std::atomic<float> ceilingDb { -10.0f };
    std::atomic<float> backoffDb { 6.0f };
    std::atomic<int> howlCount { 0 };     // read by analysis thread
    std::atomic<float> currentDbOut { -120.0f };
    std::atomic<float> outPeakDb { -120.0f };
    std::atomic<float> outPeakHold { -200.0f };  // max since the analysis thread last took it (exchange)

    // notch requests (analysis thread writes freq, then bumps count)
    std::array<std::atomic<float>, kMaxNotches> notchHz {};
    std::atomic<int> notchRequested { 0 };
    std::atomic<bool> clearNotches { false };   // set by analysis thread at the start of a run

    void prepare (double fs)
    {
        sr = fs;
        curDb = -120.0f;
        overSamples = 0;
        riseHold = 0;
        notchesActive = 0;
        for (auto& b : bq) b = Biquad();
        notchRequested.store (0);
    }

    // in: mono mic, out: mono signal to send. n samples.
    void process (const float* in, float* out, int n)
    {
        if (clearNotches.exchange (false))
        {
            notchesActive = 0;
            for (auto& b : bq) b = Biquad();
        }
        int req = notchRequested.load (std::memory_order_acquire);
        while (notchesActive < req && notchesActive < kMaxNotches)
        {
            bq[(size_t) notchesActive].setPeak (sr, notchHz[(size_t) notchesActive].load(), 8.0, -12.0);
            ++notchesActive;
        }

        const bool on = outputOn.load() && ! panic.load();
        const float target = on ? targetDb.load() : -120.0f;
        const float ceilLin = std::pow (10.0f, ceilingDb.load() / 20.0f);
        const int holdSamples = (int) (0.03 * sr);
        const float risePerSample = (float) (6.0 / sr); // 6 dB/s max rise
        float peak = 0;

        if (target < curDb) curDb = target;
        if (curDb <= -119.0f && target > -119.0f) curDb = target; // a run's first step starts at the start gain, not a fade from silence
        for (int i = 0; i < n; ++i)
        {
            if (riseHold > 0) --riseHold;
            else if (curDb < target) curDb = std::min (target, curDb + risePerSample);
            float g = curDb <= -119.0f ? 0.0f : std::pow (10.0f, curDb / 20.0f);
            float y = in[i] * g;
            for (int k = 0; k < notchesActive; ++k) y = bq[(size_t) k].process (y);

            float a = std::fabs (y);
            if (a > ceilLin) { if (++overSamples >= holdSamples) { curDb -= backoffDb.load(); overSamples = 0; riseHold = (int) (0.5 * sr); howlCount.fetch_add (1); } }
            else overSamples = std::max (0, overSamples - 1);

            y = std::clamp (y, -kClip, kClip);
            peak = std::max (peak, std::fabs (y));
            out[i] = y;
        }
        currentDbOut.store (curDb);
        const float blockPeakDb = 20.0f * std::log10 (peak + 1e-9f);
        outPeakDb.store (blockPeakDb);
        if (blockPeakDb > outPeakHold.load()) outPeakHold.store (blockPeakDb);
    }

    float getCurrentDb() const { return curDb; }

private:
    static constexpr float kClip = 0.89f; // about -1 dBFS
    double sr = 48000;
    float curDb = -120.0f;
    int overSamples = 0;
    int notchesActive = 0;
    int riseHold = 0;
    std::array<Biquad, kMaxNotches> bq {};
};
} // namespace sjam
