# Headless boot trace (first results)

Tool: `profiles/type0/tools/boot_trace.cpp`. It loads the EBOOT in the framework interpreter (no generated code), answers every import with a small fake kernel, and records what the game asks for, in order. x86-64 container, interpreter only; no real PSP semantics, timing or threads. Output holds import names, arguments and ASCII strings, never code.

## What the game does first (measured)
Run 2 mounts the real `yellow.fsd` (224,148 bytes; the file itself is not committed) and a size-only `yellow.pkg`.

1. `module_start` (entry 0x08AC17BC) runs about 60 instructions: `sceKernelSetCompiledSdkVersion603_605(0x06030510)`, `sceKernelSetCompilerVersion(0x00040004)`, then creates thread **"user_main"** (entry 0x08AC190C, priority 32, 128 KiB stack) and starts it.
2. `user_main` creates one memory pool, **"SQEX memory pool"**: 1 block of **18,845,696 bytes** (0x011F9000, about 18.0 MiB). It queries the pool and prints a status line (`name:SQEX memory pool size:56 blocksize:18845696 ...`), which confirms the status struct layout the game reads (size +0, name +4, block size +40, block count +44, free blocks +48).
3. Creates semaphores ("SQEX memory manager semaphore", "SQEX VOLATILE MEMORY MANAGER SEMA", ...), a 163,840-byte "UserSbrk" block, and calls `sceKernelGetModuleIdByAddress` with its own entry address.
4. Calls `ThreadManForUser:0x19CFF145` repeatedly with (pointer, pointer to a name, 0x300, 0): looks like lightweight-mutex creation (unverified, the NID is unnamed). `Kernel_Library:0x1FC64E09` and `0x15B6446B` are then called 11 times each in pairs, which looks like lock/unlock (unverified).
5. Graphics start-up via the GE library, libgu-style: `sceGeEdramGetAddr`, event flag "SceGuSignal", `sceGeSetCallback`, `sceGeListEnQueue/ListSync/DrawSync`; interrupt hookup (`sceKernelRegisterSubIntrHandler`, `EnableSubIntr`); `sceDisplaySetFrameBuf(0, 480, 1, 1)`.
6. Callbacks: "SQEX POWER CALLBACK", "SQEX EXIT GAME CALLBACK", "MemoryStickCallBack" (`sceIoDevctl("fatms0:", 0x02415821, ...)`), "SQEX UMD CALLBACK" (`sceUmdRegisterUMDCallBack`), `sceUmdCheckMedium`, `sceUmdActivate(1, "disc0:")`.
7. Starts **"SQEX FILE READING THREAD"** (priority 24, 72 KiB stack) and two more semaphores.
8. Disc access pattern, repeated for every file: wait for the drive (`sceUmdUser:0x56202973`, status mask 0x20, timeout 1,000,000 microseconds), then open. For `yellow.fsd`: `sceIoGetstat`, `sceIoOpen`, **one `sceIoRead` of the whole file** (224,148 bytes), then two unnamed `IoFileMgrForUser` calls (0xFF5940B6, 0x35DBD746) that look like an asynchronous close followed by a wait (unverified).
9. For `yellow.pkg`: `sceIoGetstat` (size 3,152,795,648), then it opens the raw device **`umd1:`** and does `sceIoLseek` + `sceIoRead` there. **Controlled experiment:** the fake kernel reported a placeholder start sector (first private word of the stat struct) of 74,565. The game then sought to **74,640 = 74,565 + 75** and read 1 unit. So the game (a) takes the file's start sector from the stat struct and (b) addresses the raw disc in **sectors** (seek in sectors, read count 1). The first request is sector 75 of the package (byte offset 153,600). The trace halts at this read because the package data is not available here.
10. Before that read the game had also: loaded 4 modules with `sceUtilityLoadModule`, set the clock (`scePowerSetClockFrequency630`), reserved 4 audio channels and initialised SAS (`__sceSasInit` and others), called `sceAtrac3plus:0x132F1ECA`, `sceMpegInit`, `sceCtrlSetSamplingCycle/Mode`, and created 6 threads in total.

