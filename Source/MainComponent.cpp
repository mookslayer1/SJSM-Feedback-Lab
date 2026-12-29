#include "MainComponent.h"

using namespace sjam;

namespace
{
const juce::Colour kBg (0xff1b1d21), kPanel (0xff24272c), kText (0xffe6e6e6), kDim (0xff9aa0a8),
                   kAccent (0xff4fb3ff), kGood (0xff3ec46d), kWarn (0xffe0b341), kBad (0xffe04848);

void noFocus (juce::Component& c) { c.setWantsKeyboardFocus (false); c.setMouseClickGrabsKeyboardFocus (false); }

// Runs a long job (training, export) off the message thread. log() and done()
// are delivered back on the message thread, and only while the window exists.
class JobThread : public juce::Thread
{
public:
    using LogFn = std::function<void (const juce::String&)>;
    using Job = std::function<bool (LogFn, std::function<bool()>)>;

    JobThread (juce::Component::SafePointer<juce::Component> ownerIn, Job jobIn, LogFn logIn, std::function<void (bool)> doneIn)
        : juce::Thread ("Feedback Lab job"), owner (ownerIn), job (std::move (jobIn)), logFn (std::move (logIn)), done (std::move (doneIn)) {}

    void run() override
    {
        auto ownerCopy = owner;
        auto logCopy = logFn;
        const bool ok = job ([ownerCopy, logCopy] (const juce::String& s) {
                                 juce::MessageManager::callAsync ([ownerCopy, logCopy, s] { if (ownerCopy != nullptr) logCopy (s); });
                             },
                             [this] { return threadShouldExit(); });
        auto doneCopy = done;
        juce::MessageManager::callAsync ([ownerCopy, doneCopy, ok] { if (ownerCopy != nullptr) doneCopy (ok); });
    }

private:
    juce::Component::SafePointer<juce::Component> owner;
    Job job;
    LogFn logFn;
    std::function<void (bool)> done;
};
} // namespace

// ---------------------------------------------------------------------------
LabelledSlider::LabelledSlider (const juce::String& name, double lo, double hi, double step, double def, const juce::String& suffix)
{
    label.setText (name, juce::dontSendNotification);
    label.setColour (juce::Label::textColourId, kDim);
    slider.setRange (lo, hi, step);
    slider.setValue (def, juce::dontSendNotification);
    slider.setTextValueSuffix (suffix);
    slider.setSliderStyle (juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 80, 22);
    noFocus (slider);
    addAndMakeVisible (label);
    addAndMakeVisible (slider);
}

void LabelledSlider::resized()
{
    auto r = getLocalBounds();
    label.setBounds (r.removeFromLeft (juce::jmin (210, r.getWidth() / 2)));
    slider.setBounds (r);
}

// ---------------------------------------------------------------------------
float SpectrumView::xFor (float hz) const
{
    const float lo = std::log (Engine::kSpecLoHz), hi = std::log (Engine::kSpecHiHz);
    return (std::log (juce::jlimit (Engine::kSpecLoHz, Engine::kSpecHiHz, hz)) - lo) / (hi - lo) * (float) getWidth();
}

float SpectrumView::hzFor (float x) const
{
    const float lo = std::log (Engine::kSpecLoHz), hi = std::log (Engine::kSpecHiHz);
    return std::exp (lo + juce::jlimit (0.0f, 1.0f, x / (float) juce::jmax (1, getWidth())) * (hi - lo));
}

void SpectrumView::mouseDown (const juce::MouseEvent& e)
{
    if (snap.running && onClickHz) onClickHz (hzFor ((float) e.x));
}

float SpectrumView::yFor (float db) const
{
    const float top = 0.0f, bottom = -120.0f;
    return (top - juce::jlimit (bottom, top, db)) / (top - bottom) * (float) getHeight();
}

