#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "Engine.h"

using APVTS = juce::AudioProcessorValueTreeState;
struct Knob { const char* id; const char* name; float lo, hi, def, mid; };
static const Knob knobs[] = {
    { "volume", "Volume", -48, 6, -6, -12 }, { "upper", "Nivel Upper", 0, 1, 1, 0.5f },
    { "lower", "Nivel Lower", 0, 1, 0.8f, 0.5f }, { "cutoff", "Cutoff", 80, 20000, 20000, 1500 },
    { "resonance", "Resonance", 0, 1, 0, 0.5f }, { "attack", "Attack", 0.001f, 5, 0.005f, 0.3f },
    { "decay", "Decay", 0.01f, 5, 0.1f, 0.5f }, { "sustain", "Sustain", 0, 1, 1, 0.5f },
    { "release", "Release", 0.01f, 8, 0.3f, 1 }, { "chorus", "Chorus", 0, 1, 0, 0.5f },
    { "reverb", "Reverb", 0, 1, 0.2f, 0.5f } };
constexpr int numKnobs = 11;
enum Mode { single = 0, split, dual, superLayer };

static APVTS::ParameterLayout layout()
{
    APVTS::ParameterLayout l;
    for (auto& k : knobs)
    {
        juce::NormalisableRange<float> r (k.lo, k.hi);
        r.setSkewForCentre (k.mid);
        l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { k.id, 1 }, k.name, r, k.def));
    }
    auto addInt = [&l] (const char* id, const char* name, int lo, int hi, int def)
    { l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { id, 1 }, name, lo, hi, def)); };
    l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "mode", 1 }, "Modo",
           juce::StringArray { "Single", "Split", "Dual", "Super Layer" }, 0));
    l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "touch", 1 }, "Key Touch",
           juce::StringArray { "Light", "Medium", "Heavy" }, 1));
    addInt ("splitpoint", "Ponto do split", 0, 127, 60);
    addInt ("layers", "Camadas", 2, 5, 3);
    addInt ("detune", "Detune", 0, 30, 10);
    addInt ("transpose", "Transpose", -5, 6, 0);
    addInt ("octave", "Oitava", -3, 3, 0);
    return l;
}

