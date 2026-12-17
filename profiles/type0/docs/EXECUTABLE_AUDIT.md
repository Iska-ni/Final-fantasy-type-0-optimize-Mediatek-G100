# Executable audit: `PSP_GAME/SYSDIR/EBOOT.BIN`

Source: the EBOOT.BIN the user uploaded, analyzed with `psp_analyze`, `psp_recomp` and `list_unsupported` built from this tree (g++ 13, x86-64 container; not the CMake build). Counts and addresses only; no game bytes are reproduced.

## Identity
| Item | Value |
| --- | --- |
| Size / SHA-256 | 5,044,561 bytes / `e4ef793dce4458f306802525ba670e191324a1c10f7103fb1018d7ba08210ea8` |
| Format | ELF32 little-endian MIPS, `e_type` 0xFFA0 = **PSP PRX** (relocatable), not encrypted |
| Module info | name `YELLOWJP`, version 1.1, attr 0 |
| Load base used | 0x08804000 (framework default for PRX; not independently verified for this game) |
| Entry | relative 0x002BD7BC, runtime 0x08AC17BC |
| Section headers | 65, **all names empty** (stripped) |

## Segments
| # | Type | vaddr (rel) | filesz | memsz | flags |
| --- | --- | --- | ---: | ---: | --- |
| 0 | LOAD | 0x00000000 | 4,097,508 | 4,097,508 | RWX (7) |
| 1 | LOAD | 0x003E85E8 | 5,368 | 672,152 (about 666 KB zero-filled after the data) | RW (6) |
| 2 | 0x700000A0 relocations | n/a | 937,592 | n/a | n/a |

Static image end is about 0x08C90780 at load base 0x08804000. The analyzer selected 32 MiB guest RAM.

## Relocations
117,199 applied: R_MIPS_32 16,605; R_MIPS_26 59,095; R_MIPS_HI16 18,240; R_MIPS_LO16 23,259. **Unsupported 0, invalid 0.** The framework's single supported relocation section type (0x700000A0) covers this file.

