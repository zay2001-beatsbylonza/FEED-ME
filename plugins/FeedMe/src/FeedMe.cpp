// FeedMe.cpp - FEED ME for MPC standalone: a 7-voice, 3-oscillator warp synth.
//
// SPDX-License-Identifier: MIT    (c) BeatsbyLonza
//
// Signal flow:
//   fed samples (up to 5: WAV, AIFF, MP3, FLAC) --> warp engine (worker thread) --> warped loop, exactly 1/2/4 bars
//   warped loop  --> played at the MPC's song position (stays in sync)            --> Loop Vol --+
//   MIDI notes   --> 7 voices x 3 oscillators (saw/square/tri/sine/warp sample)
//                     --> SVF low-pass --> ADSR                                    -------------+--> Master
//   MPC Mode     --> pads 1-5 play the fed samples, pads 6-16 play warped slices   -------------+
//   Mangle mode  --> the warped sample cut into 16 chops on the pads; other keys play the last
//                    chop melodically; SAVE CHOPS writes them as WAVs for a drum program -------+
//   One-Shot     --> any oscillator can play a loaded WAV across the keys (a mini keygroup, Root knob)
//   CHOP         --> the whole last-fed sample cut into 16 parts at its hits; pads play the parts, other keys
//                    play the last part up and down; SAVE CHOPS writes the parts
//   LOOP PLAY    --> hands-free (no key, no sequencer): the whole last-fed file (Original) or the warped
//                    loop (Warped), for resampling on the MPC's Sampler screen
//   Loop Trigger: Key = the loop only sounds while a key/pad is held; Auto = follows the sequencer; Off = never
//   each feed    --> the robot-elf "yum" (Content/yum.wav, pitched up, ring-modded) -----------+
//
// Feeding on the MPC: put WAV, AIFF, MP3 or FLAC files in "Feed Me" on the internal drive (MPC User), or send them
// with GPP Link (they land in "From Computer"). Pick one with the Sample knob and press FEED ME.
// In MPC Mode an empty feed pad (1-5) also feeds the picked sample.
//
// Threads: files, scanning, the warp render and the screen animation run on a worker thread.
// The audio thread only reads finished, immutable buffers that the worker publishes through
// atomics; old buffers are freed only after the audio thread has moved past them.
//
// Parameter order is FROZEN once released (saved projects store it). Append new ones at the end.

#include "mpc_plugin.h"
#include "mpc_resources.h"
#include "dsp/svf.h"
#include "dsp/adsr.h"
#include "dsp/wav.h"
#include "AudioFile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace feedme {

const int kBarsOf[3] = { 1, 2, 4 };
constexpr int kMaxFeeds = 5, kVoices = 7, kPads = 16, kSizes = 6, kPhases = 8;   // 48 frames x 300 px = 14400 px: under the MPC's 16384 px image limit
constexpr int kOrbFrames = kSizes * kPhases;
constexpr float kTwoPi = 6.28318530718f;
const int kClassicMap[kPads] = { 37, 36, 42, 82, 40, 38, 46, 44, 48, 47, 45, 43, 49, 55, 51, 53 };

enum P
{
    kStatus = 0,   // readout ("Yum. Feed me more."). Param 0 is nudged by the host: harmless counter.
    kSample,       // picker: index into the sample list
    kFeed,         // button: FEED ME
    kEmpty,        // button: EMPTY
    kMutate,       // button: MUTATE
    kOrb,          // feed circle animation frame (screen only)
    kMaster,
    kO1Wave, kO1Oct, kO1Det, kO1Lvl,
    kO2Wave, kO2Oct, kO2Det, kO2Lvl,
    kO3Wave, kO3Oct, kO3Det, kO3Lvl,
    kWarp, kChop, kRev, kStut, kPitch, kRing, kRingHz, kCrush, kDrive, kLoopVol,
    kCutoff, kReso, kAttack, kDecay, kSustain, kRelease,
    kBars, kPreview, kBpm, kMpc, kNoteMap,
    kSamplePos,    // readout: "3 / 12"
    // ---- v1.1 ----
    kMode,         // Synth / Mangle
    kMangle,       // button: MANGLE (chop the sample across the 16 pads)
    kSaveChops,    // button: SAVE CHOPS (write the 16 chops as WAVs)
    kLoopTrig,     // Key (loop only while a key/pad is held) / Auto (old: follows the sequencer) / Off
    kPad1,         // Pad 1..16 on the PADS page: light on hits, tap to play
    kOneShot = kPad1 + 16,   // picker: one-shot instrument WAV
    kLoadO1, kLoadO2, kLoadO3,   // buttons: load the picked one-shot into Osc 1 / 2 / 3
    kOsLoop,       // One-shots loop while a key is held (for pads/strings)
    kOsRoot,       // the note the one-shot was recorded at (plays at original pitch)
    kOneShotPos,   // readout: "3 / 40"
    kLastNote,     // readout on the PADS page: the last pad / note received
    kLearn,        // button: LEARN the MPC's pad notes (hit pads 1-16 once)
    kLoopPlay,     // latch: play hands-free (for resampling on the MPC's Sampler screen)
    kLoopSrc,      // what LOOP PLAY plays: Original (the whole last-fed file, up to 4 min) / Warped (the loop)
    kNumParams
};

struct Buf { std::vector<float> l, r; int n = 0; };
struct FeedSet { const Buf* b[kMaxFeeds] {}; int count = 0; };
struct VarSet { const Buf* v[kPads] {}; };   // Mangle: one variation per pad
// The whole last-fed file (LOOP PLAY Original, CHOP) and where CHOP cuts it: part i = start[i] .. start[i+1].
struct OrigSet { const Buf* buf = nullptr; int start[kPads + 1] {}; };

// CHOP: cut a sample into 16 parts at its hits (energy jumps), like the MPC's own Chop; if it has fewer clear
// hits, the longest parts are split in half. Each cut is moved to the nearest zero crossing so it doesn't click.
inline void findChops(const Buf& b, int start[kPads + 1])
{
    const int n = b.n, hop = 512, frames = std::max(1, n / hop);
    std::vector<float> le((size_t)frames), flux((size_t)frames, 0.f);
    for (int f = 0; f < frames; ++f)
    {
        double e = 0;
        for (int i = f * hop; i < std::min(n, (f + 1) * hop); ++i) e += (double)b.l[(size_t)i] * b.l[(size_t)i] + (double)b.r[(size_t)i] * b.r[(size_t)i];
        le[(size_t)f] = (float)std::log10(e / hop + 1e-9);
    }
    for (int f = 3; f < frames; ++f)
        flux[(size_t)f] = std::max(0.f, le[(size_t)f] - (le[(size_t)f - 1] + le[(size_t)f - 2] + le[(size_t)f - 3]) / 3.f);
    const int gap = std::max(4, frames / 40);   // parts at least 1/40 of the sample long
    std::vector<int> order((size_t)frames);
    for (int f = 0; f < frames; ++f) order[(size_t)f] = f;
    std::sort(order.begin(), order.end(), [&](int a, int c) { return flux[(size_t)a] > flux[(size_t)c]; });
    std::vector<int> cuts;
    for (int f : order)
    {
        if ((int)cuts.size() >= kPads - 1 || flux[(size_t)f] < 0.3f) break;   // 0.3 = energy x2 over the last ~35 ms
        if (f < gap || f > frames - gap) continue;
        bool near = false;
        for (int c : cuts) if (std::abs(c - f) < gap) { near = true; break; }
        if (!near) cuts.push_back(f);
    }
    std::vector<int> st { 0 };
    for (int c : cuts) st.push_back(c * hop);
    st.push_back(n);
    std::sort(st.begin(), st.end());
    while ((int)st.size() < kPads + 1)   // not enough hits: split the longest part
    {
        size_t k = 0;
        for (size_t i = 1; i + 1 < st.size(); ++i) if (st[i + 1] - st[i] > st[k + 1] - st[k]) k = i;
        st.insert(st.begin() + (long)k + 1, (st[k] + st[k + 1]) / 2);
    }
    for (int i = 0; i <= kPads; ++i) start[i] = st[(size_t)i];
    for (int i = 1; i < kPads; ++i)   // nearest zero crossing within ~3 ms
    {
        int best = start[i];
        for (int d = 0; d < 128; ++d)
        {
            const int a = start[i] - d, c = start[i] + d;
            if (a > start[i - 1] && a > 0 && (b.l[(size_t)a - 1] <= 0.f) != (b.l[(size_t)a] <= 0.f)) { best = a; break; }
            if (c < start[i + 1] && c < n && c > 0 && (b.l[(size_t)c - 1] <= 0.f) != (b.l[(size_t)c] <= 0.f)) { best = c; break; }
        }
        start[i] = best;
    }
}

struct WarpParams
{
    float amount, rev, stut, pitch, ring, ringHz, crush, drive; int chop;
    float fixedRate;   // > 0: every piece plays at this speed (variations: octave up, down ...); 0 = random
    bool operator!=(const WarpParams& o) const
    {
        return std::memcmp(this, &o, sizeof *this) != 0;
    }
};

struct Rng   // small, deterministic: the same seed gives the same chop
{
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float f() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }
    int i(int n) { return n <= 1 ? 0 : (int)(next() % (uint32_t)n); }
};

