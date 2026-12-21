# Translation audit (partial)

Status: partly done from observation of the running game. No original-disc reference files were available, so nothing is compared against an original.

## Findings
- **The image is an Indonesian fan translation, not English.** The first text screen the game shows after loading (an autosave notice) is in Indonesian and ends with the credit line "Translate by- Hyuse Kyotaka". Seen in screenshots rendered on the user's phone by the trace tool's software renderer (frames 120, 200, 300).
- The disc still reports the original Japanese-region product ID `NPJH50443` (disc 1 of 2) in PARAM.SFO (see DISC_AUDIT.md). The title and ID say nothing about the language.
- The font and text path work: Latin letters, accents-free Indonesian text and the trade-mark sign render from the game's own 4-bit palette font textures, drawn as 12 x 12 pixel glyph sprites.
- The EBOOT is a plain, unencrypted PRX (SHA-256 starts `e4ef793d`); see EXECUTABLE_AUDIT.md. Whether the executable was modified by the translators is **unknown**: it needs the original EBOOT to compare.
- The first screen needs a confirm press ("Oke"); the game is a Japanese-region title, where the confirm button is normally circle. The earlier scripted presses used START and CROSS, which did nothing.

## Not done
Version/patch identification, EBOOT and archive diffing against the original, list of changed resources, whether fonts or graphics were replaced (the font textures are in `yellow.pkg`, which has not been unpacked).
