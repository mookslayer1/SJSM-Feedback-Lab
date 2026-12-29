# SJAM Feedback Lab v4.5

A Mac app for recording **real feedback events** in real rooms, labelling them, and training a small AI model to recognise feedback **earlier** than fixed rules can.

Nothing here changes the Freq'd Out plugin's behaviour. Since v4.0 the Lab can also **host the real Freq'd Out** in its loop (see the Freq'd Out tab), and Freq'd Out Multi v6.1+ quietly saves each of its own ring-outs into the Lab's Sessions folder. If the research ends up pointing somewhere new, your recordings are still usable, because the model is always retrained from the audio itself.

---

## What it does

1. **Listen**: the PA stays muted for a few seconds while the app learns the room's normal background (fans, hum, the 820 Hz heater).
2. **Ramp**: the app sends the mic back out to the PA and raises the gain. It climbs **fast** while nothing is building, then switches to careful **slow** steps as soon as a peak starts to rise, or when it gets close to where it last fed back.
3. **Catch**: when feedback starts, the app logs it, backs the gain off and holds before carrying on. A built-in rule-based detector logs events automatically. You press **Space**, or **click the RTA** at the pitch you hear, whenever one is starting.
   The run keeps going until **you press Stop**. At the cap, it waits.
4. **Review**: afterwards you go through each event and press **Y** (yes, that was feedback) or **N** (no, it wasn't).
5. **Train**: press **Train model** on the Run tab. It builds a model from all your sessions, tests it on sessions it hasn't seen, and loads it straight away.
6. **Shadow**: the model watches live runs, showing what it thinks is feedback and logging its alerts. **It never changes the sound.**
7. **Export**: on the Train tab, **Export for Claude** saves one .zip straight into `Music/SJAM Feedback Lab/Export for Claude`, ready to attach in a Claude chat.

---

## 1. Get the app

1. On GitHub, open this repo, then **Actions**, then the latest green **Build SJAM Feedback Lab** run.
2. At the bottom, under **Artifacts**, download **SJAM-Feedback-Lab-macOS**.
3. Unzip it. You may need to unzip twice. Drag **SJAM Feedback Lab v4.5.app** into **Applications**. You can delete older versions: your sessions and settings are kept.
4. The first time, **right-click the app and choose Open**, then **Open** again. The app isn't signed with an Apple developer certificate, so macOS asks once.
5. When it asks to use the microphone, click **Allow**. If you clicked Don't Allow, go to System Settings, then Privacy & Security, then Microphone, and switch it on.

## 2. Connect the QU16

1. Connect the QU16's USB port to the MacBook. The desk appears as an audio interface on the Mac.
2. **On the desk:**
   - Put a spare channel's **source on the USB return** that the app will play out of, and route that channel to LR. Check the Qu-16 manual for the exact USB source and return settings on your firmware.
   - **Mute the test mic's own channel to LR.** Keep its preamp and its USB send, but only the app's return should reach the PA. Otherwise there are two loops at once.
   - Start with the return channel's fader and the PA at a level you'd be comfortable hearing a howl at.
3. **In the app, Setup tab:**
   - Device type **CoreAudio**, device **Qu-16** (or whatever name it shows), for both input and output.
   - Under the active input channels, tick the mic's channel. Under the outputs, tick the USB return you patched.
   - **Mic channel**: choose the mic. **Send the loop to**: choose the return, or leave "All active outputs".
   - **Buffer size**: as small as plays without clicks (64 or 128).

> The loop through the Mac adds a few milliseconds of delay compared with the desk alone, so the exact frequencies that feed back can differ slightly from a desk-only ring-out. It is still real feedback, in the real room, through the real speakers.

## 3. Record a session

1. Fill in **Venue**, **Microphone** and any **Notes** on the Setup tab. These are saved with the recording.
2. Go to **Run** and press **Listen + Run**. Read the checklist and press **Run**.
3. **Keep the room quiet** for the Listen step (10 s by default). The PA stays muted during it.
4. The gain starts rising. The top line shows the current gain, the cap, and whether the ramp is **fast** or **slow**. In a quiet room it should reach 0 dB about 15 s after Listen ends. Watch the spectrum: dots are the peaks being tracked, and vertical lines are logged events.
   - If the **Mic** reading stays near -120 dBFS, the wrong mic channel is selected on the Setup tab.
   - If the gain reaches the cap without feedback, raise the return fader on the desk (or the cap), then run again.
5. **Press Space the moment you hear feedback starting.** The app backs off immediately.
6. The run keeps going until you press **Stop**. At the gain cap it waits for you. There's a safety stop after 30 minutes, which you can change on the Setup tab.

### Warnings (red line on the Run tab)

- **"Feedback while the app is sending almost nothing to the PA"**: the mic is reaching the PA another way, almost always because the mic's channel is still routed to LR on the desk. Those events are marked *not app loop* and don't cut the app's gain.
- **"The app is at +X dB but only sending about -Y dBFS"**: the app's return is too quiet to cause feedback. Raise the USB return channel's trim or fader on the desk.
- **"Mic input is clipping"**: turn the preamp down. Events while clipping are marked *clipped* and left out of training.
- **"At the gain cap with no feedback"**: waiting for you. Stop, or raise the cap (up to +40 dB) or the desk return level.

| Key | What it does |
|---|---|
| **Space** | "I can hear it starting" (logs an event at the strongest rising peak, and backs off) |
| **Click on the RTA** | Logs an event at the pitch you clicked (snaps to the nearest peak within a semitone) |
| **Esc** | **PANIC**: instant silence, run stopped |
| **+** / **-** | Nudge the gain up or down 1 dB (never above the cap) |
| **Y** / **N** | Confirm or reject the selected event, then move to the next one |

### Safety built in

- **Maximum gain**: a hard cap the ramp, and your nudges, can never exceed (default +18 dB, up to +40 dB).
- **Gain floor**: back-offs never take the gain more than 20 dB below the start gain, and events in the same moment only back off once.
- **Back-off**: every event drops the gain by 6 dB and holds for 3 s.
- **Howl guard**: if the output stays above the ceiling (default -10 dBFS) for 30 ms, the gain drops immediately, even if nothing else spotted the feedback.
- **Clip**: the output is hard-limited at about -1 dBFS.
- **Panic**: Esc or the red button gives silence on the next audio block.
- **Notch each captured frequency** (on by default): once a frequency has fed back, a notch goes on it so the *next* problem frequency can show itself. Without this, the same frequency would keep coming back.

## 3b. Freq'd Out tab (v4.0)

Runs the real Freq'd Out plugin inside the Lab's loop, so one recording holds both what **you** heard and what **Freq'd Out** did.

1. Install Freq'd Out Multi (v6.1 or later), then press **Load Freq'd Out** (it finds the newest one in `/Library/Audio/Plug-Ins/VST3`), or **Choose plugin file...**. Its own screen appears below. The Lab remembers it, and its settings, next time.
2. Press **Open the loop + record**. The loop goes mic -> Freq'd Out -> Lab gain (0 dB by default) -> PA, straight away. The Lab doesn't ramp or back off in this mode; Freq'd Out pushes its own test gain. The howl guard, clip and PANIC still work.
3. Press **Start** in Freq'd Out. Keep the room quiet for its 5 s Listen.
4. Press **Mark feedback** (or Space, or click the RTA on the Run tab) whenever you hear feedback starting.
5. When Freq'd Out says it's done, press **Stop** here.

When the run stops, the Lab finds the session Freq'd Out wrote during it, lines it up with the Lab's recording sample-for-sample (both recorded the same mic), and adds Freq'd Out's notch events (source **freqdout**) to this session. An event within half a second of one you marked joins your moment, so one Y/N covers both. Freq'd Out's own folder then moves to `Merged Freqd Out runs`, so training doesn't count that audio twice.

Sessions Freq'd Out records on its own, for example in SuperRack, also show up in Sessions (folders ending `_FreqdOut`). Review them like any other session: their events are the moments Freq'd Out placed or deepened a notch.

> Stop Freq'd Out before you press Stop in the Lab. A Freq'd Out run that is still going stays as its own session.

## 4. Review the events

After a run, the list shows every event:

- **auto**: the built-in rule-based detector flagged it.
- **tap**: you pressed Space. The frequency shown is the app's best guess at what was rising.
- **click**: you clicked the RTA at that pitch.
- **howl**: the howl guard tripped.

Click an event and press **Y** if it really was feedback at that pitch, or **N** if it wasn't (a singer holding a note, the heater, someone whistling). **Rejected events are valuable.** They teach the model what *isn't* feedback. Pending events are left out of training until you decide.

Events logged within half a second of each other are one **moment**, for example a squeal and its distortion products. **Y** or **N** applies to the whole moment. **Confirm all pending** confirms everything you haven't decided on yet.

To label an older session, use **Review a past session...** and pick its folder.

## 5. Train

1. On the **Run** tab, press **Train model** (next to Load model).
2. The app re-analyses every session's audio, trains, and tests the model on your **newest session(s) with feedback**, which it does not see while learning. You need **at least two sessions with confirmed feedback** for that test.
3. Read the report. The first lines score the rules and the model only on events **you** marked (Space or a click), which is the fair comparison. For each threshold it shows:
   - how many feedback events the model caught
   - how much **earlier** than the logged event it warned
   - how many **false alarms** per minute. Some of these may be real near-feedback you didn't mark.
4. The model loads straight into shadow mode, and the line beside the button shows its score at threshold 0.8. The full report is on the **Train** tab. The model is saved in `Models/` and also as `latest.sjm`, which loads automatically the next time the app opens.

## 5b. Export for Claude

On the **Train** tab, press **Export for Claude**. The .zip always goes straight into `Music/SJAM Feedback Lab/Export for Claude`, with no save dialog. Each one is named with the date and time, and Finder opens on it when it's done. Attach it in a Claude chat. It contains:

- `summary.txt`: every session's settings, how the gain ramp behaved, every event, and the latest training report
- each session's `events.csv`, `session.txt`, `gain.csv` and `model_alerts.csv`
- `event_features.csv`: the 11 measurements of the peak at each event, every ~21 ms from 2 s before to 1 s after, recomputed from the audio, with the model's opinion
- the training reports

Recordings are left out unless you tick **Include audio recordings**. They make the file much bigger, so only tick it if I ask for them.

## 6. Shadow mode

With a model loaded, tracked peaks turn from green to red as the model gets more confident that they are feedback. Big red dots are above the threshold. Every alert during a run goes into that session's `model_alerts.csv`, so you can compare the model's timing with your own taps and the automatic flags.

The model only watches. It never changes the sound.

---

## Where everything is kept

```
~/Music/SJAM Feedback Lab/
  Sessions/2026-11-28_14-30-05/
    audio.wav           the mic, 24-bit mono (the permanent record)
    events.csv          every event with your confirm/reject decision
    session.txt         settings, venue, mic, notes, why the run ended
    gain.csv            the gain ramp about 10 times a second (v2.0+)
    model_alerts.csv    what the model flagged (shadow mode)
  Models/
    model_<date>.sjm    trained models
    model_<date>_report.txt
    latest.sjm
```

These are all plain files. `events.csv` opens in Numbers or Excel.

## How the model works (short version)

Every ~21 ms the app finds the peaks in the spectrum and measures 11 things about each one:

- how fast it is growing (over 0.25 s and over 1 s)
- how smooth that growth is
- how steady its pitch is
- whether it has harmonics, as voices and instruments do and feedback doesn't
- how far it stands above the room's normal background
- how it stands out from its neighbours and from the whole spectrum
- its level, pitch and age

A small neural network (11 inputs, 16 hidden units, 1 output) learns which combinations mean "this is about to feed back". An alert needs 3 frames in a row, about 64 ms, so brief blips don't trigger it.

The model is small on purpose. It trains in seconds on a laptop and runs easily in real time, so it could be dropped into a plugin later if you decide to.

## Status

- **v4.5**: simpler Setup. The run always starts at **0 dB**: gain the mic on the desk as you normally would, a few dB short of feedback, and the loop starts exactly there. It creeps in slow steps from the first one until the first ring shows where the edge is. One **Pace** choice (Quick / Normal / Careful) replaces the five step and back-off sliders; the values come from the Little Buildings and Fender ring-outs, where rings took about 1-2 s to build (Normal: 0.5 dB every 1.2 s near feedback, 1 dB every 0.5 s when clear, 3 dB back-off per ring). The howl guard keeps its own fixed 6 dB back-off. The buffer moves to 128 samples once if it was bigger, and the Setup page warns above 256, because the delay through the Mac is part of the loop and changes which frequencies ring.
- **v4.4**: fairer training report. An event can now carry two times: when the ring started building (its time) and when it became obvious (note flag `obvious=<seconds>`). Training learns the whole stretch between them as feedback, and the report gives each model's warning before the ring was obvious as well as against the build-up. Alerts on a pitch that rang within 10 s count as repeats, not false alarms, and false alarms at pitches you rejected are counted separately. The report also scores the model you had before (latest.sjm) on the same test, so two models can be compared like for like.
- **v4.3**: new app icon in the Dock, Finder and Applications: the SJAM kidney-shaped VU meter, glowing green-blue, needle pinned past +3, with FEEDBACK LAB on black label tape (`Assets/AppIcon.png`). Same family as the Stage Perfect icon.
- **v4.2**: one ring, one notch, matching Freq'd Out Multi v7.1. The automatic detector no longer flags a howl's distortion products (2x-24x of a ring at least 10 dB louder) as new feedback, and the app's own notching won't add a notch within a sixth of an octave of one already placed. The Freq'd Out tab picks up v7.1 automatically once it's installed.
- **v4.1**: Export for Claude always saves straight into the Export for Claude folder.
- **v4.0**: Freq'd Out tab: hosts the real Freq'd Out VST3 in the loop, fixed-gain mode while it runs the ring-out, its notch events merged into the Lab session and lined up sample-for-sample; Freq'd Out's background sessions (v6.1+) appear in Sessions.

- **v3.0**: click the RTA to log events, Confirm all, the run waits for Stop, gain floor and one back-off per moment, warnings for desk routing, quiet return and mic clipping, +40 dB cap, events grouped into moments, fairer training report.
- **v2.0**: two-speed ramp (fixes the slow-or-stalled ramp in v1.0), +18 dB default cap, +/- nudge, gain log, Train button on the Run tab, Export for Claude.
- **v1.0**: first version.
- The engine (analysis, detector, ramp and safety, training, testing) is checked on every build against simulated mic-to-PA-to-room feedback loops. These include talking, held sung notes and a steady fan tone. See `tests/sim_test.cpp`.
- Version naming follows the Freq'd Out rule: a small change adds 0.1, a substantial change or something new goes up a whole number.