void SpectrumView::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff111316));
    g.setFont (juce::Font (juce::FontOptions (11.0f)));
    for (float f : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
    {
        float x = xFor (f);
        g.setColour (juce::Colour (0xff2a2e34));
        g.drawVerticalLine ((int) x, 0.0f, (float) getHeight());
        g.setColour (kDim);
        g.drawText (f >= 1000 ? juce::String (f / 1000, 0) + "k" : juce::String (f, 0), (int) x + 3, getHeight() - 16, 40, 14, juce::Justification::left);
    }
    for (float d : { -20.0f, -40.0f, -60.0f, -80.0f, -100.0f })
    {
        float y = yFor (d);
        g.setColour (juce::Colour (0xff2a2e34));
        g.drawHorizontalLine ((int) y, 0.0f, (float) getWidth());
        g.setColour (kDim);
        g.drawText (juce::String (d, 0) + " dB", 4, (int) y - 14, 60, 14, juce::Justification::left);
    }

    // events of this session: vertical markers
    for (auto& e : events)
    {
        juce::Colour c = e.status == "confirmed" ? kBad : e.status == "rejected" ? kDim : kWarn;
        g.setColour (c.withAlpha (0.55f));
        g.drawVerticalLine ((int) xFor (e.freqHz), 0.0f, (float) getHeight());
    }

    // spectrum curve
    if (! snap.spectrum.empty())
    {
        juce::Path p;
        const int n = (int) snap.spectrum.size();
        for (int i = 0; i < n; ++i)
        {
            float x = (float) i / (float) (n - 1) * (float) getWidth();
            float y = yFor (snap.spectrum[(size_t) i]);
            if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (kAccent);
        g.strokePath (p, juce::PathStrokeType (1.4f));
    }

    // tracked peaks, coloured by the model's feedback probability
    for (auto& t : snap.tracks)
    {
        float x = xFor (t.freq), y = yFor (t.levelDb);
        juce::Colour c = showModel ? kGood.interpolatedWith (kBad, juce::jlimit (0.0f, 1.0f, t.prob)) : juce::Colours::white;
        float r = (showModel && t.prob >= thr) ? 6.0f : 3.0f;
        g.setColour (c);
        g.fillEllipse (x - r, y - r, 2 * r, 2 * r);
    }

    if (snap.running)
    {
        g.setColour (kDim);
        g.setFont (juce::Font (juce::FontOptions (12.0f)));
        g.drawText ("Click where you hear feedback to log it", getLocalBounds().reduced (8, 4), juce::Justification::topRight);
    }

    g.setColour (kDim);
    g.drawRect (getLocalBounds());
}

// ---------------------------------------------------------------------------
void EventListModel::paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected)
{
    if (row < 0 || row >= (int) events.size()) return;
    auto& e = events[(size_t) row];
    g.fillAll (selected ? juce::Colour (0xff35506b) : (row % 2 ? kPanel : kBg));
    juce::Colour sc = e.status == "confirmed" ? kBad : e.status == "rejected" ? kDim : kWarn;
    g.setFont (juce::Font (juce::FontOptions (14.0f)));
    g.setColour (kText);
    const int col = w / 6;
    g.drawText (juce::String (e.t, 2) + " s", 8, 0, col, h, juce::Justification::centredLeft);
    g.drawText (juce::String (e.freqHz, 0) + " Hz", 8 + col, 0, col, h, juce::Justification::centredLeft);
    g.drawText (juce::String (e.source), 8 + 2 * col, 0, col, h, juce::Justification::centredLeft);
    g.drawText ("gain " + juce::String (e.gainDb, 1) + " dB", 8 + 3 * col, 0, col + 20, h, juce::Justification::centredLeft);
    juce::String extra;
    if (e.hasFlag ("app_silent")) extra << " not app loop";
    if (e.hasFlag ("mic_clipped")) extra << " clipped";
    if (extra.isNotEmpty())
    {
        g.setColour (kDim);
        g.setFont (juce::Font (juce::FontOptions (12.0f)));
        g.drawText (extra.trim(), 8 + 4 * col + 24, 0, col, h, juce::Justification::centredLeft);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
    }
    g.setColour (sc);
    juce::String st = juce::String (e.status).toUpperCase();
    if (e.group >= 0) st << "  (moment " << e.group << ")";
    g.drawText (st, 8 + 5 * col, 0, col - 8, h, juce::Justification::centredLeft);
}

