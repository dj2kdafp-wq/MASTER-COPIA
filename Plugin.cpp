#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <vector>

constexpr int N = 4096, BINS = N / 2 + 1;
using Spec = std::array<double, BINS>;

class Proc : public juce::AudioProcessor, private juce::Timer
{
public:
    juce::AudioProcessorValueTreeState params;
    std::atomic<int> learning { 0 };   // 0 = nada, 1 = referencia, 2 = minha faixa

    Proc() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                              .withOutput ("Out", juce::AudioChannelSet::stereo())),
             params (*this, nullptr, "P", layout())
    {
        ref.fill (0); mine.fill (0);
        startTimerHz (5);
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        return { std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "amount", 1 }, "Equalizacao", 0.0f, 1.0f, 0.75f),
                 std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "master", 1 }, "Master", 0.0f, 1.0f, 0.75f),
                 std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "voice", 1 }, "Modo voz", false) };
    }

    void prepareToPlay (double sr, int block) override
    {
        rate = sr;
        conv.prepare ({ sr, (juce::uint32) block, 2 });
        setLatencySamples (N / 2);
        rebuild();
    }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
    {
        const int mode = learning.load();
        if (mode != 0)
        {
            const juce::SpinLock::ScopedTryLockType l (lock);
            if (l.isLocked())
                for (int i = 0; i < buf.getNumSamples(); ++i)
                {
                    fifo[(size_t) pos++] = 0.5f * (buf.getSample (0, i) + buf.getSample (buf.getNumChannels() - 1, i));
                    if (pos == N) analyse (mode == 1 ? ref : mine, mode == 1 ? refFrames : mineFrames);
                }
        }
        juce::dsp::AudioBlock<float> b (buf);
        conv.process (juce::dsp::ProcessContextReplacing<float> (b));
    }

    void learn (int mode)
    {
        {
            const juce::SpinLock::ScopedLockType l (lock);
            learning = mode; pos = 0;
            if (mode == 1) { ref.fill (0); refFrames = 0; }
            if (mode == 2) { mine.fill (0); mineFrames = 0; }
        }
        rebuild();   // durante a captura o som passa sem EQ
    }

    std::array<std::atomic<float>, 64> curve {}, refLine {}, mineLine {};
    std::atomic<bool> hasRef { false }, hasMine { false };

    void next()   // um botao so: avanca para o proximo passo
    {
        if (learning != 0) learn (0);
        else if (refFrames == 0) learn (1);
        else if (mineFrames == 0) learn (2);
        else { refFrames = 0; mineFrames = 0; learn (0); }
    }

    juce::String buttonText() const
    {
        if (learning != 0) return "Parar";
        if (refFrames == 0) return "Capturar referencia";
        return mineFrames == 0 ? "Capturar minha faixa" : "Recomecar";
    }

    juce::String status() const
    {
        if (learning == 1) return "Ouvindo a REFERENCIA... (" + juce::String (refFrames.load()) + ")";
        if (learning == 2) return "Ouvindo a SUA faixa... (" + juce::String (mineFrames.load()) + ")";
        if (refFrames > 0 && mineFrames > 0) return "EQ aplicada";
        return refFrames > 0 ? "Referencia pronta. Agora capture a sua faixa." : "Capture a referencia.";
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Master Copia"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.1; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& dest) override
    {
        juce::MemoryOutputStream o (dest, false);
        o.writeFloat (*params.getRawParameterValue ("amount"));
        o.writeFloat (*params.getRawParameterValue ("master"));
        o.writeBool (*params.getRawParameterValue ("voice") > 0.5f);
        o.writeInt (refFrames); o.writeInt (mineFrames);
        o.write (ref.data(), sizeof (Spec)); o.write (mine.data(), sizeof (Spec));
    }
    void setStateInformation (const void* data, int size) override
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        if (size < (int) (2 * sizeof (Spec))) return;
        params.getParameter ("amount")->setValueNotifyingHost (in.readFloat());
        params.getParameter ("master")->setValueNotifyingHost (in.readFloat());
        params.getParameter ("voice")->setValueNotifyingHost (in.readBool() ? 1.0f : 0.0f);
        {
            const juce::SpinLock::ScopedLockType l (lock);
            refFrames = in.readInt(); mineFrames = in.readInt();
            in.read (ref.data(), sizeof (Spec)); in.read (mine.data(), sizeof (Spec));
        }
        rebuild();
    }

