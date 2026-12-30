// Vocal Unbox - by John Francis Ramos
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

constexpr int N = 6, FFTN = 2048;
static const char* NAMES[N] = { "Low Cut", "De-Box", "Body", "Honk", "Presence", "Air" };
static const Colour COLS[N] = { Colour(0xff8d99ae), Colour(0xffff6b6b), Colour(0xffffa94d),
                                Colour(0xffffe066), Colour(0xff69db7c), Colour(0xff74c0fc) };
//                              freq    gain   Q      dyn
static const float DEF[N][4] = {{80,     0,    0.71f, 0}, {450,  -3, 1.8f, 4}, {200,  0, 1.0f, 0},
                                {900,    0,    2.0f,  0}, {4000,  1.8f, 1.0f, 0}, {11000, 0, 0.7f, 0}};
static String pid(const char* p, int i) { return p + String(i); }

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1[2] {}, z2[2] {};
    // type: 0 highpass, 1 bell, 2 high shelf, 3 bandpass
    void set(int type, double sr, double f, double q, double db) {
        f = jmin(f, sr * 0.45);
        const double w = MathConstants<double>::twoPi * f / sr, c = std::cos(w),
                     al = std::sin(w) / (2 * q), A = std::pow(10.0, db / 40);
        double B0, B1, B2, A0, A1, A2;
        if (type == 0)      { B0 = (1+c)/2; B1 = -(1+c); B2 = B0; A0 = 1+al; A1 = -2*c; A2 = 1-al; }
        else if (type == 1) { B0 = 1+al*A; B1 = -2*c; B2 = 1-al*A; A0 = 1+al/A; A1 = -2*c; A2 = 1-al/A; }
        else if (type == 2) { const double s = 2*std::sqrt(A)*al;
            B0 = A*((A+1)+(A-1)*c+s); B1 = -2*A*((A-1)+(A+1)*c); B2 = A*((A+1)+(A-1)*c-s);
            A0 = (A+1)-(A-1)*c+s; A1 = 2*((A-1)-(A+1)*c); A2 = (A+1)-(A-1)*c-s; }
        else                { B0 = al; B1 = 0; B2 = -al; A0 = 1+al; A1 = -2*c; A2 = 1-al; }
        b0 = B0/A0; b1 = B1/A0; b2 = B2/A0; a1 = A1/A0; a2 = A2/A0;
    }
    float run(float x, int ch) {
        const double y = b0*x + z1[ch];
        z1[ch] = b1*x - a1*y + z2[ch];
        z2[ch] = b2*x - a2*y;
        return (float) y;
    }
    double db(double sr, double f) const {
        const auto z = std::polar(1.0, -MathConstants<double>::twoPi * f / sr);
        return 20 * std::log10(std::abs((b0 + b1*z + b2*z*z) / (1.0 + a1*z + a2*z*z)) + 1e-9);
    }
};

static AudioProcessorValueTreeState::ParameterLayout layout() {
    AudioProcessorValueTreeState::ParameterLayout l;
    auto add = [&](String id, String name, NormalisableRange<float> r, float d) {
        l.add(std::make_unique<AudioParameterFloat>(ParameterID{id, 1}, name, r, d)); };
    NormalisableRange<float> fr(20, 20000, 1); fr.setSkewForCentre(640);
    NormalisableRange<float> qr(0.3f, 12, 0.01f); qr.setSkewForCentre(1.5f);
    for (int i = 0; i < N; ++i) {
        String n = String(NAMES[i]) + " ";
        add(pid("f", i), n + "Freq", fr, DEF[i][0]);
        add(pid("g", i), n + "Gain", {-18, 18, 0.1f}, DEF[i][1]);
        add(pid("q", i), n + "Q", qr, DEF[i][2]);
        add(pid("d", i), n + "Dynamic Cut", {0, 12, 0.1f}, DEF[i][3]);
        l.add(std::make_unique<AudioParameterBool>(ParameterID{pid("on", i), 1}, n + "On", true));
    }
    add("thr", "Dyn Threshold", {-24, 0, 0.1f}, -10);
    add("out", "Output", {-18, 18, 0.1f}, 0);
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"byp", 1}, "Bypass", false));
    return l;
}

struct Proc : AudioProcessor {
    AudioProcessorValueTreeState s { *this, nullptr, "STATE", layout() };
    Biquad eq[N], det[N], solo;
    float env[N] {}, full = 0, coef = 0;
    std::atomic<float> live[N] {}, peak[2] {};
    std::atomic<int> listen { -1 };
    float fifo[FFTN] {}, scope[FFTN] {};
    int pos = 0;
    std::atomic<bool> ready { false };
    double rate = 44100;

