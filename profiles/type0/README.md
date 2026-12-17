# Final Fantasy Type-0 profile (scaffolding)

Status: milestone 1 (audit). Nothing here runs the game. No compatibility is claimed.

Target: English fan-translated combined ISO (originals NPJH-50443 / NPJH-50444), Android ARM64, Vulkan only.

| Path | Purpose |
| --- | --- |
| `tools/iso_inspect.py` | Read-only ISO9660/PARAM.SFO/executable-magic inspector; emits names, sizes, offsets, SHA-256 only |
| `tests/test_iso_inspect.py` | Tests on a synthetic image (no game data) |
| `config/type0_expected.toml` | Identities; hashes stay empty until measured |
| `docs/DISC_AUDIT.md` | Combined-ISO findings (pending the image) |
| `docs/TRANSLATION_AUDIT.md`, `docs/EXECUTABLE_AUDIT.md` | Pending the image and a prepared ELF |
| `docs/MILESTONE1_REPORT.md` | Completed / missing / next steps |
| `generated/`, `game/`, `analysis/`, `progress/` | Local only; git-ignored |

Run the tool: `python3 tools/iso_inspect.py IMAGE.iso --json out.json --markdown out.md`
Run the tests: `python3 -m unittest discover -s tests -v`

Never commit the ISO, a decrypted EBOOT, or generated C++.