class XS30 : public juce::AudioProcessor
{
public:
    XS30() : AudioProcessor (BusesProperties().withOutput ("Saida", juce::AudioChannelSet::stereo(), true)),
             state (*this, nullptr, "XS30", layout())
    {
        for (auto& part : parts)
        {
            for (int i = 0; i < 48; ++i) part.synth.addVoice (new SamplerVoice (part.instrument, part.params));
            part.synth.addSound (new AnySound());
        }
    }
    void prepareToPlay (double sr, int block) override
    {
        for (auto& part : parts) part.synth.setCurrentPlaybackSampleRate (sr);
        temp.setSize (2, block);
        filter.prepare ({ sr, (juce::uint32) block, 2 });
        chorus.prepare ({ sr, (juce::uint32) block, 2 });
        chorus.setRate (0.8f); chorus.setDepth (0.25f); chorus.setCentreDelay (9.0f); chorus.setFeedback (0.0f);
        reverb.setSampleRate (sr);
        keyboard.reset();
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override
    { return b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    float value (const char* id) const { return state.getRawParameterValue (id)->load(); }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals nd;
        buf.clear();
        const juce::ScopedLock sl (lock);
        const int n = buf.getNumSamples();
        keyboard.processNextMidiBuffer (midi, 0, n, true);
        route (midi);

        const int mode = (int) value ("mode");
        for (int i = 0; i < 2; ++i)
        {
            auto& part = parts[i];
            part.params.adsr = { value ("attack"), value ("decay"), value ("sustain"), value ("release") };
            part.params.copies = mode == superLayer ? (int) value ("layers") : 1;
            part.params.detune = value ("detune");
            temp.setSize (2, n, false, false, true);
            temp.clear();
            part.synth.renderNextBlock (temp, part.midi, 0, n);
            const float gain = value (i == 0 ? "upper" : "lower");
            for (int ch = 0; ch < 2; ++ch) buf.addFrom (ch, 0, temp, ch, 0, n, gain);
        }

        juce::dsp::AudioBlock<float> block (buf);
        juce::dsp::ProcessContextReplacing<float> context (block);
        filter.setCutoffFrequency (juce::jmin (value ("cutoff"), (float) getSampleRate() * 0.45f));
        filter.setResonance (0.707f + value ("resonance") * 6.0f);
        filter.process (context);
        chorus.setMix (value ("chorus") * 0.5f);
        chorus.process (context);

        juce::Reverb::Parameters rp;
        rp.roomSize = 0.7f; rp.wetLevel = value ("reverb") * 0.35f; rp.dryLevel = 0.5f;
        reverb.setParameters (rp);
        reverb.processStereo (buf.getWritePointer (0), buf.getWritePointer (1), n);
        buf.applyGain (juce::Decibels::decibelsToGain (value ("volume")));
    }

    // Chamado só pela interface: carrega fora do áudio e troca com trava
    juce::String loadTimbre (int index, const juce::File& f)
    {
        auto next = loader.load (f);
        if (next->regions.empty()) return "Nao consegui carregar: " + f.getFileName();
        auto msg = f.getFileNameWithoutExtension();
        if (! next->errors.isEmpty()) msg << "  (" << next->errors.size() << " amostra(s) com erro)";
        setInstrument (index, next);
        parts[index].file = f;
        return msg;
    }
    juce::String partName (int i) const
    { return parts[i].file == juce::File() ? juce::String ("(vazio)") : parts[i].file.getFileNameWithoutExtension(); }

    // ----- favoritos -----
    juce::File favoritesFile() const
    { return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("XS30Favoritos.xml"); }
    bool hasFavorite (int i) const
    {
        auto xml = juce::parseXML (favoritesFile());
        return xml != nullptr && xml->getChildByName ("F" + juce::String (i)) != nullptr;
    }
    bool saveFavorite (int i)
    {
        auto xml = juce::parseXML (favoritesFile());
        if (xml == nullptr) xml = std::make_unique<juce::XmlElement> ("Favoritos");
        const auto tag = "F" + juce::String (i);
        if (auto* old = xml->getChildByName (tag)) xml->removeChildElement (old, true);
        auto* slot = xml->createNewChildElement (tag);
        if (auto current = snapshot().createXml()) slot->addChildElement (current.release());
        return xml->writeTo (favoritesFile());
    }
    bool loadFavorite (int i)
    {
        auto xml = juce::parseXML (favoritesFile());
        if (xml == nullptr) return false;
        auto* slot = xml->getChildByName ("F" + juce::String (i));
        if (slot == nullptr || slot->getFirstChildElement() == nullptr) return false;
        restore (juce::ValueTree::fromXml (*slot->getFirstChildElement()), false);
        return true;
    }

    void getStateInformation (juce::MemoryBlock& mb) override
    {
        if (auto xml = snapshot().createXml()) copyXmlToBinary (*xml, mb);
    }
    void setStateInformation (const void* d, int size) override
    {
        if (auto xml = getXmlFromBinary (d, size)) restore (juce::ValueTree::fromXml (*xml), true);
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
    std::atomic<bool> learnSplit { false };

private:
    struct Part
    {
        std::shared_ptr<Instrument> instrument;
        VoiceParams params;
        juce::Synthesiser synth;
        juce::File file;
        juce::MidiBuffer midi;
    };

    void setInstrument (int index, std::shared_ptr<Instrument> next)
    {
        const juce::ScopedLock sl (lock);
        parts[index].synth.allNotesOff (0, false);
        std::swap (parts[index].instrument, next);
    }

    juce::ValueTree snapshot()
    {
        auto t = state.copyState();
        t.setProperty ("folder", folder.getFullPathName(), nullptr);
        t.setProperty ("timbre", parts[0].file.getFullPathName(), nullptr);
        t.setProperty ("timbre2", parts[1].file.getFullPathName(), nullptr);
        return t;
    }
    void restore (juce::ValueTree t, bool withFolder)
    {
        state.replaceState (t);
        auto dir = t["folder"].toString();
        if (withFolder && dir.isNotEmpty()) folder = juce::File (dir);
        const juce::String paths[] = { t["timbre"].toString(), t["timbre2"].toString() };
        for (int i = 0; i < 2; ++i)
        {
            if (paths[i].isNotEmpty() && juce::File (paths[i]).existsAsFile())
            {
                if (juce::File (paths[i]) != parts[i].file) loadTimbre (i, juce::File (paths[i]));
            }
            else { setInstrument (i, nullptr); parts[i].file = juce::File(); }
        }
    }

    // Distribui o MIDI entre Upper e Lower (split, dual, transpose, key touch)
    void route (const juce::MidiBuffer& midi)
    {
        for (auto& part : parts) part.midi.clear();
        const int mode = (int) value ("mode");
        const int shift = (int) value ("transpose") + 12 * (int) value ("octave");
        const int point = (int) value ("splitpoint");
        const int touch = (int) value ("touch");
        const float curve = touch == 0 ? 0.6f : (touch == 2 ? 1.6f : 1.0f);

        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            const int at = meta.samplePosition;
            if (! m.isNoteOnOrOff())
            {
                for (auto& part : parts) part.midi.addEvent (m, at);
                continue;
            }
            const int ch = m.getChannel(), key = m.getNoteNumber();
            auto& h = held[ch - 1][key];
            // solta exatamente o que foi tocado, mesmo se o modo ou transpose mudou
            for (int i = 0; i < 2; ++i)
                if (h.note[i] > 0)
                {
                    parts[i].midi.addEvent (juce::MidiMessage::noteOff (ch, h.note[i] - 1), at);
                    h.note[i] = 0;
                }
            if (! m.isNoteOn()) continue;
            if (learnSplit.exchange (false)) pendingSplit = key;

            const int note = juce::jlimit (0, 127, key + shift);
            const auto vel = (juce::uint8) juce::jlimit (1, 127, juce::roundToInt (std::pow (m.getFloatVelocity(), curve) * 127.0f));
            const bool toUpper = mode != split || key >= point;
            const bool toLower = mode == dual || (mode == split && key < point);
            const bool use[] = { toUpper, toLower };
            for (int i = 0; i < 2; ++i)
                if (use[i])
                {
                    parts[i].midi.addEvent (juce::MidiMessage::noteOn (ch, note, vel), at);
                    h.note[i] = note + 1;
                }
        }
    }

public:
    std::atomic<int> pendingSplit { -1 };
private:
    struct Held { int note[2] = { 0, 0 }; };
    Held held[16][128];
    juce::CriticalSection lock;
    Loader loader;
    Part parts[2];
    juce::AudioBuffer<float> temp;
    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::dsp::Chorus<float> chorus;
    juce::Reverb reverb;
};

static const char* categoryNames[] = { "Todos", "Piano", "Organ/Key", "Strings", "Brass",
    "Guitar/Bass", "Synth", "Pad/FX", "World", "Drums", "Sample" };

// Descobre a categoria pelo nome da primeira subpasta
static int categoryFor (const juce::String& folderName)
{
    static const char* words[] = { "", "piano", "organ,orgao,keyboard,teclado", "string,corda", "brass,metais,sopro",
        "guitar,bass,violao,baixo", "synth,sint", "pad,fx", "world,other,outros", "drum,bateria,perc", "sample" };
    if (folderName.isEmpty()) return 10;
    for (int i = 1; i <= 10; ++i)
        for (auto& w : juce::StringArray::fromTokens (words[i], ",", ""))
            if (folderName.containsIgnoreCase (w)) return i;
    return 8;
}

class Editor : public juce::AudioProcessorEditor, private juce::ListBoxModel, private juce::Timer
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
        for (int i = 0; i < 11; ++i)
        {
            cats[i].setButtonText (categoryNames[i]);
            cats[i].onClick = [this, i] { current = i; filterList(); refresh(); };
            add (cats[i]);
        }
        addAndMakeVisible (list);
        list.setModel (this);
        list.setColour (juce::ListBox::backgroundColourId, juce::Colour (0xff101418));

