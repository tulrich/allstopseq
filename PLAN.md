# All Stops EQ — Implementation Plan

This plan implements the spec in [ABOUT.md](ABOUT.md). Section and decision references (§3.B, D4, …) point there.

## Status (2026-10-25)
* **Done, Phases 1–4 (milestones M1 and M2, DSP only):** `dsp/` engine, 38 unit tests plus 8 golden use-case renders (`ctest`), `tools/render` and `tools/fmfit`. CI runs the DSP build and tests on macOS (universal) and Windows; the golden renders pass on Windows as well as macOS/arm64.
* **Spec revised (2026-10-25):** FOSS distribution, mono layouts, parameter ranges, listen precedence and UI scope (ABOUT.md D10–D15).
* **Phase 0 (done, milestone M0):** iPlug2 submodule with pinned SDKs (`scripts/setup-deps.sh`) and local CLAP fixes (`scripts/patches/`), plus `plugin/`, a spike that passes audio through `eeq::Engine` as AU/VST3/CLAP/app. All three layouts and the mono/stereo sidechain are declared. `auval -strict`, `pluginval` (strictness 10, AU and VST3) and `clap-validator` pass locally, and CI builds and validates the plugin on macOS and Windows. **Logic checklist (2026-10-25):** all items confirmed: sidechain selection, mono/stereo/mono→stereo layouts, Output Gain automation, meter clip latch/reset, and project save/restore. Spike B (UI performance) moves to the start of Phase 7, measured on the real analyzer and EQ graph rather than a test pattern.
* **Phase 5 (done):** `model/` library (parameter table and slot mappings, host ↔ engine conversion, versioned JSON state, presets, undo history) with 15 new tests; 10 factory presets in `presets/factory/` shared with the use-case renders (which stay byte-identical); the plugin now exposes all 186 parameters, saves/restores state, lists the factory presets in the host and applies the mono → mono rules. All validators pass (clap-validator now with no warnings). Two more iPlug2 fixes are patched locally (see Phase 0 findings).
* **Phase 6 (done):** Lookahead changes are held until the host re-reads latency (Logic/GarageBand: next transport start; `model/lookahead_gate.h`, D18); new tests sweep all 86 automatable continuous parameters at host-automation rate through the host-value path (worst HF residue −83 dB) and verify that the audio-thread path never allocates. Logic checks: layouts, sidechain, automation, state, and lookahead delay compensation.
* **Phase 7 (in progress):** 7a done: `plugin/ui/` editor with the band ribbon, band editor (fields relabel and grey per band type), EQ graph (per-band and composite curves from `model/response_curves`, ghost/live curves for dynamic bands, draggable nodes, wheel = Q, double-click adds a band), In/Out/SC meters, footer and the dynamics group panel (fields only). 7b done: detector scope per group (trigger trace vs T_eff and knee, D strip, drag to move the threshold; fed by `DynamicsGroup::TakeMeter()` through a lock-free ring) and tooltips on every dynamics field. 7c done: spectrum analyzer (Pre/Post/Pre+Post, display tilt) behind the EQ curves. Then (D19): 8 bands; no Static Dyn Group (DynRange ≠ 0 subscribes a band; default groups in pairs; state v2 migration); group tabs grey when unused and show applied gain in yellow; DYN RANGE first in the band editor. Default 8-band EQ layout (HP and LP bypassed); LP12/HP12 nodes drag Q vertically. Band Shelf type (state v3 inserts it after High Shelf; B5 defaults to 500 Hz – 2 kHz) with edge handles on the graph. Option is a per-type integer (Vowel Weighting, LP/HP Slope; state v4 folds LP24_LR/HP24_LR into LP/HP). 7d (part): preset bar (factory + user presets, prev/next, modified `*`, Save / Save As / Rename / Show Folder; the state remembers the current preset) and undo/redo wired to every UI edit (preset loads are one step). Next: listen exclusivity, Spike B timing.
* **Not done yet:**
  * Phase 1's biquad comparison in the click test (only SVF boundedness is asserted).
* **Measured (2026-11-29, `build/tools/bench`, 48 kHz, 64-sample blocks, editor closed, Apple M3):** Init and other flat layouts 0.07% of one core; typical EQ and compressor presets 0.1–0.25%; pitch/vowel tracking 0.4–0.7%; the Spectrum/Vocoder presets 0.55–0.65%; a Match band about 0.5%; the synthetic worst case (8 dynamic bands with two assignments each, 4 band-sum groups with K-weighted sidechains, 5 ms lookahead) 1.25%. Down from 0.38% (Init), 0.32% (VCA bus), 1.4% (Vocoder), 1.1% (Match) and 2.0% (2026-11-26) by (2026-11-29): both channels of every band, detector, solo and sidechain filter processed together in SIMD lanes (`F64x2`, NEON or SSE2; `StereoSvfCell`, `StereoBandProcessor`); the spectral analysis's bands paired the same way; flat bands that no group moves going idle (passing the input; they wake with a type change's crossfade, which steps less than the same move on a running band); settled still bands skipped by the control update, and no detector pass when no group runs; designs that don't initialize or copy unused cells; a cached Vocoder designer (bilinear bells below fs/6, as Match); and a fix that stopped Spectrum groups running the vowel tracker (they use the gain computer; the tracker's value was only shown as their D). Earlier (2026-11-26): a fast log2 in the detectors, vectorizable YIN partial sums, real arithmetic in the matched-filter design, inline SVF ramps, an SVF output form with one multiply-add on the input's path, linked channels computed once, and groups no band uses idling while the editor is closed. The editor (standalone, test signal playing): main thread about 9% of a core, idle about 1% (from 20% and 13%), by redrawing only what changes, caching the graph's grid and static curves in layers, batching meter and scope drawing, and a Metal pipeline cache (`scripts/patches/iplug2-metal-pipeline-cache.patch`).

Build and test:
```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build && (cd build && ctest)
tools/render/render_usecases.sh        # renders/*.wav + detector probe CSVs

scripts/setup-deps.sh                  # iPlug2 submodule, SDKs, patches
cmake -S plugin -B build-plugin -G Ninja -DCMAKE_BUILD_TYPE=Release -DEEQ_INSTALL_PLUGINS=ON
cmake --build build-plugin             # signs and installs to ~/Library/Audio/Plug-Ins
scripts/validate-plugins.sh            # auval, pluginval, clap-validator
```
(If `xcode-select -p` points at the Command Line Tools, prefix with `DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer`.)

