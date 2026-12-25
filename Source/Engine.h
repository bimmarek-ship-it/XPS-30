#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <map>

// Um timbre = lista de regiões (amostra + faixa de teclas/velocity)
struct Region
{
    std::shared_ptr<juce::AudioBuffer<float>> data;
    double rate = 44100.0;
    int lokey = 0, hikey = 127, root = 60, lovel = 1, hivel = 127;
    bool loop = false;
    int loopStart = -1, loopEnd = -1;
    float gainDb = 0, tune = 0, pan = 0;
    int transpose = 0;
};
struct Instrument { std::vector<Region> regions; juce::StringArray errors; };

inline int parseNote (const juce::String& s)
{
    auto t = s.trim().toLowerCase();
    if (t.containsOnly ("0123456789-")) return t.getIntValue();
    static const int base[] = { 9, 11, 0, 2, 4, 5, 7 }; // a b c d e f g
    if (t.isEmpty() || t[0] < 'a' || t[0] > 'g') return 60;
    int n = base[t[0] - 'a'], i = 1;
    if (t[i] == '#') { ++n; ++i; } else if (t[i] == 'b') { --n; ++i; }
    return (t.substring (i).getIntValue() + 1) * 12 + n;
}

class Loader
{
public:
    Loader() { formats.registerBasicFormats(); }

    std::shared_ptr<Instrument> load (const juce::File& f)
    {
        auto ins = std::make_shared<Instrument>();
        cache.clear(); total = 0;
        if (f.hasFileExtension ("sfz")) loadSfz (f, *ins);
        else addRegion (*ins, f, {}); // WAV solto: espalha pelo teclado, raiz = C4
        cache.clear();
        return ins;
    }

private:
    using Ops = std::map<juce::String, juce::String>;
    juce::AudioFormatManager formats;
    std::map<juce::String, std::pair<std::shared_ptr<juce::AudioBuffer<float>>, std::pair<double, juce::Range<int>>>> cache;
    juce::int64 total = 0;

    void addRegion (Instrument& ins, const juce::File& wav, const Ops& o)
    {
        auto key = wav.getFullPathName();
        if (cache.find (key) == cache.end())
        {
            std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (wav));
            if (r == nullptr) { ins.errors.add (wav.getFileName()); return; }
            auto len = (int) std::min<juce::int64> (r->lengthInSamples, (juce::int64) (r->sampleRate * 60));
            total += (juce::int64) len * 8;
            if (len < 2 || total > (juce::int64) 1024 * 1024 * 1024) { ins.errors.add (wav.getFileName()); return; }
            auto buf = std::make_shared<juce::AudioBuffer<float>> (2, len);
            r->read (buf.get(), 0, len, 0, true, true);
            juce::Range<int> lp (-1, -1);
            if (r->metadataValues.getValue ("NumSampleLoops", "0").getIntValue() > 0)
                lp = { r->metadataValues.getValue ("Loop0Start", "0").getIntValue(),
                       r->metadataValues.getValue ("Loop0End", "0").getIntValue() };
            cache[key] = { buf, { r->sampleRate, lp } };
        }
        auto& c = cache[key];
        auto get = [&o] (const char* k, juce::String d) { auto i = o.find (k); return i == o.end() ? d : i->second; };

        Region g;
        g.data = c.first;
        g.rate = c.second.first;
        if (o.count ("key")) g.lokey = g.hikey = g.root = parseNote (get ("key", "60"));
        if (o.count ("lokey")) g.lokey = parseNote (get ("lokey", "0"));
        if (o.count ("hikey")) g.hikey = parseNote (get ("hikey", "127"));
        if (o.count ("pitch_keycenter")) g.root = parseNote (get ("pitch_keycenter", "60"));
        g.lovel = get ("lovel", "1").getIntValue();
        g.hivel = get ("hivel", "127").getIntValue();
        g.gainDb = get ("volume", "0").getFloatValue();
        g.tune = get ("tune", "0").getFloatValue();
        g.transpose = get ("transpose", "0").getIntValue();
        g.pan = get ("pan", "0").getFloatValue() / 100.0f;

        auto wavLoop = c.second.second;
        g.loopStart = get ("loop_start", juce::String (wavLoop.getStart())).getIntValue();
        g.loopEnd = get ("loop_end", juce::String (wavLoop.getEnd())).getIntValue();
        auto mode = get ("loop_mode", g.loopStart >= 0 ? "loop_continuous" : "no_loop");
        g.loop = mode.startsWith ("loop_");
        if (g.loopStart < 0) g.loopStart = 0;
        if (g.loopEnd <= g.loopStart || g.loopEnd >= g.data->getNumSamples() - 1)
            g.loopEnd = g.data->getNumSamples() - 2;
        g.loop = g.loop && g.loopEnd > g.loopStart;
        ins.regions.push_back (g);
    }

    void loadSfz (const juce::File& f, Instrument& ins)
    {
        juce::String text;
        for (auto line : juce::StringArray::fromLines (f.loadFileAsString()))
            text << line.upToFirstOccurrenceOf ("//", false, false) << " \n";

        Ops global, group, region, control;
        Ops* cur = &global;
        bool inRegion = false;
        auto flush = [&]
        {
            if (! inRegion) return;
            Ops all = global;
            for (auto& kv : group)  all[kv.first] = kv.second;
            for (auto& kv : region) all[kv.first] = kv.second;
            if (all.count ("sample"))
            {
                auto path = (control["default_path"] + all["sample"]).replaceCharacter ('\\', '/');
                addRegion (ins, f.getParentDirectory().getChildFile (path), all);
            }
            inRegion = false;
        };

        auto isWord = [] (juce::juce_wchar c) { return juce::CharacterFunctions::isLetterOrDigit (c) || c == '_'; };
        const int n = text.length();
        int i = 0;
        // Encontra o início do próximo "opcode=" ou "<cabeçalho>"
        auto isBoundary = [&] (int p)
        {
            if (text[p] == '<') return true;
            if (p > 0 && ! juce::CharacterFunctions::isWhitespace (text[p - 1])) return false;
            int q = p;
            while (q < n && isWord (text[q])) ++q;
            return q > p && q < n && text[q] == '=';
        };
        while (i < n)
        {
            if (text[i] == '<')
            {
                int e = text.indexOfChar (i, '>');
                if (e < 0) break;
                auto h = text.substring (i + 1, e);
                flush();
                if (h == "region") { region.clear(); cur = &region; inRegion = true; }
                else if (h == "group") { group.clear(); cur = &group; }
                else if (h == "control") cur = &control;
                else { global.clear(); group.clear(); cur = &global; }
                i = e + 1;
            }
            else if (isBoundary (i))
            {
                int eq = text.indexOfChar (i, '=');
                auto name = text.substring (i, eq);
                int p = eq + 1;
                while (p < n && ! isBoundary (p)) ++p;
                (*cur)[name] = text.substring (eq + 1, p).trim();
                i = p;
            }
            else ++i;
        }
        flush();
    }
};

