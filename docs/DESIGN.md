# Design notes

## Goal

Make a process *perceive* time differently while keeping its own timeline
consistent: if a program sleeps 10 ms and then measures how much time passed,
it should still measure 10 ms — even though only 1 ms of real time went by
(scale = 10).

Two families of functions must be scaled together:

1. **clock reads** — return a virtual time that advances at `scale × real rate`
2. **waits** — sleep for `duration / scale` real time

If only (1) is scaled (as classic `libfaketime` does), programs that mix clock
reads with sleeps get inconsistent results; if only (2) is scaled, timed loops
run at the wrong speed.

## Virtual clock

Each `clockid` gets an anchor `(real0, virt0, factor)`:

```
virt(now) = virt0 + factor * (now - real0)
```

When the scale changes at runtime, the anchor is rebased under a mutex:

```
virt0' = virt0 + factor_old * (now - real0)
real0' = now
factor' = factor_new
```

So the virtual clock is continuous (no backward jump) and then runs at the new
rate.

`CLOCK_REALTIME` is only scaled when `TIMEWARP_SCALE_REALTIME=1`, because
wall-clock time is used for TLS certificate validity, request signing, file
timestamps, etc. `CLOCK_MONOTONIC` is always scaled.

## Waits

Relative waits are trivial: call the original function with `duration / scale`.

Absolute waits need more care:

- `clock_nanosleep(TIMER_ABSTIME)` — convert the absolute virtual deadline to
  "virtual remaining", then to "real remaining", then sleep relatively.
- `timerfd_settime` with `TFD_TIMER_ABSTIME` — the clock of the timerfd is
  remembered at `timerfd_create()` time; convert similarly and clear
  `TFD_TIMER_ABSTIME`.
- `pthread_cond_timedwait` / `sem_timedwait` — the absolute deadline is in
  `CLOCK_REALTIME`; convert "virtual remaining → real remaining" and pass a
  real-time deadline.
- `poll`/`ppoll`/`epoll_wait`/`epoll_pwait`/`select`/`pselect` — timeouts are
  relative; divide by scale.

## Process families

When an app forks/execs helpers (Chromium multi-process, shells, etc.), the
environment is inherited so every child loads the library. Optionally,
`TIMEWARP_SKIP_CHROMIUM=1` locks Chromium/Electron helper processes
(`--type=...`) to scale 1, since scaling renderer/GPU processes mainly makes the
UI lag and provides little benefit.

## Runtime control

If `TIMEWARP_CTL` points to a file, each hooked call may read it, throttled to
once per 0.5 s using `SYS_clock_gettime` directly (avoiding recursion through
the hook). The file content is parsed as a double and clamped to
`0.01..1000`.

## Why some things cannot work

- Static binaries never call the dynamic linker, so `LD_PRELOAD` is ignored.
- Some libc-internal readers use hidden aliases or `vDSO` directly; calls that
  do not go through the PLT cannot be intercepted without binary patching.
- `futex` absolute timeouts are in the kernel and are not hooked.

## Testing

`tests/run_tests.sh` checks:

- baseline timing
- speed-up (10x, 5x)
- slow-down (0.5x)
- runtime scale change through the control file
- optional `CLOCK_REALTIME` scaling with Python

Ranges are deliberately wide to tolerate CI noise.