// The warp engine: chop the fed samples on a 32nd-note grid, then reverse / stutter / re-pitch,
// ring-mod, crush and drive. Output is exactly `bars` bars at `bpm`, so it always loops on the grid.
Buf* renderWarp(const FeedSet& fs, const WarpParams& p, double bpm, int bars, double sr, uint32_t seed)
{
    if (fs.count == 0 || bpm < 20.0) return nullptr;
    Rng rnd(seed);
    const double unit = 60.0 / bpm / 8.0;
    const int units = bars * 32;
    const int len = (int)std::llround(units * unit * sr);
    Buf* out = new Buf;
    out->n = len; out->l.assign((size_t)len, 0.0f); out->r.assign((size_t)len, 0.0f);
    float* L = out->l.data(); float* R = out->r.data();

    const float amt = p.amount * (0.65f + 0.35f * (float)fs.count / (float)kMaxFeeds);
    auto e = [amt](float x) { return std::min(1.0f, x * (0.3f + amt)); };
    static const int kChopUnits[4] = { 1, 2, 4, 8 };
    const int base = kChopUnits[mpc::clamp(p.chop, 0, 3)];
    const float rates[] = { 1.f, 0.5f, 2.f, 0.75f, 1.5f, 0.25f, 3.f };
    const int rmax = std::max(1, (int)std::lround(1.0f + e(p.pitch) * 6.0f));

    int s = 0;
    while (s < units)
    {
        int span = base * (rnd.f() < 0.3f ? 2 : 1);
        span = std::min(span, units - s);
        const Buf& src = *fs.b[rnd.i(fs.count)];
        const float rate = p.fixedRate > 0.f ? p.fixedRate : rates[rnd.i(rmax)];
        const bool rev = rnd.f() < e(p.rev);
        const int seg = (int)std::llround(span * unit * sr);
        int piece = seg;
        if (rnd.f() < e(p.stut)) piece = std::max(64, seg / (rnd.f() < 0.5f ? 2 : 4));
        const int need = (int)std::ceil(piece * rate) + 1;
        const int start = rnd.i(std::max(1, src.n - need));
        const int o = (int)std::llround(s * unit * sr);
        const int fade = std::max(1, std::min(96, piece / 4));
        for (int i = 0; i < seg && o + i < len; ++i)
        {
            const int j = i % piece;
            const float pos = rev ? (float)(piece - 1 - j) * rate : (float)j * rate;
            const int idx = (start + (int)pos) % src.n;
            const float en = std::min(1.0f, std::min((float)j / (float)fade, (float)(piece - j) / (float)fade));
            L[o + i] += src.l[(size_t)idx] * en;
            R[o + i] += src.r[(size_t)idx] * en;
        }
        s += span;
    }

    const float rf = 20.f + p.ringHz * p.ringHz * 1200.f, rm = e(p.ring) * 0.8f, cr = e(p.crush);
    const float bits = std::pow(2.f, 16.f - std::round(12.f * cr));
    const int hold = 1 + (int)std::lround(10.f * cr * cr);
    const float dr = 1.f + p.drive * 6.f;
    const float dph = kTwoPi * rf / (float)sr;
    float ph = 0.f, pk = 0.f, hl = 0.f, hr = 0.f;
    for (int i = 0; i < len; ++i)
    {
        const float m = std::sin(ph); ph += dph; if (ph > kTwoPi) ph -= kTwoPi;
        if (i % hold == 0) { hl = L[i]; hr = R[i]; }
        float l = hl * (1 - rm) + hl * m * rm, r = hr * (1 - rm) + hr * m * rm;
        l = std::tanh(std::round(l * bits) / bits * dr);
        r = std::tanh(std::round(r * bits) / bits * dr);
        L[i] = l; R[i] = r;
        pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
    }
    if (pk > 0.f) { const float g = 0.9f / pk; for (int i = 0; i < len; ++i) { L[i] *= g; R[i] *= g; } }
    return out;
}

// Mangle: 16 flavours, one per pad. Each overrides some of the WARP knobs; the Amount knob and the
// rest of the knobs still shape all of them. -1 = keep the knob's setting.
struct Recipe { int chop; float rev, stut, pitch, ring, ringHz, crush, drive, rate; };
const Recipe kRecipes[kPads] = {
    //  chop  rev   stut  pitch ring  rHz   crush drive rate
    {   1,    0.f,  0.f,  0.f,  0.f,  -1,   0.f,  0.3f, 1.f   },   // 1  clean chop
    {   1,    1.f,  0.f,  0.f,  0.f,  -1,   0.f,  0.3f, 1.f   },   // 2  reversed
    {   1,    0.f,  0.2f, 0.f,  0.f,  -1,   0.1f, 0.3f, 2.f   },   // 3  octave up
    {   2,    0.f,  0.f,  0.f,  0.f,  -1,   0.1f, 0.4f, 0.5f  },   // 4  octave down
    {   0,    0.f,  1.f,  0.f,  0.f,  -1,   0.f,  0.3f, 1.f   },   // 5  stutter
    {   1,    0.f,  0.f,  0.f,  0.f,  -1,   1.f,  0.4f, 1.f   },   // 6  crushed
    {   1,    0.f,  0.f,  0.f,  1.f,  0.6f, 0.f,  0.3f, 1.f   },   // 7  ring metal
    {   1,    0.f,  0.f,  0.f,  0.f,  -1,   0.2f, 1.f,  1.f   },   // 8  driven
    {   3,    0.3f, 0.f,  0.f,  0.f,  -1,   0.f,  0.3f, 1.f   },   // 9  big chunks
    {   0,    0.f,  0.8f, 0.8f, 0.f,  -1,   0.2f, 0.3f, 0.f   },   // 10 glitch
    {   1,    1.f,  0.f,  0.f,  0.f,  -1,   0.1f, 0.3f, 0.75f },   // 11 reversed, down
    {   2,    0.f,  0.f,  0.f,  0.9f, 0.15f,0.f,  0.4f, 1.f   },   // 12 ring low
    {   1,    0.f,  0.4f, 1.f,  0.f,  -1,   0.f,  0.3f, 0.f   },   // 13 pitch chaos
    {   1,    1.f,  0.f,  0.f,  0.f,  -1,   0.8f, 0.4f, 1.f   },   // 14 reversed, crushed
    {   1,    0.f,  0.f,  0.f,  0.f,  -1,   0.f,  0.3f, 1.5f  },   // 15 a fifth up
    {   0,    0.6f, 0.7f, 1.f,  0.7f, -1,   0.7f, 0.8f, 0.f   },   // 16 everything
};

inline WarpParams applyRecipe(WarpParams p, const Recipe& r)
{
    p.chop = r.chop; p.rev = r.rev; p.stut = r.stut; p.pitch = r.pitch; p.ring = r.ring;
    if (r.ringHz >= 0.f) p.ringHz = r.ringHz;
    p.crush = r.crush; p.drive = r.drive; p.fixedRate = r.rate;
    return p;
}

inline float polyBlep(float t, float dt)
{
    if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
    return 0.0f;
}
inline float softClip(float x) { x = mpc::clamp(x, -3.0f, 3.0f); return x * (27.0f + x * x) / (27.0f + 9.0f * x * x); }

// A picker's value runs 0..999 whatever the number of files, and a knob turn moves it many steps at once.
// Wrap it round the list so every value lands on a real file: 1, 2, 3, 4, 1, 2 ... (clamping to the last
// file made a 4-file list show only "1 / 4" and "4 / 4" on the MPC, 2026-11-29, Live II and Key 37 Gen2).
inline int pickIndex(int value, size_t count) { if (!count) return 0; const int n = (int)count; return ((value % n) + n) % n; }

// The MPC moves a 0..999 knob about 10 steps per click, so an absolute picker skips files (2026-11-29,
// Live II and Key 37 Gen2: a 5-file list only reached 1 and 5). The pickers are endless encoders instead:
// any move up is one file forward, any move down one file back, and the worker puts the knob back in the
// middle (kPickCentre) so it never runs out of travel.
constexpr int kPickCentre = 500;

std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
std::string baseName(const std::string& p) { auto k = p.find_last_of('/'); return k == std::string::npos ? p : p.substr(k + 1); }
std::string stem(const std::string& p) { std::string b = baseName(p); auto k = b.find_last_of('.'); return k == std::string::npos ? b : b.substr(0, k); }

// Where the "Feed Me" folder lives. The desktop edition (FEEDME_DESKTOP, the AU/VST3 build) uses ~/Music.
#ifdef FEEDME_DESKTOP
  #define FM_PUT_AUDIO "Drop audio on me, or put it in Music/Feed Me"
  #define FM_PUT_AUDIO_SHORT "(drop audio here, or Music/Feed Me)"
  #define FM_LEARNED "Pads learned! Saved for next time."
  #define FM_PUT_OS "Browse a one-shot, or put audio in Feed Me/One Shots"
  #define FM_PUT_OS_SHORT "(browse, or Music/Feed Me/One Shots)"
#else
  #define FM_PUT_AUDIO "Put audio in MPC User/Feed Me"
  #define FM_PUT_AUDIO_SHORT "(put audio in MPC User/Feed Me)"
  #define FM_LEARNED "Pads learned! Saved on this MPC."
  #define FM_PUT_OS "Put audio in Feed Me/One Shots"
  #define FM_PUT_OS_SHORT "(put audio in Feed Me/One Shots)"
#endif

#ifdef FEEDME_DESKTOP
std::string feedmeYumPath();   // the desktop wrapper unpacks yum.wav and says where
#define FM_YUM_PATH feedmeYumPath()
#else
#define FM_YUM_PATH mpc::contentPath("yum.wav")
#endif

const char* userDrive()   // the MPC's internal drive ("MPC User"), as GPP Link finds it
{
    const char* env = std::getenv("FEEDME_USER_DRIVE");
    if (env && *env) return env;
#ifdef FEEDME_DESKTOP
    static std::string music;
    if (music.empty()) { const char* h = std::getenv("HOME"); music = std::string(h && *h ? h : "/tmp") + "/Music"; mkdir(music.c_str(), 0775); }
    return music.c_str();
#endif
    static const char* candidates[] = { "/nvme", "/storage", "/sdcard" };
    struct stat root, st;
    if (stat("/", &root) != 0) return nullptr;
    for (const char* c : candidates)
        if (stat(c, &st) == 0 && S_ISDIR(st.st_mode) && st.st_dev != root.st_dev && access(c, W_OK) == 0) return c;
    return nullptr;
}

} // namespace feedme

using namespace feedme;