Totals of run 2: 4,423 import calls, 71 distinct imports of 341, about 1.3 million interpreted instructions. `user_main` ends up polling with `sceKernelDelayThreadCB` while waiting for the file thread, which is waiting for data.

## Run 3: real scheduler instead of the fake thread handling
With the tested scheduler in `host/kernel` driving the threads (see `HOST_KERNEL.md`), the trace reaches the same raw-disc read (sector 74,640, 1 sector) after only 406 import calls, 72 distinct imports, about 1.27 million instructions and 5,485 microseconds of virtual time. Without audio pacing the new thread "AUDIO MIXER THREAD" spins and starves the others, which is why audio output has to block. Threads that now appear: user_main (priority 32), "SQEX FILE READING THREAD" (24), "AUDIO MIXER THREAD" (16, entry 0x08B54DC4, 32 KiB stack).

## Run 4: real-ISO mode, mutexes, event flags
The tool now also treats the unnamed lightweight-mutex calls (create `ThreadManForUser:0x19CFF145`, lock `Kernel_Library:0x1FC64E09`, unlock `Kernel_Library:0x15B6446B`) as mutex operations (identification unverified, based on argument patterns and the lock/unlock pairing) and runs event flags through the scheduler. Against a synthetic ISO it reaches the same raw read and then starts a thread "CDevSd StreamHandler". Running it against the real ISO on a phone is the way to see how far the real data takes the boot.

## Run 5: correction and the thread-argument bug
An earlier note said the game crashed in thread "CDevSd StreamHandler" because the stand-in package data was garbage. **That was wrong.** The first real-ISO run on a phone produced exactly the same numbers and the same fault address as the stand-in run, so the fault did not depend on the data. The real cause was a bug in the trace driver: `sceKernelStartThread(thread, 4, argp)` was passed a pointer into the starting thread's stack, which had changed by the time the new thread ran. The PSP kernel copies the argument block when the thread is started; the driver now does the same (the new thread receives a copy on its own stack).

With that fixed, the three "CDevSd" threads (StreamHandler, VSYNCHandler, MSECHandler) run, `ThreadManForUser:0x6D212BAC` (arguments: id, 1, no timeout, paired with `sceKernelSignalSema`) is handled as a semaphore wait (identification unverified), and "SQEX FILE READING THREAD" streams from the raw `umd1:` device: it waits for the drive (`sceUmdUser:0x56202973`), seeks, and reads 132 sectors (0x84) at a time. Against the 4 MiB stand-in file it runs past the end of the data and loops, which says nothing about the real image.

## Run 6: first run against the real ISO (on the phone)
Result: 30,967 import calls, 87 distinct imports (of 341), about 18.8 million interpreted instructions, 473 ms of virtual time.

Measured from the image: `yellow.fsd` starts at sector 2872 (224,148 bytes) and `yellow.pkg` at sector 2982 (3,152,795,648 bytes). The game read the index, then streamed the package through the raw `umd1:` device with 26 seeks and 27 reads, then moved on:
- `sceUtilityLoadModule` with ids 0x300, 0x301, 0x302 and 0x303 (four modules; they are probably the AV modules, unverified);
- `scePowerSetClockFrequency630(333, 333, 166)`: the game asks for a 333 MHz CPU clock and a 166 MHz bus;
- audio, SAS, Atrac3plus and MPEG initialisation, controller sampling set-up, `sceKernelSetGPO`;
- 31 waits for the display refresh (`sceDisplay:0x984C27E7`), 30 `sceKernelPowerTick` calls, then it released and re-created its graphics state (`sceGeUnsetCallback`, `sceDisplaySetMode`, two `sceGeListUpdateStallAddr`) and read the controller once, which is the start of its frame loop.

It stopped because `user_main` called `sceDisplay:0x46F186C3` 20,000 times: that call is almost certainly the per-frame wait for the display refresh, and the fake kernel returned from it instantly. The newer tool blocks it until the next 60 Hz refresh (assumed period 16,667 microseconds; both NIDs unverified).

