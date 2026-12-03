#pragma once
#include <JuceHeader.h>
#include <array>
#include <cmath>
#include <cstdint>

//==============================================================================
// PitchDetector (v2)
// Downsampled autocorrelation: the mono input is low-passed and decimated
// by 4 before analysis, so the window is 512 samples at ~11 kHz instead
// of 2048 at 44.1 kHz. Same 65-1000 Hz range, ~15x fewer multiplies per
// estimate than v1 (~1.1M -> ~70k), which matters on a real Mac in a DAW.
// Adds octave-error correction (prefer the smallest lag whose correlation
// is close to the peak) and a 5-point median filter, so a single bad
// frame cannot jump the detected pitch by an octave.
//==============================================================================
class PitchDetector
{
public:
    // Window/hop in downsampled samples (x4 decimation).
    static constexpr int kWindow = 512;
    static constexpr int kHop = 128;
    static constexpr int kDecim = 4;

    void prepare (double sampleRate);
    // Feed mono samples; returns true when a fresh estimate is ready.
    bool push (float sample, float& freqHz, float& confidence);
    void reset();

private:
    double sr = 44100.0;
    std::array<float, kWindow> window {};
    int writePos = 0, hopCount = 0;
    float lastFreq = 0.0f, lastConf = 0.0f;
    // Decimation state (4-sample moving average low-pass).
    float decimSum = 0.0f; int decimCount = 0;
    // Median filter over the last 5 accepted estimates.
    std::array<float, 5> history {};
    int historyCount = 0, historyPos = 0;
    bool estimate (float& freqHz, float& confidence);
    float corrAt (const std::array<float, kWindow>& x, float energy, int lag) const;
};

//==============================================================================
// PsolaShifter (v2) — TD-PSOLA, replacing v1's dual read-head shifter.
//
// Why v1 glitched (verified in the v1 code):
//  * Two independent read heads per channel, half a buffer apart, with a
//    Hann crossfade that reset every 1024 samples: on the reset the faded-
//    out head was teleported to half a buffer ahead of the other head, a
//    hard discontinuity in the output — a click, every ~23 ms at 44.1 kHz.
//  * Read heads advanced by `ratio` while the write head advanced by 1, so
//    a head could lap the write head and read stale / not-yet-written
//    samples, and could wrap past the buffer end mid-sample.
//  * When |ratio-1| < 0.0005 the shifter returned early (dry pass-through)
//    and when the ratio crossed that threshold the shifter suddenly
//    engaged with read heads far from the write head — a burst/click.
//  * The two channels had independent shifters with independent read
//    positions, so the stereo image wobbled.
// TD-PSOLA fixes all four: pitch-synchronous grains (2 input periods
// long, Hann-windowed, spaced by the *output* period) overlap-added from
// a shared timing grid, so there is no wrap, no teleport, no bypass
// switch, and both channels share the exact same grain timing.
// Formants are preserved by construction: grains are time-domain
// waveforms, so the spectral envelope does not shift with the pitch.
// The Formant control blends toward a resampled grain (formant shifts
// with pitch, old-school shifter sound) when turned down.
// Inner loop uses a precomputed Hann table and power-of-two ring-buffer
// masking — no cos() and no modulo per sample.
//==============================================================================
class PsolaShifter
{
public:
    static constexpr int kBufSize = 16384; // power of two, ring-buffer mask
    static constexpr int kMask = kBufSize - 1;
    static constexpr int kHannSize = 2048;

    void prepare (double sampleRate, int maxBlock);
    void reset();
    // Stereo process: both channels share one grain timing grid.
    // ch1 may be nullptr for mono. ratio > 1 shifts up, < 1 down.
    // periodSamples = input pitch period in samples (from the detector).
    // formant01: 1 = preserve formants (pure PSOLA), 0 = shift them too.
    void process (float* ch0, float* ch1, int numSamples, float ratio,
                  float periodSamples, float formant01);

private:
    std::array<float, kBufSize> buf[2] {};
    std::array<float, kHannSize + 1> hann {};
    int64_t writeAbs = 0, outAbs = 0, nextGrainOut = 0, primeOut = 0;
    double analysisAbs = 0.0;
    float lastPin = 220.0f;
    float primeFade = 0.0f;
    bool primed = false;

    struct Grain
    {
        int64_t startOut = 0;
        int64_t centreIn = 0;
        int length = 0;
        float resample = 1.0f;
    };
    std::array<Grain, 4> grains {};
    int numGrains = 0;

    float readSample (int ch, double absPos) const;
};

//==============================================================================
class AutoTuneAudioProcessor : public juce::AudioProcessor
{
public:
    AutoTuneAudioProcessor();
    ~AutoTuneAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Late Reactz AutoTune"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    // Meters / pitch display read by the editor (atomics, lock-free).
    std::atomic<float> inputLevel { 0.0f };
    std::atomic<float> outputLevel { 0.0f };
    std::atomic<float> gainReductionDb { 0.0f };
    std::atomic<float> detectedFreqHz { 0.0f };
    std::atomic<float> targetFreqHz { 0.0f };
    std::atomic<float> correctionCents { 0.0f };
    std::atomic<float> pitchConfidence { 0.0f };

    void applyPreset (int presetIndex);

    // Scale tables used by the editor for the piano strip.
    static bool isNoteInScale (int midiNote, int key, int scale);
    static int nearestScaleNote (int midiNote, int key, int scale);
    static const char* noteName (int midiNote);

private:
    using Filter = juce::dsp::IIR::Filter<float>;
    using Coeffs = juce::dsp::IIR::Coefficients<float>;
    using Duplicator = juce::dsp::ProcessorDuplicator<Filter, Coeffs>;

    Duplicator highPass, lowShelf, midBell, highBell, airShelf;
    Duplicator deEssBand;
    juce::dsp::Compressor<float> compressor;
    juce::AudioBuffer<float> dryBuffer, sibBuffer;

    PitchDetector detector;
    PsolaShifter psola;
    double currentSampleRate = 44100.0;
    float deEssEnvelope = 0.0f;
    float smoothedRatio = 1.0f;       // smoothed pitch-shift ratio
    float smoothedCents = 0.0f;       // smoothed correction in cents
    float smoothedTargetHz = 0.0f;
    float smoothedDetectedHz = 0.0f;  // smoothed input pitch (for PSOLA period)
    float slowFreqHz = 0.0f;          // slow pitch average (vibrato reference)
    int heldTargetMidi = -1;          // target note with hysteresis
    int heldTargetCount = 0;
    int holdBlocks = 0;               // blocks since last confident estimate

    // Filter-coefficient cache: v1 rebuilt all IIR coefficients on every
    // processBlock. v2 only rebuilds when a relevant parameter changed.
    bool filtersCached = false;
    float cachedHpf = 0.0f, cachedWarmth = 0.0f, cachedMud = 0.0f,
          cachedPresence = 0.0f, cachedAir = 0.0f, cachedDeEssFreq = 0.0f;

    void updateFilters();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AutoTuneAudioProcessor)
};
