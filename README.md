# FEED ME for MPC (free, MIT)

![FEED ME on the MPC](docs/feed-page.png)

A 7-voice, 3-oscillator warp synth that runs right on your MPC. Feed it up to 5 samples (WAV, AIFF, MP3, FLAC) and it chops them into an unrecognizable loop that stays locked to the MPC's tempo. By BeatsbyLonza.

The paid desktop version (AU/VST3 for your DAW) is sold separately. This MPC version is free.

## New in 1.1
- **CHOP mode: play different parts of your sample.** Set **Mode** to **CHOP** (FEED page) and feed a sample: FEED ME takes the whole file (up to 4 minutes) and cuts it into **16 parts at its hits**, like the MPC's own Chop (a sample without clear hits gets 16 even parts). **Pads 1–16** play the parts, untouched, each from its cut to the next, so you can play and record different sections into a sequence. The other keys play the last part you hit up and down the keyboard. **SAVE CHOPS** writes the 16 parts as WAVs to **MPC User › Feed Me › Chopped › <name>**.
- **LOOP PLAY, hands-free, for resampling.** Feed a sample and tap **LOOP PLAY** (FEED page): it keeps playing with no key held and no sequencer running, so you can go to the MPC's **Sampler** screen and resample it. **ORIGINAL** plays the whole last-fed file untouched at its own speed (up to 4 minutes) and loops it; **WARPED** loops the mangled version in time. Tap LOOP PLAY again to stop; it lights while playing.
- **Nothing plays until you ask.** **Loop Trigger** (WARP page) is now **Key** by default: hitting play or record starts no sound. The warped loop plays only while you hold a key or pad, still on the beat, so it lands in a recording only when you want it. **Off** = never, **Auto** = the old always-on behavior.
- **Sample Mangle mode.** Feed a sample (or just pick one) and press **MANGLE**: the **16 pads become 16 different mangled versions** of it (clean chop, reversed, octave up, octave down, stutter, crushed, ring-modded, driven, big chunks, glitch, and more). Each pad plays like an MPC one-shot, through the oscillators, filter and envelope (MANGLE sets the oscillator playing the sample to full and the other two to a light layer). The other keys play the **last pad you hit up and down the keyboard**, like a keygroup. Turn the WARP knobs and all 16 change live; **MUTATE** rolls 16 new ones; **Mode** (SYNTH / MANGLE) switches back.
- **SAVE CHOPS** writes the 16 pad variations as WAVs (`... pad 01.wav` to `pad 16.wav`) to **MPC User › Feed Me › Mangled › <name>**, ready for a regular drum program.
- **PADS page:** 16 on-screen pads (Bank A layout) that light when you hit the real pads and can be tapped. The line at the top shows which pad and note just came in.
- **Pads line up, once per MPC:** **Note Map** defaults to **AUTO**. Press **LEARN** (WARP page) and hit pads 1 to 16 once: FEED ME saves your MPC's pad notes on the MPC itself (**MPC User › Feed Me › Pad Notes.txt**), so every preset, every project and **CLEAR ALL** keep them. Before you've learned, AUTO uses the plugin-track layout (pad 1 = note 24 ... pad 16 = 39). If your pads ever change, LEARN again. **MPC**, **C1** and **CLASSIC** are fixed layouts if you'd rather pick one.
- **Every switch shows its setting** in words (SYNTH / MANGLE, KEY / AUTO / OFF, 1 / 2 / 4 bars, MPC / C1 / CLASSIC / LEARNED).
- **One-Shot keygroups (SOUNDS page):** pick a WAV, press **Load → Osc 1/2/3**, and that oscillator plays it across the keys. Set **Root** to the note it was recorded at (default C3). **Loop** keeps pads and strings sounding while held. Layer up to 3, or mix with the synth waves and warp. Sounds come from **MPC User › Feed Me › One Shots** (listed first), then Feed Me and From Computer. They save with the project.

## What it does
- **FEED page:** the feed circle grows and spins faster with every sample it eats (5 max), and says your robot-elf "Yum. Feed me more."
  - **Sample:** turn it to pick a WAV (newest first, shown as "3 / 12").
  - **FEED ME:** feeds the picked sample. **MUTATE** re-chops the loop a new way. **CLEAR ALL** starts over: empties the circle, drops the loop, the 16 variations and the one-shots, and puts every knob and switch back to its starting setting (your pad setup is kept).
  - **MPC Mode**, **Note Map** and **Bars** (1, 2 or 4) are here too.
- **OSC page:** 3 oscillators per voice (Saw, Square, Tri, Sine, or **Warp**, which plays your warped sample from the keys), octave, detune and level, plus Master, Loop Vol and a **Preview** switch with its own BPM for when the sequencer is stopped.
- **WARP page:** Amount, Chop (1/32 to 1/4), Reverse, Stutter, Pitch, Ring, Ring Hz, Crush, Drive. Turning them re-chops the loop live, still on the grid.
- **AMP page:** Cutoff, Reso and the Attack / Decay / Sustain / Release envelope.
- **Q-Links:** in Program Q-Link mode the 16 knobs play the warp and filter. Buttons are never on a Q-Link, so a bumped knob can't feed or empty anything.
- **MPC Mode:** pads 1–5 play your fed samples and pads 6–16 play slices of the warped loop. Hitting an empty feed pad (1–5) feeds the picked sample.
- **Saves with your project:** the knobs, the fed samples (as file paths) and the exact chop. They come back, without a yum, when the project opens.

