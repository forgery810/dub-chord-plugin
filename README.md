#  `DUB-01` VST3 

![Dub Synth Screenshot](docs/gui_preview.png)

**Manufacturer:** Forgery  
**Formats:**
- **Windows:** 64-bit VST3 Instrument (`Dub Synth.vst3`)
- **macOS (11.0+ Universal `arm64` + `x86_64`):** VST3 (`Dub Synth.vst3`) & Audio Unit (`Dub Synth.component`)  
**Polyphony:** 8-Voice Polyphonic Chord / Unison Stack (`32 Main Oscillators + 8 Sub Oscillators`)  
**GUI Resolution:** Resizable (`50%`–`200%`, `1180 x 720` default) Single-Panel Hardware Amber Interface  
**Validation:** Tested & passed with Tracktion **`pluginval`** (strictness level 10, 0 errors/warnings), Apple **`auval`**, and an adversarial DSP safety test suite  
**License:** MIT

---

## Overview

**Dub Synth (`DUB-01`)** is a native cross-platform (**Windows x64** & **macOS Universal Apple Silicon + Intel**) VST3 & AU instrument plugin with zero external runtime dependencies.

All **77 synth & FX parameters** (`81` total VST3 host parameters including Program Change & MIDI CCs), **6 factory presets**, **dual glowing amber hardware CRT scopes**, **live `HP / LP / BP` filter response display**, **8-voice activity LEDs**, **per-stage gain-staging faders & 3-color clip LEDs**, **stereo L/R peak meters**, and **one-click chord auditioning** are accessible on a single proportionally resizable panel (`50%`–`200%` via host window edges or the bottom-right corner grip — right-click the grip for zoom presets or double-click to reset to `100%`).

---

## Installing from GitHub Releases (No Compiler Needed)

Each GitHub Release includes **both** the Windows and macOS packages:

### Windows (64-bit VST3)
1. Download **`Dub-Synth-v*-Windows-x64.zip`** from the **Releases** page and extract it.
2. Copy **`VST3\Dub Synth.vst3`** into your Windows VST3 directory:
   ```text
   C:\Program Files\Common Files\VST3\Dub Synth.vst3
   ```
3. Open your DAW and rescan your VST3 plugins.
4. Load **Dub Synth** (Vendor: **Forgery**, Category: `Synth`) on any MIDI/instrument track.

### macOS (Universal Apple Silicon & Intel, macOS 11.0+, VST3 + AU)
1. Download **`Dub-Synth-v*-macOS-Universal.zip`** from the **Releases** page and extract it.
2. Copy the plugin bundle(s) into your macOS Plug-Ins directories:
   - **Audio Unit (AU)** (required for **Logic Pro** and **GarageBand**):
     ```text
     AU/Dub Synth.component  -->  /Library/Audio/Plug-Ins/Components/
     ```
   - **VST3** (Ableton Live, FL Studio, Reaper, Bitwig, Cubase, etc.):
     ```text
     VST3/Dub Synth.vst3     -->  /Library/Audio/Plug-Ins/VST3/
     ```
   *(You can also install per-user under `~/Library/Audio/Plug-Ins/` instead.)*
3. **Remove macOS Gatekeeper quarantine** (these builds are ad-hoc signed rather than notarized with a paid Apple Developer ID). Open **Terminal** and run:
   ```bash
   xattr -cr "/Library/Audio/Plug-Ins/Components/Dub Synth.component" \
             "/Library/Audio/Plug-Ins/VST3/Dub Synth.vst3"
   ```
   *(Or run `xattr -cr` on the unzipped folder before copying the files.)*
4. Restart your DAW, rescan plugins, and load **Dub Synth** (Vendor: **Forgery**).

---

## Signal Flow & Architecture