struct VoiceParams { juce::ADSR::Parameters adsr { 0.005f, 0.1f, 1.0f, 0.3f }; int copies = 1; float detune = 0.0f; float mod = 0.0f; };

struct AnySound : juce::SynthesiserSound
{
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

class SamplerVoice : public juce::SynthesiserVoice
{
public:
    SamplerVoice (std::shared_ptr<Instrument>& i, VoiceParams& p) : instrument (i), params (p) {}
    bool canPlaySound (juce::SynthesiserSound*) override { return true; }

    void startNote (int note, float vel, juce::SynthesiserSound*, int wheel) override
    {
        count = 0;
        lfo = 0.0;
        if (instrument == nullptr) return;
        const int v = juce::jlimit (1, 127, juce::roundToInt (vel * 127.0f));
        const int copies = juce::jlimit (1, 5, params.copies); // Super Layer
        const float norm = 1.0f / std::sqrt ((float) copies);
        int found = 0;
        for (auto& r : instrument->regions) // até 4 regiões por nota
        {
            if (found >= 4 || note < r.lokey || note > r.hikey || v < r.lovel || v > r.hivel) continue;
            ++found;
            for (int c = 0; c < copies; ++c)
            {
                // detune espalhado em torno da afinação original (em cents)
                const double cents = copies > 1 ? params.detune * (2.0 * c / (copies - 1) - 1.0) : 0.0;
                layers[count++] = { &r, 0.0,
                    std::pow (2.0, (note + r.transpose - r.root + (r.tune + cents) / 100.0) / 12.0) * r.rate / getSampleRate(),
                    juce::Decibels::decibelsToGain (r.gainDb) * norm };
            }
        }
        if (count == 0) { clearCurrentNote(); return; }
        level = vel * vel * 0.8f + 0.2f * vel;
        pitchWheelMoved (wheel);
        adsr.setSampleRate (getSampleRate());
        adsr.setParameters (params.adsr);
        adsr.reset();
        adsr.noteOn();
    }
    void stopNote (float, bool tail) override
    {
        if (tail) adsr.noteOff();
        else { count = 0; clearCurrentNote(); }
    }
    void pitchWheelMoved (int w) override { bend = std::pow (2.0, (w - 8192) / 8192.0 * 2.0 / 12.0); }
    void controllerMoved (int, int) override {}

    void renderNextBlock (juce::AudioBuffer<float>& out, int start, int num) override
    {
        if (count == 0) return;
        for (int s = start; s < start + num; ++s)
        {
            const float env = adsr.getNextSample() * level;
            float l = 0, rr = 0;
            double vibrato = 1.0;
            if (params.mod > 0.0f) // modulation: ate cerca de meio semitom a 5,5 Hz
            {
                lfo += juce::MathConstants<double>::twoPi * 5.5 / getSampleRate();
                vibrato += params.mod * 0.029 * std::sin (lfo);
            }
            bool alive = false;
            for (int k = 0; k < count; ++k)
            {
                auto& y = layers[k];
                const Region& r = *y.region;
                if (r.loop) while (y.pos >= r.loopEnd + 1) y.pos -= r.loopEnd + 1 - r.loopStart;
                const int i = (int) y.pos;
                if (i >= r.data->getNumSamples() - 1) continue;
                alive = true;
                const float a = (float) (y.pos - i);
                auto read = [&] (int ch) { auto* d = r.data->getReadPointer (ch); return d[i] + a * (d[i + 1] - d[i]); };
                l  += read (0) * y.gain * juce::jmin (1.0f, 1.0f - r.pan);
                rr += read (1) * y.gain * juce::jmin (1.0f, 1.0f + r.pan);
                y.pos += y.step * bend * vibrato;
            }
            out.addSample (0, s, l * env);
            if (out.getNumChannels() > 1) out.addSample (1, s, rr * env);
            if (! alive || ! adsr.isActive()) { count = 0; clearCurrentNote(); return; }
        }
    }
private:
    struct Layer { const Region* region; double pos, step; float gain; };
    std::shared_ptr<Instrument>& instrument;
    VoiceParams& params;
    Layer layers[20] {};
    int count = 0;
    float level = 1.0f;
    double bend = 1.0, lfo = 0.0;
    juce::ADSR adsr;
};