        for (int i = 0; i < 2; ++i)
        {
            partButtons[i].onClick = [this, i] { editing = i; refresh(); };
            add (partButtons[i]);
        }
        static const char* modeNames[] = { "Single", "Split", "Dual", "Super Layer" };
        for (int i = 0; i < 4; ++i)
        {
            modes[i].setButtonText (modeNames[i]);
            modes[i].onClick = [this, i] { setParam ("mode", (float) i); if (i == 0 || i == superLayer) editing = 0; refresh(); };
            add (modes[i]);
        }
        add (learn);
        learn.onClick = [this] { proc.learnSplit = ! proc.learnSplit.load(); refresh(); };

        static const char* boxIds[] = { "splitpoint", "layers", "detune", "transpose", "octave", "touch" };
        static const char* boxNames[] = { "Ponto split", "Camadas", "Detune", "Transpose", "Oitava", "Key Touch" };
        for (int i = 0; i < 6; ++i)
        {
            auto* param = proc.state.getParameter (boxIds[i]);
            if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (param))
                boxes[i].addItemList (choice->choices, 1);
            else
            {
                auto range = param->getNormalisableRange();
                for (int v = (int) range.start; v <= (int) range.end; ++v)
                    boxes[i].addItem (i == 0 ? juce::MidiMessage::getMidiNoteName (v, true, true, 4) : juce::String (v),
                                      v - (int) range.start + 1);
            }
            addAndMakeVisible (boxes[i]);
            boxAttach[i] = std::make_unique<APVTS::ComboBoxAttachment> (proc.state, boxIds[i], boxes[i]);
            boxLabels[i].setText (boxNames[i], juce::dontSendNotification);
            addAndMakeVisible (boxLabels[i]);
        }

        for (int i = 0; i < numKnobs; ++i)
        {
            auto& s = sliders[i];
            s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 18);
            addAndMakeVisible (s);
            attach[i] = std::make_unique<APVTS::SliderAttachment> (proc.state, knobs[i].id, s);
            s.textFromValueFunction = [] (double v) { return juce::String (v, v >= 100 ? 0 : (v < 0.1 && v > 0 ? 3 : 2)); };
            s.updateText();
            labels[i].setText (knobs[i].name, juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (labels[i]);
        }

        add (store);
        store.setClickingTogglesState (true);
        for (int i = 0; i < 10; ++i)
        {
            favs[i].setButtonText (juce::String (i));
            favs[i].onClick = [this, i] { favorite (i); };
            add (favs[i]);
        }

        addAndMakeVisible (display);
        display.setJustificationType (juce::Justification::centred);
        display.setColour (juce::Label::backgroundColourId, juce::Colour (0xff0b2b33));
        display.setColour (juce::Label::textColourId, juce::Colour (0xff7ff0ff));
        display.setFont (juce::FontOptions (19.0f, juce::Font::bold));

        keys.setOctaveForMiddleC (4);
        addAndMakeVisible (keys);
        setSize (1000, 640);
        scan();
        refresh();
        startTimerHz (8);
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff23272e));
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
        g.drawText ("XS-30  SAMPLER", 14, 8, 300, 30, juce::Justification::centredLeft);
        g.setFont (juce::FontOptions (14.0f));
        g.drawText ("Favoritos", 310, 498, 80, 28, juce::Justification::centredLeft);
    }
    void resized() override
    {
        choose.setBounds (820, 10, 166, 28);
        for (int i = 0; i < 11; ++i) cats[i].setBounds (14 + (i % 6) * 163, 46 + (i / 6) * 32, 157, 28);
        list.setBounds (14, 116, 280, 410);
        display.setBounds (310, 116, 676, 52);
        for (int i = 0; i < 2; ++i) partButtons[i].setBounds (310 + i * 340, 174, 336, 30);
        for (int i = 0; i < 4; ++i) modes[i].setBounds (310 + i * 128, 210, 122, 28);
        learn.setBounds (826, 210, 160, 28);
        for (int i = 0; i < 6; ++i)
        {
            boxLabels[i].setBounds (310 + i * 113, 242, 108, 18);
            boxes[i].setBounds (310 + i * 113, 260, 108, 26);
        }
        for (int i = 0; i < numKnobs; ++i)
        {
            int x = 310 + (i % 6) * 113, y = 296 + (i / 6) * 100;
            labels[i].setBounds (x, y, 108, 18);
            sliders[i].setBounds (x, y + 18, 108, 78);
        }
        for (int i = 0; i < 10; ++i) favs[i].setBounds (392 + i * 45, 498, 41, 28);
        store.setBounds (856, 498, 130, 28);
        keys.setBounds (14, 540, 972, 88);
    }