// ---------------------------------------------------------------------------
MainComponent::MainComponent()
{
    juce::PropertiesFile::Options opts;
    opts.applicationName = "SJAM Feedback Lab";
    opts.filenameSuffix = ".settings";
    opts.folderName = "SJAM Feedback Lab";
    opts.osxLibrarySubFolder = "Application Support";
    props.setStorageParameters (opts);

    auto saved = props.getUserSettings()->getXmlValue ("audioDevice");
    engine.deviceManager.initialise (2, 2, saved.get(), true);
    engine.deviceManager.addAudioCallback (&engine);
    engine.deviceManager.addChangeListener (this);

    setWantsKeyboardFocus (true);

    // ---- Setup page
    deviceSelector = std::make_unique<juce::AudioDeviceSelectorComponent> (engine.deviceManager, 1, 64, 1, 64, false, false, false, false);
    setupPage.addAndMakeVisible (*deviceSelector);
    for (auto* c : { (juce::Component*) &micLabel, (juce::Component*) &outLabel, (juce::Component*) &micCombo, (juce::Component*) &outCombo,
                     (juce::Component*) &paceLabel, (juce::Component*) &paceCombo, (juce::Component*) &paceInfo, (juce::Component*) &bufferWarn,
                     (juce::Component*) &maxGain, (juce::Component*) &ceiling, (juce::Component*) &listenSecs, (juce::Component*) &maxMinutes,
                     (juce::Component*) &notchToggle, (juce::Component*) &venueLabel, (juce::Component*) &micNameLabel,
                     (juce::Component*) &notesLabel, (juce::Component*) &venueEdit, (juce::Component*) &micNameEdit, (juce::Component*) &notesEdit })
        setupPage.addAndMakeVisible (*c);
    noFocus (micCombo); noFocus (outCombo); noFocus (notchToggle); noFocus (paceCombo);
    paceCombo.addItem ("Quick", 1);
    paceCombo.addItem ("Normal", 2);
    paceCombo.addItem ("Careful", 3);
    paceCombo.setSelectedId (2, juce::dontSendNotification);
    paceCombo.onChange = [this] { updatePaceInfo(); saveSettings(); };
    paceLabel.setColour (juce::Label::textColourId, kDim);
    paceInfo.setColour (juce::Label::textColourId, kDim);
    paceInfo.setFont (juce::Font (juce::FontOptions (12.0f)));
    bufferWarn.setColour (juce::Label::textColourId, kWarn);
    bufferWarn.setFont (juce::Font (juce::FontOptions (12.0f)));
    notchToggle.setToggleState (true, juce::dontSendNotification);
    notesEdit.setMultiLine (true);
    venueEdit.setTextToShowWhenEmpty ("e.g. Durham Cathedral, nave", kDim);
    micNameEdit.setTextToShowWhenEmpty ("e.g. SM58, lectern gooseneck", kDim);
    notesEdit.setTextToShowWhenEmpty ("Speaker positions, desk EQ, anything unusual", kDim);
    micCombo.onChange = [this] { engine.micChannel.store (micCombo.getSelectedId() - 1); saveSettings(); };
    outCombo.onChange = [this] { engine.outChannel.store (outCombo.getSelectedId() <= 1 ? -1 : outCombo.getSelectedId() - 2); saveSettings(); };

    // ---- Run page
    for (auto* c : { (juce::Component*) &startButton, (juce::Component*) &stopButton, (juce::Component*) &panicButton, (juce::Component*) &markButton,
                     (juce::Component*) &stateLabel, (juce::Component*) &detailLabel, (juce::Component*) &messageLabel, (juce::Component*) &helpLabel, (juce::Component*) &warningLabel,
                     (juce::Component*) &spectrum, (juce::Component*) &eventList, (juce::Component*) &confirmButton, (juce::Component*) &rejectButton, (juce::Component*) &confirmAllButton,
                     (juce::Component*) &reviewButton, (juce::Component*) &loadModelButton, (juce::Component*) &trainButton, (juce::Component*) &threshold, (juce::Component*) &modelLabel })
        runPage.addAndMakeVisible (*c);
    for (auto* b : { &startButton, &stopButton, &panicButton, &markButton, &confirmButton, &rejectButton, &confirmAllButton, &reviewButton, &loadModelButton, &trainButton })
        noFocus (*b);
    startButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2d6a3e));
    panicButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff8a1f1f));
    markButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff6a5a1f));
    stateLabel.setFont (juce::Font (juce::FontOptions (20.0f, juce::Font::bold)));
    stateLabel.setColour (juce::Label::textColourId, kText);
    detailLabel.setColour (juce::Label::textColourId, kText);
    messageLabel.setColour (juce::Label::textColourId, kDim);
    modelLabel.setColour (juce::Label::textColourId, kDim);
    helpLabel.setColour (juce::Label::textColourId, kDim);
    warningLabel.setColour (juce::Label::textColourId, kBad);
    warningLabel.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
    noFocus (spectrum);
    spectrum.onClickHz = [this] (float hz) { engine.clickEvent (hz); };
    confirmAllButton.onClick = [this] { engine.confirmAllPending(); };
    helpLabel.setText ("Space or click the RTA = feedback   Esc = PANIC   + / - = nudge gain 1 dB   Y / N = confirm / reject (applies to the whole moment)", juce::dontSendNotification);
    eventList.setRowHeight (24);
    eventList.setColour (juce::ListBox::backgroundColourId, kBg);
    modelLabel.setText ("No model yet. Review your events, then press Train model - it loads automatically when it's done.", juce::dontSendNotification);
    trainButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2d6a3e));
    trainButton.onClick = [this] { startTraining(); };

    startButton.onClick = [this] { askThenStart(); };
    stopButton.onClick = [this] { engine.stopRun(); };
    panicButton.onClick = [this] { engine.panicNow(); };
    markButton.onClick = [this] { engine.tap(); };
    confirmButton.onClick = [this] { markSelected ("confirmed"); };
    rejectButton.onClick = [this] { markSelected ("rejected"); };
    threshold.slider.onValueChange = [this] { engine.setModelThreshold ((float) threshold.slider.getValue()); };
    engine.setModelThreshold ((float) threshold.slider.getValue());

    reviewButton.onClick = [this] {
        chooser = std::make_unique<juce::FileChooser> ("Pick a session folder to review", Engine::sessionsFolder());
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc) {
                                  auto dir = fc.getResult();
                                  if (dir == juce::File()) return;
                                  juce::String err;
                                  if (! engine.openSessionForReview (dir, err)) messageLabel.setText (err, juce::dontSendNotification);
                              });
    };
    loadModelButton.onClick = [this] {
        chooser = std::make_unique<juce::FileChooser> ("Load a trained model", Engine::modelsFolder(), "*.sjm");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc) {
                                  auto f = fc.getResult();
                                  if (! f.existsAsFile()) return;
                                  juce::String err;
                                  if (engine.loadModel (f, err)) modelLabel.setText ("Model: " + f.getFileName() + " (shadow mode - it watches and logs, it never changes the sound)", juce::dontSendNotification);
                                  else modelLabel.setText ("Could not load model: " + err, juce::dontSendNotification);
                              });
    };

    // ---- Train page (sessions, reports, export)
    for (auto* c : { (juce::Component*) &refreshButton, (juce::Component*) &exportButton, (juce::Component*) &includeAudioToggle,
                     (juce::Component*) &showFolderButton, (juce::Component*) &sessionsText, (juce::Component*) &logText })
        trainPage.addAndMakeVisible (*c);
    for (auto* b : { &refreshButton, &exportButton, &showFolderButton }) noFocus (*b);
    noFocus (includeAudioToggle);
    for (auto* t : { &sessionsText, &logText })
    {
        t->setMultiLine (true);
        t->setReadOnly (true);
        t->setScrollbarsShown (true);
        t->setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
    }
    exportButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2d4f6a));
    refreshButton.onClick = [this] { refreshSessionsText(); };
    showFolderButton.onClick = [] { Engine::sessionsFolder().createDirectory(); Engine::sessionsFolder().startAsProcess(); };
    exportButton.onClick = [this] { startExport(); };

    // ---- Freq'd Out page (v4.0)
    for (auto* c : { (juce::Component*) &fdLoadButton, (juce::Component*) &fdChooseButton, (juce::Component*) &fdStatusLabel,
                     (juce::Component*) &fdModeToggle, (juce::Component*) &loopGain, (juce::Component*) &fdStartButton,
                     (juce::Component*) &fdStopButton, (juce::Component*) &fdMarkButton, (juce::Component*) &fdPanicButton,
                     (juce::Component*) &fdStateLabel, (juce::Component*) &fdHelpLabel, (juce::Component*) &fdViewport })
        fdPage.addAndMakeVisible (*c);
    for (auto* b : { &fdLoadButton, &fdChooseButton, &fdStartButton, &fdStopButton, &fdMarkButton, &fdPanicButton })
        noFocus (*b);
    noFocus (fdModeToggle);
    fdStartButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2d6a3e));
    fdPanicButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff8a1f1f));
    fdMarkButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff6a5a1f));
    fdStatusLabel.setColour (juce::Label::textColourId, kDim);
    fdStateLabel.setColour (juce::Label::textColourId, kText);
    fdStateLabel.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
    fdHelpLabel.setColour (juce::Label::textColourId, kDim);
    fdHelpLabel.setText ("1. Open the loop + record   2. Press Start in Freq'd Out below   3. Mark feedback when you hear it start   4. When Freq'd Out says it's done, press Stop here",
                         juce::dontSendNotification);
    fdStatusLabel.setText ("Freq'd Out isn't loaded yet.", juce::dontSendNotification);
    fdViewport.setScrollBarsShown (true, true);
    fdLoadButton.onClick = [this] {
        auto f = Engine::findFreqdOut();
        if (f == juce::File())
            fdStatusLabel.setText ("Couldn't find Freq'd Out Multi in /Library/Audio/Plug-Ins/VST3 - install it, or use Choose plugin file.", juce::dontSendNotification);
        else
            loadFreqdOut (f, false);
    };
    fdChooseButton.onClick = [this] {
        chooser = std::make_unique<juce::FileChooser> ("Choose the Freq'd Out VST3", juce::File ("/Library/Audio/Plug-Ins/VST3"), "*.vst3");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc) {
                                  auto f = fc.getResult();
                                  if (f.exists()) loadFreqdOut (f, false);
                              });
    };
    fdModeToggle.onClick = [this] { saveSettings(); };
    fdStartButton.onClick = [this] { fdModeToggle.setToggleState (true, juce::dontSendNotification); askThenStart(); };
    fdStopButton.onClick = [this] { engine.stopRun(); };
    fdPanicButton.onClick = [this] { engine.panicNow(); };
    fdMarkButton.onClick = [this] { engine.tap(); };

    tabs.addTab ("Setup", kBg, &setupPage, false);
    tabs.addTab ("Run", kBg, &runPage, false);
    tabs.addTab ("Freq'd Out", kBg, &fdPage, false);
    tabs.addTab ("Train", kBg, &trainPage, false);
    addAndMakeVisible (tabs);

    loadSettings();
    {
        auto saved = juce::File (props.getUserSettings()->getValue ("fdPlugin"));
        if (saved.getFullPathName().isNotEmpty() && saved.exists())
            loadFreqdOut (saved, true);
    }
    refreshChannelLists();
    refreshSessionsText();

    setSize (1180, 820);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    if (jobThread != nullptr) jobThread->stopThread (5000);
    saveSettings();
    savePluginState();
    closePluginEditor();
    engine.unloadPlugin();
    engine.deviceManager.removeChangeListener (this);
    engine.deviceManager.removeAudioCallback (&engine);
}

