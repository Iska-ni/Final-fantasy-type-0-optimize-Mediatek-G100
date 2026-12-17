# Yakumo audit for a Final Fantasy Type-0 profile

Scope: the `Yakumo-main.zip` snapshot supplied for this task (668 files, ~30 MB). Everything below was read from that tree. Claims marked **built** were compiled in this audit environment; claims marked **read** come from reading source only; **not verified** means neither.

## 1. What was read

`AGENTS.md`, `CLAUDE.md` (imports AGENTS.md), `CONTRIBUTING.md`, `README.md`, `docs/PROFILE_GUIDE.md`, `docs/ARCHITECTURE.md`, `docs/BUILDING.md` (size only), `docs/SOURCE_PROVENANCE.md` (size only), the root `CMakeLists.txt`, `include/psprecomp/*`, `src/*`, `tools/*`, `configs/nids.csv`, and the layout and key headers of `profiles/mhp3rd/`. `BUILDING.md` and `SOURCE_PROVENANCE.md` were not read in full; their rules must be re-read before any change that touches the build or third-party code.

## 2. Ground rules that bind this work (AGENTS.md)

- No game data in Git or public outputs: no disc images, EBOOT contents, generated source. `profiles/*/game`, `analysis`, `progress` are git-ignored; `profiles/mhp3rd/generated/` is ignored by an explicit entry, so `profiles/type0/generated/` needs its own entry (see section 8).
- Write it yourself: no code copied from projects with an incompatible licence (repo is MIT). Constants, offsets and format facts are fine.
- Tests accompany behaviour changes; say what was not verified.
- Never push to `main`; build with `cmake --build`, never `ninja` directly; keep `-j` low because generated units need gigabytes each.
- Trace hardware, don't recall it. GE register numbers and PSP struct layouts from memory have been wrong before.

## 3. Architecture (read)

Two layers. `psprecomp_core` (an OBJECT library: `decoder`, `deflate`, `elf32`, `guest_memory`, `interpreter`, `nid_registry`, `program_analysis`, `runtime`, `sha256`) plus root tools `psp_analyze`, `psp_recomp`, `dump_function`. A profile is selected with `-DPSPRECOMP_PROFILE=<id>` and must supply `profiles/<id>/CMakeLists.txt`; the root adds only that subdirectory. An empty profile builds the framework alone.

## 4. Reusable components

| Component | State (read unless noted) | Type-0 relevance |
| --- | --- | --- |
| Allegrex decoder (`src/decoder.cpp`, 883 lines) | Integer, FPU, branch-likely, `ext/ins/bitrev/wsbh/wsbw/seb/seh/clz/clo/madd/msub`, and a broad VFPU set (`Vtfm`, `Vmmul`, `Vrot`, `Vdot`, `Lvq/Svq`, ...). A generic `Vfpu` kind covers encodings not decoded individually. | Reusable. Coverage against Type-0's real instruction mix is **not verified**; needs the executable. |
| ELF/PRX loader (`src/elf32.cpp`) | Parses ELF32 LE MIPS; PSP PRX type `0xFFA0`; applies relocation sections of type `0x700000A0` only; R_MIPS_32/26/HI16/LO16. Rejects `~PSP` and `PBP` input with an explicit error. | Reusable only for a **decrypted** ELF/PRX. See gaps G1, G2. |
| Program analysis (`src/program_analysis.cpp`) | Seeds, function discovery, labels, direct/indirect call sites, truncation and unsupported-instruction counts. | Reusable. Indirect-jump (jump table) recovery quality **not verified**. |
| Code generator (`tools/codegen_main.cpp`, 2082 lines) | Emits C++ per function; an undecodable or unsupported instruction emits `rt.unsupported(pc, word, reason)`, not a NOP. | Matches the "no silent NOP" requirement. |
| Runtime (`src/runtime.cpp`) | Function registration/dispatch, HLE registration by NID, interpreter fallback (`PSPRECOMP_NO_INTERPRETER=1` disables), `set_runtime_missing_function_hook`, `set_runtime_unsupported_hook`, `unregister_functions`, native fast paths. | Reusable for dynamic code (overlays/modules) if the profile uses the hooks. |
| Guest memory (`src/guest_memory.cpp`) | 32 or 64 MiB RAM selection (`required_ram_size`), EDRAM addressing. | Reusable. |
| NID registry (`configs/nids.csv`, 309 data rows) | Names for ~28 libraries, dominated by ThreadMan (46), sceMpeg (28), sceHttp (28), sceUtility, networking. | Partial; see gap G6. |
| Vulkan renderer (`profiles/mhp3rd/host/gpu/`, ~18.5k lines) | Real PSP GE renderer with shader decode of vertex types, skinning, lighting, fog, CLUT/swizzled textures, descriptor pools, frame pacing, frame interpolation, texture packs. | **Profile code, not framework.** Reusable as a source of design, not as a link-time dependency; see G7. |
| Android packaging (`profiles/mhp3rd/packaging/android`, `host/platform/android_*`) | `MHP3RD_ANDROID_APP` builds `libmain.so` (SDL3 + Vulkan); JNI, documents (SAF) access, performance hints; `build_apk.sh`. | Reusable as a template; hard-wired to MHP3rd names and paths. |
| ISO9660 reader (`host/kernel/iso_image.*`) | Read-only UMD view, case-insensitive, raw sector reads. | Reusable idea; lives in the `mhp3rd` namespace. |
| CI (`.github/workflows/*.yml`) | `tests.yml` (Ubuntu/macOS/Windows, `-DPSPRECOMP_PROFILE=mhp3rd`), sanitizers, coverage, clang-tidy, cppcheck, CodeQL, `nightly.yml` using private R2 inputs. | Pattern for private game input exists (NIGHTLY_BUILDS.md). |

