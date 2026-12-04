# ld-timewarp — user-space time dilation for Linux processes

**中文说明: [README.zh-CN.md](README.zh-CN.md)**

[![build](https://github.com/yuukimasato/ld-timewarp/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/yuukimasato/ld-timewarp/actions/workflows/build.yml)
[![release](https://github.com/yuukimasato/ld-timewarp/actions/workflows/release.yml/badge.svg)](https://github.com/yuukimasato/ld-timewarp/actions/workflows/release.yml)
[![latest release](https://img.shields.io/github/v/release/yuukimasato/ld-timewarp.svg)](https://github.com/yuukimasato/ld-timewarp/releases)
[![license](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)


`ld-timewarp` is a small `LD_PRELOAD` library that changes **how a program
perceives time**: its clock reads return a virtual time, and its sleeps / waits
are shortened (or lengthened) by the same factor.

- `TIMEWARP_SCALE=10` → the process thinks 1 second passed while only ~100 ms did
- `TIMEWARP_SCALE=0.5` → the process thinks 1 second passed while ~2 seconds did

Both the *clock reads* and the *wait durations* are scaled together, so the
process keeps a consistent internal timeline while real time is compressed or
stretched. This is the same idea as game "speed hacks", but implemented in user
space (no kernel module, no ptrace).

## Features

- Scales `CLOCK_MONOTONIC` / `CLOCK_BOOTTIME` reads and all common waits
- Optional scaling of `CLOCK_REALTIME` (off by default — see caveats)
- Covers both relative sleeps and absolute timeouts:
  `nanosleep`, `clock_nanosleep`, `sleep`, `usleep`, `poll`/`ppoll`,
  `epoll_wait`/`epoll_pwait`, `select`/`pselect`, `timerfd_settime`,
  `pthread_cond_timedwait`, `sem_timedwait`
- Runtime scale changes through a control file — no restart needed
- Works with dynamically linked binaries (including Electron/Chromium apps)
- No root, no modules: `LD_PRELOAD` only

## Build

```bash
make            # builds libtimewarp.so and examples/timesleep
make test       # runs the smoke tests
```

Requires a C compiler and glibc. Tested on Linux x86_64 (glibc 2.41).

## Usage

Directly:

```bash
LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=10 ./your_program
```

Or with the helper script:

```bash
scripts/timewarp 10 -- ./your_program
scripts/timewarp -r 10 -- ./your_program     # also scale wall-clock time
scripts/timewarp -c /tmp/scale 10 -- ./your_program
```

Demo:

```bash
$ ./examples/timesleep 100
ticks=100 perceived=1.005s (10.05 ms/tick)          # real ~1.0 s

$ LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=10 ./examples/timesleep 100
ticks=100 perceived=1.052s (10.52 ms/tick)          # perceived still ~1 s,
                                                    # but real only ~107 ms
```

Measure the real time yourself (e.g. `time`, or `date +%s%N` around the run).

### Environment variables

| Variable | Meaning |
|---|---|
| `TIMEWARP_SCALE` | Initial scale, default `1.0`; `>1` faster, `<1` slower; clamped to `0.01..1000` |
| `TIMEWARP_SCALE_REALTIME=1` | Also scale `CLOCK_REALTIME` (wall clock). Off by default |
| `TIMEWARP_CTL=/path/file` | Control file: its numeric content replaces the scale at runtime (polled every 0.5 s per process) |
| `TIMEWARP_LOG=/path/file` | Append one line per load: pid, comm, scale, realtime flag |
| `TIMEWARP_SKIP_CHROMIUM=1` | Do not scale Chromium/Electron helper processes (`--type=...`) |

### Runtime control

```bash
echo 10 > /tmp/scale
LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=1 TIMEWARP_CTL=/tmp/scale ./your_program
# while it runs:
echo 3 > /tmp/scale     # applied within ~0.5 s, no restart
```

Changing the scale does not make the virtual clock jump backwards: the library
re-anchors it at the moment of the change.

## How it works

The library interposes libc symbols with `LD_PRELOAD`. For clock reads it
returns

```
virt = anchor_virt + scale * (real - anchor_real)
```

and for waits it calls the real function with `duration / scale`. Absolute
timeouts (e.g. `clock_nanosleep(TIMER_ABSTIME)`, `timerfd_settime` with
`TFD_TIMER_ABSTIME`, `pthread_cond_timedwait`, `sem_timedwait`) are converted
to "virtual remaining time → real remaining time".

See [docs/DESIGN.md](docs/DESIGN.md) for details and edge cases.

## Caveats and limitations

- **Static binaries are not affected** (`LD_PRELOAD` only works for dynamically
  linked executables). Go/Rust-musl/static binaries will ignore it.
- Programs that read the clock via `vDSO` *inside libc* or issue raw syscalls
  can bypass the interposition. Application-level calls normally go through the
  PLT and are intercepted.
- `TIMEWARP_SCALE_REALTIME=1` scales wall-clock time; this can break TLS
  certificate validation, request signatures, file timestamps and similar
  checks. Use it only when you know the program is safe with it.
- Very large scales may expose timing assumptions in the target program
  (timeouts firing too early, retries spinning, etc.).
- Not all interfaces are hooked (`futex` timeouts, `io_uring`, `clock_adjtime`,
  ...). If you need more, add a hook — PRs are welcome.

## Security notes

`LD_PRELOAD` libraries are powerful — they run inside the target process.
This library only interposes time-related functions, but please read the source
before using it with sensitive programs.

It is intended for **testing, research and experimentation** (simulating slow or
fast environments, testing timeouts, reproducing time-dependent bugs, speed
runs of games you own, etc.). Do not use it to bypass access controls, paid
features, licensing, rate limits or any terms of service — that is your own
responsibility, and it may be illegal in your jurisdiction.

## Related work

- [libfaketime](https://github.com/wolfcw/libfaketime) — fakes clock reads (and
  supports speed changes), but does not scale sleeps; `ld-timewarp` scales both
  so the program's timeline stays coherent.
- `faketime` (Debian package), `datefudge`, and Windows tools that hook time
  APIs.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