void MainComponent::paint (juce::Graphics& g) { g.fillAll (kBg); }

void MainComponent::resized()
{
    tabs.setBounds (getLocalBounds());

    // Setup
    {
        auto r = setupPage.getLocalBounds().reduced (12);
        auto left = r.removeFromLeft (r.getWidth() / 2).reduced (4);
        auto right = r.reduced (4);
        deviceSelector->setBounds (left.removeFromTop (juce::jmin (420, left.getHeight() - 120)));
        left.removeFromTop (8);
        micLabel.setBounds (left.removeFromTop (22));
        micCombo.setBounds (left.removeFromTop (26));
        left.removeFromTop (6);
        outLabel.setBounds (left.removeFromTop (22));
        outCombo.setBounds (left.removeFromTop (26));

        bufferWarn.setBounds (left.removeFromTop (34));

        {
            auto row = right.removeFromTop (28);
            paceLabel.setBounds (row.removeFromLeft (row.getWidth() * 2 / 5));
            paceCombo.setBounds (row.reduced (0, 2));
            right.removeFromTop (2);
            paceInfo.setBounds (right.removeFromTop (34));
            right.removeFromTop (3);
        }
        for (auto* s : { &maxGain, &ceiling, &listenSecs, &maxMinutes })
        {
            s->setBounds (right.removeFromTop (28));
            right.removeFromTop (3);
        }
        notchToggle.setBounds (right.removeFromTop (28));
        right.removeFromTop (10);
        venueLabel.setBounds (right.removeFromTop (20)); venueEdit.setBounds (right.removeFromTop (26)); right.removeFromTop (6);
        micNameLabel.setBounds (right.removeFromTop (20)); micNameEdit.setBounds (right.removeFromTop (26)); right.removeFromTop (6);
        notesLabel.setBounds (right.removeFromTop (20)); notesEdit.setBounds (right.removeFromTop (juce::jmax (60, right.getHeight())));
    }

    // Run
    {
        auto r = runPage.getLocalBounds().reduced (12);
        auto top = r.removeFromTop (44);
        startButton.setBounds (top.removeFromLeft (150).reduced (2));
        stopButton.setBounds (top.removeFromLeft (100).reduced (2));
        markButton.setBounds (top.removeFromLeft (200).reduced (2));
        panicButton.setBounds (top.removeFromRight (180).reduced (2));
        stateLabel.setBounds (top.reduced (8, 0));
        detailLabel.setBounds (r.removeFromTop (24));
        messageLabel.setBounds (r.removeFromTop (22));
        helpLabel.setBounds (r.removeFromTop (20));
        warningLabel.setBounds (r.removeFromTop (24));
        r.removeFromTop (4);
        auto modelRow = r.removeFromBottom (30);
        trainButton.setBounds (modelRow.removeFromLeft (130).reduced (2));
        loadModelButton.setBounds (modelRow.removeFromLeft (130).reduced (2));
        threshold.setBounds (modelRow.removeFromLeft (380).reduced (4, 2));
        modelLabel.setBounds (modelRow.reduced (6, 0));
        r.removeFromBottom (6);
        auto bottom = r.removeFromBottom (juce::jmax (180, r.getHeight() * 38 / 100));
        spectrum.setBounds (r.reduced (0, 4));
        auto btns = bottom.removeFromRight (220);
        confirmButton.setBounds (btns.removeFromTop (40).reduced (4));
        rejectButton.setBounds (btns.removeFromTop (40).reduced (4));
        confirmAllButton.setBounds (btns.removeFromTop (40).reduced (4));
        reviewButton.setBounds (btns.removeFromTop (40).reduced (4));
        eventList.setBounds (bottom);
    }

    // Freq'd Out
    {
        auto r = fdPage.getLocalBounds().reduced (12);
        auto row1 = r.removeFromTop (36);
        fdLoadButton.setBounds (row1.removeFromLeft (160).reduced (2));
        fdChooseButton.setBounds (row1.removeFromLeft (180).reduced (2));
        fdStatusLabel.setBounds (row1.reduced (8, 0));
        auto row2 = r.removeFromTop (32);
        loopGain.setBounds (row2.removeFromRight (380).reduced (4, 2));
        fdModeToggle.setBounds (row2.reduced (2));
        auto row3 = r.removeFromTop (42);
        fdStartButton.setBounds (row3.removeFromLeft (190).reduced (2));
        fdStopButton.setBounds (row3.removeFromLeft (100).reduced (2));
        fdMarkButton.setBounds (row3.removeFromLeft (200).reduced (2));
        fdPanicButton.setBounds (row3.removeFromRight (140).reduced (2));
        fdStateLabel.setBounds (row3.reduced (8, 0));
        fdHelpLabel.setBounds (r.removeFromTop (22));
        r.removeFromTop (4);
        fdViewport.setBounds (r);
    }

    // Train
    {
        auto r = trainPage.getLocalBounds().reduced (12);
        auto row = r.removeFromTop (40);
        exportButton.setBounds (row.removeFromLeft (190).reduced (2));
        includeAudioToggle.setBounds (row.removeFromLeft (320).reduced (6, 2));
        refreshButton.setBounds (row.removeFromLeft (100).reduced (2));
        showFolderButton.setBounds (row.removeFromLeft (200).reduced (2));
        r.removeFromTop (6);
        sessionsText.setBounds (r.removeFromTop (r.getHeight() / 3));
        r.removeFromTop (6);
        logText.setBounds (r);
    }
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey) { engine.panicNow(); return true; }
    if (key == juce::KeyPress::spaceKey) { engine.tap(); return true; }
    if (key.getTextCharacter() == '+' || key.getTextCharacter() == '=') { engine.nudge (+1); return true; }
    if (key.getTextCharacter() == '-' || key.getTextCharacter() == '_') { engine.nudge (-1); return true; }
    const auto c = juce::CharacterFunctions::toLowerCase (key.getTextCharacter());
    if (c == 'y') { markSelected ("confirmed"); return true; }
    if (c == 'n') { markSelected ("rejected"); return true; }
    return false;
}