private:
    void analyse (Spec& acc, std::atomic<int>& frames)
    {
        double energy = 0;
        for (float s : fifo) energy += s * s;
        if (energy / N > 1.0e-6)   // ignora silencio
        {
            work.fill (0);
            std::copy (fifo.begin(), fifo.end(), work.begin());
            window.multiplyWithWindowingTable (work.data(), N);
            fft.performFrequencyOnlyForwardTransform (work.data());
            for (int k = 0; k < BINS; ++k) acc[(size_t) k] += (double) work[(size_t) k] * work[(size_t) k];
            ++frames;
        }
        std::copy (fifo.begin() + N / 2, fifo.end(), fifo.begin());
        pos = N / 2;
    }

    static double smoothDb (const Spec& s, int frames, int k)
    {
        const int a = (int) (k * 0.89), b = juce::jmin (BINS - 1, (int) std::ceil (k * 1.12));
        double sum = 0;
        for (int i = a; i <= b; ++i) sum += s[(size_t) i];
        return 10.0 * std::log10 (sum / ((b - a + 1) * (double) frames) + 1.0e-12);
    }

    void rebuild()
    {
        const float amount = *params.getRawParameterValue ("amount");
        const bool voice = *params.getRawParameterValue ("voice") > 0.5f;
        const float master = *params.getRawParameterValue ("master");
        lastAmount = amount; lastMaster = master; lastVoice = voice;
        std::vector<double> H (BINS, 1.0);

        if (learning == 0 && refFrames > 0 && mineFrames > 0)
        {
            std::vector<double> d (BINS);
            double sum = 0, weight = 0;
            for (int k = 0; k < BINS; ++k)
            {
                d[(size_t) k] = smoothDb (ref, refFrames, k) - smoothDb (mine, mineFrames, k);
                const double f = k * rate / N;
                if (f > 100 && f < 8000) { sum += d[(size_t) k] / f; weight += 1.0 / f; }
            }
            double target = 0, result = 0;
            for (int k = 0; k < BINS; ++k)
            {
                const double f = k * rate / N;
                double t = juce::jlimit (0.0, 1.0, (f - 20) / 20) * (f > 18000 ? 0.0 : 1.0);
                if (voice) t *= juce::jlimit (0.0, 1.0, (f - 50) / 40) * juce::jlimit (0.0, 1.0, (15000 - f) / 3000);
                H[(size_t) k] = std::pow (10.0, juce::jlimit (-12.0, 12.0, d[(size_t) k] - sum / weight) * t * amount / 20.0);
                target += ref[(size_t) k] / refFrames;
                result += mine[(size_t) k] / mineFrames * H[(size_t) k] * H[(size_t) k];
            }
            const double gain = std::pow (juce::jlimit (0.25, 4.0, std::sqrt (target / (result + 1.0e-12))), (double) master);
            for (auto& h : H) h *= gain;
        }

        for (int i = 0; i < 64; ++i)
        {
            const double f = 20.0 * std::pow (1000.0, i / 63.0);
            const int k = juce::jlimit (0, BINS - 1, (int) (f * N / rate));
            curve[(size_t) i] = (float) (20.0 * std::log10 (H[(size_t) k] + 1.0e-12));
        }

        auto spectrum = [this] (const Spec& sp, int frames, std::array<std::atomic<float>, 64>& out)
        {
            if (frames <= 0) return false;
            std::array<double, 64> v {};
            double top = -200;
            for (int i = 0; i < 64; ++i)
            {
                const double f = 20.0 * std::pow (1000.0, i / 63.0);
                v[(size_t) i] = smoothDb (sp, frames, juce::jlimit (0, BINS - 1, (int) (f * N / rate)));
                top = juce::jmax (top, v[(size_t) i]);
            }
            for (int i = 0; i < 64; ++i) out[(size_t) i] = (float) juce::jmax (-60.0, v[(size_t) i] - top);
            return true;
        };
        hasRef = spectrum (ref, refFrames, refLine);
        hasMine = spectrum (mine, mineFrames, mineLine);

        std::vector<double> cosine (N);
        for (int i = 0; i < N; ++i) cosine[(size_t) i] = std::cos (juce::MathConstants<double>::twoPi * i / N);
        juce::AudioBuffer<float> ir (1, N);
        for (int n = 0; n < N; ++n)
        {
            const int m = (n - N / 2 + N) % N;
            double v = H[0] + H[N / 2] * cosine[(size_t) ((m * (N / 2)) % N)];
            for (int k = 1; k < N / 2; ++k) v += 2.0 * H[(size_t) k] * cosine[(size_t) ((k * m) % N)];
            ir.setSample (0, n, (float) (v / N * (0.5 - 0.5 * cosine[(size_t) n])));
        }
        conv.loadImpulseResponse (std::move (ir), rate, juce::dsp::Convolution::Stereo::no,
                                  juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
    }

    void timerCallback() override
    {
        if (lastAmount != *params.getRawParameterValue ("amount")
            || lastMaster != *params.getRawParameterValue ("master")
            || lastVoice != (*params.getRawParameterValue ("voice") > 0.5f))
            rebuild();
    }

    double rate = 44100;
    float lastAmount = 0, lastMaster = 0; bool lastVoice = false;
    juce::dsp::Convolution conv;
    juce::dsp::FFT fft { 12 };
    juce::dsp::WindowingFunction<float> window { N, juce::dsp::WindowingFunction<float>::hann, false };
    std::array<float, N> fifo {};
    std::array<float, 2 * N> work {};
    Spec ref, mine;
    std::atomic<int> refFrames { 0 }, mineFrames { 0 };
    int pos = 0;
    juce::SpinLock lock;
};

