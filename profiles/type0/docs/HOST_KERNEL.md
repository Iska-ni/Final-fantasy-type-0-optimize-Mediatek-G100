# Host kernel layer (milestone 2, first pieces)

Code: `profiles/type0/host/kernel/`. Tests: `profiles/type0/tests/host/host_tests.cpp` (synthetic data only).

## Scheduler (`scheduler.hpp/.cpp`)
Pure logic: threads, a priority ready queue, virtual time, delay, sleep/wakeup with a wakeup counter, and counting semaphores with timeouts. It holds no CPU state; a driver keeps one CPU context per thread, asks `dispatch()` who runs, runs it until a kernel call, and applies the result. Blocking calls return `{blocked, value}`; the value a blocked call finally returns is delivered with `take_resume_value()`.

Rules implemented (assumptions, not verified against hardware): lower priority number wins; equal priority is first come first served; a woken higher-priority thread preempts the running one at the next kernel call or slice boundary; a preempted thread goes to the head of its queue and a yielding one to the tail; semaphore waiters are served strictly first in, first out (a large request at the head blocks later small ones); time is virtual microseconds supplied by the driver.

Tested (9 scenario checks, and two deliberate code breakages were caught by them): priority and FIFO order, yield and round robin, delay and idle time jump, semaphore block/signal/preemption, timeouts, delete releasing waiters, sleep/wakeup counting, strict FIFO semaphore needs.

Also implemented since: mutexes (recursive or not, with ownership hand-off to the first waiter and timeouts) and event flags (AND/OR waits, clear modes, timeouts, pattern returned to the waiter). The wait-mode bit values (0x01 any, 0x10 clear all, 0x20 clear waited bits) and the lightweight-mutex attribute bit (0x200 recursive) are written from memory and unverified. Tests grew to 11 scenario checks; breaking the AND/OR logic or the mutex hand-off each makes them fail.

Not implemented yet: message boxes and pipes, callbacks, thread suspend/resume, priority changes, real PSP error codes. The error constants in `kernel_errors.hpp` were written from memory and are marked unverified.

## Disc image (`disc_image.hpp/.cpp`)
Read-only ISO9660 over an abstract `ByteSource` (a plain file now; an Android file descriptor later). 64-bit offsets throughout. It gives the game's two disc views: `find()` returns a file's start sector and size (the sector is what the game needs from its file lookup), `read_file()` reads bytes inside a file, and `read_sectors()` serves the raw `umd1:` device in 2048-byte sectors.

Tested: nested paths, case-insensitive lookup with the `disc0:` prefix, a size above 2 GiB, reads across sector boundaries and clamped at the file end, CSO/non-ISO rejection, and sector reads at about 5 GiB into a virtual 6 GiB image (each sector carries its own number, so 32-bit truncation is detected).

Not covered: multi-extent files, the Joliet/Rock Ridge extensions, `sceIoDread`, and any mapping of `disc0:` paths that the real PSP does differently from plain ISO9660.

## Wired into `boot_trace` (run 3)
The boot trace tool now schedules the game's threads with this scheduler instead of running them one after another. Result on the real EBOOT: the same first raw-disc read (sector 74,640 with the placeholder start sector, 1 sector) is reached after 406 import calls, 72 distinct imports, about 1.27 million interpreted instructions and 5,485 microseconds of virtual time. An earlier sequential run needed thousands of polling calls to get there, so the scheduler removes the polling noise.

Findings that only the scheduler could show: the game's **"AUDIO MIXER THREAD"** (priority 16, highest of the game threads) loops forever mixing 512-sample buffers (`sceSasCore:0x50A14DFC`) and handing them to `sceAudio:0x2D53F36E`. If that call returns at once, the mixer starves every other thread. It must block for the time the buffer takes to play. The trace models it as 512 samples at 44.1 kHz = 11,610 microseconds, which is an inference, not a verified value.

## GE analyzer (`host/gpu/ge_analyzer.hpp/.cpp`)
Reads graphics-engine command lists and reports what they would draw; it does not render. It tracks the register state, follows JUMP commands and the cached/uncached address mirrors, honours the stall pointer, counts frames at FINISH commands, and records every PRIM draw with its primitive type, count, vertex type, vertex address, texture state and a decoded first vertices (position, colour, texture coordinates). It keeps per-second statistics and a few sample frames.

Tested (synthetic list with a jump, mirrored stall address, vertices in memory): the vertex size and decoding, JUMP following, stall handling, per-second statistics, clear and texture state capture. Breaking either the JUMP handling or the address-mirror folding makes tests fail. All command numbers are from memory of the GE command set and unverified as a whole; the ones used were cross-checked against the game's own lists.

Unverified details: the exact bit layouts of the primitive-type and vertex-type parameters beyond what the captured lists confirmed, the texture format numbering, and everything not listed above. Not covered: bezier/spline patches, index-buffer decoding, call/return, bounding-box commands.

## Software renderer (`host/gpu/ge_soft_renderer.hpp/.cpp`)
A deliberately small CPU renderer for the 2D draws seen so far, used to look at what the game shows (PNG screenshots) and as a prototype of the state-to-draw mapping the Vulkan renderer needs. It handles through-mode sprites and triangles, 16-bit/float positions, texture coordinates in texels, 8888/565/5551/4444 colours, direct and 4/8/16/32-bit palette textures with their palette formats, modulate/replace texture functions, scissor, alpha test, and blending with the usual source/destination factors. It decodes swizzled textures (16-byte x 8-row blocks; the layout is from memory and is only confirmed once real game text renders readably) and counts what it skips or approximates (3D-transformed draws, indexed vertices, DXT, other blend operations). It is not a PSP GPU emulator.

Tested with hand-built scenes (clear, palette sprite with alpha test and blend, 50% blend, triangle coverage, PNG validity checked with Python's zlib); breaking the nibble order of 4-bit textures makes tests fail. Checked on real data: frame 3 of the game renders as a black screen with "Now Loading" fading in at the bottom right, matching what the draw analysis predicted.

## Real ISO mode in `boot_trace`
`boot_trace ... --iso image.iso` serves `disc0:` lookups and reads and the raw `umd0:/umd1:` device from the real image through `DiscImage` (file stat returns the real start sector; raw seeks and reads use 2048-byte sectors, an assumption). Checked here only against a small synthetic image built from `yellow.fsd` plus a stand-in package: the game looked up the package (start sector 131), sought to 206 = 131 + 75 and read one sector, which was served from the image. With that stand-in data the game then faulted while parsing it (a thread "CDevSd StreamHandler" had started), which is expected with garbage. The next step is running it on the phone against the real ISO.

## What the runtime still needs (from the trace)
Lightweight mutexes (the unnamed `Kernel_Library` pair), callbacks, event flags, the memory pools, the GE and display libraries, audio with real timing, the UMD status/wait calls, controller input, and the actual file-system HLE on top of `DiscImage`. None of it runs generated code yet: everything so far executes on the interpreter.
