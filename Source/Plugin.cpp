#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

using APVTS = juce::AudioProcessorValueTreeState;
using Coefs = juce::dsp::IIR::ArrayCoefficients<float>;
using Filter = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>;

static APVTS::ParameterLayout createLayout()
{
    APVTS::ParameterLayout layout;
    auto add = [&layout](const char* id, const char* name, float min, float max, float def, float skew = 1.0f)
    {
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{id, 1}, name,
            juce::NormalisableRange<float>(min, max, 0.01f, skew), def));
    };
    add("hpf",    "EQ Corte de graves (Hz)", 20, 500, 20, 0.5f);
    add("low",    "EQ Grave (dB)",   -12, 12, 0);
    add("mid",    "EQ Medio (dB)",   -12, 12, 0);
    add("high",   "EQ Agudo (dB)",   -12, 12, 0);
    add("peak",   "Comp Peak Reduction", 0, 100, 0);
    add("gain",   "Comp Gain (dB)",    0, 30, 0);
    layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{"mode", 1},
        "Comp Modo", juce::StringArray{"Compress", "Limit"}, 0));
    add("mix",    "Reverb Mix (%)",        0, 100, 20);
    add("predel", "Reverb Predelay (ms)",  0, 200, 20);
    add("decay",  "Reverb Decay (s)",   0.6f,   8,  2);
    return layout;
}

class MasterCopia : public juce::AudioProcessor
{
public:
    MasterCopia()
        : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                          .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          params(*this, nullptr, "PARAMS", createLayout()) {}

    void prepareToPlay(double sampleRate, int blockSize) override
    {
        sr = sampleRate;
        juce::dsp::ProcessSpec spec{sr, (juce::uint32) blockSize, 2};
        for (auto* f : {&hp, &lowShelf, &midPeak, &highShelf}) { updateEq(); f->prepare(spec); }
        predelay.setMaximumDelayInSamples((int) (sr * 0.2) + 1);
        predelay.prepare(spec);
        reverb.prepare(spec);
        wet.setSize(2, blockSize);
        envFast = envSlow = 0.0f;
    }
    void releaseResources() override {}

    bool isBusesLayoutSupported(const BusesLayout& l) const override
    {
        auto out = l.getMainOutputChannelSet();
        return l.getMainInputChannelSet() == out
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int channels = buffer.getNumChannels(), samples = buffer.getNumSamples();
        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);

        analyse(buffer);

        // 1) EQ
        updateEq();
        hp.process(context); lowShelf.process(context); midPeak.process(context); highShelf.process(context);

        // 2) Compressor estilo optico: release em dois estagios
        const float threshold = -0.4f * get("peak");
        const float ratio = get("mode") > 0.5f ? 12.0f : 3.0f;
        const float makeup = juce::Decibels::decibelsToGain(get("gain"));
        const bool active = get("peak") > 0.0f;
        const float attack = coef(0.010f), relFast = coef(0.060f), relSlow = coef(1.0f);

        float maxReduction = 0.0f;
        for (int i = 0; i < samples; ++i)
        {
            float level = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
                level = juce::jmax(level, std::abs(buffer.getSample(ch, i)));
            envFast = level + (level > envFast ? attack : relFast) * (envFast - level);
            envSlow = level + (level > envSlow ? coef(0.2f) : relSlow) * (envSlow - level);

            float over = juce::Decibels::gainToDecibels(juce::jmax(envFast, envSlow)) - threshold;
            const float knee = 10.0f;
            if (over <= -knee / 2) over = 0.0f;
            else if (over < knee / 2) over = (over + knee / 2) * (over + knee / 2) / (2 * knee);

            const float reduction = active ? over * (1.0f - 1.0f / ratio) : 0.0f;
            maxReduction = juce::jmax(maxReduction, reduction);
            const float g = juce::Decibels::decibelsToGain(-reduction) * makeup;
            for (int ch = 0; ch < channels; ++ch)
                buffer.setSample(ch, i, buffer.getSample(ch, i) * g);
        }

        reductionDb = maxReduction;

        // 3) Reverb com predelay (decay aproximado)
        const float feedback = std::pow(10.0f, -3.0f * 0.0317f / get("decay"));
        juce::dsp::Reverb::Parameters rp;
        rp.roomSize = juce::jlimit(0.0f, 1.0f, (feedback - 0.7f) / 0.28f);
        rp.damping = 0.4f;
        rp.wetLevel = 0.33f;
        rp.dryLevel = 0.0f;
        rp.width = 1.0f;
        reverb.setParameters(rp);

