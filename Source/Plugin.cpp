#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "Engine.h"

using APVTS = juce::AudioProcessorValueTreeState;
struct Knob { const char* id; const char* name; float lo, hi, def, mid; };
static const Knob knobs[] = {
    { "volume", "Volume", -48, 6, -6, -12 }, { "upper", "Pista 1", 0, 1, 1, 0.5f },
    { "lower", "Pista 2", 0, 1, 0.8f, 0.5f }, { "cutoff", "Cutoff", 80, 20000, 20000, 1500 },
    { "resonance", "Resonance", 0, 1, 0, 0.5f }, { "attack", "Attack", 0.001f, 5, 0.005f, 0.3f },
    { "decay", "Decay", 0.01f, 5, 0.1f, 0.5f }, { "sustain", "Sustain", 0, 1, 1, 0.5f },
    { "release", "Release", 0.01f, 8, 0.3f, 1 }, { "chorus", "Chorus", 0, 1, 0, 0.5f },
    { "reverb", "Reverb", 0, 1, 0.2f, 0.5f }, { "level3", "Pista 3", 0, 1, 0.8f, 0.5f },
    { "level4", "Pista 4", 0, 1, 0.8f, 0.5f } };
constexpr int numKnobs = 13;
constexpr int numTracks = 4;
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
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "padlevel", 1 }, "Nivel dos pads",
           juce::NormalisableRange<float> (0.0f, 1.0f), 0.8f));
    l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "padloop", 1 }, "Loop dos pads", false));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "modulation", 1 }, "Modulation",
           juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f));
    for (int i = 1; i <= numTracks; ++i)
        l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "on" + juce::String (i), 1 },
               "Pista " + juce::String (i) + " ligada", true));
    addInt ("splitpoint", "Ponto do split", 0, 127, 60);
    addInt ("layers", "Camadas", 2, 5, 3);
    addInt ("detune", "Detune", 0, 30, 10);
    addInt ("transpose", "Transpose", -5, 6, 0);
    addInt ("octave", "Oitava", -3, 3, 0);
    return l;
}

