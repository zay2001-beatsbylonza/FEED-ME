// Formats and pickers: WAV (24-bit, 96 kHz), AIFF, MP3 and FLAC load; M4A is not listed;
// the pickers wrap round the list (a 4-file list reaches every file, 2026-11-29 hardware report).
// Build: g++ -std=c++17 -g -fsanitize=address,undefined -I../../framework -Isrc tests/format_test.cpp -lpthread
#include "../src/FeedMe.cpp"
#include <cstdio>
#include <thread>

static int fails = 0;
#define CHECK(c, msg) do { if (c) std::printf("PASS  %s\n", msg); else { std::printf("FAIL  %s\n", msg); ++fails; } } while (0)

int main()
{
    setenv("FEEDME_USER_DRIVE", "/tmp/mpcuser_fmt", 1);
    std::remove("/tmp/mpcuser_fmt/Feed Me/Pad Notes.txt");
    FeedMe fm;
    fm.prepare(44100, 256); fm.reset();
    std::vector<float> L(256), R(256); float* outs[2] { L.data(), R.data() };
    auto run = [&](int blocks, std::vector<mpc::MidiEvent> midi = {}) {
        float pk = 0;
        for (int b = 0; b < blocks; ++b)
        {
            mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 256; c.sampleRate = 44100;
            if (b == 0 && !midi.empty()) { c.midi = midi.data(); c.numMidiEvents = (int)midi.size(); }
            fm.process(c);
            for (int i = 0; i < 256; ++i) { if (!std::isfinite(L[i])) return -1.f; pk = std::max(pk, std::fabs(L[i])); }
        }
        return pk;
    };
    auto text = [&](int i) { std::string s; fm.formatValue(i, fm.get(i), s); return s; };
    auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    run(4); wait(300);

    std::printf("INFO  sample list: %s\n", text(kSamplePos).c_str());
    CHECK(text(kSamplePos) == "1 / 4", "lists MP3, FLAC, AIFF and 24-bit WAV; skips the M4A");
    // turn the knob like the MPC: about 10 steps per click, the worker puts it back in the middle between moves
    auto turn = [&](int dir) { fm.set(kSample, fm.get(kSample) + 10.0f * dir); };
    std::string seen;
    for (int k = 0; k < 8; ++k) { turn(+1); seen += text(kSamplePos).substr(0, 1); }
    std::printf("INFO  8 clicks forward show: %s\n", seen.c_str());
    CHECK(seen == "23412341", "Sample picker: each click forward is the next file, and it wraps");
    seen.clear();
    for (int k = 0; k < 6; ++k) { turn(-1); seen += text(kSamplePos).substr(0, 1); }
    std::printf("INFO  6 clicks back show: %s\n", seen.c_str());
    CHECK(seen == "432143", "Sample picker: each click back is the previous file, and it wraps");
    wait(250);
    CHECK(fm.getInt(kSample) == kPickCentre, "the knob is put back in the middle, so it never runs out");
    fm.set(kSample, 999);   // one huge move is still one file
    CHECK(text(kSamplePos) == "4 / 4", "a big jump moves one file, not many");
    wait(250);
    while (text(kSamplePos) != "1 / 4") turn(+1);

    for (int v = 0; v < 4; ++v)
    {
        if (v) turn(+1);
        const std::string name = text(kSample);
        fm.set(kFeed, 1); run(2); wait(500); run(2);
        const bool ok = text(kStatus).rfind("Yum.", 0) == 0;
        std::printf("%s  feeds %s\n", ok ? "PASS" : "FAIL", name.c_str());
        if (!ok) ++fails;
    }
    wait(200);
    CHECK(fm.getInt(kOrb) / kPhases == 4, "all four formats fed (circle at 4/5)");
    run(400);   // yums done
    fm.set(kLoopTrig, 1); fm.set(kPreview, 1);
    CHECK(run(60) > 0.05f, "the warped loop of the four formats plays");
    fm.set(kPreview, 0); fm.set(kLoopTrig, 0); run(40);

    // one-shot picker: One Shots folder first (an MP3), then the feedable files; also wraps
    std::printf("INFO  one-shot list: %s, first: %s\n", text(kOneShotPos).c_str(), text(kOneShot).c_str());
    CHECK(text(kOneShotPos) == "1 / 5" && text(kOneShot) == "piano C3", "one-shot picker: MP3 one-shot listed first, 5 files");
    for (int k = 0; k < 7; ++k) fm.set(kOneShot, fm.get(kOneShot) + 10.0f);
    CHECK(text(kOneShotPos) == "3 / 5", "one-shot picker: 7 clicks from 1 wraps round to 3 of 5");
    for (int k = 0; k < 2; ++k) fm.set(kOneShot, fm.get(kOneShot) - 10.0f);
    CHECK(text(kOneShotPos) == "1 / 5", "and back two clicks to 1");
    fm.set(kLoadO1, 1); run(2); wait(400); run(2);
    CHECK(fm.getInt(kO1Wave) == 5 && text(kStatus) == "Osc 1: piano C3", "MP3 one-shot loads into Osc 1");
    fm.set(kO2Lvl, 0); fm.set(kO3Lvl, 0);
    CHECK(run(20, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "and plays from the keys");

    // hardware pad hits light the PADS page in Synth mode too, and the last note shows
    fm.set(kNoteMap, 0); fm.set(kMpc, 0);
    run(2, { mpc::MidiEvent::noteOn(9, 26, 100) });   // MPC Pads map: note 26 = pad 3
    wait(250);
    std::printf("INFO  last note readout: %s\n", text(kLastNote).c_str());
    CHECK(text(kLastNote).rfind("Pad 3", 0) == 0, "last-note readout names the pad");
    run(2, { mpc::MidiEvent::noteOff(9, 26) });

    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
