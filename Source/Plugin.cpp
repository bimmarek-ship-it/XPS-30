#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "Engine.h"

using APVTS = juce::AudioProcessorValueTreeState;
struct Knob { const char* id; const char* name; float lo, hi, def, mid; };
static const Knob knobs[] = {
    { "volume", "Volume", -48, 6, -6, -12 }, { "attack", "Ataque", 0.001f, 5, 0.005f, 0.3f },
    { "decay", "Decay", 0.01f, 5, 0.1f, 0.5f }, { "sustain", "Sustain", 0, 1, 1, 0.5f },
    { "release", "Release", 0.01f, 8, 0.3f, 1 }, { "cutoff", "Filtro", 80, 20000, 20000, 1500 },
    { "reverb", "Reverb", 0, 1, 0.2f, 0.5f } };

static APVTS::ParameterLayout layout()
{
    APVTS::ParameterLayout l;
    for (auto& k : knobs)
    {
        juce::NormalisableRange<float> r (k.lo, k.hi);
        r.setSkewForCentre (k.mid);
        l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { k.id, 1 }, k.name, r, k.def));
    }
    return l;
}

class XS30 : public juce::AudioProcessor
{
public:
    XS30() : AudioProcessor (BusesProperties().withOutput ("Saida", juce::AudioChannelSet::stereo(), true)),
             state (*this, nullptr, "XS30", layout())
    {
        for (int i = 0; i < 64; ++i) synth.addVoice (new SamplerVoice (instrument, params));
        synth.addSound (new AnySound());
    }
    void prepareToPlay (double sr, int block) override
    {
        synth.setCurrentPlaybackSampleRate (sr);
        filter.prepare ({ sr, (juce::uint32) block, 2 });
        reverb.setSampleRate (sr);
        keyboard.reset();
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override
    { return b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals nd;
        buf.clear();
        const juce::ScopedLock sl (lock);
        auto v = [this] (const char* id) { return state.getRawParameterValue (id)->load(); };
        params.adsr = { v ("attack"), v ("decay"), v ("sustain"), v ("release") };
        keyboard.processNextMidiBuffer (midi, 0, buf.getNumSamples(), true);
        synth.renderNextBlock (buf, midi, 0, buf.getNumSamples());

        filter.setCutoffFrequency (juce::jmin (v ("cutoff"), (float) getSampleRate() * 0.45f));
        juce::dsp::AudioBlock<float> block (buf);
        filter.process (juce::dsp::ProcessContextReplacing<float> (block));

        juce::Reverb::Parameters rp;
        rp.roomSize = 0.7f; rp.wetLevel = v ("reverb") * 0.35f; rp.dryLevel = 0.5f;
        reverb.setParameters (rp);
        reverb.processStereo (buf.getWritePointer (0), buf.getWritePointer (1), buf.getNumSamples());
        buf.applyGain (juce::Decibels::decibelsToGain (v ("volume")));
    }

    // Chamado só pela interface: carrega fora do áudio e troca com trava
    juce::String loadTimbre (const juce::File& f)
    {
        auto next = loader.load (f);
        if (next->regions.empty()) return "Nao consegui carregar: " + f.getFileName();
        auto msg = f.getFileNameWithoutExtension();
        if (! next->errors.isEmpty()) msg << "  (" << next->errors.size() << " amostra(s) com erro)";
        {
            const juce::ScopedLock sl (lock);
            synth.allNotesOff (0, false);
            std::swap (instrument, next);
        }
        timbre = f;
        status = msg;
        return msg;
    }

    void getStateInformation (juce::MemoryBlock& mb) override
    {
        auto t = state.copyState();
        t.setProperty ("folder", folder.getFullPathName(), nullptr);
        t.setProperty ("timbre", timbre.getFullPathName(), nullptr);
        if (auto xml = t.createXml()) copyXmlToBinary (*xml, mb);
    }
    void setStateInformation (const void* d, int n) override
    {
        if (auto xml = getXmlFromBinary (d, n))
        {
            auto t = juce::ValueTree::fromXml (*xml);
            state.replaceState (t);
            auto dir = t["folder"].toString(), file = t["timbre"].toString();
            if (dir.isNotEmpty()) folder = juce::File (dir);
            if (file.isNotEmpty() && juce::File (file).existsAsFile()) loadTimbre (juce::File (file));
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "XS-30 Sampler"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 8.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    APVTS state;
    juce::MidiKeyboardState keyboard;
    juce::File folder = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("XS30 Timbres");
    juce::File timbre;
    juce::String status { "Escolha a pasta de timbres" };

private:
    juce::CriticalSection lock;
    Loader loader;
    std::shared_ptr<Instrument> instrument;
    VoiceParams params;
    juce::Synthesiser synth;
    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::Reverb reverb;
};

class Editor : public juce::AudioProcessorEditor, private juce::ListBoxModel
{
public:
    explicit Editor (XS30& p) : AudioProcessorEditor (p), proc (p),
        keys (p.keyboard, juce::MidiKeyboardComponent::horizontalKeyboard)
    {
        addAndMakeVisible (choose);
        choose.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Pasta de timbres", proc.folder);
            juce::Component::SafePointer<Editor> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [safe] (const juce::FileChooser& c)
                {
                    if (safe != nullptr && c.getResult().isDirectory()) { safe->proc.folder = c.getResult(); safe->scan(); }
                });
        };
        addAndMakeVisible (category);
        category.onChange = [this] { filterList(); };
        addAndMakeVisible (list);
        list.setModel (this);
        list.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xff101418));
        addAndMakeVisible (display);
        display.setJustificationType (juce::Justification::centred);
        display.setColour (juce::Label::backgroundColourId, juce::Colour (0xff0b2b33));
        display.setColour (juce::Label::textColourId, juce::Colour (0xff7ff0ff));
        display.setFont (juce::FontOptions (20.0f, juce::Font::bold));
        display.setText (proc.status, juce::dontSendNotification);
        for (int i = 0; i < 7; ++i)
        {
            auto& s = sliders[i];
            s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 18);
            addAndMakeVisible (s);
            attach[i] = std::make_unique<APVTS::SliderAttachment> (proc.state, knobs[i].id, s);
            s.textFromValueFunction = [] (double v) { return juce::String (v, v >= 100 ? 0 : 2); };
            s.updateText();
            labels[i].setText (knobs[i].name, juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (labels[i]);
        }
        addAndMakeVisible (keys);
        setSize (820, 500);
        scan();
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff23272e));
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
        g.drawText ("XS-30  SAMPLER", 14, 8, 300, 32, juce::Justification::centredLeft);
    }
    void resized() override
    {
        choose.setBounds (640, 12, 166, 28);
        display.setBounds (300, 52, 506, 50);
        category.setBounds (14, 52, 270, 28);
        list.setBounds (14, 86, 270, 310);
        for (int i = 0; i < 7; ++i)
        {
            int x = 300 + (i % 4) * 126, y = 120 + (i / 4) * 130;
            labels[i].setBounds (x, y, 120, 20);
            sliders[i].setBounds (x, y + 20, 120, 100);
        }
        keys.setBounds (14, 406, 792, 84);
    }