Unnamed NIDs hit so far (18): `ThreadManForUser:0xD8199E4C`, `0x19CFF145`, `0x17C1684E`, `0x6D212BAC`, `0x6652B8CA`; `Kernel_Library:0x1FC64E09`, `0x15B6446B`; `sceDisplay:0x46F186C3`, `0x984C27E7`; `sceUmdUser:0x4A9E5E29`, `0x56202973`; `IoFileMgrForUser:0xFF5940B6`, `0x35DBD746`; `scePower:0x34F9C463`; `sceAudio:0x01562BA3`, `0x2D53F36E`; `sceAtrac3plus:0x132F1ECA`; `sceSasCore:0x50A14DFC`.

The tool now also logs the first 60 calls of every import, captures GE command lists (counts of command numbers per list; lists are never executed), and answers controller reads with a neutral state.

## Run 7: second real-ISO run (232 virtual seconds) and interrupt delivery
The run reached 104,678 import calls, 232 virtual seconds and 26.9 million instructions. The game spent almost all that time in a 60 Hz loop (13,880 refresh waits) while submitting only 4 GE lists, so it was waiting for something the fake kernel never delivered. (The 20,000-call "stuck" note was a false alarm: the audio mixer legitimately loops every 11.6 ms; 20,000 iterations is exactly 232 seconds. The detector now ignores loops that make virtual time pass.)

Measured facts from the calls:
- `sceDisplaySetMode(0, 480, 272, ...)`: the screen mode is **480 x 272**.
- The game initialises its graphics library twice (at 1.5 ms and again at about 0.98 s after a shutdown: `sceGeDrawSync`, `sceKernelDeleteEventFlag`, `sceGeUnsetCallback`), each time creating an event flag "SceGuSignal" and registering GE callbacks.
- First GE list (212 commands, each command number once) looks like state initialisation. The frame list (129 words) contains, by command number, 12 + 12 + 16 + 12 words of commands 0x3B, 0x3D, 0x3F and 0x41, which match the sizes of world, view, projection and texture-generation matrix uploads (3x4, 3x4, 4x4, 3x4) if those command numbers are what I remember; plus 0x9C, 0x9D and 0xD2 (probably frame-buffer address, width and pixel format) and 0xD6, 0xD7. A 5-word list holds an END and a FINISH command. Command numbers are from memory of the GE command set and unverified, but the matrix-size match is strong evidence.
- The game registers a **vblank interrupt handler** (`sceKernelRegisterSubIntrHandler(0x1E, 0, 0x0889B2B0, 0)`, later replaced by 0x08808EC4) and GE callbacks (finish handler at 0x08B9FE4C, argument 0x08BFA930). The fake kernel did not call any of them.

The tool now delivers them: every 16,667 us each enabled vblank handler runs as a short top-priority thread, and a FINISH (or SIGNAL) command in a captured list runs the registered finish (or signal) callback. Argument roles are assumptions. On the stand-in ISO the vblank handler (real game code) ran and itself called `sceGeDrawSync`, `sceKernelDcacheWritebackAll` and `sceKernelCpuSuspendIntr`.

The report now also prints every thread's final state (what it waits on), the callbacks that ran, and honours `--seconds N` (virtual time limit, default 20).

## Run 8: the game starts drawing (virtual time 0.45 s)
With vblank and GE-callback delivery the third real-ISO run stopped after 450 ms of virtual time, 10,932 import calls and 17.8 million instructions. The stop was a bug in the trace tool (every short-lived handler thread leaked a 16 KB stack until the 24 MB user memory was exhausted; stacks are now reused, checked: 14 handler runs used 2 stacks).

What it showed before stopping: **the game submitted a graphics list on every refresh** (27 frames in 0.45 s, one FINISH each, so 60 per second). Every frame list was the same size: an empty enqueue, an update to 106 words, then 2 more words (END and FINISH). Per frame the command counts include 2 PRIM commands (0x04), 1 JUMP-like command (0x08) and several vertex/base-address commands; the lists were identical from frame to frame, so the screen content was static (a loading or logo screen, not yet identified). Command numbers are from memory of the GE command set. The tool now dumps up to three full lists (command and parameter per word) so the content can be decoded.

