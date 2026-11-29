// Drives FEED ME like a user on the MPC: feed, pads, mutate, empty, project reload.
// Build: g++ -std=c++17 -g -fsanitize=address,undefined -I../../framework -Isrc tests/feed_test.cpp -lpthread
#include "../src/FeedMe.cpp"
#include <cstdio>
#include <thread>

static int fails = 0;
#define CHECK(c, msg) do { if (c) std::printf("PASS  %s\n", msg); else { std::printf("FAIL  %s\n", msg); ++fails; } } while (0)

struct Rig
{
    FeedMe fm;
    std::vector<float> L = std::vector<float>(256), R = std::vector<float>(256);
    float* outs[2] { L.data(), R.data() };
    double ppq = 0; bool playing = false;
    Rig() { fm.prepare(44100, 256); fm.reset(); }
    float run(int blocks, std::vector<mpc::MidiEvent> midi = {})
    {
        float pk = 0;
        for (int b = 0; b < blocks; ++b)
        {
            mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 256; c.sampleRate = 44100;
            c.transport.valid = true; c.transport.tempoValid = true; c.transport.bpm = 100; c.transport.playing = playing;
            c.transport.ppqValid = true; c.transport.ppqPos = ppq;
            if (b == 0 && !midi.empty()) { c.midi = midi.data(); c.numMidiEvents = (int)midi.size(); }
            std::fill(L.begin(), L.end(), 0.f); std::fill(R.begin(), R.end(), 0.f);
            fm.process(c);
            if (playing) ppq += 256 * 100.0 / 60.0 / 44100.0;
            for (int i = 0; i < 256; ++i) { if (!std::isfinite(L[i]) || !std::isfinite(R[i])) return -1; pk = std::max(pk, std::fabs(L[i])); }
        }
        return pk;
    }
    void parameterTap(int i) { fm.parameterChanged(i, 1.0f); }
    // wait (running audio) until the status says `want`, up to 5 s: the worker's speed varies (sanitizers, load)
    void waitFor(const std::string& want) { for (int i = 0; i < 100 && text(kStatus) != want; ++i) { run(1); wait(50); } }
    void wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
    std::string text(int i) { std::string s; fm.formatValue(i, fm.get(i), s); return s; }
};

