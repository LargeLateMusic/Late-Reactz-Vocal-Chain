#pragma once
#include <JuceHeader.h>
#include <array>
#include <cmath>

//==============================================================================
// Pitch detection: normalised autocorrelation on a mono 2048-sample window,
// parabolic interpolation, confidence from the peak. Runs on a hop of
// 512 samples so it is cheap enough for real time.
//==============================================================================
class PitchDetector
{
public:
    static constexpr int kWindow = 2048;
    static constexpr int kHop = 512;

    void prepare (double sampleRate);
    // Feed mono samples; returns true when a fresh estimate is ready.
    bool push (float sample, float& freqHz, float& confidence);
    void reset();

private:
    double sr = 44100.0;
    std::array<float, kWindow> window {};
    int writePos = 0, hopCount = 0;
    float lastFreq = 0.0f, lastConf = 0.0f;
    bool estimate (float& freqHz, float& confidence);
};

//==============================================================================
// Gentle pitch shifter: dual variable-delay read heads with a Hann
// crossfade. With correction ratios near 1 (the normal case for gentle
// tuning, typically within a semitone) formant shift is small and the
// voice keeps its character. Large jumps will sound more processed -
// that is an honest v1 limitation, not a hidden one.
//==============================================================================
class PitchShifter
{
public:
    static constexpr int kBufSize = 8192;
    void prepare (double sampleRate, int maxBlock);
    void reset();
    // ratio > 1 shifts up, < 1 shifts down. Process in place per channel.
    void process (float* channel, int numSamples, float ratio);

private:
    std::array<float, kBufSize> buf {};
    int writePos = 0;
    float readPos[2] = { 0.0f, 0.0f };
    int fadePos = 0;
    static constexpr int kFade = 1024;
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
    PitchShifter shifters[2];
    double currentSampleRate = 44100.0;
    float deEssEnvelope = 0.0f;
    float smoothedRatio = 1.0f;       // smoothed pitch-shift ratio
    float smoothedCents = 0.0f;       // smoothed correction in cents
    float smoothedTargetHz = 0.0f;

    void updateFilters();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AutoTuneAudioProcessor)
};
