# Late Reactz AutoTune — v2

Late Reactz AutoTune — a gentle, natural-sounding pitch-correction vocal
chain for macOS (VST3 + AU). **v2 is a quality revision of v1.** The user
tested v1 and reported it sounded rough / distorted, like glitching or
buffering. v2 replaces the pitch shifter, hardens pitch detection and
retune smoothing, softens the gain staging, and cuts CPU use. The scope
is unchanged: macOS only, VST3 + AU, JUCE 8.0.8, C++17.

Signal flow (unchanged, except step 1):

1. **Tune** — TD-PSOLA pitch correction (see below), snapped to the
   selected key/scale, with formant preservation.
2. **Clean Up** — high-pass rumble cut and mud cleaner.
3. **Tone** — warmth, presence.
4. **De-Esser** — softens harsh S sounds.
5. **Warm Glow** — soft saturation (drive softened in v2).
6. **Compressor** — with parallel mix.
7. **Air** — high shelf.
8. **Center Output** — LAST in the chain. Stereo width (narrow by
   default, so the vocal sits in the centre and does not mash with the
   beat), pan, volume, and Input / Output / Gain Reduction meters.

## v2 changelog — what changed and why it should sound smoother

### 1. New pitch shifter: TD-PSOLA (the main fix)
v1 used a dual variable-delay read-head shifter. It glitched for four
reasons, all verified in the v1 code:
- **Fade-reset click:** the Hann crossfade reset every 1024 samples and
  teleported the faded-out read head half a buffer ahead — a hard
  discontinuity roughly every 23 ms at 44.1 kHz.
- **Read heads lapping the write head:** heads advanced by `ratio`
  while the write head advanced by 1, so a head could read stale or
  not-yet-written samples.
- **Bypass switch burst:** when |ratio − 1| < 0.0005 the shifter passed
  dry audio, and the moment the ratio crossed that threshold it suddenly
  engaged with read heads far from the write head.
- **Independent shifters per channel:** left and right had separate
  read positions, so the stereo image wobbled.