        wet.setSize(channels, samples, false, false, true);
        predelay.setDelay((float) (get("predel") * 0.001 * sr));
        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < samples; ++i)
            {
                predelay.pushSample(ch, buffer.getSample(ch, i));
                wet.setSample(ch, i, predelay.popSample(ch));
            }
        juce::dsp::AudioBlock<float> wetBlock(wet);
        reverb.process(juce::dsp::ProcessContextReplacing<float>(wetBlock));

        const float mix = get("mix") * 0.01f;
        buffer.applyGain(1.0f - mix);
        for (int ch = 0; ch < channels; ++ch)
            buffer.addFrom(ch, 0, wet, ch, 0, samples, mix);
    }

    juce::AudioProcessorEditor* createEditor() override;

    APVTS& state() { return params; }
    float value(const char* id) const { return get(id); }
    double rate() const { return sr; }
    std::atomic<float> reductionDb{0.0f};

    void startAuto() { ready = false; request = true; }

    // Chamado pela interface. Retorna 0 = aguardando, 1 = ajustado, -1 = sem audio
    int finishAuto(int type)
    {
        if (! ready.exchange(false)) return 0;
        if (count < (int) (sr * 0.5)) return -1;

        const double total = eLow + eMid + eHigh + 1.0e-12;
        const double low = eLow / total, mid = eMid / total, high = eHigh / total;
        const float rmsDb = (float) (10.0 * std::log10(eAll / count + 1.0e-12));
        const bool grave = type == 1 || type == 2; // bateria ou baixo

        //                     Voz   Bateria Baixo  Instrumento
        const float hpf[]   = { 90,   30,    30,    60 };
        const float over[]  = { 8,    6,     8,     5 };
        const float mix[]   = { 18,   12,    0,     20 };
        const float pre[]   = { 40,   10,    0,     20 };
        const float decay[] = { 1.8f, 1.0f,  0.6f,  2.2f };

        set("hpf", hpf[type]);
        set("low", low > (grave ? 0.8 : 0.5) ? -3.0f : (low < 0.15 ? 2.0f : 0.0f));
        set("mid", mid > 0.75 ? -2.0f : 0.0f);
        set("high", high < 0.05 ? 3.0f : (high > 0.3 ? -2.0f : 0.0f));
        const float threshold = rmsDb + 6.0f - over[type];
        set("peak", juce::jlimit(0.0f, 100.0f, -threshold / 0.4f));
        set("gain", over[type] * 0.5f);
        set("mode", 0.0f);
        set("mix", mix[type]);
        set("predel", pre[type]);
        set("decay", decay[type]);
        return 1;
    }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Master Copia"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 8.2; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary(*xml, data);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size)) params.replaceState(juce::ValueTree::fromXml(*xml));
    }

private:
    float get(const char* id) const { return params.getRawParameterValue(id)->load(); }
    float coef(float seconds) const { return std::exp(-1.0f / (float) (seconds * sr)); }
    void updateEq()
    {
        auto gain = [this](const char* id) { return juce::Decibels::decibelsToGain(get(id)); };
        *hp.state        = Coefs::makeHighPass(sr, get("hpf"));
        *lowShelf.state  = Coefs::makeLowShelf(sr, 100.0f, 0.707f, gain("low"));
        *midPeak.state   = Coefs::makePeakFilter(sr, 1000.0f, 0.8f, gain("mid"));
        *highShelf.state = Coefs::makeHighShelf(sr, 8000.0f, 0.707f, gain("high"));
    }

    void set(const char* id, float value)
    {
        auto* p = params.getParameter(id);
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(value));
        p->endChangeGesture();
    }

    // Mede o audio de entrada por 5 segundos (graves, medios, agudos e volume)
    void analyse(const juce::AudioBuffer<float>& buffer)
    {
        if (request.exchange(false))
        {
            eLow = eMid = eHigh = eAll = 0.0;
            count = 0;
            lpLow = lpHigh = 0.0f;
            remaining = (int) (sr * 5.0);
        }
        if (remaining <= 0) return;

        const float aLow = 1.0f - coef(1.0f / (juce::MathConstants<float>::twoPi * 200.0f));
        const float aHigh = 1.0f - coef(1.0f / (juce::MathConstants<float>::twoPi * 4000.0f));
        const int channels = buffer.getNumChannels();

        for (int i = 0; i < buffer.getNumSamples() && remaining > 0; ++i, --remaining)
        {
            float x = 0.0f;
            for (int ch = 0; ch < channels; ++ch) x += buffer.getSample(ch, i) / (float) channels;
            lpLow += aLow * (x - lpLow);
            lpHigh += aHigh * (x - lpHigh);
            if (std::abs(x) < 0.001f) continue; // ignora silencio

            eLow += lpLow * lpLow;
            eMid += (lpHigh - lpLow) * (lpHigh - lpLow);
            eHigh += (x - lpHigh) * (x - lpHigh);
            eAll += x * x;
            ++count;
        }
        if (remaining <= 0) ready = true;
    }

    std::atomic<bool> request{false}, ready{false};
    double eLow = 0, eMid = 0, eHigh = 0, eAll = 0;
    float lpLow = 0, lpHigh = 0;
    int count = 0, remaining = 0;

    APVTS params;
    Filter hp, lowShelf, midPeak, highShelf;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> predelay;
    juce::dsp::Reverb reverb;
    juce::AudioBuffer<float> wet;
    double sr = 44100.0;
    float envFast = 0.0f, envSlow = 0.0f;
};

