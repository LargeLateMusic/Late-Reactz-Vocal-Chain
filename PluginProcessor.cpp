#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>
#include <algorithm>

//==============================================================================
// PitchDetector (v2) — downsampled autocorrelation + octave correction
// + median filter. Cost: ~70k multiplies per estimate instead of v1's
// ~1.1M, because the analysis runs at sr/4 on a 512-sample window.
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
    decimSum = 0.0f; decimCount = 0;
    history.fill (0.0f); historyCount = 0; historyPos = 0;
}

float PitchDetector::corrAt (const std::array<float, kWindow>& x, float energy, int lag) const
{
    float c = 0.0f;
    for (int i = 0; i < kWindow - lag; ++i)
        c += x[(size_t) i] * x[(size_t) (i + lag)];
    return c / energy;
}

bool PitchDetector::push (float sample, float& freqHz, float& confidence)
{
    // 4-sample moving-average low-pass, then decimate by 4. Pitch
    // information below 1 kHz survives; the 11 kHz analysis rate is
    // more than enough for 65-1000 Hz fundamentals.
    decimSum += sample;
    if (++decimCount < kDecim)
    {
        freqHz = lastFreq; confidence = lastConf;
        return false;
    }
    decimCount = 0;
    const float ds = decimSum * 0.25f;
    decimSum = 0.0f;

    window[(size_t) writePos] = ds;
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
    const double dsr = sr / (double) kDecim; // ~11.025 kHz at 44.1 kHz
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

    const int minLag = (int) std::max (1.0, dsr / 1000.0);
    const int maxLag = (int) std::min ((double) kWindow / 2, dsr / 65.0);
    float bestCorr = -1.0f; int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        const float corr = corrAt (x, energy, lag);
        if (corr > bestCorr) { bestCorr = corr; bestLag = lag; }
    }
    if (bestLag == 0 || bestCorr < 0.55f) { confidence = bestCorr; return false; }

    // Octave-error correction: autocorrelation also peaks at twice the
    // true period (half the frequency). If the half-lag correlates
    // almost as well, the true period is the shorter one.
    if (bestLag % 2 == 0)
    {
        const int halfLag = bestLag / 2;
        if (halfLag >= minLag)
        {
            const float halfCorr = corrAt (x, energy, halfLag);
            if (halfCorr > 0.85f * bestCorr)
            {
                bestLag = halfLag;
                bestCorr = halfCorr;
            }
        }
    }

    // Parabolic interpolation around the peak for sub-sample accuracy.
    const float c0 = (bestLag > minLag) ? corrAt (x, energy, bestLag - 1) : bestCorr;
    const float c1 = bestCorr;
    const float c2 = (bestLag < maxLag) ? corrAt (x, energy, bestLag + 1) : bestCorr;
    const float denom = c0 - 2.0f * c1 + c2;
    float shift = (denom != 0.0f) ? 0.5f * (c0 - c2) / denom : 0.0f;
    shift = juce::jlimit (-1.0f, 1.0f, shift);
    const float lag = (float) bestLag + shift;
    const float rawFreq = (float) (dsr / (double) lag);

    // Median filter over the last 5 accepted estimates: one bad frame
    // (noise, a consonant, a breath) cannot jump the pitch.
    history[(size_t) historyPos] = rawFreq;
    historyPos = (historyPos + 1) % 5;
    historyCount = std::min (historyCount + 1, 5);
    float sorted[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < historyCount; ++i) sorted[i] = history[(size_t) i];
    std::sort (sorted, sorted + historyCount);
    const float medFreq = sorted[historyCount / 2];

    // Jump rejection: a >~half-octave jump from the last good estimate
    // at modest confidence is almost certainly a detector error.
    if (lastFreq > 0.0f && historyCount >= 3 && bestCorr < 0.8f
        && std::abs (std::log2 (medFreq / lastFreq)) > 0.6f)
    {
        confidence = bestCorr;
        return false;
    }

    freqHz = medFreq;
    confidence = bestCorr;
    return true;
}