class FeedMe : public mpc::Plugin
{
public:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo i;
        i.name = "FEED ME";
        i.vendor = "BeatsbyLonza";                 // must match plugin.json "manufacturer"
        i.uniqueId = MPC_FOURCC('F', 'd', 'M', 'z');   // must match plugin.json "uid"
        i.version = 1100;
        i.isInstrument = true;
        i.numInputs = 0;
        i.numOutputs = 2;
        return i;
    }

    FeedMe() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        auto ro = [this](Param p) { p.automatable = false; addParam(p); };
        ro(intParam("status", "Status", 0, 1000, 0));
        addParam(intParam("sample", "Sample", 0, 999, kPickCentre));
        addParam(boolParam("feed", "Feed Me", false));
        addParam(boolParam("empty", "Clear All", false));   // id stays "empty" (saved projects)
        addParam(boolParam("mutate", "Mutate", false));
        ro(intParam("orb", "Orb", 0, kOrbFrames - 1, 0));
        addParam(floatParam("master", "Master", 0.f, 1.f, 0.7f, "", 2));
        const std::vector<std::string> waves { "Saw", "Square", "Tri", "Sine", "Warp", "One-Shot" };
        const int defWave[3] = { 0, 1, 4 }, defOct[3] = { 0, -1, 0 }, defDet[3] = { -7, 7, 0 };
        const float defLvl[3] = { 0.6f, 0.4f, 0.5f };
        for (int k = 0; k < 3; ++k)
        {
            const std::string n = std::to_string(k + 1);
            ids_.push_back("o" + n + "wave"); names_.push_back("Osc" + n + " Wave");
            ids_.push_back("o" + n + "oct");  names_.push_back("Osc" + n + " Oct");
            ids_.push_back("o" + n + "det");  names_.push_back("Osc" + n + " Detune");
            ids_.push_back("o" + n + "lvl");  names_.push_back("Osc" + n + " Level");
        }
        for (int k = 0; k < 3; ++k)
        {
            const size_t b = (size_t)k * 4;
            addParam(choiceParam(ids_[b].c_str(), names_[b].c_str(), waves, defWave[k]));
            addParam(intParam(ids_[b + 1].c_str(), names_[b + 1].c_str(), -2, 2, defOct[k]));
            addParam(intParam(ids_[b + 2].c_str(), names_[b + 2].c_str(), -50, 50, defDet[k], "c"));
            addParam(floatParam(ids_[b + 3].c_str(), names_[b + 3].c_str(), 0.f, 1.f, defLvl[k]));
        }
        addParam(floatParam("warp", "Amount", 0.f, 1.f, 0.7f));
        addParam(choiceParam("chop", "Chop", { "1/32", "1/16", "1/8", "1/4" }, 1));
        addParam(floatParam("rev", "Reverse", 0.f, 1.f, 0.35f));
        addParam(floatParam("stut", "Stutter", 0.f, 1.f, 0.3f));
        addParam(floatParam("pitch", "Pitch", 0.f, 1.f, 0.5f));
        addParam(floatParam("ring", "Ring", 0.f, 1.f, 0.5f));
        addParam(floatParam("ringhz", "Ring Hz", 0.f, 1.f, 0.4f));
        addParam(floatParam("crush", "Crush", 0.f, 1.f, 0.4f));
        addParam(floatParam("drive", "Drive", 0.f, 1.f, 0.5f));
        addParam(floatParam("loopvol", "Loop Vol", 0.f, 1.f, 0.8f));
        addParam(logParam("cutoff", "Cutoff", 80.f, 12000.f, 6000.f, "Hz", 0));
        addParam(floatParam("reso", "Reso", 0.f, 1.f, 0.25f));
        addParam(logParam("att", "Attack", 1.f, 2000.f, 10.f, "ms", 0));
        addParam(logParam("dec", "Decay", 10.f, 2000.f, 300.f, "ms", 0));
        addParam(floatParam("sus", "Sustain", 0.f, 1.f, 0.7f));
        addParam(logParam("rel", "Release", 10.f, 4000.f, 400.f, "ms", 0));
        addParam(choiceParam("bars", "Bars", { "1 Bar", "2 Bars", "4 Bars" }, 1));
        addParam(boolParam("preview", "Preview", false));
        addParam(intParam("bpm", "Preview BPM", 50, 200, 90));
        addParam(boolParam("mpc", "MPC Mode", false));
        addParam(choiceParam("notemap", "Note Map", { "Auto", "MPC Pads", "C1 Up", "Classic" }, 0));
        ro(intParam("samplepos", "Sample Pos", 0, 1000, 0));
        addParam(choiceParam("mode", "Mode", { "Synth", "Mangle", "Chop" }, 0));
        addParam(boolParam("mangle", "Mangle", false));
        addParam(boolParam("savechops", "Save Chops", false));
        addParam(choiceParam("looptrig", "Loop Trigger", { "Key", "Auto", "Off" }, 0));
        for (int i = 1; i <= kPads; ++i) { padIds_.push_back("pad" + std::to_string(i)); padNames_.push_back("Pad " + std::to_string(i)); }
        for (int i = 0; i < kPads; ++i) ro(boolParam(padIds_[(size_t)i].c_str(), padNames_[(size_t)i].c_str(), false));
        addParam(intParam("oneshot", "One-Shot", 0, 999, kPickCentre));
        addParam(boolParam("load1", "Load Osc 1", false));
        addParam(boolParam("load2", "Load Osc 2", false));
        addParam(boolParam("load3", "Load Osc 3", false));
        addParam(boolParam("osloop", "Loop", false));
        addParam(intParam("osroot", "Root", 24, 96, 60));
        ro(intParam("oneshotpos", "One-Shot Pos", 0, 1000, 0));
        ro(intParam("lastnote", "Last Note", 0, 1000, 0));
        addParam(boolParam("learn", "Learn Pads", false));
        addParam(boolParam("loopplay", "Loop Play", false));
        addParam(choiceParam("loopsrc", "Loop Source", { "Original", "Warped" }, 0));

        addProgram("Feed Me", defaults());
        auto v = defaults(); v[kWarp] = 1.0f; v[kRing] = 0.8f; v[kCrush] = 0.7f; v[kChop] = 0; addProgram("Mangled", v);
        v = defaults(); v[kWarp] = 0.3f; v[kRing] = 0.1f; v[kCrush] = 0.1f; v[kRev] = 0.2f; v[kChop] = 2; addProgram("Gentle Chop", v);
        v = defaults(); v[kO1Wave] = 4; v[kO2Wave] = 4; v[kO3Wave] = 4; v[kO2Oct] = 1; v[kO3Det] = 12; addProgram("All Warp Keys", v);
        v = defaults(); v[kMpc] = 1; v[kLoopVol] = 0.0f; addProgram("Pad Feeder", v);
        v = defaults(); v[kMode] = 1; v[kWarp] = 0.85f; v[kChop] = 1; addProgram("Sample Mangler", v);

        // the yum voice (allocation is fine here: constructor)
        ::dsp::WavData w;
        if (::dsp::loadWav(FM_YUM_PATH, w) && w.numFrames() > 0)
        {
            yum_ = w.channels[0];
            yumRate_ = w.sampleRate;
        }
        for (auto& n : learned_) n.store(-1);   // nothing learned yet
        setText("Feed me.");
    }

    ~FeedMe() override
    {
        { std::lock_guard<std::mutex> lk(wakeMu_); stop_ = true; }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
        // the host has stopped calling process() by now
        if (const FeedSet* fs = feedsPub_.exchange(nullptr))
        {
            for (int k = 0; k < fs->count; ++k) delete fs->b[k];
            delete fs;
        }
        delete warpPub_.exchange(nullptr);
        if (const VarSet* vs = varsPub_.exchange(nullptr)) { for (auto* x : vs->v) delete x; delete vs; }
        if (const OrigSet* os = origPub_.exchange(nullptr)) { delete os->buf; delete os; }
        for (auto& o : oneShot_) delete o.exchange(nullptr);
        for (auto& r : retired_) r.del();
    }

    void prepare(double sampleRate, int) override
    {
        sr_ = sampleRate > 1000.0 ? sampleRate : 44100.0;
        for (auto& v : voices_) { v.env.setSampleRate(sr_); v.flt.setSampleRate(sr_); }
        comb_.assign((size_t)(sr_ * 0.004) + 1, 0.0f);   // allocation: prepare only
        combIdx_ = 0;
        dirty_ = true;
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
    }

    void reset() override
    {
        for (auto& v : voices_) { v.env.reset(); v.flt.reset(); v.note = -1; }
        for (auto& p : pads_) p.on = false;
        for (auto& v : voices_) { v.src = nullptr; v.autoOff = -1; }
        for (auto& k : keyParts_) k.on = false;
        for (auto& h : held_) h = false;
        heldCount_ = 0; loopG_ = 0.0f;
        yumPos_ = -1.0;
    }

    // ---------------- UI-thread hooks ----------------
    void parameterChanged(int index, float v) override
    {
        if (selfSet_) return;
        switch (index)
        {
            case kSample: step(sampleIdx_, lastSampleVal_, v); posDirty_ = true; break;
            case kFeed:   if (v >= 0.5f) press(feedReq_); break;
            case kEmpty:  if (v >= 0.5f) press(emptyReq_); break;
            case kMutate: if (v >= 0.5f) press(mutateReq_); break;
            case kMangle: if (v >= 0.5f) press(mangleReq_); break;
            case kLearn: if (v >= 0.5f) { learnStep_.store(0); press(learnReq_); } break;
            case kSaveChops: if (v >= 0.5f) press(saveReq_); break;
            case kOneShot: step(osIdx_, lastOsVal_, v); osPosDirty_ = true; break;
            case kLoadO1: case kLoadO2: case kLoadO3: if (v >= 0.5f) loadReq_.fetch_or(1u << (index - kLoadO1)); break;
            default:
                if ((index >= kWarp && index <= kDrive) || index == kBars) dirty_ = true;
                if (index >= kPad1 && index < kPad1 + kPads && v >= 0.5f) padTap_.fetch_or(1u << (index - kPad1));
                break;
        }
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        std::lock_guard<std::mutex> lk(textMu_);
        const int i = (int)std::lround(plain);
        switch (index)
        {
            case kStatus: out = status_; return true;
            case kSample:
                if (files_.empty()) out = FM_PUT_AUDIO_SHORT;
                else out = fit(stem(files_[(size_t)pickIndex(sampleIdx_.load(), files_.size())]), 30);
                return true;
            case kOneShot:
                if (osFiles_.empty()) out = FM_PUT_OS_SHORT;
                else out = fit(stem(osFiles_[(size_t)pickIndex(osIdx_.load(), osFiles_.size())]), 30);
                return true;
            case kLastNote:
            {
                if (const int ls = learnStep_.load(); ls >= 0) { out = "LEARN: hit pad " + std::to_string(ls + 1) + " of 16"; return true; }
                const int n = lastNote_.load();
                if (n < 0) { out = "Hit a pad"; return true; }
                static const char* nm[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
                const int pad = padForNote(n);
                out = (pad >= 0 ? "Pad " + std::to_string(pad + 1) + "  \xC2\xB7  " : std::string("Not a pad  \xC2\xB7  ")) +
                      "note " + std::to_string(n) + " " + nm[n % 12] + std::to_string(n / 12 - 2) +
                      "  (" + std::string(getInt(kNoteMap) == 0 ? (learnedOk_.load() ? "Auto: learned" : "Auto: MPC Pads") : getInt(kNoteMap) == 1 ? "MPC Pads" : getInt(kNoteMap) == 2 ? "C1 Up" : "Classic") + " map)";
                return true;
            }
            case kOneShotPos:
                out = osFiles_.empty() ? "0 / 0" : std::to_string(pickIndex(osIdx_.load(), osFiles_.size()) + 1) + " / " + std::to_string(osFiles_.size());
                return true;
            case kOsRoot:
            {
                static const char* nm[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
                out = std::string(nm[i % 12]) + std::to_string(i / 12 - 2);   // MPC naming: 60 = C3
                return true;
            }
            case kSamplePos:
                out = files_.empty() ? "0 / 0" : std::to_string(pickIndex(sampleIdx_.load(), files_.size()) + 1) + " / " + std::to_string(files_.size());
                return true;
            case kOrb: out = std::to_string(i / kPhases) + "/5"; return true;
            case kRingHz: out = std::to_string((int)std::lround(20 + plain * plain * 1200)) + " Hz"; return true;
            case kO1Det: case kO2Det: case kO3Det: out = (i > 0 ? "+" : "") + std::to_string(i) + "c"; return true;
            case kO1Oct: case kO2Oct: case kO3Oct: out = (i > 0 ? "+" : "") + std::to_string(i); return true;
            case kMaster: case kO1Lvl: case kO2Lvl: case kO3Lvl: case kWarp: case kRev: case kStut: case kPitch:
            case kRing: case kCrush: case kDrive: case kLoopVol: case kReso: case kSustain:
                out = std::to_string((int)std::lround(plain * 100)) + "%"; return true;
            case kCutoff:
                out = plain >= 1000 ? std::to_string((int)(plain / 100) / 10) + "." + std::to_string((int)(plain / 100) % 10) + " kHz"
                                    : std::to_string((int)std::lround(plain)) + " Hz";
                return true;
            case kAttack: case kDecay: case kRelease:
                out = plain >= 1000 ? std::to_string((int)(plain / 100) / 10) + "." + std::to_string((int)(plain / 100) % 10) + " s"
                                    : std::to_string((int)std::lround(plain)) + " ms";
                return true;
            default: return false;
        }
    }

    // Remember what was fed (file paths) so a project reopens with them.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> lk(textMu_);
        std::string s = "FEEDME1\n";
        for (auto& p : fedPaths_) s += p + "\n";
        s += "seed=" + std::to_string(seed_.load()) + "\n";
        for (int k = 0; k < 3; ++k) if (!osPaths_[k].empty()) s += "os" + std::to_string(k + 1) + "=" + osPaths_[k] + "\n";

        out.assign(s.begin(), s.end());
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        std::string s((const char*)data, size);
        if (s.compare(0, 8, "FEEDME1\n") != 0) return;
        std::vector<std::string> paths; uint32_t seed = 0; std::string osRestore[3];
        size_t a = 8;
        while (a < s.size())
        {
            size_t b = s.find('\n', a); if (b == std::string::npos) b = s.size();
            std::string line = s.substr(a, b - a);
            if (line.compare(0, 5, "seed=") == 0) seed = (uint32_t)std::strtoul(line.c_str() + 5, nullptr, 10);
            else if (line.size() > 4 && line[0] == 'o' && line[1] == 's' && line[2] >= '1' && line[2] <= '3' && line[3] == '=')
                osRestore[line[2] - '1'] = line.substr(4);
            else if (!line.empty()) paths.push_back(line);
            a = b + 1;
        }
        std::lock_guard<std::mutex> lk(reqMu_);
        restorePaths_ = paths; restoreSeed_ = seed; restoreReq_ = true;
        for (int k = 0; k < 3; ++k) restoreOs_[k] = osRestore[k];
        wake_.notify_all();
    }

    // ---------------- audio thread ----------------
    void process(mpc::ProcessContext& ctx) override
    {
        inProcess_.store(true, std::memory_order_seq_cst);
        const FeedSet* fs = feedsPub_.load(std::memory_order_acquire);
        const Buf* wb = warpPub_.load(std::memory_order_acquire);
        // drop references to anything no longer published (the worker may free it soon)
        for (auto& p : pads_)
        {
            if (!p.on) continue;
            const OrigSet* osNow = origPub_.load(std::memory_order_acquire);
            bool ok = (p.buf == wb && wb) || (osNow && p.buf == osNow->buf);
            for (int k = 0; fs && k < fs->count && !ok; ++k) ok = p.buf == fs->b[k];
            if (!ok) p.on = false;
        }
        const VarSet* vs = varsPub_.load(std::memory_order_acquire);
        for (auto& v : voices_)   // a voice playing a variation that is no longer published stops at once
            if (v.src && v.env.isActive())
            {
                bool ok = false;
                for (int k = 0; vs && k < kPads && !ok; ++k) ok = v.src == vs->v[k];
                if (!ok) { v.env.reset(); v.src = nullptr; }
            }
        aVars_ = vs;
        // LOOP PLAY: hands-free, needs no key or sequencer; restarts from the top each time it's switched on
        lpOn_ = getBool(kLoopPlay);
        lpOrig_ = getInt(kLoopSrc) == 0;
        aOrigSet_ = origPub_.load(std::memory_order_acquire);
        aOrig_ = aOrigSet_ ? aOrigSet_->buf : nullptr;
        for (auto& k : keyParts_) if (k.on && k.buf != aOrig_) k.on = false;
        if (lpOn_ && !lpWasOn_) { lpPos_ = 0; lpPpq_ = 0.0; }
        lpWasOn_ = lpOn_;
        if (aOrig_ && lpPos_ >= aOrig_->n) lpPos_ = 0;
        aFeeds_ = fs; aWarp_ = wb;
        for (int k = 0; k < 3; ++k) aOs_[k] = oneShot_[k].load(std::memory_order_acquire);
        osLoop_ = getBool(kOsLoop); osRoot_ = getInt(kOsRoot);

        const mpc::Transport& t = ctx.transport;
        double bpm = (t.valid && t.tempoValid && t.bpm > 20.0) ? t.bpm : (double)getInt(kBpm);
        const bool hostPlaying = t.valid && t.playing && t.ppqValid;
        const bool preview = getBool(kPreview);
        const int mode = getInt(kMode);   // 0 Synth, 1 Mangle, 2 Chop
        const bool mangle = mode == 1, chop = mode == 2;
        const int trig = getInt(kLoopTrig);   // 0 Key, 1 Auto, 2 Off
        const bool keyTrig = trig == 0;
        const double ppqPerSample = bpm / 60.0 / sr_;
        // Loop gate. Key: only while a key/pad is held (position still from the song when the
        // sequencer runs, otherwise it starts on the first key). Auto: follows the sequencer / Preview.
        auto gate = [&]() { return mode == 0 && wb && trig != 2 && (keyTrig ? heldCount_ > 0 : (hostPlaying || preview)); };
        auto ppqAt = [&](int c) { return hostPlaying ? t.ppqPos + c * ppqPerSample : freePpq_ + c * ppqPerSample; };
        bpm_.store((float)bpm);
        loopRunning_.store(gate());
        beat_.store(gate() ? (int)std::floor(ppqAt(0)) : -1);

        if (auto taps = padTap_.exchange(0))   // pads tapped on the screen
            for (int i = 0; i < kPads; ++i) if (taps & (1u << i)) { if (chop) partHit(i, 1.0f); else if (mangle) padVariation(i, 1.0f); else hitPad(i, 1.0f); }

        if (int y = yumReq_.exchange(0); y > 0 && !yum_.empty())
        {
            yumPos_ = 0.0; yumPh_ = 0.0f;
            yumStep_ = (2.3 + y * 0.06) * yumRate_ / sr_;
        }

        // control-rate parameter reads
        for (int k = 0; k < 3; ++k)
        {
            const int b = kO1Wave + k * 4;
            wave_[k] = getInt(b); oct_[k] = getInt(b + 1); det_[k] = (float)getInt(b + 2); lvl_[k] = get(b + 3) * 0.33f;
        }
        const float cutoff = get(kCutoff), reso = get(kReso);
        for (auto& v : voices_)
        {
            v.flt.set(cutoff, reso * 0.95f);
            v.env.set(get(kAttack), get(kDecay), get(kSustain), get(kRelease));
        }

        int cursor = 0;
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            const int at = mpc::clamp(ev.sampleOffset, 0, ctx.numFrames);
            if (at > cursor) render(ctx, cursor, at - cursor, ppqAt(cursor), ppqPerSample, gate());
            cursor = std::max(cursor, at);
            const int before = heldCount_;
            handleMidi(ev, mangle, chop);
            if (keyTrig && !hostPlaying && before == 0 && heldCount_ > 0) freePpq_ = -at * ppqPerSample;   // loop starts on the key
        }
        if (cursor < ctx.numFrames) render(ctx, cursor, ctx.numFrames - cursor, ppqAt(cursor), ppqPerSample, gate());

        if (!hostPlaying)
        {
            const bool run = keyTrig ? heldCount_ > 0 : preview;
            freePpq_ = run ? freePpq_ + ctx.numFrames * ppqPerSample : 0.0;
        }
        int act = 0; for (auto& v : voices_) act += v.env.isActive() ? 1 : 0;
        activeVoices_.store(act);
        blocks_.fetch_add(1, std::memory_order_seq_cst);
        inProcess_.store(false, std::memory_order_seq_cst);
    }