## Run 9: 30 virtual seconds on the real ISO, and the first decoded frames
The 30-second run completed cleanly: 523,027 import calls, 91 distinct imports, 330 million instructions, no fault. The game ran at 30 frames per second (it waits for two refreshes per frame: 1739 refresh waits for 870 controller reads and about 930 display flips), sending about 280 graphics list updates per frame (243,208 updates, each with a cache write-back). It made no disc reads after start-up, so it is probably on a title or logo screen waiting for a button press that the fake controller never sends. An unnamed call made once per frame, `sceDisplay:0xEEDA2E54`, is probably "get the current frame buffer" (unverified).

The first frames (decoded by the new analyzer, identical on the real and the stand-in ISO because they happen before any data is read): each frame has two draws, (1) a clear: a sprite from (0,0) to (480,272) in transparent black, and (2) a textured sprite pair using a 4-bit indexed texture, 128 x 32, drawn as a 98 x 22 pixel image at (377,248) in the bottom-right corner with vertex alpha rising 12, 25, 38 on successive frames: a fade-in of a small graphic. The real run's per-second table and sample frames at frames 30, 100, 300, 500 and 800 will show how the content changes.

## Run 10: what the game draws while it waits (real ISO, 30 virtual seconds)
From second 2 on every second is identical: 30 frames, 8,400 draws (280 per frame: 268 sprites and 12 triangles), 25,440 vertices, 6 distinct textures. Sample frames 100, 300, 500 and 800 differ in only one draw (a moving translucent sprite), so this is a **static screen with a small animation**, waiting for input. The content: a clear, a few gradient bars (textured triangles, 128 x 128 palette texture, alpha 0 to 255), an animated translucent sprite (256 x 256 4-bit palette texture, colour 100,220,240 at alpha 64) and about 260 text glyphs (12 x 12 pixel sprites from a 512 x 512 4-bit palette texture, arranged along a line at y = 87 to 99 starting at x = 70).

Everything seen is 2D: "through" mode vertices (type 0x80011E: 16-bit texture coordinates, 8888 colours, 16-bit positions; 0x80011C and 0x800114 for untextured quads), sprites and triangles, 4-bit and 8-bit palette textures (palette formats 8888 and 4444/5551 style), alpha blending. No 3D transform, lighting or depth use yet. Textures live in main RAM (0x09C3A220, 0x09D260B0, 0x09D360F0, 0x08BC6680). Frame buffer 480 x 272 at pixel format 3 (32 bit), plus a 16-bit format 1 buffer during set-up.

The tool now accepts scripted button presses (`--press start@5`, `--press cross@10:300` = name@seconds[:milliseconds]; button bit values are from memory) so that the game can be taken past this screen, and prints the distinct combinations of draw-state registers.

## Run 11: scripted button presses did not move the game
With START and CROSS pressed alternately at 5, 10, 15, 20, 25 and 30 seconds, 45 virtual seconds produced exactly the same frame statistics as before (30 frames per second, 8,400 draws per second, 6 textures, from second 2 to 44). So either the screen does not wait for those buttons, or something in the fake kernel keeps it there (for example the memory-stick status call, whose output is not filled in, or the assumed button bit values). Instead of guessing, the tool can now render frames to PNG (`--screenshot FRAME:file.png`) so the screen can be read.

## Run 12: the first screenshots from the real ISO
Three frames rendered by the tool on the phone: frame 3 is black with "Now Loading" fading in at the bottom right; frame 60 is black (apparently in a fade); frame 200 (the static screen) is a dark screen with a block of five lines of white text (one passage in red), a diagonal textured panel at the left edge, horizontal gradient bars and a small text item near the bottom centre. The text glyphs were scrambled because the renderer did not yet decode swizzled textures: the state shows the swizzle flag (command 0xC2) set on the glyph draws, and 90,678 draws were reported as undecoded. Swizzle decoding was added afterwards; whether the layout is right is confirmed only when the next screenshot shows readable text.