static const juce::Colour ink(0xff24211c), amber(0xfff5b942), blue(0xff8fa8ff), cyan(0xff5fd8e8), muted(0xffb8c0cc);

struct Look : juce::LookAndFeel_V4
{
    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos,
                          float start, float end, juce::Slider& s) override
    {
        const float r = (float) juce::jmin(w, h) * 0.5f - 2.0f;
        const juce::Point<float> c((float) x + (float) w * 0.5f, (float) y + (float) h * 0.5f);
        g.setColour(s.findColour(juce::Slider::rotarySliderFillColourId));
        g.fillEllipse(c.x - r, c.y - r, r * 2, r * 2);
        const float a = start + pos * (end - start);
        g.setColour(s.findColour(juce::Slider::thumbColourId));
        g.drawLine({c.getPointOnCircumference(r * 0.3f, a), c.getPointOnCircumference(r * 0.9f, a)}, 6.0f);
    }
};

// Grafico do EQ: arraste os pontos. Duplo clique zera o ponto.
class EqGraph : public juce::Component
{
public:
    explicit EqGraph(MasterCopia& p) : strip(p) {}

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff0c0d10));
        g.setFont(12.0f);
        for (float f : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f})
        {
            const int x = (int) toX(f);
            g.setColour(juce::Colour(0xff24272e));
            g.drawVerticalLine(x, 0.0f, (float) getHeight());
            g.setColour(muted);
            const auto text = f < 1000 ? juce::String((int) f) + " Hz" : juce::String((int) f / 1000) + " kHz";
            g.drawText(text, x - 30, getHeight() - 16, 60, 14, juce::Justification::centred);
        }
        for (int db : {12, 6, 0, -6, -12})
        {
            const int y = (int) toY((float) db);
            g.setColour(juce::Colour(0xff24272e));
            g.drawHorizontalLine(y, 0.0f, (float) getWidth());
            g.setColour(amber);
            g.drawText((db > 0 ? "+" : "") + juce::String(db) + " dB", getWidth() - 56, y - 15, 50, 14,
                       juce::Justification::right);
        }

        using C = juce::dsp::IIR::Coefficients<float>;
        const double sr = strip.rate();
        auto gain = [this](const char* id) { return juce::Decibels::decibelsToGain(strip.value(id)); };
        const C::Ptr bands[] = { C::makeHighPass(sr, strip.value("hpf")),
                                 C::makeLowShelf(sr, 100.0f, 0.707f, gain("low")),
                                 C::makePeakFilter(sr, 1000.0f, 0.8f, gain("mid")),
                                 C::makeHighShelf(sr, 8000.0f, 0.707f, gain("high")) };
        juce::Path curve;
        for (int x = 0; x <= getWidth(); x += 2)
        {
            const double f = 20.0 * std::pow(1000.0, (double) x / getWidth());
            double mag = 1.0;
            for (auto& b : bands) mag *= b->getMagnitudeForFrequency(f, sr);
            const float y = toY((float) juce::Decibels::gainToDecibels(mag));
            if (x == 0) curve.startNewSubPath(0.0f, y); else curve.lineTo((float) x, y);
        }
        g.setColour(amber);
        g.strokePath(curve, juce::PathStrokeType(3.0f));
        for (int i = 0; i < 4; ++i)
            g.fillEllipse(juce::Rectangle<float>(16, 16).withCentre(point(i)));
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        active = nearest(e.position);
        if (active >= 0) param(active)->beginChangeGesture();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (active < 0) return;
        const float v = active == 0
            ? juce::jlimit(20.0f, 500.0f, 20.0f * std::pow(1000.0f, e.position.x / (float) getWidth()))
            : juce::jlimit(-12.0f, 12.0f, ((float) getHeight() * 0.5f - e.position.y) / 5.0f);
        param(active)->setValueNotifyingHost(param(active)->convertTo0to1(v));
    }
    void mouseUp(const juce::MouseEvent&) override
    {
        if (active >= 0) param(active)->endChangeGesture();
        active = -1;
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const int i = nearest(e.position);
        if (i >= 0) param(i)->setValueNotifyingHost(param(i)->getDefaultValue());
    }