## Imports (33 libraries, 341 functions)
Module info is at file offset 0x3AC128 (found through the first LOAD's `p_paddr`). Stub table 0x3ABDD0 to 0x3AC064 (relative). "Unnamed" means the NID is not in `configs/nids.csv`; it says nothing about whether an HLE implementation exists (names there only).

| Library | Functions | Unnamed NIDs |
| --- | ---: | ---: |
| ThreadManForUser | 51 | 19 |
| sceSasCore | 27 | 13 |
| sceUtility | 25 | 7 |
| sceMpeg | 25 | 4 |
| IoFileMgrForUser | 24 | 13 |
| sceNetInet | 22 | 8 |
| sceHttp | 20 | 2 |
| sceAudio | 14 | 7 |
| sceNetAdhoc | 13 | 0 |
| sceAtrac3plus | 13 | 5 |
| sceNetAdhocctl | 10 | 4 |
| sceGe_user | 10 | 0 |
| UtilsForUser | 9 | 0 |
| sceUmdUser | 8 | 2 |
| Kernel_Library | 8 | 4 |
| sceNetApctl | 7 | 1 |
| ModuleMgrForUser | 7 | 1 |
| SysMemUserForUser | 6 | 0 |
| scePower | 5 | 2 |
| sceNet | 5 | 2 |
| sceSuspendForUser | 5 | 0 |
| sceDisplay | 5 | 3 |
| sceNetResolver | 3 | 3 |
| StdioForUser | 3 | 0 |
| sceCtrl | 3 | 0 |
| InterruptManager | 3 | 0 |
| sceRtc | 2 | 1 |
| sceWlanDrv | 2 | 0 |
| LoadExecForUser | 2 | 0 |
| sceDmac | 1 | 0 |
| sceImpose | 1 | 0 |
| sceNetAdhocMatching | 1 | 1 |
| sceParseHttp | 1 | 1 |

Total unnamed NIDs: 103 of 341 (framework count). An independent hand parse counted 106; the 3-NID difference is unreconciled. Full list: `type0_imports.csv`. Names for the unknown NIDs must come from a verified NID database, not from memory.

Network libraries (sceNet*, sceNetAdhoc*, sceHttp, sceParseHttp) account for about 90 imports; likely ad-hoc and online features, which can initially return errors.

## Code analysis
| Metric | Value |
| --- | ---: |
| Automatic functions | 17,183 (0 truncated) |
| Unique instruction labels | 788,640 |
| Unique block entries | 198,890 |
| Indirect call sites | 6,280 (in 1,712 functions) |
| Unsupported instruction occurrences | **138 in 47 functions** before the addi fix (53 distinct addresses after it, all VFPU) |
| Instructions summed over all functions | 2,074,157 |

- The summed instruction count (2,074,157) is about double the number of distinct instructions (788,640) because functions overlap heavily (shared tails). The code generator emits each instruction once (`single_copy_basic_blocks`), so the overlap does **not** double the generated code (measured below).
- The 138 count adds up over overlapping functions. Distinct addresses: **64**, in three groups (next section).
- Many functions use VFPU (`vrot`, `vmmul`, `vtfm`, `vscl`, `lv.q`, `sv.q`) and FPU; nothing here is unusual, but VFPU correctness is the main codegen risk.

## Unsupported instructions (measured: `tools/list_unsupported.cpp`)
The analyzer counts an address when the decoder returns `Unsupported` or its generic `Vfpu` kind. Originally 64 distinct addresses (the "138" adds them up once per overlapping function).

**Fixed: `addi` (11 addresses).** Primary opcode 0x08 is MIPS `addi`, add with a signed-overflow trap. The decoder now decodes it; the interpreter and generated code use `execute_signed_addi`, which raises the framework's existing arithmetic-overflow stop on overflow (same as `add`). Verified: a new test in `tests/test_main.cpp` (decode, no-overflow and overflow cases, interpreter) and the full existing suite pass (built with g++, run directly, not through CMake/ctest). On the EBOOT the generator now emits 13 `addi` instances (the earlier 13 "unknown" traps; the 2 beyond the 11 addresses are probably delay-slot copies, not traced).

**Still unsupported: 53 distinct addresses, all VFPU.**

| Encoding | Decoder state | Addresses |
| --- | --- | ---: |
| Primary 0x34 (VFPU4), bits 25:21 = 1, bits 20:16 = 3 | handles only 18, 19, 24 to 27 in this sub-group | 45 |
| same, bits 20:16 = 2 / 28 / 31 | same | 2 / 2 / 2 |
| Primary 0x19 (VFPU1), bits 25:23 = 5 | handles 0, 1, 2, 4 | 2 |

The generated code agrees (51 "vfpu4 not lowered yet", 2 "vfpu1 not lowered yet"), plus 73 guest `break` traps (BREAK instructions, intentionally trapped).

What these VFPU encodings are is **not named here**; it must come from an authoritative VFPU reference or a hardware test, not memory.

## Code generation test (psp_recomp --auto, built from this tree)
| Metric | Value |
| --- | ---: |
| Time | 44 s, one core (container) |
| Function seeds / emitted instructions | 17,183 / 788,640 (each emitted once) |
| Registered block entries | 962,405 |
| Translation units | 235 (16 KB address span each) |
| Generated C++ | 244,804,327 bytes (about 1.0 MB per unit; min 0.99 MB, max 1.37 MB) |
| Import wrappers | 341 (0 before the elf32 fix) |
| Compile, g++ 13 -O1, x86-64 (not ARM64) | median unit 32 s / 673 MB peak; largest unit 107 s / 819 MB peak; both clean |

Rough estimate only, from two measured units: a full compile is on the order of 2 to 4 CPU-hours at -O1 on this slow single core. Not measured: all 235 units, the NDK ARM64 compiler, other optimisation levels, linking, or running anything. The generated C++ is game-derived: keep it out of public repositories and artifacts.

## Dynamic modules and runtime loading
- Imports `ModuleMgrForUser` (7 functions) and the disc contains `USRDIR/MODULE/libccc.prx` (3,024 bytes) and `libmd5.prx` (2,000 bytes), both with `~SCE` magic. So at least these two modules are loaded at run time and need HLE or recompilation.
- `SYSDIR/OPNSSMP.BIN` (880 bytes, `~PSP`, encrypted): purpose unknown.
- Not investigated: runtime decompression, overlays or code copied into RAM, and what `yellow.fsd` holds. The 3 GB `yellow.pkg` may contain code; unknown.

## Framework change made during this audit
`Elf32Image::find_module_info` found the module info only by section name, so on this file it returned no module and **0 imports**. I added a fallback using the first LOAD segment's `p_paddr`. After the change: module `YELLOWJP`, 341 imports, matching my independent parse. Verified only by re-running `psp_analyze` on this file; there is no unit test for it yet, and the CMake build and existing tests were not run.

## Not done
Translation diffing against an original EBOOT, naming the unsupported VFPU selectors, jump-table recovery quality for the 6,280 indirect sites, compiling all 235 units, ARM64/NDK compilation, and running any generated code.