## Run 13: the text is readable; the screen is an autosave notice
With swizzled textures decoded, frames 120, 200 and 300 of the real run all show the same screen: a dark background, five lines of Indonesian text explaining the autosave feature (do not remove the storage media or switch off the power while the Memory Stick indicator blinks; autosave records play time and other information in System Data; story progress is **not** saved automatically; a translator credit "Translate by- Hyuse Kyotaka"), and a highlighted "Oke" button at the bottom. Readable text confirms the swizzle layout used by the renderer (16-byte x 8-row blocks) for the textures involved. **The image is therefore an Indonesian translation.**

The game was waiting for a confirm button. This is a Japanese-region title, where circle is normally confirm; the earlier scripted presses used START and CROSS only. Circle has not been tried yet (bit value 0x2000, from memory). The game reads the controller with a request for 6 samples per call, and the tool answers with 1.

## Run 14: circle works; the next screen is a memory-stick check
Pressing circle (0x2000) moved the game off the autosave notice. Frames 250 to 1100 of the next run all show a new screen with the text "Media simpan belum dipasang." (storage media not inserted) and two choices, "Coba lagi" (try again, highlighted) and "Lanjutkan tanpa memuat" (continue without loading). Each circle press retried the check: the game called `sceIoDevctl("fatms0:", 0x02425823, ...)` about once per press. At start-up it had called the same device with 0x02415821 and a 4-byte input (looks like registering a callback for the memory-stick insert/eject callback "MemoryStickCallBack" it had just created).

The game's code after the retry call (0x08841A0C onward) branches on a negative result, then loads the 32-bit value from the output buffer and tests whether it equals 1. The fake kernel left the output untouched. The tool now answers command 0x02425823 on `fatms0:` with success and 1 written to the output, and logs every `sceIoDevctl` with its arguments. The command names are not verified; the answer is justified by the game's own check.

What is still unknown is what the game does next with the memory stick (probably it looks for save data under `ms0:`, which the fake kernel does not provide).

## Run 15: logos reached; movie set-up fails because of a fake-kernel bug
Screenshots from the real run (virtual time, 30 frames per second): frame 250 (about 8 s) is the English anti-piracy WARNING screen; frame 400 (13 s) the SQUARE ENIX logo; frame 550 (18 s) the FABULA NOVA CRYSTALLIS FINAL FANTASY logo; frames 700 to 1150 (23 to 38 s) are black. Timeline from the trace: at 5.07 s and 5.24 s the game starts the save-data utility twice (the fake kernel answers "nothing running" and the game carries on); it sets up movie playback at 19.5 s (`sceMpegQueryMemSize`, `sceMpegRingbufferQueryMemSize`, `sceMpegRingbufferConstruct`, `sceMpegCreate`, `sceMpegMallocAvcEsBuf`, `sceMpegQueryAtracEsSize`); then from 21 s there is one untextured draw per frame and no more movie calls.

The code after `sceMpegQueryAtracEsSize` (return address 0x08849428) allocates several buffers with the game's own allocator and jumps to a clean-up path whenever an allocation returns 0; the next import it would call is `sceMpegInitAu`, which never appears. The fake kernel returned 0 for the three MPEG size queries, so the game asked for 0-byte buffers. The tool now answers those queries with non-zero values from memory of the movie library (0x10000, packets x 2104, 2112 and 8192; none verified). Whether this was the whole story is confirmed only if `sceMpegInitAu` appears in the next run.

New diagnostics in the tool: per-thread program-counter hot spots per 5-second window, the busiest imports per window, and a scan of each thread's stack for return addresses (the call chain at the stall).

## Run 16: movie set-up passes; the movie streaming thread waits for a callback that never came
After the MPEG size fix, `sceMpegInitAu` appears (twice), the game creates three movie threads ("SQEXTEC Movie Streaming", "Movie Decode", "Movie AudioOutput") and a few semaphores, and starts only the streaming thread. All six screenshots (frames 650 to 1400, about 21 to 47 s) are black. From 25 s on `user_main` only waits for refreshes (300 per 5 s) and the streaming thread wakes every 13 ms (`sceKernelDelayThreadCB(13000)`) without doing anything else.

