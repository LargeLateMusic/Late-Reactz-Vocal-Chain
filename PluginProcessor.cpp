#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>
#include <algorithm>

//==============================================================================
// PitchDetector
//==============================================================================
void PitchDetector::prepare (double sampleRate)
{
    sr = sampleRate;
    reset();
}

void PitchDetector::reset()
{
    window.fill (0.0f);
    writePos = 0; hopCount = 0;
    lastFreq = 0.0f; lastConf = 0.0f;
}

bool PitchDetector::push (float sample, float& freqHz, float& confidence)
{
    window[(size_t) writePos] = sample;
    writePos = (writePos + 1) % kWindow;
    if (++hopCount < kHop)
    {
        freqHz = lastFreq; confidence = lastConf;
        return false;
    }
    hopCount = 0;
    if (estimate (freqHz, confidence))
    {
        lastFreq = freqHz; lastConf = confidence;
        return true;
    }
    freqHz = lastFreq; confidence = lastConf;
    return false;
}

bool PitchDetector::estimate (float& freqHz, float& confidence)
{
    // Copy the window in order (oldest first) and remove DC.
    std::array<float, kWindow> x {};
    float mean = 0.0f;
    for (int i = 0; i < kWindow; ++i)
    {
        x[(size_t) i] = window[(size_t) ((writePos + i) % kWindow)];
        mean += x[(size_t) i];
    }
    mean /= (float) kWindow;
    float energy = 0.0f;
    for (auto& v : x) { v -= mean; energy += v * v; }
    if (energy < 1.0e-6f) { confidence = 0.0f; return false; }

    // Search 65 Hz .. 1000 Hz. lag = sr / f.
    const int minLag = (int) std::max (1.0, sr / 1000.0);
    const int maxLag = (int) std::min ((double) kWindow / 2, sr / 65.0);
    float bestCorr = -1.0f; int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        float corr = 0.0f;
        for (int i = 0; i < kWindow - lag; ++i)
            corr += x[(size_t) i] * x[(size_t) (i + lag)];
        corr /= energy; // normalised, roughly in [-1, 1]
        if (corr > bestCorr) { bestCorr = corr; bestLag = lag; }
    }
    if (bestLag == 0 || bestCorr < 0.55f) { confidence = bestCorr; return false; }

    // Parabolic interpolation around the peak for sub-sample accuracy.
    auto corrAt = [&] (int lag) {
        float c = 0.0f;
        for (int i = 0; i < kWindow - lag; ++i) c += x[(size_t) i] * x[(size_t) (i + lag)];
        return c / energy;
    };
    float c0 = corrAt (bestLag - 1), c1 = bestCorr, c2 = corrAt (bestLag + 1);
    float denom = c0 - 2.0f * c1 + c2;
    float shift = (denom != 0.0f) ? 0.5f * (c0 - c2) / denom : 0.0f;
    shift = juce::jlimit (-1.0f, 1.0f, shift);
    float lag = (float) bestLag + shift;
    freqHz = (float) (sr / (double) lag);
    confidence = bestCorr;
    return true;
}

//==============================================================================
// PitchShifter — dual read heads, Hann crossfade.
//==============================================================================
void PitchShifter::prepare (double, int)
{
    reset();
}

void PitchShifter::reset()
{
    buf.fill (0.0f);
    writePos = 0;
    readPos[0] = 0.0f; readPos[1] = (float) (kBufSize / 2);
    fadePos = 0;
}

