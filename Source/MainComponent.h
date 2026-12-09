#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "Engine.h"
#include "TrainJob.h"

// ---------------------------------------------------------------------------
class SpectrumView : public juce::Component
{
public:
    void setData (const Engine::Snapshot& s, const std::vector<sjam::Event>& ev, float threshold, bool model)
    {
        snap = s; events = ev; thr = threshold; showModel = model;
        repaint();
    }
    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& e) override;

    std::function<void (float)> onClickHz;   // set by the Run page: click = log a feedback event there

private:
    float xFor (float hz) const;
    float hzFor (float x) const;
    float yFor (float db) const;
    Engine::Snapshot snap;
    std::vector<sjam::Event> events;
    float thr = 0.8f;
    bool showModel = false;
};

// ---------------------------------------------------------------------------
class EventListModel : public juce::ListBoxModel
{
public:
    std::vector<sjam::Event> events;
    int getNumRows() override { return (int) events.size(); }
    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected) override;
};

// ---------------------------------------------------------------------------
struct LabelledSlider : public juce::Component
{
    LabelledSlider (const juce::String& name, double lo, double hi, double step, double def, const juce::String& suffix);
    void resized() override;
    juce::Label label;
    juce::Slider slider;
};

// ---------------------------------------------------------------------------
class MainComponent : public juce::Component,
                      private juce::Timer,
                      private juce::ChangeListener
{
public:
    MainComponent();
    ~MainComponent() override;

    void resized() override;
    void paint (juce::Graphics& g) override;
    bool keyPressed (const juce::KeyPress& key) override;

private:
    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void refreshChannelLists();
    void saveSettings();
    void loadSettings();
    void askThenStart();
    void markSelected (const juce::String& status);
    void refreshSessionsText();
    void startTraining();
    void startExport();
    void appendLog (const juce::String& text);
    void loadFreqdOut (const juce::File& vst3, bool quiet);
    void showPluginEditor();
    void closePluginEditor();
    void savePluginState();
    bool jobRunning() const;

    Engine engine;
    juce::ApplicationProperties props;

    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    juce::Component setupPage, runPage, trainPage, fdPage;

    // Setup
    std::unique_ptr<juce::AudioDeviceSelectorComponent> deviceSelector;
    juce::Label micLabel { {}, "Mic channel (what the app listens to)" }, outLabel { {}, "Send the loop to" };
    juce::ComboBox micCombo, outCombo;
    LabelledSlider startGain { "Start gain", -60, 0, 0.5, -30, " dB" };
    LabelledSlider maxGain { "Maximum gain (hard cap)", -20, 40, 0.5, 18, " dB" };
    LabelledSlider fastStepDb { "Fast step (nothing building)", 0.5, 3.0, 0.1, 1.0, " dB" };
    LabelledSlider fastStepSec { "Fast step every", 0.2, 3.0, 0.1, 0.5, " s" };
    LabelledSlider stepDb { "Slow step (near feedback)", 0.1, 2.0, 0.1, 0.5, " dB" };
    LabelledSlider stepSec { "Slow step every", 0.3, 5.0, 0.1, 1.5, " s" };
    LabelledSlider backoff { "Back-off on each event", 3, 15, 0.5, 6, " dB" };
    LabelledSlider ceiling { "Howl guard (output ceiling)", -30, -3, 0.5, -10, " dBFS" };
    LabelledSlider listenSecs { "Quiet Listen step", 5, 60, 1, 10, " s" };
    LabelledSlider maxMinutes { "Safety stop after", 5, 120, 1, 30, " min" };
    juce::ToggleButton notchToggle { "Notch each captured frequency (so the next one can appear)" };
    juce::Label venueLabel { {}, "Venue" }, micNameLabel { {}, "Microphone" }, notesLabel { {}, "Notes" };
    juce::TextEditor venueEdit, micNameEdit, notesEdit;

    // Run
    juce::TextButton startButton { "Listen + Run" }, stopButton { "Stop" }, panicButton { "PANIC  (Esc)" }, markButton { "Mark feedback  (Space)" };
    juce::Label stateLabel, detailLabel, messageLabel, helpLabel, warningLabel;
    SpectrumView spectrum;
    EventListModel listModel;
    juce::ListBox eventList { "events", &listModel };
    juce::TextButton confirmButton { "Confirm  (Y)" }, rejectButton { "Reject  (N)" }, confirmAllButton { "Confirm all pending" }, reviewButton { "Review a past session..." };
    juce::TextButton loadModelButton { "Load model..." }, trainButton { "Train model" };
    LabelledSlider threshold { "Model alert threshold", 0.3, 0.99, 0.01, 0.8, "" };
    juce::Label modelLabel;
    int lastEventsVersion = -1;

    // Train
    juce::TextButton refreshButton { "Refresh" }, exportButton { "Export for Claude..." }, showFolderButton { "Show Sessions folder" };
    juce::ToggleButton includeAudioToggle { "Include audio recordings (much bigger file)" };
    juce::String trainHeadline;
    juce::TextEditor sessionsText, logText;
    std::unique_ptr<juce::Thread> jobThread;

    // Freq'd Out (v4.0): the real plugin, hosted in the loop
    juce::TextButton fdLoadButton { "Load Freq'd Out" }, fdChooseButton { "Choose plugin file..." };
    juce::TextButton fdStartButton { "Open the loop + record" }, fdStopButton { "Stop" }, fdPanicButton { "PANIC" }, fdMarkButton { "Mark feedback  (Space)" };
    juce::ToggleButton fdModeToggle { "Run the Lab through Freq'd Out (it does the ring-out; the Lab records, and you mark what you hear)" };
    LabelledSlider loopGain { "Lab gain after Freq'd Out", -20, 6, 0.5, 0, " dB" };
    juce::Label fdStatusLabel, fdStateLabel, fdHelpLabel;
    juce::Viewport fdViewport;
    std::unique_ptr<juce::AudioProcessorEditor> pluginEditor;

    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
