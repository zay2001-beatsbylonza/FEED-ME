// CHOP: the whole fed sample (here 40 s, longer than the 30 s feed cut) is cut into 16 parts at its hits;
// pads play the parts, keys play the last part up and down, SAVE CHOPS writes them; a sample without hits
// gets 16 even parts. (2026-11-29: "play different parts back for recording".)
// Build: g++ -std=c++17 -g -fsanitize=address,undefined -I../../framework -Isrc tests/chop_test.cpp -lpthread
#define private public
#include "../src/FeedMe.cpp"
#undef private
#include <cstdio>
#include <thread>

static int fails = 0;
#define CHECK(c, msg) do { if (c) std::printf("PASS  %s\n", msg); else { std::printf("FAIL  %s\n", msg); ++fails; } } while (0)

static void writeTestWav(const char* path, const std::vector<float>& x)
{
    FILE* f = std::fopen(path, "wb");
    auto put = [&](uint32_t v, int b) { for (int i = 0; i < b; ++i) std::fputc((int)((v >> (8 * i)) & 0xff), f); };
    const uint32_t n = (uint32_t)x.size();
    std::fputs("RIFF", f); put(36 + n * 2, 4); std::fputs("WAVEfmt ", f);
    put(16, 4); put(1, 2); put(1, 2); put(44100, 4); put(88200, 4); put(2, 2); put(16, 2); std::fputs("data", f); put(n * 2, 4);
    for (float v : x) put((uint16_t)(int16_t)std::lround(std::max(-1.f, std::min(1.f, v)) * 32767.f), 2);
    std::fclose(f);
}