## Guiding approach
* **DSP first, offline, test-driven.** `dsp/` is a framework-free C++20 static library with no allocation, locks or I/O on the audio path. Every DSP feature lands with unit tests and an offline render before it is wired to a UI.
* **Thin wrapper.** `plugin/` (iPlug2) only maps parameters, I/O buses, state and UI onto the `dsp/` engine.
* **One source of truth for curves.** The UI's EQ curve is computed from the same coefficient code as the audio (analytic magnitude response), never re-derived separately.
* **Thread model.** Audio thread: process only. UI thread: drawing, FFT analysis, response curves. Communication: atomics for parameters, lock-free SPSC FIFOs for meter, analyzer and trigger data.

## Style

Use Google C++ style guide (two space indents, Google naming conventions, 80-column
line limit, etc.)

* Formatting: `.clang-format` at the repo root (`BasedOnStyle: Google`); run `clang-format -i` on changed files (Xcode ships one at `$(xcrun -f clang-format)`).
* Files: `lowercase_with_underscores.h` / `.cc`, tests as `*_test.cc`, `#define` include guards (`ALLSTOPSEQ_<PATH>_H_`), includes written from the repo root (`"dsp/svf/svf.h"`).
* Names: `PascalCase` types and functions, `snake_case` variables and struct fields, `trailing_underscore_` class members, `kConstant` constants and enumerators; cheap accessors are named like variables (`latency_samples()`). No `using namespace`.
* Exceptions: overrides of iPlug2 virtuals keep iPlug2's names (`ProcessBlock`, `OnIdle`, `Draw`, …), iPlug2-defined members keep theirs (`mLayoutFunc`, `mRECT`), and `plugin/config.h` and `plugin/resources/` follow iPlug2's conventions. Use-case JSON keys stay camelCase (data format).

## Repository layout
```
dsp/                 framework-free engine (C++20)
  svf/               ZDF SVF cell, coefficient design, response evaluation
  bands/             band types, polymorphic band slot
  dynamics/          sidechain conditioning, detector, gain computer, ballistics
  engine/            chain, groups, routing/output modes, parameter snapshot
model/               framework-free plugin model: parameter table, slot mappings,
                     state, presets, undo history (depends on dsp/, nlohmann_json)
tests/               unit + property tests (Catch2), golden renders
tools/
  render/            CLI: wav in + param JSON → wav out (+ CSV of D_m, trigger)
  plot/              scripts to plot magnitude responses / envelopes (Python, dev only)
plugin/              iPlug2 project: maps model/ onto iPlug2 params, I/O, state
  ui/                IGraphics controls and layout
presets/factory/     factory presets (JSON, embedded at build time; also used by
                     the use-case renders)
scripts/             dependency setup, plugin validation, iPlug2 patches
.github/workflows/   CI
```

## Phase 0 — Foundations & spikes (de-risk first)
1. **Toolchain:** CMake (C++20) for `dsp/`, `tests/` and `tools/`; Catch2 via FetchContent. Add a pinned iPlug2 git submodule; build the plugin with iPlug2's project setup (evaluate its CMake support vs. its Xcode/VS project templates and pick one).
2. **Spike A (formats):** iPlug2 "hello gain" plugin with a sidechain input, built as AU, VST3 and CLAP on macOS (universal) and as VST3 and CLAP on Windows (CI only). Declare the stereo → stereo, mono → stereo and mono → mono layouts, each with a mono or stereo sidechain (D10). In Logic, verify that all three layouts are offered on the right track types and that the sidechain menu works. Confirm the state of iPlug2's CLAP support; if it falls short, fall back to clap-wrapper over the VST3 build. Optionally check VST3/CLAP sidechain routing in Reaper's free evaluation on macOS (D12).
3. **Spike B (UI):** IGraphics with NanoVG (D15): HiDPI and scaling, plus a 60 fps analyzer test at 960×560. Switch to Skia only if NanoVG can't meet that.
4. **CI:** GitHub Actions matrix (macos-latest universal, windows-latest), running the build, unit tests, `pluginval` (VST3), `auval` (macOS) and `clap-validator`. Builds are ad-hoc signed on macOS (D11). Upload the plugin bundles as workflow artifacts.

**Exit:** gain plugin loads in Logic in every layout, passes the validators on both platforms, and CI is green.

