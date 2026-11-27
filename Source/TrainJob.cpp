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
        report << "  " << juce::String (describe ("Rule-based flagger", evaluate (first.eval, [&] (const EvalTrack& r) { return fl.looksLikeFeedback (r.x); }, nullptr, 1)));
        for (float thr : { 0.5f, 0.7f, 0.8f, 0.9f })
        {
            char nm[64];
            std::snprintf (nm, sizeof nm, "Model at threshold %.1f", thr);
            report << "  " << juce::String (describe (nm, evaluate (first.eval, [&] (const EvalTrack& r) { return m.predict (r.x) >= thr; })));
        }
        report << "  (A 'false alarm' is an alert with no confirmed event at that pitch nearby. Some may be real near-feedback you didn't mark.)\n";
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