void PitchShifter::process (float* channel, int numSamples, float ratio)
{
    if (std::abs (ratio - 1.0f) < 0.0005f)
        return; // in tune: pass through untouched, no artifacts
    ratio = juce::jlimit (0.5f, 2.0f, ratio);
    for (int n = 0; n < numSamples; ++n)
    {
        buf[(size_t) writePos] = channel[n];
        writePos = (writePos + 1) % kBufSize;

        // Each head advances by ratio; the two heads are half a buffer
        // apart and crossfaded so there is no click at the wrap.
        float out = 0.0f;
        for (int h = 0; h < 2; ++h)
        {
            float rp = readPos[h];
            int i0 = (int) rp;
            float frac = rp - (float) i0;
            int i1 = (i0 + 1) % kBufSize;
            float s = buf[(size_t) i0] * (1.0f - frac) + buf[(size_t) i1] * frac;
            // Hann fade: head 0 fades out as head 1 fades in over kFade samples.
            float t = (float) fadePos / (float) kFade;
            float w = (h == 0) ? 0.5f * (1.0f + std::cos (juce::MathConstants<float>::pi * t))
                               : 0.5f * (1.0f - std::cos (juce::MathConstants<float>::pi * t));
            out += s * w;
            readPos[h] += ratio;
            if (readPos[h] >= (float) kBufSize) readPos[h] -= (float) kBufSize;
        }
        channel[n] = out;
        if (++fadePos >= kFade)
        {
            fadePos = 0;
            // Swap roles: reset the faded-out head to half a buffer ahead.
            readPos[0] = readPos[1];
            readPos[1] = readPos[0] + (float) (kBufSize / 2);
            if (readPos[1] >= (float) kBufSize) readPos[1] -= (float) kBufSize;
        }
    }
}

//==============================================================================
// Processor
//==============================================================================
AutoTuneAudioProcessor::AutoTuneAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", createParameterLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout AutoTuneAudioProcessor::createParameterLayout()
{
    using FloatParam = juce::AudioParameterFloat;
    using Range = juce::NormalisableRange<float>;
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;
    auto add = [&params] (const char* id, const char* name, float lo, float hi, float def, float skew = 1.0f)
    {
        params.push_back (std::make_unique<FloatParam> (juce::ParameterID { id, 1 }, name,
                                                         Range (lo, hi, 0.01f, skew), def));
    };
    // --- Tune (new) ---
    params.push_back (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "key", 1 }, "Key",
        juce::StringArray { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 0));
    params.push_back (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "scale", 1 }, "Scale",
        juce::StringArray { "Chromatic", "Major", "Minor", "Major Pentatonic", "Minor Pentatonic" }, 1));
    add ("retuneSpeed", "Retune Speed (ms)", 1.0f, 300.0f, 60.0f, 0.5f);
    add ("correction",  "Correction (%)",     0.0f, 100.0f, 75.0f);
    add ("humanize",    "Humanize (%)",       0.0f, 100.0f, 25.0f);
    params.push_back (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "tuneEnable", 1 }, "Tune On", true));
    // --- Reused chain (same IDs as VocalChain, so its presets transfer) ---
    add ("hpf",           "Rumble Cut (Hz)",     20.0f,  300.0f,   90.0f, 0.5f);
    add ("warmth",        "Warmth (dB)",         -6.0f,    6.0f,    0.0f);
    add ("mud",           "Mud Cleaner (dB)",     0.0f,    8.0f,    0.0f);
    add ("presence",      "Presence (dB)",       -6.0f,    6.0f,    0.0f);
    add ("deEssAmount",   "De-Esser Amount",      0.0f,  100.0f,   30.0f);
    add ("deEssFreq",     "De-Esser Pitch (Hz)", 4000.0f, 9000.0f, 6500.0f);
    add ("saturation",    "Warm Glow",            0.0f,  100.0f,   10.0f);
    add ("compThreshold", "Comp Threshold (dB)", -40.0f,    0.0f,  -18.0f);
    add ("compRatio",     "Comp Ratio",           1.0f,   10.0f,    3.0f);
    add ("compAttack",    "Comp Attack (ms)",     1.0f,  100.0f,   10.0f, 0.5f);
    add ("compRelease",   "Comp Release (ms)",   20.0f,  500.0f,  120.0f, 0.5f);
    add ("compMix",       "Comp Mix",             0.0f,  100.0f,  100.0f);
    add ("compMakeup",    "Comp Makeup (dB)",     0.0f,   12.0f,    2.0f);
    add ("air",           "Air (dB)",             0.0f,   10.0f,    2.0f);
    // --- Center Output (LAST) ---
    // Width: 0% = mono, fully centred. Default 25% — narrow/centred,
    // deliberately NOT the 95% shown in the mockup.
    add ("width",         "Width (%)",            0.0f,  100.0f,   25.0f);
    add ("pan",           "Pan",                -100.0f, 100.0f,    0.0f);
    add ("output",        "Output Volume (dB)", -12.0f,   12.0f,    0.0f);
    return { params.begin(), params.end() };
}

