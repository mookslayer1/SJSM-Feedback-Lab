#pragma once
// The "agent": a small neural network (11 inputs -> 16 hidden -> 1 output) that
// answers "is this peak the start of feedback?" for every tracked peak, every frame.
// Small on purpose: it trains in seconds on a laptop, runs easily in real time,
// and can later be dropped into any plugin with a few lines of code.
#include "Analyzer.h"
#include "Control.h"
#include "Events.h"
#include <random>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <map>
#include <memory>

namespace sjam
{
class Model
{
public:
    static constexpr int H = 16;
    std::array<float, kNumFeatures> mean {}, sd {};
    std::array<std::array<float, kNumFeatures>, H> W1 {};
    std::array<float, H> b1 {}, W2 {};
    float b2 = 0;
    float threshold = 0.7f;
    bool valid = false;

    float predict (const std::array<float, kNumFeatures>& x) const
    {
        float hid[H];
        return forward (x, hid);
    }

    float forward (const std::array<float, kNumFeatures>& x, float* hid) const
    {
        float z[kNumFeatures];
        for (int i = 0; i < kNumFeatures; ++i) z[i] = (x[(size_t) i] - mean[(size_t) i]) / sd[(size_t) i];
        float o = b2;
        for (int h = 0; h < H; ++h)
        {
            float a = b1[(size_t) h];
            for (int i = 0; i < kNumFeatures; ++i) a += W1[(size_t) h][(size_t) i] * z[i];
            hid[h] = std::tanh (a);
            o += W2[(size_t) h] * hid[h];
        }
        return 1.0f / (1.0f + std::exp (-o));
    }

    bool save (const std::string& path) const
    {
        std::ofstream f (path);
        if (! f) return false;
        f << std::setprecision (9);
        f << "SJAM_FEEDBACK_MODEL 1\nfeature_version " << kFeatureVersion << "\nfeatures " << kNumFeatures << "\nhidden " << H << "\n";
        f << "threshold " << threshold << "\nmean";
        for (auto v : mean) f << ' ' << v;
        f << "\nsd";
        for (auto v : sd) f << ' ' << v;
        f << "\nW1";
        for (auto& r : W1) for (auto v : r) f << ' ' << v;
        f << "\nb1";
        for (auto v : b1) f << ' ' << v;
        f << "\nW2";
        for (auto v : W2) f << ' ' << v;
        f << "\nb2 " << b2 << "\n";
        return (bool) f;
    }

    bool load (const std::string& path, std::string& error)
    {
        std::ifstream f (path);
        std::string tag;
        int ver = 0, fv = 0, nf = 0, nh = 0;
        if (! (f >> tag >> ver) || tag != "SJAM_FEEDBACK_MODEL") { error = "Not a Feedback Lab model file"; return false; }
        auto expect = [&] (const char* name) { std::string t; f >> t; return t == name; };
        if (! expect ("feature_version") || ! (f >> fv)) { error = "Damaged model file"; return false; }
        if (fv != kFeatureVersion) { error = "Model was trained with a different feature set - retrain it"; return false; }
        if (! expect ("features") || ! (f >> nf) || nf != kNumFeatures) { error = "Feature count mismatch"; return false; }
        if (! expect ("hidden") || ! (f >> nh) || nh != H) { error = "Hidden size mismatch"; return false; }
        if (! expect ("threshold") || ! (f >> threshold)) { error = "Damaged model file"; return false; }
        auto readArr = [&] (const char* name, float* p, int n) {
            if (! expect (name)) return false;
            for (int i = 0; i < n; ++i) if (! (f >> p[i])) return false;
            return true; };
        if (! readArr ("mean", mean.data(), kNumFeatures) || ! readArr ("sd", sd.data(), kNumFeatures)
            || ! readArr ("W1", &W1[0][0], H * kNumFeatures) || ! readArr ("b1", b1.data(), H)
            || ! readArr ("W2", W2.data(), H) || ! readArr ("b2", &b2, 1))
        { error = "Damaged model file"; return false; }
        valid = true;
        return true;
    }
};

// ---------------------------------------------------------------------------
// Labelling rules: how confirmed/rejected events become training examples.
struct Labeler
{
    static constexpr float kMatchCents = 70.0f;
    static constexpr double kPre = 1.0, kPost = 0.3;   // positive window around onset
    static constexpr double kUncertain = 3.0;          // ignore a bit either side

