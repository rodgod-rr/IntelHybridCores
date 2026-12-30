# IntelHybridCores

**Real P-cores and E-cores on Intel macOS (Alder Lake / Raptor Lake / Panther Lake)** · [Português](README.pt-BR.md) · [中文](README.zh-CN.md)

Intel macOS never ran on a hybrid Mac, so it treats every core of an Alder Lake or Raptor Lake chip as equal. The kernel
already carries, unused, most of what Apple Silicon uses to tell cores apart; this [Lilu](https://github.com/acidanthera/Lilu)
plugin fills those pieces in.

## What it provides

| What | Result |
|---|---|
| QoS scheduling | Background work (Spotlight, Time Machine, photo analysis) on E-cores, foreground on P-cores |
| `hw.nperflevels` / `hw.perflevel0/1` | `2` / "Performance" and "Efficiency", with real core counts and caches |
| Activity Monitor → CPU History | "Core 1 — Performance" … "Core 13 — Efficiency" |
| P-core HyperThreading | Foreground avoids the sibling of a busy P-core (like Linux ITMT) |
| `hw.physicalcpu` | Real core count (10 instead of 16) and "Hyper-Threading: Enabled" |
| Battery ↔ AC | Mode switches by itself (e.g. 4 on battery, 2 on AC) |
| Package PL1 (optional) | Lifts the BIOS power cap per battery/AC (e.g. 55 W → 157 W on AC, as on Windows) |
| New macOS versions | Kernel offsets read from instruction signatures when the known table no longer matches |

## Results (i5-13450HX, macOS 26.7.2)

Usage per core type, measured with [`tools/cpuuse.c`](tools/cpuuse.c) (100% = one core fully busy), idle Mac on AC:

| Scenario | Without IntelHybridCores (P/E) | Mode 2 (P/E) | Mode 4 (P/E) |
|---|---|---|---|
| 4 background loops | 512% / 30% | 141% / 358% | 95% / 400% |
| 8 background loops | 794% / 147% | 522% / 388% | 95% / 400% |
| 4 foreground + 8 background | 982% / 316% | 912% / 374% | 544% / 400% |
| 1 foreground loop | 194% / 0% | 250% / 2% | 192% / 3% |

Without IntelHybridCores the kernel picks the lowest-numbered idle CPU, which is always a P-core; the E-cores barely work.

Power with 8 background loops for 20 s (CPU package):

| | AC | Battery | Work per joule |
|---|---|---|---|
| Mode 2 | 52 W | 30 W | baseline |
| Mode 4 | 27 W | 18 W | ~30% lower |

Mode 4 halves package power under heavy background load (less heat and fan noise, P-cores free), but background work takes longer and uses slightly more energy overall: Intel E-cores at turbo are not nearly as efficient as Apple's. Idle, both modes are equal (~9.5 W on battery).

## Modes

`sysctl debug.hc_mode=N` changes it live; boot-arg `hcmode=N` sets the boot mode (default **2**).

| Mode | Effect |
|---|---|
| 0 | off |
| 1 | background and maintenance prefer E-cores |
| 2 | 1 + everything else prefers P-cores; background work on a P-core moves when an E-core is idle |
| 3 | 2 + `utility` (downloads, exports) prefers E-cores |
| 4 | 3 + background **only** on E-cores, as on Apple Silicon |

Real-time threads (audio, video) are never touched. A background thread promoted above priority 20 (holding a lock a foreground app waits on) escapes mode 4, so that app does not stall.

## Options

| Boot-arg | Runtime | Default | What |
|---|---|---|---|
| `hcmode=N` | `debug.hc_mode` | 2 | Mode (table above) |
| `hcpower=B,A` | `debug.hc_power` | off | Mode B on battery, A on AC |
| `hcboost=N` | `debug.hc_boost` | off | Mode 4 guard: relax strict mode after N refusals per 100 ms |
| `hcpl1=B,A` | `debug.hc_pl1` | off | Package PL1 in watts on battery/AC (`0` = BIOS, `msr` = copy MSR 0x610) |
| `-hclpe` | | off | Keep LP-E cores (Panther Lake) as a third tier |
| `-hctput` | `debug.hc_tput` | off | Throughput: E-cores before P-core HT siblings |
| `-hchwp` | `debug.hc_hwp` | off | P-core `max=hi` + bit 62, `desired=0` + bit 61 (private trampoline; see docs/DETAILS.md) |
| `hchwpepp=N` | — | off | optional EPP override with `-hchwp` (0 = max turbo, idle-power cost) |
| `hchwpoff=N` | — | off | explicit function-entry offset override from `_xcpm_enable_pstate_ctrs` for testing a new kernel |
| `-hcsmtoff` | `debug.hc_smt` | on | HyperThreading awareness |
| `hcperf=N` | `debug.hc_perf` | 2 | Which core totals are fixed |
| `-hcresolve` / `-hcnoresolve` | | auto | Force kernel offsets from signatures / from the table only |
| `-hcoff`, `-hcschedoff`, `-hcperfoff` | | | Everything off / no scheduler / no `hw.perflevel` and labels |

Each option is explained in [docs/DETAILS.md](docs/DETAILS.md).

## Install

1. Lilu 1.6.4 or newer, a hybrid Intel CPU, and **CpuTopologyRebuild disabled or with `ctrsmt=off`** (in its other
   modes the E-cores become SMT siblings and the scheduler part turns itself off, `state 6`).
2. Copy `IntelHybridCores.kext` to `EFI/OC/Kexts` and add it to `Kernel → Add` after Lilu.
3. Reboot and check:

```bash
sysctl debug.hc_selftest debug.hc_stat hw.nperflevels hw.physicalcpu
```

`hc_selftest` should start with `ok`; `hc_stat` with `state 1` (scheduler hooked) and `strict-ok` (mode 4 available).
`sysctl debug.hc_log` shows what was installed and why anything was skipped.

## Compatibility

macOS 26 (Tahoe) only. Tested CPUs, with the version each one ran:

| CPU | Cores | Machine | macOS | Version | Report |
|---|---|---|---|---|---|
| i5-13450HX | 6P + 4E | Dell G15 5530 | 26.7.2, 26.7.3 | 0.5.2 | developer's machine |
| i9-13900H | 6P + 8E | laptop | 26.7.3 | 0.2.0 | [#1](https://github.com/rodgod-rr/IntelHybridCores/issues/1) |
| i7-12700F | 8P + 4E | desktop | 26.7.3 | 0.2.0 | [#2](https://github.com/rodgod-rr/IntelHybridCores/issues/2) |
| i5-13400TEF | 6P + 4E | desktop | 26.7.3 | 0.5.0 | [#5](https://github.com/rodgod-rr/IntelHybridCores/issues/5); early-boot panic, fixed in 0.5.1 |
| i5-1335U | 2P + 8E | ThinkPad L13 Yoga Gen 4 | 26.7.3 | 0.5.1 | [#6](https://github.com/rodgod-rr/IntelHybridCores/issues/6) |
| i5-12450H | 4P + 4E | Acer Aspire 5 A515-57 | 26.7.3 | 0.5.1 | [XeGfx #14](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/14) |
| i5-1235U | 2P + 8E | ASUS Vivobook 15 X1504ZA | 26.7.4 | 0.5.1 | [XeGfx #10](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/10) |
| i7-1265U | 2P + 8E | Dell Latitude 7430 | 26.7.3 | 0.5.1 | [XeGfx #9](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/9); in use, no self-test output posted |
| Core Ultra X7 358H | 4P + 8E + 4LP-E | Honor MagicBook Pro 16 | 26.7.3 | #7, original | [#7](https://github.com/rodgod-rr/IntelHybridCores/pull/7); LP-E tier |

An i5-12500H (4P + 8E) also runs on macOS 15.8.4 with an unofficial port ([XeGfx #13](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/13));
this build does not load there.
Reports for other CPUs are welcome: please include `debug.hc_selftest` and `debug.hc_stat`.

The kernel offsets are the ones of 26.7.2 (25G332) and 26.7.3 (25G342). On another macOS 26 version they
are read from instruction signatures; whatever cannot be resolved unambiguously stays off. Keep a rescue USB at hand.

## Panther Lake / LP-E cores

Panther Lake adds a third core type, Low-Power E-cores (LP-E). The kext detects them from CPUID (Atom type with no L3
cache: CPUID.1A type `0x20` and CPUID.4.3 `EAX == 0`, the same rule Linux and OpenBSD use) and keeps them in a
separate `LPE` tier when the boot-arg **`-hclpe`** is set. The tier is off by default because it was tested on one
machine only. Without `-hclpe`, on chips with no regular E-cores (4P + 4LP-E), or if the kernel offsets it needs are not
verified at boot, LP-E cores count as E-cores and the two-tier behavior applies.

With `-hclpe` and LP-E cores online:

- `MAINTENANCE` (QoS 1) prefers **LP-E → E → P**; normal `BACKGROUND`/`UTILITY` prefer **E → P → LP-E** (boot and
  ordinary background stay on E); foreground prefers **P → E → LP-E**. Mode 4 prefers LP-E first and keeps
  background strictly on E-class cores (E + LP-E).
- `hw.nperflevels` is `3`: `hw.perflevel0` Performance (P), `hw.perflevel1` Efficiency (E), `hw.perflevel2` Low Power
  (LP-E). The kernel statically registers only two perflevel nodes; the kext adds `perflevel2` when LP-E is online.
  Activity Monitor labels LP-E as Efficiency (`E`); its `M`/Optimized third type is only accepted for Apple
  `hw.cpufamily` `0xf76c5b1a`.
- P+E and LP-E can be in separate processor sets; `choose_processor_smt` picks are filtered to the returned
  processor's pset and `choose_starting_pset` is steered by class (realtime and explicit affinity sets untouched).
- `debug.hc_stat` reports `LPE`, split `bg`/`fg`/`utility` counters and LP-E occupancy; `tools/cpuuse.c` prints
  `P / E / LPE`.

### Panther Lake test results (Core Ultra X7 358H, macOS 26.7.3)

Measured by [@laeo](https://github.com/laeo) with the original version of #7, before the 0.5.2 changes.

4P + 8E + 4LP-E, 16 logical CPUs, all online (`P 0xf E 0xff0 LPE 0xf000`), `hw.nperflevels=3`,
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`:

| Check | Result |
|---|---|
| `hc_selftest` / `hc_stat` | `ok state 1 strict-ok`, `pset steering`, `perflevel2` registered (23 nodes + perflevel2) |
| Idle 8 s sample, mode 2 (AC) | foreground choices `P/E/LPE = 12280/2234/311` (83% / 15% / 2%); background `LPE/E/P = 30/628/45` (~89% E); occupancy `P 0.72/4`, `E 0.14/8`, `LPE 0.02/4` |
| Full load (`rustc`, ~14 cores) | all 16 CPUs 91–99% busy (`P 373%/400%`, `E 745%/800%`, `LPE 396%/400%`); foreground spills P/E with about 6% LP-E |

In verbose boot the E-first background policy keeps boot daemons off LP-E; the earlier LP-E-first policy made boot logs
visibly slower than `cpus=12` (about 0.2–0.5 s to WindowServer) and was replaced by the policy above.

## Power source notifications (all CPUs)

Battery/AC switching is event-driven for all CPUs since 0.5.2, replacing the old 5 s battery poll. The kext registers
general interest on `IOPMPowerSource` (`kIOPMMessageBatteryStatusHasChanged`) and on `IOPMrootDomain`
(`kIOMessageSystemHasPoweredOn` / `kIOMessageSystemWillPowerOn`), with a 60 s `thread_call` watchdog as a fallback.
Auto mode stays off unless `hcpower=B,A` or `sysctl debug.hc_power="B,A"` turns it on. `debug.hc_stat` adds `ev pwr` / `ev wake` callback counters. macOS Low Power Mode (System Settings → Battery)
is not synchronized: macOS exposes it only to user space (`powerd` / `com.apple.system.lowpowermode`), with no
kernel-visible property or IOKit message.

### Power source test results (Core Ultra X7 358H, macOS 26.7.3)

| Check | Result |
|---|---|
| Battery/AC events | unplug → `power battery -> mode 4`, plug → `power AC -> mode 2`; `ev pwr` increments immediately |
| Wake | `ev wake` increments on `IOPMrootDomain` messages (23 in the first minute after boot) |
| Low Power Mode | enabled (`pmset -g` → `lowpowermode 1`) causes no kernel property or event; `hc_mode` stays 2 |

## Build

```bash
DEPS=/folder/with/MacKernelSDK+Lilu.kext bash build.sh
```

Binaries in [`dist/`](dist), history in [CHANGELOG.md](CHANGELOG.md), internals in [docs/DETAILS.md](docs/DETAILS.md).

## Contributors

Thank you to everyone who tested, reported and fixed:

- [@adjirade](https://github.com/adjirade): signature-resolved kernel offsets and the mode 4 starvation guard (fork).
- [@lamjiidii1](https://github.com/lamjiidii1): P/E labels without `hw.perflevel1` and `tools/check-layout.py` (fork).
- [@vikenzo196](https://github.com/vikenzo196): i9-13900H (6P + 8E) report with power numbers and the `ctrsmt=full` note (#1).
- [@Unreal-3D](https://github.com/Unreal-3D): i7-12700F (8P + 4E) report (#2).
- [@JasonBournehu](https://github.com/JasonBournehu): found and analysed the early-boot route race fixed in 0.5.1 (#5).
- [@laeo](https://github.com/laeo): LP-E tier for Panther Lake, event-driven battery/AC switching and the Chinese docs (#7).

## License and credits

MIT, © 2026 Rodrigo Lacerda Rangel Santos. Uses [Lilu](https://github.com/acidanthera/Lilu) and
[MacKernelSDK](https://github.com/acidanthera/MacKernelSDK). Signature-resolved offsets and the mode 4 guard follow the
[adjirade fork](https://github.com/adjirade/IntelHybridCores); P/E labels without `hw.perflevel1` and `check-layout.py`
come from the [lamjiidii1 fork](https://github.com/lamjiidii1/IntelHybridCores). Not affiliated with Apple or Intel.