1. **Header Bar & Stage Clipping LEDs**:
   - **8-Voice Activity LEDs**: Displays real-time voice allocation across the 8 polyphonic chord voices.
   - **Per-Stage Gain Staging & 3-Color Clipping LEDs**: Each of Modules `1`–`5` features a header gain-staging fader (`-12.0 .. +6.0 dB`, default `0.0 dB` with a `0 dB` center notch) alongside a 3-color LED (plus one on **Macros & Master**) showing clean signal (**Green**), hot level approaching saturation (**Orange**), or clipping/overload (**Red**).
   - **Preset Selector (`01 Sub Dub Stab` .. `06 Init Clean`)**: Click `<` / `>` to step through presets, or click the preset name to open the popup preset browser. Preset `06 Init Clean` resets all macros, waveshapers, filters, modulation, and FX for a pure starting point.
   - **`AUDITION CHORD` & `PANIC`**: Left-click and hold `AUDITION CHORD` to trigger a dub chord stab directly from the GUI (or right-click to latch/toggle sustain). Click `PANIC` to immediately silence all voices and clear the chorus, tape delay, and reverb tanks.
   - **Live LCD Readout**: Displays the active chord semitone voicing (`[+0, +15, +7, +10 st]`) or Unison oscillator density when idle, or the hovered/active parameter's exact value.
   - **Stereo Peak Meters (`L` / `R`)**: 12-segment amber/red output peak bargraphs.
2. **Performance Macros & Master**:
   - **`Submerge`**: Scales `LP Cutoff` down, boosts `Rev Mix` & `Dly>Rev` Cross-Send, and darkens `Dly Damp`.
   - **`Dub Throw`**: Boosts Voice-to-FX Send and `Dly Fdbk` for dub echo throws.
   - **`Detune/Drf`**: Scales `Detune`, `Ana Drift`, `Ana Slop`, and `Wow/Flut`.
   - **`Sat / Grit`**: Scales `WS Drive`, `Filt Drive`, and `Noise Lvl`.
   - **`Master`**: Master output gain (`-40.0 .. +6.0 dB`) feeding the end-of-chain stereo-linked lookahead safety limiter (bit-exact IEEE-754 finite guard, `12 Hz` DC blocker, `-1.0 dBFS` brickwall peak ceiling with reported `1.5 ms` lookahead latency, and gentle sustained-RMS guard).
3. **Interactive Dual Amber Hardware Scopes**:
   - **`OSC WAVE` Scope**: Displays the real-time `Triangle → Sawtooth → Pulse` waveform morph with `2:1`/`3:1` FM phase modulation and animated PWM. Drag inside the scope to adjust `Wave Morph` and `FM Amount`.
   - **`SHAPER OUT` Scope**: Displays the pre-filter waveshaper output curve (`Tape` / `TubeFold` / `BitCrush`) with live `WS Drive`, `WS Bias`, and `WS Mix`. Drag inside the scope to adjust `WS Drive` and `WS Bias`.
4. **Module 1 — Chord & Oscillator Stack**:
   - **Top Selectors**: `< Min 7th >` (`Unison`, `Min 7th`, `Min 9th`, `Min 11th`, `Sus2`, `Sus4`, `Min Triad`, `Custom`), `Spread` (`Close`, `Open 1`, `Open 2`, `Wide` for chords; switches to **`1 Osc` / `2 Osc` / `3 Osc` / `4 Osc`** per note in `Unison` mode with automatic gain compensation), click-through **`Sub`** (`Sine` / `Square`, automatically gated to the lowest active note when playing polyphonic chords), click-through **`Noise`** (`PinkDust` / `Vinyl` / `TapeHiss`), and **Noise Mode** (`Gate` envelope-gated / `Bed` continuous analog floor / `Duck` sidechain-ducked bed).
   - **Oscillators, Strum, Slop & Custom Voicings**: `Wave Morph`, `FM Amount`, `PWM Depth`, `Env>PWM`, `Detune`, `Ana Drift` (slow pitch wander + random note-on phase), `Width`, `Sub Level`, `Ana Slop` (per-voice filter/envelope/mixer component tolerances, note-on VCO settling slew, power-rail sag, filter thermal drift, and audio-rate filter CV bleed), `Noise Lvl`, `Rand Mod`, **`Strum`** (`0..65 ms` chord stagger humanizer), and `Cust 1..4 st`.
5. **Module 2 — Pre-Filter Waveshaper & 2× Oversampling**:
   - Placed **before** the filters so harmonic overtones are sculpted by the filter sweep (`Tape`, `TubeFold`, `BitCrush`, `WS Drive`, `WS Bias` with `10 Hz` DC blocker, `1/sqrt(drive)` gain-compensated `WS Mix`, plus **`1x Eco / 2x HQ`** polyphase IIR oversampling around the Shaper + Filter Engine).
