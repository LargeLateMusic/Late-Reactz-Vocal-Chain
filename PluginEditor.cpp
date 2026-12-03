#include "PluginEditor.h"

//==============================================================================
// PitchDisplay
//==============================================================================
void PitchDisplay::setPitch (float d, float t, float c, float cf, int k, int s)
{
    detHz = d; tgtHz = t; cents = c; conf = cf; key = k; scale = s;
    repaint();
}

void PitchDisplay::paint (juce::Graphics& g)
{
    auto full = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff1a1d24));
    g.fillRoundedRectangle (full, 10.0f);
    g.setColour (juce::Colour (0xff2a2d35));
    g.drawRoundedRectangle (full, 10.0f, 1.0f);

    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (13.0f, juce::Font::bold));
    g.drawText ("PITCH DETECTION", full.reduced (12, 8), juce::Justification::centredTop);

    auto noteText = [] (float hz) {
        if (hz <= 0.0f) return juce::String ("--");
        int midi = (int) std::lround (69.0f + 12.0f * std::log2 (hz / 440.0f));
        int oct = midi / 12 - 1;
        return juce::String (AutoTuneAudioProcessor::noteName (midi)) + juce::String (oct);
    };
    const float w = full.getWidth();
    auto detRect = full.withWidth (w * 0.32f).reduced (8, 26);
    auto tgtRect = full.withX (full.getX() + w * 0.68f).withWidth (w * 0.32f).reduced (8, 26);
    g.setFont (juce::Font (34.0f, juce::Font::bold));
    g.setColour (juce::Colour (0xff4db6ac));
    g.drawText (noteText (detHz), detRect, juce::Justification::centred);
    g.setColour (juce::Colour (0xffba68c8));
    g.drawText (noteText (tgtHz), tgtRect, juce::Justification::centred);
    g.setColour (juce::Colours::white);
    g.setFont (14.0f);
    g.drawText ("DETECTED", full.withWidth (w * 0.32f).reduced (8, 6), juce::Justification::centredTop);
    g.drawText ("TARGET", full.withX (full.getX() + w * 0.68f).withWidth (w * 0.32f).reduced (8, 6), juce::Justification::centredTop);

    // Cents bar: -50 .. +50, green when in tune.
    auto barArea = getLocalBounds().reduced (16, 0);
    barArea.setY (getHeight() - 52); barArea.setHeight (8);
    g.setColour (juce::Colour (0xff2a2d35));
    g.fillRoundedRectangle (barArea.toFloat(), 4.0f);
    float frac = juce::jlimit (0.0f, 1.0f, (cents + 50.0f) / 100.0f);
    auto fill = barArea.toFloat();
    fill.setWidth (fill.getWidth() * frac);
    g.setColour (std::abs (cents) < 10.0f ? juce::Colour (0xff81c784) : juce::Colour (0xffba68c8));
    g.fillRoundedRectangle (fill, 4.0f);
    g.setColour (juce::Colours::grey);
    g.setFont (12.0f);
    auto label = getLocalBounds().reduced (16, 0);
    label.setY (getHeight() - 40); label.setHeight (16);
    g.drawText (conf > 0.5f ? ("IN TUNE  " + juce::String ((int) cents) + " cents")
                            : "Sing to detect pitch",
                label, juce::Justification::centred);

    // Piano strip: one octave, scale notes highlighted.
    auto piano = getLocalBounds().reduced (16, 0);
    piano.setY (getHeight() - 22); piano.setHeight (18);
    const float kw = piano.getWidth() / 12.0f;
    for (int i = 0; i < 12; ++i)
    {
        int midi = 60 + i; // C4 octave
        bool inScale = AutoTuneAudioProcessor::isNoteInScale (midi, key, scale);
        auto k = piano.toFloat(); k.setX (piano.getX() + i * kw); k.setWidth (kw - 1);
        g.setColour (inScale ? juce::Colour (0xff4db6ac) : juce::Colour (0xff3a3d46));
        g.fillRect (k);
    }
}