//==============================================================================
// PsolaShifter (v2) — TD-PSOLA. See the header for the v1 glitch audit.
// Key invariants: grains are spawned on a shared output-period grid,
// both channels read the same grain timing, the output never switches
// between "bypass" and "shift" (PSOLA at ratio 1 reconstructs the
// input), and the shifter primes its history buffer before it produces
// any shifted output, crossfading in over ~12 ms.
//==============================================================================
void PsolaShifter::prepare (double, int)
{
    for (int i = 0; i <= kHannSize; ++i)
        hann[(size_t) i] = 0.5f * (1.0f - std::cos (2.0f * juce::MathConstants<float>::pi
                                                    * (float) i / (float) kHannSize));
    reset();
}

void PsolaShifter::reset()
{
    for (auto& b : buf) b.fill (0.0f);
    writeAbs = 0; outAbs = 0; nextGrainOut = 0; primeOut = 0;
    analysisAbs = 0.0; lastPin = 220.0f; primeFade = 0.0f;
    primed = false; numGrains = 0;
}

float PsolaShifter::readSample (int ch, double absPos) const
{
    const double fl = std::floor (absPos);
    const int64_t i0 = (int64_t) fl;
    const float frac = (float) (absPos - fl);
    const auto& b = buf[ch];
    const float s0 = b[(size_t) (i0 & kMask)];
    const float s1 = b[(size_t) ((i0 + 1) & kMask)];
    return s0 * (1.0f - frac) + s1 * frac;
}