    Proc() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo())
                                             .withOutput("Out", AudioChannelSet::stereo())) {}
    float v(const String& id) const { return s.getRawParameterValue(id)->load(); }
    void prepareToPlay(double sr, int) override {
        rate = sr; coef = (float) std::exp(-1.0 / (0.03 * sr));
        for (int i = 0; i < N; ++i) { eq[i] = {}; det[i] = {}; env[i] = 0; }
        solo = {}; full = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& b) const override {
        auto o = b.getMainOutputChannelSet();
        return o == b.getMainInputChannelSet() && (o == AudioChannelSet::mono() || o == AudioChannelSet::stereo());
    }
    void processBlock(AudioBuffer<float>& buf, MidiBuffer&) override {
        ScopedNoDenormals nd;
        const int ch = jmin(2, buf.getNumChannels()), len = buf.getNumSamples(), ls = listen.load();
        const bool byp = v("byp") > 0.5f;
        const float thr = v("thr"), out = Decibels::decibelsToGain(v("out"));
        float f[N], g[N], q[N], d[N]; bool on[N];
        for (int i = 0; i < N; ++i) {
            f[i] = v(pid("f", i)); g[i] = v(pid("g", i)); q[i] = v(pid("q", i)); d[i] = v(pid("d", i));
            on[i] = v(pid("on", i)) > 0.5f;
            det[i].set(3, rate, f[i], q[i], 0);
        }
        if (ls >= 0) solo.set(3, rate, f[ls], jmax(2.0f, q[ls]), 0);
        for (int start = 0; start < len; start += 32) {
            const int end = jmin(len, start + 32);
            for (int i = 0; i < N; ++i) {
                float eff = g[i];
                if (i > 0 && full > 1e-6f) {
                    const float over = 10 * std::log10(env[i] / full + 1e-9f) - thr;
                    eff -= d[i] * jlimit(0.0f, 1.0f, over / 6);
                }
                live[i] = eff;
                eq[i].set(i == 0 ? 0 : (i == N-1 ? 2 : 1), rate, f[i], q[i], eff);
            }
            for (int n = start; n < end; ++n) {
                float mono = 0;
                for (int c = 0; c < ch; ++c) mono += buf.getSample(c, n) / ch;
                full = coef * full + (1 - coef) * mono * mono;
                for (int i = 1; i < N; ++i) {
                    const float b = det[i].run(mono, 0);
                    env[i] = coef * env[i] + (1 - coef) * b * b;
                }
                float sum = 0;
                for (int c = 0; c < ch; ++c) {
                    float x = buf.getSample(c, n);
                    if (ls >= 0) x = solo.run(x, c);
                    else if (!byp) { for (int i = 0; i < N; ++i) if (on[i]) x = eq[i].run(x, c); x *= out; }
                    buf.setSample(c, n, x);
                    sum += x / ch;
                }
                if (!ready.load()) {
                    fifo[pos++] = sum;
                    if (pos == FFTN) { std::copy(fifo, fifo + FFTN, scope); pos = 0; ready = true; }
                }
            }
        }
        for (int c = 0; c < 2; ++c)
            peak[c] = jmax(buf.getMagnitude(jmin(c, ch - 1), 0, len), peak[c].load() * 0.9f);
    }
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    AudioProcessorParameter* getBypassParameter() const override { return s.getParameter("byp"); }
    const String getName() const override { return "Vocal Unbox"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& m) override { if (auto x = s.copyState().createXml()) copyXmlToBinary(*x, m); }
    void setStateInformation(const void* d, int n) override {
        if (auto x = getXmlFromBinary(d, n)) s.replaceState(ValueTree::fromXml(*x));
    }
};

