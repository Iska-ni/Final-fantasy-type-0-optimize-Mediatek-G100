# Disc audit: combined English image

Source: `iso-info.txt` written by the Android shell on the user's phone (2026-12-16). Metadata only; no hashes yet.

## Measured
| Item | Value |
| --- | --- |
| Image size | 3,158,902,784 bytes (declared = actual, not truncated) |
| Volume ID / system ID | `TYPE_0` / `PSP GAME` |
| PARAM.SFO | `DISC_ID=NPJH50443`, `DISC_NUMBER=1`, `DISC_TOTAL=2`, `DISC_VERSION=1.01`, `APP_VER=01.00`, `PSP_SYSTEM_VER=6.39`, `CATEGORY=UG`, `TITLE=FINAL FANTASY TYPE-0` |
| UMD_DATA.BIN | `NPJH-50443|9CA8C84E3D55EFA8|0001|G` |
| File count | 12 |
| `PSP_GAME/SYSDIR/EBOOT.BIN` | 5,044,561 bytes, magic = **ELF** (not `~PSP`) |
| `PSP_GAME/SYSDIR/OPNSSMP.BIN` | 880 bytes, `~PSP` (encrypted) |
| `PSP_GAME/USRDIR/MODULE/libccc.prx`, `libmd5.prx` | 3,024 and 2,000 bytes; magic bytes `7e534345` (`~SCE`) |

## Complete file list (12 files, from iso-files.txt)
| Path | Size (bytes) |
| --- | ---: |
| PSP_GAME/ICON0.PNG | 19,827 |
| PSP_GAME/PARAM.SFO | 592 |
| PSP_GAME/PIC0.PNG | 57,029 |
| PSP_GAME/PIC1.PNG | 194,354 |
| PSP_GAME/SND0.AT3 | 494,604 |
| PSP_GAME/SYSDIR/EBOOT.BIN | 5,044,561 |
| PSP_GAME/SYSDIR/OPNSSMP.BIN | 880 |
| PSP_GAME/USRDIR/MODULE/libccc.prx | 3,024 |
| PSP_GAME/USRDIR/MODULE/libmd5.prx | 2,000 |
| PSP_GAME/USRDIR/yellow.fsd | 224,148 |
| PSP_GAME/USRDIR/yellow.pkg | 3,152,795,648 |
| UMD_DATA.BIN | 48 |

## Conclusions and limits
- The image keeps the original product ID `NPJH50443` and still says disc 1 of 2 in PARAM.SFO. It does not declare itself merged.
- All game data is in one file, `yellow.pkg` (3,152,795,648 bytes, 99.8% of the image), next to a small `yellow.fsd` (224,148 bytes). What the `.fsd` contains is **unknown**; it is probably the index for the package (inference from the shared name only, not verified).
- 3.15 GB for one package exceeds a single UMD's capacity (about 1.8 GB, general knowledge, not measured here). This suggests the package was rebuilt to hold more than one disc's content, but that is an inference: no original-disc listing or hash has been compared. There is no separate disc-2 file or folder.
- The package is below 4 GiB, so ISO9660 32-bit sizes hold, but it is above 2 GiB: all file offsets in the runtime and in any tool must be 64-bit.
- The EBOOT is a plain ELF (4-byte magic only; type, entry and segments not yet read). No decryption step is indicated for it.
- Runtime consequence: the game reads from one huge `yellow.pkg`, so file I/O HLE should serve random-access reads straight from the user's ISO (via the picked file descriptor), not from a copy.
- Not done: SHA-256 of the image and files, comparison with original discs, translation version identification.