int main()
{
    const int sr = 44100;
    std::system("rm -rf /tmp/mpcuser_chop && mkdir -p '/tmp/mpcuser_chop/Feed Me'");
    // 40 s: a quiet bed + 16 decaying noise hits at uneven times (the first at 0.5 s)
    const double hits[16] = { 0.5, 2.1, 4.0, 5.3, 7.9, 9.2, 12.0, 14.6, 17.1, 19.8, 22.5, 25.0, 28.4, 31.0, 34.7, 37.3 };
    std::vector<float> x((size_t)sr * 40);
    uint32_t rs = 1;
    for (size_t i = 0; i < x.size(); ++i) { rs = rs * 1664525u + 1013904223u; x[i] = 0.01f * ((float)(rs >> 9) / 4194304.f - 1.f); }
    for (int h = 0; h < 16; ++h)
        for (int i = 0; i < sr; ++i)
        {
            rs = rs * 1664525u + 1013904223u;
            x[(size_t)(hits[h] * sr) + (size_t)i] += 0.8f * std::exp(-i / (0.08f * sr)) * ((float)(rs >> 9) / 4194304.f - 1.f);
        }
    writeTestWav("/tmp/mpcuser_chop/Feed Me/break 40s.wav", x);
    std::vector<float> smooth((size_t)sr * 8);
    for (size_t i = 0; i < smooth.size(); ++i) smooth[i] = 0.4f * std::sin(6.2831853f * 220.f * (float)i / sr);
    writeTestWav("/tmp/mpcuser_chop/Feed Me/pad smooth.wav", smooth);

    setenv("FEEDME_USER_DRIVE", "/tmp/mpcuser_chop", 1);
    FeedMe fm; fm.prepare(44100, 512); fm.reset();
    std::vector<float> L(512), R(512); float* outs[2] { L.data(), R.data() };
    auto run = [&](int blocks, std::vector<mpc::MidiEvent> midi = {}) { float pk = 0;
        for (int b = 0; b < blocks; ++b) { mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 512; c.sampleRate = 44100;
            if (b == 0 && !midi.empty()) { c.midi = midi.data(); c.numMidiEvents = (int)midi.size(); }
            fm.process(c); for (int i = 0; i < 512; ++i) pk = std::max(pk, std::fabs(L[i])); } return pk; };
    auto text = [&](int i) { std::string s; fm.formatValue(i, fm.get(i), s); return s; };
    auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    auto waitFor = [&](const std::string& w) { for (int i = 0; i < 100 && text(kStatus) != w; ++i) { run(1); wait(50); } };
    run(4); wait(300);
    while (text(kSample) != "break 40s") fm.set(kSample, fm.get(kSample) + 10.f);

    fm.set(kMode, 2); run(2); wait(300);
    CHECK(text(kStatus) == "Feed me, and CHOP cuts it into 16 parts.", "CHOP with nothing fed asks for a sample");
    fm.set(kFeed, 1); run(2); waitFor("Chopped break 40s into 16 parts.");
    CHECK(text(kStatus) == "Chopped break 40s into 16 parts.", "feeding in CHOP mode chops the sample");
    const OrigSet* os = fm.origPub_.load();
    CHECK(os && os->buf->n == sr * 40, "CHOP uses the whole 40 s (not the 30 s feed cut)");
    int onHit = 0;
    std::printf("INFO  cuts (s):");
    for (int i = 0; i < 16 && os; ++i) std::printf(" %.2f", os->start[i] / (double)sr);
    std::printf("\n");
    for (int i = 1; i < 16 && os; ++i)
        for (double h : hits) if (std::fabs(os->start[i] / (double)sr - h) < 0.03) { ++onHit; break; }
    std::printf("INFO  %d of 15 cuts on a hit (within 30 ms)\n", onHit);
    CHECK(onHit >= 14, "the cuts land on the hits");
    CHECK(os && os->start[0] == 0 && os->start[16] == os->buf->n, "the parts cover the whole sample");

    fm.set(kNoteMap, 1);   // MPC Pads: 24 = pad 1
    run(500);              // let the yum finish
    CHECK(run(20) < 0.002f, "silent until a pad is hit");
    const float p7 = run(30, { mpc::MidiEvent::noteOn(9, 30, 120) });   // pad 7: the hit at 9.2 s
    CHECK(p7 > 0.2f, "pad 7 plays its part (a hit)");
    run(200);
    // a part ends where the next starts: pad 1 (0 .. ~2.1 s) goes quiet before 2.2 s
    run(1, { mpc::MidiEvent::noteOn(9, 24, 120) });
    const float during = run(60);
    run(140);   // ~2.4 s after the hit
    const float after = run(20);
    std::printf("INFO  pad 1: during %.3f, after its end %.4f\n", during, after);
    CHECK(during > 0.2f && after < 0.002f, "pad 1 plays only its own part and stops");
    run(1, { mpc::MidiEvent::noteOn(9, 30, 1) }); run(300);              // pad 7 (starts on a hit) becomes the last part
    const float key = run(20, { mpc::MidiEvent::noteOn(0, 72, 100) });   // ... played an octave up from a key
    CHECK(key > 0.2f, "a key outside the pads plays the last part, pitched");
    run(4, { mpc::MidiEvent::noteOff(0, 72) });
    CHECK(run(10) < 0.002f, "letting go of the key stops it");
    fm.set(kPad1 + 4, 1); fm.parameterChanged(kPad1 + 4, 1.0f);
    CHECK(run(20) > 0.2f, "tapping pad 5 on the screen plays part 5");
    run(300);

    fm.set(kSaveChops, 1); run(2); waitFor("Saved 16 parts: Feed Me/Chopped");
    int files = 0; long total = 0;
    if (DIR* d = opendir("/tmp/mpcuser_chop/Feed Me/Chopped/break 40s"))
    {
        while (dirent* e = readdir(d))
            if (std::strstr(e->d_name, " part "))
            {
                ++files;
                ::dsp::WavData w;
                if (::dsp::loadWav(std::string("/tmp/mpcuser_chop/Feed Me/Chopped/break 40s/") + e->d_name, w)) total += (long)w.numFrames();
            }
        closedir(d);
    }
    std::printf("INFO  %d part files, %ld frames in total\n", files, total);
    CHECK(files == 16 && total == (long)sr * 40, "SAVE CHOPS writes 16 parts that add up to the whole sample");

    // a sample with no hits: 16 even parts
    fm.set(kEmpty, 1); run(2); waitFor("All clear. Feed me."); run(2);
    while (text(kSample) != "pad smooth") fm.set(kSample, fm.get(kSample) + 10.f);
    fm.set(kFeed, 1); run(2); wait(600); run(2);
    fm.set(kMode, 2); run(2); waitFor("Chopped pad smooth into 16 parts.");
    os = fm.origPub_.load();
    bool even = os != nullptr;
    for (int i = 0; i < 16 && os; ++i) even = even && std::abs((os->start[i + 1] - os->start[i]) - os->buf->n / 16) < 200;
    CHECK(even, "no hits: 16 even parts");

    std::printf("%s (%d failures)\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
