#include "../Source/Plugin.cpp"
int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    XS30 p;
    p.setPlayConfigDetails (0, 2, 44100, 512);
    p.prepareToPlay (44100, 512);
    int bad = 0;
    juce::File dir (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    for (auto& f : dir.findChildFiles (juce::File::findFiles, true, "*.sfz"))
    {
        auto msg = p.loadTimbre (f);
        juce::AudioBuffer<float> buf (2, 512);
        float peak = 0;
        for (int b = 0; b < 500; ++b)
        {
            juce::MidiBuffer m;
            if (b == 0) m.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 100), 0);
            if (b == 200) m.addEvent (juce::MidiMessage::noteOff (1, 69), 0);
            p.processBlock (buf, m);
            if (b < 200) peak = juce::jmax (peak, buf.getMagnitude (0, 512));
        }
        const float tail = buf.getMagnitude (0, 512);
        std::printf ("%s | pico %.3f | fim %.5f\n", msg.toRawUTF8(), peak, tail);
        if (peak < 0.01f || peak > 1.0f || tail > 0.01f) ++bad;
    }
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    p.folder = dir;
    ed.reset (p.createEditor());
    auto img = ed->createComponentSnapshot (ed->getLocalBounds());
    juce::File ("/tmp/tela.png").deleteFile();
    juce::FileOutputStream os (juce::File ("/tmp/tela.png"));
    juce::PNGImageFormat().writeImageToStream (img, os);
    return bad;
}