private:
    struct Voice
    {
        int note = -1; uint64_t age = 0; bool held = false;
        float ph[3] {}; double wpos[3] {};
        const Buf* src = nullptr;   // Mangle: the variation this voice's Warp oscillators play (no loop)
        int autoOff = -1;           // one-shot pad voices release by themselves after this many samples
        float vel = 1.0f;
        mpc::dsp::ADSR env; mpc::dsp::SVF flt;
    };
    struct Pad { const Buf* buf = nullptr; int pos = 0, end = 0; float gain = 0; bool on = false; };
    struct KeyPart { const Buf* buf = nullptr; double pos = 0, rate = 1; int end = 0, note = -1; float gain = 0, fade = 1; bool on = false, releasing = false; };

    std::vector<float> defaults() const
    {
        std::vector<float> v; for (int i = 0; i < numParams(); ++i) v.push_back(param(i).def); return v;
    }

    // Which pad (0..15) a note belongs to, or -1.
    // Auto (default, and every preset): the pads LEARNed on this MPC (Feed Me/Pad Notes.txt), else MPC Pads.
    //   The pad setup belongs to the MPC, not to a preset: presets set every parameter, so a per-preset map
    //   changed the pads on each preset (Live II, 2026-11-29).
    // MPC Pads: what a plugin track's pads sent on the Live II (pad 1 = note 24 ... 39). C1 Up: 36..51.
    // Classic: the MPC drum layout (37, 36, 42, 82 ...).
    int padForNote(int note) const
    {
        switch (getInt(kNoteMap))
        {
            case 2: return (note >= 36 && note < 36 + kPads) ? note - 36 : -1;
            case 3: for (int i = 0; i < kPads; ++i) if (kClassicMap[i] == note) return i; return -1;
            case 0:
                if (learnedOk_.load())
                {
                    for (int i = 0; i < kPads; ++i) if (learned_[(size_t)i].load() == note) return i;
                    return -1;
                }
                [[fallthrough]];
            default: return (note >= 24 && note < 24 + kPads) ? note - 24 : -1;
        }
    }

    void handleMidi(const mpc::MidiEvent& ev, bool mangle, bool chop)
    {
        if (ev.isNoteOn() && learnStep_.load() >= 0)   // LEARN: record this pad's note, make no sound
        {
            const int st = learnStep_.load();
            learned_[(size_t)st].store(ev.note() & 127);
            padLit_.fetch_or(1u << st);
            learnStep_.store(st + 1 < kPads ? st + 1 : -1);
            if (st + 1 >= kPads) learnDone_.store(true);
            return;
        }
        if (ev.isNoteOn())   // the PADS page lights a hardware pad hit in every mode, and shows the note
        {
            lastNote_.store(ev.note() & 127);
            const int pi = padForNote(ev.note());
            if (pi >= 0) padLit_.fetch_or(1u << pi);
        }
        if (ev.isNoteOn() && !held_[ev.note() & 127]) { held_[ev.note() & 127] = true; ++heldCount_; }
        else if (ev.isNoteOff() && held_[ev.note() & 127]) { held_[ev.note() & 127] = false; --heldCount_; }
        else if (ev.isAllNotesOff()) { for (auto& h : held_) h = false; heldCount_ = 0; }

        if (chop)   // CHOP: each pad plays its part of the sample; other keys play the last part up and down
        {
            if (ev.isNoteOn())
            {
                const int pi = padForNote(ev.note());
                if (pi >= 0) partHit(pi, ev.velocity() / 127.0f);
                else keyPart(ev.note(), ev.velocity() / 127.0f);
            }
            else if (ev.isNoteOff())
            {
                for (auto& k : keyParts_) if (k.on && k.note == ev.note()) k.releasing = true;
            }
            else if (ev.isAllNotesOff())
            {
                for (auto& k : keyParts_) k.releasing = true;
            }
            return;
        }
        if (mangle)   // Sample Mangle: each pad is a variation (one-shot); other keys play the last one as a keygroup
        {
            if (ev.isNoteOn())
            {
                const int pi = padForNote(ev.note());
                if (pi >= 0) padVariation(pi, ev.velocity() / 127.0f);
                else keyVariation(ev.note(), ev.velocity() / 127.0f);
            }
            else if (ev.isNoteOff() && padForNote(ev.note()) < 0)
            {
                for (auto& v : voices_)
                    if (v.note == ev.note() && v.held && v.autoOff < 0) { v.held = false; v.env.noteOff(); }
            }
            else if (ev.isAllNotesOff())
            {
                for (auto& v : voices_) { v.held = false; v.env.noteOff(); }
            }
            return;
        }
        const bool mpcMode = getBool(kMpc);
        if (ev.isNoteOn())
        {
            if (mpcMode) { const int pi = padForNote(ev.note()); if (pi >= 0) { hitPad(pi, ev.velocity() / 127.0f); return; } }
            noteOn(ev.note());
        }
        else if (ev.isNoteOff())
        {
            if (mpcMode && padForNote(ev.note()) >= 0) return;
            for (auto& v : voices_) if (v.note == ev.note() && v.held) { v.held = false; v.env.noteOff(); }
        }
        else if (ev.isAllNotesOff())
            for (auto& v : voices_) { v.held = false; v.env.noteOff(); }
    }

    void hitPad(int i, float vel)
    {
        Pad& p = pads_[(size_t)i];
        if (i < kMaxFeeds)
        {
            if (!aFeeds_ || i >= aFeeds_->count) { padFeedReq_.store(true); return; }   // empty feed pad: feed the pick
            p.buf = aFeeds_->b[i]; p.pos = 0; p.end = p.buf->n;
        }
        else
        {
            if (!aWarp_) return;
            const int slice = aWarp_->n / 11;
            p.buf = aWarp_; p.pos = (i - kMaxFeeds) * slice; p.end = p.pos + slice;
        }
        p.gain = vel; p.on = true;
        padLit_.fetch_or(1u << i);
    }

    // CHOP: a pad plays its part, untouched, from its cut to the next (an MPC-style one-shot chop).
    void partHit(int i, float vel)
    {
        padLit_.fetch_or(1u << i);
        if (!aOrigSet_) { needChop_.store(true); return; }
        lastPart_ = i;
        Pad& p = pads_[(size_t)i];
        p.buf = aOrig_; p.pos = aOrigSet_->start[i]; p.end = aOrigSet_->start[i + 1]; p.gain = vel; p.on = true;
    }
    // CHOP: other keys play the last part hit, pitched from C3 (60), held like a keygroup.
    void keyPart(int note, float vel)
    {
        if (!aOrigSet_) { needChop_.store(true); return; }
        KeyPart& k = keyParts_[(size_t)(nextKeyPart_++ % (int)keyParts_.size())];
        k.buf = aOrig_; k.pos = aOrigSet_->start[lastPart_]; k.end = aOrigSet_->start[lastPart_ + 1];
        k.rate = std::pow(2.0, (note - 60) / 12.0); k.gain = vel; k.note = note; k.on = true; k.releasing = false; k.fade = 1.f;
    }

    // Mangle: a pad plays its own variation as a one-shot at the original pitch (note 60), through the
    // oscillators, filter and envelope. It releases by itself when the variation ends, like an MPC one-shot pad.
    void padVariation(int i, float vel)
    {
        padLit_.fetch_or(1u << i);
        if (!aVars_) { needMangle_.store(true); return; }
        lastVar_ = i;
        Voice* v = noteOn(60, vel);
        v->src = aVars_->v[i]; v->autoOff = v->src->n; v->held = false;
    }
    // Mangle: other keys play the last pad's variation up and down the keyboard (held like a keygroup).
    void keyVariation(int note, float vel)
    {
        if (!aVars_) { needMangle_.store(true); return; }
        Voice* v = noteOn(note, vel);
        v->src = aVars_->v[lastVar_];
    }

    Voice* noteOn(int note, float vel = 1.0f)
    {
        Voice* v = nullptr;
        for (auto& x : voices_) if (!x.env.isActive()) { v = &x; break; }
        if (!v) for (auto& x : voices_) if (!v || x.age < v->age) v = &x;   // steal the oldest
        v->note = note; v->held = true; v->age = ++voiceAge_; v->src = nullptr; v->autoOff = -1; v->vel = vel;
        for (int k = 0; k < 3; ++k) { v->ph[k] = 0.f; v->wpos[k] = 0.0; }
        v->flt.reset(); v->env.reset(); v->env.noteOn();
        return v;
    }

    void render(mpc::ProcessContext& ctx, int start, int num, double ppqStart, double ppqPerSample, bool loopOn)
    {
        float* L = ctx.outputs[0];
        float* R = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        const float master = get(kMaster), loopVol = get(kLoopVol);
        const double beats = (double)kBarsOf[mpc::clamp(getInt(kBars), 0, 2)] * 4.0;
        const Buf* wb = aWarp_;
        const int wlen = wb ? wb->n : 0;
        const float gStep = 1.0f - std::exp(-1.0f / (0.005f * (float)sr_));

        // per-voice oscillator increments, computed once per chunk (no pow per sample)
        float inc[kVoices][3]; double winc[kVoices][3], osInc[kVoices][3];
        for (int vi = 0; vi < kVoices; ++vi)
        {
            const Voice& v = voices_[(size_t)vi];
            if (!v.env.isActive()) continue;
            for (int k = 0; k < 3; ++k)
            {
                const float semis = (float)(v.note - 69) + 12.0f * (float)oct_[k] + det_[k] / 100.0f;
                inc[vi][k] = 440.0f * std::pow(2.0f, semis / 12.0f) / (float)sr_;
                winc[vi][k] = std::pow(2.0, ((double)(v.note - 60) + 12.0 * oct_[k] + det_[k] / 100.0) / 12.0);
                osInc[vi][k] = std::pow(2.0, ((double)(v.note - osRoot_) + 12.0 * oct_[k] + det_[k] / 100.0) / 12.0);
            }
        }

        for (int i = start; i < start + num; ++i)
        {
            float l = 0.f, r = 0.f;
            lpG_ += ((lpOn_ ? 1.0f : 0.0f) - lpG_) * gStep;
            if (lpG_ > 1.0e-4f)
            {
                const float g = loopVol * lpG_;
                if (lpOrig_ && aOrig_)   // the whole sample, untouched, at its own speed
                {
                    l += aOrig_->l[(size_t)lpPos_] * g; r += aOrig_->r[(size_t)lpPos_] * g;
                    if (++lpPos_ >= aOrig_->n) lpPos_ = 0;
                }
                else if (!lpOrig_ && wlen > 0)   // the warped loop, in time with the tempo
                {
                    double ph = std::fmod(lpPpq_, beats) / beats; if (ph < 0) ph += 1.0;
                    const int idx = mpc::clamp((int)(ph * wlen), 0, wlen - 1);
                    l += wb->l[(size_t)idx] * g; r += wb->r[(size_t)idx] * g;
                    lpPpq_ += ppqPerSample;
                }
            }
            loopG_ += ((loopOn && !lpOn_ ? 1.0f : 0.0f) - loopG_) * gStep;   // ~5 ms fade in/out
            if (wlen > 0 && loopG_ > 1.0e-4f)
            {
                double ph = std::fmod(ppqStart + (i - start) * ppqPerSample, beats) / beats;
                if (ph < 0) ph += 1.0;
                const int idx = mpc::clamp((int)(ph * wlen), 0, wlen - 1);
                const float g = loopVol * loopG_;
                l += wb->l[(size_t)idx] * g; r += wb->r[(size_t)idx] * g;
            }

            float syn = 0.f;
            for (int vi = 0; vi < kVoices; ++vi)
            {
                Voice& v = voices_[(size_t)vi];
                if (!v.env.isActive()) continue;
                float s = 0.f;
                for (int k = 0; k < 3; ++k)
                {
                    float o = 0.f;
                    if (wave_[k] == 5)   // One-Shot keygroup: the loaded sample, pitched from its root note
                    {
                        const Buf* ob = aOs_[k];
                        if (ob && ob->n > 1)
                        {
                            const int i0 = (int)v.wpos[k];
                            if (i0 + 1 < ob->n)
                            {
                                const float fr = (float)(v.wpos[k] - i0);
                                o = 0.5f * ((ob->l[(size_t)i0] + ob->r[(size_t)i0]) * (1 - fr) + (ob->l[(size_t)i0 + 1] + ob->r[(size_t)i0 + 1]) * fr);
                                v.wpos[k] += osInc[vi][k];
                                if (osLoop_ && v.wpos[k] >= ob->n - 1) v.wpos[k] = std::fmod(v.wpos[k], (double)(ob->n - 1));
                            }
                        }
                        s += o * lvl_[k] * 3.0f;   // one-shots are already full-range: undo the synth's headroom
                        continue;
                    }
                    if (wave_[k] == 4 && v.src)   // Mangle variation: plays once, full level
                    {
                        const int i0 = (int)v.wpos[k];
                        if (i0 + 1 < v.src->n)
                        {
                            const float fr = (float)(v.wpos[k] - i0);
                            o = 0.5f * ((v.src->l[(size_t)i0] + v.src->r[(size_t)i0]) * (1 - fr) + (v.src->l[(size_t)i0 + 1] + v.src->r[(size_t)i0 + 1]) * fr);
                            v.wpos[k] += winc[vi][k];
                        }
                        s += o * lvl_[k] * 3.0f;
                        continue;
                    }
                    if (wave_[k] == 4 && wlen > 0)
                    {
                        const int idx = (int)v.wpos[k] % wlen;
                        o = 0.5f * (wb->l[(size_t)idx] + wb->r[(size_t)idx]);
                        v.wpos[k] += winc[vi][k]; if (v.wpos[k] >= wlen) v.wpos[k] -= wlen;
                    }
                    else
                    {
                        const float p = v.ph[k], dt = inc[vi][k];
                        switch (wave_[k])
                        {
                            case 0: o = 2.f * p - 1.f - polyBlep(p, dt); break;
                            case 1: { float q = p + 0.5f; if (q >= 1.f) q -= 1.f;
                                      o = (p < 0.5f ? 1.f : -1.f) + polyBlep(p, dt) - polyBlep(q, dt); break; }
                            case 2: o = 1.f - 4.f * std::fabs(p - 0.5f); break;
                            default: o = 1.f - 4.f * std::fabs(p - 0.5f); o = o * (1.5f - 0.5f * o * o); break;   // sine-ish (also warp with nothing fed)
                        }
                        v.ph[k] = p + dt; if (v.ph[k] >= 1.f) v.ph[k] -= 1.f;
                    }
                    s += o * lvl_[k];
                }
                if (v.autoOff > 0 && --v.autoOff == 0) v.env.noteOff();   // one-shot pad: release at the end
                syn += v.flt.process(s, mpc::dsp::SVF::Mode::Lowpass) * v.env.process() * v.vel;
            }
            l += syn * 0.5f; r += syn * 0.5f;

            for (auto& p : pads_)
            {
                if (!p.on) continue;
                const int left = p.end - p.pos;
                const float fade = left < 256 ? (float)left / 256.f : 1.f;
                l += p.buf->l[(size_t)p.pos] * p.gain * fade;
                r += p.buf->r[(size_t)p.pos] * p.gain * fade;
                if (++p.pos >= p.end) p.on = false;
            }
            for (auto& k : keyParts_)   // CHOP parts played from the keys
            {
                if (!k.on) continue;
                const int j = (int)k.pos;
                if (j + 1 >= k.end) { k.on = false; continue; }
                if (k.releasing) { k.fade -= 1.0f / (0.01f * (float)sr_); if (k.fade <= 0.f) { k.on = false; continue; } }
                const float fr = (float)(k.pos - j), tail = std::min(1.0f, (float)(k.end - j) / 256.0f), g = k.gain * k.fade * tail;
                l += (k.buf->l[(size_t)j] * (1 - fr) + k.buf->l[(size_t)j + 1] * fr) * g;
                r += (k.buf->r[(size_t)j] * (1 - fr) + k.buf->r[(size_t)j + 1] * fr) * g;
                k.pos += k.rate;
            }

            if (yumPos_ >= 0.0)   // robot elf: pitched up, ring-modded, metallic comb, high-passed
            {
                const int i0 = (int)yumPos_;
                if (i0 + 1 >= (int)yum_.size()) yumPos_ = -1.0;
                else
                {
                    const float fr = (float)(yumPos_ - i0);
                    const float s = yum_[(size_t)i0] * (1 - fr) + yum_[(size_t)i0 + 1] * fr;
                    yumPh_ += 95.0f / (float)sr_; if (yumPh_ >= 1.f) yumPh_ -= 1.f;
                    const float x = s * 0.75f + s * (yumPh_ < 0.5f ? 1.f : -1.f);
                    float& d = comb_[(size_t)combIdx_];
                    const float y = x + d * 0.4f; d = y;
                    if (++combIdx_ >= (int)comb_.size()) combIdx_ = 0;
                    hpY_ = 0.96f * (hpY_ + y - hpX_); hpX_ = y;
                    l += hpY_ * 0.7f; r += hpY_ * 0.7f;
                    yumPos_ += yumStep_;
                }
            }

            L[i] = softClip(l * master);
            if (R) R[i] = softClip(r * master);
        }
    }

    // ---------------- worker thread ----------------
    static bool press(std::atomic<bool>& req) { req.store(true); return true; }

    void setSelf(int index, float plain)
    {
        selfSet_ = true; set(index, plain); selfSet_ = false;
        notifyHostParameterChanged(index);
    }
    void bump(int index) { setSelf(index, (float)((getInt(index) + 1) % 1000)); }
    void release(int index) { if (getNormalised(index) > 0.0f) setSelf(index, 0.0f); }
    void setText(const std::string& s) { std::lock_guard<std::mutex> lk(textMu_); status_ = s; }
    void say(const std::string& s) { setText(s); bump(kStatus); }
    static std::string fit(const std::string& s, size_t n) { return s.size() <= n ? s : s.substr(0, n - 3) + "..."; }

    struct Retired
    {
        const Buf* b = nullptr; const FeedSet* f = nullptr; const VarSet* vs = nullptr; uint64_t at = 0; const OrigSet* os = nullptr;
        void del()
        {
            if (vs) for (auto* x : vs->v) delete x;
            if (os) delete os->buf;
            delete b; delete f; delete vs; delete os; b = nullptr; f = nullptr; vs = nullptr; os = nullptr;
        }
    };
    void retire(const Buf* b, const FeedSet* f, const VarSet* vs = nullptr, const OrigSet* os = nullptr)
    {
        if (b || f || vs || os) retired_.push_back({ b, f, vs, blocks_.load(), os });
    }
    void collect()
    {
        // safe once the audio thread has started a block after retirement, or is not inside one
        const bool idle = !inProcess_.load(std::memory_order_seq_cst);
        const uint64_t now = blocks_.load(std::memory_order_seq_cst);
        for (auto& r : retired_) if (idle || now > r.at + 1) r.del();
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [](const Retired& r) { return !r.b && !r.f && !r.vs && !r.os; }), retired_.end());
    }

    WarpParams readWarp() const
    {
        WarpParams p;
        std::memset(&p, 0, sizeof p);
        p.amount = get(kWarp); p.rev = get(kRev); p.stut = get(kStut); p.pitch = get(kPitch); p.ring = get(kRing);
        p.ringHz = get(kRingHz); p.crush = get(kCrush); p.drive = get(kDrive); p.chop = getInt(kChop);
        return p;
    }

    void rerender()
    {
        lastWarp_ = readWarp(); lastBpm_ = bpm_.load(); lastBars_ = getInt(kBars); dirty_ = false;
        const FeedSet* fs = feedsPub_.load();
        Buf* fresh = fs ? renderWarp(*fs, lastWarp_, lastBpm_, kBarsOf[mpc::clamp(lastBars_, 0, 2)], sr_, seed_.load()) : nullptr;
        retire(warpPub_.exchange(fresh, std::memory_order_acq_rel), nullptr);
    }

    // Mangle: render the 16 variations (1 bar each, at the current tempo) and publish them together.
    void renderVariations()
    {
        lastVarWarp_ = readWarp(); lastVarBpm_ = bpm_.load(); varDirty_ = false;
        const FeedSet* fs = feedsPub_.load();
        VarSet* vs = nullptr;
        if (fs)
        {
            vs = new VarSet;
            for (int i = 0; i < kPads; ++i)
            {
                Buf* b = renderWarp(*fs, applyRecipe(lastVarWarp_, kRecipes[i]), lastVarBpm_, 1, sr_, seed_.load() + 7919u * (uint32_t)i);
                vs->v[i] = b;
                if (!b) { for (auto* x : vs->v) delete x; delete vs; vs = nullptr; break; }
            }
        }
        retire(nullptr, nullptr, varsPub_.exchange(vs, std::memory_order_acq_rel));
    }

    static std::vector<std::string> listWavs(const std::vector<std::string>& dirs)
    {
        std::vector<std::pair<time_t, std::string>> found;
        for (const std::string& dir : dirs)
        {
            DIR* d = opendir(dir.c_str());
            if (!d) continue;
            while (dirent* e = readdir(d))
            {
                std::string n = e->d_name;
                if (n.empty() || n[0] == '.') continue;
                const std::string ln = lower(n);
                if (!audiofile::isSupported(ln)) continue;   // WAV, AIFF, MP3, FLAC
                struct stat st; const std::string full = dir + "/" + n;
                if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) found.push_back({ st.st_mtime, full });
            }
            closedir(d);
        }
        std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.first > b.first; });   // newest first
        std::vector<std::string> list; for (auto& f : found) list.push_back(f.second);
        return list;
    }

    void scanFiles()
    {
        auto list = listWavs(folders_);
        std::vector<std::string> os = listWavs({ drive_ + "/Feed Me/One Shots" });
        for (auto& f : list) os.push_back(f);   // one-shots folder first, then everything you can feed
        bool changed, osChanged;
        {
            std::lock_guard<std::mutex> lk(textMu_);
            changed = list != files_; if (changed) files_ = list;
            osChanged = os != osFiles_; if (osChanged) osFiles_ = os;
        }
        if (changed || osChanged) requestDisplayUpdate();
        if (changed) posDirty_ = true;
        if (osChanged) osPosDirty_ = true;
    }

    // Decode WAV / AIFF / MP3 / FLAC to the session rate (worker thread only). nullptr on failure.
    Buf* decode(const std::string& path, double maxSeconds)
    {
        audiofile::Audio w;
        if (!audiofile::load(path, maxSeconds, w) || w.frames < 64 || w.sampleRate < 1000.0) return nullptr;
        const size_t inFrames = w.frames;
        const double ratio = w.sampleRate / sr_;
        const int outN = std::max(64, (int)(inFrames / ratio));
        Buf* b = new Buf; b->n = outN; b->l.resize((size_t)outN); b->r.resize((size_t)outN);
        const auto& c0 = w.left; const auto& c1 = w.right;
        for (int i = 0; i < outN; ++i)   // linear resample to the session rate
        {
            const double x = i * ratio; const size_t a = std::min((size_t)x, inFrames - 1), bb = std::min(a + 1, inFrames - 1);
            const float f = (float)(x - (double)a);
            b->l[(size_t)i] = c0[a] * (1 - f) + c0[bb] * f;
            b->r[(size_t)i] = c1[a] * (1 - f) + c1[bb] * f;
        }
        return b;
    }

    void loadOneShot(int k, const std::string& path, bool announce)
    {
        Buf* b = decode(path, 60.0);
        if (!b) { if (announce) say("Can't load that one-shot."); return; }
        retire(oneShot_[k].exchange(b, std::memory_order_acq_rel), nullptr);
        { std::lock_guard<std::mutex> lk(textMu_); osPaths_[k] = path; }
        if (announce)
        {
            setSelf(kO1Wave + k * 4, 5.0f);   // switch that oscillator to One-Shot
            say("Osc " + std::to_string(k + 1) + ": " + fit(stem(path), 22));
        }
    }
    // CLEAR ALL: empty the belly, drop the loop, the 16 variations and the one-shots, and put every knob and
    // switch back to its default. The pad setup (Note Map and learned pads) is kept so nothing needs re-learning.
    void clearAll()
    {
        emptyBelly();
        for (int k = 0; k < 3; ++k) clearOneShot(k);
        static const int keep[] = { kStatus, kSample, kOrb, kSamplePos, kNoteMap, kLearn, kLastNote, kOneShot, kOneShotPos };
        for (int i = 0; i < numParams(); ++i)
        {
            if (std::find(std::begin(keep), std::end(keep), i) != std::end(keep)) continue;
            if (i >= kPad1 && i < kPad1 + kPads) continue;
            if (std::fabs(get(i) - param(i).def) > 1.0e-6f) setSelf(i, param(i).def);
        }
        seed_ = (uint32_t)std::rand() * 2654435761u + 1u;
        dirty_ = true;
        say("All clear. Feed me.");
    }

    // The learned pad notes live on the MPC (MPC User/Feed Me/Pad Notes.txt): one line, 16 numbers.
    std::string padFile() const { return drive_ + "/Feed Me/Pad Notes.txt"; }
    bool savePadNotes()
    {
        FILE* f = std::fopen(padFile().c_str(), "w");
        if (!f) return false;
        for (int i = 0; i < kPads; ++i) std::fprintf(f, "%d%s", learned_[(size_t)i].load(), i + 1 < kPads ? " " : "\n");
        return std::fclose(f) == 0;
    }
    void loadPadNotes()
    {
        FILE* f = std::fopen(padFile().c_str(), "r");
        if (!f) return;
        int v[kPads]; int got = 0;
        while (got < kPads && std::fscanf(f, "%d", &v[got]) == 1) ++got;
        std::fclose(f);
        if (got != kPads) return;
        for (int i = 0; i < kPads; ++i) if (v[i] < 0 || v[i] > 127) return;
        for (int i = 0; i < kPads; ++i) learned_[(size_t)i].store(v[i]);
        learnedOk_.store(true);
    }

    void clearOneShot(int k)
    {
        retire(oneShot_[k].exchange(nullptr, std::memory_order_acq_rel), nullptr);
        std::lock_guard<std::mutex> lk(textMu_); osPaths_[k].clear();
    }

    // Load one WAV into the next feed slot (worker thread only).
    bool feedPath(const std::string& path, bool sayYum)
    {
        const FeedSet* cur = feedsPub_.load();
        const int n = cur ? cur->count : 0;
        if (n >= kMaxFeeds) { say("I'm full. Hit CLEAR ALL."); return false; }
        Buf* b = decode(path, 30.0);
        if (!b) { say("Can't chew that file."); return false; }
        FeedSet* next = new FeedSet;
        if (cur) *next = *cur;
        next->b[n] = b; next->count = n + 1;
        retire(nullptr, feedsPub_.exchange(next, std::memory_order_acq_rel));   // the old set struct only; its bufs live on
        { std::lock_guard<std::mutex> lk(textMu_); fedPaths_.push_back(path); }
        if (seedOnFeed_) seed_ = (uint32_t)std::rand() * 2654435761u + 1u;
        rerender();
        if (sayYum)
        {
            yumReq_.store(n + 1);
            say(n + 1 < kMaxFeeds ? "Yum. Feed me more." : "Yum. ...I'm stuffed.");
        }
        return true;
    }

    void emptyBelly()
    {
        const FeedSet* old = feedsPub_.exchange(nullptr, std::memory_order_acq_rel);
        if (old) for (int k = 0; k < old->count; ++k) retire(old->b[k], nullptr);
        retire(warpPub_.exchange(nullptr, std::memory_order_acq_rel), old);
        retire(nullptr, nullptr, varsPub_.exchange(nullptr, std::memory_order_acq_rel));
        retire(nullptr, nullptr, nullptr, origPub_.exchange(nullptr, std::memory_order_acq_rel));
        origPath_.clear();
        { std::lock_guard<std::mutex> lk(textMu_); fedPaths_.clear(); }
    }

    static void put16(FILE* f, uint32_t v, int bytes) { for (int b = 0; b < bytes; ++b) std::fputc((int)((v >> (8 * b)) & 0xff), f); }
    static bool writeWav(const std::string& path, const float* L, const float* R, int n, int sr)
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        const uint32_t data = (uint32_t)n * 4u;
        std::fputs("RIFF", f); put16(f, 36 + data, 4); std::fputs("WAVEfmt ", f);
        put16(f, 16, 4); put16(f, 1, 2); put16(f, 2, 2); put16(f, (uint32_t)sr, 4); put16(f, (uint32_t)sr * 4u, 4); put16(f, 4, 2); put16(f, 16, 2);
        std::fputs("data", f); put16(f, data, 4);
        for (int i = 0; i < n; ++i)
            for (float x : { L[i], R[i] })
                put16(f, (uint32_t)(uint16_t)(int16_t)std::lround(mpc::clamp(x, -1.0f, 1.0f) * 32767.0f), 2);
        const bool ok = std::ferror(f) == 0;
        std::fclose(f);
        return ok;
    }

    // Write the 16 pad variations to MPC User/Feed Me/Mangled/<name>/ (pad 01 ... pad 16) for drum programs.
    void saveChops()
    {
        if (getInt(kMode) == 2) { saveParts(); return; }
        const VarSet* vs = varsPub_.load();   // only this thread retires it, so it stays alive here
        if (!vs) { say("Feed me, then press MANGLE."); return; }
        std::string name;
        { std::lock_guard<std::mutex> lk(textMu_); name = fedPaths_.empty() ? std::string("feedme") : stem(fedPaths_[0]); }
        for (auto& c : name) if (c == '/' || c == '\\' || c == ':') c = '_';
        name = fit(name, 24) + " mangle " + std::to_string(seed_.load() % 10000);
        const std::string base = drive_ + "/Feed Me/Mangled", dir = base + "/" + name;
        mkdir((drive_ + "/Feed Me").c_str(), 0775); mkdir(base.c_str(), 0775); mkdir(dir.c_str(), 0775);
        const int sr = (int)std::lround(sr_);
        bool ok = true;
        for (int i = 0; i < kPads && ok; ++i)
        {
            char num[12]; std::snprintf(num, sizeof num, "%02d", i + 1);
            ok = writeWav(dir + "/" + name + " pad " + num + ".wav", vs->v[i]->l.data(), vs->v[i]->r.data(), vs->v[i]->n, sr);
        }
        say(ok ? "Saved 16 pads: Feed Me/Mangled" : "Couldn't save the pads.");
    }

    // Decode the whole file (up to 4 min), find CHOP's 16 cuts, publish both together.
    const OrigSet* loadOriginal(const std::string& path)
    {
        origPath_ = path;
        Buf* b = decode(path, 240.0);
        OrigSet* os = nullptr;
        if (b) { os = new OrigSet; os->buf = b; findChops(*b, os->start); }
        retire(nullptr, nullptr, nullptr, origPub_.exchange(os, std::memory_order_acq_rel));
        return os;
    }

    // CHOP: write the 16 parts of the original to MPC User/Feed Me/Chopped/<name>/ (part 01 ... part 16).
    void saveParts()
    {
        const OrigSet* os = origPub_.load();   // only this thread retires it
        if (!os) { say("Feed me, and CHOP cuts it into 16 parts."); return; }
        std::string name = fit(stem(origPath_), 24);
        for (auto& c : name) if (c == '/' || c == '\\' || c == ':') c = '_';
        const std::string base = drive_ + "/Feed Me/Chopped", dir = base + "/" + name;
        mkdir((drive_ + "/Feed Me").c_str(), 0775); mkdir(base.c_str(), 0775); mkdir(dir.c_str(), 0775);
        bool ok = true;
        for (int i = 0; i < kPads && ok; ++i)
        {
            char num[12]; std::snprintf(num, sizeof num, "%02d", i + 1);
            const int a = os->start[i], len = os->start[i + 1] - a;
            ok = writeWav(dir + "/" + name + " part " + num + ".wav", os->buf->l.data() + a, os->buf->r.data() + a, len, (int)std::lround(sr_));
        }
        say(ok ? "Saved 16 parts: Feed Me/Chopped" : "Couldn't save the parts.");
    }

    std::string pickedPath()
    {
        std::lock_guard<std::mutex> lk(textMu_);
        if (files_.empty()) return {};
        return files_[(size_t)pickIndex(sampleIdx_.load(), files_.size())];
    }

    void run()
    {
        const char* user = userDrive();
        std::string drive = user ? std::string(user) : std::string();
        if (drive.empty())   // the drive holding "VST2 Plugins"
        {
            const std::string pf = mpc::detail::computePluginFolder();
            auto k = pf.find("/VST2 Plugins");
            drive = k == std::string::npos ? std::string("/tmp") : pf.substr(0, k);
        }
        folders_ = { drive + "/Feed Me", drive + "/From Computer" };
        drive_ = drive;
        mkdir((drive + "/Feed Me").c_str(), 0775);
        mkdir((drive + "/Feed Me/One Shots").c_str(), 0775);
        loadPadNotes();
        std::srand((unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
        scanFiles();
        say(feedsPub_.load() ? "Yum. Feed me more." : "Feed me.");

        auto lastScan = std::chrono::steady_clock::now();
        int phase = 0;
        while (true)
        {
            {
                std::unique_lock<std::mutex> lk(wakeMu_);
                wake_.wait_for(lk, std::chrono::milliseconds(80), [this] { return stop_; });
                if (stop_) return;
            }
            bool restore = false; std::vector<std::string> paths; uint32_t rseed = 0;
            {
                std::lock_guard<std::mutex> lk(reqMu_);
                if (restoreReq_) { restore = true; restoreReq_ = false; paths.swap(restorePaths_); rseed = restoreSeed_; }
            }
            if (restore)   // a project or preset was loaded: refeed quietly, same chop
            {
                emptyBelly();
                seedOnFeed_ = false; if (rseed) seed_ = rseed;
                for (auto& p : paths) feedPath(p, false);
                std::string os[3];
                { std::lock_guard<std::mutex> lk(reqMu_); for (int k = 0; k < 3; ++k) os[k] = restoreOs_[k]; }
                for (int k = 0; k < 3; ++k) { if (!os[k].empty()) loadOneShot(k, os[k], false); else clearOneShot(k); }
                seedOnFeed_ = true;
                say(feedsPub_.load() ? "Yum. Feed me more." : "Feed me.");
            }
#ifdef FEEDME_DESKTOP
            std::vector<std::pair<std::string, int>> drops;
            { std::lock_guard<std::mutex> lk(reqMu_); drops.swap(dropReqs_); }
            for (auto& d : drops)
            {
                if (d.second < 0) { if (!feedPath(d.first, true)) say("Can't eat that file."); }
                else loadOneShot(d.second, d.first, true);
            }
#endif
            if (feedReq_.exchange(false) || padFeedReq_.exchange(false))
            {
                const std::string p = pickedPath();
                if (p.empty()) say(FM_PUT_AUDIO);
                else feedPath(p, true);
                release(kFeed);
            }
            if (emptyReq_.exchange(false)) { clearAll(); release(kEmpty); }
            if (mangleReq_.exchange(false))
            {
                if (!feedsPub_.load())
                {
                    const std::string p = pickedPath();
                    if (p.empty()) say(FM_PUT_AUDIO);
                    else feedPath(p, true);
                }
                if (feedsPub_.load())
                {
                    seed_ = (uint32_t)std::rand() * 2654435761u + 1u;
                    renderVariations();
                    if (getInt(kMode) != 1)   // coming from Synth: set the oscillators up for mangling
                    {
                        // the variation leads (on the Warp oscillator, full level); the other two layer quietly
                        int w = getInt(kO1Wave) == 4 ? 0 : getInt(kO2Wave) == 4 ? 1 : 2;
                        if (w == 2) setSelf(kO3Wave, 4.0f);
                        for (int k = 0; k < 3; ++k) setSelf(kO1Lvl + k * 4, k == w ? 1.0f : 0.15f);
                        setSelf(kMode, 1.0f);
                    }
                    say("Mangled! 16 variations on the pads.");
                }
                release(kMangle);
            }
            if (saveReq_.exchange(false)) { saveChops(); release(kSaveChops); }
            if (needMangle_.exchange(false)) say("Feed me, then press MANGLE.");
            if (getInt(kMode) == 2)   // CHOP: the last-fed sample, whole, cut into 16 parts
            {
                std::string last;
                { std::lock_guard<std::mutex> lk(textMu_); if (!fedPaths_.empty()) last = fedPaths_.back(); }
                if (last.empty()) { if (!chopAsked_) { chopAsked_ = true; say("Feed me, and CHOP cuts it into 16 parts."); } }
                else if (last != origPath_ || !chopSaid_)
                {
                    if (last == origPath_ || loadOriginal(last)) say("Chopped " + fit(stem(last), 20) + " into 16 parts.");
                    else say("Can't chop that file.");
                    chopSaid_ = true;
                }
            }
            else { chopSaid_ = false; chopAsked_ = false; }
            if (needChop_.exchange(false) && getInt(kMode) == 2) say("Feed me, and CHOP cuts it into 16 parts.");
            if (getBool(kLoopPlay))
            {
                std::string last;
                { std::lock_guard<std::mutex> lk(textMu_); if (!fedPaths_.empty()) last = fedPaths_.back(); }
                if (last.empty()) { setSelf(kLoopPlay, 0.0f); say("Feed me first, then LOOP PLAY."); }
                else if (getInt(kLoopSrc) == 0 && (last != origPath_ || !lpSaidOrig_))
                {
                    lpSaidOrig_ = true;   // say it every time LOOP PLAY goes on, even if CHOP already loaded the file
                    if (const OrigSet* os = last == origPath_ ? origPub_.load() : loadOriginal(last))
                    {
                        const int sec = (int)std::lround(os->buf->n / sr_);
                        char t[16]; std::snprintf(t, sizeof t, "%d:%02d", sec / 60, sec % 60);
                        say("Looping " + fit(stem(last), 22) + " (" + t + ")");
                    }
                    else say("Can't loop that file.");
                }
                else if (getInt(kLoopSrc) == 1 && !lpSaidWarped_) { lpSaidWarped_ = true; say("Looping the warped loop."); }
                if (getInt(kLoopSrc) == 0) lpSaidWarped_ = false; else lpSaidOrig_ = false;
            }
            else lpSaidWarped_ = lpSaidOrig_ = false;
            if (mutateReq_.exchange(false))
            {
                if (!feedsPub_.load()) say("Feed me first.");
                else
                {
                    seed_ = (uint32_t)std::rand() * 2654435761u + 1u; rerender();
                    if (getInt(kMode) == 1) renderVariations();
                    say("Mutated.");
                }
                release(kMutate);
            }
            if (feedsPub_.load() && (dirty_ || readWarp() != lastWarp_ || std::fabs(bpm_.load() - lastBpm_) > 0.01f || getInt(kBars) != lastBars_))
                rerender();
            // Mangle: the knobs reshape the 16 variations live (Mode switched to Mangle by hand makes them too)
            if (getInt(kMode) == 1 && feedsPub_.load() &&
                (!varsPub_.load() || varDirty_ || readWarp() != lastVarWarp_ || std::fabs(bpm_.load() - lastVarBpm_) > 0.01f))
                renderVariations();
            // LEARN: prompt on the PADS page, then switch to the learned map
            if (learnReq_.exchange(false)) { say("LEARN: hit pads 1 to 16"); release(kLearn); }
            if (const int ls = learnStep_.load(); ls != shownLearn_) { shownLearn_ = ls; bump(kLastNote); }
            if (learnDone_.exchange(false))
            {
                learnedOk_.store(true);
                if (getInt(kNoteMap) != 0) setSelf(kNoteMap, 0.0f);   // Auto uses what was just learned
                say(savePadNotes() ? FM_LEARNED : "Pads learned (couldn't save them).");
                bump(kLastNote);
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - lastScan > std::chrono::seconds(4)) { scanFiles(); lastScan = now; }
            if (posDirty_.exchange(false)) bump(kSamplePos);
            if (osPosDirty_.exchange(false)) bump(kOneShotPos);
            for (auto [idx, last] : { std::pair<int, std::atomic<float>*> { kSample, &lastSampleVal_ }, { kOneShot, &lastOsVal_ } })
                if (getInt(idx) != kPickCentre) { setSelf(idx, (float)kPickCentre); last->store((float)kPickCentre); }
            if (const int ln = lastNote_.load(); ln != shownNote_) { shownNote_ = ln; bump(kLastNote); }
            if (auto lr = loadReq_.exchange(0))
            {
                std::string p;
                { std::lock_guard<std::mutex> lk(textMu_); if (!osFiles_.empty()) p = osFiles_[(size_t)pickIndex(osIdx_.load(), osFiles_.size())]; }
                for (int k = 0; k < 3; ++k)
                    if (lr & (1u << k))
                    {
                        if (p.empty()) say(FM_PUT_OS);
                        else loadOneShot(k, p, true);
                        release(kLoadO1 + k);
                    }
            }

            // the feed circle: size = how full it is, phase = spin (faster when fuller)
            const FeedSet* fs = feedsPub_.load();
            const int size = fs ? fs->count : 0;
            phase = (phase + 1 + size / 2) % kPhases;
            {   // light the pads that were hit since the last tick, turn the rest off
                const uint32_t lit = padLit_.exchange(0);
                for (int i = 0; i < kPads; ++i)
                {
                    const bool on = (lit >> i) & 1u;
                    if (on || getBool(kPad1 + i)) setSelf(kPad1 + i, on ? 1.0f : 0.0f);
                }
            }
            setSelf(kOrb, (float)(size * kPhases + phase));
            collect();
        }
    }

    // audio-thread state
    std::array<Voice, kVoices> voices_;
    std::array<Pad, kPads> pads_;
    int lastVar_ = 0, heldCount_ = 0, lastPart_ = 0, nextKeyPart_ = 0;
    std::array<KeyPart, 8> keyParts_;
    const OrigSet* aOrigSet_ = nullptr;
    const VarSet* aVars_ = nullptr;
    bool held_[128] {};
    float loopG_ = 0.0f, lpG_ = 0.0f;
    bool lpOn_ = false, lpOrig_ = true, lpWasOn_ = false;
    int lpPos_ = 0; double lpPpq_ = 0.0;
    const Buf* aOrig_ = nullptr;
    double freePpq_ = 0.0;
    uint64_t voiceAge_ = 0;
    int wave_[3] {}, oct_[3] {}; float det_[3] {}, lvl_[3] {};
    const FeedSet* aFeeds_ = nullptr; const Buf* aWarp_ = nullptr;
    const Buf* aOs_[3] {}; bool osLoop_ = false; int osRoot_ = 60;
    double sr_ = 44100.0;
    std::vector<float> yum_; double yumRate_ = 44100.0, yumPos_ = -1.0, yumStep_ = 1.0; float yumPh_ = 0.f;
    std::vector<float> comb_; int combIdx_ = 0; float hpX_ = 0.f, hpY_ = 0.f;

    // shared
    std::atomic<const FeedSet*> feedsPub_ { nullptr };
    std::atomic<const Buf*> warpPub_ { nullptr };
    std::atomic<const Buf*> oneShot_[3] { { nullptr }, { nullptr }, { nullptr } };
    std::atomic<uint32_t> loadReq_ { 0 };
#ifdef FEEDME_DESKTOP
    std::vector<std::pair<std::string, int>> dropReqs_;   // under reqMu_
public:
    // Desktop edition: a file dropped on the plugin or chosen in a file browser.
    // osc < 0 feeds it to the circle; osc 0..2 loads it as that oscillator's one-shot.
    void desktopOpen(const std::string& path, int osc)
    {
        { std::lock_guard<std::mutex> lk(reqMu_); dropReqs_.push_back({ path, osc }); }
        wake_.notify_one();
    }
    int desktopFeeds() { std::lock_guard<std::mutex> lk(textMu_); return (int)std::min<size_t>(fedPaths_.size(), (size_t)kMaxFeeds); }
private:
#endif
    std::atomic<bool> osPosDirty_ { false };
    std::atomic<int> sampleIdx_ { 0 }, osIdx_ { 0 }, lastNote_ { -1 };
    std::atomic<float> lastSampleVal_ { (float)kPickCentre }, lastOsVal_ { (float)kPickCentre };
    int shownNote_ = -1;
    // One step per move, whatever its size: up = next file, down = previous (wraps via pickIndex).
    static void step(std::atomic<int>& idx, std::atomic<float>& last, float v)
    {
        const float prev = last.exchange(v);
        if (v > prev + 0.25f) idx.fetch_add(1);
        else if (v < prev - 0.25f) idx.fetch_sub(1);
    }
    std::atomic<bool> inProcess_ { false };
    std::atomic<uint64_t> blocks_ { 0 };
    std::atomic<float> bpm_ { 90.f };
    std::atomic<bool> loopRunning_ { false };
    std::atomic<int> beat_ { -1 }, activeVoices_ { 0 }, yumReq_ { 0 };
    std::atomic<bool> feedReq_ { false }, emptyReq_ { false }, mutateReq_ { false }, padFeedReq_ { false };
    std::atomic<bool> mangleReq_ { false }, saveReq_ { false }, needMangle_ { false };
    std::atomic<const VarSet*> varsPub_ { nullptr };
    std::atomic<const OrigSet*> origPub_ { nullptr };   // LOOP PLAY Original and CHOP: the whole last-fed file + cuts
    std::atomic<bool> needChop_ { false };
    std::string origPath_; bool lpSaidWarped_ = false, lpSaidOrig_ = false, chopSaid_ = false, chopAsked_ = false;
    WarpParams lastVarWarp_ {}; float lastVarBpm_ = 0.f; bool varDirty_ = true;
    std::array<std::atomic<int>, kPads> learned_ {};
    std::atomic<int> learnStep_ { -1 };
    std::atomic<bool> learnReq_ { false }, learnDone_ { false }, learnedOk_ { false };
    int shownLearn_ = -1;
    std::atomic<uint32_t> padTap_ { 0 }, padLit_ { 0 };
    std::atomic<bool> posDirty_ { false }, dirty_ { true };
    std::atomic<uint32_t> seed_ { 12345u };
    static thread_local bool selfSet_;   // per thread: only the worker's own screen updates are skipped
    bool seedOnFeed_ = true;

    // worker state
    std::thread worker_;
    std::mutex wakeMu_; std::condition_variable wake_; bool stop_ = false;
    std::vector<Retired> retired_;
    std::vector<std::string> folders_;
    std::string drive_;
    WarpParams lastWarp_ {}; float lastBpm_ = 0.f; int lastBars_ = -1;
    std::string restoreOs_[3];
    std::mutex reqMu_; bool restoreReq_ = false; std::vector<std::string> restorePaths_; uint32_t restoreSeed_ = 0;

    // text for the screen (guarded)
    std::mutex textMu_;
    std::string status_;
    std::vector<std::string> files_, fedPaths_, osFiles_;
    std::string osPaths_[3];

    std::vector<std::string> ids_, names_, padIds_, padNames_;   // backing storage for generated param strings
};

thread_local bool FeedMe::selfSet_ = false;

#ifndef FEEDME_DESKTOP
MPC_PLUGIN_ENTRY(FeedMe)
#endif