// Scale tables: semitone offsets from the key. 0=Chromatic, 1=Major,
// 2=Minor (natural), 3=Major Pentatonic, 4=Minor Pentatonic.
static const int kScales[5][12] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
    { 0, 2, 4, 5, 7, 9, 11, -1, -1, -1, -1, -1 },
    { 0, 2, 3, 5, 7, 8, 10, -1, -1, -1, -1, -1 },
    { 0, 2, 4, 7, 9, -1, -1, -1, -1, -1, -1, -1 },
    { 0, 3, 5, 7, 10, -1, -1, -1, -1, -1, -1, -1 },
};

bool AutoTuneAudioProcessor::isNoteInScale (int midiNote, int key, int scale)
{
    int pc = ((midiNote - key) % 12 + 12) % 12;
    scale = juce::jlimit (0, 4, scale);
    for (int i = 0; i < 12; ++i)
        if (kScales[scale][i] == pc) return true;
    return false;
}

int AutoTuneAudioProcessor::nearestScaleNote (int midiNote, int key, int scale)
{
    if (isNoteInScale (midiNote, key, scale)) return midiNote;
    for (int d = 1; d <= 6; ++d)
    {
        if (isNoteInScale (midiNote + d, key, scale)) return midiNote + d;
        if (isNoteInScale (midiNote - d, key, scale)) return midiNote - d;
    }
    return midiNote;
}

const char* AutoTuneAudioProcessor::noteName (int midiNote)
{
    static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return names[((midiNote % 12) + 12) % 12];
}

//==============================================================================
void AutoTuneAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    juce::dsp::ProcessSpec spec { sampleRate,
                                  (juce::uint32) samplesPerBlock,
                                  (juce::uint32) getTotalNumOutputChannels() };
    highPass.prepare (spec);
    lowShelf.prepare (spec);
    midBell.prepare (spec);
    highBell.prepare (spec);
    airShelf.prepare (spec);
    deEssBand.prepare (spec);
    compressor.prepare (spec);
    highPass.reset(); lowShelf.reset(); midBell.reset();
    highBell.reset(); airShelf.reset(); deEssBand.reset();
    compressor.reset();
    dryBuffer.setSize (juce::jmax (1, (int) spec.numChannels), samplesPerBlock);
    sibBuffer.setSize (juce::jmax (1, (int) spec.numChannels), samplesPerBlock);
    deEssEnvelope = 0.0f;
    detector.prepare (sampleRate);
    for (auto& s : shifters) s.prepare (sampleRate, samplesPerBlock);
    smoothedRatio = 1.0f; smoothedCents = 0.0f; smoothedTargetHz = 0.0f;
    updateFilters();
}

bool AutoTuneAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    return out == layouts.getMainInputChannelSet();
}