struct Look : juce::LookAndFeel_V4
{
    Look()
    {
        setColour (juce::TextButton::buttonColourId, juce::Colour (0xfff2a93b));
        setColour (juce::TextButton::textColourOffId, juce::Colour (0xff2a1c33));
        setColour (juce::ToggleButton::textColourId, juce::Colour (0xfff5eefa));
        setColour (juce::ToggleButton::tickColourId, juce::Colour (0xfff2a93b));
    }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float v,
                           float start, float end, juce::Slider&) override
    {
        const auto area = juce::Rectangle<int> (x, y, w, h).toFloat();
        const float r = juce::jmin (area.getWidth(), area.getHeight()) * 0.5f - 8.0f;
        const auto c = area.getCentre();
        juce::Path back, value;
        back.addCentredArc (c.x, c.y, r, r, 0, start, end, true);
        value.addCentredArc (c.x, c.y, r, r, 0, start, start + v * (end - start), true);
        g.setColour (juce::Colour (0xff5b4668)); g.strokePath (back, juce::PathStrokeType (9.0f));
        g.setColour (juce::Colour (0xfff2a93b)); g.strokePath (value, juce::PathStrokeType (9.0f));
        g.setColour (juce::Colour (0xfff5eefa)); g.fillEllipse (area.withSizeKeepingCentre (r * 1.6f, r * 1.6f));
        g.setColour (juce::Colour (0xff2a1c33));
        g.setFont (34.0f);
        g.drawText (juce::String (juce::roundToInt (v * 100)) + "%", area, juce::Justification::centred);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (Proc& p) : AudioProcessorEditor (p), proc (p),
        amountLink (p.params, "amount", amount), masterLink (p.params, "master", master), voiceLink (p.params, "voice", voice)
    {
        setLookAndFeel (&look);
        for (auto* k : { &master, &amount })
        {
            k->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            addAndMakeVisible (k);
        }
        info.setJustificationType (juce::Justification::centred);
        info.setColour (juce::Label::textColourId, juce::Colour (0xfff5eefa));
        addAndMakeVisible (action);
        addAndMakeVisible (voice); addAndMakeVisible (info);
        action.onClick = [this] { proc.next(); timerCallback(); };
        setSize (360, 530);
        timerCallback();
        startTimerHz (10);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff2a1c33));
        const juce::Rectangle<float> screen (16, 44, 328, 180), plot (44, 68, 290, 134);
        g.setColour (juce::Colour (0xff1b1122)); g.fillRoundedRectangle (screen, 10);
        g.setColour (juce::Colour (0xfff5eefa)); g.setFont (20.0f);
        g.drawText ("Master Copia", 0, 10, getWidth(), 26, juce::Justification::centred);
        auto xOf = [&] (double f) { return plot.getX() + (float) (std::log10 (f / 20.0) / 3.0) * plot.getWidth(); };
        g.setFont (11.0f);
        for (int db = -12; db <= 12; db += 6)
        {
            const float y = plot.getCentreY() - db * plot.getHeight() / 30.0f;
            g.setColour (juce::Colour (0xff43324f)); g.drawHorizontalLine ((int) y, plot.getX(), plot.getRight());
            g.setColour (juce::Colour (0xffbba9c6)); g.drawText ((db > 0 ? "+" : "") + juce::String (db), 18, (int) y - 7, 22, 14, juce::Justification::right);
        }
        for (int f : { 50, 100, 200, 500, 1000, 2000, 5000, 10000 })
        {
            const float x = xOf (f);
            g.setColour (juce::Colour (0xff43324f)); g.drawVerticalLine ((int) x, plot.getY(), plot.getBottom());
            g.setColour (juce::Colour (0xffbba9c6));
            g.drawText (f < 1000 ? juce::String (f) : juce::String (f / 1000) + "k", (int) x - 15, 207, 30, 14, juce::Justification::centred);
        }
        auto draw = [&] (const std::array<std::atomic<float>, 64>& d, float offset, float scale, juce::Colour colour, float width)
        {
            juce::Path line;
            for (int i = 0; i < 64; ++i)
            {
                const float x = plot.getX() + i * plot.getWidth() / 63.0f;
                const float y = juce::jlimit (plot.getY(), plot.getBottom(), offset - d[(size_t) i].load() * scale);
                if (i == 0) line.startNewSubPath (x, y); else line.lineTo (x, y);
            }
            g.setColour (colour); g.strokePath (line, juce::PathStrokeType (width));
        };
        const juce::Colour blue (0xff6fb8ff), pink (0xffff7fae), amber (0xfff2a93b);
        if (proc.hasRef) draw (proc.refLine, plot.getY(), plot.getHeight() / 60.0f, blue, 1.5f);
        if (proc.hasMine) draw (proc.mineLine, plot.getY(), plot.getHeight() / 60.0f, pink, 1.5f);
        draw (proc.curve, plot.getCentreY(), plot.getHeight() / 30.0f, amber, 3.0f);
        g.setColour (blue);  g.drawText (juce::String::fromUTF8 ("Refer\xc3\xaancia"), 44, 50, 90, 14, juce::Justification::left);
        g.setColour (pink);  g.drawText ("Sua faixa", 144, 50, 80, 14, juce::Justification::left);
        g.setColour (amber); g.drawText ("EQ (dB)", 244, 50, 80, 14, juce::Justification::left);
        g.setColour (juce::Colour (0xfff5eefa)); g.setFont (16.0f);
        g.drawText ("MASTER", 16, 424, 160, 22, juce::Justification::centred);
        g.drawText (juce::String::fromUTF8 ("EQUALIZA\xc3\x87\xc3\x83O"), 184, 424, 160, 22, juce::Justification::centred);
    }
    void resized() override
    {
        info.setBounds (16, 230, 328, 34);
        master.setBounds (16, 264, 160, 160);
        amount.setBounds (184, 264, 160, 160);
        action.setBounds (40, 456, 280, 40);
        voice.setBounds (135, 500, 110, 24);
    }
private:
    void timerCallback() override
    {
        info.setText (proc.status(), juce::dontSendNotification);
        action.setButtonText (proc.buttonText());
        repaint();
    }
    Proc& proc;
    Look look;
    juce::TextButton action;
    juce::ToggleButton voice { "Modo voz" };
    juce::Slider amount, master;
    juce::Label info;
    juce::AudioProcessorValueTreeState::SliderAttachment amountLink, masterLink;
    juce::AudioProcessorValueTreeState::ButtonAttachment voiceLink;
};

juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