struct Look : LookAndFeel_V4 {
    Look() {
        setColour(Slider::textBoxOutlineColourId, Colours::transparentBlack);
        setColour(ComboBox::backgroundColourId, Colour(0xff1b1e24));
        setColour(TextButton::buttonColourId, Colour(0xff1b1e24));
        setColour(TextButton::buttonOnColourId, Colour(0xff7a3330));
    }
    void drawRotarySlider(Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, Slider& s) override {
        const auto c = Rectangle<int>(x, y, w, h).toFloat().getCentre();
        const float r = jmin(w, h) / 2.0f - 4, a = a0 + pos * (a1 - a0), in = r - 8;
        auto arc = [&](float to, Colour col) {
            Path p; p.addCentredArc(c.x, c.y, r, r, 0, a0, to, true);
            g.setColour(col); g.strokePath(p, PathStrokeType(4.0f)); };
        arc(a1, Colour(0xff2c3038));
        arc(a, s.findColour(Slider::rotarySliderFillColourId).withAlpha(s.isEnabled() ? 1.0f : 0.3f));
        g.setColour(Colour(0xff55524c)); g.fillEllipse(c.x - in, c.y - in, in * 2, in * 2);
        g.setGradientFill(ColourGradient(Colour(0xff343943), c.x, c.y - in, Colour(0xff1d2025), c.x, c.y + in, false));
        g.fillEllipse(c.x - in + 3, c.y - in + 3, in * 2 - 6, in * 2 - 6);
        g.setColour(Colour(0xffeceef1));
        g.drawLine({ c.getPointOnCircumference(in * 0.35f, a), c.getPointOnCircumference(in * 0.8f, a) }, 3);
    }
};

struct Editor : AudioProcessorEditor, Timer {
    Proc& p;
    Look look;
    int sel = 1, drag = -1;
    bool adv = false;
    dsp::FFT fft { 11 };
    dsp::WindowingFunction<float> win { FFTN, dsp::WindowingFunction<float>::hann };
    float data[FFTN * 2] {}, spec[FFTN / 2] {};
    Slider debox, clarity, out, k[4], thr;
    TextButton byp { "BYPASS" }, prev { "<" }, more { "advanced >" };
    ComboBox presets;
    using SA = AudioProcessorValueTreeState::SliderAttachment;
    std::unique_ptr<SA> ka[4], ta, oa;
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> ba;