void MainComponent::markSelected (const juce::String& status)
{
    const int row = eventList.getSelectedRow();
    if (row < 0) return;
    engine.setEventStatus (row, status);
    // move on to the first event of the next moment
    int next = row + 1;
    const int grp = row < (int) listModel.events.size() ? listModel.events[(size_t) row].group : -1;
    while (grp >= 0 && next < (int) listModel.events.size() && listModel.events[(size_t) next].group == grp) ++next;
    if (next < listModel.getNumRows()) eventList.selectRow (next);
}

void MainComponent::askThenStart()
{
    if (engine.isRunning()) return;
    if (engine.deviceManager.getCurrentAudioDevice() == nullptr)
    {
        messageLabel.setText ("Choose your audio interface on the Setup tab first.", juce::dontSendNotification);
        tabs.setCurrentTabIndex (0);
        return;
    }
    const bool fd = fdModeToggle.getToggleState();
    if (fd && engine.getPlugin() == nullptr)
    {
        messageLabel.setText ("Freq'd Out mode is on but the plugin isn't loaded - load it on the Freq'd Out tab.", juce::dontSendNotification);
        fdStatusLabel.setText ("Load Freq'd Out first.", juce::dontSendNotification);
        tabs.setCurrentTabIndex (2);
        return;
    }
    auto opts = fd ? juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::WarningIcon)
                    .withTitle ("Before Freq'd Out takes control of the loop")
                    .withMessage ("The Lab will open the loop straight away: mic -> Freq'd Out -> Lab gain ("
                                  + juce::String (loopGain.slider.getValue(), 1) + " dB) -> PA, and start recording.\n\n"
                                  "Then press Start in Freq'd Out. It does its own Listen, noise burst, ring-out and verify, pushing its own test gain.\n\n"
                                  "- PA fader / amp at a level you'd be happy to hear a howl at\n"
                                  "- The mic's own channel muted to LR on the desk\n"
                                  "- Hearing protection for anyone in the room\n"
                                  "- The Lab's howl guard and PANIC still work\n"
                                  "- Keep the room quiet for Freq'd Out's first 5 s")
                    .withButton ("Open the loop")
                    .withButton ("Cancel")
                  : juce::MessageBoxOptions()
                    .withIconType (juce::MessageBoxIconType::WarningIcon)
                    .withTitle ("Before the app takes control of the loop")
                    .withMessage ("The app will feed the mic back to the PA and turn it up until it feeds back.\n\n"
                                  "- Gain the mic on the desk as you normally would, a few dB short of feedback: the run starts right there (0 dB)\n"
                                  "- USB return fader and routing set like the vocal channel's\n"
                                  "- PA fader / amp at a level you'd be happy to hear a howl at\n"
                                  "- The mic's own channel muted to LR on the desk (only the app's return goes to the PA)\n"
                                  "- Hearing protection for anyone in the room\n"
                                  "- Esc or the red PANIC button mutes instantly\n\n"
                                  "First " + juce::String ((int) listenSecs.slider.getValue()) + " s: keep the room quiet while it listens.")
                    .withButton ("Run")
                    .withButton ("Cancel");
    juce::Component::SafePointer<MainComponent> sp (this);
    juce::AlertWindow::showAsync (opts, [sp] (int result) {
        if (sp == nullptr || result != 1) return;
        Engine::RunSettings s;
        s.startDb = 0.0f;   // v4.5: always unity - the desk channel is already gained to just short of feedback
        s.maxDb = (float) sp->maxGain.slider.getValue();
        const auto p = Engine::pace (sp->paceCombo.getSelectedId());
        s.paceName = p.name;
        s.stepDb = p.slowStepDb;  s.stepIntervalSec = p.slowEverySec;
        s.fastStepDb = p.fastStepDb; s.fastIntervalSec = p.fastEverySec;
        s.backoffDb = p.backoffDb;  s.holdSec = p.holdSec;
        s.ceilingDb = (float) sp->ceiling.slider.getValue();
        s.listenSec = sp->listenSecs.slider.getValue();
        s.maxRunMinutes = sp->maxMinutes.slider.getValue();
        s.notchCaptured = sp->notchToggle.getToggleState();
        s.freqdOutMode = sp->fdModeToggle.getToggleState();
        s.loopGainDb = (float) sp->loopGain.slider.getValue();
        s.venue = sp->venueEdit.getText();
        s.mic = sp->micNameEdit.getText();
        s.notes = sp->notesEdit.getText();
        if (auto* dev = sp->engine.deviceManager.getCurrentAudioDevice()) s.deviceName = dev->getName();
        s.micName = sp->micCombo.getText();
        sp->saveSettings();
        sp->engine.startRun (s);
        sp->grabKeyboardFocus();
    });
}