    enum Kind { Negative, HardNegative, Positive, Ignore };

    struct Onset { double t; float f; bool human = false; double tObv = -1; double end() const { return tObv > t ? tObv : t; } };
    std::vector<Onset> onsets, rejected, pending;

    explicit Labeler (const std::vector<Event>& ev)
    {
        std::vector<Event> conf;
        for (auto& e : ev)
        {
            // v3.0: events while the mic was clipping are distortion, not clean examples - left out
            if (e.hasFlag ("mic_clipped")) { pending.push_back ({ e.t, e.freqHz }); continue; }
            if (e.status == "confirmed") conf.push_back (e);
            else if (e.status == "rejected") rejected.push_back ({ e.t, e.freqHz });
            else pending.push_back ({ e.t, e.freqHz });
        }
        std::sort (conf.begin(), conf.end(), [] (const Event& a, const Event& b) { return a.t < b.t; });
        // merge confirmed events at the same frequency within 2 s (e.g. auto flag + key tap)
        for (auto& e : conf)
        {
            bool merged = false;
            for (auto& o : onsets)
                if (centsBetween (o.f, e.freqHz) < kMatchCents && std::fabs (e.t - o.t) < 2.0) { o.t = std::min (o.t, e.t); o.tObv = std::max (o.end(), e.obviousT()); o.human = o.human || e.isHuman(); merged = true; break; }
            if (! merged) onsets.push_back ({ e.t, e.freqHz, e.isHuman(), e.obviousT() });
        }
    }

    Kind label (double t, float f, float slopeShort) const
    {
        bool ignore = false;
        for (auto& o : onsets)
        {
            if (centsBetween (o.f, f) >= kMatchCents) continue;
            // v4.4: the positive window runs from just before the build-up to just after the
            // moment it became obvious, so the whole build-up is learned as feedback
            if (t >= o.t - kPre && t <= o.end() + kPost)
            {
                // before the event: only frames already building; after it: not the
                // decay caused by the app pulling the gain back
                bool usable = t < o.end() ? slopeShort > (t < o.t ? 2.0f : 0.0f) : slopeShort > -5.0f;
                return usable ? Positive : Ignore;
            }
            if (t >= o.t - kUncertain && t <= o.end() + kUncertain) ignore = true;
        }
        if (ignore) return Ignore;
        for (auto& p : pending)
            if (centsBetween (p.f, f) < kMatchCents && std::fabs (t - p.t) <= kUncertain) return Ignore;
        for (auto& r : rejected)
            if (centsBetween (r.f, f) < kMatchCents && t >= r.t - 2.0 && t <= r.t + 1.0) return HardNegative;
        return Negative;
    }
};

// ---------------------------------------------------------------------------
struct Sample { std::array<float, kNumFeatures> x; float y; float w; };

struct EvalTrack { double t; float freq; int trackId; std::array<float, kNumFeatures> x; };

struct EvalSession
{
    std::vector<Labeler::Onset> onsets;
    std::vector<Labeler::Onset> rejected;   // v4.4: to tell clear mistakes from unmarked alerts
    std::vector<EvalTrack> rows;   // every tracked peak, every frame
    double durationSec = 0;
};

class DatasetBuilder
{
public:
    std::vector<Sample> train;
    std::vector<EvalSession> eval;
    int positives = 0, negatives = 0, hardNegatives = 0;

    // Sessions are streamed frame by frame (so a long recording never has to sit
    // in memory). listenSec: the quiet Listen step at the start is skipped.
    void beginSession (const std::vector<Event>& ev, bool asValidation, double listenSec)
    {
        lab = std::make_unique<Labeler> (ev);
        cur = EvalSession();
        cur.onsets = lab->onsets;
        cur.rejected = lab->rejected;
        curVal = asValidation;
        curListen = listenSec;
    }