//==============================================================================
// Editor
//==============================================================================
AutoTuneAudioProcessorEditor::AutoTuneAudioProcessorEditor (AutoTuneAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p)
{
    // Big tune knobs (always visible, Simple and Advanced)
    beginSection ("0  Tune", juce::Colour (0xff4db6ac), false);
    addKnob ("retuneSpeed", "Retune Speed", "How fast the pitch snaps to the note. Slow = natural, gentle glide. Fast = tight, modern snap.", " ms");
    addKnob ("correction",  "Correction",   "How much of the pitch error to fix. Under 100% keeps some of the singer's natural pitch.", " %");
    addKnob ("humanize",    "Humanize",     "Lets small pitch wobbles and vibrato through, so the voice does not sound stepped or robotic.", " %");
    addKnob ("formant",     "Formant",      "v2: keeps the voice's natural character when the pitch shifts. 100% preserves the formants (TD-PSOLA). Lower lets the tone shift with the pitch, like an old-school shifter.", " %");

    // Advanced chain sections (same order as the DSP)
    beginSection ("1  Clean Up", juce::Colour (0xff4fc3f7));
    addKnob ("hpf", "Rumble Cut", "Removes low rumble, desk bumps and mic handling noise. Higher = thinner sound.", " Hz");
    addKnob ("mud", "Mud Cleaner", "Clears a boxy or cloudy sound. Turn up if the voice sounds muffled.", " dB");

    beginSection ("2  Tone", juce::Colour (0xffba68c8));
    addKnob ("warmth",   "Warmth",   "Adds body and weight to the voice (turn down for thinner).", " dB");
    addKnob ("presence", "Presence", "Pushes the voice forward so it cuts through the music.", " dB");

    beginSection ("3  Smooth S Sounds", juce::Colour (0xff4db6ac));
    addKnob ("deEssAmount", "Amount", "De-esser. Softens harsh S and T sounds. Turn up if S sounds hurt your ears.", " %");
    addKnob ("deEssFreq",   "Pitch",  "Where the harsh S sounds live. Higher voices usually need a higher number.", " Hz");

    beginSection ("4  Warm Glow", juce::Colour (0xffffb74d));
    addKnob ("saturation", "Glow", "Saturation. Adds gentle warmth and edge so the voice sits forward in a busy mix.", " %");

    beginSection ("5  Level Control (Compressor)", juce::Colour (0xff81c784));
    addKnob ("compThreshold", "Threshold", "Compressor threshold. The volume where the squeezing starts. Lower = more squeezing.", " dB");
    addKnob ("compRatio",     "Strength",  "Compressor ratio. How hard loud parts get pushed down.", " : 1");
    addKnob ("compAttack",    "Attack",    "How fast the compressor reacts. Slower lets the punch of each word through.", " ms");
    addKnob ("compRelease",   "Release",   "How fast it lets go after a loud part. Faster = more energetic.", " ms");
    addKnob ("compMix",       "Blend",     "Parallel compression. Under 100% mixes the natural voice back in for a more open sound.", " %");
    addKnob ("compMakeup",    "Boost",     "Makeup gain. Brings the level back up after the squeezing.", " dB");

    beginSection ("6  Air and Volume", juce::Colour (0xffe57373));
    addKnob ("air",    "Air",    "Adds sparkle and openness to the top end. A little goes a long way.", " dB");

    beginSection ("7  Center Output", juce::Colour (0xffce93d8));
    addKnob ("width",  "Width",  "Stereo width. Low = narrow and centred, so the vocal sits in the middle and does not mash with the beat. High = wide.", " %");
    addKnob ("pan",    "Pan",    "Stereo pan. 0 is dead centre.", "");
    addKnob ("output", "Volume", "Final output volume. Use it to match the level of your original recording.", " dB");

    // Key / scale pickers
    keyBox.addItemList ({ "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 1);
    scaleBox.addItemList ({ "Chromatic", "Major", "Minor", "Major Pentatonic", "Minor Pentatonic" }, 1);
    keyAttach = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (audioProcessor.apvts, "key", keyBox);
    scaleAttach = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (audioProcessor.apvts, "scale", scaleBox);
    keyBox.setTooltip ("The key of the song. The tuner snaps notes to this key.");
    scaleBox.setTooltip ("The scale. Major is the safest starting point; Chromatic corrects to every note.");
    addAndMakeVisible (keyBox);
    addAndMakeVisible (scaleBox);

    tuneToggle.setButtonText ("Tune On");
    tuneToggle.setTooltip ("Turn pitch correction on or off. The rest of the chain still runs.");
    tuneAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (audioProcessor.apvts, "tuneEnable", tuneToggle);
    addAndMakeVisible (tuneToggle);

    simpleToggle.setButtonText ("Simple");
    simpleToggle.setToggleState (true, juce::dontSendNotification);
    simpleToggle.setTooltip ("Simple shows only tuning and output. Advanced shows the full chain.");
    simpleToggle.onClick = [this] { applySimpleMode(); };
    addAndMakeVisible (simpleToggle);

    addAndMakeVisible (pitchDisplay);

    const char* presetNames[3] = { "Natural", "Polished", "Tight" };
    for (int i = 0; i < 3; ++i)
    {
        auto* b = presetButtons.add (new juce::TextButton (presetNames[i]));
        b->onClick = [this, i] { audioProcessor.applyPreset (i); };
        addAndMakeVisible (b);
    }

    setSize (960, 760);
    applySimpleMode();
    startTimerHz (30);
}

AutoTuneAudioProcessorEditor::~AutoTuneAudioProcessorEditor() { stopTimer(); }

void AutoTuneAudioProcessorEditor::applySimpleMode()
{
    simpleMode = simpleToggle.getToggleState();
    simpleToggle.setButtonText (simpleMode ? "Simple" : "Advanced");
    // Advanced shows all 7 chain sections, so it needs a taller window.
    setSize (960, simpleMode ? 760 : 1140);
    for (auto& s : sections)
    {
        if (s.advanced)
            for (auto* k : s.knobs)
            {
                k->slider.setVisible (! simpleMode);
                k->name.setVisible (! simpleMode);
            }
    }
    resized();
    repaint();
}

void AutoTuneAudioProcessorEditor::beginSection (const juce::String& title, juce::Colour colour, bool advanced)
{
    sections.push_back ({ title, colour, {}, {}, advanced });
}

void AutoTuneAudioProcessorEditor::addKnob (const juce::String& paramId, const juce::String& label,
                                            const juce::String& tip, const juce::String& suffix)
{
    auto* k = knobs.add (new Knob());
    sections.back().knobs.push_back (k);
    k->slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    k->slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 80, 20);
    k->slider.setTextValueSuffix (suffix);
    k->slider.setTooltip (tip);
    k->slider.setColour (juce::Slider::rotarySliderFillColourId, sections.back().colour);
    k->slider.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white);
    k->slider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    k->name.setText (label, juce::dontSendNotification);
    k->name.setJustificationType (juce::Justification::centred);
    k->name.setColour (juce::Label::textColourId, juce::Colours::white);
    k->name.setTooltip (tip);
    k->attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
        audioProcessor.apvts, paramId, k->slider);
    addAndMakeVisible (k->slider);
    addAndMakeVisible (k->name);
}