void MainComponent::timerCallback()
{
    auto s = engine.getSnapshot();
    const int ver = engine.getEventsVersion();
    if (ver != lastEventsVersion)
    {
        lastEventsVersion = ver;
        const int sel = eventList.getSelectedRow();
        listModel.events = engine.getEvents();
        eventList.updateContent();
        eventList.repaint();
        if (sel >= 0 && sel < listModel.getNumRows()) eventList.selectRow (sel);
    }

    juce::String st = s.stateText;
    if (s.running && s.targetDb > -119.0f)
        st << "   " << juce::String (s.targetDb, 1) << " dB  (cap " << juce::String (s.maxDb, 0) << ")";
    stateLabel.setText (st, juce::dontSendNotification);
    juce::String d;
    if (s.running)
        d << "Gain " << juce::String (s.gainDb <= -119 ? -120.0f : s.gainDb, 1) << " dB    "
          << "Time " << juce::String (s.elapsed, 0) << " s    ";
    d << "Events " << s.events << "    Mic " << juce::String (s.inPeakDb, 1) << " dBFS    To PA " << juce::String (s.outPeakDb, 1) << " dBFS";
    if (s.modelLoaded) d << "    Model: highest " << juce::String (s.bestProb, 2) << " at " << juce::String (s.bestProbHz, 0) << " Hz";
    detailLabel.setText (d, juce::dontSendNotification);
    messageLabel.setText (s.lastMessage, juce::dontSendNotification);
    warningLabel.setText (s.warning, juce::dontSendNotification);
    spectrum.setMouseCursor (s.running ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor);

    startButton.setEnabled (! s.running);
    stopButton.setEnabled (s.running);
    markButton.setEnabled (s.running);
    reviewButton.setEnabled (! s.running);
    trainButton.setEnabled (! s.running && ! jobRunning());
    exportButton.setEnabled (! s.running && ! jobRunning());

    spectrum.setData (s, listModel.events, (float) threshold.slider.getValue(), s.modelLoaded);

    fdStateLabel.setText (s.running ? st : (engine.getPlugin() != nullptr ? "Ready - loop closed" : "Load Freq'd Out to start"), juce::dontSendNotification);
    fdStartButton.setEnabled (! s.running && engine.getPlugin() != nullptr);
    fdStopButton.setEnabled (s.running);
    fdMarkButton.setEnabled (s.running);
    fdLoadButton.setEnabled (! s.running);
    fdChooseButton.setEnabled (! s.running);
    fdModeToggle.setEnabled (! s.running);
    loopGain.setEnabled (! s.running);

}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshChannelLists();
    checkBuffer();
    saveSettings();
}

void MainComponent::updatePaceInfo()
{
    const auto p = Engine::pace (paceCombo.getSelectedId());
    paceInfo.setText ("Starts at 0 dB (your channel as gained) and creeps " + juce::String (p.slowStepDb, 1) + " dB every "
                      + juce::String (p.slowEverySec, 1) + " s near feedback, " + juce::String (p.fastStepDb, 1) + " dB every "
                      + juce::String (p.fastEverySec, 1) + " s when clear; backs off " + juce::String (p.backoffDb, 0) + " dB per ring.",
                      juce::dontSendNotification);
}

// v4.5: the round trip through the Mac sits inside the feedback loop, so a big buffer shifts
// which frequencies ring compared with the desk on its own.
void MainComponent::checkBuffer()
{
    auto* dev = engine.deviceManager.getCurrentAudioDevice();
    const int bs = dev != nullptr ? dev->getCurrentBufferSizeSamples() : 0;
    if (bs > 256)
        bufferWarn.setText ("Buffer is " + juce::String (bs) + " samples. Set it to 64 or 128: the delay through the Mac is part of the loop, "
                            "and a long one changes which frequencies ring.", juce::dontSendNotification);
    else
        bufferWarn.setText ({}, juce::dontSendNotification);
}