6. **Module 3 — Filter Engine (`12 dB HP + 24 dB LP + 12 dB BP`)**:
   - **High-Pass**: 12 dB/oct State-Variable High-Pass (`HP Cutoff`, `20 .. 1200 Hz`, bypassed at `20 Hz`).
   - **Low-Pass**: 24 dB/oct Zero-Delay-Feedback (TPT) Resonant Transistor Ladder Low-Pass (`LP Cutoff`, `LP Reso`, `Filt Drive`, `Env>Cut`, and **`Reso Grit`** for asymmetric feedback saturation, audio-rate resonance self-FM, and inter-stage harmonic grit).
   - **Band-Pass**: Parallel 12 dB/oct State-Variable Formant Band-Pass (`BP Cutoff`, `BP Reso`, `BP Mix`).
   - **Interactive Filter Graph (`HP / LP / BP`)**: Displays the combined frequency response live; drag inside to sweep `LP Cutoff` and `LP Reso`.
7. **Module 4 — Envelopes (`1 ms .. 8000 ms`) & Mod LFOs**:
   - 8 vertical faders for `AMP ADSR` and `FILTER ADSR` with snappy linear stabs (`<= 10 ms`) and smooth convex swells (`> 10 ms` up to `8 s`).
   - **LFO 1 (`Free` / `Sync` / `S&H`)** with tempo-synced division selector (`1/16 .. 1/1`), plus asynchronous **LFO 2** & **LFO 3** (`LFO1>Cut`, `LFO1 Rate`, `LFO3>Wow`, `LFO2>Pan`, `LFO2 Rate`, and **`LFO>Morph`** modulating waveform shape across chord oscillators).
8. **Module 5 — Integrated Dub FX Matrix**:
   - **BBD Stereo Chorus** (`Chorus Mix`) → **Stereo Tape Delay** (`Dly Sync`, independent `Dly Time L/R` and `Dly Div L/R`, `180 Hz` HP + `Dly Damp` LP, `Wow/Flut` with stochastic oxide dropout & azimuth wear, **`Dly Phaser`** 4-stage in-loop all-pass phaser smear, `0..105%` self-oscillating `Dly Fdbk`, `Dly Mix`) → **Switchable `Dub Plate` (8-line Modulated FDN) / `Dub Spring` (6-Stage Dispersed Chirp) Reverb** (`Dly>Rev` cross-send, `Rev Mix`, `Rev Decay`, `Rev Damp`) with automatic 0.5 s idle bypass and VST3 silence flags.

---

## Building from Source

### Windows x64 (VST3)
Requires **Python 3.9+** (no Steinberg VST3 SDK download or Visual Studio installation required — `tools/build.py` automatically downloads `ziglang` into `.zigenv/` if `zig` is not already installed):

```powershell
python tools/build.py
```

This compiles `build/Dub Synth.vst3`, runs the adversarial DSP safety suite (`tools/test_dsp_safety.cpp`), verifies all VST3 interfaces, latency reporting, 81 parameters (`77` synth + `4` VST3), 6 factory programs, state serialization, audio rendering (`build/test_vst3.wav`), CPU% & GUI render benchmarks, refreshes `docs/gui_preview.png`, and packages `build/Dub-Synth-Windows-x64-VST3.zip`.

### Validation (`pluginval`)
The Windows VST3 bundle has been validated with **Tracktion `pluginval`** at maximum strictness (`--strictness-level 10`, 0 errors/warnings):

```powershell
pluginval --strictness-level 10 --validate "build/Dub Synth.vst3"
```

### macOS Universal (`arm64` + `x86_64`, VST3 + AU)
Requires **Xcode Command Line Tools** and **CMake 3.21+** (no Steinberg VST3 SDK or JUCE required):

```bash
cmake -B build-mac \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
cmake --build build-mac --config Release --parallel

# Ad-hoc sign bundles
codesign --force --deep --sign - "build-mac/Dub Synth.vst3"
codesign --force --deep --sign - "build-mac/Dub Synth.component"

# Validate VST3 & AU
./build-mac/test_vst3_mac "build-mac/Dub Synth.vst3/Contents/MacOS/Dub Synth"
cp -R "build-mac/Dub Synth.component" ~/Library/Audio/Plug-Ins/Components/
auval -v aumu Dub1 Frgy
```
