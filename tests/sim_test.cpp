// Closed-loop feedback simulator for testing the core engine without a PA.
// Build: g++ -O2 -std=c++17 -I../Source tests/sim_test.cpp -o sim_test
#include "core/Model.h"
#include <cstdio>
#include <complex>

using namespace sjam;

struct Room
{
    std::vector<int> d { 480, 731, 1103, 1597, 2203, 2903 };
    std::vector<float> a { 0.45f, 0.30f, -0.28f, 0.22f, 0.18f, -0.12f };
    float p = 0.35f; // one-pole lowpass coefficient
    float lpState = 0;

    float magAt (double hz, double fs) const
    {
        const double pi = 3.14159265358979323846;
        double w = 2 * pi * hz / fs;
        std::complex<double> s = 0;
        for (size_t k = 0; k < d.size(); ++k) s += (double) a[k] * std::polar (1.0, -w * d[k]);
        std::complex<double> lp = (1.0 - (double) p) / (1.0 - (double) p * std::polar (1.0, -w));
        return std::abs (s * lp);
    }
};

struct SimResult { double firstEvent = -1; std::vector<float> mic; std::vector<Event> events; int flags = 0, howls = 0; std::vector<std::pair<double,float>> gain; Room room; };

SimResult simulate (unsigned seed, double seconds, const Room& roomIn)
{
    const double fs = 48000;
    Room room = roomIn;
    std::mt19937 rng (seed);
    std::normal_distribution<float> nd (0.0f, 1.0f);
    std::uniform_real_distribution<float> uni (0.0f, 1.0f);

    Analyzer::Config ac; ac.sampleRate = fs;
    RunController rc; rc.s.listenSec = 5; // everything else: the app's real defaults
    rc.s.maxRunSec = seconds;
    ac.baselineEndSec = rc.s.listenSec;
    Analyzer an (ac);
    Flagger fl;
    SafetyStage safe; safe.prepare (fs);

    const int block = 256;
    const int total = (int) (seconds * fs);
    const int maxD = 4096;
    std::vector<float> outHist ((size_t) maxD, 0.0f);
    int hpos = 0;
    SimResult res;
    res.mic.reserve ((size_t) total);

    float lpN = 0, env = 0;
    double phase[6] = {}, singF = 0, singUntil = -1, nextSing = 8 + uni (rng) * 4;
    bool vib = false;
    int notchCount = 0;
    int lastHowl = 0;

    rc.start (0);
    std::vector<float> mic ((size_t) block), out ((size_t) block);
    for (int n0 = 0; n0 < total; n0 += block)
    {
        double t = n0 / fs;
        for (int i = 0; i < block; ++i)
        {
            double tt = (n0 + i) / fs;
            // talker: filtered noise with syllable envelope and pauses
            lpN = 0.85f * lpN + 0.15f * nd (rng);
            float syl = 0.5f + 0.5f * (float) std::sin (2 * 3.14159 * 4.0 * tt);
            bool talking = std::fmod (tt + seed, 7.0) < 4.5;
            env = 0.999f * env + 0.001f * (talking ? syl : 0.0f);
            float src = 0.03f * env * lpN;
            // singer: held harmonic notes (should NOT be learnt as feedback)
            if (tt >= nextSing && singUntil < 0) { singF = 180 + uni (rng) * 420; singUntil = tt + 2.5; vib = uni (rng) < 0.5f; }
            if (singUntil > 0)
            {
                double f = singF * (vib ? (1 + 0.006 * std::sin (2 * 3.14159 * 5.5 * tt)) : 1.0);
                for (int h = 0; h < 6; ++h)
                {
                    phase[h] += 2 * 3.14159265 * f * (h + 1) / fs;
                    src += (float) (0.05 / (h + 1) * std::sin (phase[h]));
                }
                if (tt > singUntil) { singUntil = -1; nextSing = tt + 6 + uni (rng) * 6; }
            }
            // fan heater: steady 820 Hz tone, present from the start
            src += 0.003f * (float) std::sin (2 * 3.14159265 * 820.0 * tt);

            // room return of what the PA played
            float r = 0;
            for (size_t k = 0; k < room.d.size(); ++k)
                r += room.a[k] * outHist[(size_t) ((hpos - room.d[k] + maxD * 4 + i) % maxD)];
            room.lpState = (1 - room.p) * r + room.p * room.lpState;
            mic[(size_t) i] = src + room.lpState + 1e-4f * nd (rng);
            // NB: out for this sample is computed after the block; delays >= 480 > block so this is causal
        }
        safe.outputOn.store (rc.outputActive());
        safe.targetDb.store (rc.getGainDb());
        safe.process (mic.data(), out.data(), block);
        for (int i = 0; i < block; ++i) outHist[(size_t) ((hpos + i) % maxD)] = out[(size_t) i];
        hpos = (hpos + block) % maxD;
        res.mic.insert (res.mic.end(), mic.begin(), mic.end());

        an.push (mic.data(), block, [&] (const Frame& fr) {
            bool ev = false;
            int hc = safe.howlCount.load();
            Flagger::Flag f;
            float gdb = rc.getGainDb();
            if (rc.outputActive() && fl.check (fr, f))
            {
                res.events.push_back ({ fr.timeSec, f.freq, "auto", "pending", gdb, -1, "" });
                ev = true; ++res.flags;
                if (res.firstEvent < 0) res.firstEvent = fr.timeSec;
            }
            if (hc != lastHowl)
            {
                lastHowl = hc; ++res.howls;
                float fq = 0;
                if (! ev && Flagger::strongestCandidate (fr, fq)) res.events.push_back ({ fr.timeSec, fq, "howl", "pending", gdb, -1, "" });
                ev = true;
            }
            if (ev && notchCount < SafetyStage::kMaxNotches && ! res.events.empty())
            {
                safe.notchHz[(size_t) notchCount].store (res.events.back().freqHz);
                safe.notchRequested.store (++notchCount);
            }
            rc.onFrame (fr.timeSec, ev, Flagger::somethingBuilding (fr));
            res.gain.push_back ({ fr.timeSec, rc.outputActive() ? rc.getGainDb() : -120.0f });
        });
        (void) t;
    }

    res.room = room;
    // "Human review": confirm if the loop really was near instability at that pitch
    for (auto& e : res.events)
    {
        double g = std::pow (10.0, e.gainDb / 20.0) * room.magAt (e.freqHz, fs);
        e.status = g >= 0.8 ? "confirmed" : "rejected";
    }
    return res;
}

