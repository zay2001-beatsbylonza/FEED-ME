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
    void wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
    std::string text(int i) { std::string s; fm.formatValue(i, fm.get(i), s); return s; }
};

int main()
{
    setenv("FEEDME_USER_DRIVE", "/tmp/mpcuser", 1);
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
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 36, 127) }) > 0.05f, "MPC Mode: pad 1 plays fed sample 1");
        r.run(400);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 51, 127) }) > 0.05f, "MPC Mode: pad 16 plays a warped slice");
        r.run(100);
        // empty feed pad 4 feeds the picked sample
        r.run(2, { mpc::MidiEvent::noteOn(9, 39, 127) }); r.wait(500); r.run(2); r.wait(200);
        CHECK(r.fm.getInt(kOrb) / kPhases == 4, "MPC Mode: tapping empty pad 4 feeds it");
        r.fm.set(kNoteMap, 1);   // Classic: pad 1 = note 37
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(9, 37, 127) }) > 0.05f, "Classic note map: note 37 hits pad 1");
        r.fm.set(kNoteMap, 0); r.fm.set(kMpc, 0); r.run(400);

        // knob turns re-chop the loop live while it plays; mutate; tempo change
        r.playing = true;
        for (int i = 0; i < 6; ++i) { r.fm.set(kChop, i % 4); r.fm.set(kCrush, i / 6.0f); r.run(30); r.wait(100); }
        r.fm.set(kMutate, 1); r.run(10); r.wait(300); r.run(10);
        CHECK(r.text(kStatus) == "Mutated.", "MUTATE re-chops");
        CHECK(r.run(60) >= 0.f, "audio stays clean through live re-chops");

        // Sample Mangle mode: MANGLE -> 16 chops on the pads, keys play the last chop melodically
        r.playing = false; r.fm.set(kMpc, 0); r.run(200);
        r.fm.set(kMangle, 1); r.run(4); r.wait(400); r.run(4);
        CHECK(r.fm.getInt(kMode) == 1 && r.text(kStatus) == "Mangled! 16 chops on the pads.", "MANGLE switches to Mangle mode");
        r.run(20);
        CHECK(r.run(4) < 0.001f, "Mangle mode: silent until a pad is hit");
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(9, 36, 127) }) > 0.02f, "Mangle: pad 1 plays chop 1");
        r.run(200);
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(9, 51, 127) }) > 0.02f, "Mangle: pad 16 plays chop 16");
        r.run(200);
        CHECK(r.run(6, { mpc::MidiEvent::noteOn(0, 72, 110) }) > 0.02f, "Mangle: a key above the pads plays the chop melodically");
        r.run(200);
        r.fm.set(kPad1 + 7, 1); r.parameterTap(kPad1 + 7);
        float tapPk = r.run(6);
        CHECK(tapPk > 0.02f, "Mangle: tapping pad 8 on the screen plays chop 8");
        r.wait(400); r.run(2);
        CHECK(!r.fm.getBool(kPad1 + 7), "pad light turns back off");
        r.fm.set(kSaveChops, 1); r.run(2); r.wait(700);
        int chops = 0;
        if (DIR* d = opendir("/tmp/mpcuser/Feed Me/Mangled"))
        {
            while (dirent* e = readdir(d))
                if (e->d_name[0] != '.')
                    if (DIR* d2 = opendir((std::string("/tmp/mpcuser/Feed Me/Mangled/") + e->d_name).c_str()))
                    { while (dirent* f = readdir(d2)) chops += std::strstr(f->d_name, " chop ") ? 1 : 0; closedir(d2); }
            closedir(d);
        }
        CHECK(chops == 16 && r.text(kStatus) == "Saved 16 chops: Feed Me/Mangled", "SAVE CHOPS writes 16 WAVs");
        r.fm.set(kMode, 0); r.run(200);

        // One-Shot keygroup: load a WAV into Osc 2 and play it from the keys
        // the one-shot picker starts on the first file
        std::printf("INFO  one-shot picker: %s (%s), root %s\n", r.text(kOneShot).c_str(), r.text(kOneShotPos).c_str(), r.text(kOsRoot).c_str());
        CHECK(r.text(kOneShot) == "keys C3" && r.text(kOsRoot) == "C3", "one-shot picker lists Feed Me/One Shots first; root shows C3");
        r.fm.set(kLoadO2, 1); r.run(2); r.wait(400); r.run(2);
        CHECK(r.fm.getInt(kO2Wave) == 5 && r.text(kStatus) == "Osc 2: keys C3", "Load Osc 2 loads it and switches Osc 2 to One-Shot");
        r.fm.set(kO1Lvl, 0); r.fm.set(kO3Lvl, 0); r.fm.set(kLoopTrig, 2);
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
        CHECK(r.text(kStatus) == "I'm full. Hit EMPTY.", "sixth feed refused");

        // EMPTY while the loop and a pad are playing
        r.fm.set(kMpc, 1); r.run(2, { mpc::MidiEvent::noteOn(9, 36, 127) });
        r.fm.set(kEmpty, 1); for (int i = 0; i < 10; ++i) { r.run(2); r.wait(40); }
        CHECK(r.text(kStatus) == "Feed me.", "EMPTY resets");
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
        r.fm.set(kO2Wave, 5); r.fm.set(kO1Lvl, 0); r.fm.set(kO3Lvl, 0);
        CHECK(r.run(20, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "project reload brings the Osc 2 one-shot back");
    }
    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