class XS30 : public juce::AudioProcessor, private juce::AsyncUpdater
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
        loadAssigns();
    }
    ~XS30() override { cancelPendingUpdate(); }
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
        const int wheel = uiBend.exchange (-1);
        if (wheel >= 0) midi.addEvent (juce::MidiMessage::pitchWheel (1, wheel), 0);
        applyAssigns (midi);
        route (midi);

        const int mode = (int) value ("mode");
        static const char* levels[] = { "upper", "lower", "level3", "level4" };
        static const char* switches[] = { "on1", "on2", "on3", "on4" };
        for (int i = 0; i < numTracks; ++i)
        {
            auto& part = parts[i];
            part.params.adsr = { value ("attack"), value ("decay"), value ("sustain"), value ("release") };
            part.params.copies = mode == superLayer && i == 0 ? (int) value ("layers") : 1;
            part.params.detune = value ("detune");
            part.params.mod = value ("modulation");
            temp.setSize (2, n, false, false, true);
            temp.clear();
            part.synth.renderNextBlock (temp, part.midi, 0, n);
            const float gain = value (switches[i]) > 0.5f ? value (levels[i]) : 0.0f;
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
        renderPad (buf);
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
    void clearTrack (int i)
    {
        setInstrument (i, nullptr);
        parts[i].file = juce::File();
    }
    juce::String partName (int i) const
    { return parts[i].file == juce::File() ? juce::String ("(vazio)") : parts[i].file.getFileNameWithoutExtension(); }

    // ----- pads de áudio: um arquivo por vez, como um audio player -----
    bool loadPad (int i, const juce::File& f)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        if (reader == nullptr) return false;
        const auto length = std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 600));
        if (length < 2) return false;
        auto data = std::make_shared<juce::AudioBuffer<float>> (2, (int) length);
        reader->read (data.get(), 0, (int) length, 0, true, true);
        const juce::ScopedLock sl (lock);
        if (playingPad == i) playingPad = -1;
        std::swap (pads[i].data, data);
        pads[i].rate = reader->sampleRate;
        pads[i].file = f;
        return true;
    }
    void clearPad (int i)
    {
        const juce::ScopedLock sl (lock);
        if (playingPad == i) playingPad = -1;
        pads[i] = {};
    }
    juce::File padFile (int i) const { return pads[i].file; }
    void togglePad (int i)
    {
        const juce::ScopedLock sl (lock);
        if (playingPad == i || pads[i].data == nullptr) { playingPad = -1; return; }
        padPosition = 0.0;
        playingPad = i;
    }
    void stopPads() { playingPad = -1; }
    int currentPad() const { return playingPad.load(); }

    // ----- Assign (MIDI learn). Codigo: 0-127 = CC, 1000+nota = tecla/pad -----
    void learn (const juce::String& target)
    {
        const juce::ScopedLock sl (lock);
        learning = target;
    }
    juce::String learningTarget() const { const juce::ScopedLock sl (lock); return learning; }
    int assignedCode (const juce::String& target) const
    {
        const juce::ScopedLock sl (lock);
        for (auto& a : assigns) if (a.second == target) return a.first;
        return -1;
    }
    void unassign (const juce::String& target) // vazio = limpa tudo
    {
        {
            const juce::ScopedLock sl (lock);
            for (auto i = assigns.begin(); i != assigns.end();)
                if (target.isEmpty() || i->second == target) i = assigns.erase (i); else ++i;
            learning.clear();
        }
        saveAssigns();
    }
    void performAction (const juce::String& target)
    {
        if (target.startsWith ("btn:pad") && target != "btn:padloop" && target != "btn:padstop")
            togglePad (target.substring (7).getIntValue());
        else if (target == "btn:padstop") stopPads();
        else if (target == "btn:padloop") setParam ("padloop", value ("padloop") > 0.5f ? 0.0f : 1.0f);
        else if (target.startsWith ("btn:clear")) clearTrack (target.getTrailingIntValue());
        else if (target.startsWith ("btn:on"))
        {
            const auto id = "on" + juce::String (target.getTrailingIntValue() + 1);
            setParam (id.toRawUTF8(), value (id.toRawUTF8()) > 0.5f ? 0.0f : 1.0f);
        }
        else if (target.startsWith ("btn:fav")) loadFavorite (target.substring (7).getIntValue());
        else if (target.startsWith ("btn:mode"))
        {
            const int m = target.substring (8).getIntValue();
            setParam ("mode", (float) ((int) value ("mode") == m ? 0 : m));
        }
        else if (uiAction != nullptr) uiAction (target);
    }
    void setParam (const char* id, float v)
    {
        auto* p = state.getParameter (id);
        p->setValueNotifyingHost (p->convertTo0to1 (v));
    }
    std::function<void (const juce::String&)> uiAction; // ações que dependem da tela
    void flushAssigns() { handleUpdateNowIfNeeded(); }

    // ----- cena: toda a configuração em um arquivo .xs30 -----
    bool saveScene (const juce::File& f)
    {
        juce::XmlElement scene ("CenaXS30");
        if (auto current = snapshot().createXml())
            scene.createNewChildElement ("Estado")->addChildElement (current.release());
        if (auto favs = juce::parseXML (favoritesFile()))
            scene.addChildElement (favs.release()); // os 10 pads de timbres
        auto* list = scene.createNewChildElement ("Assign");
        {
            const juce::ScopedLock sl (lock);
            for (auto& a : assigns)
            {
                auto* e = list->createNewChildElement ("A");
                e->setAttribute ("code", a.first);
                e->setAttribute ("target", a.second);
            }
        }
        return scene.writeTo (f);
    }
    // devolve -1 se não for uma cena; senão, quantos arquivos da cena não foram achados
    int loadScene (const juce::File& f)
    {
        auto scene = juce::parseXML (f);
        if (scene == nullptr || ! scene->hasTagName ("CenaXS30")) return -1;
        auto* holder = scene->getChildByName ("Estado");
        if (holder == nullptr || holder->getFirstChildElement() == nullptr) return -1;
        const auto tree = juce::ValueTree::fromXml (*holder->getFirstChildElement());

        int missing = 0;
        for (auto* key : { "timbre", "timbre2", "timbre3", "timbre4",
                           "pad0", "pad1", "pad2", "pad3", "pad4", "pad5", "pad6", "pad7" })
        {
            const auto path = tree[key].toString();
            if (path.isEmpty()) continue;
            const juce::File file (path);
            if (! (file.existsAsFile() || (sf2::isPreset (file) && file.getParentDirectory().existsAsFile()))) ++missing;
        }
        stopPads();
        restore (tree.createCopy(), true);

        if (auto* favs = scene->getChildByName ("Favoritos")) favs->writeTo (favoritesFile());
        else favoritesFile().deleteFile();
        if (auto* list = scene->getChildByName ("Assign"))
        {
            {
                const juce::ScopedLock sl (lock);
                assigns.clear();
                learning.clear();
                for (auto* e : list->getChildIterator())
                    assigns[e->getIntAttribute ("code")] = e->getStringAttribute ("target");
            }
            saveAssigns();
        }
        return missing;
    }

    // ----- favoritos -----
    juce::File favoritesFile() const
    { return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("XS30Favoritos.xml"); }
    bool hasFavorite (int i) const
    {
        auto xml = juce::parseXML (favoritesFile());
        return xml != nullptr && xml->getChildByName ("F" + juce::String (i)) != nullptr;
    }
    // texto de cada pad: os timbres das 4 pistas (vazio = pad livre)
    juce::StringArray favoriteNames() const
    {
        juce::StringArray names;
        auto xml = juce::parseXML (favoritesFile());
        for (int i = 0; i < 10; ++i)
        {
            juce::StringArray tracks;
            auto* slot = xml != nullptr ? xml->getChildByName ("F" + juce::String (i)) : nullptr;
            if (slot != nullptr && slot->getFirstChildElement() != nullptr)
                for (auto* key : { "timbre", "timbre2", "timbre3", "timbre4" })
                {
                    const auto path = slot->getFirstChildElement()->getStringAttribute (key);
                    if (path.isNotEmpty()) tracks.add (juce::File (path).getFileNameWithoutExtension());
                }
            names.add (slot == nullptr ? juce::String() : (tracks.isEmpty() ? juce::String ("(sem timbre)") : tracks.joinIntoString (" + ")));
        }
        return names;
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
    bool clearFavorite (int i)
    {
        auto xml = juce::parseXML (favoritesFile());
        if (xml == nullptr) return false;
        if (auto* slot = xml->getChildByName ("F" + juce::String (i))) xml->removeChildElement (slot, true);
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
    std::atomic<int> uiBend { -1 }; // alavanca de pitch da tela

private:
    struct Pad
    {
        std::shared_ptr<juce::AudioBuffer<float>> data;
        double rate = 44100.0;
        juce::File file;
    };

    void renderPad (juce::AudioBuffer<float>& buf)
    {
        const int index = playingPad.load();
        if (index < 0 || pads[index].data == nullptr) return;
        const auto& data = *pads[index].data;
        const double step = pads[index].rate / getSampleRate();
        const float gain = value ("padlevel");
        const bool loop = value ("padloop") > 0.5f;
        for (int n = 0; n < buf.getNumSamples(); ++n)
        {
            if (padPosition >= data.getNumSamples() - 1)
            {
                if (! loop) { playingPad = -1; return; }
                padPosition = 0.0;
            }
            const int i = (int) padPosition;
            const float a = (float) (padPosition - i);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* d = data.getReadPointer (ch);
                buf.addSample (ch, n, (d[i] + a * (d[i + 1] - d[i])) * gain);
            }
            padPosition += step;
        }
    }

    static bool isButton (const juce::String& t) { return t.startsWith ("btn:"); }

    // Tira do MIDI o que está atribuído e agenda a ação para a thread da interface
    void applyAssigns (juce::MidiBuffer& midi)
    {
        juce::MidiBuffer rest;
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            const bool cc = m.isController();
            if (! cc && ! m.isNoteOnOrOff()) { rest.addEvent (m, meta.samplePosition); continue; }
            const int code = cc ? m.getControllerNumber() : 1000 + m.getNoteNumber();
            const bool reserved = cc && (code == 64 || code >= 120); // sustain e mensagens de modo
            if (learning.isNotEmpty() && ! reserved && (cc || (m.isNoteOn() && isButton (learning))))
            {
                for (auto i = assigns.begin(); i != assigns.end();)
                    if (i->second == learning) i = assigns.erase (i); else ++i;
                assigns[code] = learning;
                learning.clear();
                if (cc) lastValue[code] = m.getControllerValue();
                push ({}, 0.0f); // só grava
                continue;
            }
            const auto found = assigns.find (code);
            if (found != assigns.end())
            {
                const auto& target = found->second;
                if (! cc) { if (m.isNoteOn()) push (target, 1.0f); continue; }
                const int v = m.getControllerValue();
                if (isButton (target)) { if (v >= 64 && lastValue[code] < 64) push (target, 1.0f); }
                else push (target, v / 127.0f);
                lastValue[code] = v;
                continue;
            }
            if (cc && code == 1) { push ("modulation", m.getControllerValue() / 127.0f); continue; }
            rest.addEvent (m, meta.samplePosition);
        }
        midi.swapWith (rest);
    }
    void push (const juce::String& target, float v)
    {
        {
            const juce::ScopedLock sl (queueLock);
            queue.push_back ({ target, v });
        }
        triggerAsyncUpdate();
    }
    void handleAsyncUpdate() override
    {
        std::vector<std::pair<juce::String, float>> events;
        {
            const juce::ScopedLock sl (queueLock);
            events.swap (queue);
        }
        for (auto& e : events)
        {
            if (e.first.isEmpty()) saveAssigns();
            else if (isButton (e.first)) performAction (e.first);
            else if (e.first == "pitch") uiBend = juce::roundToInt (e.second * 16383.0f);
            else if (auto* p = state.getParameter (e.first)) p->setValueNotifyingHost (e.second);
        }
    }
    juce::File assignFile() const
    { return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("XS30Assign.xml"); }
    void saveAssigns()
    {
        juce::XmlElement xml ("Assign");
        {
            const juce::ScopedLock sl (lock);
            for (auto& a : assigns)
            {
                auto* e = xml.createNewChildElement ("A");
                e->setAttribute ("code", a.first);
                e->setAttribute ("target", a.second);
            }
        }
        xml.writeTo (assignFile());
    }
    void loadAssigns()
    {
        if (auto xml = juce::parseXML (assignFile()))
            for (auto* e : xml->getChildIterator())
                assigns[e->getIntAttribute ("code")] = e->getStringAttribute ("target");
    }

    std::map<int, juce::String> assigns;
    juce::String learning;
    int lastValue[128] = {};
    juce::CriticalSection queueLock;
    std::vector<std::pair<juce::String, float>> queue;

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
        t.setProperty ("timbre3", parts[2].file.getFullPathName(), nullptr);
        t.setProperty ("timbre4", parts[3].file.getFullPathName(), nullptr);
        for (int i = 0; i < 8; ++i)
            t.setProperty ("pad" + juce::String (i), pads[i].file.getFullPathName(), nullptr);
        return t;
    }
    void restore (juce::ValueTree t, bool withFolder)
    {
        state.replaceState (t);
        auto dir = t["folder"].toString();
        if (withFolder && dir.isNotEmpty()) folder = juce::File (dir);
        if (withFolder)
            for (int i = 0; i < 8; ++i)
            {
                const auto path = t["pad" + juce::String (i)].toString();
                if (path.isEmpty() || ! juce::File (path).existsAsFile() || ! loadPad (i, juce::File (path))) clearPad (i);
            }
        const juce::String paths[] = { t["timbre"].toString(), t["timbre2"].toString(),
                                       t["timbre3"].toString(), t["timbre4"].toString() };
        for (int i = 0; i < numTracks; ++i)
        {
            const juce::File saved (paths[i].isNotEmpty() ? juce::File (paths[i]) : juce::File());
            if (paths[i].isNotEmpty() && (saved.existsAsFile() || (sf2::isPreset (saved) && saved.getParentDirectory().existsAsFile())))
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
            for (int i = 0; i < numTracks; ++i)
                if (h.note[i] > 0)
                {
                    parts[i].midi.addEvent (juce::MidiMessage::noteOff (ch, h.note[i] - 1), at);
                    h.note[i] = 0;
                }
            if (! m.isNoteOn()) continue;
            if (learnSplit.exchange (false)) pendingSplit = key;

            const int note = juce::jlimit (0, 127, key + shift);
            const auto vel = (juce::uint8) juce::jlimit (1, 127, juce::roundToInt (std::pow (m.getFloatVelocity(), curve) * 127.0f));
            // no split, a pista 2 toca à esquerda e as outras à direita
            for (int i = 0; i < numTracks; ++i)
                if (mode != split || (i == 1) == (key < point))
                {
                    parts[i].midi.addEvent (juce::MidiMessage::noteOn (ch, note, vel), at);
                    h.note[i] = note + 1;
                }
        }
    }