int main()
{
    setenv("FEEDME_USER_DRIVE", "/tmp/mpcuser", 1);
    std::remove("/tmp/mpcuser/Feed Me/Pad Notes.txt");   // start as an MPC that never LEARNed
    std::vector<uint8_t> saved;
    {
        Rig r;
        r.run(10); r.wait(300);
        std::printf("INFO  sample picker shows: %s (%s)\n", r.text(kSample).c_str(), r.text(kSamplePos).c_str());
        CHECK(r.text(kSamplePos) == "1 / 2", "picker lists the 2 WAVs in Feed Me");

        r.fm.set(kFeed, 1); r.run(4); r.wait(400); r.run(4);
        CHECK(r.text(kStatus) == "Yum. Feed me more.", "FEED ME feeds the picked sample and says yum");
        CHECK(r.fm.getNormalised(kFeed) == 0.f, "FEED ME button pops back up");
        float yumPk = r.run(40);
        CHECK(yumPk > 0.05f, "yum voice is audible");
        r.wait(300);
        CHECK(r.fm.getInt(kOrb) / kPhases == 1, "feed circle grew to size 1");

        r.fm.set(kSample, r.fm.get(kSample) + 10.0f); r.fm.set(kFeed, 1); r.run(2); r.wait(400); r.run(2);
        r.fm.set(kFeed, 1); r.run(2); r.wait(400); r.run(2);   // same file twice is allowed
        r.wait(200);
        CHECK(r.fm.getInt(kOrb) / kPhases == 3, "three feeds -> size 3");

        r.fm.set(kLoopTrig, 1);   // Auto: the old always-on behaviour
        r.playing = true; r.run(80);   // yum done, loop playing
        float loopPk = r.run(80);
        CHECK(loopPk > 0.05f && loopPk <= 1.0f, "warped loop plays in sync with the transport");
        r.playing = false; r.run(20);

        // Key trigger (default): sequencer running, nothing held -> silent; hold a key -> loop comes in
        r.fm.set(kLoopTrig, 0);
        float l1 = r.fm.get(kO1Lvl), l2 = r.fm.get(kO2Lvl), l3 = r.fm.get(kO3Lvl);
        r.fm.set(kO1Lvl, 0); r.fm.set(kO2Lvl, 0); r.fm.set(kO3Lvl, 0);   // hear only the loop
        r.playing = true; r.run(40);
        CHECK(r.run(40) < 0.001f, "Key trigger: silent while recording/playing with nothing held");
        CHECK(r.run(40, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "Key trigger: holding a key brings the loop in");
        r.run(4, { mpc::MidiEvent::noteOff(0, 60) });
        { float a = r.run(5), b = r.run(20); std::printf("INFO  after release: first 5 blocks %.4f, next 20 %.4f, held voices %d\n", a, b, r.fm.getInt(kStatus) * 0); CHECK(b < 0.001f, "Key trigger: letting go stops it"); }
        r.playing = false;
        CHECK(r.run(30, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "Key trigger, sequencer stopped: the key starts the loop");
        r.run(4, { mpc::MidiEvent::noteOff(0, 60) }); r.run(20);
        r.fm.set(kLoopTrig, 2); r.playing = true;
        CHECK(r.run(40, { mpc::MidiEvent::noteOn(0, 60, 100) }) < 0.001f, "Loop Trigger Off: no loop even with a key held");
        r.run(4, { mpc::MidiEvent::noteOff(0, 60) }); r.playing = false; r.run(20);
        r.fm.set(kLoopTrig, 0);
        r.fm.set(kO1Lvl, l1); r.fm.set(kO2Lvl, l2); r.fm.set(kO3Lvl, l3);

        // synth: 8 notes into 7 voices, all oscillators on Warp
        for (int k : { kO1Wave, kO2Wave, kO3Wave }) r.fm.set(k, 4);
        std::vector<mpc::MidiEvent> notes; for (int n = 0; n < 8; ++n) notes.push_back(mpc::MidiEvent::noteOn(0, 48 + n * 3, 100, n * 8));
        float synPk = r.run(40, notes);
        CHECK(synPk > 0.01f && synPk < 1.01f, "warp oscillators play the fed sound from the keys");
        std::vector<mpc::MidiEvent> offs; for (int n = 0; n < 8; ++n) offs.push_back(mpc::MidiEvent::noteOff(0, 48 + n * 3));
        r.run(400, offs);
        CHECK(r.run(20) < 0.001f, "voices release to silence");

        // MPC Mode: pad 1 (chromatic note 36) plays feed 1, pad 16 (note 51) a warped slice
        r.fm.set(kMpc, 1);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 24, 127) }) > 0.05f, "MPC Mode: pad 1 (note 24, MPC Pads map) plays fed sample 1");
        r.run(400);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 39, 127) }) > 0.05f, "MPC Mode: pad 16 (note 39) plays a warped slice");
        r.run(100);
        // empty feed pad 4 feeds the picked sample
        r.run(2, { mpc::MidiEvent::noteOn(9, 27, 127) }); r.wait(500); r.run(2); r.wait(200);
        CHECK(r.fm.getInt(kOrb) / kPhases == 4, "MPC Mode: tapping empty pad 4 feeds it");
        r.fm.set(kNoteMap, 3);   // Classic: pad 1 = note 37
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 37, 127) }) > 0.05f, "Classic note map: note 37 hits pad 1");
        r.fm.set(kNoteMap, 0); r.fm.set(kMpc, 0); r.run(400);

        // knob turns re-chop the loop live while it plays; mutate; tempo change
        r.playing = true;
        for (int i = 0; i < 6; ++i) { r.fm.set(kChop, i % 4); r.fm.set(kCrush, i / 6.0f); r.run(30); r.wait(100); }
        r.fm.set(kMutate, 1); r.run(10); r.wait(300); r.run(10);
        CHECK(r.text(kStatus) == "Mutated.", "MUTATE re-chops");
        CHECK(r.run(60) >= 0.f, "audio stays clean through live re-chops");

        // Sample Mangle mode: MANGLE -> 16 variations on the pads (one-shots through the oscillators), keys play the last one
        r.playing = false; r.fm.set(kMpc, 0); r.run(200);
        r.fm.set(kMangle, 1); r.run(4); r.waitFor("Mangled! 16 variations on the pads."); r.run(4);
        CHECK(r.fm.getInt(kMode) == 1 && r.text(kStatus) == "Mangled! 16 variations on the pads.", "MANGLE switches to Mangle mode");
        CHECK(r.fm.getInt(kO1Wave) == 4 || r.fm.getInt(kO2Wave) == 4 || r.fm.getInt(kO3Wave) == 4, "an oscillator plays the variations");
        r.run(20);
        CHECK(r.run(4) < 0.001f, "Mangle mode: silent until a pad is hit");
        auto grab = [&](int note) {   // the first ~0.35 s of what a pad plays
            std::vector<float> w; r.run(1, { mpc::MidiEvent::noteOn(9, note, 127) });
            for (int b = 0; b < 60; ++b) { r.run(1); w.insert(w.end(), r.L.begin(), r.L.end()); }
            r.run(700); return w; };
        auto diff = [](const std::vector<float>& a, const std::vector<float>& b) {   // 0 = identical, ~1.4 = unrelated
            double d = 0, e = 0; for (size_t i = 0; i < a.size(); ++i) { d += (a[i] - b[i]) * (a[i] - b[i]); e += a[i] * a[i]; }
            return e > 0 ? std::sqrt(d / e) : 0.0; };
        const auto p1 = grab(24), p2 = grab(25), p5 = grab(28), p1b = grab(24);
        const double d12 = diff(p1, p2), d15 = diff(p1, p5), d11 = diff(p1, p1b);
        std::printf("INFO  waveform difference: pad1 vs pad2 %.2f, pad1 vs pad5 %.2f, pad1 vs pad1 again %.2f\n", d12, d15, d11);
        CHECK(d11 < 0.05, "Mangle: the same pad plays the same variation every time");
        CHECK(d12 > 0.3 && d15 > 0.3, "Mangle: each pad is a different variation");
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(9, 24, 127) }) > 0.02f, "Mangle: pad 1 plays variation 1");
        r.run(200);
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(9, 39, 127) }) > 0.02f, "Mangle: pad 16 plays variation 16");
        r.run(30); r.run(4, { mpc::MidiEvent::noteOff(9, 39) });
        { float tail = 0; for (int b = 0; b < 700; ++b) tail = r.run(1); CHECK(tail < 0.001f, "Mangle: a pad is a one-shot that ends by itself"); }
        r.run(200);
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(0, 72, 110) }) > 0.02f, "Mangle: a key outside the pads plays the last variation melodically");
        r.run(4, { mpc::MidiEvent::noteOff(0, 72) });
        r.run(200);
        r.fm.set(kPad1 + 7, 1); r.parameterTap(kPad1 + 7);
        float tapPk = r.run(6);
        CHECK(tapPk > 0.02f, "Mangle: tapping pad 8 on the screen plays variation 8");
        r.wait(400); r.run(2);
        CHECK(!r.fm.getBool(kPad1 + 7), "pad light turns back off");
        r.fm.set(kSaveChops, 1); r.run(2); r.wait(700);
        int chops = 0;
        if (DIR* d = opendir("/tmp/mpcuser/Feed Me/Mangled"))
        {
            while (dirent* e = readdir(d))
                if (e->d_name[0] != '.')
                    if (DIR* d2 = opendir((std::string("/tmp/mpcuser/Feed Me/Mangled/") + e->d_name).c_str()))
                    { while (dirent* f = readdir(d2)) chops += std::strstr(f->d_name, " pad ") ? 1 : 0; closedir(d2); }
            closedir(d);
        }
        CHECK(chops == 16 && r.text(kStatus) == "Saved 16 pads: Feed Me/Mangled", "SAVE CHOPS writes the 16 variations as WAVs");

        // LEARN: hit pads 1..16 once (here an MPC that sends 60..75), then they map
        r.fm.set(kLearn, 1); r.run(2); r.wait(200);
        std::printf("INFO  learn prompt: %s\n", r.text(kLastNote).c_str());
        CHECK(r.text(kLastNote) == "LEARN: hit pad 1 of 16", "LEARN asks for pad 1");
        for (int i = 0; i < 16; ++i) r.run(1, { mpc::MidiEvent::noteOn(9, 60 + i, 100) });
        r.wait(250); r.run(2);
        CHECK(r.fm.getInt(kNoteMap) == 0 && r.text(kStatus) == "Pads learned! Saved on this MPC.", "after 16 pads they're learned and saved; Note Map stays AUTO");
        { FILE* f = std::fopen("/tmp/mpcuser/Feed Me/Pad Notes.txt", "r"); char line[128] = {}; if (f) { std::fgets(line, sizeof line, f); std::fclose(f); }
          std::printf("INFO  Pad Notes.txt: %s", line); CHECK(std::strncmp(line, "60 61 62", 8) == 0, "Pad Notes.txt holds the learned notes"); }
        r.fm.setProgram(1); r.run(2);   // load another preset: the pads must not change
        CHECK(r.fm.getInt(kNoteMap) == 0, "a preset keeps Note Map on AUTO");
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(9, 60, 127) }) > 0.02f, "a learned pad plays its variation");
        r.run(400); r.wait(200);
        std::printf("INFO  last note: %s\n", r.text(kLastNote).c_str());
        CHECK(r.text(kLastNote).rfind("Pad 1 ", 0) == 0, "readout names the learned pad");
        r.fm.set(kNoteMap, 1);   // MPC Pads (24..) for the rest of this run
        r.fm.set(kMode, 0); r.run(200);

        // One-Shot keygroup: load a WAV into Osc 2 and play it from the keys
        // the one-shot picker starts on the first file
        std::printf("INFO  one-shot picker: %s (%s), root %s\n", r.text(kOneShot).c_str(), r.text(kOneShotPos).c_str(), r.text(kOsRoot).c_str());
        CHECK(r.text(kOneShot) == "keys C3" && r.text(kOsRoot) == "C3", "one-shot picker lists Feed Me/One Shots first; root shows C3");
        r.fm.set(kLoadO2, 1); r.run(2); r.wait(400); r.run(2);
        CHECK(r.fm.getInt(kO2Wave) == 5 && r.text(kStatus) == "Osc 2: keys C3", "Load Osc 2 loads it and switches Osc 2 to One-Shot");
        r.fm.set(kO1Lvl, 0); r.fm.set(kO2Lvl, 0.6f); r.fm.set(kO3Lvl, 0); r.fm.set(kLoopTrig, 2);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(0, 67, 100) }) > 0.05f, "one-shot plays from the keys (G3)");
        r.run(4, { mpc::MidiEvent::noteOff(0, 67) }); r.run(300);
        r.fm.set(kOsLoop, 1);
        r.run(2, { mpc::MidiEvent::noteOn(0, 60, 100) }); r.run(400);   // > 2 s held: past the end of the sample
        CHECK(r.run(10) > 0.005f, "Loop on: a held note keeps sounding past the sample's end");
        r.run(400, { mpc::MidiEvent::noteOff(0, 60) });
        r.fm.set(kOsLoop, 0); r.fm.set(kO1Lvl, 0.6f); r.fm.set(kO3Lvl, 0.5f); r.fm.set(kLoopTrig, 0);

        r.fm.saveExtraState(saved);
        r.fm.set(kFeed, 1); r.run(2); r.wait(400); r.run(2);
        CHECK(r.text(kStatus) == "Yum. ...I'm stuffed.", "fifth feed: stuffed");
        r.fm.set(kFeed, 1); r.run(2); r.wait(400); r.run(2);
        CHECK(r.text(kStatus) == "I'm full. Hit CLEAR ALL.", "sixth feed refused");

        // CLEAR ALL while the loop and a pad are playing, with lots changed
        r.fm.set(kMpc, 1); r.run(2, { mpc::MidiEvent::noteOn(9, 24, 127) });
        r.fm.set(kMode, 1); r.fm.set(kWarp, 0.1f); r.fm.set(kO2Wave, 5); r.fm.set(kNoteMap, 3); r.fm.set(kLoopTrig, 2);
        r.fm.set(kEmpty, 1); r.run(2); r.waitFor("All clear. Feed me."); r.run(2);
        CHECK(r.text(kStatus) == "All clear. Feed me.", "CLEAR ALL resets");
        CHECK(r.fm.getInt(kMode) == 0 && r.fm.getInt(kLoopTrig) == 0 && !r.fm.getBool(kMpc), "CLEAR ALL: Mode back to SYNTH, Loop Trigger KEY, MPC Mode off");
        CHECK(std::fabs(r.fm.get(kWarp) - 0.7f) < 1e-4f && r.fm.getInt(kO2Wave) == 1, "CLEAR ALL: knobs and oscillators back to their starting settings");
        CHECK(r.fm.getInt(kNoteMap) == 3, "CLEAR ALL keeps the pad setup (Note Map)");
        CHECK(!r.fm.getBool(kEmpty), "CLEAR ALL button pops back up");
        r.run(300);   // let the last yum finish (it advances with audio, not wall time)
        CHECK(r.run(20) < 0.001f, "silent after EMPTY");
        r.wait(200);
        CHECK(r.fm.getInt(kOrb) / kPhases == 0, "circle shrinks back to size 0");
    }
    {
        Rig r;   // project reload: the saved feeds come back, quietly
        r.fm.loadExtraState(saved.data(), saved.size());
        r.run(4); r.wait(800); r.run(4); r.wait(200);
        CHECK(r.fm.getInt(kOrb) / kPhases == 4, "project reload refeeds 4 samples");
        CHECK(r.run(40) < 0.001f, "no yum on project reload");
        r.fm.set(kNoteMap, 0); r.fm.set(kMpc, 1); r.run(2);   // a new session on this MPC: AUTO uses the learned pads
        r.run(2, { mpc::MidiEvent::noteOn(9, 61, 100) }); r.wait(250);
        std::printf("INFO  new session, note 61: %s\n", r.text(kLastNote).c_str());
        CHECK(r.text(kLastNote).rfind("Pad 2 ", 0) == 0, "a new session remembers the learned pads (from the MPC, not the project)");
        r.run(2, { mpc::MidiEvent::noteOff(9, 61) }); r.fm.set(kMpc, 0);
        r.fm.set(kO2Wave, 5); r.fm.set(kO1Lvl, 0); r.fm.set(kO3Lvl, 0);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "project reload brings the Osc 2 one-shot back");
    }
    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
