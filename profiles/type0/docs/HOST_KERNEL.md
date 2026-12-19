# Host kernel layer (milestone 2, first pieces)

Code: `profiles/type0/host/kernel/`. Tests: `profiles/type0/tests/host/host_tests.cpp` (synthetic data only).

## Scheduler (`scheduler.hpp/.cpp`)
Pure logic: threads, a priority ready queue, virtual time, delay, sleep/wakeup with a wakeup counter, and counting semaphores with timeouts. It holds no CPU state; a driver keeps one CPU context per thread, asks `dispatch()` who runs, runs it until a kernel call, and applies the result. Blocking calls return `{blocked, value}`; the value a blocked call finally returns is delivered with `take_resume_value()`.

Rules implemented (assumptions, not verified against hardware): lower priority number wins; equal priority is first come first served; a woken higher-priority thread preempts the running one at the next kernel call or slice boundary; a preempted thread goes to the head of its queue and a yielding one to the tail; semaphore waiters are served strictly first in, first out (a large request at the head blocks later small ones); time is virtual microseconds supplied by the driver.

Tested (9 scenario checks, and two deliberate code breakages were caught by them): priority and FIFO order, yield and round robin, delay and idle time jump, semaphore block/signal/preemption, timeouts, delete releasing waiters, sleep/wakeup counting, strict FIFO semaphore needs.

Not implemented yet: event flags, lightweight mutexes, mutexes, message boxes and pipes, callbacks, thread suspend/resume, priority changes, real PSP error codes. The error constants in `kernel_errors.hpp` were written from memory and are marked unverified.

## Disc image (`disc_image.hpp/.cpp`)
Read-only ISO9660 over an abstract `ByteSource` (a plain file now; an Android file descriptor later). 64-bit offsets throughout. It gives the game's two disc views: `find()` returns a file's start sector and size (the sector is what the game needs from its file lookup), `read_file()` reads bytes inside a file, and `read_sectors()` serves the raw `umd1:` device in 2048-byte sectors.

Tested: nested paths, case-insensitive lookup with the `disc0:` prefix, a size above 2 GiB, reads across sector boundaries and clamped at the file end, CSO/non-ISO rejection, and sector reads at about 5 GiB into a virtual 6 GiB image (each sector carries its own number, so 32-bit truncation is detected).

Not covered: multi-extent files, the Joliet/Rock Ridge extensions, `sceIoDread`, and any mapping of `disc0:` paths that the real PSP does differently from plain ISO9660.

## Wired into `boot_trace` (run 3)
The boot trace tool now schedules the game's threads with this scheduler instead of running them one after another. Result on the real EBOOT: the same first raw-disc read (sector 74,640 with the placeholder start sector, 1 sector) is reached after 406 import calls, 72 distinct imports, about 1.27 million interpreted instructions and 5,485 microseconds of virtual time. An earlier sequential run needed thousands of polling calls to get there, so the scheduler removes the polling noise.

Findings that only the scheduler could show: the game's **"AUDIO MIXER THREAD"** (priority 16, highest of the game threads) loops forever mixing 512-sample buffers (`sceSasCore:0x50A14DFC`) and handing them to `sceAudio:0x2D53F36E`. If that call returns at once, the mixer starves every other thread. It must block for the time the buffer takes to play. The trace models it as 512 samples at 44.1 kHz = 11,610 microseconds, which is an inference, not a verified value.

## What the runtime still needs (from the trace)
Lightweight mutexes (the unnamed `Kernel_Library` pair), callbacks, event flags, the memory pools, the GE and display libraries, audio with real timing, the UMD status/wait calls, controller input, and the actual file-system HLE on top of `DiscImage`. None of it runs generated code yet: everything so far executes on the interpreter.