std::vector<Frame> analyseOffline (const std::vector<float>& x, double listenSec)
{
    Analyzer::Config ac; ac.sampleRate = 48000; ac.baselineEndSec = listenSec;
    Analyzer an (ac);
    std::vector<Frame> frames;
    an.push (x.data(), (int) x.size(), [&] (const Frame& f) { frames.push_back (f); });
    return frames;
}

int main()
{
    Room room;
    int fails = 0;
    auto check = [&] (bool ok, const char* what) { std::printf ("%s  %s\n", ok ? "PASS" : "FAIL", what); if (! ok) ++fails; };

    // 1) FFT/analyzer sanity: a pure 1 kHz tone is found at ~1 kHz, ~-6 dBFS
    {
        Analyzer::Config ac; ac.sampleRate = 48000;
        Analyzer an (ac);
        std::vector<float> x (48000);
        for (size_t i = 0; i < x.size(); ++i) x[i] = 0.5f * (float) std::sin (2 * 3.14159265 * 1000.0 * i / 48000.0);
        Frame last;
        an.push (x.data(), (int) x.size(), [&] (const Frame& f) { last = f; });
        bool ok = ! last.tracks.empty() && std::fabs (last.tracks[0].freqHz - 1000) < 2 && std::fabs (last.tracks[0].levelDb + 6.02f) < 0.5f;
        std::printf ("     tone: %.2f Hz at %.2f dBFS\n", last.tracks.empty() ? 0 : last.tracks[0].freqHz, last.tracks.empty() ? 0 : last.tracks[0].levelDb);
        check (ok, "analyzer finds a 1 kHz tone at the right level");
    }

    // 1b) safety stage: a sustained loud output trips the howl guard; panic silences
    {
        SafetyStage sf; sf.prepare (48000);
        sf.targetDb.store (0.0f); sf.outputOn.store (true); sf.ceilingDb.store (-10.0f);
        std::vector<float> in (4800), out (4800);
        for (size_t i = 0; i < in.size(); ++i) in[i] = 0.8f * (float) std::sin (2 * 3.14159265 * 1000.0 * i / 48000.0);
        sf.process (in.data(), out.data(), (int) in.size());
        check (sf.howlCount.load() >= 1 && sf.getCurrentDb() <= -5.9f, "howl guard pulls the gain back within 100 ms");
        float pk = 0; for (auto v : out) pk = std::max (pk, std::fabs (v));
        check (pk <= 0.8901f, "output never exceeds the -1 dBFS clip");
        sf.panic.store (true);
        sf.process (in.data(), out.data(), (int) in.size());
        float pk2 = 0; for (auto v : out) pk2 = std::max (pk2, std::fabs (v));
        check (pk2 == 0.0f, "panic gives instant silence");
    }

    // 1c) quiet room, nothing building: the ramp must actually climb, fast, to the cap
    {
        RunController rc;
        rc.start (0);
        const double hop = 1024.0 / 48000.0;
        double tAt0 = -1, tAtMax = -1;
        for (double t = 0; t < 120; t += hop)
        {
            rc.onFrame (t, false, false);
            if (tAt0 < 0 && rc.getGainDb() >= 0.0f) tAt0 = t;
            if (tAtMax < 0 && rc.getGainDb() >= rc.s.maxDb) tAtMax = t;
        }
        std::printf ("     quiet room ramp: start %.0f dB, reaches 0 dB after %.1f s, cap %+.0f dB after %.1f s (incl. %.0f s Listen)\n",
                     rc.s.startDb, tAt0, rc.s.maxDb, tAtMax, rc.s.listenSec);
        check (tAt0 > 0 && tAt0 < rc.s.listenSec + 20.0, "quiet-room ramp gets to 0 dB within 20 s of Listen ending");
        check (tAtMax > 0 && tAtMax < rc.s.listenSec + 30.0, "quiet-room ramp reaches the gain cap within 30 s");

        // near feedback -> slow steps
        RunController r2; r2.start (0);
        for (double t = 0; t < 11; t += hop) r2.onFrame (t, false, false);
        float g0 = r2.getGainDb();
        for (double t = 11; t < 14; t += hop) r2.onFrame (t, false, true);
        check (! r2.isFast() && r2.getGainDb() - g0 <= 1.01f, "ramp slows to small steps when something is building");
        float before = r2.getGainDb();
        r2.nudge (+1.0f);
        float up = r2.getGainDb();
        r2.nudge (+100.0f);
        check (std::fabs (up - before - 1.0f) < 1e-4f && r2.getGainDb() <= r2.s.maxDb + 1e-4f, "manual nudge moves 1 dB and can never pass the cap");
    }

    // 1d) v3.0: back-offs can't stack into the abyss; the run waits at the cap
    {
        RunController rc; rc.start (0);
        const double hop = 1024.0 / 48000.0;
        for (double t = 0; t < 11; t += hop) rc.onFrame (t, false);
        // a burst of 60 events, 0.2 s apart (the kind of thing that happened in your runs)
        double t = 11;
        for (int i = 0; i < 60; ++i, t += 0.2) rc.onFrame (t, true);
        std::printf ("     after 60 rapid events: gain %.1f dB (floor %.1f dB)\n", rc.getGainDb(), rc.floorDb());
        check (rc.getGainDb() >= rc.floorDb() - 1e-3f, "gain never backs off below the floor");
        RunController r2; r2.start (0);
        for (double tt = 0; tt < 11; tt += hop) r2.onFrame (tt, false);
        float g = r2.getGainDb();
        r2.onFrame (11.0, true); r2.onFrame (11.1, true); r2.onFrame (11.2, true);
        check (std::fabs ((g - r2.getGainDb()) - r2.s.backoffDb) < 1e-3f, "events in the same moment back off only once");
        RunController r3; r3.start (0);
        r3.onFrame (11.0, false);
        float g3 = r3.getGainDb();
        r3.onFrame (11.1, true, false, false);
        check (std::fabs (r3.getGainDb() - g3) < 1e-3f, "events the app's loop can't cause don't cut the gain");
        RunController r4; r4.start (0);
        for (double tt = 0; tt < 600; tt += hop) r4.onFrame (tt, false);
        check (r4.getState() == RunController::State::Ramping && r4.getGainDb() >= r4.s.maxDb, "run sits at the cap and waits for Stop");
    }

    // 1e) v4.2: a howl that clips the PA is flagged once, at its own pitch - not at its distortion products
    {
        Analyzer::Config ac; ac.sampleRate = 48000; ac.baselineEndSec = 2.0;
        Analyzer an (ac);
        Flagger fl; fl.s.cooldownSec = 0.3;   // short cooldown so any product that slipped through would show
        std::mt19937 rng (7); std::normal_distribution<float> nd (0.0f, 1.0f);
        // clip at 8x the sample rate, then low-pass and decimate - like an analogue stage clipping before
        // the converter, so the test sees real harmonics and not digital aliasing
        const int OS = 8;
        std::vector<double> fir (255);
        {
            const double fc = 20000.0 / (48000.0 * OS);
            for (int k = 0; k < 255; ++k)
            {
                const double n = k - 127, w = 0.42 - 0.5 * std::cos (2 * 3.14159265358979 * k / 254) + 0.08 * std::cos (4 * 3.14159265358979 * k / 254);
                fir[(size_t) k] = (n == 0 ? 2 * fc : std::sin (2 * 3.14159265358979 * fc * n) / (3.14159265358979 * n)) * w;
            }
        }
        std::vector<double> hi ((size_t) (48000 * 6 * OS));
        double ph = 0;
        for (size_t i = 0; i < hi.size(); ++i)
        {
            double t = i / (48000.0 * OS);
            double amp = t < 2.0 ? 0.0 : std::pow (10.0, (-50.0 + 14.0 * (t - 2.0)) / 20.0);
            ph += 2 * 3.14159265358979 * 1100.0 / (48000.0 * OS);
            hi[i] = std::tanh (3.0 * amp * std::sin (ph)) / 3.0 * 1.5;
        }
        std::vector<float> x ((size_t) (48000 * 6));
        for (size_t i = 0; i < x.size(); ++i)
        {
            double acc = 0;
            const long c = (long) (i * OS);
            for (int k = 0; k < 255; ++k)
            {
                const long j = c - k;
                if (j >= 0) acc += fir[(size_t) k] * hi[(size_t) j];
            }
            x[i] = (float) acc + 1e-4f * nd (rng);
        }
        std::vector<float> flagged;
        an.push (x.data(), (int) x.size(), [&] (const Frame& fr) {
            Flagger::Flag f;
            if (fr.timeSec > 2.0 && fl.check (fr, f)) flagged.push_back (f.freq);
        });
        int fundamental = 0, products = 0;
        for (float f : flagged) { (centsBetween (f, 1100.0f) < 50.0f ? fundamental : products)++; if (centsBetween (f, 1100.0f) >= 50.0f) std::printf ("       other flag: %.1f Hz (x%.2f)\n", f, f / 1100.0f); }
        std::printf ("     clipping howl at 1.1 kHz: %d flags at 1.1 kHz, %d at other pitches\n", fundamental, products);
        check (fundamental >= 1 && products == 0, "a clipping howl is flagged at its own pitch only");
    }

    // 2) closed-loop sessions
    std::vector<SimResult> sims;
    for (unsigned s = 0; s < 5; ++s)
    {
        Room r = room;
        // vary the room a little each session (different positions/venues)
        for (auto& d : r.d) d += (int) (s * 37) % 211;
        sims.push_back (simulate (100 + s, 200.0, r));
        int conf = 0, rej = 0;
        for (auto& e : sims.back().events) (e.status == "confirmed" ? conf : rej)++;
        std::printf ("     session %u: %d auto flags, %d howl pull-backs, %d confirmed, %d rejected, mic peak ok\n",
                     s, sims.back().flags, sims.back().howls, conf, rej);
        float pk = 0;
        for (auto v : sims.back().mic) pk = std::max (pk, std::fabs (v));
        check (pk < 2.5f, "mic level stays bounded (safety + back-off keep the loop under control)");
        check (conf >= 3, "session produced real feedback events to learn from");
        std::printf ("     first feedback event after %.1f s\n", sims.back().firstEvent);
        check (sims.back().firstEvent > 0 && sims.back().firstEvent < 40.0, "real defaults reach feedback quickly (under 40 s)");
    }

    // 3) train on 4 sessions, test on the 5th (never seen)
    DatasetBuilder db;
    for (size_t i = 0; i < sims.size(); ++i)
        db.addSession (analyseOffline (sims[i].mic, 5.0), sims[i].events, i == sims.size() - 1, 5.0);
    std::printf ("     dataset: %d feedback, %d normal, %d hard (rejected) examples\n", db.positives, db.negatives, db.hardNegatives);
    Trainer tr;
    std::string log;
    Model m = tr.train (db.train, log);
    std::printf ("%s", log.c_str());
    check (m.valid, "model trained");

    Flagger fl;
    auto rf = evaluate (db.eval, [&] (const EvalTrack& r) { return fl.looksLikeFeedback (r.x); }, nullptr, 1);
    std::printf ("     %s", describe ("Rule-based flagger", rf).c_str());
    for (float thr : { 0.5f, 0.7f, 0.9f })
    {
        auto rm = evaluate (db.eval, [&] (const EvalTrack& r) { return m.predict (r.x) >= thr; });
        char nm[64]; std::snprintf (nm, sizeof nm, "Model @%.1f", thr);
        std::printf ("     %s", describe (nm, rm).c_str());
    }
    std::vector<EvalTrack> fa;
    auto rm = evaluate (db.eval, [&] (const EvalTrack& r) { return m.predict (r.x) >= 0.7f; }, &fa);
    {
        auto& sv = sims.back();
        int near = 0, mid = 0, far = 0;
        for (auto& r : fa)
        {
            float gdb = -120;
            for (auto& g : sv.gain) if (g.first <= r.t) gdb = g.second; else break;
            double G = std::pow (10.0, gdb / 20.0) * sv.room.magAt (r.freq, 48000);
            (G >= 0.8 ? near : G >= 0.5 ? mid : far)++;
        }
        std::printf ("     model@0.7 'false alarms' by true loop gain: %d at >=0.8 (really near feedback), %d at 0.5-0.8, %d below 0.5\n", near, mid, far);
    }
    check (rm.onsets > 0 && rm.detected >= rm.onsets * 0.7, "model catches most unseen feedback events");

    // 4) save/load round trip
    m.save ("/tmp/test_model.sjm");
    Model m2; std::string err;
    check (m2.load ("/tmp/test_model.sjm", err) && std::fabs (m2.predict (db.train[0].x) - m.predict (db.train[0].x)) < 1e-5f, "model save/load round-trip");

    // 5) events file round trip
    saveEvents ("/tmp/test_events.csv", sims[0].events);
    auto ev2 = loadEvents ("/tmp/test_events.csv");
    check (ev2.size() == sims[0].events.size() && ev2[0].status == sims[0].events[0].status, "events.csv round-trip");
    {
        Event e3; e3.t = 1.5; e3.freqHz = 440.0f; e3.source = "click"; e3.status = "confirmed"; e3.gainDb = -3.0f; e3.group = 7; e3.note = "app_silent;mic_clipped";
        std::vector<Event> v { e3 };
        saveEvents ("/tmp/test_events3.csv", v);
        auto r = loadEvents ("/tmp/test_events3.csv");
        check (r.size() == 1 && r[0].group == 7 && r[0].hasFlag ("mic_clipped") && r[0].isHuman(), "v3.0 events keep group, flags and source");
        // a v2.0 file (5 columns) still loads
        { std::ofstream f ("/tmp/test_events_v2.csv"); f << "time_s,freq_hz,source,status,gain_db\n2.0,500.00,tap,confirmed,-4.00\r\n"; }
        auto o = loadEvents ("/tmp/test_events_v2.csv");
        check (o.size() == 1 && o[0].status == "confirmed" && o[0].group == -1 && o[0].note.empty(), "older events.csv files still load");
    }

    // v4.5: starting near the edge - slow steps from the first one, fast again only after a back-off
    {
        RunController g; g.s.startDb = 0; g.s.startNearEdge = true; g.s.listenSec = 0; g.s.stepDb = 0.5f; g.s.stepIntervalSec = 1.2;
        g.s.fastStepDb = 1.0f; g.s.fastIntervalSec = 0.5; g.s.backoffDb = 3.0f; g.s.holdSec = 2.0;
        g.start (0.0);
        double t = 0; for (; t < 6.0; t += 0.02) g.onFrame (t, false);
        check (! g.isFast() && g.getGainDb() > 1.9f && g.getGainDb() < 2.6f, "near the edge it creeps 0.5 dB per 1.2 s from the start");
        g.onFrame (t, true); const float atRing = g.getGainDb();
        for (double t2 = t + 0.02; t2 < t + 2.5; t2 += 0.02) g.onFrame (t2, false);
        check (atRing < 0.0f || std::fabs (atRing - (2.0f + 0.5f - 3.0f)) < 1.01f, "a ring backs off 3 dB");
    }

    // v4.4: an event timed at the start of a build-up, with the moment it became obvious
    {
        Event e; e.t = 10.0; e.freqHz = 1000.0f; e.source = "auto"; e.status = "confirmed"; e.note = "obvious=12.5";
        Event rj; rj.t = 30.0; rj.freqHz = 3000.0f; rj.source = "auto"; rj.status = "rejected";
        check (std::fabs (e.obviousT() - 12.5) < 1e-9, "obvious= flag is read");
        Labeler lb ({ e, rj });
        check (lb.label (11.5, 1000.0f, 3.0f) == Labeler::Positive, "the whole build-up is a positive example");
        check (lb.label (11.5, 1000.0f, -1.0f) == Labeler::Ignore, "...but not frames that are falling");
        EvalSession es; es.onsets = lb.onsets; es.rejected = lb.rejected; es.durationSec = 60;
        auto row = [] (double t, float f) { EvalTrack r; r.t = t; r.freq = f; r.trackId = (int) f; r.x.fill (0); return r; };
        for (int k = 0; k < 5; ++k) es.rows.push_back (row (11.0 + k * 0.02, 1000.0f));  // alert 1.5 s before obvious
        for (int k = 0; k < 5; ++k) es.rows.push_back (row (20.0 + k * 0.02, 1000.0f));  // same pitch 10 s later: repeat
        for (int k = 0; k < 5; ++k) es.rows.push_back (row (30.0 + k * 0.02, 3000.0f));  // at a rejected pitch: false
        auto rr = evaluate (std::vector<EvalSession> { es }, [] (const EvalTrack&) { return true; });
        check (rr.detected == 1 && rr.medianLeadObvSec > 1.4 && rr.medianLeadObvSec < 1.6, "warning measured against the obvious moment");
        check (rr.repeats == 1 && rr.falseAlarms == 1 && rr.falseAtRejected == 1, "repeats and rejected-pitch false alarms counted apart");
    }

    std::printf ("\n%s (%d failures)\n", fails ? "SOME TESTS FAILED" : "ALL TESTS PASSED", fails);
    return fails ? 1 : 0;
}