void MainComponent::refreshChannelLists()
{
    const int prevMic = micCombo.getSelectedId() > 0 ? micCombo.getSelectedId() : props.getUserSettings()->getIntValue ("micId", 1);
    const int prevOut = outCombo.getSelectedId() > 0 ? outCombo.getSelectedId() : props.getUserSettings()->getIntValue ("outId", 1);
    micCombo.clear (juce::dontSendNotification);
    outCombo.clear (juce::dontSendNotification);
    outCombo.addItem ("All active outputs", 1);

    if (auto* dev = engine.deviceManager.getCurrentAudioDevice())
    {
        auto inNames = dev->getInputChannelNames();
        auto inActive = dev->getActiveInputChannels();
        int pos = 0;
        for (int i = 0; i < inNames.size(); ++i)
            if (inActive[i]) { micCombo.addItem (juce::String (i + 1) + ": " + inNames[i], pos + 1); ++pos; }

        auto outNames = dev->getOutputChannelNames();
        auto outActive = dev->getActiveOutputChannels();
        pos = 0;
        for (int i = 0; i < outNames.size(); ++i)
            if (outActive[i]) { outCombo.addItem ("Only " + juce::String (i + 1) + ": " + outNames[i], pos + 2); ++pos; }
    }

    if (micCombo.getNumItems() > 0)
        micCombo.setSelectedId (micCombo.indexOfItemId (prevMic) >= 0 ? prevMic : 1, juce::dontSendNotification);
    outCombo.setSelectedId (outCombo.indexOfItemId (prevOut) >= 0 ? prevOut : 1, juce::dontSendNotification);
    engine.micChannel.store (micCombo.getSelectedId() > 0 ? micCombo.getSelectedId() - 1 : 0);
    engine.outChannel.store (outCombo.getSelectedId() <= 1 ? -1 : outCombo.getSelectedId() - 2);
}

void MainComponent::saveSettings()
{
    auto* p = props.getUserSettings();
    if (auto xml = engine.deviceManager.createStateXml()) p->setValue ("audioDevice", xml.get());
    if (micCombo.getSelectedId() > 0) p->setValue ("micId", micCombo.getSelectedId());
    if (outCombo.getSelectedId() > 0) p->setValue ("outId", outCombo.getSelectedId());
    p->setValue ("pace", paceCombo.getSelectedId());
    p->setValue ("maxGain", maxGain.slider.getValue());
    p->setValue ("includeAudio", includeAudioToggle.getToggleState());
    p->setValue ("ceiling", ceiling.slider.getValue());
    p->setValue ("listenSecs", listenSecs.slider.getValue());
    p->setValue ("maxMinutes", maxMinutes.slider.getValue());
    p->setValue ("notch", notchToggle.getToggleState());
    p->setValue ("venue", venueEdit.getText());
    p->setValue ("micName", micNameEdit.getText());
    p->setValue ("threshold", threshold.slider.getValue());
    p->setValue ("fdMode", fdModeToggle.getToggleState());
    p->setValue ("loopGain", loopGain.slider.getValue());
    if (engine.getPluginFile() != juce::File()) p->setValue ("fdPlugin", engine.getPluginFile().getFullPathName());
    p->saveIfNeeded();
}

void MainComponent::loadSettings()
{
    auto* p = props.getUserSettings();
    auto load = [p] (LabelledSlider& s, const char* key) {
        if (p->containsKey (key)) s.slider.setValue (p->getDoubleValue (key), juce::dontSendNotification); };
    load (maxGain, "maxGain");
    if (p->containsKey ("pace")) paceCombo.setSelectedId (juce::jlimit (1, 3, p->getIntValue ("pace")), juce::dontSendNotification);
    if (p->containsKey ("includeAudio")) includeAudioToggle.setToggleState (p->getBoolValue ("includeAudio"), juce::dontSendNotification);
    load (ceiling, "ceiling"); load (listenSecs, "listenSecs"); load (maxMinutes, "maxMinutes");
    load (threshold, "threshold");
    load (loopGain, "loopGain");
    if (p->containsKey ("fdMode")) fdModeToggle.setToggleState (p->getBoolValue ("fdMode"), juce::dontSendNotification);
    if (! p->containsKey ("v45Buffer"))   // v4.5: move a big buffer (it was 2048 here) down to 128 once
    {
        if (auto* dev = engine.deviceManager.getCurrentAudioDevice())
            if (dev->getCurrentBufferSizeSamples() > 256)
            {
                auto setup = engine.deviceManager.getAudioDeviceSetup();
                setup.bufferSize = 128;
                engine.deviceManager.setAudioDeviceSetup (setup, true);
            }
        p->setValue ("v45Buffer", true);
    }
    updatePaceInfo();
    checkBuffer();
    if (! p->containsKey ("v2Defaults"))   // first run of v2.0: the old +6 dB cap was the main reason the ramp stalled
    {
        maxGain.slider.setValue (18.0, juce::dontSendNotification);
        p->setValue ("v2Defaults", true);
    }
    if (p->containsKey ("notch")) notchToggle.setToggleState (p->getBoolValue ("notch"), juce::dontSendNotification);
    venueEdit.setText (p->getValue ("venue"), false);
    micNameEdit.setText (p->getValue ("micName"), false);
    engine.setModelThreshold ((float) threshold.slider.getValue());

    auto latest = Engine::modelsFolder().getChildFile ("latest.sjm");
    juce::String err;
    if (latest.existsAsFile() && engine.loadModel (latest, err))
        modelLabel.setText ("Model: latest.sjm (shadow mode - it watches and logs, it never changes the sound)", juce::dontSendNotification);
}