void PsolaShifter::process (float* ch0, float* ch1, int numSamples, float ratio,
                            float periodSamples, float formant01)
{
    ratio = juce::jlimit (0.5f, 2.0f, ratio);
    formant01 = juce::jlimit (0.0f, 1.0f, formant01);
    // Grain resample factor: 1 = pure PSOLA (formants preserved);
    // ratio = old-school resampling shifter (formants shift with pitch).
    const float resample = 1.0f + (1.0f - formant01) * (ratio - 1.0f);
    // Smooth the input period per block, not per sample — but snap to
    // the true period while the shifter is still fading in, so the
    // first grains are pitch-synchronous from the start.
    const float pinClamped = juce::jlimit (40.0f, 1000.0f, periodSamples);
    if (primeFade < 1.0f)
        lastPin = pinClamped;
    else
        lastPin += 0.1f * (pinClamped - lastPin);
    const float pOut = juce::jlimit (20.0f, 1000.0f, lastPin / ratio);
    const int grainLen = juce::jlimit (64, 2048, (int) std::lround (2.0f * lastPin));

    for (int n = 0; n < numSamples; ++n)
    {
        const float dry0 = ch0[n];
        const float dry1 = (ch1 != nullptr) ? ch1[n] : 0.0f;
        buf[0][(size_t) (writeAbs & kMask)] = dry0;
        if (ch1 != nullptr) buf[1][(size_t) (writeAbs & kMask)] = dry1;
        ++writeAbs;

        if (! primed)
        {
            // Not enough history yet: pass dry through untouched.
            ++outAbs;
            if (writeAbs >= 4096)
            {
                primed = true;
                primeOut = outAbs;
                analysisAbs = (double) (writeAbs - 2048);
                nextGrainOut = outAbs;
                primeFade = 0.0f;
            }
            continue;
        }

        analysisAbs += (double) ratio;

        if (outAbs >= nextGrainOut && numGrains < 4)
        {
            grains[(size_t) numGrains++] = { outAbs, (int64_t) std::llround (analysisAbs),
                                             grainLen, resample };
            nextGrainOut += (int64_t) std::llround (pOut);
            if (nextGrainOut <= outAbs) nextGrainOut = outAbs + 1;
        }

        float wet0 = 0.0f, wet1 = 0.0f;
        int kept = 0;
        for (int g = 0; g < numGrains; ++g)
        {
            const Grain& gr = grains[(size_t) g];
            const int64_t local = outAbs - gr.startOut;
            if (local < 0 || local >= gr.length)
                continue; // expired grain, dropped below
            grains[(size_t) kept++] = gr;
            const int hannIdx = (int) ((local * (int64_t) kHannSize) / (gr.length - 1));
            const float w = hann[(size_t) juce::jlimit (0, kHannSize, hannIdx)];
            const double src = (double) gr.centreIn
                             + ((double) local - (double) gr.length * 0.5) * (double) gr.resample;
            wet0 += readSample (0, src) * w;
            if (ch1 != nullptr) wet1 += readSample (1, src) * w;
        }
        numGrains = kept;

        if (primeFade < 1.0f)
            primeFade = juce::jmin (1.0f, primeFade + 1.0f / 512.0f);

        ch0[n] = dry0 * (1.0f - primeFade) + wet0 * primeFade;
        if (ch1 != nullptr)
            ch1[n] = dry1 * (1.0f - primeFade) + wet1 * primeFade;
        ++outAbs;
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
    // v2 defaults are gentler: Natural is now the default sound.
    add ("retuneSpeed", "Retune Speed (ms)", 1.0f, 300.0f, 120.0f, 0.5f);
    add ("correction",  "Correction (%)",     0.0f, 100.0f, 60.0f);
    add ("humanize",    "Humanize (%)",       0.0f, 100.0f, 50.0f);
    // Formant preservation: 100% = TD-PSOLA keeps the vocal's natural
    // character when the pitch shifts. Lower = the tone shifts with the
    // pitch, like an old-school shifter.
    add ("formant",     "Formant (%)",        0.0f, 100.0f, 100.0f);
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
    psola.prepare (sampleRate, samplesPerBlock);
    smoothedRatio = 1.0f; smoothedCents = 0.0f; smoothedTargetHz = 0.0f;
    smoothedDetectedHz = 0.0f; slowFreqHz = 0.0f;
    heldTargetMidi = -1; heldTargetCount = 0; holdBlocks = 0;
    filtersCached = false;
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
    // v2: v1 rebuilt every IIR coefficient on every block, even with the
    // knobs untouched. Rebuild only when a relevant parameter moved.
    auto get = [this] (const char* id) { return apvts.getRawParameterValue (id)->load(); };
    const float hpf = get ("hpf"), warmth = get ("warmth"), mud = get ("mud"),
                presence = get ("presence"), air = get ("air"),
                deEssFreq = get ("deEssFreq");
    if (filtersCached && hpf == cachedHpf && warmth == cachedWarmth && mud == cachedMud
        && presence == cachedPresence && air == cachedAir && deEssFreq == cachedDeEssFreq)
        return;
    cachedHpf = hpf; cachedWarmth = warmth; cachedMud = mud;
    cachedPresence = presence; cachedAir = air; cachedDeEssFreq = deEssFreq;
    filtersCached = true;
    const double sr = currentSampleRate;
    auto dbToGain = [] (float db) { return juce::Decibels::decibelsToGain (db); };
    const float airFreq = (float) juce::jmin (12000.0, sr * 0.45);
    const float deEssF = (float) juce::jmin ((double) deEssFreq, sr * 0.45);
    *highPass.state  = *Coeffs::makeHighPass   (sr, hpf, 0.707f);
    *lowShelf.state  = *Coeffs::makeLowShelf   (sr, 150.0f,  0.707f, dbToGain (warmth));
    *midBell.state   = *Coeffs::makePeakFilter (sr, 350.0f,  1.0f,   dbToGain (-mud));
    *highBell.state  = *Coeffs::makePeakFilter (sr, 3500.0f, 0.8f,   dbToGain (presence));
    *airShelf.state  = *Coeffs::makeHighShelf  (sr, airFreq, 0.707f, dbToGain (air));
    *deEssBand.state = *Coeffs::makeBandPass   (sr, deEssF, 2.0f);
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
    const float formant = get ("formant") * 0.01f;
    const float blockDt = (float) numSamples / (float) currentSampleRate;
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
        // Confidence gating: only trust a fresh estimate at >= 0.65.
        // Below that, HOLD the last good correction instead of v1's
        // behaviour of easing back to unity every block — that easing
        // made the ratio wander on breaths/consonants and sounded like
        // a glitch at phrase boundaries.
        if (fresh && conf > 0.65f && detected > 60.0f && detected < 1100.0f)
        {
            holdBlocks = 0;
            detectedFreqHz = detected;
            pitchConfidence = conf;
            // Smooth the detected pitch for the PSOLA period.
            smoothedDetectedHz = (smoothedDetectedHz <= 0.0f)
                ? detected
                : smoothedDetectedHz + 0.2f * (detected - smoothedDetectedHz);
            // Slow pitch average: vibrato / slides live in the deviation
            // from this, and we correct that deviation much less.
            slowFreqHz = (slowFreqHz <= 0.0f)
                ? detected
                : slowFreqHz + (1.0f - std::exp (-blockDt / 0.3f)) * (detected - slowFreqHz);

            const int key = getChoice ("key");
            const int scale = getChoice ("scale");
            const float midiF = 69.0f + 12.0f * std::log2 (detected / 440.0f);
            const int midiNearest = (int) std::lround (midiF);
            const int targetMidi = nearestScaleNote (midiNearest, key, scale);
            // Target-note hysteresis: a new target must persist for two
            // consecutive fresh estimates before we switch to it, so a
            // single wobbly frame cannot yank the correction.
            if (heldTargetMidi < 0)
            {
                heldTargetMidi = targetMidi; heldTargetCount = 0;
            }
            else if (targetMidi != heldTargetMidi)
            {
                if (++heldTargetCount >= 2)
                {
                    heldTargetMidi = targetMidi; heldTargetCount = 0;
                }
            }
            else
            {
                heldTargetCount = 0;
            }
            const int useMidi = heldTargetMidi;
            const float targetHz = 440.0f * std::pow (2.0f, (useMidi - 69) / 12.0f);
            const float cents = 1200.0f * std::log2 (targetHz / detected);
            const float centsSlow = 1200.0f * std::log2 (targetHz / slowFreqHz);
            const float centsVib = cents - centsSlow;
            // Correct the slow (intonation) error fully, the vibrato
            // component only a little — vibrato is the singer, not an error.
            float effCents = centsSlow + centsVib * (1.0f - humanize * 0.7f) * 0.3f;
            // Gentle curve near the target: errors under 15 cents are
            // corrected much less, so the voice is not pinned flat.
            if (std::abs (effCents) < 15.0f)
                effCents *= 0.25f + 0.75f * (std::abs (effCents) / 15.0f);
            if (std::abs (cents) < 25.0f)
                effCents *= (1.0f - humanize * 0.5f);
            effCents *= correctionAmt;
            // Retune speed: one-pole smoothing on the correction.
            const float tau = juce::jmax (0.001f, retuneMs * 0.001f);
            const float alpha = 1.0f - std::exp (-blockDt / tau);
            const float prevCents = smoothedCents;
            smoothedCents += alpha * (effCents - smoothedCents);
            // Slew limit: cap how fast the correction may move, in
            // cents/second, scaled by retune speed. Natural (120 ms)
            // allows ~1000 cents/s; Tight (8 ms) is effectively free.
            const float maxDelta = (120000.0f / juce::jmax (1.0f, retuneMs)) * blockDt;
            smoothedCents = juce::jlimit (prevCents - maxDelta, prevCents + maxDelta, smoothedCents);
            smoothedTargetHz = targetHz;
            correctionCents = smoothedCents;
            targetFreqHz = targetHz;
            const float ratio = std::pow (2.0f, smoothedCents / 1200.0f);
            // Smooth the ratio with the same time constant as the
            // correction (v1 used a fixed 0.25/block, which stepped).
            smoothedRatio += alpha * (ratio - smoothedRatio);
            const float period = (float) (currentSampleRate / (double) juce::jmax (60.0f, smoothedDetectedHz));
            psola.process (buffer.getWritePointer (0),
                           numCh > 1 ? buffer.getWritePointer (1) : nullptr,
                           numSamples, smoothedRatio, period, formant);
        }
        else
        {
            // Unvoiced / low confidence: hold. Only after ~230 ms of
            // silence do we drift gently back toward unity.
            if (++holdBlocks > 20)
            {
                smoothedCents *= 0.98f;
                smoothedRatio += 0.05f * (1.0f - smoothedRatio);
            }
            correctionCents = smoothedCents;
        }
    }
    else
    {
        smoothedCents = 0.0f; smoothedRatio = 1.0f; correctionCents = 0.0f;
        detectedFreqHz = 0.0f; targetFreqHz = 0.0f; pitchConfidence = 0.0f;
        heldTargetMidi = -1; heldTargetCount = 0; holdBlocks = 0;
        // Keep the PSOLA fed with dry audio so re-enabling Tune does
        // not start from an empty buffer (a v1 glitch on toggle).
        if (tuneOn && numCh > 0)
            psola.process (buffer.getWritePointer (0),
                           numCh > 1 ? buffer.getWritePointer (1) : nullptr,
                           numSamples, 1.0f, 220.0f, formant);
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
        // Grow-only: setSize in v1 ran on every block. Pre-sized in
        // prepareToPlay; only grow here if a larger block ever arrives.
        if (sibBuffer.getNumSamples() < numSamples || sibBuffer.getNumChannels() < numCh)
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
        // v2: softer drive — v1's 1 + sat*5 could harden loud vocals
        // before the compressor ever saw them.
        const float drive = 1.0f + sat * 3.2f;
        for (int ch = 0; ch < numCh; ++ch)
        {
            auto* d = buffer.getWritePointer (ch);
            for (int i = 0; i < numSamples; ++i)
                d[i] = std::tanh (drive * d[i]) / drive;
        }
    }

    // 5. Compressor with parallel mix
    const float mix = get ("compMix") * 0.01f;
    if (dryBuffer.getNumSamples() < numSamples || dryBuffer.getNumChannels() < numCh)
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
    // v2 output safety: soft-clip above 0.95 instead of hard-clipping
    // at 0 dBFS. The curve is C1-continuous (slope 1 at the knee) so it
    // adds no glitch of its own, and it bounds the output at 1.0.
    for (int ch = 0; ch < numCh; ++ch)
    {
        auto* d = buffer.getWritePointer (ch);
        for (int i = 0; i < numSamples; ++i)
        {
            const float x = d[i];
            const float ax = std::abs (x);
            if (ax > 0.95f)
                d[i] = (x < 0.0f ? -1.0f : 1.0f)
                     * (0.95f + 0.05f * std::tanh ((ax - 0.95f) / 0.05f));
        }
    }
    outputLevel = buffer.getMagnitude (0, numSamples);
}