v2 replaces it with **TD-PSOLA** (pitch-synchronous overlap-add):
pitch-marked grains two input periods long, Hann-windowed, spaced by
the *output* period, overlap-added on one shared timing grid for both
channels. No wrap, no teleport, no bypass switch (PSOLA at ratio 1
reconstructs the input), and both channels share the exact same grain
timing. The shifter primes its history buffer before producing any
shifted output and crossfades in over ~12 ms, so enabling Tune is
click-free. **Formants are preserved by construction** — grains are
time-domain waveforms, so the spectral envelope (the vocal's character)
does not shift with the pitch. A new **Formant** knob (0–100%, default
100%) blends toward a resampled grain when turned down, for the
old-school shifter sound if you want it.

### 2. Pitch detection: octave correction, median filter, hysteresis
- **Octave correction:** autocorrelation peaks at twice the true period;
  v2 prefers the smallest lag whose correlation is close to the peak.
- **5-point median filter:** one bad frame (noise, consonant, breath)
  cannot jump the pitch.
- **Confidence gating + hold:** below 0.65 confidence v2 *holds* the
  last good correction instead of easing back to unity every block
  (v1's easing made the ratio wander at phrase boundaries). It only
  drifts back after ~230 ms of silence.
- **Target-note hysteresis:** a new target note must persist for two
  consecutive estimates before the correction switches to it.

### 3. Smoother retune
- **Slew limit** on the correction in cents/second, scaled by Retune
  Speed (Natural ≈ 1000 cents/s, Tight effectively unlimited).
- **Vibrato preservation:** the correction follows a slow pitch average;
  the vibrato deviation from it is corrected only ~30% (less with
  Humanize), so vibrato stays in the voice instead of being flattened.
- **Gentle curve near the target:** errors under 15 cents are corrected
  much less, so the voice is not pinned flat.
- Ratio smoothing now uses the same time constant as the correction
  (v1 used a fixed 0.25/block, which stepped).

### 4. Gentler defaults and gain staging
- **Natural:** retune 120 ms (was 80), correction 60% (was 70%),
  humanize 50% (was 35%). **Polished:** 50 ms / 80% / 25%.
  **Tight** stays 8 ms / 100% / 0% for the effect sound.
  Parameter defaults match Natural.
- **Warm Glow drive** softened from `1 + sat*5` to `1 + sat*3.2`.
- **Output soft-clip:** v1 could hard-clip after compressor makeup
  (+12 dB) and output gain (+12 dB). v2 soft-clips above 0.95 with a
  C1-continuous curve and bounds the output at 1.0.

### 5. CPU: why "the computer working too hard" should be gone
v1 hot spots, all fixed in v2:
- **Pitch detector:** ~1.1M multiplies per estimate (2048-sample
  window × ~640 lags, every 512 samples). v2 downsamples the detector
  input by 4 (512-sample window at ~11 kHz) — ~70k multiplies, ~15x
  less, same 65–1000 Hz range.
- **Filter coefficients:** v1 rebuilt all IIR coefficients on *every*
  processBlock. v2 caches them and rebuilds only when a parameter
  actually changed.
- **Shifter inner loop:** v1 did `cos()` and modulo per sample per
  head. v2 uses a precomputed Hann table and power-of-two ring-buffer
  masking — no trig, no division in the inner loop.
- **Audio-thread allocations:** v1 called `setSize()` on the dry/de-esser
  buffers every block. v2 pre-sizes them in `prepareToPlay` and only
  grows them if a larger block ever arrives.
- The PSOLA grain loop is bounded (max 4 grains, typically 2 active)
  and uses linear interpolation only.

## Presets (v2)

- **Natural** — retune 120 ms, correction 60%, humanize 50%, formant 100%, width 25%
- **Polished** — retune 50 ms, correction 80%, humanize 25%, formant 100%, width 30%
- **Tight** — retune 8 ms, correction 100%, humanize 0%, formant 100%, width 35%

New parameter: **formant** (0–100%, default 100) — added in the Tune
section. All v1 parameter IDs are unchanged, so v1 sessions/presets
still load; the new parameter defaults to 100%.

## Build (macOS)

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release \
  --target LateReactzAutoTune_AU --target LateReactzAutoTune_VST3
```

GitHub Actions (`.github/workflows/build.yml`) builds the same targets on
`macos-latest` and uploads unsigned AU + VST3 artifacts for testing in
Reaper / GarageBand.

Linux VST3 compile check (this machine): see the build notes in the
delivery summary — the .so loads and `GetPluginFactory` is exported.
macOS AU/VST3 success is **not** claimed from the Linux check; it needs
the GitHub Actions run.

## How to test v2 (A/B vs v1)

Use the same vocal take in Reaper or GarageBand, same preset, and
compare v1 vs v2. Start with **Natural**, Key/Scale set to the song.

1. **Held note, sliding into the target** — sing a note a semitone
   flat and slide up to it. v1 clicked/stepped as the ratio changed;
   v2 should glide smoothly with no clicks.
2. **Loud phrase** — sing the loudest part of the song. v1 could
   harden/distort from Warm Glow drive + makeup + output gain; v2
   should stay clean (check the Output meter stays out of the red).
3. **Note jump** — jump between two notes a few semitones apart.
   v1 could glitch on the jump (detector octave jump + ratio step);
   v2 should move cleanly, with no warble on the held notes after.
4. **Vibrato** — hold a note with vibrato on Natural. v2 should keep
   the vibrato audible instead of flattening it.
5. **CPU check** — if it *still* glitches, this is the DAW-side test
   that separates DSP glitches from buffer underruns: increase the
   DAW buffer size (e.g. 256 → 512 or 1024 samples), check the CPU
   meter with only AutoTune on the track, and test at 44.1 kHz. If a
   bigger buffer makes the glitch go away, it was an underrun, not
   the plugin's DSP.

## Signing / notarization — NOT done yet

The artifacts from CI are **unsigned**. They are for the owner's own
testing only. Proper distribution needs the owner's Apple Developer
signing identity and notarization, wired up as GitHub secrets. Do not
ship the unsigned builds to other users as a finished product.