private:
    float toX(float f) const { return (float) getWidth() * std::log10(f / 20.0f) / 3.0f; }
    float toY(float db) const { return (float) getHeight() * 0.5f - db * 5.0f; }
    juce::Point<float> point(int i) const
    {
        if (i == 0) return { juce::jmax(8.0f, toX(strip.value("hpf"))), toY(0) };
        const char* ids[] = { "hpf", "low", "mid", "high" };
        const float freqs[] = { 20, 100, 1000, 8000 };
        return { toX(freqs[i]), toY(strip.value(ids[i])) };
    }
    int nearest(juce::Point<float> p) const
    {
        for (int i = 0; i < 4; ++i)
            if (point(i).getDistanceFrom(p) < 20.0f) return i;
        return -1;
    }
    juce::RangedAudioParameter* param(int i)
    {
        const char* ids[] = { "hpf", "low", "mid", "high" };
        return strip.state().getParameter(ids[i]);
    }
    MasterCopia& strip;
    int active = -1;
};

// Tela de 900 x 820
class Panel : public juce::Component, private juce::Timer
{
public:
    explicit Panel(MasterCopia& p) : strip(p), eq(p)
    {
        setLookAndFeel(&look);
        addAndMakeVisible(eq);
        type.addItemList({"Voz", "Bateria", "Baixo", "Instrumento"}, 1);
        type.setSelectedId(1);
        mode.addItemList({"Compress", "Limit"}, 1);
        modeLink = std::make_unique<APVTS::ComboBoxAttachment>(p.state(), "mode", mode);
        button.setColour(juce::TextButton::buttonColourId, amber);
        button.setColour(juce::TextButton::textColourOffId, juce::Colour(0xff11141a));
        button.onClick = [this]
        {
            strip.startAuto();
            button.setEnabled(false);
            status.setText("Toque por 5 segundos...", juce::dontSendNotification);
            waiting = true;
        };
        for (auto* c : std::initializer_list<juce::Component*>{&type, &mode, &button, &status})
            addAndMakeVisible(c);

        const char* ids[] = { "mix", "predel", "decay", "gain", "peak" };
        for (int i = 0; i < 5; ++i)
        {
            auto& s = knobs[i];
            s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
            s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, 18);
            s.setColour(juce::Slider::rotarySliderFillColourId, i < 2 ? blue : (i == 2 ? cyan : juce::Colour(0xff1c1c1c)));
            s.setColour(juce::Slider::thumbColourId, i < 3 ? juce::Colour(0xff141a30) : juce::Colours::white);
            s.setColour(juce::Slider::textBoxTextColourId, i < 3 ? juce::Colours::white : ink);
            s.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
            addAndMakeVisible(s);
            links[i] = std::make_unique<APVTS::SliderAttachment>(p.state(), ids[i], s);
        }
        setSize(900, 820);
        eq.setBounds(20, 76, 860, 190);
        type.setBounds(500, 22, 140, 40);
        button.setBounds(652, 22, 90, 40);
        status.setBounds(750, 22, 140, 40);
        knobs[0].setBounds(220, 328, 100, 102);
        knobs[1].setBounds(400, 328, 100, 102);
        knobs[2].setBounds(575, 316, 120, 126);
        mode.setBounds(64, 530, 140, 36);
        knobs[3].setBounds(84, 620, 100, 110);
        knobs[4].setBounds(716, 590, 100, 110);
        startTimerHz(30);
    }
    ~Panel() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff2b2d31));
        g.setColour(juce::Colours::white);
        g.setFont(22.0f);
        g.drawText("Channel Strip 3 em 1", 20, 22, 400, 40, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff191d33));
        g.fillRect(20, 278, 860, 200);
        g.setColour(juce::Colour(0xffdedbd2));
        g.fillRoundedRectangle(20, 490, 860, 310, 6);

        g.setFont(14.0f);
        g.setColour(juce::Colours::white);
        g.drawText("MIX (%)", 220, 300, 100, 20, juce::Justification::centred);
        g.drawText("PREDELAY (ms)", 390, 300, 120, 20, juce::Justification::centred);
        g.drawText("DECAY (s)", 575, 292, 120, 20, juce::Justification::centred);
        g.setColour(ink);
        g.drawText("GAIN (dB)", 74, 760, 120, 20, juce::Justification::centred);
        g.drawText("PEAK REDUCTION", 686, 730, 160, 20, juce::Justification::centred);
        g.drawText(juce::String::fromUTF8("COMPRESSOR \xc3\x93PTICO"), 330, 520, 240, 20, juce::Justification::centred);
        dial(g, knobs[3], 0, 30, 6);
        dial(g, knobs[4], 0, 100, 10);

        // medidor de reducao (0 a direita)
        g.setColour(juce::Colour(0xff3a3a3c));
        g.fillRoundedRectangle(330, 550, 240, 150, 8);
        g.setColour(juce::Colour(0xfff3d99a));
        g.fillRect(340, 560, 220, 130);
        auto arc = [](float t) { return juce::Point<float>(365 + 170 * t, 640 - 120 * t * (1 - t)); };
        juce::Path path;
        path.startNewSubPath(365, 640);
        path.quadraticTo(450, 580, 535, 640);
        g.setColour(ink);
        g.strokePath(path, juce::PathStrokeType(2.0f));
        for (int i = 0; i <= 4; ++i)
        {
            const auto q = arc((float) i / 4.0f);
            g.drawLine(q.x, q.y, q.x, q.y - 7, 2.0f);
            g.drawText(juce::String(20 - 5 * i), (int) q.x - 15, (int) q.y - 24, 30, 14, juce::Justification::centred);
        }
        g.drawText(juce::String::fromUTF8("REDU\xc3\x87\xc3\x83O dB"), 340, 650, 220, 16, juce::Justification::centred);
        const auto tip = arc(1.0f - juce::jlimit(0.0f, 20.0f, needle) / 20.0f);
        g.drawLine(450, 682, tip.x, tip.y, 2.0f);
    }

