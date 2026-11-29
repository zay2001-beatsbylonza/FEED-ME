// AudioFile.h - read WAV, AIFF, MP3 and FLAC into float channels (worker thread only: it allocates and
// reads files). Uses the dr_libs decoders in third_party/ (public domain / MIT-0).
//
// MP4 / M4A (AAC) is not supported: there is no decoder with a licence that fits an MIT plugin.
// Convert those to WAV first (macOS: afconvert -f WAVE -d LEI16 in.m4a out.wav).
#pragma once
#include <string>
#include <vector>
#include <cctype>

#define DR_WAV_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_WAV_NO_STDIO_WIDE
#include "third_party/dr_wav.h"
#include "third_party/dr_mp3.h"
#include "third_party/dr_flac.h"

namespace audiofile {

struct Audio
{
    std::vector<float> left, right;   // right == left for a mono file
    double sampleRate = 44100.0;
    size_t frames = 0;
};

inline std::string ext(const std::string& path)
{
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos || path.find('/', dot) != std::string::npos) return {};
    std::string e = path.substr(dot + 1);
    for (auto& c : e) c = (char)std::tolower((unsigned char)c);
    return e;
}

// The formats FEED ME lists and loads.
inline bool isSupported(const std::string& path)
{
    const std::string e = ext(path);
    return e == "wav" || e == "wave" || e == "aif" || e == "aiff" || e == "aifc" || e == "mp3" || e == "flac";
}

namespace detail {
inline void split(const std::vector<float>& inter, unsigned channels, size_t frames, Audio& out)
{
    out.frames = frames;
    out.left.resize(frames);
    out.right.resize(frames);
    for (size_t i = 0; i < frames; ++i)
    {
        out.left[i] = inter[i * channels];
        out.right[i] = inter[i * channels + (channels > 1 ? 1 : 0)];
    }
}
} // namespace detail

// Reads up to maxSeconds. Returns false if the file can't be opened or decoded.
inline bool load(const std::string& path, double maxSeconds, Audio& out)
{
    const std::string e = ext(path);
    std::vector<float> inter;
    if (e == "mp3")
    {
        drmp3 mp3;
        if (!drmp3_init_file(&mp3, path.c_str(), nullptr)) return false;
        const unsigned ch = mp3.channels ? mp3.channels : 1;
        const drmp3_uint64 want = (drmp3_uint64)(mp3.sampleRate * maxSeconds);
        inter.resize((size_t)want * ch);
        const drmp3_uint64 got = drmp3_read_pcm_frames_f32(&mp3, want, inter.data());
        out.sampleRate = mp3.sampleRate;
        drmp3_uninit(&mp3);
        if (got == 0) return false;
        detail::split(inter, ch, (size_t)got, out);
        return true;
    }
    if (e == "flac")
    {
        drflac* fl = drflac_open_file(path.c_str(), nullptr);
        if (!fl) return false;
        const unsigned ch = fl->channels ? fl->channels : 1;
        drflac_uint64 want = (drflac_uint64)(fl->sampleRate * maxSeconds);
        if (fl->totalPCMFrameCount && fl->totalPCMFrameCount < want) want = fl->totalPCMFrameCount;
        inter.resize((size_t)want * ch);
        const drflac_uint64 got = drflac_read_pcm_frames_f32(fl, want, inter.data());
        out.sampleRate = fl->sampleRate;
        drflac_close(fl);
        if (got == 0) return false;
        detail::split(inter, ch, (size_t)got, out);
        return true;
    }
    // WAV and AIFF (any bit depth, float, extensible)
    drwav wav;
    if (!drwav_init_file(&wav, path.c_str(), nullptr)) return false;
    const unsigned ch = wav.channels ? wav.channels : 1;
    drwav_uint64 want = (drwav_uint64)(wav.sampleRate * maxSeconds);
    if (wav.totalPCMFrameCount && wav.totalPCMFrameCount < want) want = wav.totalPCMFrameCount;
    inter.resize((size_t)want * ch);
    const drwav_uint64 got = drwav_read_pcm_frames_f32(&wav, want, inter.data());
    out.sampleRate = wav.sampleRate;
    drwav_uninit(&wav);
    if (got == 0) return false;
    detail::split(inter, ch, (size_t)got, out);
    return true;
}

} // namespace audiofile
