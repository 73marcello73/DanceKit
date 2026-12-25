#include <JuceHeader.h>
#ifndef BASS_FX
 #define BASS_FX 0
#endif
static const int W = 640, MAXLAG = 340;

class Bass : public AudioProcessor {
    AudioProcessorValueTreeState apvts;
    std::vector<float> line, dry[2]; int wp = 0, dp = 0;
    double sr = 44100, ph = 0; float freq = 55, z = 0, fb = 0, amp = 0, env = 0, fenv = 0, lp = 0; bool held = false;
    int D = 4, dc = 0, hop = 0, note = -1, cand = -1; float a1 = 0, a2 = 0, lastRms = 0; float win[W] = {};

    static BusesProperties buses() {
        auto b = BusesProperties().withOutput("Out", AudioChannelSet::stereo(), true);
        return BASS_FX ? b.withInput("In", AudioChannelSet::stereo(), true) : b;
    }
    static AudioProcessorValueTreeState::ParameterLayout layout() {
        AudioProcessorValueTreeState::ParameterLayout p;
        p.add(std::make_unique<AudioParameterChoice>(ParameterID{"model",1}, "Modello",
              StringArray{ "Finger", "Pick", "Slap", "Muted", "Synth House", "Sub" }, 0));
        auto f = [&](const char* i, const char* n, float a, float b, float d) {
            p.add(std::make_unique<AudioParameterFloat>(ParameterID{i,1}, n, NormalisableRange<float>(a,b), d)); };
        f("tone","Tono",0,1,0.5f); f("drive","Pressione",0,1,0.25f); f("oct","Ottava",-1,1,0); f("vol","Volume",-24,12,0);
        if (BASS_FX) f("mix","Originale / Modello",0,1,1);
        return p;
    }
    float val(const char* i) const { return apvts.getRawParameterValue(i)->load(); }
    int model() const { return (int) val("model"); }

