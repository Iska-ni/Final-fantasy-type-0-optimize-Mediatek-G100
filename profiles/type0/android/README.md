# Type-0 Android shell

What it is: an APK with a Vulkan surface, an ISO picker (the ISO is read in place, never copied or packed),
ISO probing (volume, PARAM.SFO, executable magic) and logging. **It does not run the game**: the recompiled
game code is not part of it.

## Logs: /storage/emulated/0/fftype0
| Folder | Written when |
| --- | --- |
| `logs/session-*.log` | every session (Java + native lines, flushed per line) |
| `crash/` | uncaught Java exception, or fatal native signal (SIGSEGV/SIGABRT/SIGBUS/SIGILL/SIGFPE/...) |
| `render/` | Vulkan call fails (result code, stage, device/driver report) |
| `blackscreen/` | surface up and renderer "running" but zero frames presented for 5 s |
| `stuck/` | render loop makes no progress for 5 s, or the UI thread does not respond for 5 s (thread dumps) |
| `iso-info.txt`, `iso-files.txt` | result of probing the selected ISO (names, sizes, ids only) |

Android 11+ needs "All files access": tap **Grant storage access** and enable it. Until then logs go to the
app-private folder (`Android/data/app.type0.shell/files/fftype0`) and the screen says so.
Use **Test Java crash** / **Test native crash** once to confirm reports appear.

Caveats: native crash backtraces are best effort; a hard hang of the whole process cannot be reported from inside
it, only noticed on the next start ("previous session did not end cleanly").
