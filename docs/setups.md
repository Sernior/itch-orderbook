# Measurement setups

The machine and system states the measurements in this repository were taken in. Every
measurement in `docs/` names its setup (`pinned`, `isolated` or `quiet`); the dates below say
which one a dated section without a name belongs to.

## Common to all

- AMD Ryzen 5 7600X (Zen 4, 6 cores, 12 hardware threads, 32 MiB L3), 30 GiB RAM.
- Ubuntu 24.04, kernel 7.0.0-43 (`HZ=1000`, `CONFIG_NO_HZ_FULL=y`), transparent huge pages
  `madvise`.
- GCC 13.3 and Clang 18.1 (GCC 14.2 only where a section says so); Release builds,
  `-O3 -g -DNDEBUG -march=native`.
- The data file already in the page cache, mapped with `mmap` + `MAP_POPULATE`.
- The process on CPU 2 (`taskset -c 2`); variants compared in the same session, interleaved
  (A, B, A, B, ...).

Not recorded before 2026-11-22: the frequency governor, boost and energy preference. From
2026-11-22: governor `performance`, boost on, `amd-pstate-epp` with preference `performance`.

## pinned (2026-11-03 to 2026-11-22, afternoon)

The process pinned to CPU 2, nothing else: the kernel schedules other tasks and interrupts on
that CPU and on its SMT sibling (CPU 8), the timer ticks at 1 kHz, and the desktop and background
services run on the other cores.

## isolated (from 2026-11-22, evening)

`pinned`, with CPU 2 and its SMT sibling CPU 8 taken away from the kernel by the boot parameters

```
isolcpus=managed_irq,domain,2,8 nohz_full=2,8 rcu_nocbs=2,8 irqaffinity=0,1,3-7,9-11
```

(in `GRUB_CMDLINE_LINUX_DEFAULT`, then `update-grub` and a reboot). No other task is scheduled
on them, device interrupts go to the other CPUs, and with a single task the tick nearly stops.
The program runs on CPU 2; CPU 8 stays idle. The desktop and background services still run on the
other cores, as they happen to.

## quiet (2026-11-23, the numbers of the README)

`isolated`, with desktop applications closed and background services stopped:

```
sudo systemctl stop unattended-upgrades snapd snapd.socket docker docker.socket containerd \
    fwupd cups cups-browsed cron ModemManager bluetooth
```

Load average 0.2 at the start. The other cores share the L3 and the memory with CPU 2, so what
runs on them shows in the results, most in the tail.
