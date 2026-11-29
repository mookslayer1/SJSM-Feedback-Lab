#pragma once
// Offline training: re-analyses every recorded session from its audio, builds the
// labelled dataset from your confirmed/rejected events, trains the model, tests it
// on the most recent sessions it has NOT seen, then trains a final model on everything.
#include <juce_audio_formats/juce_audio_formats.h>
#include "core/Model.h"
#include <functional>

struct SessionSummary
{
    juce::File dir;
    int confirmed = 0, rejected = 0, pending = 0;
    double durationSec = 0;
    bool usable = false;
    juce::String note;
};

std::vector<SessionSummary> scanSessions (const juce::File& sessionsDir);

// Runs on a background thread. log() may be called from that thread.
// Returns the saved model file (or File() if training did not happen).
juce::File runTraining (const juce::File& sessionsDir, const juce::File& modelsDir,
                        std::function<void (const juce::String&)> log,
                        std::function<bool()> shouldStop);

// "Export for Claude": one .zip with everything needed to analyse the recordings
// without the app - summary, events, settings, gain logs, model alerts, training
// reports, and a per-event feature table computed from the audio.
// includeAudio adds the WAV recordings (large).
bool exportForClaude (const juce::File& sessionsDir, const juce::File& modelsDir, const juce::File& zipOut,
                      bool includeAudio,
                      std::function<void (const juce::String&)> log,
                      std::function<bool()> shouldStop);
