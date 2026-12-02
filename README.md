# Late-Reactz-Vocal-Chain

Late Reactz AutoTune — a gentle, natural-sounding pitch-correction vocal
chain for macOS (VST3 + AU).

Built from the Late Reactz Vocal Chain (JUCE 8.0.8, C++17). The signal
flow is:

1. **Tune** — pitch detection (mono, autocorrelation) and gentle pitch
   correction snapped to the selected key/scale. Slow retune speed and
   partial correction by default, so a singer keeps their natural voice,
   vibrato and formants. Fast retune is available for a tighter effect.
2. **Clean Up** — high-pass rumble cut and mud cleaner.
3. **Tone** — warmth, presence.
4. **De-Esser** — softens harsh S sounds.
5. **Warm Glow** — soft saturation.
6. **Compressor** — with parallel mix.
7. **Air** — high shelf.
8. **Center Output** — LAST in the chain. Stereo width (narrow by
   default, so the vocal sits in the centre and does not mash with the
   beat), pan, volume, and Input / Output / Gain Reduction meters.

## Presets

- **Natural** — retune 80 ms, correction 70%, humanize 35%, width 25%
- **Polished** — retune 35 ms, correction 85%, humanize 15%, width 30%
- **Tight** — retune 8 ms, correction 100%, humanize 0%, width 35%

## Build (macOS)

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release \
  --target LateReactzAutoTune_AU --target LateReactzAutoTune_VST3
```

GitHub Actions (`.github/workflows/build.yml`) builds the same targets on
`macos-latest` and uploads unsigned AU + VST3 artifacts for testing in
Reaper / GarageBand.

## Signing / notarization — NOT done yet

The artifacts from CI are **unsigned**. They are for the owner's own
testing only. Proper distribution needs the owner's Apple Developer
signing identity and notarization, wired up as GitHub secrets. Do not
ship the unsigned builds to other users as a finished product.