What the code says (EBOOT disassembly): the streaming thread's loop (routine at 0x08848124) takes the movie object (pointer stored at 0x08BC6200), sets its flags to 4, then repeats: ask a readiness routine (0x088491A4) about the object's media kind (field at +324); if ready call `sceIoOpen(path at +328, 1, 0x1FF)`, otherwise sleep 13 ms. For media kind 1 the readiness routine returns ready only when **bit 0x20 of a game flag word (0x08BC62A8) is set**; for kind 2 it asks `sceIoDevctl("fatms0:", 0x02425823)` (the memory-stick presence query already answered). The flag bit is set by the game's **UMD callback** (created as "SQEX UMD CALLBACK", function 0x0885CE5C): given a status with bit 2 (present) and 0x20 (ready) it calls `sceUmdCheckMedium` and `sceUmdGetErrorStat` and then ORs 0x20 into the flag. The fake kernel never ran any callback, so the flag stayed 0 and the streaming thread never reached `sceIoOpen`. The memory-stick callback (0x088090F0) likewise needs a non-zero argument and status bit 1 (inserted).

The tool now runs both callbacks once, right after they are registered (UMD: status 0x32 as the first status argument value the callback tests; memory stick: status 1; argument order and timing unverified), and has `--peek ADDR` to print guest memory words at the end of the run. On the stand-in ISO the flag word becomes 0x21 as predicted. Whether this unblocks the movie is confirmed only by the next real run (look for `sceIoOpen` calls after 19 s).

## What this means for the runtime
- It needs a real **thread scheduler** with priorities, semaphores, lightweight mutexes, event flags, sleep/wake (`sceKernelSleepThreadCB`), delay, and callbacks (power, exit, memory stick, UMD).
- It needs **file I/O to the user's ISO**: `disc0:` paths with `sceIoGetstat` returning the file's **real start sector**, plus the **raw `umd1:` device** with sector-unit seeks and reads (the package is read this way), offsets above 2 GiB, all served from the picked file.
- It needs the **GE and display** libraries (the game uses libgu-style command lists), plus UMD drive-status calls and a status/callback model.
- Memory: the game takes an 18.0 MiB pool at start-up, so with the 4.6 MiB image the user memory is nearly full. The runtime must provide about 24 MiB of user RAM and honour the allocation order.
- No unsupported instruction (VFPU or other) was hit before the disc loop.

## Unnamed NIDs hit so far (13, need verified names)
`ThreadManForUser:0xD8199E4C` (pool status query), `ThreadManForUser:0x19CFF145`, `ThreadManForUser:0x17C1684E`, `Kernel_Library:0x1FC64E09`, `Kernel_Library:0x15B6446B`, `sceDisplay:0x46F186C3`, `sceUmdUser:0x4A9E5E29`, `sceUmdUser:0x56202973`, `IoFileMgrForUser:0xFF5940B6`, `IoFileMgrForUser:0x35DBD746`, `scePower:0x34F9C463`, `sceAudio:0x01562BA3`, `sceAtrac3plus:0x132F1ECA`.

## What the fake kernel invented (nothing below is verified PSP behaviour)
Thread ids and stacks from a private heap; threads run one at a time to completion with no preemption; blocking calls return success immediately; all `sceKernelCreate*` return fresh ids; `$k0` given a zeroed 256-byte block per thread (the game stores through it); `sceKernelTotalFreeMemSize` reports 16 MiB; a fake clock; `sceUmdGetDriveStat` returns 0x32 (assumed present/ready); unknown disc paths fail with 0x80010002; the pool status struct layout; the stat struct layout (mode at +0, 64-bit size at +8, start sector at +0x40); `sceIoLseek` argument layout; raw `umd` devices open but cannot be read.

## Next
- Feed real package data. The first requests are at sector 75 of `yellow.pkg` and the game will then follow the index. To see more of the boot, the real sector numbers of `yellow.pkg` in the ISO and the data of the first few megabytes are needed.
- Or stop tracing and build the runtime pieces already proven necessary (threads, file/raw-disc layer, GE/display), then boot the real code.