//==============================================================================
void AutoTuneAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff15171c));
    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (26.0f, juce::Font::bold));
    g.drawText ("LATE REACTZ AUTOTUNE", 16, 10, 520, 32, juce::Justification::centredLeft);
    g.setColour (juce::Colours::grey);
    g.setFont (14.0f);
    g.drawText ("Gentle tuning first, then the vocal chain. Hover over any knob for a tip.",
                16, 42, 620, 20, juce::Justification::centredLeft);

    for (auto& s : sections)
    {
        if (s.advanced && simpleMode) continue;
        g.setColour (juce::Colour (0xff1f2229));
        g.fillRoundedRectangle (s.area.toFloat(), 10.0f);
        auto a = s.area;
        auto titleBar = a.removeFromTop (28);
        g.setColour (s.colour);
        g.setFont (juce::Font (15.0f, juce::Font::bold));
        g.drawText (s.title, titleBar.reduced (10, 0), juce::Justification::centredLeft);
    }

    auto m = meterArea;
    auto drawMeter = [&] (const juce::String& label, float frac, juce::Colour colour)
    {
        auto row = m.removeFromTop (26);
        g.setColour (juce::Colours::white);
        g.setFont (14.0f);
        g.drawText (label, row.removeFromLeft (190), juce::Justification::centredLeft);
        auto bar = row.reduced (0, 6).toFloat();
        g.setColour (juce::Colour (0xff2a2d35));
        g.fillRoundedRectangle (bar, 4.0f);
        g.setColour (colour);
        g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * frac), 4.0f);
    };
    drawMeter ("Input Level", smoothIn, juce::Colour (0xff66bb6a));
    drawMeter ("Squeeze (Gain Reduction)", smoothGR, juce::Colour (0xffffa726));
    drawMeter ("Output Level", smoothOut,
               smoothOut > 0.95f ? juce::Colour (0xffef5350) : juce::Colour (0xff66bb6a));
    g.setColour (juce::Colours::grey);
    g.setFont (13.0f);
    g.drawText ("Tip: keep Output Level in the green. Width is narrow by default so the vocal stays centred.",
                m, juce::Justification::centredLeft);
}

