#include "Engine.h"

using namespace sjam;

static juce::String fmt (double v, int dp) { return juce::String (v, dp); }

Engine::Engine() : juce::Thread ("Feedback Lab analysis")
{
    sessionsFolder().createDirectory();
    modelsFolder().createDirectory();
    startThread();
}

Engine::~Engine()
{
    deviceManager.removeAudioCallback (this);
    stopRequested.store (true);
    stopThread (3000);
    unloadPlugin();
}

juce::File Engine::labFolder()
{
    return juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("SJAM Feedback Lab");
}

// ---------------------------------------------------------------------------
// Audio thread
void Engine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    const double sr = device->getCurrentSampleRate();
    const int bs = juce::jmax (device->getCurrentBufferSizeSamples(), 4096);
    monoIn.assign ((size_t) bs * 2, 0.0f);
    monoOut.assign ((size_t) bs * 2, 0.0f);
    monoPlug.assign ((size_t) bs * 2, 0.0f);
    sampleRate.store (sr);
    safety.prepare (sr);

    {
        const juce::SpinLock::ScopedLockType pl (pluginLock);
        pluginRate = sr;
        pluginBlock = juce::jmax (64, device->getCurrentBufferSizeSamples());
        pluginBuf.setSize (juce::jmax (2, pluginBuf.getNumChannels()), pluginBlock, false, true, false);
        if (plugin != nullptr)
        {
            plugin->releaseResources();
            plugin->prepareToPlay (pluginRate, pluginBlock);
        }
    }
    if (running.load()) stopRequested.store (true); // the device changed under a run: stop safely
}

void Engine::audioDeviceStopped()
{
    if (running.load()) stopRequested.store (true);
}

void Engine::audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                               int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    auto clearOut = [&] {
        for (int ch = 0; ch < numOut; ++ch)
            if (out[ch] != nullptr) juce::FloatVectorOperations::clear (out[ch], numSamples);
    };

    if (numSamples > (int) monoIn.size()) { clearOut(); return; }

    const int mi = micChannel.load();
    const float* src = (mi >= 0 && mi < numIn) ? in[mi] : nullptr;
    float* x = monoIn.data();
    if (src != nullptr) juce::FloatVectorOperations::copy (x, src, numSamples);
    else juce::FloatVectorOperations::clear (x, numSamples);

    auto range = juce::FloatVectorOperations::findMinAndMax (x, numSamples);
    const float pk = juce::jmax (std::abs (range.getStart()), std::abs (range.getEnd()));
    const float pkDb = juce::Decibels::gainToDecibels (pk, -120.0f);
    inPeak.store (pkDb);
    if (pkDb > inPeakHold.load()) inPeakHold.store (pkDb);

    // hand the mic signal to the analysis thread
    if (fifo.getFreeSpace() >= numSamples)
    {
        int s1, n1, s2, n2;
        fifo.prepareToWrite (numSamples, s1, n1, s2, n2);
        if (n1 > 0) std::copy (x, x + n1, fifoBuf.begin() + s1);
        if (n2 > 0) std::copy (x + n1, x + n1 + n2, fifoBuf.begin() + s2);
        fifo.finishedWrite (n1 + n2);
    }
    else
    {
        droppedSamples.fetch_add (numSamples);
    }

    // v4.0: the hosted Freq'd Out always hears the mic (so its display is live). Its output only
    // goes to the PA in Freq'd Out mode; if it isn't there in that mode, nothing goes out.
    const float* loopIn = x;
    if (numSamples <= (int) monoPlug.size())
    {
        processPlugin (x, monoPlug.data(), numSamples);
        if (fdModeActive.load()) loopIn = monoPlug.data();
    }
    else if (fdModeActive.load())
    {
        clearOut();
        return;
    }

    // the loop back to the PA (muted unless a run is in its ramp stage)
    safety.process (loopIn, monoOut.data(), numSamples);

    const int oc = outChannel.load();
    for (int ch = 0; ch < numOut; ++ch)
    {
        if (out[ch] == nullptr) continue;
        if (oc < 0 || ch == oc) juce::FloatVectorOperations::copy (out[ch], monoOut.data(), numSamples);
        else juce::FloatVectorOperations::clear (out[ch], numSamples);
    }
}

// v4.0: run the mic through the hosted plugin. loopOut gets the plugin's mono output, or
// silence if the plugin is missing or busy being loaded.
void Engine::processPlugin (const float* mic, float* loopOut, int numSamples)
{
    const juce::SpinLock::ScopedTryLockType pl (pluginLock);
    if (! pl.isLocked() || plugin == nullptr || pluginBuf.getNumChannels() < 1)
    {
        juce::FloatVectorOperations::clear (loopOut, numSamples);
        return;
    }

    const int nch = pluginBuf.getNumChannels();
    for (int done = 0; done < numSamples;)
    {
        const int n = juce::jmin (pluginBlock, numSamples - done, pluginBuf.getNumSamples());
        juce::AudioBuffer<float> view (pluginBuf.getArrayOfWritePointers(), nch, n);
        view.clear();
        // the mic on both sides, so the plugin's (L + R) / 2 is exactly the mic
        for (int ch = 0; ch < juce::jmin (2, nch); ++ch)
            juce::FloatVectorOperations::copy (view.getWritePointer (ch), mic + done, n);
        pluginMidi.clear();
        plugin->processBlock (view, pluginMidi);

        const float* l = view.getReadPointer (0);
        const float* r = nch > 1 ? view.getReadPointer (1) : l;
        for (int i = 0; i < n; ++i)
            loopOut[done + i] = 0.5f * (l[i] + r[i]);
        done += n;
    }
}

