# IntelHybridCores: details

The full reference behind the [README](../README.md): every option, how to read the counters, the measurements, and how
each part works on the kernel side (useful to port it to another macOS version). Portuguese: [DETALHES.pt-BR.md](DETALHES.pt-BR.md). Chinese: [DETAILS.zh-CN.md](DETAILS.zh-CN.md).

## Options in detail

**Battery ↔ AC:** boot-arg `hcpower=B,A` (e.g. `hcpower=4,2`) uses mode B on battery and A on AC; `sysctl debug.hc_power="4,2"` turns it on at runtime and `"0"` off. The mode changes only when the source changes, so a manual `debug.hc_mode` stays until the next plug/unplug. If mode 4 is not available it falls back to 3.

**Package PL1 (optional, off by default; since 0.4.0):** many laptop BIOSes cap the package's long-term power limit (PL1) at the TDP in the MMIO copy of the RAPL limit (`MCHBAR + 0x59A0`), and leave the real limit to the vendor's Windows software (Intel DTT and OEM tools raise it on AC). macOS has none of that, so the CPU stays at the TDP under sustained load (55 W on the i5-13450HX, while Windows runs 157 W on AC). Boot-arg `hcpl1=B,A` sets the MMIO PL1 to B watts on battery and A watts on AC:

| Value | Meaning |
|---|---|
| `N` (10–250) | N watts |
| `0` | leave the BIOS value |
| `msr` | copy the PL1 that the BIOS put in MSR 0x610 (removes only the extra MMIO cap, adds no number of its own) |

Examples: `hcpl1=55,157` (this laptop, matching Windows), `hcpl1=0,msr` (BIOS on battery, MSR value on AC). Without a battery (desktop) the AC value is used. The CPU obeys the **lower** of the MMIO and MSR limits, so raising one alone may change nothing; `sysctl debug.hc_pl1_info` shows both, the effective PL1, the lock bits, the TDP and the configurable-TDP levels. To pick a value, compare with Windows (HWiNFO or ThrottleStop show the PL1 in use on AC). Only the MMIO PL1 is written: never the MSR, PL2, the time windows or a register the BIOS locked (bit 63). The value is re-applied every 5 s if something changes it (sleep/wake). At runtime (root): `sudo sysctl debug.hc_pl1="55,157"` (auto), `="110"` (manual), `="off"` (BIOS value back). **A higher PL1 means more heat:** under full load the CPU may run at its TjMax (100 °C on this chip) and protect itself by throttling, as it does on Windows; use a lower AC value if you prefer it cooler.

**HyperThreading:** on by default; `sysctl debug.hc_smt=0/1` at runtime, boot-arg `-hcsmtoff` at boot.