private:
    void add (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff1f6f80));
        addAndMakeVisible (b);
    }
    void setParam (const char* id, float v)
    {
        auto* p = proc.state.getParameter (id);
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (v));
        p->endChangeGesture();
    }
    void timerCallback() override
    {
        const int key = proc.pendingSplit.exchange (-1);
        if (key >= 0) setParam ("splitpoint", (float) key);
        refresh();
    }
    void refresh()
    {
        const int mode = (int) proc.value ("mode");
        if (mode == single || mode == superLayer) editing = 0;
        for (int i = 0; i < 11; ++i) cats[i].setToggleState (i == current, juce::dontSendNotification);
        for (int i = 0; i < 4; ++i) modes[i].setToggleState (i == mode, juce::dontSendNotification);
        for (int i = 0; i < 2; ++i)
        {
            partButtons[i].setButtonText ((i == 0 ? "UPPER: " : "LOWER: ") + proc.partName (i));
            partButtons[i].setToggleState (i == editing, juce::dontSendNotification);
        }
        partButtons[1].setEnabled (mode == split || mode == dual);
        learn.setToggleState (proc.learnSplit.load(), juce::dontSendNotification);
        learn.setButtonText (proc.learnSplit.load() ? "Toque uma tecla..." : "Definir split");
        learn.setEnabled (mode == split);
        boxes[0].setEnabled (mode == split);
        boxes[1].setEnabled (mode == superLayer);
        boxes[2].setEnabled (mode == superLayer);
        for (int i = 0; i < 10; ++i) favs[i].setToggleState (proc.hasFavorite (i), juce::dontSendNotification);
    }
    void favorite (int i)
    {
        if (store.getToggleState())
        {
            const bool ok = proc.saveFavorite (i);
            store.setToggleState (false, juce::dontSendNotification);
            message ((ok ? "Favorito gravado: " : "Erro ao gravar favorito ") + juce::String (i));
        }
        else
            message (proc.loadFavorite (i) ? "Favorito " + juce::String (i) + ": " + proc.partName (0)
                                           : "Favorito " + juce::String (i) + " vazio");
        refresh();
    }
    void message (const juce::String& m) { display.setText (m, juce::dontSendNotification); }
    void scan()
    {
        proc.folder.createDirectory();
        all = proc.folder.findChildFiles (juce::File::findFiles, true, "*.sfz");
        const auto sfz = all;
        // WAV que pertence a um SFZ não aparece sozinho na lista
        for (auto& w : proc.folder.findChildFiles (juce::File::findFiles, true, "*.wav"))
        {
            bool used = false;
            for (auto& s : sfz)
                if (s.getParentDirectory() != proc.folder && w.isAChildOf (s.getParentDirectory())) used = true;
            if (! used) all.add (w);
        }
        all.sort();
        message (all.isEmpty() ? "Escolha a pasta de timbres" : "Escolha um timbre na lista");
        filterList();
    }
    void filterList()
    {
        shown.clear();
        for (auto& f : all)
        {
            auto rel = f.getRelativePathFrom (proc.folder).replaceCharacter ('\\', '/');
            auto top = rel.containsChar ('/') ? rel.upToFirstOccurrenceOf ("/", false, false) : juce::String();
            if (current == 0 || categoryFor (top) == current) shown.add (f);
        }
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
        {
            message (proc.loadTimbre (editing, shown[row]));
            refresh();
        }
    }

    XS30& proc;
    juce::TextButton choose { "Pasta de timbres..." }, learn { "Definir split" }, store { "Gravar favorito" };
    juce::TextButton cats[11], partButtons[2], modes[4], favs[10];
    juce::ComboBox boxes[6];
    juce::ListBox list;
    juce::Label display, boxLabels[6], labels[numKnobs];
    juce::Slider sliders[numKnobs];
    std::unique_ptr<APVTS::SliderAttachment> attach[numKnobs];
    std::unique_ptr<APVTS::ComboBoxAttachment> boxAttach[6];
    juce::MidiKeyboardComponent keys;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Array<juce::File> all, shown;
    int current = 0, editing = 0;
};

juce::AudioProcessorEditor* XS30::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new XS30(); }