    void addFrame (const Frame& fr)
    {
        if (! lab || fr.timeSec <= curListen + 0.5) return;
        cur.durationSec = fr.timeSec - curListen;
        for (auto& tf : fr.tracks)
        {
            if (curVal) { cur.rows.push_back ({ fr.timeSec, tf.freqHz, tf.trackId, tf.f }); continue; }
            auto k = lab->label (fr.timeSec, tf.freqHz, tf.f[3]);
            if (k == Labeler::Ignore) continue;
            if (k == Labeler::Positive) { train.push_back ({ tf.f, 1.0f, 1.0f }); ++positives; }
            else if (k == Labeler::HardNegative) { train.push_back ({ tf.f, 0.0f, 3.0f }); ++hardNegatives; }
            else if (uni (rng) < 0.25f) { train.push_back ({ tf.f, 0.0f, 1.0f }); ++negatives; }
        }
    }

    void endSession()
    {
        if (curVal) eval.push_back (std::move (cur));
        cur = EvalSession();
        lab.reset();
    }

    // Convenience for tests: a whole session at once.
    void addSession (const std::vector<Frame>& frames, const std::vector<Event>& ev, bool asValidation, double listenSec)
    {
        beginSession (ev, asValidation, listenSec);
        for (auto& f : frames) addFrame (f);
        endSession();
    }

private:
    std::unique_ptr<Labeler> lab;
    EvalSession cur;
    bool curVal = false;
    double curListen = 0;
    std::mt19937 rng { 1234 };
    std::uniform_real_distribution<float> uni { 0.0f, 1.0f };
};

// ---------------------------------------------------------------------------
struct EvalResult
{
    int onsets = 0, detected = 0, falseAlarms = 0;
    double medianLeadSec = 0, minutes = 0;
    // v4.4
    double medianLeadObvSec = 0;   // warning before the moment the ring became obvious
    bool anyBuildUp = false;       // some onsets carry a separate build-up time
    int repeats = 0;               // alerts on a pitch that rang nearby in time (same ring again, or its tail) - not counted as false
    int falseAtRejected = 0;       // of the false alarms: at a pitch you rejected (the clearest mistakes)
};

// Run a detector (model or flagger) over validation rows. An alert counts as
// "true" if it lands within 2 s before / 1 s after a confirmed onset at that pitch.
// Persistence: a peak must look like feedback for this many frames in a row
// (about 21 ms each at 48 kHz) before it counts as an alert. Used live as well.
constexpr int kAlertFrames = 3;

class AlertGate
{
public:
    // call once per tracked peak per frame, frames in time order
    bool update (int trackId, double t, bool hot, int minFrames = kAlertFrames)
    {
        auto& c = counts[trackId];
        if (t - c.lastT > 0.1) c.n = 0;
        c.lastT = t;
        c.n = hot ? c.n + 1 : 0;
        if (counts.size() > 512) prune (t);
        return c.n >= minFrames;
    }
private:
    struct C { int n = 0; double lastT = -1e9; };
    std::map<int, C> counts;
    void prune (double t) { for (auto it = counts.begin(); it != counts.end();) it = (t - it->second.lastT > 1.0) ? counts.erase (it) : std::next (it); }
};

template <typename IsAlert>
// humanOnly: only count events YOU marked (tap/click) - the fair test for the
// rule-based flagger, which otherwise gets credit for finding its own events.
EvalResult evaluate (const std::vector<EvalSession>& sessions, IsAlert&& isAlert, std::vector<EvalTrack>* falseAlarmLog = nullptr,
                     int minFrames = kAlertFrames, bool humanOnly = false)
{
    EvalResult r;
    std::vector<double> leads, leadsObv;
    for (auto& s : sessions)
    {
        r.onsets += (int) s.onsets.size();
        r.minutes += s.durationSec / 60.0;
        std::vector<double> firstHit (s.onsets.size(), 1e9);
        struct Recent { double t; float f; };
        std::vector<Recent> recent;
        AlertGate gate;
        for (auto& row : s.rows)
        {
            if (! gate.update (row.trackId, row.t, isAlert (row), minFrames)) continue;
            bool cooling = false;
            for (auto& rc : recent)
                if (row.t - rc.t < 2.0 && centsBetween (rc.f, row.freq) < 100.0f) { cooling = true; break; }
            if (cooling) continue;
            recent.push_back ({ row.t, row.freq });
            if (recent.size() > 64) recent.erase (recent.begin());

            bool matched = false, neutral = false, related = false;
            for (size_t i = 0; i < s.onsets.size(); ++i)
            {
                auto& o = s.onsets[i];
                if (centsBetween (o.f, row.freq) >= Labeler::kMatchCents) continue;
                if (row.t >= o.t - 2.0 && row.t <= o.end() + 1.0) { firstHit[i] = std::min (firstHit[i], row.t); matched = true; }
                else if (row.t > o.end() + 1.0 && row.t <= o.end() + 4.0) neutral = true; // tail of a pulled-back event
                else if (row.t >= o.t - 10.0 && row.t <= o.end() + 10.0) related = true;             // same ring again / building again
            }
            if (matched || neutral) continue;
            if (related) { ++r.repeats; continue; }
            ++r.falseAlarms;
            for (auto& rj : s.rejected)
                if (centsBetween (rj.f, row.freq) < Labeler::kMatchCents && std::fabs (row.t - rj.t) <= 3.0) { ++r.falseAtRejected; break; }
            if (falseAlarmLog) falseAlarmLog->push_back (row);
        }
        for (size_t i = 0; i < s.onsets.size(); ++i)
        {
            if (humanOnly && ! s.onsets[i].human) { --r.onsets; continue; }
            if (s.onsets[i].end() > s.onsets[i].t + 0.05) r.anyBuildUp = true;
            if (firstHit[i] < 1e8) { ++r.detected; leads.push_back (s.onsets[i].t - firstHit[i]); leadsObv.push_back (s.onsets[i].end() - firstHit[i]); }
        }
    }
    if (! leads.empty())
    {
        std::sort (leads.begin(), leads.end());
        r.medianLeadSec = leads[leads.size() / 2];
        std::sort (leadsObv.begin(), leadsObv.end());
        r.medianLeadObvSec = leadsObv[leadsObv.size() / 2];
    }
    return r;
}

// ---------------------------------------------------------------------------
class Trainer
{
public:
    int epochs = 40;
    float lr = 3e-3f, l2 = 1e-4f;
    int batch = 128;