public:
    std::atomic<int> pendingSplit { -1 };
private:
    struct Held { int note[numTracks] = {}; };
    Held held[16][128];
    juce::CriticalSection lock;
    Loader loader;
    Part parts[numTracks];
    Pad pads[8];
    std::atomic<int> playingPad { -1 };
    double padPosition = 0.0;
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

// Visual de painel de sintetizador
namespace cor
{
    const juce::Colour painel (0xff1b1c1f), secao (0xff25262a), borda (0xff45474e), texto (0xffd8d9dc),
        fraco (0xff8d9098), led (0xffff8a1f), lcd (0xffffa53a), lcdTinta (0xff241300);
}

struct PainelLook : juce::LookAndFeel_V4
{
    PainelLook()
    {
        setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xff101113));
        setColour (juce::ComboBox::outlineColourId, cor::borda);
        setColour (juce::ComboBox::textColourId, cor::texto);
        setColour (juce::ComboBox::arrowColourId, cor::led);
        setColour (juce::Label::textColourId, cor::texto);
        setColour (juce::PopupMenu::backgroundColourId, juce::Colour (0xff17181a));
        setColour (juce::PopupMenu::highlightedBackgroundColourId, juce::Colour (0xff7a3f0a));
    }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float from, float to, juce::Slider&) override
    {
        auto area = juce::Rectangle<int> (x, y, w, h).toFloat();
        const float r = juce::jmin (area.getWidth(), area.getHeight()) * 0.5f - 4.0f;
        const auto c = area.getCentre();
        const float angle = from + pos * (to - from);
        for (int i = 0; i <= 10; ++i) // marcas da escala
        {
            const float t = from + (to - from) * i / 10.0f;
            g.setColour (i / 10.0f <= pos ? cor::led : cor::borda);
            g.fillEllipse (juce::Rectangle<float> (2.6f, 2.6f).withCentre (c.getPointOnCircumference (r + 2.5f, t)));
        }
        auto cap = juce::Rectangle<float> (r * 1.7f, r * 1.7f).withCentre (c);
        g.setColour (juce::Colours::black.withAlpha (0.5f));
        g.fillEllipse (cap.translated (0, 3));
        g.setGradientFill ({ juce::Colour (0xff5a5c63), c.x, cap.getY(), juce::Colour (0xff121315), c.x, cap.getBottom(), false });
        g.fillEllipse (cap);
        g.setGradientFill ({ juce::Colour (0xff2c2e33), c.x, cap.getY(), juce::Colour (0xff3b3d43), c.x, cap.getBottom(), false });
        g.fillEllipse (cap.reduced (r * 0.18f));
        g.setColour (juce::Colours::white);
        g.drawLine ({ c.getPointOnCircumference (r * 0.3f, angle), c.getPointOnCircumference (r * 0.8f, angle) }, 2.5f);
    }
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle, juce::Slider& s) override
    {
        const float cx = x + w * 0.5f;
        const bool wheel = s.getName() == "pitch";
        if (wheel)
        {
            auto body = juce::Rectangle<float> (cx - 17, (float) y - 4, 34, (float) h + 8);
            g.setGradientFill ({ juce::Colour (0xff0c0d0e), body.getCentreX(), body.getY(), juce::Colour (0xff34363b), body.getCentreX(), body.getCentreY(), false });
            g.fillRoundedRectangle (body, 6);
            g.setColour (cor::led);
            g.fillRoundedRectangle (cx - 15, pos - 3, 30, 6, 2);
            return;
        }
        g.setColour (juce::Colours::black);
        g.fillRoundedRectangle (cx - 3, (float) y, 6, (float) h, 3);
        g.setColour (cor::borda);
        for (int i = 0; i <= 8; ++i) g.fillRect (cx - 16, y + h * i / 8.0f, 8.0f, 1.0f);
        auto cap = juce::Rectangle<float> (30, 15).withCentre ({ cx, pos });
        g.setGradientFill ({ juce::Colour (0xff6a6c74), cx, cap.getY(), juce::Colour (0xff232428), cx, cap.getBottom(), false });
        g.fillRoundedRectangle (cap, 3);
        g.setColour (juce::Colours::white);
        g.fillRect (cap.getX() + 3, pos - 1, cap.getWidth() - 6, 2.0f);
    }
    // botão de borracha com LED; os pads de favorito acendem inteiros
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        auto r = b.getLocalBounds().toFloat().reduced (1.5f);
        const bool on = b.getToggleState(), pad = b.getName() == "pad";
        auto base = pad ? (on ? juce::Colour (0xffd9731a) : juce::Colour (0xffb9bbc1))
                        : juce::Colour (on ? 0xff4a4c53 : 0xff36383e);
        if (over) base = base.brighter (0.12f);
        if (down) base = base.darker (0.25f);
        g.setColour (juce::Colours::black.withAlpha (0.6f));
        g.fillRoundedRectangle (r.translated (0, 1.5f), 4);
        g.setGradientFill ({ base.brighter (0.12f), 0, r.getY(), base.darker (0.2f), 0, r.getBottom(), false });
        g.fillRoundedRectangle (r, 4);
        if (! pad && b.getName() != "salvar")
        {
            g.setColour (on ? cor::led : juce::Colour (0xff17181a));
            g.fillRoundedRectangle (r.getCentreX() - 9, r.getY() + 3, 18, 3, 1.5f);
        }
    }
    void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool) override
    {
        const bool pad = b.getName() == "pad", track = b.getName() == "pista";
        g.setColour ((pad ? juce::Colour (0xff17181a) : cor::texto).withAlpha (b.isEnabled() ? 1.0f : 0.35f));
        const bool small = b.getButtonText().containsChar ('\n'), thin = b.getName() == "salvar";
        g.setFont (juce::FontOptions (small || thin ? 11.0f : (pad ? 17.0f : (track ? 11.0f : 12.0f)), juce::Font::bold));
        g.drawFittedText (b.getButtonText(), b.getLocalBounds().reduced (3, thin ? 0 : 3).withTrimmedTop (pad ? 0 : (thin ? 4 : 5)),
                          juce::Justification::centred, track || pad ? 3 : 1);
    }
};