**Throughput (off by default):** `sysctl debug.hc_tput=1` at runtime, boot-arg `-hctput` at boot. Foreground work takes an idle P-core primary thread first, then an E-core, and only then the HyperThreading sibling of a busy P-core, so heavily threaded batch work (compiles, renders) uses all physical cores: an idle E-core does more work than a P-core sibling that shares execution with its busy twin. A lone thread still gets an idle P-core. Needs HyperThreading handling (`smt` in `hc_stat`). Measured on the i5-13450HX (6P + 4E, mode 2, AC), 10 copies of a fixed CPU loop: short (~10 s) 9.2-10.3 s off vs 8.1-8.5 s on (~15% faster); sustained (~30 s, power/thermal limited) 36.4 s vs 34.1 s on average over 4 rounds (~6% faster, noisy); ~1 min with fans at 100%: 73.3 s vs 72.0 s (within noise). The gain is largest in short bursts, while the CPU still runs above its sustained power limit; once the package is power-limited, which cores run the work matters little on this laptop chip (a desktop part with a higher sustained limit may keep more of it). E-core share of foreground choices 9-13% -> 27-32%. One copy alone: ~30 s 32.4-32.8 s off vs 30.3-33.1 s on; ~1 min 65.4-68.0 s off vs 64.4-71.1 s on (no penalty). Reports from other machines: on an i7-12700F desktop (8P + 4E, [issue #2](https://github.com/rodgod-rr/IntelHybridCores/issues/2)) the E-core share of foreground choices went 5% -> 25%, but an Unreal Engine 5 clean rebuild took the same time (1277.6 s off vs 1276.2 s on, 934 actions, 12 clang workers) and a ShaderCompileWorker build difference disappeared in a same-boot control. On an i9-13900H laptop (6P + 8E, [issue #1](https://github.com/rodgod-rr/IntelHybridCores/issues/1)), 10 or 14 copies of a fixed CPU loop stayed within ±1.5% (run-to-run noise), while one copy alone was ~8% faster with it on in all 3 rounds (7.64 s -> 7.02 s). So far it does **not** speed up saturated builds on any tested chip: whatever the E-cores add is roughly offset by the HyperThreading siblings no longer used. Off by default; leave it off unless your own measurement shows a gain. The choice counters exaggerate how much placement changes; `sysctl debug.hc_stat=N` (see Install) measures it over time.

**Core totals** (`sysctl debug.hc_perf`, boot-arg `hcperf=N`):

| Value | `hw.perflevel` and labels | `hw.physicalcpu(_max)` | `machdep.cpu.core_count` / `cores_per_package` / `logical_per_package` |
|---|---|---|---|
| 0 | kernel's | kernel's | kernel's |
| 1 | fixed | real cores | real cores / threads |
| **2** (default) | fixed | real cores | kernel's |
| 3 | fixed | kernel's | real cores / threads |

The default is 2 because of About This Mac (see Pitfalls).

Other boot-args: `-hcoff` (all off), `-hcschedoff` (no scheduler hooks), `-hcperfoff` (no `hw.perflevel`, totals or labels), `hcpl1=B,A` (package PL1, see above).

**P-core HWP_REQUEST (`-hchwp`, off by default):** XCPM writes `IA32_HWP_REQUEST` (`0x774`) with valid bits 59–63 clear, so its 100 MHz-unit `max` is ignored and `IA32_HWP_REQUEST_PKG` (`0x772`) caps RPL-U P-cores at 3.59 GHz. With `-hchwp`, the XCPM `wrmsr 0x774` helper is patched to set P-core `max = HWP_CAPABILITIES.hi` + bit 62 and `desired = 0` + bit 61; EPP stays at XCPM's 0x80 unless `hchwpepp=N` is given (0 = max turbo, idle-power cost). Resolution scans for a unique `(prologue, mov ecx, 0x774; wrmsr)` pair in a wide window and fails closed when ambiguous; `hchwpoff=<decimal>` overrides the function-entry offset for testing a new kernel. The hook uses a private trampoline in this kext's `__TEXT` and a direct 5-byte jmp (not Lilu's shared `tempExecutableMemory`, which was nearly full on a typical config and starved later AppleHDA routes). `debug.hc_hwp` toggles/statuses it at runtime (only when the hook is installed). See #6.

## Reading `debug.hc_stat`

`state 1` = scheduler hooked; `strict-ok` = mode 4 available; `smt` = HyperThreading handled; `auto` = battery/AC switching on; `tput` = throughput on. The counters show how many choices went to the requested type (`bg E/P`, `fg P/E`) and, for foreground on P-cores, how many went to a primary thread (`smt prim`), to a secondary whose sibling was idle (`sec-free`) or busy (`sec-cont`). `moved` counts background threads taken off a P-core: always in mode 4, and in modes 2/3 when an E-core is idle, so a large `moved` in mode 2 is expected. The `strict` group only counts in mode 4: `refused` (a P-core refused a background thread from the shared queue) and `swapped` (a background thread was sent to an E-core instead of a P-core). Before 0.3.1, `moved` was printed inside the `strict` group. Writing any value (`sysctl debug.hc_stat=0`) zeroes the counters, to measure a single workload such as one build. These counters count scheduler *choices*, not time: a thread that stays on one core makes few choices and one that keeps being preempted makes many, and every foreground thread of the system counts, so they show the direction of a change rather than how much each core type actually ran. Since 0.3.1, writing a number of seconds (`sysctl debug.hc_stat=120`, max 3600) also zeroes the counters and samples every CPU every 10 ms for that long; `hc_stat` then ends with `occ N smp: P a/b (HT pair c) E d/e, E idle while HT pair busy f%`: the average number of busy physical P-cores out of b, of P-cores with both HyperThreading threads busy, and of busy E-cores out of e, and the share of samples where an E-core sat idle while some P-core ran two threads (`running` while sampling). The sampler's own CPU is counted idle, so with every CPU busy the averages read up to one logical CPU low. Without a number there is no sampling and no periodic wakeup.

## Offsets on another macOS version (0.5.0)

When the 25G332/25G342 instruction bytes are not found, the scheduler and strict-mode offsets are read from the same
instructions, with the struct displacement as a wildcard (approach from the
[adjirade fork](https://github.com/adjirade/IntelHybridCores)). Each field must come out with a single value in a
plausible range across all of its matches; if anything is missing or ambiguous, that part stays off (`state 7`).
`-hcresolve` forces the signature path even when the table matches, `-hcnoresolve` uses the table only.
`sysctl debug.hc_selftest` prints `ok`/`FAIL`, whether each group came from the table (`tab`) or from signatures
(`sig`), and every offset in use. `tools/check-layout.py` checks a kernel binary before an update.

## How it works (and how to port it to another version)

Everything is in [`src/IntelHybridCores.cpp`](../src/IntelHybridCores.cpp). xnu source references: [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu), tag `xnu-12377.121.6`.

### 1. Core type
CPUID `0x1A` on every CPU (`mp_rendezvous_no_intrs`): `0x40` = Core (P), `0x20` = Atom (E). CPUID `0xB` gives the x2APIC id (physical core) and CPUID `4` the caches and how many CPUs share the L2.

### 2. Scheduler
The Intel scheduler is `dualq`, which uses `choose_processor_smt` (`sched_prim.c`). That function already consults two per-pset masks that are always zero on Intel, because only the ARM performance controller writes them:

- `perfcontrol_cpu_preferred_bitmask` (pset+`0x8a0`): among idle CPUs, try these first;
- `perfcontrol_cpu_migration_bitmask` (pset+`0x8a8`): CPUs to avoid, including the thread's last-CPU hint.

The hook fills both from the thread's effective QoS (`proc_get_effective_thread_policy(thread, TASK_POLICY_QOS)`), calls the original and clears them. It runs under the pset lock, and any value is valid for the kernel. To find the offsets on another version: disassemble `_choose_processor_smt` and look for the idle-CPU mask being `and`ed with `0x8a0(%r13)`, followed by `cpu_preferred_last_chosen` (+`0x10`).

Mode 4 needs two more hooks, because an idle P-core pulls from the shared `dualq` run queue without going through CPU selection:

- **`sched_dualq_choose_thread`**: a P-core refuses a background thread from the queue. The function is static; its address comes from the `_sched_dualq_dispatch` table (+`0x30`), validated by `choose_processor` at +`0x58`.
- **`sched_dualq_thread_avoid_processor`** (+`0xf0`): a background thread already running on a P-core is moved off. The kernel requeues it with `SCHED_REBALANCE`.

### 2b. HyperThreading
The kernel builds its topology from the CPUID "per package" fields (leaves 1 and 4). On hybrid chips they hold the maximum addressable ids (`machdep.cpu.logical_per_package` = `cores_per_package` = 128), so the kernel concludes 1 thread per core: every HT thread becomes its own core, primary of itself (`processor_primary`), and `choose_processor_smt` does not know which CPUs are siblings. That topology is built before any kext loads and is left alone. IntelHybridCores groups the P-cores by the CPUID `0xB` core id (the lowest CPU number of each physical core is the primary) and, for foreground work, removes from the preferred mask and adds to the migration mask every secondary whose sibling is dispatching or running (`processor->state` ≥ 5).

### 3. `hw.perflevel` and totals
`kern_mib.c` already registers `hw.perflevel0` **and** `hw.perflevel1`; they only report "one type" because the Intel machine functions say so. IntelHybridCores replaces the `oid_handler` of those nodes (found from `_sysctl__children`) with one that answers per type. The same way it replaces `hw.physicalcpu(_max)` and `machdep.cpu.core_count` / `cores_per_package` / `logical_per_package`, keeping the original handler (used with `debug.hc_perf=0`).

### 4. Activity Monitor
Activity Monitor reads the IODeviceTree `cpus` service and, on each child, `cluster-type` (data `"P"`/`"E"`; byte `'E'` = Efficiency, `'P'` = Performance, `'M'` = a third type) and `logical-cpu-id`. Then it **sorts all children by `logical-cpu-id`**. On a PC the children are the ACPI processors (`C000@0`, `C00C@38`… the unit address is the x2APIC id), and ACPI usually declares more processors than exist; the unused ones get ids 64+ so they sort last.

### 5. Battery ↔ AC
The battery service (`IOPMPowerSource`, e.g. `AppleSmartBattery`) is published once at boot: the publish notification does **not** fire again on plug/unplug. IntelHybridCores keeps the service and reads `ExternalConnected` every 5 s (`thread_call`).

### 6. Package PL1
The MMIO RAPL limit is at `MCHBAR + 0x59A0` (PL1 in bits 14:0 with enable bit 15, PL2 in the high dword, lock in bit 63), with the TDP at `+0x5930`; the power unit comes from MSR 0x606 (1/8 W here). MCHBAR is the host bridge (PCI 0:0.0) config `0x48/0x4C`. The page is mapped with `IOMemoryDescriptor::withPhysicalAddress`, looked up lazily from the 5 s timer (PCI is not published yet when Lilu loads the plugin). Only on GenuineIntel CPUs; the PL1 part works on non-hybrid CPUs too.

### Pitfalls (each one cost a panic or a failed test)

- **About This Mac picks the CPU name from `machdep.cpu.core_count`.** It combines the SMBIOS processor type with that total and looks it up in a table of CPUs Apple shipped. With 16 "cores" nothing matches and it shows the real CPUID name; with type `0x0F01` (Xeon W, common in OpenCore configs) and 10 cores it matches the iMac Pro's "Xeon W 10-Core". That is why the default (`hc_perf=2`) fixes `hw.physicalcpu`, which programs use, and leaves the kernel's `machdep.cpu.core_count`. Setting `ProcessorType` to a Core i5 code on a MacBookPro16,1 SMBIOS (a model that only had i7/i9) gives an "unknown" CPU.

- **The Tahoe kernel is built with LTO.** `ml_get_cpu_types`, `ml_get_cpu_number_type` and friends were folded into `sysctl_hw_generic` as constants: hooking those functions changes nothing. Hence the sysctl handler swap.
- **Static sysctls live in `__DATA_CONST`**, read-only after boot: writing `oid_handler` directly **panics**. Write through Lilu's `MachInfo::setKernelWriting`.
- **Unused arguments are not passed.** `thread_select` calls `choose_thread` with only `(processor, priority)` because the original ignores the rest; the third argument (`prev`) is garbage.
- **Refusing a thread needs `must_idle`.** If `choose_thread` returns nothing while the queue is non-empty, `thread_select` loops forever. Set `processor->must_idle` (+`0x71`), the same exit the kernel uses for NO_SMT threads.
- **Functions starting with a relative jump** (`ml_cpu_get_info_type`, `ml_cpu_cache_sharing`, `ml_get_cpu_number_type`) do not work with Lilu's trampoline.
- **A physical address is not a virtual one.** Mapping MCHBAR with `IOMemoryDescriptor::withAddressRange(pa, ..., kernel_task)` treats it as a kernel virtual address and panics on the first read; use `withPhysicalAddress`.
- **In zsh, `log` is a builtin.** To read the system log, use `/usr/bin/log show`.
- Logs from kexts injected by OpenCore often do not reach `log show`; IntelHybridCores keeps its last messages in `sysctl debug.hc_log`.

## Panther Lake / LP-E cores

Panther Lake adds Low-Power E-cores (LP-E) on a separate low-power island (4P + 8E + 4LP-E on the Core Ultra X7 358H).
Everything in this section needs the boot-arg `-hclpe`. LP-E cores count as E-cores (two tiers, no pset steering, no
`perflevel2`) without it, on chips with no regular E-cores (4P + 4LP-E), and when the strict part did not verify the
kernel offsets at boot, since the tier reads `processor.pset` in the hooks. `debug.hc_log` says which case applied.

### Detection
An Atom core (CPUID leaf `0x1A` type `0x20`) **with no L3 cache** (CPUID leaf 4 subleaf 3 `EAX == 0`) is LP-E; an
Atom core with an L3 entry is E. This is the rule Linux (`hybrid_has_l3`) and OpenBSD (`identcpu.c`) use. On the X7
358H with all 16 CPUs online, CPU indices follow APIC ids: P 0–3 (`0xf`), E 4–11 (`0xff0`), LP-E 12–15 (`0xf000`).
Offline CPUs are never probed, so `cpus=12` produces `LPE 0x0` and the two-tier path.

### Scheduling policy
With LP-E online the QoS buckets become:

| QoS | Normal modes 1–3 | Low-power mode 4 |
|---|---|---|
| `MAINTENANCE` (1) | LP-E → E → P | LP-E → E → P |
| `BACKGROUND` (2), `UTILITY` (3) in modes ≥ 3 | E → P → LP-E | LP-E → E → P |
| foreground (unspecified/legacy/user-initiated/user-interactive) | P → E → LP-E | P → E → LP-E |

Mode 4 keeps background strictly on E-class cores (E + LP-E), with the `hcboost` starvation guard. A P-core refuses
background only if its pset has an E-class core: each pset has its own run queue, so if all its cores refused, the thread
would wait for another pset to steal it. For the same reason there is no "LP-E only" mode. Keeping normal background on E avoids putting boot daemons and ordinary
background work on the slower LP-E cores; LP-E is used for maintenance and explicit low-power modes. This differs
from Linux EAS (`intel_pstate` `hybrid_get_cost`), which loads LPE first for light work because it has a capacity and
energy model; OpenBSD blocks LP-E by default (`sched_blockcpu`).

`chHook` fills the two `choose_processor_smt` masks per pset: class 1 gets `pref = LP-E`, `mig = P | E` for
`MAINTENANCE` or mode 4, or `pref = E`, `mig = LP-E` for normal background/utility; foreground gets `pref = P`,
`mig = E | LP-E` (plus contended P HT siblings and throughput as before). A post-check corrects the kernel's
last-CPU idle-hint fast path to the exact tier order.

### Processor sets and starting pset
XNU creates one pset per LLC cache object. On Panther Lake the P+E cores in die 0 share one LLC object and the LP-E
cores in die 1 get another, so P+E and LP-E are separate psets. `choose_processor_smt` scans all psets and returns a
processor that may belong to another pset than `starting_pset`, with the **returned** processor's pset locked. The
idle post-check and `bestEffCpu` therefore filter candidates by `fld(r, kProcPset)` (never by the starting pset), and
`avHook` uses the current processor's pset; returning a processor whose pset lock is not held corrupts the scheduler
(observed as ticket-lock panics in `thread_setrun`).

`choose_starting_pset` normally starts a thread in its last CPU's pset, which made a foreground thread that once
spilled to LP-E stay there while P cores were idle. The kext hooks `_choose_starting_pset` when LP-E is online
(prologue checked; the `thread->affinity_set` offset is read from the `48 8b 86 <disp32> ... 48 85 c0` bytes,
`0x570` on 25G342): class 2 starts in the P/P+E pset; class 1 starts in the LP-E pset for `MAINTENANCE` and mode 4,
and in the E pset otherwise. Realtime threads, `affinity_set != NULL`, and systems without LP-E are left alone. This
is only a preference: `choose_processor_smt` still walks `next_pset` when the first pset has no candidate.

### perflevel2 and labels
The kernel statically registers only `hw.perflevel0` and `hw.perflevel1`; there is no `perflevel2` node even on
Apple Silicon. When LP-E is online the kext clones the `perflevel1` node and its 11 children with `arg1 = 2`, clears
`CTLFLAG_PERMANENT` and registers the children in its own list. The `hw` node is not extensible, so the new node is
linked at the end of its list with one store while `MachInfo::setKernelWriting` is enabled (`sysctl_register_oid` cannot
run there: it takes a lock that can sleep, with interrupts off), and the kext makes `hw.nperflevels` return `3`: level 0 = P "Performance", level 1 = E "Efficiency", level 2 =
LP-E "Low Power". Totals (`hw.physicalcpu(_max)` and corrected `machdep.cpu` totals) sum all three levels. Without
LP-E the two-level layout is unchanged.

Activity Monitor's CPU History does not use perflevels: it reads the first byte of `cluster-type` from
`IODeviceTree:/cpus`: `'P'` → Performance, `'E'` → Efficiency, `'M'` → its third type, which this macOS build only
accepts for Apple `hw.cpufamily` `0xf76c5b1a` (otherwise it logs `### Unsupported configuration!!`). LP-E cores are
therefore labelled `'E'`. The kext does not spoof `hw.cpufamily`: it is read by Rosetta, dyld and many apps, and the
resulting label would be "Optimized", not LP-E.

### Test results (Core Ultra X7 358H, macOS 26.7.3 / 25G342, original version of #7)
4P + 8E + 4LP-E, 16 logical CPUs online, `P 0xf E 0xff0 LPE 0xf000`, `hw.nperflevels=3`,
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`, `hw.physicalcpu=16`.

| Check | Result |
|---|---|
| `debug.hc_selftest` | `ok state 1`, `strict on`, `pset 0x28`, `boundproc 0x4b0`, etc. |
| `debug.hc_log` | `CPUs: P 0xf E 0xff0 LPE 0xf000`; `starting_pset hooked, affinity off 0x570`; `scheduler: hooked, mode 2, strict available, pset steering`; `perflevel: 23 nodes + perflevel2`; `perflevel2: LP-E 4 log/4 phys L1d 32768 L2 4194304 x4` |
| Idle 8 s, mode 2 on AC (counters reset) | `fg P/E/LPE = 12280/2234/311` (83% / 15% / 2%); `bg LPE/E/P = 30/628/45` (~89% E); `occ ... P 0.72/4 E 0.14/8 LPE 0.02/4`; `tools/cpuuse.c` shifts with load |
| Full load (`rustc`, ~14 cores) | all 16 CPUs 91–99% busy; `P 373%/400%`, `E 745%/800%`, `LPE 396%/400%`; foreground choices spill P/E with ~6% LP-E |
| Verbose boot | E-first background keeps boot daemons on E; earlier LP-E-first policy was ~0.2–0.5 s slower to WindowServer than `cpus=12` and was replaced |

Notes from testing: a hard freeze while building an iGPU driver left no panic log and was unrelated to CPU scheduling
(the static `cpus=12` baseline without LP-E was also used for comparison); LP-E cores stay online with normal
boot-args and disappear with `cpus=12`.

## Power source notifications (all CPUs)
Battery/AC switching is event-driven for all CPUs since 0.5.2, replacing the old 5 s poll described above. General
interest on `IOPMPowerSource` (`kIOPMMessageBatteryStatusHasChanged`) and on `IOPMrootDomain`
(`kIOMessageSystemHasPoweredOn` / `kIOMessageSystemWillPowerOn`) drive the check, and a 60 s `thread_call` watchdog
re-reads the source as a fallback; the 5 s `hcpl1` re-apply timer is separate. `debug.hc_stat`'s `ev pwr` / `ev wake`
counters count callbacks received on those subscriptions (watchdog ticks do not count) and zero with the others.

Battery/AC auto mode is off unless `hcpower=B,A` or `sysctl debug.hc_power="B,A"` turns it on, with or without LP-E.

macOS Low Power Mode (System Settings → Battery) is **not** synchronized. powerd owns it in user space and broadcasts
the Darwin notification `com.apple.system.lowpowermode` / `com.apple.powerd.lowpowermode.*`; no kernel-visible
property or IOKit message was found in `IOPMrootDomain`, `sysctl` or the kernel binary when it is enabled. Syncing it
would need a small user-space helper writing a sysctl/IOKit property to the kext, or polling a private preference.

### Power source test results (Core Ultra X7 358H, macOS 26.7.3 / 25G342, original version of #7)
| Check | Result |
|---|---|
| Battery → AC | `power battery -> mode 4` then `power AC -> mode 2` immediately; `ev pwr` increments |
| Wake / root-domain messages | `ev wake` increments (23 in the first minute after boot) |
| Low Power Mode enabled | `pmset -g` → `lowpowermode 1`, no kernel property/message; `debug.hc_mode` stays 2 |