//==============================================================================
void AutoTuneAudioProcessorEditor::resized()
{
    auto area = getLocalBounds().reduced (16);
    // Header row: key/scale/toggles on the right of the title
    auto header = area.removeFromTop (64);
    auto right = header.removeFromRight (420);
    keyBox.setBounds (right.removeFromLeft (110).reduced (4, 18));
    scaleBox.setBounds (right.removeFromLeft (150).reduced (4, 18));
    tuneToggle.setBounds (right.removeFromLeft (80).reduced (4, 18));
    simpleToggle.setBounds (right.removeFromLeft (80).reduced (4, 18));

    auto presetRow = area.removeFromTop (36);
    const int bw = presetRow.getWidth() / (int) presetButtons.size();
    for (auto* b : presetButtons)
        b->setBounds (presetRow.removeFromLeft (bw).reduced (4, 0));
    area.removeFromTop (10);

    // Pitch display, centred, 95% width is NOT used: it is 62% wide and centred.
    auto pitchRow = area.removeFromTop (150);
    pitchArea = pitchRow.withWidth (pitchRow.getWidth() * 62 / 100).withX (pitchRow.getX() + pitchRow.getWidth() * 19 / 100);
    pitchDisplay.setBounds (pitchArea);
    area.removeFromTop (10);

    // Big tune knobs (section 0)
    bigKnobArea = area.removeFromTop (140);
    {
        auto& s = sections[0];
        s.area = bigKnobArea;
        int n = (int) s.knobs.size();
        int cell = bigKnobArea.getWidth() / n;
        auto inner = s.area.withTrimmedTop (30);
        for (auto* k : s.knobs)
        {
            auto c = inner.removeFromLeft (cell).reduced (4, 2);
            k->name.setBounds (c.removeFromTop (20));
            k->slider.setBounds (c);
        }
    }
    area.removeFromTop (10);

    if (simpleMode)
    {
        // Simple: only the Center Output section (last) + meters
        auto& s = sections.back();
        s.area = area.removeFromTop (150);
        int n = (int) s.knobs.size();
        int cell = s.area.getWidth() / n;
        auto inner = s.area.withTrimmedTop (30);
        for (auto* k : s.knobs)
        {
            auto c = inner.removeFromLeft (cell).reduced (4, 2);
            k->name.setBounds (c.removeFromTop (20));
            k->slider.setBounds (c);
        }
        area.removeFromTop (10);
        meterArea = area;
        return;
    }

    // Advanced: rows of sections 1..7 (indices 1-7)
    auto rowA = area.removeFromTop (190);
    area.removeFromTop (10);
    auto rowB = area.removeFromTop (190);
    area.removeFromTop (10);
    auto rowC = area.removeFromTop (150);
    area.removeFromTop (10);
    meterArea = area;
    layoutRow (rowA, 1, 4);
    layoutRow (rowB, 4, 6);
    layoutRow (rowC, 6, 8);
}

void AutoTuneAudioProcessorEditor::layoutRow (juce::Rectangle<int> row, size_t first, size_t last)
{
    int totalKnobs = 0;
    for (auto i = first; i < last; ++i)
        totalKnobs += (int) sections[i].knobs.size();
    const int gap = 8;
    const int cell = (row.getWidth() - gap * (int) (last - first - 1)) / totalKnobs;
    for (auto i = first; i < last; ++i)
    {
        auto& s = sections[i];
        s.area = row.removeFromLeft (cell * (int) s.knobs.size());
        row.removeFromLeft (gap);
        auto inner = s.area.withTrimmedTop (30);
        for (auto* k : s.knobs)
        {
            auto c = inner.removeFromLeft (cell).reduced (4, 2);
            k->name.setBounds (c.removeFromTop (20));
            k->slider.setBounds (c);
        }
    }
}

//==============================================================================
void AutoTuneAudioProcessorEditor::timerCallback()
{
    auto toFraction = [] (float linear)
    {
        const float db = juce::Decibels::gainToDecibels (linear, -60.0f);
        return juce::jlimit (0.0f, 1.0f, juce::jmap (db, -60.0f, 0.0f, 0.0f, 1.0f));
    };
    smoothIn  = juce::jmax (toFraction (audioProcessor.inputLevel.load()),  smoothIn  * 0.9f);
    smoothOut = juce::jmax (toFraction (audioProcessor.outputLevel.load()), smoothOut * 0.9f);
    smoothGR  = juce::jmax (juce::jlimit (0.0f, 1.0f, audioProcessor.gainReductionDb.load() / 12.0f),
                            smoothGR * 0.9f);
    int key = 0, scale = 1;
    if (auto* p = dynamic_cast<juce::AudioParameterChoice*> (audioProcessor.apvts.getParameter ("key")))
        key = p->getIndex();
    if (auto* p = dynamic_cast<juce::AudioParameterChoice*> (audioProcessor.apvts.getParameter ("scale")))
        scale = p->getIndex();
    pitchDisplay.setPitch (audioProcessor.detectedFreqHz.load(),
                           audioProcessor.targetFreqHz.load(),
                           audioProcessor.correctionCents.load(),
                           audioProcessor.pitchConfidence.load(), key, scale);
    repaint (meterArea);
}