void MainComponent::refreshSessionsText()
{
    juce::String t;
    auto list = scanSessions (Engine::sessionsFolder());
    t << "Sessions in " << Engine::sessionsFolder().getFullPathName() << "\n\n";
    if (list.empty()) t << "  (none yet - record one on the Run tab)\n";
    int conf = 0, pend = 0;
    for (auto& s : list)
    {
        t << "  " << s.dir.getFileName() << "   " << juce::String (s.durationSec / 60.0, 1) << " min   "
          << s.confirmed << " confirmed, " << s.rejected << " rejected";
        if (s.note.isNotEmpty()) t << "   - " << s.note;
        t << "\n";
        conf += s.confirmed; pend += s.pending;
    }
    t << "\nTotal confirmed feedback events: " << conf;
    if (pend > 0) t << "   (" << pend << " still pending review)";
    t << "\n";
    sessionsText.setText (t, false);
}

void MainComponent::appendLog (const juce::String& text)
{
    logText.moveCaretToEnd();
    logText.insertTextAtCaret (text);
}

bool MainComponent::jobRunning() const
{
    return jobThread != nullptr && jobThread->isThreadRunning();
}

void MainComponent::startTraining()
{
    if (jobRunning()) return;
    if (engine.isRunning()) { modelLabel.setText ("Stop the run before training.", juce::dontSendNotification); return; }
    logText.setText ("", false);
    trainHeadline.clear();
    modelLabel.setText ("Training... (full report on the Train tab)", juce::dontSendNotification);
    auto result = std::make_shared<juce::File>();
    juce::Component::SafePointer<juce::Component> sp (this);
    jobThread = std::make_unique<JobThread> (sp,
        [result] (JobThread::LogFn log, std::function<bool()> stop) {
            *result = runTraining (Engine::sessionsFolder(), Engine::modelsFolder(), log, stop);
            return *result != juce::File();
        },
        [this] (const juce::String& s) {
            appendLog (s);
            juce::StringArray lines;
            lines.addLines (s);
            for (auto& l : lines)
                if (trainHeadline.isEmpty() && l.contains ("threshold 0.8")) trainHeadline = l.fromFirstOccurrenceOf ("0.8: ", false, false).trim();
        },
        [this, result] (bool ok) {
            refreshSessionsText();
            appendLog ("\nDone.\n");
            juce::String err;
            if (ok && engine.loadModel (*result, err))
                modelLabel.setText ("Trained and loaded " + result->getFileName()
                                    + (trainHeadline.isNotEmpty() ? " - " + trainHeadline : juce::String (" - see the Train tab for the report")),
                                    juce::dontSendNotification);
            else
                modelLabel.setText ("Training didn't produce a model - see the Train tab for why.", juce::dontSendNotification);
        });
    jobThread->startThread();
}

void MainComponent::startExport()
{
    if (jobRunning() || engine.isRunning()) return;
    // v4.1: always straight into Music/SJAM Feedback Lab/Export for Claude - no save dialog
    auto folder = Engine::exportFolder();
    if (! folder.createDirectory())
    {
        logText.setText ("Couldn't create the export folder: " + folder.getFullPathName() + "\n", false);
        return;
    }
    auto target = folder.getNonexistentChildFile ("FeedbackLab-export-" + juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S"), ".zip", false);
    const bool audio = includeAudioToggle.getToggleState();
    logText.setText ("Exporting" + juce::String (audio ? " (with audio)" : "") + " to " + folder.getFullPathName() + " ...\n", false);
    juce::Component::SafePointer<juce::Component> sp (this);
    jobThread = std::make_unique<JobThread> (sp,
        [target, audio] (JobThread::LogFn log, std::function<bool()> stop) {
            return exportForClaude (Engine::sessionsFolder(), Engine::modelsFolder(), target, audio, log, stop);
        },
        [this] (const juce::String& s) { appendLog (s); },
        [target] (bool ok) { if (ok) target.revealToUser(); });
    jobThread->startThread();
}

// ---------------------------------------------------------------------------
// Freq'd Out hosting (v4.0)
void MainComponent::loadFreqdOut (const juce::File& vst3, bool quiet)
{
    savePluginState();
    closePluginEditor();
    juce::String err;
    if (! engine.loadPlugin (vst3, err))
    {
        fdStatusLabel.setText (err, juce::dontSendNotification);
        if (! quiet) tabs.setCurrentTabIndex (2);
        return;
    }

    // bring back its settings from last time (same plugin file only)
    auto* p = props.getUserSettings();
    if (p->getValue ("fdStateFor") == vst3.getFullPathName() && p->containsKey ("fdState"))
    {
        juce::MemoryBlock mb;
        if (mb.fromBase64Encoding (p->getValue ("fdState")) && mb.getSize() > 0)
            if (auto* pl = engine.getPlugin())
                pl->setStateInformation (mb.getData(), (int) mb.getSize());
    }

    fdStatusLabel.setText ("Loaded " + engine.getPluginName() + "  (" + vst3.getFileName() + ")", juce::dontSendNotification);
    showPluginEditor();
    saveSettings();
}

void MainComponent::showPluginEditor()
{
    auto* pl = engine.getPlugin();
    if (pl == nullptr) return;
    pluginEditor.reset (pl->createEditorIfNeeded());
    if (pluginEditor != nullptr)
        fdViewport.setViewedComponent (pluginEditor.get(), false);
}

void MainComponent::closePluginEditor()
{
    fdViewport.setViewedComponent (nullptr, false);
    pluginEditor.reset();
}

void MainComponent::savePluginState()
{
    auto* pl = engine.getPlugin();
    if (pl == nullptr) return;
    juce::MemoryBlock mb;
    pl->getStateInformation (mb);
    auto* p = props.getUserSettings();
    p->setValue ("fdState", mb.toBase64Encoding());
    p->setValue ("fdStateFor", engine.getPluginFile().getFullPathName());
    p->saveIfNeeded();
}
