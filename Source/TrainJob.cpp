#include "TrainJob.h"

using namespace sjam;

std::vector<SessionSummary> scanSessions (const juce::File& sessionsDir)
{
    std::vector<SessionSummary> out;
    auto dirs = sessionsDir.findChildFiles (juce::File::findDirectories, false);
    std::sort (dirs.begin(), dirs.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName() < b.getFileName(); });
    for (auto& d : dirs)
    {
        SessionSummary s;
        s.dir = d;
        auto wav = d.getChildFile ("audio.wav"), ev = d.getChildFile ("events.csv"), inf = d.getChildFile ("session.txt");
        if (! wav.existsAsFile() || ! ev.existsAsFile() || ! inf.existsAsFile())
        {
            s.note = "missing files";
            out.push_back (s);
            continue;
        }
        for (auto& e : loadEvents (ev.getFullPathName().toStdString()))
        {
            if (e.status == "confirmed") ++s.confirmed;
            else if (e.status == "rejected") ++s.rejected;
            else ++s.pending;
        }
        auto info = loadInfo (inf.getFullPathName().toStdString());
        s.durationSec = info.count ("duration_s") ? juce::String (info["duration_s"]).getDoubleValue() : 0.0;
        s.usable = true;
        if (s.pending > 0) s.note = juce::String (s.pending) + " events still to review";
        out.push_back (s);
    }
    return out;
}

// Analyse one session's audio and stream its frames into the dataset builder.
static bool analyseSession (const juce::File& dir, DatasetBuilder& db, bool asValidation,
                            std::function<bool()>& shouldStop, juce::String& error)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (dir.getChildFile ("audio.wav")));
    if (reader == nullptr) { error = "could not read audio.wav"; return false; }

    auto info = loadInfo (dir.getChildFile ("session.txt").getFullPathName().toStdString());
    const double listen = info.count ("listen_seconds") ? juce::String (info["listen_seconds"]).getDoubleValue() : 10.0;
    auto events = loadEvents (dir.getChildFile ("events.csv").getFullPathName().toStdString());

    Analyzer::Config c;
    c.sampleRate = reader->sampleRate;
    c.baselineEndSec = listen;
    Analyzer an (c);

    db.beginSession (events, asValidation, listen);
    const int chunk = 65536;
    juce::AudioBuffer<float> buf (1, chunk);
    for (juce::int64 pos = 0; pos < reader->lengthInSamples; pos += chunk)
    {
        if (shouldStop()) { error = "stopped"; return false; }
        const int n = (int) juce::jmin ((juce::int64) chunk, reader->lengthInSamples - pos);
        buf.clear();
        reader->read (&buf, 0, n, pos, true, false);
        an.push (buf.getReadPointer (0), n, [&] (const Frame& f) { db.addFrame (f); });
    }
    db.endSession();
    return true;
}

