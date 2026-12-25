#include <JuceHeader.h>
#ifndef DK_FX
 #define DK_FX 0
#endif
static AudioProcessor::BusesProperties kitBuses() {
    auto b = AudioProcessor::BusesProperties().withOutput("Out", AudioChannelSet::stereo(), true);
    return DK_FX ? b.withInput("In", AudioChannelSet::stereo(), true) : b;
}

struct Style {
    const char* name; float bpm, swing, human, drive, bits;
    const char* pad[16]; const char* pat[16]; float pan[16];
};
// x = colpo forte, o = colpo leggero. La lunghezza del pattern puo' variare (poliritmia).
static const Style styles[3] = {
 { "Soulful / Disco", 123, 60, 0.3f, 0.25f, 16,
  {"Kick","Snare","Clap","Rimshot","HH Closed","HH Open","Tom Low","Tom High","Conga Low","Conga High","Perc","Shaker","Cowbell","Finger Snap","Reverse","Vocal"},
  {"x...x...x...x...","","....x.......x...","","xo.oxo.oxo.oxo.o","..x...x...x...x.","","","...o..x....o..x.",".......o.......x","","oooxoooxoooxooox","..x...x...x...x.","","",""},
  {0,0,0,0,.2f,.2f,-.2f,.2f,-.3f,.3f,.15f,-.2f,.25f,0,0,0} },
 { "Tech House", 127, 55.5f, 0.1f, 0.35f, 12,
  {"Kick","Snare","Clap","Rimshot","HH Closed","HH Open","Tom Low","Tom High","Perc 1","Perc 2","Perc 3","Shaker","Zap","Sweep","Crash","Vocal"},
  {"x...x...x...x...","","....x.......x...","","x..ox..ox..ox..o","..x...x...x...x.","","","...x......x.....","......x.......x.","","oxooxxooxxooxxoo","","...........x....","",""},
  {0,0,0,.1f,.15f,.15f,-.2f,.2f,-.3f,.3f,.2f,-.2f,.1f,0,0,0} },
 { "Afro House", 122, 54, 0.6f, 0.15f, 16,
  {"Kick Deep","Rimshot","Snare","Clap Organico","Shaker 1","Shaker 2","HH Closed","Ride","Djembe Bass","Djembe Slap","Conga","Talking Drum","Shekere","Agogo","Kalimba","Vocal Chant"},
  {"x...x...x...x...","....x..x....x...","","............x...","x...x...x...x...","..o...o...o...o.",".o.o.o.o.o.o.o.o","","x.....x..o..",".....x.o...x",".o..o.x..o..o.x.","","x..o.x..o.","x..x..x.x...","",""},
  {0,.15f,0,0,-.2f,-.2f,.2f,.25f,-.35f,.35f,.35f,-.25f,-.3f,.3f,.1f,0} } };

class Kit : public AudioProcessor {
public:
    struct Sample { AudioBuffer<float> data; double rate = 44100; };
    struct Voice { std::shared_ptr<Sample> s; double pos = 0; int wait = 0; float vel = 0, l = 0, r = 0; bool on = false; };
    AudioProcessorValueTreeState apvts;
    std::shared_ptr<Sample> samples[16];
    std::atomic<bool> loop[16];
    std::atomic<int> clicked { 0 };
    Voice voices[16];
    SpinLock lock;
    AudioFormatManager formats;
    IIRFilter hpL, hpR;
    double sr = 44100, beat = 0, lastBeat = -100; int step = 0; float duck = 0, jitter = 0;
    Random rng;

    static String id(const char* n, int i) { return n + String(i); }
    static AudioProcessorValueTreeState::ParameterLayout layout() {
        AudioProcessorValueTreeState::ParameterLayout p;
        auto f = [&](String i, float a, float b, float d) {
            p.add(std::make_unique<AudioParameterFloat>(ParameterID{i,1}, i, NormalisableRange<float>(a,b), d)); };
        for (int i = 0; i < 16; ++i) {
            f(id("gain",i), -36, 12, 0); f(id("pitch",i), -12, 12, 0);
            f(id("pan",i), -1, 1, 0);    f(id("decay",i), 0.02f, 4, 4);
        }
        f("bpm", 100, 140, 123); f("swing", 50, 66, 60); f("human", 0, 1, 0.3f);
        f("drive", 0, 1, 0.25f); f("bits", 8, 16, 16); f("duck", 0, 6, 2.5f); f("hpf", 20, 1000, 20);
        p.add(std::make_unique<AudioParameterBool>(ParameterID{"seq",1}, "Pattern", false));
        return p;
    }
    Kit() : AudioProcessor(kitBuses()),
            apvts(*this, nullptr, "KIT", layout()) {
        formats.registerBasicFormats();
        for (auto& l : loop) l = false;
    }
    float val(const String& i) const { return apvts.getRawParameterValue(i)->load(); }
    void set(const String& i, float v) { auto* p = apvts.getParameter(i); p->setValueNotifyingHost(p->convertTo0to1(v)); }
    int style() const { return (int) apvts.state.getProperty("style", 0); }