## Feeding it samples
FEED ME reads **WAV, AIFF, MP3 and FLAC** files (any bit depth or sample rate) from these folders on the internal drive (**MPC User**):
- `Feed Me/` (created the first time FEED ME runs). Put your WAVs here.
- `From Computer/`: anything you send from the Mac with **GPP Link** shows up too.

One-shots for the SOUNDS page go in `Feed Me/One Shots/` (listed first). Up to 30 seconds of each fed file is used (60 s for one-shots).

**MP4 / M4A (AAC) files aren't supported**: there's no AAC decoder with a licence that fits a free MIT plugin. Convert them to WAV first. On a Mac, in Terminal: `afconvert -f WAVE -d LEI16 song.m4a song.wav`.

The **Sample** and **One-Shot** pickers wrap around: keep turning and they go 1, 2, 3 … last, then back to 1.

## Download
Get **`FEED-ME-<version>-mpc-sdk.zip`** from the [Releases](../../releases) page. It's **one file for every MPC**, Gen 1 and Gen 2: the **BeatsbyLonza - VST - FEED ME** folder inside holds both builds, and the MPC picks the right one.

(The `-mpc-armv7` / `-mpc-aarch64` zips on the same page are the per-CPU packages the Open MPC Plugin Manager uses; you don't need them.) Or install it with the **Open MPC Plugin Manager** once FEED ME is in the catalog.

## Build it yourself (optional)
1. Get Akai's free SDK: `git clone https://github.com/inmusic-software/mpc-plugin-builder-sdk`
2. Copy this repo's `plugins/FeedMe` folder into the SDK's `plugins/` folder.
3. In Terminal, from the SDK folder: `python3 tools/build.py plugins/FeedMe`
   The first run downloads the compiler by itself. You get `plugins/FeedMe/build/BeatsbyLonza - VST - FEED ME/` with both MPC builds inside (32-bit for Gen 1, 64-bit for Live III / XL).

## Install it
1. The MPC must run **MPC OS 3.10.1 or later**.
2. On the MPC: **Menu → Preferences → Enhancements**, turn on **Enable Enhancements** and **External Plugin Support**, then restart.
3. Copy the `BeatsbyLonza - VST - FEED ME` folder (from the zip) into a `VST2 Plugins` folder:
   - **MPC XL and Live III:** USB + Controller Mode, copy it to `VST2 Plugins` on **MPC User**, eject, back to Standalone.
   - **Gen 1 (One, One+, Key 37, Live II, X SE):** a `VST2 Plugins` folder at the top of an SD card or USB stick (exFAT), or the internal drive.
4. Restart the MPC. Add it to a **plugin track**: **External VST Plugins → BeatsbyLonza → FEED ME**.

It's an instrument, so it does not load on the MPC Sample (that one takes effects only).

## Tested
- 1.1: 44 user-flow checks pass (key trigger, Off, Mangle chops from MIDI, keys and screen taps, Save Chops, one-shot load / play / loop / project reload), clean under memory and thread checkers.
- On a computer with Akai's host simulator (behaves like the MPC's plugin host): 19 of 19 checks pass, including block sizes 32 and 512, a random parameter sweep, project save and restore, silence after all-notes-off, no clipping, and about 0.4% of a desktop core per block.
- `plugins/FeedMe/tests/feed_test.cpp` runs the whole user flow (feed, yum, circle growth, synced loop, warp keys, 7-voice limit, MPC Mode pads, both note maps, live re-chop, mutate, full belly, empty mid-playback, project reload) under memory and thread-safety checkers, with no problems found.
- **Not yet run on MPC hardware.** Try it on one MPC first, and save your project before adding it.

## Rebuilding the screen
From `plugins/FeedMe`, after changing parameter names or `ui.json`, rebuild `skins/` (needs Python 3 with Pillow and a native build's `build/params.json`):
`python3 tools/make_skin.py <path to the SDK>`

## Updating from 1.0
Replace the old `BeatsbyLonza - VST - FEED ME` folder in VST2 Plugins with the new one and restart the MPC. Old projects open fine (new settings get their defaults).

## Samples and clearance
**FEED ME and BeatsbyLonza LLC are not responsible for clearing any samples the user may have used.** Getting permission for, and clearing, any sample you feed into FEED ME, load as a one-shot, or save as chops is your own responsibility, even when FEED ME has mangled it beyond recognition.

## Licence
MIT (see LICENSE). Built on Akai's MPC Plugin SDK (MIT). Audio decoding by dr_libs (dr_wav, dr_mp3, dr_flac; public domain / MIT-0), in `src/third_party/`.

Made by BeatsbyLonza. Also from BeatsbyLonza: [GPP Link](https://github.com/zay2001-beatsbylonza/GPP-Link), to send beats between your MPC and your computer (and its WAVs show up in FEED ME's sample list).