private:
    static void dial(juce::Graphics& g, const juce::Slider& s, int min, int max, int steps)
    {
        const juce::Point<float> c((float) s.getX() + (float) s.getWidth() * 0.5f,
                                   (float) s.getY() + (float) (s.getHeight() - 18) * 0.5f);
        for (int i = 0; i <= steps; ++i)
        {
            const float a = juce::MathConstants<float>::pi * (-0.75f + 1.5f * (float) i / (float) steps);
            const auto q = c.getPointOnCircumference(62.0f, a);
            g.drawText(juce::String(min + (max - min) * i / steps), (int) q.x - 15, (int) q.y - 7, 30, 14,
                       juce::Justification::centred);
        }
    }

    void timerCallback() override
    {
        needle += 0.3f * (strip.reductionDb.load() - needle);
        if (waiting)
        {
            const int result = strip.finishAuto(type.getSelectedItemIndex());
            if (result != 0)
            {
                waiting = false;
                button.setEnabled(true);
                status.setText(result > 0 ? "Pronto!" : "Sem audio.", juce::dontSendNotification);
            }
        }
        repaint();
    }

    Look look;
    MasterCopia& strip;
    EqGraph eq;
    juce::ComboBox type, mode;
    juce::TextButton button{"AUTO"};
    juce::Label status;
    juce::Slider knobs[5];
    std::unique_ptr<APVTS::SliderAttachment> links[5];
    std::unique_ptr<APVTS::ComboBoxAttachment> modeLink;
    float needle = 0.0f;
    bool waiting = false;
};

class Editor : public juce::AudioProcessorEditor
{
public:
    explicit Editor(MasterCopia& p) : AudioProcessorEditor(p), panel(p)
    {
        addAndMakeVisible(panel);
        setResizable(true, true);
        setResizeLimits(630, 574, 1350, 1230);
        getConstrainer()->setFixedAspectRatio(900.0 / 820.0);
        setSize(765, 697);
    }
    void resized() override { panel.setTransform(juce::AffineTransform::scale((float) getWidth() / 900.0f)); }

private:
    Panel panel;
};

juce::AudioProcessorEditor* MasterCopia::createEditor() { return new Editor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new MasterCopia(); }