    void applyStyle(int n) {
        apvts.state.setProperty("style", n, nullptr);
        auto& s = styles[n];
        set("bpm", s.bpm); set("swing", s.swing); set("human", s.human); set("drive", s.drive); set("bits", s.bits);
        for (int i = 0; i < 16; ++i) set(id("pan",i), s.pan[i]);
    }
    void load(int i, const File& file) {
        std::unique_ptr<AudioFormatReader> r(formats.createReaderFor(file));
        if (r == nullptr || r->lengthInSamples < 2 || r->lengthInSamples > r->sampleRate * 60) return;
        auto s = std::make_shared<Sample>();
        s->rate = r->sampleRate;
        s->data.setSize(2, (int) r->lengthInSamples);
        r->read(&s->data, 0, (int) r->lengthInSamples, 0, true, true);
        apvts.state.setProperty(Identifier(id("file",i)), file.getFullPathName(), nullptr);
        const SpinLock::ScopedLockType sl(lock);
        std::swap(samples[i], s);
    }
    void setLoop(int i, bool b) { loop[i] = b; apvts.state.setProperty(Identifier(id("loop",i)), b, nullptr); }

    void trigger(int i, float vel, int wait = 0) {
        if (!samples[i] || loop[i]) return;
        voices[i] = { samples[i], 0, wait, vel, 0, 0, true };
        if (i == 4 && style() != 2) voices[5].on = false; // chiuso strozza aperto
        if (i == 0) duck = 1;
    }
    void prepareToPlay(double rate, int) override { sr = rate; hpL.reset(); hpR.reset(); }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainOutputChannelSet() == AudioChannelSet::stereo()
            && (!DK_FX || l.getMainInputChannelSet() == AudioChannelSet::stereo());
    }

    void processBlock(AudioBuffer<float>& buf, MidiBuffer& midi) override {
        ScopedNoDenormals nd;
        if (!DK_FX) buf.clear();
        const SpinLock::ScopedTryLockType sl(lock);
        if (!sl.isLocked()) return;

        bool host = false; double bpm = val("bpm"), ppq = 0;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition()) {
                if (pos->getIsPlaying() && pos->getPpqPosition()) {
                    host = true; ppq = *pos->getPpqPosition();
                    if (auto b = pos->getBpm()) bpm = *b;
                }
            }
        const bool seq = val("seq") > 0.5f, run = host || seq;
        if (host) beat = ppq; else if (!seq) { beat = 0; lastBeat = -100; }

        const int clicks = clicked.exchange(0);
        for (int i = 0; i < 16; ++i) if (clicks & (1 << i)) trigger(i, 1.0f);

        const auto& st = styles[style()];
        const float swing = (val("swing") / 100.0f - 0.5f) * 0.5f, human = val("human"), drive = 1.0f + val("drive") * 4.0f;
        const float steps = std::pow(2.0f, val("bits") - 1.0f), duckDb = val("duck");
        const float duckFall = std::exp(-1.0f / (0.12f * (float) sr));
        float gl[16], gr[16], decay[16]; double rate[16];
        for (int i = 0; i < 16; ++i) {
            const float g = Decibels::decibelsToGain(val(id("gain",i))), pan = val(id("pan",i));
            gl[i] = g * jmin(1.0f, 1.0f - pan); gr[i] = g * jmin(1.0f, 1.0f + pan);
            decay[i] = val(id("decay",i));
            rate[i] = std::pow(2.0, val(id("pitch",i)) / 12.0);
        }
        hpL.setCoefficients(IIRCoefficients::makeHighPass(sr, val("hpf")));
        hpR.setCoefficients(IIRCoefficients::makeHighPass(sr, val("hpf")));

        auto it = midi.begin();
        auto* L = buf.getWritePointer(0); auto* R = buf.getWritePointer(1);
        for (int n = 0; n < buf.getNumSamples(); ++n) {
            for (; it != midi.end() && (*it).samplePosition <= n; ++it) {
                auto m = (*it).getMessage();
                const int pad = m.getNoteNumber() - 36;
                if (m.isNoteOn() && pad >= 0 && pad < 16) trigger(pad, m.getFloatVelocity());
            }
            if (run) {
                if (std::abs(beat - lastBeat) > 0.1) step = (int) std::ceil(beat * 4.0 - 0.001);
                lastBeat = beat;
                if (beat >= step * 0.25 + ((step & 1) ? swing : 0.0f) + jitter) {
                    if (seq) for (int i = 0; i < 16; ++i) {
                        const int len = (int) std::strlen(st.pat[i]);
                        if (len == 0) continue;
                        const char c = st.pat[i][jmax(0, step) % len];
                        if (c == '.') continue;
                        float v = (c == 'x' ? 0.95f : 0.55f) * (1.0f - human * 0.3f * rng.nextFloat());
                        const bool lateClap = style() == 2 && i == 3;
                        trigger(i, v, lateClap ? (int) (0.012 * sr) : 0);
                    }
                    ++step;
                    jitter = rng.nextFloat() * human * 0.03f;
                }
            }
            float kl = 0, kr = 0, pl = 0, pr = 0, bl = 0, br = 0;
            const float dg = Decibels::decibelsToGain(-duckDb * duck);
            duck *= duckFall;
            if (DK_FX) { pl = L[n] * dg; pr = R[n] * dg; } // audio della traccia wave nel bus
            for (int i = 0; i < 16; ++i) {
                float a, b;
                if (loop[i]) {
                    if (!run || !samples[i]) continue;
                    // loop: battute stimate (potenza di 2), poi agganciato al BPM (cambia anche il pitch)
                    const int size = samples[i]->data.getNumSamples();
                    const double secs = size / samples[i]->rate;
                    const double beats = std::pow(2.0, std::round(std::log2(secs * bpm / 60.0)));
                    double ph = std::fmod(beat, beats) / beats;
                    if (ph < 0) ph += 1.0;
                    const int x = jmin(size - 1, (int) (ph * size));
                    a = samples[i]->data.getSample(0, x) * gl[i] * dg;
                    b = samples[i]->data.getSample(1, x) * gr[i] * dg;
                } else {
                    auto& v = voices[i];
                    if (!v.on) continue;
                    if (v.wait > 0) { --v.wait; continue; }
                    const int x = (int) v.pos;
                    if (x + 1 >= v.s->data.getNumSamples()) { v.on = false; continue; }
                    const float t = (float) (v.pos / v.s->rate), fr = (float) (v.pos - x);
                    const float env = jlimit(0.0f, 1.0f, (decay[i] - t) / (decay[i] * 0.3f));
                    if (env <= 0) { v.on = false; continue; }
                    auto read = [&](int ch) { const float* d = v.s->data.getReadPointer(ch); return d[x] + fr * (d[x+1] - d[x]); };
                    a = read(0); b = read(1);
                    if (i != 0) { // velocity -> filtro passa basso
                        const float fc = 2500.0f + v.vel * v.vel * 17000.0f;
                        const float k = 1.0f - std::exp(-MathConstants<float>::twoPi * fc / (float) sr);
                        v.l += k * (a - v.l); v.r += k * (b - v.r); a = v.l; b = v.r;
                    }
                    a *= env * v.vel * gl[i]; b *= env * v.vel * gr[i];
                    if (i == 5 || i >= 8 || (i == 4 && style() == 2)) { a *= dg; b *= dg; }
                    v.pos += rate[i] * v.s->rate / sr;
                }
                if (i == 0) { kl += a; kr += b; }
                else if (i >= 8 && i < 12) { bl += a; br += b; }
                else { pl += a; pr += b; }
            }
            if (steps < 30000.0f) { bl = std::round(bl * steps) / steps; br = std::round(br * steps) / steps; }
            const float makeup = 1.0f / std::sqrt(drive);
            L[n] = hpL.processSingleSampleRaw(kl + std::tanh((pl + bl) * drive) * makeup);
            R[n] = hpR.processSingleSampleRaw(kr + std::tanh((pr + br) * drive) * makeup);
            if (run) beat += bpm / 60.0 / sr;
        }
    }
    const String getName() const override { return DK_FX ? "Dance Kit FX" : "Dance Kit"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override;
    void getStateInformation(MemoryBlock& m) override { if (auto x = apvts.copyState().createXml()) copyXmlToBinary(*x, m); }
    void setStateInformation(const void* d, int n) override {
        auto x = getXmlFromBinary(d, n);
        if (x == nullptr) return;
        apvts.replaceState(ValueTree::fromXml(*x));
        for (int i = 0; i < 16; ++i) {
            loop[i] = (bool) apvts.state.getProperty(Identifier(id("loop",i)), false);
            const String path = apvts.state.getProperty(Identifier(id("file",i)), "").toString();
            if (path.isNotEmpty()) load(i, File(path));
        }
    }
};