juce::File runTraining (const juce::File& sessionsDir, const juce::File& modelsDir,
                        std::function<void (const juce::String&)> log,
                        std::function<bool()> shouldStop)
{
    auto sessions = scanSessions (sessionsDir);
    std::vector<SessionSummary> usable;
    int totalConfirmed = 0, totalPending = 0;
    for (auto& s : sessions)
        if (s.usable) { usable.push_back (s); totalConfirmed += s.confirmed; totalPending += s.pending; }

    if (usable.empty()) { log ("No recorded sessions found in " + sessionsDir.getFullPathName() + "\n"); return {}; }
    if (totalConfirmed == 0) { log ("None of your sessions has a CONFIRMED feedback event yet. Review the events on the Run tab first.\n"); return {}; }
    if (totalPending > 0)
        log ("Note: " + juce::String (totalPending) + " events are still 'pending'. They are left out of training until you confirm or reject them.\n");

    // hold out the most recent sessions that contain feedback, as an unseen test
    std::vector<int> withFeedback;
    for (int i = 0; i < (int) usable.size(); ++i)
        if (usable[(size_t) i].confirmed > 0) withFeedback.push_back (i);
    std::vector<bool> isVal (usable.size(), false);
    const int nVal = withFeedback.size() >= 2 ? juce::jmax (1, (int) withFeedback.size() / 4) : 0;
    for (int k = 0; k < nVal; ++k) isVal[(size_t) withFeedback[withFeedback.size() - 1 - (size_t) k]] = true;

    log ("Sessions: " + juce::String ((int) usable.size()) + " (" + juce::String (totalConfirmed) + " confirmed feedback events). ");
    log (nVal > 0 ? "Testing on the newest " + juce::String (nVal) + " session(s) with feedback, which the model will not see while learning.\n\n"
                  : "Only one session has feedback, so there is no unseen test yet - record another session for an honest score.\n\n");

    DatasetBuilder first;
    for (size_t i = 0; i < usable.size(); ++i)
    {
        juce::String err;
        log ("  analysing " + usable[i].dir.getFileName() + (isVal[i] ? "  (test)" : "") + " ... ");
        if (! analyseSession (usable[i].dir, first, isVal[i], shouldStop, err)) { log ("skipped: " + err + "\n"); if (err == "stopped") return {}; continue; }
        log ("ok\n");
    }
    log ("\nExamples: " + juce::String (first.positives) + " feedback, " + juce::String (first.negatives) + " normal, "
         + juce::String (first.hardNegatives) + " from rejected events\n");

    Trainer tr;
    std::string tlog;
    Model m = tr.train (first.train, tlog);
    log (juce::String (tlog));
    if (! m.valid) return {};

    juce::String report;
    if (! first.eval.empty())
    {
        report << "\nUnseen test sessions:\n";
        Flagger fl;
        report << "  Scored on the events YOU marked (Space or a click on the RTA) - the fair comparison:\n";
        report << "    " << juce::String (describe ("Rule-based flagger", evaluate (first.eval, [&] (const EvalTrack& r) { return fl.looksLikeFeedback (r.x); }, nullptr, 1, true)));
        report << "    " << juce::String (describe ("Model at threshold 0.8", evaluate (first.eval, [&] (const EvalTrack& r) { return m.predict (r.x) >= 0.8f; }, nullptr, kAlertFrames, true)));
        report << "  Scored on all confirmed events (the rules logged some of these themselves):\n";
        for (float thr : { 0.5f, 0.7f, 0.8f, 0.9f })
        {
            char nm[64];
            std::snprintf (nm, sizeof nm, "Model at threshold %.1f", thr);
            report << "    " << juce::String (describe (nm, evaluate (first.eval, [&] (const EvalTrack& r) { return m.predict (r.x) >= thr; })));
        }
        // v4.4: the previous model on exactly the same test, so two models can be compared fairly
        {
            Model prev; std::string perr;
            auto prevFile = modelsDir.getChildFile ("latest.sjm");
            if (prevFile.existsAsFile() && prev.load (prevFile.getFullPathName().toStdString(), perr) && prev.valid)
            {
                report << "  The model you had before this one (latest.sjm), on the same test:\n";
                report << "    " << juce::String (describe ("Previous model at threshold 0.8", evaluate (first.eval, [&] (const EvalTrack& r) { return prev.predict (r.x) >= 0.8f; })));
            }
        }
        report << "  (A 'false alarm' is an alert at a pitch with no confirmed event within 10 s. Alerts on a pitch that rang within 10 s count as repeats, not false alarms.\n"
                  "   Some false alarms may still be real near-feedback you didn't mark. 'Obvious' = the moment the ring was clearly audible, when an event also has a build-up start.)\n";
        log (report);

        // final model: everything, including the test sessions
        log ("\nTraining the final model on all sessions...\n");
        DatasetBuilder all;
        all.train = first.train;
        all.positives = first.positives; all.negatives = first.negatives; all.hardNegatives = first.hardNegatives;
        for (size_t i = 0; i < usable.size(); ++i)
        {
            if (! isVal[i]) continue;
            juce::String err;
            if (! analyseSession (usable[i].dir, all, false, shouldStop, err) && err == "stopped") return {};
        }
        Model m2 = tr.train (all.train, tlog);
        if (m2.valid) m = m2;
    }

    m.threshold = 0.8f;
    modelsDir.createDirectory();
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S");
    auto file = modelsDir.getChildFile ("model_" + stamp + ".sjm");
    if (! m.save (file.getFullPathName().toStdString())) { log ("Could not save the model to " + file.getFullPathName() + "\n"); return {}; }
    m.save (modelsDir.getChildFile ("latest.sjm").getFullPathName().toStdString());

    juce::String sessionsList;
    for (size_t i = 0; i < usable.size(); ++i) sessionsList << "  " << usable[i].dir.getFileName() << (isVal[i] ? " (test)" : "") << "\n";
    modelsDir.getChildFile ("model_" + stamp + "_report.txt")
        .replaceWithText ("SJAM Feedback Lab model " + stamp + "\nTrained on:\n" + sessionsList + report);

    log ("\nSaved: " + file.getFullPathName() + "\n(also saved as latest.sjm). Load it on the Run tab to watch it in shadow mode.\n");
    return file;
}