    void noteOn(int n, float v) {
        n += 12 * roundToInt(val("oct"));
        freq = (float) MidiMessage::getMidiNoteInHertz(n);
        held = true; amp = v; env = 1; fenv = 1;
        const int m = model(); if (m > 3) return;
        const float bright[4] = { 0.15f, 0.45f, 0.85f, 0.1f };
        const float k = jlimit(0.02f, 1.0f, bright[m] * (0.4f + val("tone")) * (0.5f + v));
        const int len = jmin((int) (sr / freq) + 2, (int) line.size() - 1), size = (int) line.size();
        Random r; float s = 0, mean = 0;
        for (int i = 0; i < len; ++i) { s += k * (r.nextFloat() * 2 - 1 - s); line[(wp - len + i + size) % size] = s; mean += s / len; }
        for (int i = 0; i < len; ++i) line[(wp - len + i + size) % size] -= mean;
        z = 0;
    }
    float voice() {
        const int m = model(), size = (int) line.size();
        const float tone = val("tone");
        if (m <= 3) { // corda (Karplus-Strong)
            const float base[4] = { 0.25f, 0.45f, 0.7f, 0.18f };
            const float k = jlimit(0.05f, 0.95f, base[m] * (0.5f + tone));
            const float len = (float) (sr / freq) - (1 - k) / k;
            float rp = wp - len; while (rp < 0) rp += size;
            const int i = (int) rp; const float fr = rp - i;
            const float y = line[i % size] + fr * (line[(i + 1) % size] - line[i % size]);
            z += k * (y - z);
            fb = !held ? 0.9f : (m == 3 ? 0.95f : 0.996f);
            line[wp] = z * fb; wp = (wp + 1) % size;
            return y * amp * 2.0f;
        }
        ph += freq / sr; if (ph >= 1) ph -= 1;
        env *= held ? 1.0f : std::exp(-1.0f / (0.04f * (float) sr));
        fenv *= std::exp(-1.0f / (0.12f * (float) sr));
        if (m == 5) return (float) std::sin(MathConstants<double>::twoPi * ph) * amp * env;
        const float saw = (float) (2 * ph - 1);
        const float fc = 120 + tone * 600 + fenv * 2500 * amp;
        lp += (1 - std::exp(-MathConstants<float>::twoPi * fc / (float) sr)) * (saw - lp);
        return lp * amp * env;
    }
    void analyse() { // YIN monofonico: audio -> nota
        float e = 0; for (int i = W - 256; i < W; ++i) e += win[i] * win[i];
        const float rms = std::sqrt(e / 256);
        if (rms < 0.01f) { held = false; note = cand = -1; lastRms = rms; return; }
        float sum = 0, d[MAXLAG + 1] = { 1 };
        for (int t = 1; t <= MAXLAG; ++t) {
            float s = 0; for (int i = 0; i < W - MAXLAG; ++i) { const float x = win[i] - win[i + t]; s += x * x; }
            sum += s; d[t] = sum > 0 ? s * t / sum : 1;
        }
        const double fs = sr / D;
        for (int t = (int) (fs / 400); t < MAXLAG; ++t) {
            if (d[t] >= 0.15f) continue;
            while (t + 1 < MAXLAG && d[t + 1] < d[t]) ++t;
            const int n = roundToInt(69 + 12 * std::log2(fs / t / 440.0));
            const bool onset = rms > lastRms * 1.8f;
            if (n == cand && (n != note || onset)) { note = n; noteOn(n, jlimit(0.1f, 1.0f, rms * 4)); }
            cand = n; break;
        }
        lastRms = rms;
    }
public:
    Bass() : AudioProcessor(buses()), apvts(*this, nullptr, "BASS", layout()) {}
    void prepareToPlay(double rate, int) override {
        sr = rate; D = jmax(1, roundToInt(sr / 11025.0));
        line.assign((size_t) (sr / 12), 0.0f); wp = dp = 0;
        for (auto& v : dry) v.assign((size_t) (W * D), 0.0f);
        setLatencySamples(BASS_FX ? W * D : 0);
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainOutputChannelSet() == AudioChannelSet::stereo()
            && (!BASS_FX || l.getMainInputChannelSet() == AudioChannelSet::stereo());
    }
    void processBlock(AudioBuffer<float>& buf, MidiBuffer& midi) override {
        ScopedNoDenormals nd;
        if (!BASS_FX) buf.clear();
        auto it = midi.begin();
        const float drive = 1 + val("drive") * 5, vol = Decibels::decibelsToGain(val("vol"));
        const float mix = BASS_FX ? val("mix") : 1.0f;
        const float aa = 1 - std::exp(-MathConstants<float>::twoPi * 1000 / (float) sr);
        const int ch = buf.getNumChannels();
        for (int n = 0; n < buf.getNumSamples(); ++n) {
            for (; it != midi.end() && (*it).samplePosition <= n; ++it) {
                const auto m = (*it).getMessage();
                if (m.isNoteOn()) { note = m.getNoteNumber(); noteOn(note, m.getFloatVelocity()); }
                else if (m.isNoteOff() && m.getNoteNumber() == note) held = false;
            }
            float orig[2] = { 0, 0 };
            if (BASS_FX) {
                float mono = 0;
                for (int c = 0; c < 2; ++c) {
                    const float x = buf.getSample(jmin(c, ch - 1), n);
                    orig[c] = dry[c][dp]; dry[c][dp] = x; mono += 0.5f * x;
                }
                dp = (dp + 1) % (int) dry[0].size();
                a1 += aa * (mono - a1); a2 += aa * (a1 - a2);
                if (++dc >= D) {
                    dc = 0; std::memmove(win, win + 1, sizeof(float) * (W - 1)); win[W - 1] = a2;
                    if (++hop >= 128) { hop = 0; analyse(); }
                }
            }
            const float y = std::tanh(voice() * drive) / std::sqrt(drive) * vol;
            for (int c = 0; c < ch; ++c) buf.setSample(c, n, y * mix + orig[jmin(c, 1)] * (1 - mix));
        }
    }
    const String getName() const override { return BASS_FX ? "Dance Bass FX" : "Dance Bass"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override { return new GenericAudioProcessorEditor(*this); }
    void getStateInformation(MemoryBlock& m) override { if (auto x = apvts.copyState().createXml()) copyXmlToBinary(*x, m); }
    void setStateInformation(const void* d, int n) override {
        if (auto x = getXmlFromBinary(d, n)) apvts.replaceState(ValueTree::fromXml(*x));
    }
};
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Bass(); }