struct PadButton : TextButton, FileDragAndDropTarget {
    std::function<void(const File&)> onDrop; std::function<void()> onRight;
    bool isInterestedInFileDrag(const StringArray&) override { return true; }
    void filesDropped(const StringArray& f, int, int) override { onDrop(File(f[0])); }
    void mouseDown(const MouseEvent& e) override { if (e.mods.isPopupMenu()) onRight(); else TextButton::mouseDown(e); }
};

class Editor : public AudioProcessorEditor {
    Kit& kit; PadButton pads[16]; Slider knobs[11]; Label labels[11]; ComboBox box; ToggleButton play { "Pattern" };
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> att[11];
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> playAtt;
    int sel = 0;
    void refresh() {
        for (int i = 0; i < 16; ++i) {
            String t = String(i + 1) + ". " + styles[kit.style()].pad[i];
            if (kit.loop[i]) t << " [LOOP]";
            if (kit.samples[i]) t << "\n" << File(kit.apvts.state.getProperty(Identifier(Kit::id("file",i))).toString()).getFileName();
            pads[i].setButtonText(t);
            pads[i].setColour(TextButton::buttonColourId, i == sel ? Colours::darkorange : Colours::darkslategrey);
        }
    }
    void select(int i) {
        sel = i;
        const char* n[4] = { "gain", "pitch", "pan", "decay" };
        for (int k = 0; k < 4; ++k) { att[k].reset(); att[k] = std::make_unique<AudioProcessorValueTreeState::SliderAttachment>(kit.apvts, Kit::id(n[k], i), knobs[k]); }
        refresh();
    }
public:
    Editor(Kit& k) : AudioProcessorEditor(k), kit(k) {
        for (int i = 0; i < 16; ++i) {
            addAndMakeVisible(pads[i]);
            pads[i].onClick = [this, i] { kit.clicked.fetch_or(1 << i); select(i); };
            pads[i].onDrop = [this, i](const File& f) { kit.load(i, f); select(i); };
            pads[i].onRight = [this, i] { kit.setLoop(i, !kit.loop[i]); select(i); };
        }
        const char* names[11] = { "Volume","Pitch","Pan","Decay","BPM","Swing","Human","Drive","Bit","Sidechain","HPF" };
        const char* ids[11] = { "","","","","bpm","swing","human","drive","bits","duck","hpf" };
        for (int i = 0; i < 11; ++i) {
            knobs[i].setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle(Slider::TextBoxBelow, false, 60, 18);
            labels[i].setText(names[i], dontSendNotification); labels[i].setJustificationType(Justification::centred);
            addAndMakeVisible(knobs[i]); addAndMakeVisible(labels[i]);
            if (i >= 4) att[i] = std::make_unique<AudioProcessorValueTreeState::SliderAttachment>(kit.apvts, ids[i], knobs[i]);
        }
        for (int i = 0; i < 3; ++i) box.addItem(styles[i].name, i + 1);
        box.setSelectedId(kit.style() + 1, dontSendNotification);
        box.onChange = [this] { kit.applyStyle(box.getSelectedId() - 1); refresh(); };
        addAndMakeVisible(box); addAndMakeVisible(play);
        playAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(kit.apvts, "seq", play);
        select(0);
        setSize(770, 640);
    }
    void paint(Graphics& g) override { g.fillAll(Colour(0xff171717)); }
    void resized() override {
        box.setBounds(10, 10, 220, 28); play.setBounds(245, 10, 120, 28);
        for (int i = 0; i < 16; ++i) pads[i].setBounds(10 + (i % 4) * 188, 48 + (i / 4) * 92, 182, 86);
        for (int i = 0; i < 11; ++i) {
            const int x = 10 + (i < 4 ? i : i - 4) * 107, y = i < 4 ? 420 : 525;
            labels[i].setBounds(x, y, 100, 18); knobs[i].setBounds(x, y + 18, 100, 82);
        }
    }
};
AudioProcessorEditor* Kit::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Kit(); }