// ---------------------------------------------------------------------------
// Export for Claude

static juce::String gainSummary (const juce::File& gainCsv)
{
    if (! gainCsv.existsAsFile()) return "no gain log (recorded before v2.0)";
    juce::StringArray lines;
    gainCsv.readLines (lines);
    double firstRamp = -1, maxGain = -200, lastT = 0;
    int fast = 0, slow = 0, nudges = 0;
    for (int i = 1; i < lines.size(); ++i)
    {
        juce::StringArray c;
        c.addTokens (lines[i], ",", "");
        if (c.size() < 5) continue;
        const double t = c[0].getDoubleValue(), g = c[1].getDoubleValue();
        lastT = t;
        if (c[3] == "ramp" || c[3] == "hold")
        {
            if (firstRamp < 0) firstRamp = t;
            maxGain = juce::jmax (maxGain, g);
            (c[4] == "fast" ? fast : slow)++;
        }
        if (c.size() > 7 && c[7] == "nudge") ++nudges;
    }
    if (firstRamp < 0) return "the ramp never started (run ended during Listen?)";
    return "ramp started at " + juce::String (firstRamp, 1) + " s, highest gain " + juce::String (maxGain, 1)
         + " dB, " + juce::String (fast + slow > 0 ? 100.0 * fast / (fast + slow) : 0.0, 0) + "% of ramp time in fast mode, "
         + juce::String (nudges) + " manual nudges, log ends at " + juce::String (lastT, 1) + " s";
}