## 5. Build evidence

- **built**: all nine `src/*.cpp` of `psprecomp_core` compile with `g++ 13.3` (`-std=c++20 -Wall -Wextra`) with **zero warnings**; `psp_analyze`, `psp_recomp` and `dump_function` link. Host: x86-64 Ubuntu 24.04 container. This is not the CMake build, not ARM64 and not Android.
- **not verified**: the CMake/Ninja framework build (`cmake` is not installed in this environment and there is no network), the ARM64/NDK build, the existing unit tests, and any `mhp3rd` target.

## 6. Missing or game-specific pieces for Type-0

**G1. Executable preparation is hard-wired to one file.** `host/install/executable_preparation.cpp` accepts only the single EBOOT whose SHA-256 is pinned in `game_identity.hpp` (`NPJB40001`) and refuses anything else. Decryption is deliberately outside the framework (`PROFILE_GUIDE.md`). Type-0 needs its own preparation path keyed to the real, measured identity of the supplied image; none can be written until that image is inspected. I did not and will not invent hashes or keys.

**G2. Relocation coverage.** Only section type `0x700000A0` is applied. Whether the Type-0 modules use other PRX relocation encodings is unknown until their section tables are read. Stats report `unsupported` and `invalid` counts, so the analyzer can show this; I have not run it on a Type-0 file.

**G3. Fixed-address vs relocatable.** The loader supports both (`is_psp_prx()`), and `kDefaultPspUserLoadBase = 0x08804000`. Which applies to Type-0 is **unknown**.

**G4. Dynamic code.** The framework offers hooks but no ready-made scheme. MHP3rd builds 355 overlays as separate shared libraries chosen by hashing guest memory. Whether Type-0 loads PRXs, overlays or compressed code at run time is **unknown** and decides the architecture of `profiles/type0/host`.

**G5. Interpreter fallback is a development tool.** It exists and reports addresses that ran interpreted. A shipped Type-0 build should treat any interpreted address as a coverage bug.

**G6. HLE/NID coverage.** `nids.csv` has no row for several module-manager and system libraries by name search (for example `sceKernelLoadModule`, `sceKernelStopModule`, `sceKernelUnloadModule` were not found; `sceKernelStartModule` and `LoadModuleByID` are present). Name grep only; the real gap list requires Type-0's import table. `sceHttp`/`sceNet*` rows are irrelevant to Type-0 and add no cost.

**G7. Renderer is not a library.** The Vulkan GE code sits in `profiles/mhp3rd/host/gpu/` and is coupled to MHP3rd (HUD packets, `game_hud`, hooks). Options: copy the generic parts into `profiles/type0/host/gpu` (respecting provenance rules), or first extract a neutral renderer into `include/` + `src/`. Extraction touches the shared tree and every MHP3rd test; that is a decision for review, not a default. Stencil is a visible gap in what I read: the render passes use `VK_ATTACHMENT_LOAD_OP_DONT_CARE` for stencil and `ge_state` only mentions stencil in the clear flags. **Not verified** whether stencil test/op state is emulated; Type-0 use of stencil is also unknown.

**G8. Target hardware.** MHP3rd's renderer has a comment about the Helio G100 phone report on gpuinfo.org (`vulkan_renderer.cpp`, ~line 3552), so the G100 has been considered by upstream. No Mali-G57 measurement exists in this tree for Type-0.

**G9. Pipeline cache, async pipeline compile, adaptive resolution.** I did not audit each of these individually. `frame_pacing`, `descriptor_pools` and an internal-resolution setting exist; persistent pipeline cache and asynchronous compilation are **not verified**.

**G10. Media.** HLE exists for `sceMpeg`, `sceAtrac3plus`, `sceSasCore`, `sceAudio`, savedata and fonts (`host/hle/`, `host/audio`, `host/movie`). FFmpeg is an optional dependency (`cmake/FFmpeg.cmake`). Which of these Type-0 needs is unknown until its imports are listed.

## 7. Risks

- Compile cost. Upstream states that each generated AOT unit takes well over a gigabyte to compile (root `CMakeLists.txt`) and that a full MHP3rd build takes about two hours on an M1 (`AGENTS.md`). GitHub-hosted runners have limited RAM and a 6-hour job cap, so a full Type-0 corpus likely needs sharded, resumable jobs and a private runner. Memory and time for Type-0 are **not measured**.
- Legal/clean-room: the preparation step needs an external decryption tool. This project will not embed keys or copy third-party decryption code.
- Scope: static recompilation of VFPU-heavy code plus a PSP GE renderer on a Mali-G57 is a multi-month effort. No playability or FPS claim can be made at this milestone.

## 8. Required changes before profile work

1. Add `/profiles/type0/generated/` to `.gitignore` (the generic `game`, `analysis`, `progress` entries already cover those directories).
2. Decide the renderer strategy (G7).
3. Obtain the actual image and run `iso_inspect.py`, then `psp_analyze` on a legitimately prepared ELF.
