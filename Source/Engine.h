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
    float hold = 0, decay = 0, sustain = 1; // queda do volume (SF2); sustain 1 = sem queda
};

// ---------- SoundFont 2 ----------
// Um preset de SF2 vira um "arquivo virtual": banco.sf2/007 Nome.sf2p
namespace sf2
{
    inline bool isPreset (const juce::File& f) { return f.hasFileExtension ("sf2p") && f.getParentDirectory().hasFileExtension ("sf2"); }

    struct Data
    {
        juce::MemoryBlock phdr, pbag, pgen, inst, ibag, igen, shdr;
        juce::int64 smplPos = 0, smplFrames = 0;
    };

    inline bool read (const juce::File& file, Data& d)
    {
        juce::FileInputStream in (file);
        char id[4];
        if (! in.openedOk() || in.read (id, 4) != 4 || std::memcmp (id, "RIFF", 4) != 0) return false;
        in.readInt();
        if (in.read (id, 4) != 4 || std::memcmp (id, "sfbk", 4) != 0) return false;
        while (in.read (id, 4) == 4)
        {
            const auto size = (juce::int64) (juce::uint32) in.readInt();
            const auto next = in.getPosition() + size + (size & 1);
            if (std::memcmp (id, "LIST", 4) == 0) { in.read (id, 4); continue; } // entra na lista
            if (std::memcmp (id, "smpl", 4) == 0) { d.smplPos = in.getPosition(); d.smplFrames = size / 2; }
            auto grab = [&] (const char* name, juce::MemoryBlock& block)
            { if (std::memcmp (id, name, 4) == 0 && size < 64 * 1024 * 1024) in.readIntoMemoryBlock (block, (juce::pointer_sized_int) size); };
            grab ("phdr", d.phdr); grab ("pbag", d.pbag); grab ("pgen", d.pgen); grab ("inst", d.inst);
            grab ("ibag", d.ibag); grab ("igen", d.igen); grab ("shdr", d.shdr);
            if (! in.setPosition (next)) break;
        }
        return d.smplFrames > 0 && d.phdr.getSize() >= 76 && d.shdr.getSize() >= 92;
    }

    inline const juce::uint8* rec (const juce::MemoryBlock& b, int i, int size)
    {
        if (i < 0 || (size_t) (i + 1) * (size_t) size > b.getSize()) return nullptr;
        return static_cast<const juce::uint8*> (b.getData()) + i * size;
    }
    inline int u16 (const juce::uint8* p) { return p[0] | (p[1] << 8); }
    inline juce::int64 u32 (const juce::uint8* p) { return (juce::int64) juce::ByteOrder::littleEndianInt (p); }
    inline juce::String text (const juce::uint8* p)
    {
        juce::String s;
        for (int i = 0; i < 20 && p[i] != 0; ++i) s << (juce::juce_wchar) p[i];
        return s.trim();
    }

    // lista os presets como arquivos virtuais (o número na frente é a posição no banco)
    inline juce::Array<juce::File> presets (const juce::File& file)
    {
        juce::Array<juce::File> out;
        Data d;
        if (! read (file, d)) return out;
        const int n = (int) (d.phdr.getSize() / 38) - 1; // o último é o marcador de fim
        for (int i = 0; i < n; ++i)
            out.add (file.getChildFile (juce::String (i).paddedLeft ('0', 3) + " "
                                        + juce::File::createLegalFileName (text (rec (d.phdr, i, 38))) + ".sf2p"));
        return out;
    }

    using Gens = std::map<int, int>; // gerador -> valor de 16 bits sem sinal