**Manual Logic checklist (Spike A):**
1. Logic finds "tulrich: All Stops EQ" under Audio Units → tulrich (if not, `killall -9 AudioComponentRegistrar` and restart Logic).
2. It can be inserted on a mono track (mono → mono and mono → stereo variants offered) and on a stereo track, and the layout readout in the UI matches.
3. The sidechain menu in the plugin header lists tracks/buses. With a sidechain selected, the Sidechain meters move; with "None", they stay at zero (the spike zeroes Logic's duplicate-main-input quirk).
4. Audio passes unchanged at 0 dB Output Gain, and Output Gain automation works. The In/SC/Out meters track the signal; pushing Output Gain past 0 dBFS latches the Out readout red until it's clicked or playback restarts.
5. Save, close and reopen the project: the Output Gain value is restored.

**Phase 0 findings:**
* iPlug2 now ships CMake support, CLAP and a sidechain example; the CMake build is used (no Xcode/VS project files).
* Three iPlug2 CLAP bugs are patched locally (`scripts/patches/iplug2-clap-fixes.patch`): wrong main-port flags in `audio-ports-config`, no parameter-value rescan after state load, and `latency_changed` called outside `activate()`. The latency fix matters for Lookahead in Phase 6. Phase 5 added two CLAP fixes (state saved through streams that accept partial writes; stepped-parameter text rounds the value) and `scripts/patches/iplug2-param-parse-func.patch`, which adds `IParam::SetParseFunc` so slot parameters can parse their own display text. Phase 7 added `scripts/patches/iplug2-process-while-bypassed.patch`: an opt-in `SetProcessWhileBypassed()` so host bypass (AU `BypassEffect`, VST3 bypass parameter) keeps calling `ProcessBlock()` and doesn't reset the AU; the plugin then crossfades (4 ms) instead of hard-switching to pass-through, and fades in from dry after a reset. Upstream status (2026-11-04; fork github.com/tulrich/iPlug2): iPlug2/iPlug2#1434 (CLAP latency only from `activate()`), #1436 (CLAP rescan after state load), #1438 (`IParam::SetParseFunc`) and #1440 (macOS Escape cancels text entry, patch `iplug2-text-entry-escape.patch`) are open. Already covered by other people's open PRs: #1391 (stateSave short writes), #1431 (audio-ports-config main ports), #1392 (stepped-parameter display rounding). Not proposed: process-while-bypassed, since the maintainer declined that design in #714. Drop each local patch when its fix lands upstream.
* CLAP SDK and clap-helpers are pinned to `main` commits, because current clap-helpers needs draft extensions newer than CLAP 1.2.x.
* `pluginval` on the AU warns that disabling the sidechain bus fails; harmless for Logic.
* `clap-validator` warns that random bytes load as state; Phase 5's versioned state fixes this. `auval` warns that the preset name isn't retained in class data; also Phase 5 (state chunks).

## Phase 1 — Filter core (§3.A)
1. `SvfCell`: Simper/Zavalishin TPT SVF with outputs (LP, BP, HP) and mix weights for each shape (Peak, Low/High Shelf, LP12, HP12, Notch, BP). Use the standard Cytomic shelf/bell gain mappings ($A = 10^{\text{dB}/40}$).
2. Coefficient designer: frequency/Q/gain → (g, k, mix weights), with algebraic Q-prewarp near Nyquist.
3. `analyticResponse(f)` for each cell and cascade, evaluated in the z-domain from the same coefficients.
4. Control-rate scheme: 16-sample sub-blocks, dirty epsilon, linear interpolation of g/k/mix across the sub-block.
5. Denormal protection (FTZ/DAZ scope guard plus a tiny DC offset where needed).

**Tests:**
* Impulse-response FFT matches `analyticResponse` within 0.01 dB (20 Hz–0.45 fs) at 44.1, 48, 96 and 192 kHz.
* Bell/shelf gain at center and plateau within ±0.05 dB.
* Click test: sweep cutoff 20 Hz→20 kHz in 50 ms on a sine; energy above the expected spectrum stays below a threshold. Compare against a reference biquad to prove the benefit.
* No NaN/Inf/denormals after 10 s of silence following full-scale noise.

## Phase 2 — Band types (§3.A, §3.C)
1. LP24_LR / HP24_LR (2× Butterworth SVF). Test: LP+HP magnitude flat within 0.01 dB, phase equals the 2nd-order all-pass.
2. Tilt (inverse shelves around f0). Test: target dB/oct slope, 0 dB at f0.
3. K-Weighting. Test: matches BS.1770 reference response within 0.1 dB, 20 Hz–20 kHz, at all supported sample rates. (2026-11-16: no longer a band type; the group SC filter keeps it, and the factory preset *K-Weighting (BS.1770)* builds it from an HP and a High Shelf.)
4. Fletcher-Munson: offline fit (tools/) of the 3-cell cascade to ISO 226:2003 contour differences for several phon deltas. Store fitted parameters as a small table interpolated by Phon Delta, with 0 dB at 1 kHz enforced. Test: fit error report; 1 kHz anchor within 0.1 dB.
5. Vowel: morph table, log-frequency interpolation, Tract Scale, Natural/Flat weighting, fixed Qs. Test: formant centers land within 1% for each anchor and intermediate morph value.
6. `BandSlot`: polymorphic wrapper (a variant/switch, no virtual calls per sample) with up to 4 cells. Changing type resets state smoothly by crossfading 16–64 samples between old and new configuration to avoid clicks.
7. Vintage types, after the classic passive program EQ (user request, 2026-11-01; done; renamed from "Pultec" on 2026-11-02 to stay clear of the trademark). Shaped after published curves rather than fitted to measurements; fitting offline (like Fletcher-Munson) is worth doing if measurements turn up.
   - **Vintage Low:** X = frequency (20–200 Hz, continuous), Y = boost, Z = attenuation. Resonant boost shelf at the frequency, broad attenuation shelf five times higher: the bump below, the dip above.
   - **Vintage High:** X = boost frequency (2–20 kHz), Y = boost, Z = attenuation, Option = Atten Sel (5 / 10 / 20 kHz). Bandwidth is fixed (broad, Q 0.7); a Peak band covers sharper boosts. kNumOptions grew to 3; options beyond a type's choices are clamped when building engine params.
   - Global Scale scales both Boost and Atten; a Gain target moves the Boost. Tests: shapes at the documented points, Atten Sel placement, scaling, preset round-trip.
8. Workhorse additions (user request, 2026-11-18; done). LP/HP slopes 6, 12, 18, 24 (LR), 36 and 48 dB/oct (Butterworth, the band's Q on the sharpest cell); Peak Q Mode `Proportional` (Q doubles every 12 dB of gain, set Q at 6 dB); analog-matched bells and shelves (Vicanek 2016; high shelf as G / low shelf; shelves above Q 2 stay bilinear). Tests: slopes and −3 dB points, resonance, proportional widths, error against the analog prototypes near Nyquist, cuts mirroring boosts, stability sweep.
9. Comparison aids (user request, 2026-11-18; done). Sidechain spectrum on the graph (amber trace, `SC` toggle in the footer); A/B compare in the preset bar (two slots, each with its own preset name and undo history; saved in the state's optional `compare` object; a state without one, such as a host preset, loads into the active slot); Gain Match (`dsp/engine/gain_match.h`), revised after the user's first try (2026-11-18): a one-shot K-weighted in/out measurement over 3 s of counted audio (not silence, Bypass or a listen mode) that moves Output Gain by the difference as one undo step, instead of a continuous unsaved output trim. Tests: measurement accuracy and length, held and silent audio, cancel; state round-trip with and without the comparison. Checked in Logic (2026-11-18): the SC trace, A/B and the first Gain Match.
10. Visual makeover for v1 (user request, 2026-11-18; first pass done): Output Gain ±12 dB; text sizes as theme constants with an 11 pt floor (`theme::kSmall`, `kValue`, `kName`); the routing map loses the ROUTING title, the target/range labels and the legend, its heads narrow to G*n* plus the detect initial, and the panel narrows (29% of the width, 280–350 px), giving the graph the width; the level meters' scale is unlabeled ticks; the footer status line is gone; the detector scope drops its axis extents and the D readout (in the group header). Next: the user's look, then further trims.
11. Match band type (user request, 2026-11-26; done). A band that imposes a loaded frequency response, for speaker/room correction and tonal matching. Chosen over true convolution (cab sim): convolution would need block FFT processing, cost more than the rest of the plugin (1–3% of a core per 100 ms stereo IR), and only take a dry/wet control from the dynamics, with the phase ripple that ruled out a global mix. Match keeps the minimum-phase SVF engine and the IR's smoothed magnitude, and loses its time-domain detail (cone breakup, comb fizz).
    - **Loading** (`model/match_curve`): an IR (WAV; mono or the mid of stereo; the WAV reader moved from tools/ to `model/wav.h` and checks its bounds) or a measurement text file (frequency, dB pairs; headers skipped; `.txt`, `.frd`, `.csv`). Smoothed to 1/6 octave (power average over each point's 1/6 octave) at 61 points from 20 Hz, normalized to a 0 dB mean over 200 Hz – 2 kHz, rounded to 0.01 dB, and stored with the band (`EngineParams::match`, a `MatchCurve` per band whatever its type): in the state (`"match"`, also per A/B slot), presets (the band's `"match"`) and band copy/paste (All and Shape), never as a path. Load Inverted turns a measurement into its correction. Loading or clearing a curve isn't an undo step.
    - **Learn and Invert** (user request, 2026-11-29): the Curve menu learns a curve from audio, with the editor open (`SpectrumAverage` in `model/match_curve`: 16384-point Hann frames, half overlapped, frames under −70 dB skipped, smoothed and normalized as a loaded curve; `MatchDifference`). From Sidechain (SC as reference, input as source, at once) or in two steps (Learn Reference, held process-wide like the clipboard, then Learn Source); the curve updates each second; Stop keeps it, Cancel restores it. Invert is now a toggle on the loaded curve (`MatchCurve::inverted`, saved as `"inverted": true`) instead of Load Inverted. Tests: the learned curve of noise against lowpassed noise is the filter within 0.75 dB, 40 Hz – 16 kHz; silence doesn't count; invert round-trips and persists.
    - **Synthesis** (`dsp/bands/match`): 61 bells 1/6 octave apart and 1/3 octave wide (`kMaxBandCells` is now 61). `FitMatch` (Gauss-Newton least squares over the centers and three points between each, small ridge, about 5 ms) finds the gains when a curve is loaded; a fitting prototype compared widths: 1/6-octave-wide bells left 0.4–0.8 dB RMS on smooth curves, 1/3-octave ones 0.02–0.1 dB. No end shelves: outside 20 Hz – 20 kHz the response returns to flat. `MatchDesigner` caches what depends on the shift and redesigns only bells whose gain moved; bells below fs/6 are bilinear from cached g and prewarped Q, the rest analog-matched.
    - **Parameters:** X = Shift (0.5–2×), Y = Amount (−100 … +200%, 100% at the default 0.5), Z = Max Boost (0–30 dB): the scaled target's excess over Z comes off the gains through the fit linearized at flat gains (a 61×61 operator built once), since clamping each bell doesn't clamp the sum of overlapping bells. Global Scale scales the Amount. Dyn targets: Shape moves the Amount (%; Connect sets −100%), Freq the Shift, Gain the band's level. One design for both channels, from the mean of their controls. The graph draws the target as dots behind the fitted curve for the selected band.
    - **Tests** (`tests/match_test.cc`): fit error on flat, tilt and small-speaker curves (under 0.3 dB RMS, 1 dB max, 30 Hz – 16 kHz, digital response at 48 kHz); an IR rendered from a Peak and a low shelf loads back within 0.3 dB RMS; Amount, inversion, Shift, Max Boost (peak within 1 dB of Z) and level; the designer's dirty-checking; text parsing and normalization; WAV loading, junk files; the engine (flat without a curve, sine gains, a Shape assignment flattening it); JSON, state, A/B, user preset and clipboard round trips.
    - **Cost:** about 1.1% of an M3 core per Match band. It was 3.4% at first: a 61-cell cascade is bound by each cell's latency. `SvfCell::Process` now computes the output as d·x plus a part from the state alone (algebraically the same), so the input's path through each cell is one multiply-add; that also took the Vocoder presets from 1.8% to 1.4% and the worst case from 2.0% to 1.7%.
    - **To check in Logic:** the file dialog from the AUv3's out-of-process view (sandboxed; the extension has the user-selected files entitlement).
## Phase 3 — Chain, routing & output modes (§3.D)
1. Series chain of 10 slots with per-band Bypass and Chan (Stereo/L/R/Mid/Side via M/S encode/decode around the band).
2. Split: bands 1–4 pick the split side, bands 5–8 shape the residual (x − split, or the LR complement of a lone crossover band). Replaced the original per-band taps (delta / split / LR crossover) in November 2026.
3. Output modes: Normal, Split L/R (mono-sum input), Split, Residual.
4. Delta listen, band Solo (detector filter), global Bypass (crossfaded), Output Gain.

**Tests (property-based, random parameter sets):**
* Recombination identities from §3.D hold within 1e-5 (split side + residual = input with bands 5–8 flat; the residual is bands 5–8 applied to x − split; a lone LR band sums to the LR all-pass).
* Split L/R carries the split side and residual of the mono-summed input.
* Bypassed band equals the identity bit-exactly.

## Phase 4 — Dynamics engine (§3.B)
1. Sidechain conditioning: input selector, group SC filter, $x^2$, Link blend.
2. Layer 1: sigA (τ = 1 ms) and sigB (RMS Window) one-pole smoothers on power, then dB with a −70 dB floor.
3. α trigger and $T_{\text{eff}} = (1-\alpha)\,\text{Threshold} + \alpha\,\text{Rise}$; knee ramp; Above/Below mode.
4. Ballistics: attack / hold / release on the normalized scalar → $D_m$.
5. Per-band modulation for Gain (dB), Freq (oct) and Morph targets, with Global Scale and clamping. Modulation is evaluated at control rate and flows through the same interpolation as static changes.
6. Detector filters per band type, and the "Internal Band-Sum" path computed from the dry input (feed-forward guarantee).
7. Lookahead: an audio-path delay line (preallocated for 10 ms at the maximum sample rate) applied to the chain input and the dry, delta and bypass paths; detectors read the undelayed signals. The engine exposes `latencySamples()`.

**Tests:**
* α=0 on a stepped sine: trigger tracks level within 0.1 dB after settling.
* α=1 on a steady sine at −40 and −6 dBFS: trigger ≈ 0 dB at both. Transient bursts at different levels give the same peak trigger within 1 dB.
* Ballistics: measured attack/release times within 5% of setting; hold behaves as specified.
* Feed-forward: a boosting band subscribed to Internal Band-Sum cannot latch (bounded output over a 60 s noise render).
* Lookahead: with L ms, output equals the L-delayed output of the zero-lookahead engine fed the same sidechain advanced by L (within tolerance); a static configuration is exactly an L-sample delay of the 0 ms result; bypass and delta stay time-aligned; `latencySamples()` matches.
* Resonant sweep stress (touch-wah): Peak `+12 dB`, `Q = 6`, with Freq driven 20 Hz→0.45 fs by a 0–1 square-wave $D_m$ at attack 0.5 ms. Output stays bounded with no NaN, and the Vowel morph sweep across 0→4 gives continuous formant centers (no jumps at anchor boundaries).
* Use-case renders via `tools/render`: snare split, bass crossover, F-M loudness, vowel carving, dynamic HP, touch-wah (Peak + Vowel morph). Listen-check and save as golden files with tolerance-based regression comparison.

## Phase 5 — Parameters, state & presets (§3.E)
1. Parameter table (single declarative list, from the ranges table in ABOUT.md §3.E) generating iPlug2 params with IDs, ranges, skew, units and display formatters. X/Y/Z and DynRange are normalized host parameters, mapped to physical units per band type and per `Dyn Target` (D14); their display text and units follow the type. Tests: each mapping round-trips, and changing type keeps the normalized value.
2. Lock-free parameter snapshot to the engine each block; type and group changes are handled without allocation.
3. Engine: a mono mode for the mono → mono layout (`Split L/R` plays the split side plus the residual; `Chan` and `Link` ignored), plus a mono sidechain copied to both detector channels. Implemented as parameter rules over the stereo engine fed dual-mono (D17); processing only one channel is a Phase 8 optimization. Tests: mono → mono output equals the left channel of the stereo engine fed a dual-mono signal with every `Chan` set to `Stereo`.
4. State serialization with version field and migration hooks; round-trip tests.
5. Factory presets covering the six use cases (touch-wah ships as two presets: Peak and Vowel) plus basic EQ starting points. User presets are saved as files in a per-user folder (preset JSON format; the in-plugin menu comes in Phase 7).
5a. Preset menu folders and band slots (2026-11-27). Done: factory presets carry a `category` (the menu's submenus: EQ, Compressors, Gates & De-Essers, Dynamic EQ, Sidechain Carving, Wah & Filter FX, Talk Box & Vocoder, Pitch Tracking, Splits) and user preset subfolders (one level) are submenus too. Each preset's bands moved to the default layout's matching slot (shelves 2 and 7, bells 3–4 and 6, broadband 5, HP 1), so the bypassed default bands around them make sense. New: classic compressor presets (VCA bus, FET vocal and all-buttons, opto with two-stage release, vari-mu, peak limiter, upward, multiband bus, sidechain pump) and a downward expander, with tests of their ratios (ABOUT.md §2 item 14).
5b. Ratio (2026-11-27, D20). Done: groups gained Ratio (1:1 – ∞:1) and Span, Knee became a soft knee (default 6 dB), Gain-target bands follow the ratio up to their Dyn Range with their own attack/hold/release smoothing (per control block), and Attack follows a rising level in either Mode. Presets rewritten with plain settings (4:1 at −20 dB, ∞:1 gates and limiters); sweep presets (wahs, Dynamic High-Pass) render the same with Span in place of the old knee window (identically before their thresholds were rounded to a quarter dB). Seven use-case goldens regenerated (within 0.2 dB except Snare Split's attack tail, about 1.5 dB, and Dynamic Loudness, a new ∞:1 curve).
5c. Ratio follow-ups (2026-11-27). Done: the Dyn cards label a Gain target's range MAX and the others' AMOUNT, and mark "(max)" when the Max is limiting; the graph's A/B handles reach their group (scroll: Ratio or Span; Option-scroll: Knee; Option-drag: Threshold) with a hover hint, and a readout beside the pointer shows the values being dragged or scrolled; levels always show two decimals. Tried by hand in Logic (2026-12-13).
6. Undo/redo model: a bounded history of parameter edits made in the plugin UI (a drag counts as one step), kept on the UI thread. Host automation changes are not recorded. (Model done; wired to the UI in Phase 7.)

## Phase 6 — Plugin integration
1. I/O config: the three layouts from D10, each with a mono or stereo sidechain. Report latency from `latencySamples()` (0 by default), and update it when Lookahead or the sample rate changes; verify plugin delay compensation in Logic (including that a lookahead change takes effect after a transport restart). **Verified 2026-10-26:** a null test against an unprocessed copy breaks when Lookahead changes during playback and nulls again after stop/restart, so Logic picks up the new latency on transport restart. The plugin reports the new latency the moment the control moves (confirmed with the UI readout).
2. Per-format checks: AU with `auval` and manually in Logic; VST3 with `pluginval` and CLAP with `clap-validator`, in CI on macOS and Windows (D12).
3. Automation smoothness under Logic automation of every continuous parameter, plus an offline test that sweeps each normalized parameter at audio rate through the wrapper's parameter path.

## Phase 7 — UI (§4)
1. Layout skeleton at 960×560 with scaling (Spike B: confirm 60 fps for the analyzer and EQ graph at Retina scale with a debug-only frame timer); fixed slots; 35% opacity for inactive controls.
2. Band ribbon (selection, type, active state) and band editor row (type-specific X/Y/Z labels and units).
3. EQ graph: log-frequency grid, composite curve and per-band fills from `analyticResponse`, draggable nodes (drag = freq/gain, wheel = Q), plus the dynamic range shown as a ghost curve at $D_m = 1$ and a live curve at the current $D_m$.
4. Analyzer: Pre/Post/Pre+Post, FFT on the UI thread fed by a lock-free FIFO, display tilt.
5. Dynamics group panel: source and sidechain, detector and continuum, trigger meter with draggable threshold handle (showing Trigger vs $T_{\text{eff}}$), ballistics, `Grp Out` readout of $D_m$ in %.
6. Band editor `NOW` readout (the band's current dynamic offset in dB, oct or morph units); input and output level meters per ABOUT.md §4, using `plugin/ui/level_meter.h` (built during Phase 0; the audio thread only publishes per-block peaks through atomics, and ballistics run on the UI thread).
7. Graph node rules from ABOUT.md §4 (F-M pinned at 1 kHz, Vowel drags Morph/Gain, no node for K-Weight).
8. Global footer: Output Mode, Lookahead, Scale, Δ, Bypass. The preset bar (factory + user, save/rename) and Undo/Redo sit above the dynamics panel (done).
9. Listen exclusivity (D13): enabling SC Listen clears band Solos and vice versa; only one group's SC Listen at a time. Split output modes greyed in mono → mono.
10. UI polish (user wish list, 2026-10-27). Plan agreed 2026-10-30: (1) quick wins, (2) an HTML mockup of the layout, routing matrix and assignment cards, iterated with the user, (3) build the chosen layout, (4) band multi-select and copy/paste, (5) dials if they earn their place in the mockup. Mockup direction approved (2026-11-01; claude.ai Design canvas): the general layout and responsive tiers, plus a subway-map routing view in place of the grid. Three source lines on top (Input, Band Sum, Sidechain; dashed when no sidechain is connected) feed each group's vertical track through filleted junctions; click a crossing to change a group's source. Bands are rows with stacked Dyn A/B ports; each assignment is a line in the band's color that leaves the group track with a rounded corner and ends in an arrowhead at the port (filled = A, hollow = B), with a target/range label (`G−6`). Click an empty crossing to connect, a joined one to select band and group. Plus a two-column band type menu (from the selected ribbon cell or the strip's type button) and a larger ribbon power target. Built (2026-11-01; checked in Logic): resizable window (default 1200 x 720, later 1000 x 580; min 360 x 220; corner resize, size kept across reopen) with the four tiers computed in `model/editor_layout.cc` (unit-tested for fit and overlap), the routing map (`plugin/ui/routing_map.h`), the band strip with X/Y/Z and Range dials and Dyn A/B cards, foldable group sections with least-recently-opened auto-fold, the compact drawer, the small-tier band label, ribbon power dots and type menu. This also covers step (5): the dials are in. (4) Band multi-select and copy/paste: done (2026-11-01): ribbon Shift/Command-click selection, context menu (Copy, Paste All / Shape / Dynamics, Bypass, Turn Off, Select All), Command-C/V, one undo step per paste, a process-wide clipboard (`model/band_clipboard`). Layout revision after the user's first look in Logic (2026-11-02): smaller default (1000 x 580); left-to-right signal flow, with the dynamics panel (and the compact drawer's tab) on the left and the EQ on the right; the ribbon spans the graph and shows icons only; smaller dials; the routing map pivoted to band columns and group rows; a visible resize grip (the old one was nearly transparent). The standalone app's `--screenshot` flag (with `EEQ_EDITOR_SIZE`, `EEQ_PRESET` and `EEQ_DRAWER_OPEN` in the APP build) now lets the UI be checked at any size without a host. Host resizes: `scripts/patches/iplug2-resize.patch` makes iPlug2's Mac view follow host-driven frame changes (edge dragging in Logic) and measures corner drags in screen coordinates, which stops the size oscillating when the host moves the view as the window grows; the editor also keeps the background control covering the window (uncleared areas showed magenta). Corner dragging confirmed in Logic (2026-11-04); upstream as iPlug2/iPlug2#1442. Window-border dragging does not work in Logic: it only passes border drags to its own plug-ins and AUv3, not to third-party AUv2, so the host-resize half (branch `mac-host-resize` on the fork) isn't proposed upstream; it stays in the local patch for hosts that do resize the view. An AUv3 build would be the way to get border resizing in Logic. AUv3 spike (2026-11-10): `cmake -S plugin -B build-auv3 -DEEQ_AUV3=ON` embeds an AUv3 app extension (separate component `aufx AsE3 Tulr`, "All Stops EQ (AUv3)", so it sits beside the AUv2) in the standalone app, ad-hoc signed and sandboxed. To install: copy `build-auv3/out/AllStopsEQ.app` to ~/Applications and launch it once so macOS registers the extension. It has no corner grip, since AUv3 hosts ignore size requests from the plug-in; the host resizes it. `scripts/patches/iplug2-auv3.patch` fixes iPlug2's AUv3 wrapper: every input bus is attached (it only used bus 0, so no sidechain) and an unconnected sidechain no longer fails the render; latency changes are reported to the host (KVO on `latency`); host bypass (`shouldBypassEffect`) is honoured, including process-while-bypassed; the first factory preset loads at once instead of from a deferred main-queue block that would overwrite a state restored right after instantiation; an output-connection call that cleared input channels by mistake. `auval -v aufx AsE3 Tulr` passes, and `scripts/auhost.swift` (an in-process offline host) checks render, latency, bypass and state. Checked in Logic (2026-12-13): border resizing, the sidechain menu, text entry and fine drags in the out-of-process view. Still to check: where user presets land in the sandbox. Next: stack editing (relative edits across the selection) if still wanted.
    * **Responsive layout (user decision, 2026-10-30).** A bigger default is fine, but as the window shrinks the UI drops or slides away panels, down to a minimum size that shows only the EQ graph, small, with draggable nodes.
    * Output Gain as a vertical slider beside the EQ graph, like Logic's stock EQ. Done (fader right of the output meter).
    * 0.25 dB detents on most dB parameters (0.1 dB steps are too fine to land on; 0.5 dB was too coarse), with slower mouse response on those so a specific detent is easy to dial in. Done (ABOUT.md §4, Detents).
    * Dials for most parameters.
    * Icons for band types, and elsewhere where they help. Band type icons in the ribbon done.
    * Band ribbon: one click toggles a band on/off; Control-click (or click and hold) opens the type menu.
    * EQ graph modifiers: Command-drag on a node adjusts Gain only; other modifiers adjust other band params (to be assigned).
    * **Design challenge: make band ↔ group associations obvious at a glance.** Today the routing is invisible unless you open each band's Dyn rows and each group's panel. One easy mistake: a vowel-boost patch did nothing because its Level group was still on External Sidechain. The display should answer these without clicking:
      - Which groups drive this band, through which target (Gain/Freq/Morph), by how much, and in which direction?
      - Which bands does this group drive?
      - What does each group listen to (Input: Internal Dry, Band Sum, External SC, …) and how does it detect (Level / Vowel / Pitch)?
      - Is a group actually producing anything right now? Show live D, and flag silent sources, e.g. External SC selected with no sidechain connected.
      - Which combinations probably don't make sense, e.g. a Gain target on a Pitch group, or a Freq target on a Vowel group?

      Ideas to explore:
      - A color per group, reused on the group tabs, on the band nodes in the graph (a ring or tick per assignment), on the ribbon and in the Dyn rows.
      - Group tabs that carry a summary ("G2 Level · Dry", "G1 Vowel · SC") and a live D bar.
      - Hovering a group highlights its bands, and hovering a band highlights its groups.
      - A compact routing matrix (bands × groups, cells showing target and range), possibly as an alternate view of the dynamics panel.
      - Patch-cable lines between group tabs and graph nodes while a modifier is held.
      - Dragging a group chip onto a node to create an assignment.
      - A small patch bay (user idea, 2026-10-29): bands on one side, groups on the other, joined by curved wires drawn like patch cables (color = band, thickness or label = range, style = target; Dyn A and Dyn B as separate jacks). Drag from a band jack to a group jack to patch, drag off to unpatch. The same data could also be an 8 x 4 (or 16 x 4 with Dyn A/B rows) matrix, with lines or filled cells showing the connections; the wires read better at a glance, the matrix is more compact and easier to click.

      Wants real design effort (mockups, trying it on the Vocal Vowel Carve and drum band-shelf use cases) before any implementation. It also bears on the layout of the Dyn B row, which is a stopgap.
    * **Stack editing (user idea, 2026-10-29).** Holding a modifier shows all the bands as a faint stack of layers, one per band, in a sort of isometric projection over the band editor or graph. Any control you grab then moves the same control on every band in the stack, e.g. trim the Dyn Range of all eight Harmonic EQ bands at once. Changes are relative, so each band keeps its offset. Questions to settle:
      - Which bands join: all of them, only active ones (not Off or bypassed), only those of the same type, or only those on the same group? A per-band include toggle could be shown in the stack.
      - Whether the stack can be drawn legibly at 960 x 560, or whether a simpler cue does the job (all fields tinted, plus "x8" on the grabbed control).
      - How values clamp at their range limits, and whether the whole move is one undo step (it should be).
      - Copying settings between bands (user idea, 2026-10-29): select some of a band's controls (lasso them, or Shift-click / drag-select in the conventional way), then in the stack view Option-drag the selection onto other layers to copy those values there, e.g. B1's dynamics settings onto B2 and B3. Simpler fallbacks: band copy/paste of all settings or chosen sections (Type & shape, Dyn A, Dyn B, routing) from the ribbon's context menu, and Option-drag of one ribbon cell onto another. Copying should be one undo step. (ABOUT.md D15 left band copy/paste out of v1; revisit.)
      - Related: the global SCALE multiplies every band's Dyn A and Dyn B range. That covers "overall amount" for gain-only setups, but in Harmonic EQ it also scales the pitch-following Freq range (+8 oct), which detunes the bands. Decided (2026-10-30): keep SCALE as is and warn. Superseded (2026-11-01): SCALE is now a gain scale (FabFilter Pro-Q style): it multiplies static gains and Gain-target ranges but not Freq or Morph, so tracking can't detune and the warning is gone (done). It also serves as the EQ's blend; a dry/wet mix was considered and dropped, since summing a minimum-phase EQ with the dry signal gives phase ripple rather than half the curve.
, edge handles, Morph target = width, state v3). Option is now generic (state v4: LP24_LR/HP24_LR folded into LP/HP with a Slope option); a Band Shelf transition slope could use it later.

## Phase 8 — Performance, QA & release
1. **CPU budget:** worst case (8 bands × 4 cells, 4 groups, stereo, 48 kHz, 64-sample buffers) under 2% of one Apple M1 core. Profile and optimize (SIMD across stereo channels) only if the budget is missed.
2. Edge cases: buffer size 1 and odd sizes, sample-rate changes, silence and DC, extreme parameters, rapid type switching.
3. Host testing: manual in Logic on macOS (all layouts, sidechain, lookahead/PDC, automation, presets, state recall across project reloads). VST3 and CLAP rely on the validators in CI; Windows has no manual testing.
4. Packaging (D11): macOS releases are built locally with `scripts/release-mac.sh` (universal; Developer ID–signed, notarized `.pkg` with the app + AUv3, AUv2, VST3 and CLAP), then attached to a GitHub Release with `gh release create`. Signing stays off CI, so no certificates live on GitHub. **v0.1.0 (2026-12-06):** first public pre-release, macOS only. **v0.2.0 (2026-12-13):** second pre-release, the first as All Stops EQ (touch-sized editor, routing map, Detect modes, assignment checker, harmonic tracking aids); it keeps the beta diagnostics log on (README). Still to do: a Windows VST3/CLAP zip (from the CI build, unsigned, so SmartScreen will warn) once it has been tried on Windows; a user manual derived from ABOUT.md.

## Milestones
| Milestone | Contents | Demo |
| :--- | :--- | :--- |
| M0 | Phase 0 | Gain plugin with sidechain loads in Logic in all layouts; validators and CI green |
| M1 | Phases 1–3 | Offline renders of a static 10-band EQ with taps and output modes |
| M2 | Phase 4 | Offline renders of all six use cases |
| M3 | Phases 5–6 | Usable plugin with a generic UI in Logic; VST3/CLAP pass validators |
| M4 | Phase 7 | Full custom UI |
| M5 | Phase 8 | Release candidate |

## Risks
* **iPlug2 CLAP / sidechain maturity in specific hosts:** de-risked in Spike A; fallback is clap-wrapper.
* **Fletcher-Munson fit quality with only 3 cells:** if the fit error is too high, allow a 4th cell (the slot already supports 4).
* **Narrow dynamic vowel notches can modulate audibly ("zipper" or AM sidebands) at fast attack times:** mitigate with a minimum effective attack per band type, validated by listening tests.
* **Parameter count (~200):** check host automation-list usability; group names by band/group prefix.
* **Unsigned builds:** solved on macOS (Developer ID, notarized `.pkg`, 2026-12). Windows builds would still be unsigned, and SmartScreen warns on those.
* **No manual testing outside Logic:** VST3/CLAP sidechain and layout behavior in other hosts is covered only by validators. Rely on user bug reports after release, and consider Reaper's free evaluation on macOS.

## Open items (not blocking M0–M2)
* Parameter names may be revisited. Logic sorts its automation menu alphabetically, so ID order only shows in its generic Controls view and in other hosts; numbered names were considered and rejected.
* Whether to expose `sigA` τ (D5) after listening tests.
* Formant Q values and F-M presence-bell center (tuning).
* Post-v1: multi-output buses for VST3/CLAP hosts, an instrument variant for Logic multi-out, formant tracking.
* Tracking detectors (user idea, 2026-10-27): **done** as group `Detect` = Vowel / Pitch (`dsp/dynamics/tracker.h`, ABOUT.md 3.B). A second Dyn assignment per band (Dyn B) is done too, in a fourth band-editor row for now (to be laid out properly in the UI polish pass); factory preset *Vocal Vowel Carve (SC)*.
* Comb band type (user request, 2026-11-16): **done** (All / Odd / Even harmonics, 15 ms delay glide; presets *Harmonic Resonator (Pitch)* and *Tonal-Noise Split*; ABOUT.md use case 9). Later:
  - More harmonic patterns: removing every Nth harmonic (N = 3, 4, ...) gives the timbre of a pulse wave of duty 1/N; doable as a comb at f0 times a notch comb at N f0. Keeping only every Nth is just a comb at N f0 (Even is N = 2). Keeping 3k+1 alone isn't a single comb (a real filter's teeth are symmetric); it would need a bank of resonators.
  - Crossfade between two delay lines on large f0 jumps, if the glide's pitch bend on ringing teeth turns out audible.
  - Fade the teeth out above a set frequency.
* Vintage Boost/Atten link (user idea, 2026-11-14). The Vintage types' Boost (Y) and Atten (Z) are separate dials; the classic trick sets both together.
  - UI: a short line joining the two dials with a link/chain icon between them; dragging the icon up or down moves both dials by the same amount (keeping their offset), and the dials still drag separately.
  - Dynamics: Dyn Target Gain on a Vintage band moves only Boost today. Moving both (or Atten alone) needs another setting, e.g. a per-band "Dyn Gain moves: Boost / Atten / Both" or making the link state apply to dynamics too. To decide before building.
* More tracking use cases (user ideas, 2026-10-28). Each could be written up in ABOUT.md §2 and get a factory preset:
  - **Talk box** (**done**: factory preset *Talk Box (SC)*, ABOUT.md use case 8). A vocal track feeds the sidechain, possibly while it's muted or pulled down in the mix. A Vowel band on a synth or guitar (positive Formant Gain, Dyn A Morph +4 on a Vowel group) follows the sung vowels. A Level group on the same sidechain, with Dyn B Gain, opens the band only while the singer is singing. Open questions:
    - Does Logic still send a muted track's audio to sidechains, or is a fader at −∞ or an unused output bus needed? (Soloing another track does silence it, 2026-11-13.)
    - The band only moves along the OO–EE path with three formants, so consonants and nasals don't come through. **Done** (2026-11-16): the Vocoder band type imposes the whole spectral envelope (a 16-band filter-bank analysis rather than LPC: it follows consonants and noise as well as voiced sounds); factory preset *Vocoder Talk Box (SC)*, ABOUT.md use case 8.
    - **Done** (2026-11-17): the analysis moved from the Vocoder band into the group (`Detect = Spectrum`), so the vocoder's source is an ordinary routing-map connection (Dyn Target `Shape`, Dyn Range = Amount, ±200%). The Vocoder's Option is now Mode: `Shape` (talk box) or `Level` (over the group's threshold; a negative Amount gives spectral ducking, *Spectral Ducking (SC)*). Other bands on a Spectrum group read the envelope at their own frequency (Gain/Morph: the gain computer per band; Freq: the loudest point within Dyn Range, *Formant Wah (SC)*). Backlog: a **reference shape**: capture a spectrum and impose the difference between the live source and it (automatic match EQ, "keep the vocal sitting the same").
    - Sidechain arrives late in Logic (user report, 2026-11-16: about 1–1.5 s, heard as an echo with SC LISTEN). Not the plug-in (SC LISTEN is sample-aligned); check whether plug-ins with latency on the source track cause it, and whether Logic compensates sidechains at all.
  - **Harmonic EQ.** Tie a band's frequency to the detected fundamental, or to a harmonic of it, to reshape timbre consistently as the note changes. For example, boost the 2nd harmonic for warmth, notch the 3rd for hollowness, or put a resonant BP on the 5th. This already works: on a Pitch group with Dyn Target Freq and DynRange +8 oct, a band at X = 27.5 × n Hz follows harmonic n. Factory preset *Harmonic EQ*: G1 tracks pitch, G2 level; band n is a Peak (Q 2n) on harmonic n via Dyn B (Freq +8 oct) and gets its boost/cut from DYN RANGE on G2, so a band is flat until its Dyn Range is turned up. To consider:
    - Expose "Harmonic n" directly instead of the 27.5 Hz arithmetic. This could be a per-band option or a display mode for X when the band follows a Pitch group.
    - Tracking only works on monophonic sources, and a glide or octave errors show up as audible jumps. Faster attack/release suits this better than the vowel defaults.
    - Several bands on one Pitch group could form a harmonic comb (e.g. odd harmonics only).
