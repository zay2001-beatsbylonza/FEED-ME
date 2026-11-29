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
    std::string seen;
    bool wrapOk = true;
    for (int v = 0; v < 8; ++v)
    {
        fm.set(kSample, (float)v);
        const std::string pos = text(kSamplePos);
        if (pos != std::to_string(v % 4 + 1) + " / 4") wrapOk = false;
        seen += pos.substr(0, 1);
    }
    std::printf("INFO  picker values 0..7 show: %s\n", seen.c_str());
    CHECK(wrapOk, "Sample picker steps through every file and wraps: 1 2 3 4 1 2 3 4");
    fm.set(kSample, 999);
    CHECK(text(kSamplePos) == "4 / 4", "the top of the range still lands on a real file");

    for (int v = 0; v < 4; ++v)
    {
        fm.set(kSample, (float)v);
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
    fm.set(kOneShot, 7);
    CHECK(text(kOneShotPos) == "3 / 5", "one-shot picker wraps too");
    fm.set(kOneShot, 0); fm.set(kLoadO1, 1); run(2); wait(400); run(2);
    CHECK(fm.getInt(kO1Wave) == 5 && text(kStatus) == "Osc 1: piano C3", "MP3 one-shot loads into Osc 1");
    fm.set(kO2Lvl, 0); fm.set(kO3Lvl, 0);
    CHECK(run(20, { mpc::MidiEvent::noteOn(0, 60, 100) }) > 0.05f, "and plays from the keys");

    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