    Model train (std::vector<Sample> data, std::string& log)
    {
        Model m;
        std::ostringstream out;
        int pos = 0;
        for (auto& s : data) if (s.y > 0.5f) ++pos;
        int neg = (int) data.size() - pos;
        if (pos < 20 || neg < 20)
        {
            out << "Not enough labelled data yet: " << pos << " feedback examples, " << neg << " non-feedback examples.\n"
                << "Record more ring-outs and confirm/reject the events first.\n";
            log = out.str();
            return m;
        }

        // standardise
        for (int i = 0; i < kNumFeatures; ++i)
        {
            double s1 = 0, s2 = 0;
            for (auto& s : data) { s1 += s.x[(size_t) i]; s2 += (double) s.x[(size_t) i] * s.x[(size_t) i]; }
            double mu = s1 / data.size(), var = s2 / data.size() - mu * mu;
            m.mean[(size_t) i] = (float) mu;
            m.sd[(size_t) i] = (float) std::max (1e-3, std::sqrt (std::max (0.0, var)));
        }
        // balance classes
        double wPos = 0, wNeg = 0;
        for (auto& s : data) (s.y > 0.5f ? wPos : wNeg) += s.w;
        float posScale = (float) (wNeg / std::max (1e-9, wPos));
        for (auto& s : data) if (s.y > 0.5f) s.w *= posScale;

        std::mt19937 rng (42);
        std::normal_distribution<float> nd (0.0f, 1.0f);
        const float s1 = std::sqrt (1.0f / kNumFeatures), s2 = std::sqrt (1.0f / Model::H);
        for (auto& r : m.W1) for (auto& v : r) v = nd (rng) * s1;
        for (auto& v : m.W2) v = nd (rng) * s2;

        // Adam state
        const int P = Model::H * kNumFeatures + Model::H + Model::H + 1;
        std::vector<float> g ((size_t) P), mo ((size_t) P, 0), ve ((size_t) P, 0);
        auto param = [&] (int idx) -> float& {
            if (idx < Model::H * kNumFeatures) return m.W1[(size_t) (idx / kNumFeatures)][(size_t) (idx % kNumFeatures)];
            idx -= Model::H * kNumFeatures;
            if (idx < Model::H) return m.b1[(size_t) idx];
            idx -= Model::H;
            if (idx < Model::H) return m.W2[(size_t) idx];
            return m.b2; };

        std::vector<size_t> order (data.size());
        std::iota (order.begin(), order.end(), 0);
        int step = 0;
        const float b1c = 0.9f, b2c = 0.999f;
        for (int ep = 0; ep < epochs; ++ep)
        {
            std::shuffle (order.begin(), order.end(), rng);
            double lossSum = 0, wSum = 0;
            for (size_t start = 0; start < order.size(); start += (size_t) batch)
            {
                std::fill (g.begin(), g.end(), 0.0f);
                size_t end = std::min (order.size(), start + (size_t) batch);
                float bw = 0;
                for (size_t q = start; q < end; ++q)
                {
                    auto& s = data[order[q]];
                    float hid[Model::H];
                    float p = m.forward (s.x, hid);
                    float pc = std::clamp (p, 1e-6f, 1 - 1e-6f);
                    lossSum += -s.w * (s.y * std::log (pc) + (1 - s.y) * std::log (1 - pc));
                    wSum += s.w;
                    bw += s.w;
                    float d = s.w * (p - s.y); // dL/do
                    float z[kNumFeatures];
                    for (int i = 0; i < kNumFeatures; ++i) z[i] = (s.x[(size_t) i] - m.mean[(size_t) i]) / m.sd[(size_t) i];
                    for (int h = 0; h < Model::H; ++h)
                    {
                        g[(size_t) (Model::H * kNumFeatures + Model::H + h)] += d * hid[h];
                        float dh = d * m.W2[(size_t) h] * (1 - hid[h] * hid[h]);
                        g[(size_t) (Model::H * kNumFeatures + h)] += dh;
                        for (int i = 0; i < kNumFeatures; ++i) g[(size_t) (h * kNumFeatures + i)] += dh * z[i];
                    }
                    g[(size_t) (P - 1)] += d;
                }
                ++step;
                for (int k = 0; k < P; ++k)
                {
                    float& w = param (k);
                    float gk = g[(size_t) k] / std::max (1e-6f, bw) + l2 * w;
                    mo[(size_t) k] = b1c * mo[(size_t) k] + (1 - b1c) * gk;
                    ve[(size_t) k] = b2c * ve[(size_t) k] + (1 - b2c) * gk * gk;
                    float mh = mo[(size_t) k] / (1 - std::pow (b1c, (float) step));
                    float vh = ve[(size_t) k] / (1 - std::pow (b2c, (float) step));
                    w -= lr * mh / (std::sqrt (vh) + 1e-8f);
                }
            }
            if (ep % 10 == 9 || ep == epochs - 1)
                out << "  epoch " << (ep + 1) << "/" << epochs << "  loss " << std::fixed << std::setprecision (4) << (lossSum / std::max (1e-9, wSum)) << "\n";
        }
        m.valid = true;
        log = out.str();
        return m;
    }
};

inline std::string describe (const char* name, const EvalResult& r)
{
    std::ostringstream o;
    o << std::fixed << std::setprecision (2);
    auto lead = [&] (double v, const char* what) {
        o << (v >= 0 ? "warning " : "late by ") << std::fabs (v) << " s " << (v >= 0 ? "before " : "after ") << what; };
    o << name << ": caught " << r.detected << " of " << r.onsets << " feedback events";
    if (r.detected > 0)
    {
        o << ", median ";
        if (r.anyBuildUp) { lead (r.medianLeadObvSec, "it was obvious"); o << " ("; lead (r.medianLeadSec, "the start of the build-up"); o << ")"; }
        else lead (r.medianLeadSec, "the logged event");
    }
    o << ", " << r.falseAlarms << " false alarms (" << (r.minutes > 0 ? r.falseAlarms / r.minutes : 0.0) << " per minute";
    if (r.falseAtRejected > 0) o << ", " << r.falseAtRejected << " at pitches you rejected";
    o << ")";
    if (r.repeats > 0) o << ", plus " << r.repeats << " repeat alerts on rings already logged";
    o << "\n";
    return o.str();
}
} // namespace sjam