// Camada que aparece no modo ASSIGN: clicar escolhe o controle em vez de acioná-lo
class AssignLayer : public juce::Component
{
public:
    struct Item { juce::Component* comp; juce::String target, name; };
    std::vector<Item> items;
    explicit AssignLayer (XS30& p) : proc (p) {}
    std::function<void (const juce::String&)> onMessage;

    bool hitTest (int, int y) override { return y > 46; } // cabeçalho continua clicável
    void paint (juce::Graphics& g) override
    {
        const auto waiting = proc.learningTarget();
        g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
        for (auto& it : items)
        {
            const auto r = it.comp->getBounds();
            const int code = proc.assignedCode (it.target);
            const bool sel = it.target == waiting;
            g.setColour (sel ? juce::Colour (0x8800c8ff) : juce::Colour (0x2200c8ff));
            g.fillRect (r);
            g.setColour (juce::Colour (0xff00c8ff));
            g.drawRect (r, sel ? 3 : 1);
            if (code < 0) continue;
            const auto text = code < 1000 ? "CC " + juce::String (code) : "NOTA " + juce::String (code - 1000);
            const auto tag = juce::Rectangle<int> (juce::jmin (r.getWidth(), 52), 15).withCentre (r.getCentre());
            g.setColour (juce::Colours::black);
            g.fillRect (tag);
            g.setColour (juce::Colours::white);
            g.drawText (text, tag, juce::Justification::centred);
        }
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        for (auto& it : items)
            if (it.comp->getBounds().contains (e.getPosition()))
            {
                if (e.mods.isPopupMenu()) { proc.unassign (it.target); onMessage ("Assign removido: " + it.name); }
                else { proc.learn (it.target); onMessage (it.name + ": mexa no controlador MIDI"); }
                repaint();
                return;
            }
    }
private:
    XS30& proc;
};

