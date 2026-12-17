# Final Fantasy Type-0 (PSP) native Android port: work in progress

Status: **early audit stage. The game does not run.** What exists:

- An Android "shell" APK that draws with Vulkan, lets you pick your own ISO, probes it, and writes crash / render / black-screen / stuck logs to `/storage/emulated/0/fftype0`.
- Audits of a combined English-translated image and of its `EBOOT.BIN` (`profiles/type0/docs/`).
- Framework fixes needed for this game (PRX module-info lookup with stripped section names, the MIPS `addi` instruction).

Still unsupported: 53 VFPU instruction encodings, run-time module loading, the PSP graphics engine renderer, and everything needed to boot the game. No compatibility is claimed.

## No game data here
This repository contains no game files: no ISO, no `EBOOT.BIN`, no generated game code. You supply your own legally obtained image on your device. Never commit game data.

## Credits and licence
Built on [TeamGDB/Yakumo](https://github.com/TeamGDB/Yakumo) (PSPRecomp framework), MIT licence; see `LICENSE`. Final Fantasy is a trademark of Square Enix; this project is not affiliated with or endorsed by them.

## Build the shell APK
Actions, then **Type-0 shell APK**, then Run workflow. The APK is attached to a pre-release under Releases.