void AutoTuneAudioProcessor::updateFilters()
{
    auto get = [this] (const char* id) { return apvts.getRawParameterValue (id)->load(); };
    const double sr = currentSampleRate;
    auto dbToGain = [] (float db) { return juce::Decibels::decibelsToGain (db); };
    const float airFreq = (float) juce::jmin (12000.0, sr * 0.45);
    const float deEssFreq = (float) juce::jmin ((double) get ("deEssFreq"), sr * 0.45);
    *highPass.state  = *Coeffs::makeHighPass   (sr, get ("hpf"), 0.707f);
    *lowShelf.state  = *Coeffs::makeLowShelf   (sr, 150.0f,  0.707f, dbToGain (get ("warmth")));
    *midBell.state   = *Coeffs::makePeakFilter (sr, 350.0f,  1.0f,   dbToGain (-get ("mud")));
    *highBell.state  = *Coeffs::makePeakFilter (sr, 3500.0f, 0.8f,   dbToGain (get ("presence")));
    *airShelf.state  = *Coeffs::makeHighShelf  (sr, airFreq, 0.707f, dbToGain (get ("air")));
    *deEssBand.state = *Coeffs::makeBandPass   (sr, deEssFreq, 2.0f);
}

//==============================================================================
void AutoTuneAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int numCh = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    auto get = [this] (const char* id) { return apvts.getRawParameterValue (id)->load(); };
    auto getChoice = [this] (const char* id) {
        if (auto* p = dynamic_cast<juce::AudioParameterChoice*> (apvts.getParameter (id)))
            return p->getIndex();
        return 0;
    };
    inputLevel = buffer.getMagnitude (0, numSamples);
    updateFilters();

    // --- 1. Tune: pitch detection on the mono mix, then gentle shift ---
    const bool tuneOn = apvts.getRawParameterValue ("tuneEnable")->load() > 0.5f;
    const float correctionAmt = get ("correction") * 0.01f;
    const float retuneMs = get ("retuneSpeed");
    const float humanize = get ("humanize") * 0.01f;
    if (tuneOn && correctionAmt > 0.0f && numCh > 0)
    {
        float detected = 0.0f, conf = 0.0f;
        bool fresh = false;
        for (int i = 0; i < numSamples; ++i)
        {
            float mono = buffer.getSample (0, i);
            if (numCh > 1) mono = 0.5f * (mono + buffer.getSample (1, i));
            if (detector.push (mono, detected, conf))
                fresh = true;
        }
        if (fresh && conf > 0.55f && detected > 60.0f && detected < 1100.0f)
        {
            detectedFreqHz = detected;
            pitchConfidence = conf;
            const int key = getChoice ("key");
            const int scale = getChoice ("scale");
            const float midiF = 69.0f + 12.0f * std::log2 (detected / 440.0f);
            const int midiNearest = (int) std::lround (midiF);
            const int targetMidi = nearestScaleNote (midiNearest, key, scale);
            const float targetHz = 440.0f * std::pow (2.0f, (targetMidi - 69) / 12.0f);
            const float cents = 1200.0f * std::log2 (targetHz / detected);
            // Humanize: when the singer is already close, or the pitch is
            // moving slowly (vibrato / slides), correct less. This is what
            // keeps the voice sounding natural instead of stepped.
            float effCents = cents;
            if (std::abs (cents) < 25.0f)
                effCents *= (1.0f - humanize * 0.7f);
            // Retune speed: one-pole smoothing on the correction. Slow
            // (large ms) = gentle glide to the note; fast = tight snap.
            const float tau = juce::jmax (0.001f, retuneMs * 0.001f);
            const float alpha = 1.0f - std::exp (-(float) (numSamples / currentSampleRate) / tau);
            smoothedCents += alpha * (effCents * correctionAmt - smoothedCents);
            smoothedTargetHz = targetHz;
            correctionCents = smoothedCents;
            targetFreqHz = targetHz;
            const float ratio = std::pow (2.0f, smoothedCents / 1200.0f);
            // Smooth the ratio itself so the shifter never jumps.
            smoothedRatio += 0.25f * (ratio - smoothedRatio);
            for (int ch = 0; ch < numCh; ++ch)
                shifters[ch].process (buffer.getWritePointer (ch), numSamples, smoothedRatio);
        }
        else
        {
            // Unvoiced / silence: ease the correction back to unity so the
            // next phrase starts clean instead of stuck on an old ratio.
            smoothedCents *= 0.9f;
            smoothedRatio += 0.25f * (1.0f - smoothedRatio);
            correctionCents = smoothedCents;
        }
    }
    else
    {
        smoothedCents = 0.0f; smoothedRatio = 1.0f; correctionCents = 0.0f;
        detectedFreqHz = 0.0f; targetFreqHz = 0.0f; pitchConfidence = 0.0f;
    }

    juce::dsp::AudioBlock<float> block (buffer);
    juce::dsp::ProcessContextReplacing<float> ctx (block);

    // 2. Rumble cut + EQ (warmth / mud / presence)
    highPass.process (ctx);
    lowShelf.process (ctx);
    midBell.process (ctx);
    highBell.process (ctx);

    // 3. De-esser
    const float deEssAmt = get ("deEssAmount") * 0.01f;
    if (deEssAmt > 0.0f)
    {
        sibBuffer.setSize (numCh, numSamples, false, false, true);
        for (int ch = 0; ch < numCh; ++ch)
            sibBuffer.copyFrom (ch, 0, buffer, ch, 0, numSamples);
        juce::dsp::AudioBlock<float> sibBlock (sibBuffer);
        deEssBand.process (juce::dsp::ProcessContextReplacing<float> (sibBlock));
        const float threshold = juce::Decibels::decibelsToGain (-10.0f - 25.0f * deEssAmt);
        const float atk = std::exp (-1.0f / (0.001f * (float) currentSampleRate));
        const float rel = std::exp (-1.0f / (0.050f * (float) currentSampleRate));
        for (int i = 0; i < numSamples; ++i)
        {
            float level = 0.0f;
            for (int ch = 0; ch < numCh; ++ch)
                level = std::max (level, std::abs (sibBuffer.getSample (ch, i)));
            const float coeff = level > deEssEnvelope ? atk : rel;
            deEssEnvelope = coeff * deEssEnvelope + (1.0f - coeff) * level;
            float gain = 1.0f;
            if (deEssEnvelope > threshold)
                gain = std::pow (threshold / deEssEnvelope, 0.7f);
            for (int ch = 0; ch < numCh; ++ch)
                buffer.getWritePointer (ch)[i] -= sibBuffer.getSample (ch, i) * (1.0f - gain);
        }
    }

    // 4. Warm Glow (soft saturation)
    const float sat = get ("saturation") * 0.01f;
    if (sat > 0.0f)
    {
        const float drive = 1.0f + sat * 5.0f;
        for (int ch = 0; ch < numCh; ++ch)
        {
            auto* d = buffer.getWritePointer (ch);
            for (int i = 0; i < numSamples; ++i)
                d[i] = std::tanh (drive * d[i]) / drive;
        }
    }

    // 5. Compressor with parallel mix
    const float mix = get ("compMix") * 0.01f;
    dryBuffer.setSize (numCh, numSamples, false, false, true);
    for (int ch = 0; ch < numCh; ++ch)
        dryBuffer.copyFrom (ch, 0, buffer, ch, 0, numSamples);
    compressor.setThreshold (get ("compThreshold"));
    compressor.setRatio     (get ("compRatio"));
    compressor.setAttack    (get ("compAttack"));
    compressor.setRelease   (get ("compRelease"));
    const float preRms = buffer.getRMSLevel (0, 0, numSamples);
    compressor.process (ctx);
    const float postRms = buffer.getRMSLevel (0, 0, numSamples);
    float reduction = 0.0f;
    if (preRms > 1.0e-5f && postRms > 1.0e-5f)
        reduction = juce::jmax (0.0f, juce::Decibels::gainToDecibels (preRms)
                                       - juce::Decibels::gainToDecibels (postRms));
    gainReductionDb = reduction;
    buffer.applyGain (juce::Decibels::decibelsToGain (get ("compMakeup")));
    for (int ch = 0; ch < numCh; ++ch)
    {
        auto* wet = buffer.getWritePointer (ch);
        auto* dry = dryBuffer.getReadPointer (ch);
        for (int i = 0; i < numSamples; ++i)
            wet[i] = dry[i] * (1.0f - mix) + wet[i] * mix;
    }

    // 6. Air (high shelf at 12 kHz)
    airShelf.process (ctx);

    // 7. Center Output — LAST. Mid/side width, pan, then volume.
    // Width 0% = mono (fully centred), 100% = original stereo.
    // Default 25% keeps the vocal centred so it does not mash with a
    // wide beat. Pan is a constant-power pan, default dead centre.
    if (numCh == 2)
    {
        const float w = get ("width") * 0.01f;
        const float pan = get ("pan") * 0.01f; // -1 left .. +1 right
        const float leftGain  = std::cos ((pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f);
        const float rightGain = std::sin ((pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f);
        auto* l = buffer.getWritePointer (0);
        auto* r = buffer.getWritePointer (1);
        for (int i = 0; i < numSamples; ++i)
        {
            const float mid = 0.5f * (l[i] + r[i]);
            const float side = 0.5f * (l[i] - r[i]) * w;
            l[i] = (mid + side) * leftGain;
            r[i] = (mid - side) * rightGain;
        }
    }
    buffer.applyGain (juce::Decibels::decibelsToGain (get ("output")));
    outputLevel = buffer.getMagnitude (0, numSamples);
}

//==============================================================================
// Presets. Order for the float rows: retune, correction, humanize,
// hpf, warmth, mud, presence, deEss, deEssPitch, glow,
// threshold, ratio, attack, release, mix, makeup, air, width, pan, output
//==============================================================================
void AutoTuneAudioProcessor::applyPreset (int presetIndex)
{
    static const char* floatIds[20] = { "retuneSpeed", "correction", "humanize",
        "hpf", "warmth", "mud", "presence", "deEssAmount", "deEssFreq",
        "saturation", "compThreshold", "compRatio", "compAttack", "compRelease",
        "compMix", "compMakeup", "air", "width", "pan", "output" };
    // key/scale per preset: 0=C Major, 1=C Major, 2=C Major (user picks their own key)
    static const float presets[3][20] = {
        {  80.0f,  70.0f, 35.0f,  90.0f, 0.0f, 1.5f, 1.5f, 40.0f, 6500.0f,  5.0f,
          -16.0f, 2.5f, 15.0f, 150.0f, 100.0f, 2.0f, 2.0f, 25.0f, 0.0f, 0.0f }, // Natural
        {  35.0f,  85.0f, 15.0f,  90.0f, 0.5f, 1.5f, 2.0f, 45.0f, 6500.0f, 10.0f,
          -18.0f, 3.0f, 10.0f, 120.0f, 100.0f, 2.0f, 3.0f, 30.0f, 0.0f, 0.0f }, // Polished
        {   8.0f, 100.0f,  0.0f, 100.0f, 1.0f, 2.5f, 3.0f, 45.0f, 6500.0f, 30.0f,
          -22.0f, 4.0f,  5.0f, 100.0f,  70.0f, 4.0f, 3.0f, 35.0f, 0.0f, -1.0f }, // Tight
    };
    presetIndex = juce::jlimit (0, 2, presetIndex);
    for (int i = 0; i < 20; ++i)
        if (auto* p = apvts.getParameter (floatIds[i]))
            p->setValueNotifyingHost (p->convertTo0to1 (presets[presetIndex][i]));
    if (auto* p = apvts.getParameter ("tuneEnable"))
        p->setValueNotifyingHost (1.0f);
}

//==============================================================================
juce::AudioProcessorEditor* AutoTuneAudioProcessor::createEditor()
{
    return new AutoTuneAudioProcessorEditor (*this);
}

void AutoTuneAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void AutoTuneAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml != nullptr && xml->hasTagName (apvts.state.getType()))
        apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new AutoTuneAudioProcessor();
}
