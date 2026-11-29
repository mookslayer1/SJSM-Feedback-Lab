#pragma once
// Engine: audio I/O through the chosen interface (e.g. the QU16 over USB),
// the closed loop back to the PA, recording, labelling and the model "shadow".
//
// Threads:
//   audio thread    - SafetyStage only (gain, notches, howl guard, clip). Never blocks.
//   analysis thread - Analyzer, Flagger, RunController, model, file writing.
//   message thread  - UI. Reads a snapshot under a lock, sends requests via atomics.
#include <juce_audio_utils/juce_audio_utils.h>
#include "core/Model.h"
#include <mutex>
#include <deque>

class Engine : public juce::AudioIODeviceCallback,
               private juce::Thread
{
public:
    struct RunSettings
    {
        float startDb = -30.0f, maxDb = 18.0f, stepDb = 0.5f, fastStepDb = 1.0f, backoffDb = 6.0f, ceilingDb = -10.0f;
        double stepIntervalSec = 1.5, fastIntervalSec = 0.5, listenSec = 10.0, holdSec = 3.0, maxRunMinutes = 30.0;
        bool notchCaptured = true;
        juce::String venue, mic, notes, deviceName, micName;
    };

    struct TrackView { float freq, levelDb, prob; };

    struct Snapshot
    {
        std::vector<float> spectrum;   // dB, kSpecPoints log-spaced points 30 Hz - 20 kHz
        std::vector<TrackView> tracks;
        juce::String stateText = "Idle";
        float targetDb = -120, maxDb = 18;
        bool rampFast = false;
        float gainDb = -120, inPeakDb = -120, outPeakDb = -120;
        double elapsed = 0;
        int events = 0;
        bool running = false, modelLoaded = false;
        float bestProb = 0, bestProbHz = 0;
        juce::String lastMessage;
        juce::String warning;          // v3.0: routing / level / clipping problems, shown in red
    };

    static constexpr int kSpecPoints = 400;
    static constexpr float kSpecLoHz = 30.0f, kSpecHiHz = 20000.0f;

    Engine();
    ~Engine() override;

    juce::AudioDeviceManager deviceManager;

    // channel routing: positions among the device's ACTIVE channels
    std::atomic<int> micChannel { 0 };
    std::atomic<int> outChannel { -1 }; // -1 = all active outputs

    void startRun (const RunSettings& s);
    void stopRun();
    void panicNow();
    void tap();
    void nudge (int dB) { if (running.load()) nudgeRequests.fetch_add (dB); }
    void clickEvent (float hz);          // a click on the RTA: "feedback, right there"
    void confirmAllPending();
    bool isRunning() const { return running.load(); }

    Snapshot getSnapshot();

    // events of the current (or reviewed) session
    std::vector<sjam::Event> getEvents();
    int getEventsVersion() const { return eventsVersion.load(); }
    void setEventStatus (int index, const juce::String& status);
    bool openSessionForReview (const juce::File& dir, juce::String& error);
    juce::File getSessionDir();

    bool loadModel (const juce::File& f, juce::String& error);
    void setModelThreshold (float t) { modelThreshold.store (t); }

    static juce::File labFolder();
    static juce::File sessionsFolder() { return labFolder().getChildFile ("Sessions"); }
    static juce::File modelsFolder() { return labFolder().getChildFile ("Models"); }

    // AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

private:
    void run() override;
    void beginSessionOnAnalysisThread();
    void endSessionOnAnalysisThread (const juce::String& reason);
    void handleFrame (const sjam::Frame& fr);
    void addEvent (const sjam::Event& e);
    void saveEventsLocked();
    void message (const juce::String& m);

    // audio -> analysis FIFO
    static constexpr int kFifoSize = 1 << 19;
    juce::AbstractFifo fifo { kFifoSize };
    std::vector<float> fifoBuf = std::vector<float> ((size_t) kFifoSize);
    std::atomic<int> droppedSamples { 0 };
    std::vector<float> monoIn, monoOut;
    std::atomic<double> sampleRate { 48000.0 };
    std::atomic<float> inPeak { -120.0f };
    std::atomic<float> inPeakHold { -200.0f };
    std::atomic<long long> sessionSamples { 0 };   // samples analysed in the current session

    sjam::SafetyStage safety;

    // requests from the UI
    std::atomic<bool> startRequested { false }, stopRequested { false }, running { false };
    std::atomic<int> tapRequests { 0 };
    std::atomic<int> nudgeRequests { 0 };
    std::vector<float> pendingClicks;   // guarded by lock
    RunSettings pendingSettings;   // guarded by lock

    // analysis-thread state
    std::unique_ptr<sjam::Analyzer> analyzer;
    sjam::Flagger flagger;
    sjam::RunController controller;
    sjam::AlertGate gate;
    std::unique_ptr<juce::AudioFormatWriter> writer;
    std::unique_ptr<juce::FileOutputStream> alertsStream, gainStream;
    int gainLogCounter = 0;
    // v3.0 event bookkeeping (analysis thread)
    int nextGroup = 0, currentGroup = -1;
    double lastEventT = -1e9, lastClipT = -1e9, lastSilentEventT = -1e9, lastWarnT = -1e9;
    int silentEventsRecent = 0;
    std::deque<std::pair<double, float>> outHist;   // (time, peak dBFS) for the last few seconds
    juce::String warningText;
    double warningUntil = -1;
    float recentOutMax (double now, double window) const;
    sjam::Event makeEvent (double t, float hz, const char* source, float gainDb, bool& backOff);
    RunSettings settings;
    int lastHowlCount = 0, notchCount = 0, tapsHandled = 0;
    bool sessionActive = false;
    double lastAlertT = -1e9;
    float lastAlertHz = 0;

    // model
    std::mutex modelLock;
    sjam::Model model;
    std::atomic<bool> modelLoaded { false };
    std::atomic<float> modelThreshold { 0.8f };

    // shared with UI
    std::mutex lock;
    Snapshot snap;
    std::vector<sjam::Event> events;
    std::atomic<int> eventsVersion { 0 };
    juce::File sessionDir;
    juce::String lastMessage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Engine)
};