bool exportForClaude (const juce::File& sessionsDir, const juce::File& modelsDir, const juce::File& zipOut,
                      bool includeAudio,
                      std::function<void (const juce::String&)> log,
                      std::function<bool()> shouldStop)
{
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S");
    auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("FeedbackLabExport_" + stamp);
    tmp.createDirectory();

    Model model;
    std::string merr;
    const bool haveModel = model.load (modelsDir.getChildFile ("latest.sjm").getFullPathName().toStdString(), merr);

    auto sessions = scanSessions (sessionsDir);
    juce::ZipFile::Builder zip;
    juce::String summary;
    summary << "SJAM Feedback Lab v4.0 export, " << juce::Time::getCurrentTime().toString (true, true) << "\n"
            << "Sessions: " << (int) sessions.size() << "   Latest model: " << (haveModel ? "yes (latest.sjm)" : "none") << "\n"
            << "Features (in event_features.csv):";
    for (int i = 0; i < kNumFeatures; ++i) summary << " " << featureName (i);
    summary << "\n\n";

    int nSessions = 0;
    for (auto& s : sessions)
    {
        if (shouldStop()) { tmp.deleteRecursively(); return false; }
        const auto name = s.dir.getFileName();
        log ("  " + name + " ... ");
        summary << "=== " << name << " ===\n";
        if (! s.usable) { summary << "  (skipped: " << s.note << ")\n\n"; log ("skipped\n"); continue; }

        auto info = loadInfo (s.dir.getChildFile ("session.txt").getFullPathName().toStdString());
        for (const char* k : { "venue", "mic", "device", "mic_channel", "duration_s", "end_reason", "start_gain_db", "max_gain_db",
                               "fast_step_db", "fast_step_interval_s", "step_db", "step_interval_s", "backoff_db", "ceiling_db",
                               "notch_captured", "dropped_samples", "notes" })
            if (info.count (k) && ! info[k].empty()) summary << "  " << k << ": " << juce::String (info[k]) << "\n";
        summary << "  gain: " << gainSummary (s.dir.getChildFile ("gain.csv")) << "\n";

        auto events = loadEvents (s.dir.getChildFile ("events.csv").getFullPathName().toStdString());
        std::map<std::string, int> bySource, byStatus;
        for (auto& e : events) { bySource[e.source]++; byStatus[e.status]++; }
        summary << "  events: " << (int) events.size();
        for (auto& [k, v] : bySource) summary << "  " << juce::String (k) << "=" << v;
        summary << "  |";
        for (auto& [k, v] : byStatus) summary << "  " << juce::String (k) << "=" << v;
        summary << "\n";
        for (size_t i = 0; i < events.size(); ++i)
            summary << "    #" << (int) i << "  " << juce::String (events[i].t, 2) << " s  " << juce::String (events[i].freqHz, 0) << " Hz  "
                    << juce::String (events[i].source) << "  " << juce::String (events[i].status) << "  gain " << juce::String (events[i].gainDb, 1) << " dB"
                    << (events[i].group >= 0 ? "  moment " + juce::String (events[i].group) : juce::String())
                    << (events[i].note.empty() ? juce::String() : "  [" + juce::String (events[i].note) + "]") << "\n";
        summary << "\n";

        // per-event feature table, recomputed from the audio
        auto sesTmp = tmp.getChildFile (name);
        sesTmp.createDirectory();
        auto featFile = sesTmp.getChildFile ("event_features.csv");
        {
            juce::FileOutputStream out (featFile);
            juce::String header = "event,event_time_s,event_freq_hz,source,status,rel_time_s,track_freq_hz";
            for (int i = 0; i < kNumFeatures; ++i) header << "," << featureName (i);
            header << ",model_prob\n";
            out.writeText (header, false, false, nullptr);

            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (s.dir.getChildFile ("audio.wav")));
            if (reader != nullptr && ! events.empty())
            {
                const double listen = info.count ("listen_seconds") ? juce::String (info["listen_seconds"]).getDoubleValue() : 10.0;
                Analyzer::Config c;
                c.sampleRate = reader->sampleRate;
                c.baselineEndSec = listen;
                Analyzer an (c);
                const int chunk = 65536;
                juce::AudioBuffer<float> buf (1, chunk);
                for (juce::int64 pos = 0; pos < reader->lengthInSamples; pos += chunk)
                {
                    if (shouldStop()) { tmp.deleteRecursively(); return false; }
                    const int n = (int) juce::jmin ((juce::int64) chunk, reader->lengthInSamples - pos);
                    buf.clear();
                    reader->read (&buf, 0, n, pos, true, false);
                    an.push (buf.getReadPointer (0), n, [&] (const Frame& fr) {
                        for (size_t ei = 0; ei < events.size(); ++ei)
                        {
                            const auto& e = events[ei];
                            const double rel = fr.timeSec - e.t;
                            if (rel < -2.0 || rel > 1.0) continue;
                            const TrackFeatures* best = nullptr;
                            float bestC = Labeler::kMatchCents;
                            for (auto& tf : fr.tracks)
                            {
                                const float cts = centsBetween (tf.freqHz, e.freqHz);
                                if (cts < bestC) { bestC = cts; best = &tf; }
                            }
                            if (best == nullptr) continue;
                            juce::String row;
                            row << (int) ei << "," << juce::String (e.t, 3) << "," << juce::String (e.freqHz, 1) << ","
                                << juce::String (e.source) << "," << juce::String (e.status) << "," << juce::String (rel, 3) << ","
                                << juce::String (best->freqHz, 1);
                            for (int k = 0; k < kNumFeatures; ++k) row << "," << juce::String (best->f[(size_t) k], 2);
                            row << "," << (haveModel ? juce::String (model.predict (best->f), 3) : juce::String());
                            row << "\n";
                            out.writeText (row, false, false, nullptr);
                        }
                    });
                }
            }
        }

        zip.addFile (featFile, 9, name + "/event_features.csv");
        for (const char* f : { "session.txt", "events.csv", "model_alerts.csv", "gain.csv" })
            if (s.dir.getChildFile (f).existsAsFile()) zip.addFile (s.dir.getChildFile (f), 9, name + "/" + f);
        if (includeAudio && s.dir.getChildFile ("audio.wav").existsAsFile())
            zip.addFile (s.dir.getChildFile ("audio.wav"), 3, name + "/audio.wav");
        ++nSessions;
        log ("ok\n");
    }

    // training reports + the latest model
    auto reports = modelsDir.findChildFiles (juce::File::findFiles, false, "*_report.txt");
    std::sort (reports.begin(), reports.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName() < b.getFileName(); });
    for (auto& r : reports) zip.addFile (r, 9, "models/" + r.getFileName());
    if (! reports.isEmpty())
        summary << "=== Latest training report (" << reports.getLast().getFileName() << ") ===\n" << reports.getLast().loadFileAsString() << "\n";
    if (modelsDir.getChildFile ("latest.sjm").existsAsFile()) zip.addFile (modelsDir.getChildFile ("latest.sjm"), 9, "models/latest.sjm");

    auto summaryFile = tmp.getChildFile ("summary.txt");
    summaryFile.replaceWithText (summary);
    zip.addFile (summaryFile, 9, "summary.txt");

    auto readme = tmp.getChildFile ("README.txt");
    readme.replaceWithText (
        "SJAM Feedback Lab export\n\n"
        "summary.txt                 every session's settings, gain behaviour and events, plus the latest training report\n"
        "<session>/session.txt       settings and notes for the run\n"
        "<session>/events.csv        time_s, freq_hz, source (auto/tap/howl), status (pending/confirmed/rejected), gain_db\n"
        "<session>/gain.csv          the gain ramp ~10x a second: target and actual gain, state, fast/slow, mic and output peaks\n"
        "<session>/model_alerts.csv  what the model flagged in shadow mode\n"
        "<session>/event_features.csv  the 11 measurements of the peak nearest each event, every ~21 ms from 2 s before to 1 s after,\n"
        "                            recomputed from the audio, with the latest model's probability\n"
        "<session>/audio.wav         the mic recording (only if 'Include audio' was ticked)\n"
        "models/                     training reports and latest.sjm\n");
    zip.addFile (readme, 9, "README.txt");

    zipOut.deleteFile();
    bool ok = false;
    {
        juce::FileOutputStream out (zipOut);
        ok = out.openedOk() && zip.writeToStream (out, nullptr);
    }
    tmp.deleteRecursively();
    if (! ok) { log ("Could not write " + zipOut.getFullPathName() + "\n"); zipOut.deleteFile(); return false; }
    log ("\nExported " + juce::String (nSessions) + " sessions to " + zipOut.getFullPathName() + " ("
         + juce::File::descriptionOfSizeInBytes (zipOut.getSize()) + ").\nAttach that file in the Claude chat.\n");
    return true;
}