private:
    void scan()
    {
        proc.folder.createDirectory();
        all = proc.folder.findChildFiles (juce::File::findFiles, true, "*.sfz");
        // WAV só conta se a pasta dele não fizer parte de um SFZ
        for (auto& w : proc.folder.findChildFiles (juce::File::findFiles, true, "*.wav"))
        {
            bool used = false;
            for (auto& s : all)
                if (s.hasFileExtension ("sfz") && w.isAChildOf (s.getParentDirectory())) used = true;
            if (! used) all.add (w);
        }
        all.sort();
        juce::StringArray cats;
        for (auto& f : all) cats.addIfNotAlreadyThere (categoryOf (f));
        category.clear (juce::dontSendNotification);
        category.addItem ("Todos", 1);
        for (int i = 0; i < cats.size(); ++i) category.addItem (cats[i], i + 2);
        category.setSelectedId (1, juce::dontSendNotification);
        filterList();
    }
    juce::String categoryOf (const juce::File& f) const
    {
        auto rel = f.getRelativePathFrom (proc.folder).replaceCharacter ('\\', '/');
        return rel.containsChar ('/') ? rel.upToFirstOccurrenceOf ("/", false, false) : juce::String ("Geral");
    }
    void filterList()
    {
        shown.clear();
        for (auto& f : all)
            if (category.getSelectedId() == 1 || categoryOf (f) == category.getText()) shown.add (f);
        list.deselectAllRows();
        list.updateContent();
        list.repaint();
    }
    int getNumRows() override { return shown.size(); }
    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool sel) override
    {
        if (sel) g.fillAll (juce::Colour (0xff1f6f80));
        g.setColour (juce::Colours::white);
        if (row < shown.size())
            g.drawText (shown[row].getFileNameWithoutExtension(), 8, 0, w - 10, h, juce::Justification::centredLeft);
    }
    void selectedRowsChanged (int row) override
    {
        if (row >= 0 && row < shown.size())
            display.setText (proc.loadTimbre (shown[row]), juce::dontSendNotification);
    }

    XS30& proc;
    juce::TextButton choose { "Pasta de timbres..." };
    juce::ComboBox category;
    juce::ListBox list;
    juce::Label display, labels[7];
    juce::Slider sliders[7];
    std::unique_ptr<APVTS::SliderAttachment> attach[7];
    juce::MidiKeyboardComponent keys;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Array<juce::File> all, shown;
};

juce::AudioProcessorEditor* XS30::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new XS30(); }
