#pragma once
#include <JuceHeader.h>
#include "PluginProcessor.h"

// Live pitch display: detected note -> target note, cents bar, piano strip.
class PitchDisplay : public juce::Component
{
public:
    void setPitch (float detectedHz, float targetHz, float cents, float confidence,
                   int key, int scale);
    void paint (juce::Graphics& g) override;
private:
    float detHz = 0.0f, tgtHz = 0.0f, cents = 0.0f, conf = 0.0f;
    int key = 0, scale = 1;
};

class AutoTuneAudioProcessorEditor : public juce::AudioProcessorEditor,
                                     private juce::Timer
{
public:
    explicit AutoTuneAudioProcessorEditor (AutoTuneAudioProcessor&);
    ~AutoTuneAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Knob
    {
        juce::Slider slider;
        juce::Label name;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };
    struct Section
    {
        juce::String title;
        juce::Colour colour;
        juce::Rectangle<int> area;
        std::vector<Knob*> knobs;
        bool advanced = true; // hidden in Simple mode
    };

    void timerCallback() override;
    void beginSection (const juce::String& title, juce::Colour colour, bool advanced = true);
    void addKnob (const juce::String& paramId, const juce::String& label,
                  const juce::String& tip, const juce::String& suffix);
    void layoutRow (juce::Rectangle<int> row, size_t first, size_t last);
    void applySimpleMode();

    AutoTuneAudioProcessor& audioProcessor;
    juce::OwnedArray<Knob> knobs;
    std::vector<Section> sections;
    juce::OwnedArray<juce::TextButton> presetButtons;
    juce::ComboBox keyBox, scaleBox;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> keyAttach, scaleAttach;
    juce::ToggleButton tuneToggle, simpleToggle;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> tuneAttach;
    juce::TooltipWindow tooltip { this, 400 };
    PitchDisplay pitchDisplay;
    juce::Rectangle<int> meterArea, pitchArea, bigKnobArea;
    float smoothIn = 0.0f, smoothOut = 0.0f, smoothGR = 0.0f;
    bool simpleMode = true;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AutoTuneAudioProcessorEditor)
};
