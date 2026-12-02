# FF7Recomp Core for Apple

The engine behind [FF7Recomp for iOS](https://github.com/eepykith/ff7-recomp-ios): FINAL FANTASY VII
(PC, the Steam release) statically recompiled to native ARM64 and drawn by
[FFNx](https://github.com/julianxhokaxhiu/FFNx) through bgfx on Metal, for iPhone, iPad and Mac.

> **This repository contains no game code or data.** The lifter turns **your own**
> `ff7_en.exe` into C on your Mac; nothing derived from the game is ever published here.
> Not affiliated with or endorsed by Square Enix. FINAL FANTASY is a trademark of Square Enix.

## Where it comes from

This is a fork of the engine of
**[FF7Recomp for Android](https://github.com/bhuiyah/ff7-recomp-android)** by bhuiyah, which did
the hard work of recompiling the game and porting FFNx. It starts from Android's 0.1.29 with
the Android app removed and the Apple port added. After that it takes changes from Android one
by one, only those that matter on Apple devices: fixes to the game, save states, mods,
boosters and the status panel. Android-only work (Vulkan, OpenGL ES, the Android app) stays
out. Each change taken from Android names the Android commit it came from.

It has its own version numbers; the release notes list what came from Android in each.

## Layout

- `src/`: the runtime, the Windows API stand-ins, the FFNx bridge and port, mods, save states,
  boosters, achievements. `src/apple/`: Apple-only pieces (CoreAudio output for the game's sound
  effects, Metal colour handling, frame pacing, a still from the opening movie).
- `cmake/`: the libraries an app links: `ff7core.cmake` (runtime) and `ffnx.cmake` (renderer).
- `patches/`: changes to the pinned dependencies. `patches/apple/` holds the Apple ones.
- `tools/`: the lifter, FFNx port scripts, `setup_apple.sh`.

## Setting up

```bash
bash tools/setup_apple.sh
```

It fetches the pinned dependencies into `external/` (gitignored), applies their patches and
the FFNx port scripts, then `tools/apple/apply.sh`. FF7Recomp for iOS does this for you:
its `tools/fetch_core.sh` pins a version of this repository.

## Made with AI

Like FF7Recomp for Android, this was built by directing an AI coding agent (Anthropic's Claude,
in Claude Code). It has not been reviewed line by line by an experienced developer. Reviews,
bug reports and fixes are welcome.

## Credits and licenses

GPL-3.0 (it links FFNx). It builds on
[FF7Recomp for Android](https://github.com/bhuiyah/ff7-recomp-android) (GPL-3.0),
[pcrecomp](https://github.com/sp00nznet/pcrecomp) (MIT),
[nfsu2-recompiled](https://github.com/codepdbh/nfsu2-recompiled) (MIT),
[FFNx](https://github.com/julianxhokaxhiu/FFNx) (GPL-3.0),
[bgfx/bx/bimg](https://github.com/bkaradzic/bgfx) (BSD-2),
[7th Heaven](https://github.com/tsunamods-codes/7th-Heaven) (MS-PL; mod formats),
[rcheevos](https://github.com/RetroAchievements/rcheevos) (MIT),
the [LZMA SDK](https://www.7-zip.org/sdk.html) (public domain),
[SoLoud](https://github.com/jarikomppa/soloud) (zlib),
[FFmpeg](https://ffmpeg.org/) (LGPL),
[Capstone](https://www.capstone-engine.org/) (BSD-3) and [pefile](https://github.com/erocarrera/pefile) (MIT).