//==============================================================================
// Presets. Order for the float rows: retune, correction, humanize,
// hpf, warmth, mud, presence, deEss, deEssPitch, glow,
// threshold, ratio, attack, release, mix, makeup, air, width, pan, output
//==============================================================================
void AutoTuneAudioProcessor::applyPreset (int presetIndex)
{
    static const char* floatIds[21] = { "retuneSpeed", "correction", "humanize", "formant",
        "hpf", "warmth", "mud", "presence", "deEssAmount", "deEssFreq",
        "saturation", "compThreshold", "compRatio", "compAttack", "compRelease",
        "compMix", "compMakeup", "air", "width", "pan", "output" };
    // key/scale per preset: 0=C Major, 1=C Major, 2=C Major (user picks their own key)
    // v2: Natural is much gentler (120 ms / 60% / 50% humanize),
    // Polished is slower too; Tight keeps the fast effect sound.
    static const float presets[3][21] = {
        { 120.0f,  60.0f, 50.0f, 100.0f,  90.0f, 0.0f, 1.5f, 1.5f, 40.0f, 6500.0f,  5.0f,
          -16.0f, 2.5f, 15.0f, 150.0f, 100.0f, 2.0f, 2.0f, 25.0f, 0.0f, 0.0f }, // Natural
        {  50.0f,  80.0f, 25.0f, 100.0f,  90.0f, 0.5f, 1.5f, 2.0f, 45.0f, 6500.0f, 10.0f,
          -18.0f, 3.0f, 10.0f, 120.0f, 100.0f, 2.0f, 3.0f, 30.0f, 0.0f, 0.0f }, // Polished
        {   8.0f, 100.0f,  0.0f, 100.0f, 100.0f, 1.0f, 2.5f, 3.0f, 45.0f, 6500.0f, 30.0f,
          -22.0f, 4.0f,  5.0f, 100.0f,  70.0f, 4.0f, 3.0f, 35.0f, 0.0f, -1.0f }, // Tight
    };
    presetIndex = juce::jlimit (0, 2, presetIndex);
    for (int i = 0; i < 21; ++i)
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
