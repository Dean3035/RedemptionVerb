<div align="center">

# RedemptionVerb

**Native Chinese-UI Multi-Engine VST3 Reverb Plugin for Windows x64**  
*Built for Modern Music Production & Mixing · 4 DSP Reverb Engines × 8 Acoustic Spaces × 64 Curated Presets*

[简体中文](README.md) · [English](README_EN.md) · [User Manual (中文)](USAGE.md)

[![Release](https://img.shields.io/github/v/release/Dean3035/RedemptionVerb?label=Release&color=f5c518)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-00d8ff)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![Format](https://img.shields.io/badge/Format-VST3-00d8ff)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

[**⬇️ Download Windows 64-bit Installer (v1.0.0)**](https://github.com/Dean3035/RedemptionVerb/releases/latest)

<br>

<img src="docs/ui-preview.png" alt="RedemptionVerb Main Interface (Hall Mode)" width="100%">

</div>

---

## Overview

**RedemptionVerb** is an open-source Windows x64 VST3 reverb plugin created by **Redemption Studio (RS)**, built with **C++20 + JUCE 8** and featuring a high-contrast vector cyberpunk HUD designed specifically for native Simplified Chinese clarity.

Key design goals:
- **Unified Outer Shell, 4 Distinct DSP Engines, 8 Calibrated Spaces**: Every space mode is loudness-matched and RT60-calibrated, switching cleanly via a **20 ms click-free dual-slot cosine crossfade** for effortless auditioning.
- **Visual-First Mixing Feedback**: Live dry/wet dual-spectrum analyzer with draggable Low-Cut / High-Cut handles, an 18-column segmented LED tail-decay matrix, real-time Smart Ducking GR meter, and a vertical stereo phase correlation meter.
- **Native Chinese Workflow & Built-In Learning Tooltips**: Every knob, mode, preset, and hover status hint is written in plain, production-oriented Chinese so producers can dial in spaces quickly while understanding the underlying acoustics.

---

## Feature Mode Previews

<table>
  <tr>
    <td width="50%" align="center">
      <img src="docs/ui-preview-shimmer.png" alt="Shimmer Mode Preview" width="100%"><br>
      <sub><b>Shimmer Mode</b>: In-loop pitch shifting (+12st / +7st / Dual ±7c) with harmonic cyan LED highlights</sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/ui-preview-nonlin.png" alt="Nonlin Gated Mode Preview" width="100%"><br>
      <sub><b>Nonlin Mode</b>: Classic 80s AMS RMX16-inspired plateau reverb with a crisp 15 ms cutoff & Vintage color</sub>
    </td>
  </tr>
</table>

---

## 4 Core DSP Engines × 8 Reverb Spaces

| Core DSP Engine | Space Mode | Sonic Character | Ideal Sources |
| :--- | :--- | :--- | :--- |
| **1. Jon Dattorro Figure-8 Plate** | **Plate** | Ultra-dense transient response, smooth upper-mids, zero discrete early echoes | Lead vocals, snare drums, 80s synths |
| **2. 8-Channel Hadamard FDN**<br>*(Modern Feedback Delay Network)* | **Room** | Tight natural early reflections with realistic studio air | Drum bus glue, rap vocals, acoustic guitar, upright piano |
| | **Chamber** | Warm, dense midrange envelopment inspired by classic echo chambers | R&B / Neo-Soul vocals, Rhodes/EP, fat snares |
| | **Hall** | Lush concert-hall depth and natural spaciousness | Pop/EDM choruses, strings, electric guitar solos |
| | **Cathedral** | Massive stone-dome decay with warm high-frequency absorption | Epic strings, pipe organ, cinematic piano, risers |
| | **Space** | 4-stage ultra-dense diffusion cloud with dissolved wall boundaries | Dream-Pop / Ambient pads, shoegaze guitars, drones |
| **3. FDN + Dual-Window Hann OLA Pitch Shifter** | **Shimmer** | `+12st` / `+7st` / `Dual (±7c)` feedback harmonics + 9 kHz ear-safe low-pass | Ethereal clouds, ambient keys/guitars, breakdown lifts |
| **4. 4-Stage FIR Diffusion + 128-Tap Plateau** | **Nonlin** | Classic 80s plateau energy tail + steep 15 ms gated cutoff | 80s gated snares, punchy electronic percussion, FX hits |

---

## Highlights & Mixing Workflow

- **64 Curated Factory Presets (8 Categories × 8 Presets)**: Organized by practical track roles (Pop Vocals, Electronic Vocals & Chops, Drums & Percussion, Guitars & Strings, Piano & Keys, Synths, Ambient & Transitions, Dedicated Send/Return Bus — all `100%` wet) with dual browsing by track role or reverb type, plus full custom `.rvpreset` user preset support.
- **Interactive Dual-Spectrum & 12 / 24 / 36 dB/oct Filters**: Real-time Dry (cyan), Wet (yellow), and Filter (white) overlays; drag frequency nodes horizontally with full DAW automation support.
- **18-Column Segmented LED Tail Matrix**: Real-time scrolling decay visualization during playback, automatically switching to an animated envelope preview when idle or tweaking parameters.
- **Smart Ducking & Vertical Phase Safety Meter**: Sidechain-free internal dry-triggered ducking keeps leads upfront; vertical correlation meter (`+1` safe / `0` wide / `-1` out-of-phase warning) plus clip indicator and built-in soft limiter protect your mix.
- **3 Analog/Digital Color Modes & BPM-Synced Pre-Delay**: Switch between Clean, Warm, and Vintage character; run Pre-Delay freely in milliseconds or locked to host BPM subdivisions.
- **Quality-of-Life Engineering**:
  - Defaults to `0% Mix` on fresh insert (zero surprise coloration);
  - **15 ms click-free Bypass**, **A/B snapshot comparison** (with synced preset names/notes), and **Mix Lock** for Send/Return tracks;
  - Double-click numeric readouts for direct keyboard entry (`8.5k`, `180Hz`, `45ms`, `3.2s`, `35%`), `Shift`-drag fine control, double-click knob reset;
  - **`85% – 200%` pure-vector HiDPI UI scaling** (persisted globally), with zero UI/FFT overhead when the plugin window is closed;
  - Strictly lock-free, allocation-free, real-time safe `processBlock`.

---

## Download & Installation (Windows VST3)

### System Requirements
- **OS**: Windows 10 / Windows 11 (64-bit x64)
- **Host DAW**: Verified in Ableton Live 12; compatible with all 64-bit VST3 DAWs on Windows (Cubase, FL Studio, Reaper, Studio One, Bitwig Studio, etc.)

### Quick Install
1. Download `RedemptionVerb_v1.0.0_Win64_Setup.exe` from the [**Latest GitHub Release**](https://github.com/Dean3035/RedemptionVerb/releases/latest).
2. Close your DAW (or remove any older instance from tracks) and run the installer.
3. By default, the plugin installs to the standard Windows VST3 location:
   ```text
   C:\Program Files\Common Files\VST3\RedemptionVerb.vst3
   ```
4. Launch your DAW, rescan plugins, and load **VST3 → `RedemptionAudio` → `RedemptionVerb`**.

> **User Data & Presets** (preserved across upgrades and uninstalls):
> - User Presets: `%APPDATA%\RedemptionAudio\RedemptionVerb\UserPresets\*.rvpreset`
> - UI Scale Settings: `%APPDATA%\RedemptionAudio\RedemptionVerb\ui_settings.json`

---

## Building from Source

### Prerequisites
- Windows 10 / 11 (x64)
- **Visual Studio 2022** with the *Desktop development with C++* workload (C++20)
- **CMake** `>= 3.22`, **Ninja**, **Git**
- *(Optional)* Python 3 with `numpy` & `matplotlib` for offline DSP QA charts
- *(Optional)* Inno Setup 6 for building the Windows installer

> On first configure, CMake automatically fetches and caches pinned **JUCE `8.0.18-security`** locally under `.deps/`.

### Standard CMake Build
```powershell
git clone https://github.com/Dean3035/RedemptionVerb.git
cd RedemptionVerb

# Run from a Visual Studio 2022 x64 Native Tools Command Prompt / PowerShell:
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target RedemptionVerb_VST3
```
The compiled plugin bundle will be placed at `build\RedemptionVerb_artefacts\Release\VST3\RedemptionVerb.vst3`.

### One-Click Build, Offline QA & Packaging Scripts
```powershell
# Build Release VST3 + run full offline DSP QA suite (does not touch system VST3 dir)
powershell -ExecutionPolicy Bypass -File tools\build_and_test.ps1 -Stage v1.0

# Optional: deploy to system VST3 folder (close DAW first)
powershell -ExecutionPolicy Bypass -File tools\build_and_test.ps1 -Stage v1.0 -Deploy

# Optional: build Windows x64 Inno Setup installer into dist/
powershell -ExecutionPolicy Bypass -File tools\build_installer.ps1
```

---

## License

RedemptionVerb is released under the **GNU General Public License v3.0 (GPL-3.0)** — see [LICENSE](LICENSE) for the full text.  
This project uses JUCE 8 under the GPL-3.0 license; any redistribution or derivative work must comply with the GPL-3.0 terms (or an appropriate JUCE commercial license).

---

<div align="center">
Made with ❤️ by <b>Redemption Studio (RS)</b>
</div>
