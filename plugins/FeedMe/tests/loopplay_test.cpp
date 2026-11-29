// LOOP PLAY: a 45-second WAV plays whole, at its own speed, hands-free (no key, no sequencer), and loops;
// Warped plays the warped loop; off is silent. (2026-11-29: "I want to hear the whole sample" for resampling.)
// Build: g++ -std=c++17 -g -fsanitize=address,undefined -I../../framework -Isrc tests/loopplay_test.cpp -lpthread
#include "../src/FeedMe.cpp"
#include <cstdio>
#include <thread>

static int fails = 0;
#define CHECK(c, msg) do { if (c) std::printf("PASS  %s\n", msg); else { std::printf("FAIL  %s\n", msg); ++fails; } } while (0)

// a 45 s stereo WAV: a 2 s ramp-up marker at the start, then a steady tone (so we can tell where we are)
static void makeWav(const char* path, int seconds)
{
    const int sr = 44100, n = sr * seconds;
    FILE* f = std::fopen(path, "wb");
    auto put = [&](uint32_t v, int b) { for (int i = 0; i < b; ++i) std::fputc((int)((v >> (8 * i)) & 0xff), f); };
    std::fputs("RIFF", f); put(36 + (uint32_t)n * 4, 4); std::fputs("WAVEfmt ", f);
    put(16, 4); put(1, 2); put(2, 2); put(sr, 4); put(sr * 4, 4); put(4, 2); put(16, 2); std::fputs("data", f); put((uint32_t)n * 4, 4);
    for (int i = 0; i < n; ++i)
    {
        const float a = i < 2 * sr ? 0.1f : 0.5f;
        const int16_t v = (int16_t)(a * 32767.0f * std::sin(6.2831853f * 220.0f * (float)i / (float)sr));
        put((uint16_t)v, 2); put((uint16_t)v, 2);
    }
    std::fclose(f);
}

int main()
{
    std::system("rm -rf /tmp/mpcuser_loop && mkdir -p '/tmp/mpcuser_loop/Feed Me'");
    makeWav("/tmp/mpcuser_loop/Feed Me/old school break.wav", 45);
    setenv("FEEDME_USER_DRIVE", "/tmp/mpcuser_loop", 1);
    FeedMe fm; fm.prepare(44100, 512); fm.reset();
    std::vector<float> L(512), R(512); float* outs[2] { L.data(), R.data() };
    auto run = [&](int blocks) { float pk = 0;
        for (int b = 0; b < blocks; ++b) { mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 512; c.sampleRate = 44100;
            fm.process(c); for (int i = 0; i < 512; ++i) pk = std::max(pk, std::fabs(L[i])); } return pk; };
    auto text = [&](int i) { std::string s; fm.formatValue(i, fm.get(i), s); return s; };
    auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    run(4); wait(300);

    fm.set(kLoopPlay, 1); run(2); wait(300); run(2);
    CHECK(!fm.getBool(kLoopPlay) && text(kStatus) == "Feed me first, then LOOP PLAY.", "LOOP PLAY with nothing fed: asks for a sample and switches off");

    fm.set(kFeed, 1); run(2); wait(1200); run(400);   // fed; let the yum finish
    CHECK(run(40) < 0.001f, "fed, nothing pressed: silent");
    fm.set(kLoopPlay, 1); run(2); wait(1500); run(2);
    std::printf("INFO  status: %s\n", text(kStatus).c_str());
    CHECK(text(kStatus) == "Looping old school break (0:45)", "LOOP PLAY loads the whole 45 s file");
    run(4);
    const float intro = run(80);                       // first ~0.9 s: the quiet 2 s intro
    const int toMiddle = (int)(20.0 * 44100 / 512);    // jump to ~20 s in: past the 30 s feed cap? no, but past 10 s
    run(toMiddle);
    const float middle = run(40);
    std::printf("INFO  intro peak %.3f, at ~21 s %.3f\n", intro, middle);
    CHECK(intro > 0.03f && intro < 0.12f, "it starts at the top of the sample (the quiet intro)");
    CHECK(middle > 0.25f, "it keeps playing the whole sample, well past 10 seconds, with no key held");
    run((int)(24.5 * 44100 / 512));                    // to ~45.9 s: wrapped round to the intro again
    const float wrapped = run(40);
    std::printf("INFO  after 45 s: %.3f\n", wrapped);
    CHECK(wrapped > 0.03f && wrapped < 0.12f, "at the end it loops back to the top");

    fm.set(kLoopSrc, 1); run(2); wait(300); run(2);
    CHECK(run(100) > 0.05f && text(kStatus) == "Looping the warped loop.", "Warped: loops the mangled version hands-free");
    fm.set(kLoopPlay, 0); run(20);
    CHECK(run(20) < 0.001f, "LOOP PLAY off: silent");
    fm.set(kLoopSrc, 0); fm.set(kLoopPlay, 1); run(2); wait(300);
    const float again = run(60);
    CHECK(again > 0.03f && again < 0.12f, "switching it on again starts from the top");
    fm.set(kEmpty, 1); run(2); wait(400); run(30);
    CHECK(!fm.getBool(kLoopPlay) && run(20) < 0.001f, "CLEAR ALL stops it");

    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