class Editor : public juce::AudioProcessorEditor, private juce::ListBoxModel, private juce::Timer
{
public:
    explicit Editor (XS30& p) : AudioProcessorEditor (p), proc (p),
        keys (p.keyboard, juce::MidiKeyboardComponent::horizontalKeyboard)
    {
        setLookAndFeel (&look);
        add (choose);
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
        list.setColour (juce::ListBox::backgroundColourId, cor::lcd);
        list.setRowHeight (21);

        for (int i = 0; i < numTracks; ++i)
        {
            partButtons[i].setName ("pista");
            partButtons[i].onClick = [this, i]
            {
                editing = i;
                list.deselectAllRows(); // permite repetir o mesmo timbre em outra pista
                message ("Pista " + juce::String (i + 1) + ": escolha o timbre na lista");
                refresh();
            };
            add (partButtons[i]);
            onButtons[i].setButtonText ("ON");
            onButtons[i].setClickingTogglesState (true);
            add (onButtons[i]);
            onAttach[i] = std::make_unique<APVTS::ButtonAttachment> (proc.state, "on" + juce::String (i + 1), onButtons[i]);
            clearButtons[i].setButtonText ("LIMPAR");
            clearButtons[i].onClick = [this, i] { proc.clearTrack (i); refresh(); };
            add (clearButtons[i]);
        }
        static const char* modeNames[] = { "SPLIT", "DUAL", "SUPER LAYER" };
        for (int i = 0; i < 3; ++i)
        {
            modes[i].setButtonText (modeNames[i]);
            modes[i].onClick = [this, i]
            {
                const int next = (int) proc.value ("mode") == i + 1 ? single : i + 1;
                setParam ("mode", (float) next);
                                refresh();
            };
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
            const bool fader = i == 1 || i == 2 || i >= 11; // faders das pistas
            s.setSliderStyle (fader ? juce::Slider::LinearVertical : juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            s.setPopupDisplayEnabled (true, false, this);
            addAndMakeVisible (s);
            attach[i] = std::make_unique<APVTS::SliderAttachment> (proc.state, knobs[i].id, s);
            s.textFromValueFunction = [] (double v) { return juce::String (v, v >= 100 ? 0 : (v < 0.1 && v > 0 ? 3 : 2)); };
            s.updateText();
            labels[i].setText (juce::String (knobs[i].name).replace ("Nivel ", "").toUpperCase(), juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
            labels[i].setFont (juce::FontOptions (11.0f, juce::Font::bold));
            addAndMakeVisible (labels[i]);
        }

        pitch.setName ("pitch");
        pitch.setSliderStyle (juce::Slider::LinearVertical);
        pitch.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        pitch.setRange (0, 16383, 1);
        pitch.setValue (8192, juce::dontSendNotification);
        pitch.onValueChange = [this] { proc.uiBend = (int) pitch.getValue(); };
        pitch.onDragEnd = [this] { pitch.setValue (8192); };
        addAndMakeVisible (pitch);

        add (minus); add (plus);
        minus.onClick = [this] { step (-1); };
        plus.onClick = [this] { step (1); };

        for (int i = 0; i < 10; ++i)
        {
            favs[i].setName ("pad");
            favs[i].setButtonText (juce::String (i + 1));
            favs[i].onClick = [this, i] { favorite (i); };
            add (favs[i]);
            saves[i].setButtonText ("SALVAR");
            saves[i].setName ("salvar");
            saves[i].onClick = [this, i] { save (i); };
            add (saves[i]);
            erases[i].setButtonText ("LIMPAR");
            erases[i].setName ("salvar"); // mesmo desenho do SALVAR
            erases[i].onClick = [this, i] { erase (i); };
            add (erases[i]);
        }

        addAndMakeVisible (display);
        display.setJustificationType (juce::Justification::centredLeft);
        display.setColour (juce::Label::backgroundColourId, cor::lcd);
        display.setColour (juce::Label::textColourId, cor::lcdTinta);
        display.setFont (juce::FontOptions (22.0f, juce::Font::bold));

        for (int i = 0; i < 8; ++i)
        {
            audioPads[i].setName ("pad");
            audioPads[i].onClick = [this, i] { pressPad (i); };
            add (audioPads[i]);
        }
        add (padLoop); add (padStop); add (padChange);
        padLoop.setClickingTogglesState (true);
        padChange.setClickingTogglesState (true);
        loopAttach = std::make_unique<APVTS::ButtonAttachment> (proc.state, "padloop", padLoop);
        padStop.onClick = [this] { proc.stopPads(); refresh(); };
        padLevel.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        padLevel.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        padLevel.setPopupDisplayEnabled (true, false, this);
        addAndMakeVisible (padLevel);
        levelAttach = std::make_unique<APVTS::SliderAttachment> (proc.state, "padlevel", padLevel);

        mod.setName ("pitch"); // mesmo desenho de roda
        mod.setSliderStyle (juce::Slider::LinearVertical);
        mod.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        addAndMakeVisible (mod);
        modAttach = std::make_unique<APVTS::SliderAttachment> (proc.state, "modulation", mod);

        add (saveSceneButton); add (loadSceneButton);
        saveSceneButton.onClick = [this] { chooseScene (true); };
        loadSceneButton.onClick = [this] { chooseScene (false); };

        keys.setOctaveForMiddleC (4);
        keys.setAvailableRange (36, 96); // 61 teclas
        keys.setScrollButtonsVisible (false);
        addAndMakeVisible (keys);
        setSize (1310, 668);
        setupAssign();
        scan();
        refresh();
        startTimerHz (8);
    }
    ~Editor() override { proc.uiAction = nullptr; proc.learn ({}); setLookAndFeel (nullptr); }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (cor::painel);
        g.setGradientFill ({ juce::Colour (0xff303237), 0, 0, cor::painel, 0, 120, false });
        g.fillRect (0, 0, getWidth(), 120);
        g.setColour (cor::led);
        g.fillRect (0, 44, getWidth(), 2);
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (27.0f, juce::Font::bold | juce::Font::italic));
        g.drawText ("XS-30", getWidth() - 320, 6, 300, 32, juce::Justification::centredRight);
        g.setColour (cor::fraco);
        g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
        g.drawText ("SAMPLER SYNTHESIZER", getWidth() - 540, 12, 300, 24, juce::Justification::centredRight);

        auto section = [&g] (int x, int y, int w, int h, const char* title)
        {
            g.setColour (cor::secao);
            g.fillRoundedRectangle ((float) x, (float) y, (float) w, (float) h, 6);
            g.setColour (cor::borda);
            g.drawRoundedRectangle ((float) x, (float) y, (float) w, (float) h, 6, 1);
            g.setColour (cor::fraco);
            g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
            g.drawText (title, x, y + 4, w, 14, juce::Justification::centred);
        };
        section (12, 54, 302, 408, "PISTAS");
        section (322, 54, 300, 200, "CONTROLE");
        section (322, 262, 300, 200, "TECLADO");
        section (630, 54, 440, 408, "");
        section (1078, 54, 220, 408, "PADS DE TIMBRES");
        section (12, 470, 1286, 74, "");
        g.setColour (cor::fraco);
        g.drawText ("PADS DE AUDIO", 20, 500, 104, 16, juce::Justification::centred);
        g.drawText ("NIVEL", 1232, 528, 60, 14, juce::Justification::centred);

        g.setColour (juce::Colours::black); // moldura do visor
        g.fillRoundedRectangle (640, 64, 420, 262, 8);
        g.setColour (cor::fraco);
        g.drawText ("PITCH", 10, 648, 52, 16, juce::Justification::centred);
        g.drawText ("MOD", 64, 648, 52, 16, juce::Justification::centred);
    }
    void resized() override
    {
        // volume e as 4 pistas
        labels[0].setBounds (60, 92, 80, 16);
        sliders[0].setBounds (150, 68, 70, 68);
        static const int faders[] = { 1, 2, 11, 12 };
        for (int i = 0; i < numTracks; ++i)
        {
            const int x = 18 + i * 73;
            partButtons[i].setBounds (x, 138, 71, 62);
            onButtons[i].setBounds (x, 204, 71, 26);
            sliders[faders[i]].setBounds (x, 242, 71, 166);
            labels[faders[i]].setBounds (x, 410, 71, 14);
            clearButtons[i].setBounds (x, 428, 71, 28);
        }
        // oito knobs
        static const int order[] = { 3, 4, 5, 8, 6, 7, 9, 10 };
        for (int n = 0; n < 8; ++n)
        {
            const int i = order[n], x = 196 + (n % 4) * 73, y = 72 + (n / 4) * 90;
            sliders[i].setBounds (x, y, 72, 68);
            labels[i].setBounds (x - 2, y + 68, 76, 14);
        }
        modes[0].setBounds (200, 282, 140, 34);
        modes[2].setBounds (344, 282, 140, 34);
        modes[1].setVisible (false); // com 4 pistas, o Dual não é mais preciso
        learn.setBounds (200, 320, 284, 30);
        for (int i = 0; i < 6; ++i)
        {
            const int x = 200 + (i % 3) * 96, y = 356 + (i / 3) * 52;
            boxLabels[i].setBounds (x - 2, y, 96, 16);
            boxes[i].setBounds (x, y + 17, 92, 26);
        }
        // visor, partes e categorias
        display.setBounds (518, 72, 404, 40);
        list.setBounds (518, 114, 404, 204);
        minus.setBounds (510, 332, 207, 30);
        plus.setBounds (723, 332, 207, 30);
        // as colunas do meio e da direita andam 130 px para abrir espaço às pistas
        auto shift = [] (juce::Component& c) { c.setTopLeftPosition (c.getX() + 130, c.getY()); };
        for (int i = 0; i < 11; ++i)
            cats[i].setBounds (510 + (i % 6) * 70, 370 + (i / 6) * 42, 68, 38);
        choose.setBounds (860, 412, 70, 38);
        // pads de favoritos
        for (int i = 0; i < 10; ++i)
        {
            const int x = 960 + (i % 2) * 100, y = 72 + (i / 2) * 77;
            favs[i].setBounds (x, y, 96, 52);
            saves[i].setBounds (x, y + 53, 48, 19);
            erases[i].setBounds (x + 48, y + 53, 48, 19);
        }
        for (int i = 3; i <= 10; ++i) { shift (sliders[i]); shift (labels[i]); }
        for (int i = 0; i < 3; ++i) shift (modes[i]);
        for (int i = 0; i < 6; ++i) { shift (boxes[i]); shift (boxLabels[i]); }
        for (int i = 0; i < 11; ++i) shift (cats[i]);
        for (int i = 0; i < 10; ++i) { shift (favs[i]); shift (saves[i]); shift (erases[i]); }
        for (juce::Component* c : std::initializer_list<juce::Component*> { &learn, &display, &list, &minus, &plus, &choose })
            shift (*c);

        for (int i = 0; i < 8; ++i) audioPads[i].setBounds (130 + i * 114, 478, 110, 58);
        padLoop.setBounds (1052, 478, 80, 28);
        padStop.setBounds (1052, 508, 80, 28);
        padChange.setBounds (1138, 478, 90, 58);
        padLevel.setBounds (1238, 476, 48, 50);
        pitch.setBounds (16, 562, 40, 80);
        mod.setBounds (70, 562, 40, 80);
        keys.setBounds (124, 552, 1174, 108);
        assignButton.setBounds (14, 8, 130, 32);
        clearButton.setBounds (150, 8, 130, 32);
        saveSceneButton.setBounds (330, 8, 140, 32);
        loadSceneButton.setBounds (476, 8, 140, 32);
        layer.setBounds (getLocalBounds());
        keys.setKeyWidth (1174 / 36.0f); // 36 teclas brancas
    }
private:
    void add (juce::TextButton& b)
    {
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
        if (layer.isVisible()) layer.repaint();
        const int key = proc.pendingSplit.exchange (-1);
        if (key >= 0) setParam ("splitpoint", (float) key);
        refresh();
    }
    void refresh()
    {
        const int mode = (int) proc.value ("mode");
        for (int i = 0; i < 11; ++i) cats[i].setToggleState (i == current, juce::dontSendNotification);
        for (int i = 0; i < 3; ++i) modes[i].setToggleState (i + 1 == mode, juce::dontSendNotification);
        for (int i = 0; i < numTracks; ++i)
        {
            partButtons[i].setButtonText (juce::String (i + 1) + "\n" + proc.partName (i));
            partButtons[i].setToggleState (i == editing, juce::dontSendNotification);
        }
        learn.setToggleState (proc.learnSplit.load(), juce::dontSendNotification);
        learn.setButtonText (proc.learnSplit.load() ? "TOQUE UMA TECLA..." : "DEFINIR PONTO DO SPLIT");
        learn.setEnabled (mode == split);
        boxes[0].setEnabled (mode == split);
        boxes[1].setEnabled (mode == superLayer);
        boxes[2].setEnabled (mode == superLayer);
        for (int i = 0; i < 8; ++i)
        {
            const auto f = proc.padFile (i);
            audioPads[i].setButtonText (f == juce::File() ? juce::String (i + 1) + "  +" : f.getFileNameWithoutExtension());
            audioPads[i].setToggleState (proc.currentPad() == i, juce::dontSendNotification);
        }
        const auto names = proc.favoriteNames();
        for (int i = 0; i < 10; ++i)
        {
            favs[i].setButtonText (juce::String (i + 1) + (names[i].isEmpty() ? juce::String() : "\n" + names[i]));
            favs[i].setToggleState (names[i].isNotEmpty(), juce::dontSendNotification);
            saves[i].setButtonText (confirming == i ? "OK?" : "SALVAR");
            erases[i].setButtonText (erasing == i ? "OK?" : "LIMPAR");
        }
    }
    void favorite (int i)
    {
        confirming = erasing = -1;
        const auto pad = "Pad " + juce::String (i + 1);
        message (proc.loadFavorite (i) ? pad + " carregado" : pad + " vazio: monte as pistas e clique em SALVAR");
        refresh();
    }
    void erase (int i)
    {
        const auto pad = "Pad " + juce::String (i + 1);
        confirming = -1;
        if (! proc.hasFavorite (i)) message (pad + " ja esta vazio");
        else if (erasing != i) // segundo clique confirma
        {
            erasing = i;
            message ("Clique em OK? para limpar o " + pad);
            refresh();
            return;
        }
        else message (proc.clearFavorite (i) ? pad + " limpo" : "Erro ao limpar o " + pad);
        erasing = -1;
        refresh();
    }
    void save (int i)
    {
        erasing = -1;
        const auto pad = "Pad " + juce::String (i + 1);
        if (proc.hasFavorite (i) && confirming != i) // evita apagar um pad sem querer
        {
            confirming = i;
            message (pad + " ja tem som: clique de novo para substituir");
        }
        else
        {
            confirming = -1;
            message (proc.saveFavorite (i) ? pad + " salvo" : "Erro ao salvar o " + pad);
        }
        refresh();
    }
    void step (int delta)
    {
        const int from = list.getSelectedRow();
        for (int row = from < 0 ? (delta > 0 ? 0 : shown.size() - 1) : from + delta; row >= 0 && row < shown.size(); row += delta)
            if (! isFolder (shown[row])) { list.selectRow (row); return; }
    }
    void pressPad (int i)
    {
        if (padChange.getToggleState() || proc.padFile (i) == juce::File())
        {
            padChange.setToggleState (false, juce::dontSendNotification);
            chooser = std::make_unique<juce::FileChooser> ("Audio do pad " + juce::String (i + 1),
                proc.folder, "*.wav;*.mp3;*.aif;*.aiff;*.flac;*.ogg");
            juce::Component::SafePointer<Editor> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe, i] (const juce::FileChooser& c)
                {
                    const auto f = c.getResult();
                    if (safe == nullptr || ! f.existsAsFile()) return;
                    safe->message (safe->proc.loadPad (i, f) ? "Pad " + juce::String (i + 1) + ": " + f.getFileNameWithoutExtension()
                                                             : "Nao consegui abrir o audio");
                    safe->refresh();
                });
        }
        else proc.togglePad (i);
        refresh();
    }
    void setupAssign()
    {
        auto item = [this] (juce::Component& c, const juce::String& target, const juce::String& name)
        { layer.items.push_back ({ &c, target, name }); };
        for (int i = 0; i < numKnobs; ++i) item (sliders[i], knobs[i].id, knobs[i].name);
        static const char* boxIds[] = { "splitpoint", "layers", "detune", "transpose", "octave", "touch" };
        for (int i = 0; i < 6; ++i) item (boxes[i], boxIds[i], boxLabels[i].getText());
        for (int i = 0; i < 3; i += 2) item (modes[i], "btn:mode" + juce::String (i + 1), modes[i].getButtonText());
        item (learn, "btn:learnsplit", "Ponto do split");
        for (int i = 0; i < numTracks; ++i)
        {
            const auto n = juce::String (i + 1);
            item (partButtons[i], "btn:part" + juce::String (i), "Pista " + n);
            item (onButtons[i], "btn:on" + juce::String (i), "Liga pista " + n);
            item (clearButtons[i], "btn:clear" + juce::String (i), "Limpar pista " + n);
        }
        item (minus, "btn:minus", "Timbre anterior");
        item (plus, "btn:plus", "Proximo timbre");
        for (int i = 0; i < 11; ++i) item (cats[i], "btn:cat" + juce::String (i), categoryNames[i]);
        for (int i = 0; i < 10; ++i)
        {
            item (favs[i], "btn:fav" + juce::String (i), "Pad " + juce::String (i + 1));
            item (saves[i], "btn:save" + juce::String (i), "Salvar pad " + juce::String (i + 1));
            item (erases[i], "btn:erase" + juce::String (i), "Limpar pad " + juce::String (i + 1));
        }
        for (int i = 0; i < 8; ++i) item (audioPads[i], "btn:pad" + juce::String (i), "Pad " + juce::String (i + 1));
        item (padLoop, "btn:padloop", "Loop");
        item (padStop, "btn:padstop", "Parar");
        item (padLevel, "padlevel", "Nivel dos pads");
        item (pitch, "pitch", "Pitch");
        item (mod, "modulation", "Modulation");

        layer.onMessage = [this] (const juce::String& m) { message (m); };
        addChildComponent (layer);
        layer.setBounds (getLocalBounds());
        add (assignButton);
        assignButton.setClickingTogglesState (true);
        assignButton.onClick = [this]
        {
            const bool on = assignButton.getToggleState();
            layer.setVisible (on);
            layer.toFront (false);
            clearButton.setVisible (on);
            proc.learn ({});
            message (on ? "ASSIGN: clique num controle (botao direito remove)" : "Assign concluido");
        };
        add (clearButton);
        clearButton.setVisible (false);
        clearButton.onClick = [this] { proc.unassign ({}); layer.repaint(); message ("Todos os assigns removidos"); };

        proc.uiAction = [this] (const juce::String& t)
        {
            const int n = t.getTrailingIntValue();
            if (t.startsWith ("btn:cat")) { current = n; filterList(); }
            else if (t.startsWith ("btn:part")) editing = n;
            else if (t == "btn:minus") step (-1);
            else if (t == "btn:plus") step (1);
            else if (t == "btn:learnsplit") proc.learnSplit = true;
            else if (t.startsWith ("btn:save")) save (n);
            else if (t.startsWith ("btn:erase")) erase (n);
            refresh();
        };
    }
    void chooseScene (bool saving)
    {
        const auto start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
        chooser = std::make_unique<juce::FileChooser> (saving ? "Salvar cena" : "Abrir cena",
            saving ? start.getChildFile ("Minha cena.xs30") : start, "*.xs30");
        juce::Component::SafePointer<Editor> safe (this);
        const int flags = juce::FileBrowserComponent::canSelectFiles
            | (saving ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                      : juce::FileBrowserComponent::openMode);
        chooser->launchAsync (flags, [safe, saving] (const juce::FileChooser& c)
        {
            auto f = c.getResult();
            if (safe == nullptr || f == juce::File()) return;
            if (saving)
            {
                f = f.withFileExtension ("xs30");
                safe->message (safe->proc.saveScene (f) ? "Cena salva: " + f.getFileNameWithoutExtension()
                                                        : "Erro ao salvar a cena");
                return;
            }
            const int missing = safe->proc.loadScene (f);
            if (missing < 0) { safe->message ("Este arquivo nao e uma cena do XS-30"); return; }
            safe->confirming = safe->erasing = -1;
            safe->scan();
            safe->refresh();
            safe->message ("Cena: " + f.getFileNameWithoutExtension()
                           + (missing > 0 ? "  (" + juce::String (missing) + " arquivo(s) nao encontrado(s))" : juce::String()));
        });
    }
    void message (const juce::String& m) { display.setText (m, juce::dontSendNotification); }
    void scan()
    {
        proc.folder.createDirectory();
        all = proc.folder.findChildFiles (juce::File::findFiles, true, "*.sfz");
        const auto sfz = all;
        banks = proc.folder.findChildFiles (juce::File::findFiles, true, "*.sf2");
        banks.sort();
        for (auto& b : banks) all.addArray (sf2::presets (b));
        // WAV que pertence a um SFZ não aparece sozinho na lista
        for (auto& w : proc.folder.findChildFiles (juce::File::findFiles, true, "*.wav"))
        {
            bool used = false;
            for (auto& s : sfz)
                if (s.getParentDirectory() != proc.folder && w.isAChildOf (s.getParentDirectory())) used = true;
            if (! used) all.add (w);
        }
        all.sort();
        message (all.isEmpty() ? "Nenhum WAV, SFZ ou SF2 nesta pasta" : juce::String (all.size()) + " timbres encontrados");
        here = proc.folder;
        filterList();
    }
    // pasta que só guarda as amostras de um SFZ não precisa aparecer
    bool isFolder (const juce::File& f) const { return f.isDirectory() || f.hasFileExtension ("sf2"); }
    bool sampleFolder (const juce::File& d) const
    {
        bool inside = false;
        for (auto& f : all)
            if (f.hasFileExtension ("sfz"))
            {
                if (f.isAChildOf (d)) return false;
                if (f.getParentDirectory() != proc.folder && d.isAChildOf (f.getParentDirectory())) inside = true;
            }
        return inside;
    }
    void filterList()
    {
        shown.clear();
        if (current == 0) // TODOS: navega pelas pastas
        {
            if (! (here.isDirectory() || banks.contains (here)) || (here != proc.folder && ! here.isAChildOf (proc.folder))) here = proc.folder;
            if (here != proc.folder) shown.add (here.getParentDirectory());
            auto dirs = here.findChildFiles (juce::File::findDirectories, false);
            dirs.sort();
            for (auto& d : dirs)
                if (! sampleFolder (d)) shown.add (d);
            for (auto& b : banks) // cada SF2 aparece como uma pasta
                if (b.getParentDirectory() == here) shown.add (b);
            for (auto& f : all)
                if (f.getParentDirectory() == here) shown.add (f);
        }
        else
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
        if (sel) g.fillAll (cor::lcdTinta);
        g.setColour (sel ? cor::lcd : cor::lcdTinta);
        g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        if (row >= shown.size()) return;
        const auto f = shown[row];
        if (isFolder (f))
        {
            const bool up = current == 0 && here.isAChildOf (f);
            g.drawText (up ? "< VOLTAR" : "> " + f.getFileName(), 8, 0, w - 16, h, juce::Justification::centredLeft);
            return;
        }
        g.drawText (juce::String (row + 1).paddedLeft ('0', 3), 8, 0, 40, h, juce::Justification::centredLeft);
        g.drawText (f.getFileNameWithoutExtension(), 52, 0, w - 60, h, juce::Justification::centredLeft);
    }
    void selectedRowsChanged (int row) override
    {
        if (row >= 0 && row < shown.size())
        {
            if (isFolder (shown[row])) // entra na pasta depois que o clique terminar
            {
                juce::Component::SafePointer<Editor> safe (this);
                const auto target = shown[row];
                juce::MessageManager::callAsync ([safe, target]
                {
                    if (safe == nullptr) return;
                    safe->here = target;
                    safe->filterList();
                    safe->message ("Pasta: " + target.getFileName());
                });
                return;
            }
            message (proc.loadTimbre (editing, shown[row]));
            refresh();
        }
    }

    PainelLook look; // declarado primeiro: é destruído por último
    XS30& proc;
    juce::TextButton choose { "PASTA..." }, learn { "DEFINIR PONTO DO SPLIT" }, minus { "-" }, plus { "+" };
    juce::Slider pitch, padLevel, mod;
    juce::TextButton saveSceneButton { "SALVAR CENA" }, loadSceneButton { "ABRIR CENA" };
    juce::TextButton assignButton { "ASSIGN" }, clearButton { "LIMPAR ASSIGNS" };
    AssignLayer layer { proc };
    std::unique_ptr<APVTS::SliderAttachment> modAttach;
    juce::TextButton audioPads[8], padLoop { "LOOP" }, padStop { "PARAR" }, padChange { "TROCAR" };
    std::unique_ptr<APVTS::ButtonAttachment> loopAttach;
    std::unique_ptr<APVTS::SliderAttachment> levelAttach;
    juce::TextButton cats[11], partButtons[4], onButtons[4], clearButtons[4], modes[3], favs[10], saves[10], erases[10];
    int confirming = -1, erasing = -1;
    std::unique_ptr<APVTS::ButtonAttachment> onAttach[4];
    juce::ComboBox boxes[6];
    juce::ListBox list;
    juce::Label display, boxLabels[6], labels[numKnobs];
    juce::Slider sliders[numKnobs];
    std::unique_ptr<APVTS::SliderAttachment> attach[numKnobs];
    std::unique_ptr<APVTS::ComboBoxAttachment> boxAttach[6];
    juce::MidiKeyboardComponent keys;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Array<juce::File> all, shown, banks;
    juce::File here; // pasta aberta no visor
    int current = 0, editing = 0;
};

juce::AudioProcessorEditor* XS30::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new XS30(); }