    void knob(Slider& s, Colour c) {
        s.setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
        s.setTextBoxStyle(Slider::TextBoxBelow, false, 80, 18);
        s.setColour(Slider::rotarySliderFillColourId, c);
        addAndMakeVisible(s);
    }
    Editor(Proc& pr) : AudioProcessorEditor(pr), p(pr) {
        setLookAndFeel(&look);
        knob(debox, COLS[1]); knob(clarity, COLS[5]); knob(out, COLS[2]); knob(thr, COLS[0]);
        for (auto& s : k) knob(s, COLS[1]);
        for (auto* s : { &debox, &clarity }) { s->setRange(0, 100, 1); s->setTextValueSuffix(" %"); }
        debox.onValueChange = [this] { const float x = (float) debox.getValue() / 100; set("g1", -7.5f * x); set("d1", 10 * x); };
        clarity.onValueChange = [this] { set("g4", 6 * (float) clarity.getValue() / 100); };
        ta = std::make_unique<SA>(p.s, "thr", thr);
        oa = std::make_unique<SA>(p.s, "out", out);
        byp.setClickingTogglesState(true);
        ba = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.s, "byp", byp);
        presets.addItemList({ "Fix Boxy", "Deep Male Vocal", "Female Vocal", "Sit In The Mix", "Flat" }, 1);
        presets.setTextWhenNothingSelected("Presets");
        presets.setJustificationType(Justification::centred);
        presets.onChange = [this] { load(presets.getSelectedId()); };
        prev.onClick = [this] { const int i = presets.getSelectedId(); presets.setSelectedId(i <= 1 ? 5 : i - 1); };
        more.onClick = [this] { adv = !adv; more.setButtonText(adv ? "advanced v" : "advanced >"); showAdvanced(); };
        addAndMakeVisible(byp); addAndMakeVisible(prev); addAndMakeVisible(more); addAndMakeVisible(presets);
        std::fill(spec, spec + FFTN / 2, -90.0f);
        select(1);
        showAdvanced();
        startTimerHz(30);
    }
    ~Editor() override { p.listen = -1; setLookAndFeel(nullptr); }
    void showAdvanced() {
        for (auto& s : k) s.setVisible(adv);
        thr.setVisible(adv);
        if (!adv && (sel == 2 || sel == 3)) select(1);
        setSize(900, adv ? 630 : 500);
        repaint();
    }
    void set(const String& id, float val) {
        auto* a = p.s.getParameter(id);
        a->setValueNotifyingHost(a->convertTo0to1(val));
    }
    void load(int id) {
        if (id < 1) return;
        for (int i = 0; i < N; ++i) {
            set(pid("f", i), DEF[i][0]); set(pid("g", i), id == 5 ? 0 : DEF[i][1]);
            set(pid("q", i), DEF[i][2]); set(pid("d", i), id == 5 ? 0 : DEF[i][3]);
            set(pid("on", i), id == 5 && i == 0 ? 0.0f : 1.0f);
        }
        if (id == 2) { set("f0", 70); set("f1", 350); set("g1", -4); set("g4", 2); set("g5", 2); }
        if (id == 3) { set("f0", 110); set("f1", 550); set("g3", -1.5f); set("g4", 1.5f); set("g5", 2.5f); }
        if (id == 4) { set("f0", 100); set("g2", -1.5f); set("g3", -1.5f); set("g4", 2.5f); set("g5", 3); }
    }
    void select(int i) {
        sel = i;
        const char* ids[4] = { "f", "g", "q", "d" };
        for (int j = 0; j < 4; ++j) {
            ka[j].reset();
            ka[j] = std::make_unique<SA>(p.s, pid(ids[j], i), k[j]);
            k[j].setColour(Slider::rotarySliderFillColourId, COLS[i]);
        }
        k[1].setEnabled(i > 0); k[3].setEnabled(i > 0);
        repaint();
    }
    bool shown(int i) const { return adv || (i != 2 && i != 3); }
    Rectangle<float> graph() const { return { 238, 125, 350, 280 }; }
    float fx(float f) const { return graph().getX() + graph().getWidth() * std::log(f / 20) / std::log(1000.0f); }
    float xf(float x) const { return jlimit(20.0f, 20000.0f, 20 * std::pow(1000.0f, (x - graph().getX()) / graph().getWidth())); }
    float gy(float db) const { return jlimit(graph().getY(), graph().getBottom(), graph().getCentreY() - db / 12 * 140); }
    float yg(float y) const { return jlimit(-12.0f, 12.0f, (graph().getCentreY() - y) * 12 / 140); }
    Point<float> node(int i) const { return { fx(p.v(pid("f", i))), gy(i == 0 ? 0 : p.v(pid("g", i))) }; }
    int hit(Point<float> at) const {
        for (int i = 0; i < N; ++i) if (shown(i) && node(i).getDistanceFrom(at) < 12) return i;
        return -1;
    }
    void label(Graphics& g, const String& t, int cx, int y, Colour c, float size = 12) {
        g.setColour(c); g.setFont(size); g.drawText(t, cx - 90, y, 180, 18, Justification::centred);
    }
    void paint(Graphics& g) override {
        g.fillAll(Colour(0xff15171c));
        for (auto box : { Rectangle<int>(20, 75, 180, 375), { 208, 75, 394, 375 }, { 610, 75, 170, 375 }, { 788, 75, 92, 375 } }) {
            g.setColour(Colour(0xff1b1e24)); g.fillRoundedRectangle(box.toFloat(), 8);
            g.setColour(Colour(0xff30343c)); g.drawRoundedRectangle(box.toFloat(), 8, 1);
        }
        g.setColour(Colours::white); g.setFont(18.0f);
        g.drawText("V O C A L   U N B O X", 24, 24, 280, 22, Justification::left);
        g.setColour(Colours::grey); g.setFont(11.0f);
        g.drawText("by John Francis Ramos", 24, 47, 280, 16, Justification::left);
        label(g, "DE-BOX", 110, 92, COLS[1], 14);
        label(g, "CLARITY", 695, 92, COLS[5], 14);
        label(g, "OUTPUT", 834, 92, Colours::white);
        label(g, "EQUALIZER", 290, 92, Colours::white, 14);
        label(g, "Modern Clean Vocal Processing", 450, 466, Colours::grey, 11);

        const auto r = graph();
        g.setColour(Colour(0xff101217)); g.fillRoundedRectangle(r, 4);
        for (float f : { 20.0f, 200.0f, 2000.0f, 20000.0f }) {
            label(g, f < 1000 ? String((int) f) : String((int) f / 1000) + "k", (int) fx(f), 410, Colours::grey, 10);
            g.setColour(Colour(0xff262a32)); g.drawVerticalLine((int) fx(f), r.getY(), r.getBottom());
        }
        g.drawHorizontalLine((int) r.getCentreY(), r.getX(), r.getRight());
        Biquad b[N];
        for (int i = 0; i < N; ++i)
            b[i].set(i == 0 ? 0 : (i == N-1 ? 2 : 1), p.rate, p.v(pid("f", i)), p.v(pid("q", i)), p.live[i].load());
        Path sp, curve; sp.startNewSubPath(r.getX(), r.getBottom());
        for (int x = 0; x <= (int) r.getWidth(); x += 2) {
            const float f = xf(r.getX() + x);
            const int bin = jlimit(1, FFTN/2 - 1, (int) (f * FFTN / p.rate));
            sp.lineTo(r.getX() + x, jmap(jlimit(-90.0f, 0.0f, spec[bin]), -90.0f, 0.0f, r.getBottom(), r.getY()));
            double db = 0;
            for (int i = 0; i < N; ++i) if (p.v(pid("on", i)) > 0.5f) db += b[i].db(p.rate, f);
            const Point<float> pt(r.getX() + x, gy((float) db));
            if (x == 0) curve.startNewSubPath(pt); else curve.lineTo(pt);
        }
        sp.lineTo(r.getRight(), r.getBottom()); sp.closeSubPath();
        g.setColour(Colour(0xff242932)); g.fillPath(sp);
        g.setColour(Colours::white); g.strokePath(curve, PathStrokeType(2.0f));
        for (int i = 0; i < N; ++i) {
            if (!shown(i)) continue;
            const auto c = node(i);
            g.setColour(COLS[i].withAlpha(p.v(pid("on", i)) > 0.5f ? 1.0f : 0.3f));
            g.fillEllipse(c.x - 7, c.y - 7, 14, 14);
            g.setColour(Colours::white); g.drawEllipse(c.x - 7, c.y - 7, 14, 14, i == sel ? 2.5f : 1.0f);
        }
        for (int c = 0; c < 2; ++c) {
            const float h = jlimit(0.0f, 1.0f, (Decibels::gainToDecibels(p.peak[c].load(), -60.0f) + 60) / 60) * 218;
            const float x = 815.0f + c * 24;
            g.setColour(Colour(0xff0b0c0f)); g.fillRect(x, 212.0f, 14.0f, 218.0f);
            g.setColour(Colour(h > 207 ? 0xffe0bd55 : 0xff7fc76b)); g.fillRect(x, 430 - h, 14.0f, h);
        }
        if (adv) {
            const char* names[5] = { "Freq", "Gain", "Q", "Dynamic Cut", "Dyn Threshold" };
            for (int i = 0; i < 5; ++i) label(g, names[i], 130 + i * 160, 500, Colours::lightgrey);
            label(g, String("Selected band: ") + NAMES[sel], 450, 606, COLS[sel]);
        }
    }
    void resized() override {
        prev.setBounds(330, 27, 30, 30); presets.setBounds(364, 27, 226, 30); byp.setBounds(770, 27, 102, 30);
        debox.setBounds(45, 170, 130, 170); clarity.setBounds(630, 170, 130, 170);
        out.setBounds(801, 120, 66, 82); more.setBounds(780, 460, 100, 28);
        Slider* a[5] = { &k[0], &k[1], &k[2], &k[3], &thr };
        for (int i = 0; i < 5; ++i) a[i]->setBounds(85 + i * 160, 520, 90, 84);
    }
    void mouseDown(const MouseEvent& e) override {
        drag = hit(e.position);
        if (drag < 0) return;
        select(drag);
        if (e.mods.isRightButtonDown() || e.mods.isAltDown()) p.listen = drag;
    }
    void mouseDrag(const MouseEvent& e) override {
        if (drag < 0) return;
        set(pid("f", drag), xf(e.position.x));
        if (drag > 0 && p.listen < 0) set(pid("g", drag), yg(e.position.y));
    }
    void mouseUp(const MouseEvent&) override { p.listen = -1; drag = -1; }
    void mouseDoubleClick(const MouseEvent& e) override {
        const int i = hit(e.position);
        if (i >= 0) set(pid("on", i), p.v(pid("on", i)) > 0.5f ? 0.0f : 1.0f);
    }
    void mouseWheelMove(const MouseEvent& e, const MouseWheelDetails& w) override {
        if (graph().contains(e.position)) set(pid("q", sel), jlimit(0.3f, 12.0f, p.v(pid("q", sel)) * std::pow(2.0f, w.deltaY)));
    }
    void timerCallback() override {
        if (!debox.isMouseButtonDown()) debox.setValue(-p.v("g1") / 7.5f * 100, dontSendNotification);
        if (!clarity.isMouseButtonDown()) clarity.setValue(p.v("g4") / 6 * 100, dontSendNotification);
        if (p.ready.load()) {
            std::fill(data, data + FFTN * 2, 0.0f);
            std::copy(p.scope, p.scope + FFTN, data);
            p.ready = false;
            win.multiplyWithWindowingTable(data, FFTN);
            fft.performFrequencyOnlyForwardTransform(data);
            for (int i = 0; i < FFTN/2; ++i)
                spec[i] = jmax(spec[i] - 2.0f, Decibels::gainToDecibels(data[i] * 4 / FFTN, -90.0f));
        }
        repaint();
    }
};
AudioProcessorEditor* Proc::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
