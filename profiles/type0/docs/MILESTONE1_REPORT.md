# Milestone 1 report: audit and scaffolding

## Completed (with evidence level)
- Yakumo framework audit: `docs/YAKUMO_AUDIT.md` (read the key docs, headers, sources, root CMake, profile layout).
- Framework core compiles with g++ 13.3, `-Wall -Wextra`, zero warnings; `psp_analyze`, `psp_recomp`, `dump_function` link (x86-64 container, direct g++ calls).
- `profiles/type0/` scaffolding: CMake stub, config with no invented hashes, README, directories, `.gitignore` entry for `generated/`.
- `tools/iso_inspect.py` (ISO9660, PARAM.SFO, UMD_DATA.BIN, executable magic, SHA-256, reference comparison); 6 unit tests pass on a synthetic image (`python3 -W error`).
- Four workflows written and YAML-parsed: `framework-ci.yml`, `android-build.yml`, `type0-audit.yml`, `type0-recompile.yml`. Not run on GitHub.

## Not done, because the input does not exist yet
- Combined ISO audit, translation audit, executable audit: **no ISO, reference files or prepared ELF were supplied**. The three documents say so and give the procedure. No product ID, hash, NID, address or compatibility statement is made.

## Missing functionality (see YAKUMO_AUDIT.md)
G1 Type-0 executable preparation (existing one is pinned to one MHP3rd hash); G2 relocation encodings beyond `0x700000A0`; G4 dynamic-module strategy; G6 NID/HLE coverage; G7 renderer is MHP3rd profile code (stencil support unverified); G9 persistent pipeline cache and async pipeline compile unverified; Type-0 host runtime, savedata, audio, video, input, Android app: none written.

## Unsupported instructions / unknown NIDs / dynamic modules
Unknown: requires the executable. The code generator emits `rt.unsupported(...)` traps (not NOPs) for what it cannot lower; counts will come from `psp_analyze`/`psp_recomp` on the real ELF.

## Vulkan requirements (assessment, unmeasured)
Vulkan 1.1+, Mali-G57 MC2. Upstream renderer already targets G100-class phones (comment in `vulkan_renderer.cpp`). No Type-0 or G57 measurements exist.

## Build errors / unverified
- CMake/Ninja framework build, NDK ARM64 build, existing unit tests: not run here (no cmake, no network).
- `framework-ci.yml` and `android-build.yml` command lines unverified on a runner.
- `type0-audit.yml` fetch step is intentionally a failing TODO: no private-store details were given.

## Next steps (after review)
1. You provide, privately: the combined ISO, and original disc listings/hashes if available. Run `iso_inspect.py`; fill the three audit docs.
2. Prepare a decrypted ELF with an external tool; run `psp_analyze`; record imports, unknown NIDs, relocation stats, dynamic code.
3. Decide renderer strategy (copy generic GE/Vulkan parts vs extract to framework).
4. Run the framework and NDK builds on GitHub Actions and fix whatever fails.
5. Only then: first generation, profile host bootstrap, title screen.