    // zonas [de, ate) de um preset ou instrumento, já somadas à zona global
    inline std::vector<Gens> zones (const juce::MemoryBlock& bag, const juce::MemoryBlock& gen, int from, int to, int terminal)
    {
        std::vector<Gens> out;
        Gens global;
        for (int z = from; z < to; ++z)
        {
            auto* a = rec (bag, z, 4);
            auto* b = rec (bag, z + 1, 4);
            if (a == nullptr || b == nullptr) break;
            Gens g;
            for (int i = u16 (a); i < u16 (b); ++i)
                if (auto* p = rec (gen, i, 4)) g[u16 (p)] = u16 (p + 2);
            if (g.count (terminal) == 0) { if (z == from) global = g; continue; }
            for (auto& kv : global) g.emplace (kv.first, kv.second);
            out.push_back (g);
        }
        return out;
    }
}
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
        if (sf2::isPreset (f)) loadSf2 (f.getParentDirectory(), f.getFileName().getIntValue(), *ins);
        else if (f.hasFileExtension ("sfz")) loadSfz (f, *ins);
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

    void loadSf2 (const juce::File& file, int preset, Instrument& ins)
    {
        sf2::Data d;
        if (! sf2::read (file, d)) return;
        juce::FileInputStream in (file);
        auto* p = sf2::rec (d.phdr, preset, 38);
        auto* pn = sf2::rec (d.phdr, preset + 1, 38);
        if (! in.openedOk() || p == nullptr || pn == nullptr) return;
        std::map<int, std::shared_ptr<juce::AudioBuffer<float>>> samples;

        for (auto& pz : sf2::zones (d.pbag, d.pgen, sf2::u16 (p + 24), sf2::u16 (pn + 24), 41))
        {
            const int index = pz.at (41);
            auto* a = sf2::rec (d.inst, index, 22);
            auto* b = sf2::rec (d.inst, index + 1, 22);
            if (a == nullptr || b == nullptr) continue;
            for (auto& iz : sf2::zones (d.ibag, d.igen, sf2::u16 (a + 20), sf2::u16 (b + 20), 53))
            {
                auto raw = [] (const sf2::Gens& g, int id, int def) { auto i = g.find (id); return i == g.end() ? def : i->second; };
                auto val = [&] (int id, int def) { return (int) (juce::int16) raw (iz, id, def); };
                auto add = [&] (int id) { return (int) (juce::int16) raw (pz, id, 0); }; // o preset soma
                const int id = iz.at (53);
                auto* h = sf2::rec (d.shdr, id, 46);
                if (h == nullptr) continue;

                Region g;
                const int ik = raw (iz, 43, 0x7f00), pk = raw (pz, 43, 0x7f00);
                const int iv = raw (iz, 44, 0x7f00), pv = raw (pz, 44, 0x7f00);
                g.lokey = juce::jmax (ik & 255, pk & 255); g.hikey = juce::jmin (ik >> 8, pk >> 8);
                g.lovel = juce::jmax (iv & 255, pv & 255); g.hivel = juce::jmin (iv >> 8, pv >> 8);
                if (g.lokey > g.hikey || g.lovel > g.hivel) continue;

                const auto start = sf2::u32 (h + 20) + val (0, 0) + 32768LL * val (4, 0);
                const auto end = sf2::u32 (h + 24) + val (1, 0) + 32768LL * val (12, 0);
                const auto loopStart = sf2::u32 (h + 28) + val (2, 0) + 32768LL * val (45, 0);
                const auto loopEnd = sf2::u32 (h + 32) + val (3, 0) + 32768LL * val (50, 0);
                const auto len = end - start;
                if (start < 0 || len < 4 || end > d.smplFrames || len > 48000 * 120) continue;

                auto& buf = samples[(int) start];
                if (buf == nullptr || buf->getNumSamples() != (int) len)
                {
                    total += len * 8;
                    if (total > (juce::int64) 1024 * 1024 * 1024) { ins.errors.add ("memoria"); return; }
                    juce::HeapBlock<juce::int16> pcm ((size_t) len);
                    in.setPosition (d.smplPos + start * 2);
                    if (in.read (pcm.get(), (int) (len * 2)) != (int) (len * 2)) continue;
                    buf = std::make_shared<juce::AudioBuffer<float>> (2, (int) len);
                    for (int i = 0; i < (int) len; ++i)
                    {
                        const float v = (juce::int16) juce::ByteOrder::swapIfBigEndian ((juce::uint16) pcm[i]) / 32768.0f;
                        buf->setSample (0, i, v); buf->setSample (1, i, v);
                    }
                }
                g.data = buf;
                g.rate = juce::jlimit (4000.0, 192000.0, (double) sf2::u32 (h + 36));
                const int root = val (58, -1);
                g.root = root >= 0 && root < 128 ? root : (h[40] < 128 ? (int) h[40] : 60);
                g.tune = (float) (100 * (val (51, 0) + add (51)) + val (52, 0) + add (52) + (juce::int8) h[41]);
                g.pan = juce::jlimit (-1.0f, 1.0f, (val (17, 0) + add (17)) / 500.0f);
                g.gainDb = -0.04f * juce::jlimit (0, 1440, val (48, 0) + add (48));
                auto seconds = [] (int timecents) { return (float) std::pow (2.0, juce::jlimit (-12000, 8000, timecents) / 1200.0); };
                const int drop = juce::jlimit (0, 1440, val (37, 0) + add (37)); // centibels abaixo do pico
                if (drop > 0)
                {
                    g.hold = seconds (val (35, -12000) + add (35));
                    g.decay = seconds (val (36, -12000) + add (36));
                    g.sustain = drop >= 1000 ? 0.0f : juce::Decibels::decibelsToGain (-drop / 10.0f);
                }
                g.loopStart = (int) (loopStart - start);
                g.loopEnd = juce::jmin ((int) (loopEnd - start) - 1, (int) len - 2);
                g.loop = (val (54, 0) & 1) != 0 && g.loopStart >= 0 && g.loopEnd > g.loopStart;
                ins.regions.push_back (g);
            }
        }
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
        for (auto& r : instrument->regions) // até 8 regiões por nota (SF2 estéreo usa duas)
        {
            if (found >= 8 || note < r.lokey || note > r.hikey || v < r.lovel || v > r.hivel) continue;
            ++found;
            for (int c = 0; c < copies; ++c)
            {
                // detune espalhado em torno da afinação original (em cents)
                const double cents = copies > 1 ? params.detune * (2.0 * c / (copies - 1) - 1.0) : 0.0;
                layers[count++] = { &r, 0.0,
                    std::pow (2.0, (note + r.transpose - r.root + (r.tune + cents) / 100.0) / 12.0) * r.rate / getSampleRate(),
                    juce::Decibels::decibelsToGain (r.gainDb) * norm };
                if (r.sustain < 1.0f) // 100 dB de queda em r.decay segundos
                {
                    layers[count - 1].holdLeft = (int) (r.hold * getSampleRate());
                    layers[count - 1].fall = (float) std::pow (10.0, -5.0 / juce::jmax (1.0, r.decay * getSampleRate()));
                }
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
                if (y.holdLeft > 0) --y.holdLeft;
                else if (y.env > r.sustain) y.env = juce::jmax (r.sustain, y.env * y.fall);
                if (y.env < 0.00002f) continue;
                alive = true;
                const float a = (float) (y.pos - i);
                auto read = [&] (int ch) { auto* d = r.data->getReadPointer (ch); return d[i] + a * (d[i + 1] - d[i]); };
                l  += read (0) * y.gain * y.env * juce::jmin (1.0f, 1.0f - r.pan);
                rr += read (1) * y.gain * y.env * juce::jmin (1.0f, 1.0f + r.pan);
                y.pos += y.step * bend * vibrato;
            }
            out.addSample (0, s, l * env);
            if (out.getNumChannels() > 1) out.addSample (1, s, rr * env);
            if (! alive || ! adsr.isActive()) { count = 0; clearCurrentNote(); return; }
        }
    }
private:
    struct Layer { const Region* region; double pos, step; float gain; int holdLeft = 0; float env = 1.0f, fall = 1.0f; };
    std::shared_ptr<Instrument>& instrument;
    VoiceParams& params;
    Layer layers[40] {};
    int count = 0;
    float level = 1.0f;
    double bend = 1.0, lfo = 0.0;
    juce::ADSR adsr;
};