juce::File Engine::findFreqdOut()
{
    juce::Array<juce::File> found;
    for (auto dir : { juce::File ("/Library/Audio/Plug-Ins/VST3"),
                      juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Library/Audio/Plug-Ins/VST3") })
        if (dir.isDirectory())
            found.addArray (dir.findChildFiles (juce::File::findFilesAndDirectories, false, "Freqd Out Multi*.vst3"));

    juce::File best;
    for (auto& f : found)
        if (best == juce::File() || f.getLastModificationTime() > best.getLastModificationTime())
            best = f;
    return best;
}

bool Engine::loadPlugin (const juce::File& vst3, juce::String& error)
{
    if (running.load()) { error = "Stop the run before loading a plugin."; return false; }
    if (! vst3.exists()) { error = "Plugin not found: " + vst3.getFullPathName(); return false; }

    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> types;
    format.findAllTypesForFile (types, vst3.getFullPathName());
    if (types.isEmpty()) { error = "That file isn't a VST3 plugin this Mac can open: " + vst3.getFileName(); return false; }

    double sr = 48000.0;
    int bs = 512;
    if (auto* dev = deviceManager.getCurrentAudioDevice())
    {
        sr = dev->getCurrentSampleRate();
        bs = juce::jmax (64, dev->getCurrentBufferSizeSamples());
    }

    juce::AudioPluginFormatManager fm;
    fm.addFormat (new juce::VST3PluginFormat());
    juce::String err;
    auto inst = fm.createPluginInstance (*types[0], sr, bs, err);
    if (inst == nullptr) { error = "Could not open " + vst3.getFileName() + ": " + err; return false; }

    juce::AudioProcessor::BusesLayout stereo;
    stereo.inputBuses.add (juce::AudioChannelSet::stereo());
    stereo.outputBuses.add (juce::AudioChannelSet::stereo());
    if (! inst->setBusesLayout (stereo))
        inst->enableAllBuses();
    inst->prepareToPlay (sr, bs);

    const int chans = juce::jmax (2, inst->getTotalNumInputChannels(), inst->getTotalNumOutputChannels());

    std::unique_ptr<juce::AudioPluginInstance> old;
    {
        const juce::SpinLock::ScopedLockType pl (pluginLock);
        pluginBuf.setSize (chans, bs, false, true, false);
        pluginBlock = bs;
        pluginRate = sr;
        old = std::move (plugin);
        plugin = std::move (inst);
    }
    if (old != nullptr) old->releaseResources();   // destroyed here, outside the lock

    pluginName = plugin->getName();
    pluginFile = vst3;
    message ("Loaded " + pluginName);
    return true;
}

void Engine::unloadPlugin()
{
    std::unique_ptr<juce::AudioPluginInstance> old;
    {
        const juce::SpinLock::ScopedLockType pl (pluginLock);
        old = std::move (plugin);
    }
    if (old != nullptr) old->releaseResources();
    pluginName.clear();
}

// ---------------------------------------------------------------------------
// Requests from the UI
void Engine::startRun (const RunSettings& s)
{
    if (running.load()) return;
    {
        std::lock_guard<std::mutex> g (lock);
        pendingSettings = s;
    }
    safety.panic.store (false);
    startRequested.store (true);
}

void Engine::stopRun()
{
    stopRequested.store (true);
}

void Engine::panicNow()
{
    safety.panic.store (true);   // the audio thread mutes on its very next block
    safety.outputOn.store (false);
    stopRequested.store (true);
    message ("PANIC: output muted and run stopped.");
}

void Engine::tap()
{
    if (running.load()) tapRequests.fetch_add (1);
}

void Engine::message (const juce::String& m)
{
    std::lock_guard<std::mutex> g (lock);
    lastMessage = m;
}

Engine::Snapshot Engine::getSnapshot()
{
    std::lock_guard<std::mutex> g (lock);
    Snapshot s = snap;
    s.lastMessage = lastMessage;
    s.inPeakDb = inPeak.load();
    s.outPeakDb = safety.outPeakDb.load();
    s.gainDb = safety.currentDbOut.load();
    s.running = running.load();
    s.modelLoaded = modelLoaded.load();
    return s;
}

std::vector<Event> Engine::getEvents()
{
    std::lock_guard<std::mutex> g (lock);
    return events;
}

juce::File Engine::getSessionDir()
{
    std::lock_guard<std::mutex> g (lock);
    return sessionDir;
}

void Engine::setEventStatus (int index, const juce::String& status)
{
    std::lock_guard<std::mutex> g (lock);
    if (index < 0 || index >= (int) events.size()) return;
    const int grp = events[(size_t) index].group;
    for (size_t i = 0; i < events.size(); ++i)
        if ((int) i == index || (grp >= 0 && events[i].group == grp))
            events[i].status = status.toStdString();
    saveEventsLocked();
    eventsVersion.fetch_add (1);
}

bool Engine::openSessionForReview (const juce::File& dir, juce::String& error)
{
    if (running.load()) { error = "Stop the run before opening another session."; return false; }
    auto f = dir.getChildFile ("events.csv");
    if (! f.existsAsFile()) { error = "That folder has no events.csv - pick a session folder."; return false; }
    std::lock_guard<std::mutex> g (lock);
    events = loadEvents (f.getFullPathName().toStdString());
    sessionDir = dir;
    eventsVersion.fetch_add (1);
    lastMessage = "Reviewing " + dir.getFileName() + " (" + juce::String ((int) events.size()) + " events)";
    return true;
}

void Engine::saveEventsLocked()
{
    if (sessionDir.isDirectory())
        saveEvents (sessionDir.getChildFile ("events.csv").getFullPathName().toStdString(), events);
}

void Engine::addEvent (const Event& e)
{
    std::lock_guard<std::mutex> g (lock);
    events.push_back (e);
    saveEventsLocked();
    eventsVersion.fetch_add (1);
}

bool Engine::loadModel (const juce::File& f, juce::String& error)
{
    std::string err;
    Model m;
    if (! m.load (f.getFullPathName().toStdString(), err)) { error = err; modelLoaded.store (false); return false; }
    {
        std::lock_guard<std::mutex> g (modelLock);
        model = m;
    }
    modelLoaded.store (true);
    return true;
}

// ---------------------------------------------------------------------------
// Analysis thread
void Engine::run()
{
    std::vector<float> block (4096);
    double analyzerRate = 0;

    while (! threadShouldExit())
    {
        const double sr = sampleRate.load();
        if (! sessionActive && (analyzer == nullptr || analyzerRate != sr))
        {
            Analyzer::Config c;
            c.sampleRate = sr;
            analyzer = std::make_unique<Analyzer> (c);
            analyzerRate = sr;
        }

        if (startRequested.exchange (false) && ! sessionActive)
        {
            beginSessionOnAnalysisThread();
            analyzerRate = sr;
        }
        if (stopRequested.exchange (false) && sessionActive)
            endSessionOnAnalysisThread (safety.panic.load() ? "Panic button" : "Stopped by you");

        const int avail = fifo.getNumReady();
        if (avail <= 0) { wait (3); continue; }

        int s1, n1, s2, n2;
        const int want = juce::jmin (avail, (int) block.size());
        fifo.prepareToRead (want, s1, n1, s2, n2);
        if (n1 > 0) std::copy (fifoBuf.begin() + s1, fifoBuf.begin() + s1 + n1, block.begin());
        if (n2 > 0) std::copy (fifoBuf.begin() + s2, fifoBuf.begin() + s2 + n2, block.begin() + n1);
        fifo.finishedRead (n1 + n2);
        const int n = n1 + n2;

        if (sessionActive && writer != nullptr)
        {
            const float* chans[1] = { block.data() };
            writer->writeFromFloatArrays (chans, 1, n);
            sessionSamples.fetch_add (n);
        }

        analyzer->push (block.data(), n, [this] (const Frame& fr) { handleFrame (fr); });

        if (sessionActive && controller.getState() == RunController::State::Done)
            endSessionOnAnalysisThread (controller.getEndReason().empty() ? "Finished" : juce::String (controller.getEndReason()));
    }

    if (sessionActive) endSessionOnAnalysisThread ("App closed");
}

void Engine::beginSessionOnAnalysisThread()
{
    {
        std::lock_guard<std::mutex> g (lock);
        settings = pendingSettings;
    }
    const double sr = sampleRate.load();
    const bool fd = settings.freqdOutMode;
    if (fd)
    {
        if (plugin == nullptr)
        {
            message ("Freq'd Out mode is on but no plugin is loaded - load it on the Freq'd Out tab.");
            running.store (false);
            return;
        }
        settings.notchCaptured = false;     // Freq'd Out does the notching
    }
    const double listenForAnalysis = fd ? kFreqdOutListenSec : settings.listenSec;

    sessionStartMs = juce::Time::currentTimeMillis();
    auto dir = sessionsFolder().getChildFile (juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S") + (fd ? "_LabFreqdOut" : ""));
    if (! dir.createDirectory())
    {
        message ("Could not create the session folder: " + dir.getFullPathName());
        running.store (false);
        return;
    }

    auto stream = std::make_unique<juce::FileOutputStream> (dir.getChildFile ("audio.wav"));
    if (! stream->openedOk())
    {
        message ("Could not create audio.wav in " + dir.getFullPathName());
        running.store (false);
        return;
    }
    juce::WavAudioFormat wav;
    juce::AudioFormatWriter* w = wav.createWriterFor (stream.get(), sr, 1u, 24, juce::StringPairArray(), 0);
    if (w == nullptr)
    {
        message ("Could not start the WAV recording.");
        running.store (false);
        return;
    }
    stream.release(); // the writer owns it now
    writer.reset (w);

    alertsStream = std::make_unique<juce::FileOutputStream> (dir.getChildFile ("model_alerts.csv"));
    if (alertsStream->openedOk()) alertsStream->writeText ("time_s,freq_hz,prob,app_gain_db\n", false, false, nullptr);
    gainStream = std::make_unique<juce::FileOutputStream> (dir.getChildFile ("gain.csv"));
    if (gainStream->openedOk()) gainStream->writeText ("time_s,target_gain_db,actual_gain_db,state,ramp,mic_peak_dbfs,out_peak_dbfs,note\n", false, false, nullptr);
    gainLogCounter = 0;
    nudgeRequests.store (0);
    nextGroup = 0; currentGroup = -1;
    lastEventT = lastClipT = lastSilentEventT = lastWarnT = -1e9;
    silentEventsRecent = 0;
    outHist.clear();
    warningText.clear();
    warningUntil = -1;
    {
        std::lock_guard<std::mutex> g (lock);
        pendingClicks.clear();
    }

    Analyzer::Config c;
    c.sampleRate = sr;
    c.baselineEndSec = listenForAnalysis;
    analyzer = std::make_unique<Analyzer> (c);
    flagger.reset();
    gate = AlertGate();
    lastAlertT = -1e9;

    controller.s.listenSec = settings.listenSec;
    controller.s.startDb = settings.startDb;
    controller.s.maxDb = settings.maxDb;
    controller.s.stepDb = settings.stepDb;
    controller.s.stepIntervalSec = settings.stepIntervalSec;
    controller.s.fastStepDb = settings.fastStepDb;
    controller.s.fastIntervalSec = settings.fastIntervalSec;
    controller.s.backoffDb = settings.backoffDb;
    controller.s.holdSec = settings.holdSec;
    controller.s.maxRunSec = settings.listenSec + settings.maxRunMinutes * 60.0;
    controller.s.fixedGain = fd;
    controller.s.startNearEdge = ! fd;   // v4.5: the desk channel is already near feedback - creep from the start
    if (fd)
    {
        // the loop opens straight away: Freq'd Out does its own Listen with the PA live
        controller.s.listenSec = 0.0;
        controller.s.startDb = settings.loopGainDb;
        controller.s.maxDb = settings.loopGainDb + 12.0f;
        controller.s.maxRunSec = settings.maxRunMinutes * 60.0;
    }
    controller.start (0.0);
    fdModeActive.store (fd);

    safety.notchRequested.store (0);
    safety.clearNotches.store (true);
    safety.ceilingDb.store (settings.ceilingDb);
    safety.backoffDb.store (6.0f);   // v4.5: the howl guard's own fixed back-off (a real howl needs more than a ring does)
    safety.targetDb.store (settings.startDb);
    safety.outputOn.store (false);   // muted during Listen
    lastHowlCount = safety.howlCount.load();
    notchCount = 0;
    tapsHandled = tapRequests.load();
    sessionSamples.store (0);
    droppedSamples.store (0);

    {
        std::lock_guard<std::mutex> g (lock);
        events.clear();
        sessionDir = dir;
        eventsVersion.fetch_add (1);
        saveEventsLocked();
        lastMessage = "Recording to " + dir.getFullPathName();
    }

    SessionInfo info;
    info["app"] = "SJAM Feedback Lab";
    info["app_version"] = "4.5";
    info["feature_version"] = std::to_string (kFeatureVersion);
    info["sample_rate"] = fmt (sr, 0).toStdString();
    info["listen_seconds"] = fmt (listenForAnalysis, 1).toStdString();
    info["mode"] = fd ? "Freq'd Out" : "Lab ramp";
    info["started"] = juce::Time::getCurrentTime().toString (true, true).toStdString();
    info["end_reason"] = "running (or the app closed unexpectedly)";
    saveInfo (dir.getChildFile ("session.txt").getFullPathName().toStdString(), info);

    sessionActive = true;
    running.store (true);
}

void Engine::endSessionOnAnalysisThread (const juce::String& reason)
{
    controller.stop (reason.toStdString());
    safety.outputOn.store (false);
    safety.targetDb.store (-120.0f);

    writer.reset();         // flushes and closes audio.wav
    alertsStream.reset();
    gainStream.reset();
    const bool fd = fdModeActive.exchange (false);

    const double sr = sampleRate.load();
    juce::File dir;
    int nEvents = 0;
    {
        std::lock_guard<std::mutex> g (lock);
        saveEventsLocked();
        dir = sessionDir;
        nEvents = (int) events.size();
    }

    // v4.0: pull in what Freq'd Out recorded during this run (its notches, lined up to this recording)
    int merged = 0;
    juce::String mergeNote;
    if (fd && dir.isDirectory())
    {
        merged = mergeFreqdOutRuns (dir, sessionStartMs, juce::Time::currentTimeMillis(), mergeNote);
        std::lock_guard<std::mutex> g (lock);
        nEvents = (int) events.size();
    }

    SessionInfo info;
    info["app"] = "SJAM Feedback Lab";
    info["app_version"] = "4.5";
    info["feature_version"] = std::to_string (kFeatureVersion);
    info["sample_rate"] = fmt (sr, 0).toStdString();
    info["listen_seconds"] = fmt (fd ? kFreqdOutListenSec : settings.listenSec, 1).toStdString();
    info["mode"] = fd ? "Freq'd Out" : "Lab ramp";
    if (fd)
    {
        info["plugin"] = pluginName.toStdString();
        info["loop_gain_db"] = fmt (settings.loopGainDb, 1).toStdString();
        info["freqdout_events_added"] = std::to_string (merged);
        if (mergeNote.isNotEmpty()) info["freqdout_merge"] = mergeNote.toStdString();
    }
    info["pace"] = settings.paceName.toStdString();
    info["start_gain_db"] = fmt (settings.startDb, 1).toStdString();
    info["max_gain_db"] = fmt (settings.maxDb, 1).toStdString();
    info["step_db"] = fmt (settings.stepDb, 2).toStdString();
    info["step_interval_s"] = fmt (settings.stepIntervalSec, 2).toStdString();
    info["fast_step_db"] = fmt (settings.fastStepDb, 2).toStdString();
    info["fast_step_interval_s"] = fmt (settings.fastIntervalSec, 2).toStdString();
    info["backoff_db"] = fmt (settings.backoffDb, 1).toStdString();
    info["ceiling_db"] = fmt (settings.ceilingDb, 1).toStdString();
    info["notch_captured"] = settings.notchCaptured ? "yes" : "no";
    info["device"] = settings.deviceName.toStdString();
    info["mic_channel"] = settings.micName.toStdString();
    info["venue"] = settings.venue.toStdString();
    info["mic"] = settings.mic.toStdString();
    info["notes"] = settings.notes.replaceCharacters ("\r\n", "  ").toStdString();
    info["duration_s"] = fmt (sessionSamples.load() / sr, 1).toStdString();
    info["dropped_samples"] = std::to_string (droppedSamples.load());
    info["events"] = std::to_string (nEvents);
    info["end_reason"] = reason.toStdString();
    if (dir.isDirectory())
        saveInfo (dir.getChildFile ("session.txt").getFullPathName().toStdString(), info);

    sessionActive = false;
    running.store (false);

    Analyzer::Config c;
    c.sampleRate = sr;
    analyzer = std::make_unique<Analyzer> (c);

    message ("Run ended (" + reason + "). " + juce::String (nEvents) + " events saved - review them below."
             + (mergeNote.isNotEmpty() ? "  " + mergeNote : juce::String()));
}

// v4.0: Freq'd Out writes its own session for each of its runs. Find the ones made during this Lab
// run, line them up with this recording sample-for-sample (the plugin recorded the same mic), add
// their notch events here, and move their folders out of Sessions so training doesn't count them twice.
int Engine::mergeFreqdOutRuns (const juce::File& labDir, juce::int64 startMs, juce::int64 endMs, juce::String& note)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> lab (fm.createReaderFor (labDir.getChildFile ("audio.wav")));
    if (lab == nullptr) { note = "Could not read this run's audio, so Freq'd Out's events were not added."; return 0; }

    const double sr = lab->sampleRate;
    const juce::int64 labLen = lab->lengthInSamples;
    constexpr int W = 4096;

    std::vector<Event> added;
    int runs = 0, approx = 0, stillRunning = 0;

    for (auto& d : sessionsFolder().findChildFiles (juce::File::findDirectories, false, "*_FreqdOut*"))
    {
        if (d == labDir || d.getFileName().contains ("_LabFreqdOut")) continue;
        const auto created = d.getCreationTime().toMilliseconds();
        if (created < startMs - 2000 || created > endMs + 2000) continue;

        auto info = loadInfo (d.getChildFile ("session.txt").getFullPathName().toStdString());
        if (info["end_reason"].rfind ("running", 0) == 0) { ++stillRunning; continue; }

        std::unique_ptr<juce::AudioFormatReader> pr (fm.createReaderFor (d.getChildFile ("audio.wav")));
        if (pr == nullptr || pr->lengthInSamples < W) continue;

        // where the plugin's recording should start in ours, from the folder's creation time
        const double guess = (double) (created - startMs) / 1000.0 * sr;
        double offsetSamples = guess;
        bool aligned = false;

        // reference: the loudest W-sample window in the plugin's first 10 s
        juce::AudioBuffer<float> pb (1, W);
        juce::int64 refPos = 0;
        float refEnergy = -1.0f;
        for (juce::int64 pos = 0; pos + W <= juce::jmin<juce::int64> (pr->lengthInSamples, (juce::int64) (10.0 * sr)); pos += W)
        {
            pr->read (&pb, 0, W, pos, true, false);
            const float e = pb.getRMSLevel (0, 0, W);
            if (e > refEnergy) { refEnergy = e; refPos = pos; }
        }
        pr->read (&pb, 0, W, refPos, true, false);
        const float* p = pb.getReadPointer (0);

        if (refEnergy > 1.0e-5f)
        {
            const juce::int64 span = (juce::int64) (3.0 * sr);
            const juce::int64 from = juce::jmax<juce::int64> (0, (juce::int64) guess + refPos - span);
            const juce::int64 to = juce::jmin<juce::int64> (labLen - W, (juce::int64) guess + refPos + span);
            if (to > from)
            {
                const int len = (int) (to - from) + W;
                juce::AudioBuffer<float> lb (1, len);
                lab->read (&lb, 0, len, from, true, false);
                const float* l = lb.getReadPointer (0);
                double best = 1e30;
                int bestK = -1;
                for (int k = 0; k + W <= len; ++k)
                {
                    double err = 0;
                    for (int i = 0; i < W && err < best; ++i) err += std::abs (l[k + i] - p[i]);
                    if (err < best) { best = err; bestK = k; }
                }
                if (bestK >= 0 && best / W < 1.0e-4)
                {
                    offsetSamples = (double) (from + bestK - refPos);
                    aligned = true;
                }
            }
        }
        if (! aligned) ++approx;

        for (auto e : loadEvents (d.getChildFile ("events.csv").getFullPathName().toStdString()))
        {
            e.t += offsetSamples / sr;
            e.status = "pending";
            e.group = -1;
            if (! aligned) e.note += e.note.empty() ? "time_approx" : ";time_approx";
            added.push_back (e);
        }
        ++runs;

        mergedFolder().createDirectory();
        auto dest = mergedFolder().getChildFile (d.getFileName());
        if (! dest.exists()) d.moveFileTo (dest);
    }

    if (! added.empty())
    {
        std::lock_guard<std::mutex> g (lock);
        int maxGroup = -1;
        for (auto& e : events) maxGroup = juce::jmax (maxGroup, e.group);
        for (auto& e : added)
        {
            // same moment as something you marked (within half a second): share its group, so Y/N covers both
            for (auto& x : events)
                if (x.group >= 0 && std::abs (x.t - e.t) <= 0.5) { e.group = x.group; break; }
            if (e.group < 0) e.group = ++maxGroup;
            events.push_back (e);
        }
        std::stable_sort (events.begin(), events.end(), [] (const Event& a, const Event& b) { return a.t < b.t; });
        saveEventsLocked();
        eventsVersion.fetch_add (1);
    }

    if (runs > 0)
        note = "Added " + juce::String ((int) added.size()) + " Freq'd Out events from " + juce::String (runs) + " of its runs"
             + (approx > 0 ? " (" + juce::String (approx) + " lined up by clock only, marked time_approx)" : juce::String()) + ".";
    if (stillRunning > 0)
        note << (note.isEmpty() ? "" : " ") << "Freq'd Out was still running, so that run stays as its own session - stop it before the Lab next time.";
    if (runs == 0 && stillRunning == 0)
        note = "Freq'd Out didn't record a run during this one - press Start in Freq'd Out while the Lab is running.";
    return (int) added.size();
}

float Engine::recentOutMax (double now, double window) const
{
    float m = -200.0f;
    for (auto& p : outHist)
        if (now - p.first <= window) m = juce::jmax (m, p.second);
    return m;
}

// Builds an event with its group and flags, and decides whether it should cut the gain.
Event Engine::makeEvent (double t, float hz, const char* source, float gainDb, bool& backOff)
{
    Event e;
    e.t = t; e.freqHz = hz; e.source = source; e.status = "pending"; e.gainDb = gainDb;

    // events within half a second of the previous one are the same moment
    const bool sameMoment = (t - lastEventT) <= 0.5 && currentGroup >= 0;
    if (! sameMoment) currentGroup = nextGroup++;
    e.group = currentGroup;
    lastEventT = t;

    juce::StringArray flags;
    // the app can't be causing this: it has sent almost nothing to the PA for the last half second
    const bool silent = ! controller.outputActive() || recentOutMax (t, 0.5) < -80.0f;
    if (silent)
    {
        flags.add ("app_silent");
        lastSilentEventT = t;
        ++silentEventsRecent;
    }
    if (t - lastClipT <= 1.0) flags.add ("mic_clipped");
    e.note = flags.joinIntoString (";").toStdString();

    backOff = ! silent && ! sameMoment;
    return e;
}

void Engine::clickEvent (float hz)
{
    if (! running.load() || hz < 20.0f) return;
    std::lock_guard<std::mutex> g (lock);
    pendingClicks.push_back (hz);
}

void Engine::confirmAllPending()
{
    std::lock_guard<std::mutex> g (lock);
    int n = 0;
    for (auto& e : events)
        if (e.status == "pending") { e.status = "confirmed"; ++n; }
    if (n > 0)
    {
        saveEventsLocked();
        eventsVersion.fetch_add (1);
    }
    lastMessage = "Confirmed " + juce::String (n) + " pending events.";
}

void Engine::handleFrame (const Frame& fr)
{
    const bool active = sessionActive && controller.outputActive();
    const float gdb = controller.getGainDb();
    bool ev = false;          // an event happened this frame
    bool cutGain = false;     // ...and it should cut the app's gain

    // levels since the last frame
    const float outPk = safety.outPeakHold.exchange (-200.0f);
    const float micPk = inPeakHold.exchange (-200.0f);
    outHist.push_back ({ fr.timeSec, outPk });
    while (! outHist.empty() && fr.timeSec - outHist.front().first > 6.0) outHist.pop_front();
    if (sessionActive && micPk >= -0.5f) lastClipT = fr.timeSec;

    auto logEvent = [&] (float hz, const char* source) {
        bool back = false;
        Event e = makeEvent (fr.timeSec, hz, source, gdb, back);
        addEvent (e);
        ev = true;
        if (back && active) cutGain = true;
    };

    // key taps ("I can hear it starting")
    const int tr = tapRequests.load();
    while (tapsHandled < tr)
    {
        ++tapsHandled;
        if (! sessionActive) continue;
        float fq = 0;
        Flagger::strongestCandidate (fr, fq);
        logEvent (fq, "tap");
    }

    // clicks on the RTA: use the tracked peak nearest the click (within a semitone), else the click itself
    std::vector<float> clicks;
    {
        std::lock_guard<std::mutex> g (lock);
        clicks.swap (pendingClicks);
    }
    for (float hz : clicks)
    {
        if (! sessionActive) break;
        float best = hz, bestC = 100.0f;
        for (auto& tf : fr.tracks)
        {
            const float c = centsBetween (tf.freqHz, hz);
            if (c < bestC) { bestC = c; best = tf.freqHz; }
        }
        logEvent (best, "click");
    }

    // automatic buildup flags
    if (active)
    {
        Flagger::Flag f;
        if (flagger.check (fr, f)) logEvent (f.freq, "auto");
    }

    // howl guard fired on the audio thread
    const int hc = safety.howlCount.load();
    if (hc != lastHowlCount)
    {
        lastHowlCount = hc;
        if (active) cutGain = true;   // the audio thread already pulled back; keep the target in step
        if (sessionActive && ! ev)
        {
            float fq = 0;
            Flagger::strongestCandidate (fr, fq);
            logEvent (fq, "howl");
        }
    }

    // warnings (most important wins; each stays up for a few seconds)
    if (sessionActive)
    {
        if (fr.timeSec - lastSilentEventT > 10.0) silentEventsRecent = 0;
        juce::String w;
        if (fr.timeSec - lastClipT <= 2.0)
            w = "Mic input is clipping (0 dBFS) - turn the mic channel's preamp down on the desk. Events while clipping are left out of training.";
        else if (silentEventsRecent >= 2)
            w = "Feedback while the app is sending almost nothing to the PA - the mic is reaching the PA another way. Check the mic's channel isn't routed to LR on the desk.";
        else if (controller.getState() == RunController::State::Ramping && gdb >= 6.0f
                 && controller.elapsed (fr.timeSec) > settings.listenSec + 5.0 && recentOutMax (fr.timeSec, 5.0) < -60.0f)
            w = "The app is at " + juce::String (gdb, 1) + " dB but only sending about " + juce::String (recentOutMax (fr.timeSec, 5.0), 0)
              + " dBFS to the PA - too quiet to feed back. Raise the USB return channel's trim/fader on the desk.";
        else if (controller.getState() == RunController::State::Ramping && controller.secondsAtCap (fr.timeSec) > 10.0)
            w = "At the gain cap with no feedback - waiting for you. Press Stop, or raise the cap or the desk return level.";
        if (w.isNotEmpty()) { warningText = w; warningUntil = fr.timeSec + 3.0; }
        else if (fr.timeSec > warningUntil) warningText.clear();
    }
    else warningText.clear();

    // optional notch so the next feedback frequency can show itself
    if (cutGain && settings.notchCaptured && notchCount < SafetyStage::kMaxNotches)
    {
        float hz = 0;
        {
            std::lock_guard<std::mutex> g (lock);
            if (! events.empty()) hz = events.back().freqHz;
        }
        // v4.2: one ring, one notch. Don't add a notch within a sixth of an octave of one already placed
        // (a ring that drifted, or a product of the same howl) - the existing notch already covers it.
        bool covered = false;
        for (int i = 0; i < notchCount && ! covered; ++i)
            covered = centsBetween (safety.notchHz[(size_t) i].load(), hz) < 200.0f;
        if (hz > 20.0f && ! covered)
        {
            safety.notchHz[(size_t) notchCount].store (hz);
            safety.notchRequested.store (++notchCount, std::memory_order_release);
        }
    }

    if (sessionActive)
    {
        const int nd = nudgeRequests.exchange (0);
        if (nd != 0) controller.nudge ((float) nd);
        controller.onFrame (fr.timeSec, ev && cutGain, Flagger::somethingBuilding (fr), cutGain);
        safety.targetDb.store (controller.getGainDb());
        safety.outputOn.store (controller.outputActive());

        // gain log, about 10 times a second (and on every event)
        if ((++gainLogCounter % 5) == 0 || ev || nd != 0)
        {
            if (gainStream != nullptr && gainStream->openedOk())
            {
                const char* stName = "listen";
                switch (controller.getState())
                {
                    case RunController::State::Ramping: stName = "ramp"; break;
                    case RunController::State::Holding: stName = "hold"; break;
                    case RunController::State::Done:    stName = "done"; break;
                    default: break;
                }
                gainStream->writeText (fmt (fr.timeSec, 3) + "," + fmt (controller.getGainDb(), 2) + ","
                                       + fmt (safety.currentDbOut.load(), 2) + "," + stName + ","
                                       + (controller.isFast() ? "fast" : "slow") + ","
                                       + fmt (micPk, 1) + "," + fmt (outPk, 1)
                                       + (nd != 0 ? ",nudge" : "") + "\n", false, false, nullptr);
            }
        }
    }

    // model shadow: it only watches and logs, it never changes the sound
    std::vector<TrackView> views;
    views.reserve (fr.tracks.size());
    float bestP = 0, bestHz = 0;
    const bool haveModel = modelLoaded.load();
    const float thr = modelThreshold.load();
    {
        std::unique_lock<std::mutex> ml (modelLock, std::defer_lock);
        if (haveModel) ml.lock();
        for (auto& tf : fr.tracks)
        {
            float p = haveModel ? model.predict (tf.f) : 0.0f;
            views.push_back ({ tf.freqHz, tf.levelDb, p });
            if (p > bestP) { bestP = p; bestHz = tf.freqHz; }
            if (haveModel && gate.update (tf.trackId, fr.timeSec, p >= thr) && active && alertsStream != nullptr)
            {
                if (fr.timeSec - lastAlertT > 2.0 || centsBetween (lastAlertHz, tf.freqHz) > 100.0f)
                {
                    lastAlertT = fr.timeSec;
                    lastAlertHz = tf.freqHz;
                    alertsStream->writeText (fmt (fr.timeSec, 3) + "," + fmt (tf.freqHz, 1) + "," + fmt (p, 3) + "," + fmt (gdb, 2) + "\n", false, false, nullptr);
                }
            }
        }
    }

    // spectrum for the display, log-spaced
    std::vector<float> spec ((size_t) kSpecPoints, -120.0f);
    const auto& db = analyzer->spectrumDb();
    const double binHz = analyzer->binHz();
    for (int i = 0; i < kSpecPoints; ++i)
    {
        const double f0 = kSpecLoHz * std::pow (kSpecHiHz / kSpecLoHz, (double) i / kSpecPoints);
        const double f1 = kSpecLoHz * std::pow (kSpecHiHz / kSpecLoHz, (double) (i + 1) / kSpecPoints);
        int b0 = (int) std::floor (f0 / binHz), b1 = juce::jmax (b0, (int) std::floor (f1 / binHz));
        b0 = juce::jlimit (0, (int) db.size() - 1, b0);
        b1 = juce::jlimit (0, (int) db.size() - 1, b1);
        float m = -120.0f;
        for (int b = b0; b <= b1; ++b) m = juce::jmax (m, db[(size_t) b]);
        spec[(size_t) i] = m;
    }

    juce::String st = "Idle - not recording";
    if (sessionActive)
    {
        switch (controller.getState())
        {
            case RunController::State::Listening: st = "Listening to the room - keep it quiet (PA muted)"; break;
            case RunController::State::Ramping:   st = controller.isFast() ? "Ramping up - fast (nothing building yet)" : "Ramping up - slow (something is building)"; break;
            case RunController::State::Holding:   st = "Backed off after an event - holding"; break;
            case RunController::State::Done:      st = "Finishing"; break;
            case RunController::State::Idle:      break;
        }
    }

    if (sessionActive && fdModeActive.load())
        st = "Freq'd Out mode - loop open at " + juce::String (controller.getGainDb(), 1) + " dB. Freq'd Out runs the ring-out; Space / click when you hear it";

    std::lock_guard<std::mutex> g (lock);
    snap.spectrum = std::move (spec);
    snap.tracks = std::move (views);
    if (sessionActive && controller.getState() == RunController::State::Ramping && controller.secondsAtCap (fr.timeSec) > 0)
        st = "At the gain cap - waiting for you to press Stop";
    snap.stateText = st;
    snap.warning = warningText;
    snap.targetDb = sessionActive && controller.outputActive() ? controller.getGainDb() : -120.0f;
    snap.maxDb = settings.maxDb;
    snap.rampFast = controller.isFast();
    snap.elapsed = sessionActive ? controller.elapsed (fr.timeSec) : 0.0;
    snap.events = (int) events.size();
    snap.bestProb = bestP;
    snap.bestProbHz = bestHz;
}
