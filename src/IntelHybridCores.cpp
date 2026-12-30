//  IntelHybridCores: P-core / E-core / LP-E-core awareness for macOS on Intel hybrid CPUs (Alder Lake, Raptor Lake,
//  Panther Lake and other tile-based parts with Low-Power E-cores).
//  Copyright (c) 2026 Rodrigo Lacerda Rangel Santos. MIT License (see LICENSE).
//
//  The Intel build of XNU never shipped on a hybrid Mac, so it treats every CPU of an Alder/Raptor/Panther Lake chip as
//  equal. It already contains, unused, most of what Apple Silicon uses to tell cores apart; this Lilu plugin fills it in:
//
//  1. Scheduling by QoS (like Apple Silicon / Linux ITMT). choose_processor_smt (sched_prim.c) already honours two
//     per-pset masks that only the ARM performance controller writes (zero on Intel):
//       perfcontrol_cpu_preferred_bitmask  idle CPUs in this mask are tried first
//       perfcontrol_cpu_migration_bitmask  CPUs to avoid (including the thread's last-CPU hint)
//     The hook fills both from the thread's effective QoS, calls the original and clears them (pset lock is held).
//     With -hclpe, three core tiers are kept apart when LP-E cores are online: P (CPUID.1A 0x40), E (0x20 with an L3 cache) and
//     LP-E (0x20 with no L3 cache, the low-power island). All LP-E logic is branched on gLpeMask != 0; without LP-E the
//     upstream two-tier masks and perflevel layout are used unchanged. With LP-E: MAINTENANCE always prefers
//     LP-E, then E, then P; normal background/utility prefers E, then P, then LP-E; foreground prefers P, then E, then
//     LP-E. Low-power mode 4 moves all efficiency work back to LP-E first (see the modes below).
//     Strict mode (4) also hooks the dualq scheduler's choose_thread (a P-core does not take a background thread from
//     the shared run queue: returns THREAD_NULL with must_idle, the exit the kernel itself uses for NO_SMT threads) and
//     thread_avoid_processor (a background thread running on a P-core is moved off). P-cores with no
//     E-class core in their pset are left out: nobody else would run what they refuse.
//  2. hw.nperflevels = 2 (or 3 with LP-E online: level 2 "Low Power" is added by this kext) and
//     hw.perflevel0/1(/2).* ("Performance" / "Efficiency" / "Low Power"). kern_mib.c registers both nodes, but LTO
//     folded the single-type x86 machine functions into sysctl_hw_generic, so the oid_handler of those nodes is replaced
//     (the nodes live in __DATA_CONST: written with Lilu's kernel write enabled). The kernel statically has only the two
//     perflevel0/1 nodes; when LP-E is online a perflevel2 node and its children are cloned and registered under hw.
//     Activity Monitor has no usable third label on Intel, so LP-E cores are labelled E there.
//  3. Activity Monitor labels (CPU History: "Core N - Performance/Efficiency"): it reads IODeviceTree "cpus" children
//     "cluster-type" ("P"/"E") and "logical-cpu-id", sorting all children by the id. The children here are the ACPI
//     processors (unit address = x2APIC id); unused ACPI processors get ids 64+ so they sort last.
//
//  Modes (boot-arg hcmode=N, default 2; sysctl debug.hc_mode at runtime). Without LP-E the upstream order applies:
//  class 1 (background/maintenance/utility) prefers E -> P, foreground prefers P -> E. With LP-E:
//    0 off   1 MAINTENANCE prefers LP-E -> E -> P; other background prefers E -> P -> LP-E   2 = 1 + everything else
//    prefers P -> E -> LP-E (background on a P-core moves to an idle E-class core)   3 = 2 + utility prefers
//    E -> P -> LP-E   4 = 3 + low-power mode: all class 1 prefers LP-E -> E -> P and background is STRICTLY on
//    E-class cores (E + LP-E).
//    Real-time threads are never touched. A background thread promoted above priority 20 (holding a lock someone waits
//    for) escapes strict mode to avoid priority inversion.
//
//  SMT awareness (P-cores with HyperThreading): when choosing a CPU for foreground work, P-core secondaries whose
//  sibling is busy are deprioritized (added to the migration mask). This avoids placing two foreground threads on the
//  same physical P-core (sharing execution resources via HT), similar to Linux ITMT's per-core priority ranking.
//  Stats: smt prim = foreground→P-primary, sec-free = →P-secondary (sibling idle), sec-cont = →P-secondary (contended).
//
//  Boot-args: -hcoff (plugin off), -hcschedoff (no scheduler hooks), -hcperfoff (no hw.perflevel / labels),
//  -hcsmtoff (no SMT-aware foreground scheduling on P-cores with HyperThreading).
//  -hctput (throughput, off by default; sysctl debug.hc_tput=1/0): foreground takes idle P-primaries, then E-cores, then
//  LP-E-cores, then P HT-siblings, so heavily threaded batch work (compiles, renders) uses every physical core. Needs
//  SMT-aware mode. Writing any value to debug.hc_stat (e.g. sysctl debug.hc_stat=0) zeroes its counters, to measure one
//  workload; N > 0 (e.g. sysctl debug.hc_stat=120) also samples how many P/E/LP-E cores are busy, every 10 ms for N
//  seconds ("occ").
//  hcpower=bat,ac (e.g. hcpower=4,2): auto-switch mode by power source (battery→4, AC→2). Off by default.
//  -hclpe (off by default): keep LP-E cores (Atom with no L3) as a third tier. Without it, on chips with no regular
//  E-cores, or if the offsets it needs are not verified, LP-E cores count as E-cores.
//  sysctl: debug.hc_mode, debug.hc_stat, debug.hc_perf (0 off, 1 all, 2 not machdep.cpu totals, 3 not hw.physicalcpu; boot-arg hcperf=N), debug.hc_smt (1/0),
//  debug.hc_power ("bat,ac" to enable, "0" to disable), debug.hc_log.
//  hcpl1=bat,ac (e.g. hcpl1=55,157 or hcpl1=0,msr): package PL1 in MCHBAR by power source, also on non-hybrid Intel
//  CPUs; off by default. sysctl debug.hc_pl1 (root), debug.hc_pl1_info. See "package PL1" below.
//
//  -hchwp (off by default; sysctl debug.hc_hwp): correct P-core IA32_HWP_REQUEST (0x774) max field to
//  HWP_CAPABILITIES.hi with valid bit 62, desired=0 with bit 61, so XCPM's 100 MHz-unit request (and
//  IA32_HWP_REQUEST_PKG) no longer caps hybrid P-cores at 3.59 GHz. Optional hchwpepp=N sets EPP (+bit 60;
//  0 reaches ~4.4 GHz but costs idle power). Resolves the XCPM wrmsr site by a unique
//  (prologue, mov ecx,0x774; wrmsr) pair, builds a private trampoline in this kext's __TEXT (no Lilu
//  tempExecutableMemory use), direct-jmps the entry, and fails closed on unknown kernels.
//  hcboost=N (mode 4, off by default; sysctl debug.hc_boost): starvation guard. If strict mode refuses or moves background
//  threads more than N times in a 100 ms window, it stops being strict until the window ends (a background thread holding
//  a lock that foreground waits on gets a P-core). debug.hc_stat "boost" counts the relaxed decisions.
//
//  Kernel offsets come from xnu-12377 (macOS 26.7.2 25G332 and 26.7.3 25G342). When those instructions are found byte for
//  byte the table is used; otherwise (a newer macOS) the offsets are read from the same instructions with the struct
//  displacement as a wildcard, and every value must be unique and in a plausible range. If that fails too, that part stays
//  off (state 7). -hcresolve forces the signature path, -hcnoresolve the table only. debug.hc_selftest reports the result.
//  Requires E-cores to be SMT primaries: with CpuTopologyRebuild's default mode (E-cores reported as SMT siblings of the
//  P-cores) the scheduler part disables itself.
#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_mach.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IONotifier.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread_call.h>
#include <sys/sysctl.h>

// ---- log: last lines kept for sysctl debug.hc_log (IOLog of injected kexts often never reaches `log show`)
static char gLog[1536];
static void hcLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void hcLog(const char *fmt, ...) {
	char line[200];
	va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
	SYSLOG("hc", "%s", line);
	size_t used = strlen(gLog), add = strlen(line) + 1;
	if (used + add >= sizeof(gLog)) { gLog[0] = 0; used = 0; }
	strlcat(gLog, line, sizeof(gLog)); strlcat(gLog, "\n", sizeof(gLog));
}

// ---- kernel layout (xnu-12377, macOS 26.7.2/26.7.3). The scheduler and strict-mode entries are replaced at install by
// resolveChooseOffsets()/resolveDualqOffsets() when the table's instruction bytes are not found (newer macOS).
static uint32_t kPrefOff = 0x8a0, kMigOff = 0x8a8;            // pset: preferred / migration bitmask
static uint32_t kSchedPriOff = 0x434, kThBoundProc = 0x4b0;   // thread: sched_pri, bound_processor
static constexpr uint32_t kProcState = 0x00, kProcCurPri = 0x30, kCpuIdOff = 0x48, kRqHighq = 0x00;   // table only
static uint32_t kProcPset = 0x28, kProcMustIdle = 0x71;
static uint32_t kProcBoundRq = 0x268, kProcPrimary = 0x618;   // processor: bound run queue, processor_primary
static uint32_t kPsetMainRq = 0x110, kRqCount = 0x18, kRqQueues = 0x20;   // run_queue
static bool gOffResolved = false, gStrictResolved = false;   // offsets came from signatures, not the table
static constexpr int kQosPolicy = 0x35;     // TASK_POLICY_QOS (policy_internal.h)
static constexpr int kRtPri = 97;           // BASEPRI_RTQUEUES
static constexpr int kStrictMaxPri = 20;    // background/maintenance base priority is 4; above 20 = promoted

static mach_vm_address_t gChOrg = 0, gCtOrg = 0, gAvOrg = 0, gStOrg = 0;
static uint32_t kThAffinityOff = 0x570;   // thread->affinity_set, resolved from choose_starting_pset
static int (*gQos)(void *thread, int flavor) = nullptr;
static void **gProcArray = nullptr;
static int (*gCpuNumber)() = nullptr;
static volatile int gMode = 0;   // hooks pass through (mode 0) until schedInstall() publishes the boot mode
static uint64_t gPMask = 0, gEMask = 0, gLpeMask = 0;   // E = Atom with L3 (compute tile), LP-E = Atom without L3
static uint32_t gState = 0;     // 1 ok, 2 symbols, 3 kernel layout differs, 4 not hybrid / CPU types, 5 route, 6 E not primary, 7 offsets unresolved
static bool gStrictOk = false;
static uint64_t gSt[13] {};     // bg LPE/E/P, fg P/E/LPE, utility LPE/E/P, refused (strict), moved (strict; modes 2/3 to idle E-class), swapped (strict), boost relaxed
static uint64_t gSmtSt[3] {};   // fg: P-prim, P-sec (free sibling), P-sec (contended)
static uint64_t gPPrimMask = 0, gPSecMask = 0;
static uint8_t gSib[64] {};      // HT sibling (same CPUID core id) of each P-secondary
static bool gSmtAware = false;
static volatile int gSmtOn = 1;
static volatile int gTput = 0;   // throughput: bulk foreground spreads across all physical cores (P+E) before HT siblings

// ---- power source auto-mode: batMode on battery, acMode on AC (IOPMPowerSource notification)
static volatile int gBatMode = 4, gAcMode = 2;
static bool gPowerAuto = false;
static volatile uint64_t gEvPwr = 0, gEvWake = 0;   // general-interest callbacks received (power source / root domain)
static IONotifier *gPwrNotifier = nullptr;

// ---- per-CPU probe (CPUID on every CPU, interrupts off)
static uint8_t gCoreType[64] {}, gHasL3[64] {};
static uint32_t gApic[64] {}, gCoreId[64] {}, gL2Id[64] {}, gCache[64][4] {};   // L1i, L1d, L2, L3 bytes
static inline void cpuidx(uint32_t l, uint32_t s, uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) {
	asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(l), "c"(s));
}
static uint32_t shiftFor(uint32_t n) { uint32_t s = 0; while ((1u << s) < n) s++; return s; }
static void hcProbe(void *) {
	const int n = gCpuNumber();
	if (n < 0 || n >= 64) return;
	uint32_t a, b, c, d;
	cpuidx(0x1a, 0, a, b, c, d);
	gCoreType[n] = (uint8_t)(a >> 24);            // 0x40 Core (P), 0x20 Atom (E or LP-E)
	cpuidx(0xb, 0, a, b, c, d);
	gApic[n] = d; gCoreId[n] = d >> (a & 0x1f);   // x2APIC, physical core id
	gHasL3[n] = 0;
	for (uint32_t i = 0; i < 8; i++) {
		cpuidx(4, i, a, b, c, d);
		const uint32_t type = a & 0x1f, level = (a >> 5) & 7;
		if (!type) break;
		const uint32_t size = ((b >> 22) + 1) * (((b >> 12) & 0x3ff) + 1) * ((b & 0xfff) + 1) * (c + 1);
		if (level == 1) gCache[n][type == 2 ? 0 : 1] = size;
		else if (level == 2) { gCache[n][2] = size; gL2Id[n] = gApic[n] >> shiftFor(((a >> 14) & 0xfff) + 1); }
		else if (level == 3) { gCache[n][3] = size; gHasL3[n] = 1; }   // LP-E has no L3 (CPUID.4.3 EAX == 0)
	}
}

template <typename T> static inline T fld(void *p, uint32_t off) { return *reinterpret_cast<volatile T *>((uint8_t *)p + off); }
static inline bool isInMask(uint64_t m, uint32_t id) { return id < 64 && ((m >> id) & 1); }
static inline uint32_t cpuIdOf(void *proc) { return fld<uint32_t>(proc, kCpuIdOff); }
static inline uint64_t effMask() { return gEMask | gLpeMask; }
// LP-E counted as E: two tiers, no pset steering, no perflevel2 (what 0.5.1 does with these cores)
static void lpeAsE(const char *why) {
	hcLog("LP-E 0x%llx counted as E (%s)", gLpeMask, why);
	gEMask |= gLpeMask; gLpeMask = 0;
}
static void *psetOfMask(uint64_t mask) {
	if (!mask || !gProcArray) return nullptr;
	void *p = gProcArray[__builtin_ctzll(mask)];
	return p ? fld<void *>(p, kProcPset) : nullptr;
}
static void *idleCpuIn(uint64_t mask, void *pset) {
	for (uint64_t m = mask; m; m &= m - 1) {
		void *p = gProcArray[__builtin_ctzll(m)];
		if (p && fld<void *>(p, kProcPset) == pset && fld<int>(p, kProcState) == 4) return p;   // PROCESSOR_IDLE
	}
	return nullptr;
}
static inline int fixMode(int m) {
	m = m < 0 ? 0 : m > 4 ? 4 : m;
	if (m == 4 && !gStrictOk) m = 3;      // mode 4 needs the strict hooks
	return m;
}
// P CPUs that strict mode may refuse background on: only those with an E-class core in the same pset. Each pset has its
// own run queue, so refusing on every CPU of a pset would leave its background threads waiting for another pset to steal.
static uint64_t gStrictP = 0;
static uint64_t strictPMask() {
	uint64_t r = 0;
	for (uint64_t p = gPMask; p; p &= p - 1) {
		const uint32_t i = (uint32_t)__builtin_ctzll(p);
		if (!gProcArray[i]) continue;
		for (uint64_t e = effMask(); e; e &= e - 1) {
			void *ep = gProcArray[__builtin_ctzll(e)];
			if (ep && fld<void *>(ep, kProcPset) == fld<void *>(gProcArray[i], kProcPset)) { r |= 1ULL << i; break; }
		}
	}
	return r;
}

// thread class in the current mode: 1 wants efficiency (E/LP-E), 2 wants P, 0 no rule.
// With LP-E online, QoS 1 (MAINTENANCE) is special-cased in the hooks: it always prefers LP-E; BACKGROUND and UTILITY
// prefer E -> P -> LP-E in normal modes and LP-E first only in the low-power mode 4. Without LP-E, cls 1 keeps the
// upstream behaviour (prefer E -> P).
static inline int hcClass(int qos, int mode) {
	switch (qos) {
	case 1: case 2: return 1;                                     // MAINTENANCE, BACKGROUND
	case 3: return mode >= 3 ? 1 : 0;                             // UTILITY
	case 0: case 4: case 5: case 6: return mode >= 2 ? 2 : 0;     // unspecified, LEGACY, USER_INITIATED, USER_INTERACTIVE
	default: return 0;
	}
}
static inline bool strictBg(void *th) {
	if (fld<int16_t>(th, kSchedPriOff) >= kStrictMaxPri) return false;
	const int q = gQos(th, kQosPolicy);
	return q == 1 || q == 2;
}
static void *bestEffCpu(uint64_t mask, void *pset) {   // idle first (LP-E before E), else the one running the lowest priority
	if (void *p = idleCpuIn(gLpeMask & mask, pset)) return p;
	if (void *p = idleCpuIn(gEMask & mask, pset)) return p;
	void *best = nullptr; int bestPri = 1 << 30;
	for (uint64_t m = mask; m; m &= m - 1) {
		void *p = gProcArray[__builtin_ctzll(m)];
		if (!p || fld<void *>(p, kProcPset) != pset) continue;
		const int st = fld<int>(p, kProcState);
		if (st != 5 && st != 6) continue;      // DISPATCHING, RUNNING
		const int pri = fld<int>(p, kProcCurPri);
		if (pri < bestPri) { bestPri = pri; best = p; }
	}
	return best;
}

// ---- starvation guard (mode 4, opt-in hcboost=N): a background thread holding a lock a foreground thread waits for
// can be kept off the P-cores while the foreground thread spins. Strict refusals/moves are counted in a 100 ms window;
// above N, strict mode relaxes until the window ends (mode-3 behaviour), then resumes. Only choose_thread refusals and
// avoid moves count: choose_processor runs for every decision and would saturate the window.
extern "C" void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *result);
static volatile uint32_t gBoostThresh = 0;
static volatile uint64_t gBoostEnd = 0;    // ns, end of the current window
static volatile uint32_t gBoostHits = 0;   // strict actions inside the window
static inline uint64_t hcNowNs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static inline bool boostRelaxed(uint64_t now) { return gBoostThresh && now < gBoostEnd && gBoostHits > gBoostThresh; }
static inline void boostCount(uint64_t now) {
	if (now >= gBoostEnd) { gBoostEnd = now + 100000000ULL; gBoostHits = 0; }
	__sync_fetch_and_add(&gBoostHits, 1);
}
// true: strict action may go ahead (and was counted); false: the guard relaxed this one
static inline bool boostAllow() {
	if (!gBoostThresh) return true;
	const uint64_t now = hcNowNs();
	if (boostRelaxed(now)) { __sync_fetch_and_add(&gSt[12], 1); return false; }
	boostCount(now);
	return true;
}

// ---- hooks
// choose_starting_pset(node, thread, &processor_hint): with one pset per LLC cache, a thread keeps starting from its last
// processor's pset, so a foreground thread that once spilled to the LP-E pset would stay there while P cores are idle
// (and background would stick to P+E). Pick the starting pset by class instead; choose_processor_smt still scans every
// pset when the preferred one has no candidate. Respect explicit affinity sets and never touch realtime threads.
static void *stHook(void *node, void *thread, void **hint) {
	void *pset = FunctionCast(stHook, gStOrg)(node, thread, hint);
	const int mode = gMode;
	if (mode <= 0 || !gLpeMask || fld<int16_t>(thread, kSchedPriOff) >= kRtPri || fld<void *>(thread, kThAffinityOff))
		return pset;
	const int qos = gQos(thread, kQosPolicy), cls = hcClass(qos, mode);
	if (!cls) return pset;
	// LP-E present: MAINTENANCE (qos 1) always starts in the LP-E pset; other class 1 work starts in the E pset
	// (E -> P -> LP-E) in normal modes and in the LP-E pset in the low-power mode 4; foreground starts at P.
	void *target;
	if (cls == 2) target = psetOfMask(gPMask);
	else if (qos == 1 || mode >= 4) target = psetOfMask(gLpeMask);
	else target = psetOfMask(gEMask ? gEMask : gPMask);
	if (target && target != pset) {
		if (hint && *hint && fld<void *>(*hint, kProcPset) != target) *hint = nullptr;
		pset = target;
	}
	return pset;
}
static void *chHook(void *pset, void *processor, void *thread, void *options) {   // choose_processor_smt
	const int mode = gMode;
	if (mode <= 0 || fld<int16_t>(thread, kSchedPriOff) >= kRtPri) return FunctionCast(chHook, gChOrg)(pset, processor, thread, options);
	const int qos = gQos(thread, kQosPolicy), cls = hcClass(qos, mode);
	if (!cls) return FunctionCast(chHook, gChOrg)(pset, processor, thread, options);
	auto pref = reinterpret_cast<volatile uint64_t *>((uint8_t *)pset + kPrefOff);
	auto mig = reinterpret_cast<volatile uint64_t *>((uint8_t *)pset + kMigOff);
	uint64_t fgP = 0;   // uncontended-P mask for the foreground post-check when LP-E is present
	const bool lpeFirst = gLpeMask && cls == 1 && (qos == 1 || mode >= 4);   // MAINTENANCE, or low-power mode 4
	if (cls == 1) {
		if (lpeFirst) {
			*pref = gLpeMask; *mig = gPMask | gEMask;   // LP-E > E > P (also drops an idle-E hint when LP-E is idle)
		} else if (gLpeMask) {
			*pref = gEMask; *mig = gLpeMask;            // normal background/utility: E > P > LP-E
		} else {
			*pref = gEMask; *mig = gPMask;              // upstream two-tier behaviour
		}
	} else if (gTput && gSmtAware && gSmtOn) {
		// throughput: P-primaries first (preferred), then E-cores and LP-E (neither preferred nor avoided), and only
		// then P HT siblings (avoided). Heavily threaded batch work (compiles, renders) uses every physical core, since
		// a real E/LP-E core beats a P-core HT sibling that shares execution, while a lone thread still gets a P-core.
		*pref = gPPrimMask;
		*mig = gPSecMask;
		fgP = gPPrimMask;
	} else if (gSmtAware && gSmtOn) {
		// SMT-aware foreground: prefer all P, avoid E-class + P-secondaries whose sibling is busy (contended HT)
		uint64_t avoid = effMask();
		for (uint64_t m = gPSecMask; m; m &= m - 1) {
			const uint32_t s = (uint32_t)__builtin_ctzll(m);
			void *sp = gProcArray[s];
			if (!sp) continue;
			void *pr = gProcArray[gSib[s]];
			if (pr && fld<int>(pr, kProcState) >= 5) avoid |= 1ULL << s;   // sibling dispatching/running
		}
		*pref = gPMask & ~avoid;   // contended P-secondaries leave the preferred set too
		*mig = avoid;
		fgP = *pref;
	} else {
		*pref = gPMask;
		*mig = effMask();
		fgP = gPMask;
	}
	void *r = FunctionCast(chHook, gChOrg)(pset, processor, thread, options);
	*pref = 0; *mig = 0;
	if (r && gLpeMask) {
		// The kernel's last-CPU hint fast path only looks at the migration mask, so enforce the tier order among the
		// idle CPUs here. class 1: LP-E > E > P for MAINTENANCE / low-power modes, E > P > LP-E otherwise;
		// class 2: P > E > LP-E (contended P HT siblings last).
		// choose_processor_smt() scans all psets and returns with the *returned* processor's pset locked (it can differ
		// from the starting pset), so candidates must share r's pset: its lock is the one held here, and returning a
		// processor from another pset makes thread_setrun unlock the wrong pset ticket lock.
		void *rpset = fld<void *>(r, kProcPset);
		const uint32_t id = cpuIdOf(r);
		void *b = nullptr;
		if (cls == 1) {
			if (lpeFirst) {
				if (!isInMask(gLpeMask, id)) b = idleCpuIn(gLpeMask, rpset);
				if (!b && isInMask(gPMask, id)) b = idleCpuIn(gEMask, rpset);
			} else {
				const int rank = isInMask(gEMask, id) ? 0 : isInMask(gPMask, id) ? 1 : isInMask(gLpeMask, id) ? 2 : 3;
				if (rank > 0) b = idleCpuIn(gEMask, rpset);
				if (!b && rank > 1) b = idleCpuIn(gPMask, rpset);
				if (!b && rank > 2) b = idleCpuIn(gLpeMask, rpset);
			}
		} else {
			const int rank = isInMask(fgP, id) ? 0 : isInMask(gEMask, id) ? 1 : isInMask(gLpeMask, id) ? 2 : 3;
			if (rank > 0) b = idleCpuIn(fgP, rpset);
			if (!b && rank > 1) b = idleCpuIn(gEMask, rpset);
			if (!b && rank > 2) b = idleCpuIn(gLpeMask, rpset);
		}
		if (b) r = b;
	}
	if (r && mode >= 4 && gStrictOk && cls == 1 && qos != 3 && strictBg(thread) && !(gBoostThresh && boostRelaxed(hcNowNs()))) {
		if (isInMask(gPMask, cpuIdOf(r)))
			if (void *e = bestEffCpu(effMask(), fld<void *>(r, kProcPset))) { r = e; gSt[11]++; }
	}
	if (r) {
		const uint32_t id = cpuIdOf(r);
		const bool p = isInMask(gPMask, id), lpe = isInMask(gLpeMask, id);
		if (cls == 2) gSt[3 + (p ? 0 : lpe ? 2 : 1)]++;
		else if (qos == 3) gSt[6 + (lpe ? 0 : p ? 2 : 1)]++;
		else gSt[0 + (lpe ? 0 : p ? 2 : 1)]++;
		if (cls == 2 && gSmtAware && gSmtOn && p) {
			if ((gPPrimMask >> id) & 1) gSmtSt[0]++;
			else {
				void *pr = gProcArray[gSib[id]];
				gSmtSt[pr && fld<int>(pr, kProcState) >= 5 ? 2 : 1]++;
			}
		}
	}
	return r;
}
// sched_dualq_choose_thread(processor, priority): thread_select passes only rdi/esi (the original ignores the rest)
static void *ctHook(void *processor, int priority, void *prev, int reason) {
	if (gMode >= 4 && isInMask(gStrictP, cpuIdOf(processor)) && fld<int>(processor, kProcBoundRq + kRqCount) == 0) {
		uint8_t *rq = fld<uint8_t *>(processor, kProcPset) + kPsetMainRq;
		const int hq = fld<int>(rq, kRqHighq);
		if (fld<int>(rq, kRqCount) > 0 && hq >= priority && hq >= 0 && hq < 128) {
			void *head = fld<void *>(rq, kRqQueues + (uint32_t)hq * 8);   // runq_links is the first field of a thread
			if (head && strictBg(head) && boostAllow()) {
				*reinterpret_cast<volatile bool *>((uint8_t *)processor + kProcMustIdle) = true;   // or thread_select spins
				gSt[9]++;
				return nullptr;
			}
		}
	}
	return FunctionCast(ctHook, gCtOrg)(processor, priority, prev, reason);
}
static bool avHook(void *processor, void *thread, int reason) {   // sched_dualq_thread_avoid_processor
	if (FunctionCast(avHook, gAvOrg)(processor, thread, reason)) return true;
	const uint32_t pid = cpuIdOf(processor);
	if (gMode < 2 || !isInMask(gPMask, pid) || fld<void *>(thread, kThBoundProc) == processor || !strictBg(thread)) return false;
	if (gMode >= 4 && isInMask(gStrictP, pid)) { if (!boostAllow()) return false; gSt[10]++; return true; }
	if (idleCpuIn(effMask(), fld<void *>(processor, kProcPset))) { gSt[10]++; return true; }   // modes 2/3: only when an E-class core is idle in the same pset
	return false;
}

// ---- hw.perflevel
static volatile int gPerfOn = 2;   // 0 off, 1 all, 2 all but machdep.cpu totals (default: About This Mac maps machdep.cpu.core_count + SMBIOS type to a marketing name, 10 cores -> "Xeon W 10-Core"), 3 all but hw.physicalcpu
static uint32_t gTyLog[3] {}, gTyPhys[3] {}, gTyL2Share[3] {}, gTyCache[3][4] {};
static bool gPerf2On = false;   // hw.perflevel2 (LP-E) node created at runtime
static constexpr int kCtlFlagPermanent = 0x00200000;   // CTLFLAG_PERMANENT (XNU_KERNEL_PRIVATE only)
static sysctl_oid_list gPerf2Kids;
static sysctl_oid gPerf2Node, gPerf2Oids[16];
static sysctl_handler_t gHwGeneric = nullptr;
static constexpr int kHwNPerf = 10 | (1 << 30), kHwPerfFlag = 1 << 29;   // HW_NPERFLEVELS, CTLHW_PERFLEVEL (kern_mib.c)
static int perfHandler SYSCTL_HANDLER_ARGS {
	if (!gPerfOn) return gHwGeneric(oidp, arg1, arg2, req);
	if (arg2 == kHwNPerf) return sysctl_handle_int(oidp, nullptr, gPerf2On ? 3 : 2, req);
	if (!(arg2 & kHwPerfFlag)) return gHwGeneric(oidp, arg1, arg2, req);
	const int t = (int)(intptr_t)arg1 >= 0 && (int)(intptr_t)arg1 <= 2 ? (int)(intptr_t)arg1 : 0;
	int v;
	switch (arg2 & 0xff) {
	case 11: case 12: v = (int)gTyPhys[t]; break;          // physicalcpu(_max)
	case 13: case 14: v = (int)gTyLog[t]; break;           // logicalcpu(_max)
	case 15: v = (int)gTyCache[t][0]; break;               // l1icachesize
	case 16: v = (int)gTyCache[t][1]; break;               // l1dcachesize
	case 17: v = (int)gTyCache[t][2]; break;               // l2cachesize
	case 18: v = (int)gTyL2Share[t]; break;                // cpusperl2
	case 19: v = (int)gTyCache[t][3]; break;               // l3cachesize
	case 20: v = (int)(gTyLog[0] + gTyLog[1] + gTyLog[2]); break;      // cpusperl3
	case 21: { char nm[16]; strlcpy(nm, t == 0 ? "Performance" : t == 1 ? "Efficiency" : "Low Power", sizeof(nm)); return sysctl_handle_string(oidp, nm, 0, req); }
	default: return gHwGeneric(oidp, arg1, arg2, req);
	}
	return sysctl_handle_int(oidp, nullptr, v, req);
}

// ---- package totals: the kernel builds its topology from CPUID leaf 1/4 "per package" fields, which on hybrid Intel
// are maximum addressable ids (128/128), so it sees 1 thread per core and reports every HT thread as a physical core
// (hw.physicalcpu = machdep.cpu.core_count = 16 on 6P+HT / 4E). The scheduler topology is built before any kext loads
// and stays as is (SMT is handled by the choose_processor hook); only the reported totals are corrected here.
enum { kTopoPhys, kTopoCores, kTopoLogical, kTopoN = 6 };
static sysctl_oid *gTopoOid[kTopoN] {};
static sysctl_handler_t gTopoOrg[kTopoN] {};
static int gTopoKind[kTopoN] {};
static int topoHandler SYSCTL_HANDLER_ARGS {
	for (int i = 0; i < kTopoN; i++) {
		if (gTopoOid[i] != oidp) continue;
		const bool isHw = gTopoKind[i] == kTopoPhys;
		if (!gPerfOn || (gPerfOn == 2 && !isHw) || (gPerfOn == 3 && isHw)) return gTopoOrg[i](oidp, arg1, arg2, req);
		const int v = gTopoKind[i] == kTopoLogical ? (int)(gTyLog[0] + gTyLog[1] + gTyLog[2]) : (int)(gTyPhys[0] + gTyPhys[1] + gTyPhys[2]);
		return sysctl_handle_int(oidp, nullptr, v, req);
	}
	return EINVAL;
}

// ---- occupancy sampler: hc_stat's choice counters count scheduler decisions, not time (a thread that stays on an
// E-core makes few choices, one that keeps contending for P-cores makes thousands, and every foreground thread of the
// system counts). Writing N > 0 to debug.hc_stat zeroes the counters and samples every CPU's state every 10 ms for N
// seconds (max 3600), so hc_stat also shows how many cores were busy on average. Off otherwise: no periodic wakeups.
// The CPU running the sampler cannot see what it interrupted and is left out (counted idle), so with every CPU busy
// the averages read up to one logical CPU low.
static thread_call_t gOccTc = nullptr;
static volatile uint64_t gOccEnd = 0;   // mach_absolute_time deadline, 0 = off
static uint64_t gOcc[6] {};             // samples, busy P physical cores, P cores with both HT threads busy, busy E-cores, busy LP-E cores, samples with an idle E-class core while an HT pair is busy
static void occSample() {
	const int self = gCpuNumber();
	auto busy = [self](uint32_t i) {
		void *p = gProcArray[i];
		if (!p || (int)i == self) return false;
		const int st = fld<int>(p, kProcState);
		return st == 5 || st == 6;   // DISPATCHING, RUNNING
	};
	uint64_t pBusy = 0, pBoth = 0, eBusy = 0, eIdle = 0, lBusy = 0, lIdle = 0;
	const uint64_t phys = gSmtAware ? gPPrimMask : gPMask;   // without HT pairs every P CPU is its own core
	for (uint64_t m = phys; m; m &= m - 1) {
		const uint32_t i = (uint32_t)__builtin_ctzll(m);
		bool b0 = busy(i), b1 = false;
		if (gSmtAware)
			for (uint64_t s = gPSecMask; s; s &= s - 1) {
				const uint32_t j = (uint32_t)__builtin_ctzll(s);
				if (gSib[j] == i) { b1 = busy(j); break; }
			}
		if (b0 || b1) pBusy++;
		if (b0 && b1) pBoth++;
	}
	for (uint64_t m = gEMask; m; m &= m - 1) {
		const uint32_t i = (uint32_t)__builtin_ctzll(m);
		if (busy(i)) eBusy++;
		else if ((int)i != self) eIdle++;
	}
	for (uint64_t m = gLpeMask; m; m &= m - 1) {
		const uint32_t i = (uint32_t)__builtin_ctzll(m);
		if (busy(i)) lBusy++;
		else if ((int)i != self) lIdle++;
	}
	gOcc[0]++; gOcc[1] += pBusy; gOcc[2] += pBoth; gOcc[3] += eBusy; gOcc[4] += lBusy;
	if ((eIdle || lIdle) && pBoth) gOcc[5]++;
}
static void occTick(thread_call_param_t, thread_call_param_t) {
	const uint64_t end = gOccEnd;
	if (!end || mach_absolute_time() >= end) { gOccEnd = 0; return; }
	occSample();
	uint64_t dl; clock_interval_to_deadline(10, kMillisecondScale, &dl); thread_call_enter_delayed(gOccTc, dl);
}

// ---- sysctls
static int modeSysctl SYSCTL_HANDLER_ARGS {
	int v = gMode; const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) {
		if (gState != 1) return EINVAL;
		gMode = fixMode(v);
		hcLog("mode %d", gMode);
	}
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, modeSysctl, "I", "");
static int statSysctl SYSCTL_HANDLER_ARGS {
	if (req->newptr) {   // any write zeroes the counters; N > 0 also samples occupancy for N seconds (0 stops it)
		char in[16] {};
		const size_t n = req->newlen < sizeof(in) - 1 ? req->newlen : sizeof(in) - 1;
		if (n && SYSCTL_IN(req, in, n)) return EINVAL;
		uint32_t secs = 0;
		for (size_t i = 0; i < n && in[i] >= '0' && in[i] <= '9' && secs < 3600; i++) secs = secs * 10 + (uint32_t)(in[i] - '0');
		if (secs > 3600) secs = 3600;
		gOccEnd = 0;
		for (int i = 0; i < 13; i++) gSt[i] = 0;
		for (int i = 0; i < 3; i++) gSmtSt[i] = 0;
		for (int i = 0; i < 6; i++) gOcc[i] = 0;
		gEvPwr = 0; gEvWake = 0;
		if (secs && gOccTc && gState == 1) {
			uint64_t end; clock_interval_to_deadline(secs, kSecondScale, &end);
			gOccEnd = end;
			thread_call_enter(gOccTc);
		}
		return 0;
	}
	char s[1024];
	int len = snprintf(s, sizeof(s), "state %u%s%s%s mode %d%s P 0x%llx E 0x%llx LPE 0x%llx off %s | bg LPE/E/P %llu/%llu/%llu | fg P/E/LPE %llu/%llu/%llu | utility LPE/E/P %llu/%llu/%llu | moved %llu | strict refused %llu swapped %llu boost %llu | ev pwr %llu wake %llu | smt prim %llu sec-free %llu sec-cont %llu",
	         gState, gStrictOk ? " strict-ok" : "", gSmtAware ? (gSmtOn ? " smt" : " smt-off") : "", gTput ? " tput" : "",
	         gMode, gPowerAuto ? " auto" : "", gPMask, gEMask, gLpeMask, gOffResolved || gStrictResolved ? "sig" : "tab",
	         gSt[0], gSt[1], gSt[2], gSt[3], gSt[4], gSt[5], gSt[6], gSt[7], gSt[8], gSt[10], gSt[9], gSt[11], gSt[12],
	         (unsigned long long)gEvPwr, (unsigned long long)gEvWake, gSmtSt[0], gSmtSt[1], gSmtSt[2]);
	if (const uint64_t ns = gOcc[0]; ns && len > 0 && (size_t)len < sizeof(s)) {
		auto avg = [ns](uint64_t v) { return v * 100 / ns; };   // hundredths of a core
		const uint64_t p = avg(gOcc[1]), h = avg(gOcc[2]), e = avg(gOcc[3]), l = avg(gOcc[4]), w = gOcc[5] * 100 / ns;
		snprintf(s + len, sizeof(s) - (size_t)len, " | occ%s %llu smp: P %llu.%02llu/%u (HT pair %llu.%02llu) E %llu.%02llu/%u LPE %llu.%02llu/%u, E-class idle while HT pair busy %llu%%",
		         gOccEnd ? " running" : "", ns, p / 100, p % 100, (unsigned)__builtin_popcountll(gSmtAware ? gPPrimMask : gPMask),
		         h / 100, h % 100, e / 100, e % 100, (unsigned)__builtin_popcountll(gEMask),
		         l / 100, l % 100, (unsigned)__builtin_popcountll(gLpeMask), w);
	}
	return sysctl_handle_string(oidp, s, 0, req);
}
SYSCTL_PROC(_debug, OID_AUTO, hc_stat, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, statSysctl, "A", "");
static int perfSysctl SYSCTL_HANDLER_ARGS {
	int v = gPerfOn; const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) gPerfOn = v >= 0 && v <= 3 ? v : 1;
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_perf, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, perfSysctl, "I", "");
static int logSysctl SYSCTL_HANDLER_ARGS { return sysctl_handle_string(oidp, gLog, 0, req); }
static int boostSysctl SYSCTL_HANDLER_ARGS {
	int v = (int)gBoostThresh; const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) {
		if (v < 0 || v > 4096) return EINVAL;
		gBoostThresh = (uint32_t)v; gBoostHits = 0; gBoostEnd = 0;
		hcLog("strict guard: %d actions per 100 ms%s", v, v ? "" : " (off)");
	}
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_boost, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, boostSysctl, "I", "");
static int selftestSysctl SYSCTL_HANDLER_ARGS {   // consistency of what was installed, without touching the scheduler
	char s[320];
	int ok = gState == 1 && gPMask && effMask() && !(gPMask & gEMask) && !(gPMask & gLpeMask) && !(gEMask & gLpeMask) &&
	         kMigOff == kPrefOff + 8 && kSchedPriOff && kProcPrimary && (!gLpeMask || gStrictOk);
	for (uint64_t m = gPSecMask; m && ok; m &= m - 1) if (!((gPPrimMask >> gSib[__builtin_ctzll(m)]) & 1)) ok = 0;
	if (gPPrimMask & gPSecMask) ok = 0;
	snprintf(s, sizeof(s), "%s state %u choose %s pref 0x%x mig 0x%x pri 0x%x prim 0x%x | strict %s%s pset 0x%x mainrq 0x%x boundrq 0x%x rq 0x%x/0x%x mustidle 0x%x boundproc 0x%x",
	         ok ? "ok" : "FAIL", gState, gOffResolved ? "sig" : "tab", kPrefOff, kMigOff, kSchedPriOff, kProcPrimary,
	         gStrictOk ? "on " : "off ", gStrictResolved ? "sig" : "tab", kProcPset, kPsetMainRq, kProcBoundRq, kRqCount, kRqQueues, kProcMustIdle, kThBoundProc);
	return sysctl_handle_string(oidp, s, 0, req);
}
SYSCTL_PROC(_debug, OID_AUTO, hc_selftest, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, selftestSysctl, "A", "");
SYSCTL_PROC(_debug, OID_AUTO, hc_log, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, logSysctl, "A", "");
static int smtSysctl SYSCTL_HANDLER_ARGS {
	int v = gSmtOn; const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) { gSmtOn = v ? 1 : 0; hcLog("smt %s", gSmtOn ? "on" : "off"); }
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_smt, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, smtSysctl, "I", "");
static int tputSysctl SYSCTL_HANDLER_ARGS {
	int v = gTput; const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) { gTput = v ? 1 : 0; hcLog("throughput %s", gTput ? "on" : "off"); }
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_tput, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, tputSysctl, "I", "");
// ---- power source: IOPMPowerSource publishes once at boot; the mode is driven by its general-interest message
// (kIOPMMessageBatteryStatusHasChanged, sent from updateStatus when ExternalConnected etc. change) and by
// kIOMessageSystemHasPoweredOn on IOPMrootDomain after wake. A 60 s watchdog re-reads the source in case a driver
// misses an event. The mode changes only when the source changes, so a manual debug.hc_mode stays until the next
// plug/unplug.
static IOService *gPwrSrc = nullptr;
static IONotifier *gPwrInterest = nullptr, *gWakeInterest = nullptr;
static thread_call_t gPwrTc = nullptr;
static volatile int gLastAC = -1;
static void pwrCheck() {
	if (!gPowerAuto || gState != 1 || !gPwrSrc) return;
	auto conn = OSDynamicCast(OSBoolean, gPwrSrc->getProperty("ExternalConnected"));
	if (!conn) return;
	const int ac = conn->isTrue() ? 1 : 0;
	if (ac == gLastAC) return;
	gLastAC = ac;
	gMode = fixMode(ac ? gAcMode : gBatMode);
	hcLog("power %s -> mode %d", ac ? "AC" : "battery", gMode);
}
static IOReturn pwrInterestHandler(void *, void *, UInt32 messageType, IOService *, void *, vm_size_t) {
	__sync_fetch_and_add(&gEvPwr, 1);
	if (messageType == kIOPMMessageBatteryStatusHasChanged) pwrCheck();
	return kIOReturnSuccess;
}
static IOReturn wakeInterestHandler(void *, void *, UInt32 messageType, IOService *, void *, vm_size_t) {
	__sync_fetch_and_add(&gEvWake, 1);
	if (messageType == kIOMessageSystemHasPoweredOn || messageType == kIOMessageSystemWillPowerOn) pwrCheck();
	return kIOReturnSuccess;
}
static void pwrTick(thread_call_param_t, thread_call_param_t) {   // 60 s safety poll; events drive the mode
	pwrCheck();
	uint64_t dl; clock_interval_to_deadline(60, kSecondScale, &dl); thread_call_enter_delayed(gPwrTc, dl);
}
static void watchPowerSource() {
	if (!gPwrSrc) return;
	if (!gPwrInterest) {
		gPwrInterest = gPwrSrc->registerInterest(gIOGeneralInterest, pwrInterestHandler, nullptr, nullptr);
		hcLog("power: interest %s on %s", gPwrInterest ? "registered" : "failed", gPwrSrc->getName());
	}
	pwrCheck();
}
static void watchWake() {
	if (gWakeInterest) return;
	IOPMrootDomain *rd = IOService::getPMRootDomain();
	if (!rd) { hcLog("power: no IOPMrootDomain for wake interest"); return; }
	gWakeInterest = rd->registerInterest(gIOGeneralInterest, wakeInterestHandler, nullptr, nullptr);
	hcLog("power: wake interest %s", gWakeInterest ? "registered" : "failed");
}
// power auto-mode: "bat,ac" e.g. "4,2" or "0" to disable
static int powerSysctl SYSCTL_HANDLER_ARGS {
	char buf[16];
	snprintf(buf, sizeof(buf), gPowerAuto ? "%d,%d" : "0", gBatMode, gAcMode);
	const int e = sysctl_handle_string(oidp, buf, sizeof(buf), req);
	if (!e && req->newptr) {
		int b, a;
		if (buf[0] == '0' && (buf[1] == 0 || buf[1] == '\n')) {
			gPowerAuto = false;
			hcLog("power auto off");
		} else if (sscanf(buf, "%d,%d", &b, &a) == 2 && b >= 0 && b <= 4 && a >= 0 && a <= 4) {
			gBatMode = b; gAcMode = a; gLastAC = -1; gPowerAuto = true;
			hcLog("power auto bat=%d ac=%d", gBatMode, gAcMode);
			pwrCheck();
		}
	}
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_power, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, powerSysctl, "A", "");

// ---- package PL1 (long-term power limit) in MCHBAR, per power source. Optional, off unless hcpl1= is given.
// The package power limit lives in two places: MSR 0x610 and the MMIO copy PKG_RAPL_LIMIT (MCHBAR + 0x59A0); the CPU
// uses the lower of the two. Many laptop BIOSes set the MMIO PL1 to the TDP (e.g. 55 W on an i5-13450HX) and leave the
// real limit to the vendor's Windows software (Intel DTT, OEM power tools), which raises it on AC. macOS has none of
// that, so the package stays at the TDP. This writes only the MMIO PL1 (bits 14:0 + enable bit 15), never the MSR, PL2,
// time windows or the lock bit, and never when the BIOS locked the register (bit 63).
//   hcpl1=B,A   watts on battery (B) and on AC (A); 0 = leave the BIOS value; "msr" = copy the MSR 0x610 PL1 (lifts
//               only the MMIO cap, adds no number of its own). E.g. hcpl1=55,157 or hcpl1=0,msr. Without a battery
//               (desktop) the AC value is used.
//   debug.hc_pl1       (root) read: config; write "B,A" (auto), "N" (manual N W until the next "B,A"), "off" (BIOS value
//                      back, stop managing)
//   debug.hc_pl1_info  source, target, MMIO and MSR limits, effective limit, lock, TDP, cTDP levels, writes
// The source is polled every 5 s (the same IOPMPowerSource as hcpower); each round re-applies the target if anything
// changed it (sleep/wake, other software) and counts that as a rewrite.
static constexpr int kPl1Bios = 0, kPl1Msr = -1;
static int gPl1Bat = kPl1Bios, gPl1Ac = kPl1Bios, gPl1Manual = 0;   // manual: W > 0 overrides both while set
static bool gPl1On = false;
static volatile uint32_t *gMch = nullptr;   // MCHBAR + 0x5000, one page
static IOMemoryMap *gMchMap = nullptr;
static uint32_t gPl1Orig = 0, gPl1Unit = 3;   // BIOS value of the MMIO low dword; power unit = 1/2^n W (MSR 0x606)
static int gPl1Src = -1;                       // -1 unknown, 0 battery, 1 AC, 2 no battery (treated as AC)
static uint32_t gPl1St[4] {};                  // writes, rewrites, rounds, mapping failures
static thread_call_t gPl1Tc = nullptr;
static inline uint64_t rdmsr64(uint32_t m) { uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m)); return (uint64_t(hi) << 32) | lo; }
static inline void wrmsr64(uint32_t m, uint64_t v) { __asm__ volatile("wrmsr" : : "c"(m), "a"((uint32_t)v), "d"((uint32_t)(v >> 32))); }
static inline uint32_t pwW(uint32_t raw) { return (raw & 0x7FFF) >> gPl1Unit; }   // power field -> whole watts
static volatile uint32_t *mchMap() {
	if (gMch) return gMch;
	IOPCIDevice *hb = nullptr;
	if (auto it = IOService::getMatchingServices(IOService::serviceMatching("IOPCIDevice"))) {
		while (auto o = it->getNextObject()) {
			auto d = OSDynamicCast(IOPCIDevice, o);
			if (d && !d->getBusNumber() && !d->getDeviceNumber() && !d->getFunctionNumber()) { hb = d; hb->retain(); break; }
		}
		it->release();
	}
	if (!hb) { gPl1St[3]++; return nullptr; }
	const uint64_t mb = (uint64_t(hb->configRead32(0x4C)) << 32) | hb->configRead32(0x48);
	const uint16_t vendor = hb->configRead16(0);
	hb->release();
	if (vendor != 0x8086 || !(mb & 1)) { gPl1St[3]++; return nullptr; }   // Intel host bridge, MCHBAR enabled
	// physical address: withAddressRange(pa, ..., kernel_task) would treat it as virtual (panic)
	auto md = IOMemoryDescriptor::withPhysicalAddress((mb & ~0x7FFFULL) + 0x5000, 0x1000, kIODirectionInOut);
	if (!md) { gPl1St[3]++; return nullptr; }
	gMchMap = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache); md->release();
	if (!gMchMap) { gPl1St[3]++; return nullptr; }
	gMch = reinterpret_cast<volatile uint32_t *>(gMchMap->getVirtualAddress());
	gPl1Orig = gMch[0x9A0 / 4];
	gPl1Unit = uint32_t(rdmsr64(0x606) & 0xF);
	hcLog("pl1: MCHBAR 0x%llx, MMIO PL1 %u W (BIOS), MSR PL1 %u W%s", mb & ~0x7FFFULL, pwW(gPl1Orig),
	      pwW(uint32_t(rdmsr64(0x610))), (gMch[0x9A4 / 4] >> 31) ? ", MMIO locked: will not write" : "");
	return gMch;
}
static uint32_t pl1Field(int w) {   // target power field (unit steps); 0 = BIOS value
	if (w == kPl1Msr) { const uint32_t m = uint32_t(rdmsr64(0x610)); return (m & 0x8000) ? (m & 0x7FFF) : 0; }
	return w > 0 ? uint32_t(w) << gPl1Unit : 0;
}
static void pl1Apply() {
	gPl1St[2]++;
	if (!gPl1On) return;
	auto p = mchMap();
	if (!p || (p[0x9A4 / 4] >> 31)) return;
	int src = 2;
	if (gPwrSrc) if (auto c = OSDynamicCast(OSBoolean, gPwrSrc->getProperty("ExternalConnected"))) src = c->isTrue() ? 1 : 0;
	const bool same = src == gPl1Src; gPl1Src = src;
	const int w = gPl1Manual > 0 ? gPl1Manual : src ? gPl1Ac : gPl1Bat;
	const uint32_t f = pl1Field(w), cur = p[0x9A0 / 4];
	const uint32_t want = f ? ((cur & ~0x7FFFu) | f | 0x8000u) : gPl1Orig;
	if (cur == want) return;
	if (same && gPl1St[0]) gPl1St[1]++;   // same source, value changed under us
	p[0x9A0 / 4] = want; gPl1St[0]++;
	hcLog("pl1: %s -> %u W", src == 0 ? "battery" : src == 1 ? "AC" : "no battery", pwW(want));
}
static void pl1Tick(thread_call_param_t, thread_call_param_t) {
	pl1Apply();
	uint64_t dl; clock_interval_to_deadline(5, kSecondScale, &dl); thread_call_enter_delayed(gPl1Tc, dl);
}
static bool pl1Parse(const char *s, int &v) {   // "msr" or watts (0 or 10..250)
	if (!strncmp(s, "msr", 3)) { v = kPl1Msr; return true; }
	int n = 0; const char *q = s;
	if (*q < '0' || *q > '9') return false;
	while (*q >= '0' && *q <= '9') n = n * 10 + (*q++ - '0');
	if (n && (n < 10 || n > 250)) return false;
	v = n; return true;
}
static bool pl1ParsePair(const char *s, int &b, int &a) {
	const char *c = strchr(s, ',');
	return c && pl1Parse(s, b) && pl1Parse(c + 1, a);
}
static void pl1Fmt(char *t, size_t n, int w) {
	if (w == kPl1Msr) snprintf(t, n, "msr"); else snprintf(t, n, "%d", w);
}
static int pl1Sysctl SYSCTL_HANDLER_ARGS {
	char buf[24], b[8], a[8];
	pl1Fmt(b, sizeof(b), gPl1Bat); pl1Fmt(a, sizeof(a), gPl1Ac);
	if (!gPl1On) snprintf(buf, sizeof(buf), "off");
	else if (gPl1Manual > 0) snprintf(buf, sizeof(buf), "%d", gPl1Manual);
	else snprintf(buf, sizeof(buf), "%s,%s", b, a);
	const int e = sysctl_handle_string(oidp, buf, sizeof(buf), req);
	if (e || !req->newptr) return e;
	int vb, va;
	if (!strncmp(buf, "off", 3)) {
		gPl1On = false; gPl1Manual = 0;
		if (auto p = mchMap()) if (!(p[0x9A4 / 4] >> 31)) p[0x9A0 / 4] = gPl1Orig;
		hcLog("pl1: off, BIOS value back");
	} else if (pl1ParsePair(buf, vb, va)) {
		gPl1Bat = vb; gPl1Ac = va; gPl1Manual = 0; gPl1Src = -1; gPl1On = true;
		hcLog("pl1: auto %s (battery,AC)", buf);
	} else if (pl1Parse(buf, vb) && vb >= 10) {
		gPl1Manual = vb; gPl1On = true;
		hcLog("pl1: manual %d W", vb);
	} else return EINVAL;
	if (gPl1On && !gPl1Tc && (gPl1Tc = thread_call_allocate(pl1Tick, nullptr))) thread_call_enter(gPl1Tc);
	else pl1Apply();
	return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_pl1, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, pl1Sysctl, "A", "");
static int pl1InfoSysctl SYSCTL_HANDLER_ARGS {
	char t[400]; size_t L = 0;
	auto p = mchMap();
	const uint64_t msr = rdmsr64(0x610);
	const uint32_t mlo = uint32_t(msr), mhi = uint32_t(msr >> 32);
	const char *src = gPl1Src == 0 ? "battery" : gPl1Src == 1 ? "AC" : gPl1Src == 2 ? "no battery (AC)" : "?";
	L += (size_t)snprintf(t + L, sizeof(t) - L, "%s | source %s", gPl1On ? (gPl1Manual > 0 ? "manual" : "auto") : "off", src);
	uint32_t eff = (mlo & 0x8000) ? pwW(mlo) : 0;
	if (p) {
		const uint32_t lo = p[0x9A0 / 4], hi = p[0x9A4 / 4];
		if ((lo & 0x8000) && (!eff || pwW(lo) < eff)) eff = pwW(lo);
		L += (size_t)snprintf(t + L, sizeof(t) - L, " | MMIO PL1 %u W%s PL2 %u W%s (BIOS PL1 %u W) lock %u", pwW(lo), (lo & 0x8000) ? "" : " (off)",
		              pwW(hi), (hi & 0x8000) ? "" : " (off)", pwW(gPl1Orig), hi >> 31);
	} else L += (size_t)snprintf(t + L, sizeof(t) - L, " | MMIO not mapped");
	L += (size_t)snprintf(t + L, sizeof(t) - L, " | MSR PL1 %u W%s PL2 %u W%s lock %u | effective PL1 %u W", pwW(mlo), (mlo & 0x8000) ? "" : " (off)",
	              pwW(mhi), (mhi & 0x8000) ? "" : " (off)", mhi >> 31, eff);
	if (p) L += (size_t)snprintf(t + L, sizeof(t) - L, " | TDP %u W", pwW(p[0x930 / 4]));
	const uint32_t levels = uint32_t(rdmsr64(0xCE) >> 33) & 3;   // MSR_PLATFORM_INFO: number of cTDP levels
	if (levels >= 1) L += (size_t)snprintf(t + L, sizeof(t) - L, " | cTDP L1 %u W", pwW(uint32_t(rdmsr64(0x649))));
	if (levels >= 2) L += (size_t)snprintf(t + L, sizeof(t) - L, " L2 %u W", pwW(uint32_t(rdmsr64(0x64A))));
	snprintf(t + L, sizeof(t) - L, " | writes %u rewrites %u", gPl1St[0], gPl1St[1]);
	return sysctl_handle_string(oidp, t, 0, req);
}
SYSCTL_PROC(_debug, OID_AUTO, hc_pl1_info, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, pl1InfoSysctl, "A", "");
static void pl1Install() {
	uint32_t a0, b0, c0, d0; cpuidx(0, 0, a0, b0, c0, d0);
	if (b0 != 0x756e6547 || d0 != 0x49656e69 || c0 != 0x6c65746e) return;   // GenuineIntel only (MSRs, MCHBAR layout)
	sysctl_register_oid(&sysctl__debug_hc_pl1); sysctl_register_oid(&sysctl__debug_hc_pl1_info);
	char arg[24] {};
	if (!PE_parse_boot_argn("hcpl1", arg, sizeof(arg))) return;
	int b, a;
	if (!pl1ParsePair(arg, b, a)) { hcLog("pl1: bad hcpl1=%s (want B,A: watts, 0 or msr)", arg); return; }
	gPl1Bat = b; gPl1Ac = a; gPl1On = true;
	hcLog("pl1: auto hcpl1=%s", arg);
	if ((gPl1Tc = thread_call_allocate(pl1Tick, nullptr))) { uint64_t dl; clock_interval_to_deadline(5, kSecondScale, &dl); thread_call_enter_delayed(gPl1Tc, dl); }
}

static bool pwrSourcePublished(void *, void *, IOService *svc, IONotifier *) {
	if (!svc || gPwrSrc) return true;
	svc->retain(); gPwrSrc = svc;
	hcLog("power: watching %s", svc->getName());
	watchPowerSource();
	watchWake();
	if (gPwrTc) thread_call_enter(gPwrTc);
	if (gPl1Tc) thread_call_enter(gPl1Tc);
	return true;
}

static bool hasBytes(mach_vm_address_t fn, size_t len, const uint8_t *pat, size_t n) {
	auto p = reinterpret_cast<const uint8_t *>(fn);
	for (size_t i = 0; i + n <= len; i++) if (!memcmp(p + i, pat, n)) return true;
	return false;
}

// ---- offsets from instruction bytes (after the adjirade fork): the struct displacement is a wildcard that is read, not
// compared, so the signature still works when only the layout moves. Every field must come out with ONE value in a
// plausible range across all its matches; anything ambiguous leaves the part off.
static bool matchAt(const uint8_t *p, const uint8_t *pat, uint64_t wild, size_t n) {
	for (size_t i = 0; i < n; i++) if (!((wild >> i) & 1) && p[i] != pat[i]) return false;
	return true;
}
static uint32_t readDisp(const uint8_t *p, size_t len) { uint32_t v = 0; for (size_t i = 0; i < len; i++) v |= (uint32_t)p[i] << (8 * i); return v; }
// the single value of a displacement over every match in [from, to); 0 if none, ambiguous or out of range
static uint32_t sigValue(const uint8_t *base, size_t from, size_t to, const uint8_t *pat, uint64_t wild, size_t n,
                         size_t at, size_t len, uint32_t lo, uint32_t hi, uint32_t align, bool firstOnly = false) {
	uint32_t v = 0;
	for (size_t i = from; i + n <= to; i++) {
		if (!matchAt(base + i, pat, wild, n)) continue;
		const uint32_t d = readDisp(base + i + at, len);
		if (d < lo || d > hi || (d & (align - 1))) continue;
		if (v && d != v) return 0;
		v = d;
		if (firstOnly) break;
	}
	return v;
}
// choose_processor_smt: movq disp32(%r13),%rdx (pset.preferred) / movq disp32(%r13),%rcx (pset.migration = preferred + 8)
// / cmpw $0x61,disp32(%r12) (thread.sched_pri) / movq disp32(%rsi),%r14 (processor.processor_primary)
static bool resolveChooseOffsets(mach_vm_address_t fn) {
	static const uint8_t sPref[] {0x49, 0x8b, 0x95, 0, 0, 0, 0}, sMig[] {0x49, 0x8b, 0x8d, 0, 0, 0, 0};
	static const uint8_t sPri[] {0x66, 0x41, 0x83, 0xbc, 0x24, 0, 0, 0, 0, 0x61}, sPrim[] {0x4c, 0x8b, 0xb6, 0, 0, 0, 0};
	constexpr uint64_t w3 = 0xfULL << 3, w5 = 0xfULL << 5;
	const auto *p = reinterpret_cast<const uint8_t *>(fn);
	const uint32_t pref = sigValue(p, 0, 0x400, sPref, w3, 7, 3, 4, 0x400, 0x1000, 8);
	const uint32_t mig = sigValue(p, 0, 0x400, sMig, w3, 7, 3, 4, 0x400, 0x1000, 8);
	const uint32_t pri = sigValue(p, 0, 0x400, sPri, w5, 10, 5, 4, 0x200, 0x800, 2);
	const uint32_t prim = sigValue(p, 0, 0x40, sPrim, w3, 7, 3, 4, 0x400, 0x800, 8);
	if (!pref || mig != pref + 8 || !pri || !prim || pri == prim) return false;
	kPrefOff = pref; kMigOff = mig; kSchedPriOff = pri; kProcPrimary = prim;
	return gOffResolved = true;
}
// dualq choose_thread: movq disp8(%rdi),%r8 / lea disp32(%r8),%rdi / movl disp32(%rcx),%edx -> processor.pset,
// pset.main_rq, processor.bound_rq; then cmpl $0,disp8(%rdi) run_queue.count, movq disp8(%rdi,%rax,8) run_queue.queues,
// movb $1,disp8(%rcx) processor.must_idle; thread_avoid_processor: movq disp32(%rsi),%r14 thread.bound_processor.
// processor.current_pri stays table-only (movl 0x30(%rsi),%eax is too generic to pin).
static bool resolveDualqOffsets(mach_vm_address_t ct, mach_vm_address_t av, mach_vm_address_t fn) {
	static const uint8_t c1[] {0x4c, 0x8b, 0x47, 0, 0x49, 0x8d, 0xb8, 0, 0, 0, 0, 0x8b, 0x91, 0, 0, 0, 0};
	constexpr uint64_t c1w = (1ULL << 3) | (0xfULL << 7) | (0xfULL << 13);
	static const uint8_t c2[] {0x83, 0x7f, 0, 0x00}, c3[] {0x48, 0x8b, 0x44, 0xc7, 0}, c4[] {0xc6, 0x41, 0, 0x01};
	static const uint8_t a1[] {0x4c, 0x8b, 0xb6, 0, 0, 0, 0}, p1[] {0x8b, 0x46, 0x30};
	const auto *c = reinterpret_cast<const uint8_t *>(ct);
	size_t at = 0x200;
	for (size_t i = 0; i + sizeof(c1) <= 0x200; i++) if (matchAt(c + i, c1, c1w, sizeof(c1))) { at = i; break; }
	if (at == 0x200) return false;
	const uint32_t pset = c[at + 3], mainRq = readDisp(c + at + 7, 4), boundRq = readDisp(c + at + 13, 4);
	if (!pset || (pset & 7) || pset > 0x80 || (mainRq & 7) || mainRq < 0x40 || mainRq > 0x400 || (boundRq & 7) || boundRq <= mainRq || boundRq > 0x800) return false;
	// the first in-range match after c1 (the table's layout puts them +83, +96 and +292 bytes on)
	const uint32_t count = sigValue(c, at, at + 0x300, c2, 1ULL << 2, 4, 2, 1, 0x08, 0x80, 4, true);
	const uint32_t queues = sigValue(c, at, at + 0x300, c3, 1ULL << 4, 5, 4, 1, count + 8, 0x100, 8, true);
	const uint32_t mustIdle = sigValue(c, at, at + 0x300, c4, 1ULL << 2, 4, 2, 1, pset + 8, 0xff, 1, true);
	const uint32_t boundProc = sigValue(reinterpret_cast<const uint8_t *>(av), 0, 0x20, a1, 0xfULL << 3, 7, 3, 4, 0x100, 0x800, 8);
	if (!count || !queues || !mustIdle || !boundProc || !hasBytes(fn, 0x400, p1, sizeof(p1))) return false;
	kProcPset = pset; kPsetMainRq = mainRq; kProcBoundRq = boundRq; kRqCount = count; kRqQueues = queues;
	kProcMustIdle = mustIdle; kThBoundProc = boundProc;
	return gStrictResolved = true;
}

// ---- Activity Monitor labels (10 s after start: the ACPI processor nubs do not exist yet when the patcher loads)
static void dtLabel(thread_call_param_t, thread_call_param_t) {
	auto cpus = IORegistryEntry::fromPath("/cpus", gIODTPlane);
	if (!cpus) { hcLog("labels: IODeviceTree:/cpus not found"); return; }
	uint32_t extra = 64, marked = 0;
	auto it = cpus->getChildIterator(gIODTPlane);
	while (auto c = it ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) {
		const char *loc = c->getLocation();
		int cpu = -1;
		if (loc && *loc) {
			uint32_t apic = 0; bool ok = true;
			for (const char *q = loc; *q; q++) {
				const char h = *q; uint32_t v;
				if (h >= '0' && h <= '9') v = (uint32_t)(h - '0'); else if (h >= 'a' && h <= 'f') v = (uint32_t)(h - 'a' + 10);
				else if (h >= 'A' && h <= 'F') v = (uint32_t)(h - 'A' + 10); else { ok = false; break; }
				apic = apic * 16 + v;
			}
			for (uint32_t n = 0; ok && n < 64; n++)
				if ((((gPMask | gEMask | gLpeMask) >> n) & 1) && gApic[n] == apic) { cpu = (int)n; break; }
		}
		if (cpu >= 0) {
			if (auto ct = OSData::withBytes((gPMask >> cpu) & 1 ? "P" : "E", 2)) { c->setProperty("cluster-type", ct); ct->release(); }
			marked++;
		}
		if (auto num = OSNumber::withNumber(cpu >= 0 ? (uint32_t)cpu : extra++, 32)) { c->setProperty("logical-cpu-id", num); num->release(); }
	}
	OSSafeReleaseNULL(it);
	cpus->release();
	hcLog("labels: %u CPUs marked in IODeviceTree:/cpus (+%u unused ACPI processors moved last)", marked, extra - 64);
}

// Activity Monitor's "Performance"/"Efficiency" labels come from the cluster-type properties above, not
// from the sysctl performance-level nodes, so this runs whether or not hw.perflevel1 exists in the kernel.
static void labelInstall() {
	if (checkKernelArgument("-hcperfoff")) return;
	if (auto tc = thread_call_allocate(dtLabel, nullptr)) {
		uint64_t dl; clock_interval_to_deadline(10, kSecondScale, &dl);
		thread_call_enter_delayed(tc, dl);
	}
}

static sysctl_oid *oidFind(sysctl_oid_list *l, const char *name) {
	if (!l) return nullptr;
	for (sysctl_oid *o = SLIST_FIRST(l); o; o = SLIST_NEXT(o, oid_link)) if (o->oid_name && !strcmp(o->oid_name, name)) return o;
	return nullptr;
}

static void perfInstall(KernelPatcher &patcher) {
	if (checkKernelArgument("-hcperfoff")) return;
	int pv;
	if (PE_parse_boot_argn("hcperf", &pv, sizeof(pv)) && pv >= 0 && pv <= 3) gPerfOn = pv;
	const bool lpeTier = gLpeMask != 0;
	const uint64_t masks[3] = {gPMask, lpeTier ? gEMask : effMask(), gLpeMask};
	for (int t = 0; t < (lpeTier ? 3 : 2); t++) {
		const uint64_t m = masks[t];
		uint32_t cores[64], l2s[64], nc = 0, nl = 0;
		for (uint32_t i = 0; i < 64; i++) {
			if (!((m >> i) & 1)) continue;
			gTyLog[t]++;
			bool dc = false, dl = false;
			for (uint32_t k = 0; k < nc; k++) if (cores[k] == gCoreId[i]) dc = true;
			for (uint32_t k = 0; k < nl; k++) if (l2s[k] == gL2Id[i]) dl = true;
			if (!dc) cores[nc++] = gCoreId[i];
			if (!dl) l2s[nl++] = gL2Id[i];
			if (!gTyCache[t][0]) for (int c = 0; c < 4; c++) gTyCache[t][c] = gCache[i][c];
		}
		gTyPhys[t] = nc;
		gTyL2Share[t] = nl ? gTyLog[t] / nl : 1;
	}
	if (!gTyLog[0] || !gTyLog[1] || !gTyPhys[0] || !gTyPhys[1] || !gTyCache[0][1] || !gTyCache[1][1]) { hcLog("perflevel: incomplete topology"); return; }
	if (lpeTier && (!gTyLog[2] || !gTyPhys[2] || !gTyCache[2][1])) { hcLog("perflevel: incomplete LP-E topology"); return; }
	auto root = reinterpret_cast<sysctl_oid_list *>(patcher.solveSymbol(KernelPatcher::KernelID, "_sysctl__children")); patcher.clearError();
	sysctl_oid *hw = oidFind(root, "hw");
	if (!hw || (hw->oid_kind & CTLTYPE) != CTLTYPE_NODE) { hcLog("perflevel: hw node not found"); return; }
	auto hwl = static_cast<sysctl_oid_list *>(hw->oid_arg1);
	sysctl_oid *np = oidFind(hwl, "nperflevels"), *pl[2] {oidFind(hwl, "perflevel0"), oidFind(hwl, "perflevel1")};
	if (!np || np->oid_arg2 != kHwNPerf || !np->oid_handler || !pl[0] || !pl[1]) {
		// hw.perflevel1 only exists on kernels that registered a second performance level at boot; the
		// Intel kernels here register one ("Standard"). The topology totals and the Activity Monitor
		// labels do not need that node, so they are installed regardless (see labelInstall).
		hcLog("perflevel: nodes differ (nperflevels %s, perflevel0 %s, perflevel1 %s), sysctl level patch skipped",
		      np ? "ok" : "missing", pl[0] ? "ok" : "missing", pl[1] ? "ok" : "missing");
		return;
	}
	gHwGeneric = np->oid_handler;
	sysctl_oid *todo[40]; int nt = 0;
	for (int lv = 0; lv < 2; lv++)
		for (sysctl_oid *o = SLIST_FIRST(static_cast<sysctl_oid_list *>(pl[lv]->oid_arg1)); o; o = SLIST_NEXT(o, oid_link)) {
			if (o->oid_handler != gHwGeneric || !(o->oid_arg2 & kHwPerfFlag) || (int)(intptr_t)o->oid_arg1 != lv || nt >= 39) {
				hcLog("perflevel: child %s differs", o->oid_name ? o->oid_name : "?"); return;
			}
			todo[nt++] = o;
		}
	todo[nt++] = np;
	// package totals (hw.physicalcpu(_max), machdep.cpu.core_count / cores_per_package / logical_per_package)
	int ntp = 0;
	auto addTopo = [&](sysctl_oid_list *l, const char *name, int kind) {
		sysctl_oid *o = l ? oidFind(l, name) : nullptr;
		if (!o || !o->oid_handler || (o->oid_kind & CTLTYPE) != CTLTYPE_INT || ntp >= kTopoN) { hcLog("topology: %s not found", name); return; }
		gTopoOid[ntp] = o; gTopoOrg[ntp] = o->oid_handler; gTopoKind[ntp] = kind; ntp++;
	};
	addTopo(hwl, "physicalcpu", kTopoPhys);
	addTopo(hwl, "physicalcpu_max", kTopoPhys);
	sysctl_oid *md = oidFind(root, "machdep"), *mc = nullptr;
	if (md && (md->oid_kind & CTLTYPE) == CTLTYPE_NODE) mc = oidFind(static_cast<sysctl_oid_list *>(md->oid_arg1), "cpu");
	auto mcl = mc && (mc->oid_kind & CTLTYPE) == CTLTYPE_NODE ? static_cast<sysctl_oid_list *>(mc->oid_arg1) : nullptr;
	addTopo(mcl, "core_count", kTopoCores);
	addTopo(mcl, "cores_per_package", kTopoCores);
	addTopo(mcl, "logical_per_package", kTopoLogical);
	// The kernel statically registers only hw.perflevel0/1. hw.perflevel2 (LP-E) is a clone of the perflevel1 node and its
	// children with arg1 = 2. Everything is prepared here, before the write window: sysctl_register_oid takes a lock that
	// can sleep, and the window runs with interrupts off and a spinlock held. The children go into our own list. The hw
	// list ends in a read-only oid, so the node is linked inside the window with one store, with the number
	// sysctl_register_oid would give it (highest + 1, from 100).
	sysctl_oid *perf2Last = nullptr;
	if (lpeTier) {
		int n2 = 0;
		for (sysctl_oid *o = SLIST_FIRST(static_cast<sysctl_oid_list *>(pl[1]->oid_arg1)); o && n2 < 16; o = SLIST_NEXT(o, oid_link)) {
			gPerf2Oids[n2] = *o;
			gPerf2Oids[n2].oid_parent = &gPerf2Kids;
			gPerf2Oids[n2].oid_link.sle_next = nullptr;
			gPerf2Oids[n2].oid_number = OID_AUTO;
			gPerf2Oids[n2].oid_kind &= ~kCtlFlagPermanent;
			gPerf2Oids[n2].oid_arg1 = (void *)2;
			gPerf2Oids[n2].oid_handler = perfHandler;
			gPerf2Oids[n2].oid_refcnt = 0;
			sysctl_register_oid(&gPerf2Oids[n2]);
			n2++;
		}
		gPerf2Node = *pl[1];
		gPerf2Node.oid_parent = hwl;
		gPerf2Node.oid_link.sle_next = nullptr;
		gPerf2Node.oid_kind &= ~kCtlFlagPermanent;
		gPerf2Node.oid_arg1 = &gPerf2Kids;
		gPerf2Node.oid_arg2 = 0;
		gPerf2Node.oid_name = "perflevel2";
		gPerf2Node.oid_refcnt = 0;
		int num = 100;
		if (n2 > 0)
			for (sysctl_oid *o = SLIST_FIRST(hwl); o; o = SLIST_NEXT(o, oid_link)) {
				if (o->oid_number >= num) num = o->oid_number + 1;
				perf2Last = o;
			}
		gPerf2Node.oid_number = num;
		gPerf2On = perf2Last != nullptr;
	}
	// static sysctl oids are in __DATA_CONST (read-only after boot): a plain store panics
	if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) { gPerf2On = false; hcLog("perflevel: kernel write denied"); return; }
	for (int i = 0; i < nt; i++) todo[i]->oid_handler = perfHandler;
	for (int i = 0; i < ntp; i++) gTopoOid[i]->oid_handler = topoHandler;
	if (perf2Last) __atomic_store_n(&perf2Last->oid_link.sle_next, &gPerf2Node, __ATOMIC_RELEASE);   // hw.perflevel2 goes live
	MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
	sysctl_register_oid(&sysctl__debug_hc_perf);
	hcLog("topology: %d totals -> %u cores / %u threads", ntp, gTyPhys[0] + gTyPhys[1] + gTyPhys[2], gTyLog[0] + gTyLog[1] + gTyLog[2]);
	hcLog("perflevel: %d nodes%s; P %u log/%u phys L1d %u L2 %u x%u, E %u log/%u phys L1d %u L2 %u x%u%s",
	      nt, gPerf2On ? " + perflevel2" : "", gTyLog[0], gTyPhys[0], gTyCache[0][1], gTyCache[0][2], gTyL2Share[0],
	      gTyLog[1], gTyPhys[1], gTyCache[1][1], gTyCache[1][2], gTyL2Share[1],
	      gPerf2On ? "" : " (no LP-E)");
	if (gPerf2On)
		hcLog("perflevel2: LP-E %u log/%u phys L1d %u L2 %u x%u", gTyLog[2], gTyPhys[2], gTyCache[2][1], gTyCache[2][2], gTyL2Share[2]);
}

static void schedInstall(KernelPatcher &patcher, mach_vm_address_t fn) {
	if (checkKernelArgument("-hcschedoff")) { hcLog("scheduler: off (-hcschedoff)"); return; }
	static const uint8_t pPref[] {0x49, 0x8b, 0x95, 0xa0, 0x08, 0x00, 0x00};                      // movq 0x8a0(%r13),%rdx
	static const uint8_t pMig[] {0x49, 0x8b, 0x8d, 0xa8, 0x08, 0x00, 0x00};                       // movq 0x8a8(%r13),%rcx
	static const uint8_t pPri[] {0x66, 0x41, 0x83, 0xbc, 0x24, 0x34, 0x04, 0x00, 0x00, 0x61};     // cmpw $0x61,0x434(%r12)
	static const uint8_t pPrim[] {0x4c, 0x8b, 0xb6, 0x18, 0x06, 0x00, 0x00};                      // movq 0x618(%rsi),%r14
	const bool table = hasBytes(fn, 0x400, pPref, sizeof(pPref)) && hasBytes(fn, 0x400, pMig, sizeof(pMig)) &&
	                   hasBytes(fn, 0x400, pPri, sizeof(pPri)) && hasBytes(fn, 0x40, pPrim, sizeof(pPrim));
	const bool noRes = checkKernelArgument("-hcnoresolve"), forceRes = checkKernelArgument("-hcresolve") && !noRes;
	if ((!table || forceRes) && !noRes) {
		if (!resolveChooseOffsets(fn)) { gState = 7; hcLog("offsets: choose_processor_smt signatures unresolved or ambiguous, not hooked"); return; }
		hcLog("offsets: from signatures, pref 0x%x mig 0x%x pri 0x%x prim 0x%x%s", kPrefOff, kMigOff, kSchedPriOff, kProcPrimary,
		      kPrefOff == 0x8a0 && kSchedPriOff == 0x434 && kProcPrimary == 0x618 ? " (= table)" : "");
	} else if (!table) {
		gState = 3; hcLog("scheduler: choose_processor_smt differs from the 25G332/25G342 table (-hcnoresolve), not hooked"); return;
	}
	// the masks only act on SMT primaries: E-cores reported as SMT siblings (CpuTopologyRebuild default) defeat them
	for (uint64_t m = effMask(); m; m &= m - 1) {
		void *p = gProcArray[__builtin_ctzll(m)];
		if (p && fld<void *>(p, kProcPrimary) != p) { gState = 6; hcLog("scheduler: E-core cpu %d is an SMT secondary (CpuTopologyRebuild?), not hooked", __builtin_ctzll(m)); return; }
	}
	// SMT topology from CPUID (the kernel may see every HT thread as its own core, hw.physicalcpu == logicalcpu, so
	// processor_primary is useless): in each physical P-core (same gCoreId) the lowest CPU number is the primary.
	if (!checkKernelArgument("-hcsmtoff")) {
		for (uint32_t i = 0; i < 64; i++) {
			if (!((gPMask >> i) & 1) || !gProcArray[i]) continue;
			int prim = -1;
			for (uint32_t j = 0; j < i; j++)
				if (((gPMask >> j) & 1) && gProcArray[j] && gCoreId[j] == gCoreId[i]) { prim = (int)j; break; }
			if (prim < 0) gPPrimMask |= 1ULL << i;
			else { gPSecMask |= 1ULL << i; gSib[i] = (uint8_t)prim; }
		}
		gSmtAware = gPPrimMask != 0 && gPSecMask != 0;
		hcLog("SMT: P-prim 0x%llx P-sec 0x%llx%s", gPPrimMask, gPSecMask, gSmtAware ? "" : " (no HT pairs, off)");
	}
	// routeMultiple, not routeFunction: Lilu writes the trampoline (gChOrg/gCtOrg/gAvOrg) before the jump goes live.
	// With routeFunction the jump was live on every CPU before the return value reached the global, and a hook entered
	// in that window called 0 (intermittent early-boot panic, #5). symbol = nullptr + from = address skips the lookup.
	KernelPatcher::RouteRequest chReq(nullptr, chHook, gChOrg);
	chReq.from = fn;
	if (!patcher.routeMultiple(KernelPatcher::KernelID, &chReq, 1)) { gChOrg = 0; gState = 5; patcher.clearError(); hcLog("scheduler: route failed"); return; }
	// strict mode: choose_thread (+0x30) and thread_avoid_processor (+0xf0) of the dualq table; choose_processor (+0x58)
	// pointing at choose_processor_smt confirms the table layout. Both are static and called directly (devirtualized),
	// so the function bodies are routed.
	auto tbl = reinterpret_cast<mach_vm_address_t *>(patcher.solveSymbol(KernelPatcher::KernelID, "_sched_dualq_dispatch")); patcher.clearError();
	if (tbl && tbl[0x58 / 8] == fn) {
		const mach_vm_address_t ct = tbl[0x30 / 8], av = tbl[0xf0 / 8];
		static const uint8_t c1[] {0x4c, 0x8b, 0x47, 0x28, 0x49, 0x8d, 0xb8, 0x10, 0x01, 0x00, 0x00, 0x8b, 0x91, 0x68, 0x02, 0x00, 0x00};
		static const uint8_t c2[] {0x83, 0x7f, 0x18, 0x00};             // cmpl $0,0x18(%rdi)      run_queue.count
		static const uint8_t c3[] {0x48, 0x8b, 0x44, 0xc7, 0x20};       // movq 0x20(%rdi,%rax,8)  run_queue.queues[highq]
		static const uint8_t c4[] {0xc6, 0x41, 0x71, 0x01};             // movb $1,0x71(%rcx)      processor.must_idle
		static const uint8_t a1[] {0x4c, 0x8b, 0xb6, 0xb0, 0x04, 0x00, 0x00};   // movq 0x4b0(%rsi),%r14  thread.bound_processor
		static const uint8_t p1[] {0x8b, 0x46, 0x30};                   // movl 0x30(%rsi),%eax    processor.current_pri
		const bool sTable = ct && av && hasBytes(ct, 0x20, c1, sizeof(c1)) && hasBytes(ct, 0x140, c2, sizeof(c2)) && hasBytes(ct, 0x140, c3, sizeof(c3)) &&
		                    hasBytes(ct, 0x140, c4, sizeof(c4)) && hasBytes(av, 0x20, a1, sizeof(a1)) && hasBytes(fn, 0x400, p1, sizeof(p1));
		const bool sRes = ct && av && (!sTable || forceRes) && !noRes && resolveDualqOffsets(ct, av, fn);
		if (sRes) hcLog("offsets: strict from signatures, pset 0x%x mainrq 0x%x boundrq 0x%x rq 0x%x/0x%x mustidle 0x%x boundproc 0x%x",
		                kProcPset, kPsetMainRq, kProcBoundRq, kRqCount, kRqQueues, kProcMustIdle, kThBoundProc);
		if (sTable || sRes) {
			KernelPatcher::RouteRequest sReqs[] {
				KernelPatcher::RouteRequest(nullptr, ctHook, gCtOrg),
				KernelPatcher::RouteRequest(nullptr, avHook, gAvOrg),
			};
			sReqs[0].from = ct;
			sReqs[1].from = av;
			if (patcher.routeMultiple(KernelPatcher::KernelID, sReqs, 2)) gStrictOk = true;
			patcher.clearError();
		}
	} else patcher.clearError();
	if (!gStrictOk) hcLog("scheduler: strict mode unavailable (table/signature/route)");
	// the LP-E tier reads processor.pset in the hooks; that offset is only verified together with the strict part
	if (gLpeMask && !gStrictOk) lpeAsE("processor.pset offset not verified");
	if (gStrictOk) {
		gStrictP = strictPMask();
		if (gStrictP != gPMask) hcLog("strict: P 0x%llx have no E-class core in their pset, not refused", gPMask & ~gStrictP);
	}
	// with LP-E present, steer the starting pset by QoS class so threads do not stick to the pset of their last CPU
	if (gLpeMask) {
		auto stFn = patcher.solveSymbol(KernelPatcher::KernelID, "_choose_starting_pset"); patcher.clearError();
		static const uint8_t stPro[] {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56};
		bool stOk = stFn && hasBytes(stFn, sizeof(stPro), stPro, sizeof(stPro));
		if (stOk) {
			const auto *p = reinterpret_cast<const uint8_t *>(stFn);
			stOk = false;
			for (size_t i = 0; i + 12 <= 0x40; i++)
				if (p[i] == 0x48 && p[i + 1] == 0x8b && p[i + 2] == 0x86 && p[i + 7] == 0x48 && p[i + 8] == 0x85 && p[i + 9] == 0xc0) {
					const uint32_t v = readDisp(p + i + 3, 4);
					if (v >= 0x100 && v < 0x1000 && !(v & 7)) { kThAffinityOff = v; stOk = true; break; }
				}
		}
		if (stOk) {
			KernelPatcher::RouteRequest stReq(nullptr, stHook, gStOrg);
			stReq.from = stFn;
			if (!patcher.routeMultiple(KernelPatcher::KernelID, &stReq, 1)) { gStOrg = 0; patcher.clearError(); hcLog("scheduler: starting_pset route failed"); }
			else hcLog("scheduler: starting_pset hooked, affinity off 0x%x", kThAffinityOff);
		} else hcLog("scheduler: choose_starting_pset signature differs, pset steering off");
	}
	int m = 2;
	if (PE_parse_boot_argn("hcmode", &m, sizeof(m))) m = fixMode(m);
	if (checkKernelArgument("-hctput")) gTput = 1;
	int boost = 0;
	if (PE_parse_boot_argn("hcboost", &boost, sizeof(boost)) && boost > 0) gBoostThresh = (uint32_t)(boost > 4096 ? 4096 : boost);
	if (gBoostThresh) hcLog("strict guard: relaxes after %u actions per 100 ms", gBoostThresh);
	gOccTc = thread_call_allocate(occTick, nullptr);
	gMode = m;   // published last: every hook and global above is in place
	gState = 1;
	if (gSmtAware) { sysctl_register_oid(&sysctl__debug_hc_smt); sysctl_register_oid(&sysctl__debug_hc_tput); }
	hcLog("scheduler: hooked, mode %d%s%s%s", gMode, gStrictOk ? ", strict available" : "", gSmtAware ? ", SMT aware" : "", gStOrg ? ", pset steering" : "");
}

// ---- optional P-core HWP_REQUEST max correction (-hchwp, off by default)
// Uses a private trampoline in IHC __TEXT and a direct 5-byte jmp, consuming no
// entries from Lilu's shared tempExecutableMemory arena (which is nearly full on
// this config and broke later AppleHDA/SimpleHDA routes when shared).
static bool gHwpOn = false, gHwpRoute = false;
static int gHwpEpp = -1;   // -1 = leave EPP to XCPM
static mach_vm_address_t gHwpOrg = 0;
static uint8_t hwpTramp[32] __attribute__((section("__TEXT,__text"), aligned(16)));

static inline uint64_t hwpRdmsr64(uint32_t m) {
	uint32_t lo, hi;
	__asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m) : "memory");
	return (uint64_t(hi) << 32) | lo;
}
static inline void hwpWrmsr64(uint32_t m, uint64_t v) {
	__asm__ volatile("wrmsr" : : "c"(m), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory", "cc");
}
static inline uint64_t hwpApply(uint64_t req, uint64_t hi, int epp) {
	req = (req & ~(0xFFULL << 8)) | ((hi & 0xFF) << 8) | (1ULL << 62);   // max=hi, maximum valid
	req = (req & ~(0xFFULL << 16)) | (1ULL << 61);                         // desired=0 (auto), valid
	if (epp >= 0) req = (req & ~(0xFFULL << 24)) | ((uint64_t)epp << 24) | (1ULL << 60); // EPP valid
	return req;
}

static int hwpSetMultHook(int cpu) {
	int r = FunctionCast(hwpSetMultHook, gHwpOrg)(cpu);
	if (gHwpOn && gHwpRoute && (hwpRdmsr64(0x770) & 1)) {
		uint64_t cap = hwpRdmsr64(0x771), hi = cap & 0xFF;
		if (hi > 40) {   // P-cores only (P hi=59, E hi=34 on RPL-U)
			uint64_t req = hwpApply(hwpRdmsr64(0x774), hi, gHwpEpp);
			hwpWrmsr64(0x774, req);
		}
	}
	return r;
}

static int hwpSysctl SYSCTL_HANDLER_ARGS {
	int v = gHwpOn ? 1 : 0;
	const int e = sysctl_handle_int(oidp, &v, 0, req);
	if (!e && req->newptr) { gHwpOn = v && gHwpRoute ? true : false; hcLog("hwp %s", gHwpOn ? "on" : "off"); }
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, hc_hwp, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, nullptr, 0, hwpSysctl, "I", "");

static void hwpInstall(KernelPatcher &patcher) {
	sysctl_register_oid(&sysctl__debug_hc_hwp);
	if (!checkKernelArgument("-hchwp")) return;
	int eppVal = -1;
	if (PE_parse_boot_argn("hchwpepp", &eppVal, sizeof(eppVal)) && eppVal >= 0 && eppVal <= 255) gHwpEpp = eppVal;
	auto base = patcher.solveSymbol(KernelPatcher::KernelID, "_xcpm_enable_pstate_ctrs"); patcher.clearError();
	if (!base) { hcLog("hwp: XCPM symbol not found, off"); return; }
	const uint8_t *p = reinterpret_cast<const uint8_t *>(base);
	static const uint8_t wrm[] {0xb9, 0x74, 0x07, 0x00, 0x00, 0x0f, 0x30};
	static const uint8_t pro8[] {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x89, 0xfb};
	static constexpr ptrdiff_t kLo = -0x10000, kHi = 0x10000;
	mach_vm_address_t fn = 0;
	unsigned off = 0;
	const bool hasOff = PE_parse_boot_argn("hchwpoff", &off, sizeof(off)) && off < 0x6000;
	int wrmHits = 0, pairs = 0;
	for (ptrdiff_t i = kLo; i + (ptrdiff_t)sizeof(wrm) <= kHi; i++) {
		bool ok = true;
		for (size_t j = 0; j < sizeof(wrm); j++) if (p[i + j] != wrm[j]) { ok = false; break; }
		if (!ok) continue;
		wrmHits++;
		for (ptrdiff_t k = i - 0x1000; k <= i - (ptrdiff_t)sizeof(pro8) && k >= kLo; k++) {
			bool pok = true;
			for (size_t j = 0; j < sizeof(pro8); j++) if (p[k + j] != pro8[j]) { pok = false; break; }
			if (pok) { pairs++; fn = base + k; hcLog("hwp: pair WRMSR %+ld prologue %+ld", (long)i, (long)k); break; }
		}
	}
	if (hasOff) {
		bool pok = true;
		for (size_t j = 0; j < sizeof(pro8); j++) if (p[off + j] != pro8[j]) { pok = false; break; }
		if (pok) { fn = base + off; hcLog("hwp: explicit offset +0x%x (wrm hits=%d pairs=%d)", off, wrmHits, pairs); }
		else { hcLog("hwp: invalid hchwpoff=%u (no prologue), off", off); return; }
	} else {
		if (pairs != 1) { hcLog("hwp: WRMSR hits=%d valid pairs=%d (expected 1), off", wrmHits, pairs); return; }
		hcLog("hwp: signature resolved, function %+ld", (long)(fn - base));
	}
	if (!fn) return;
	// Build private trampoline: verified 8-byte prologue + jmp fn+8
	int32_t back = (int32_t)((intptr_t)(fn + 8) - (intptr_t)(hwpTramp + 8 + 5));
	int32_t fwd  = (int32_t)((intptr_t)hwpSetMultHook - (intptr_t)(fn + 5));
	if ((int64_t)((intptr_t)(fn + 8) - (intptr_t)(hwpTramp + 13)) != (int64_t)back ||
	    (int64_t)((intptr_t)hwpSetMultHook - (intptr_t)(fn + 5)) != (int64_t)fwd) {
		hcLog("hwp: jmp out of 32-bit range, off"); return;
	}
	if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) { hcLog("hwp: unlock write failed"); return; }
	memcpy(hwpTramp, p + (fn - base), sizeof(pro8));
	hwpTramp[8] = 0xE9; memcpy(hwpTramp + 9, &back, 4);
	MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
	gHwpOrg = reinterpret_cast<mach_vm_address_t>(hwpTramp);
	uint8_t jmp[5] = {0xE9, 0, 0, 0, 0}; memcpy(jmp + 1, &fwd, 4);
	if (patcher.routeBlock(fn, jmp, 5, false, true) != 0) { patcher.clearError(); hcLog("hwp: routeBlock failed"); return; }
	gHwpRoute = true; gHwpOn = true;
	hcLog("hwp: on (private trampoline, max=hi+bit62,des=0+bit61%s)", gHwpEpp >= 0 ? ", EPP override" : "");
}

static void hcInstall(KernelPatcher &patcher) {
	sysctl_register_oid(&sysctl__debug_hc_mode); sysctl_register_oid(&sysctl__debug_hc_stat); sysctl_register_oid(&sysctl__debug_hc_log);
	sysctl_register_oid(&sysctl__debug_hc_selftest); sysctl_register_oid(&sysctl__debug_hc_boost);
	pl1Install();   // independent of the hybrid part: also on non-hybrid Intel CPUs
	if (auto dict = IOService::serviceMatching("IOPMPowerSource")) {   // battery/AC source for hcpower and hcpl1
		gPwrNotifier = IOService::addMatchingNotification(gIOPublishNotification, dict, pwrSourcePublished, nullptr);
		dict->release();
	}
	uint32_t a, b, c, d;
	cpuidx(7, 0, a, b, c, d);
	if (!((d >> 15) & 1)) { gState = 4; hcLog("not a hybrid CPU (CPUID.07H:EDX[15] = 0), nothing to do"); return; }
	auto K = KernelPatcher::KernelID;
	mach_vm_address_t fn = patcher.solveSymbol(K, "_choose_processor_smt"); patcher.clearError();
	gQos = reinterpret_cast<int (*)(void *, int)>(patcher.solveSymbol(K, "_proc_get_effective_thread_policy")); patcher.clearError();
	gProcArray = reinterpret_cast<void **>(patcher.solveSymbol(K, "_processor_array")); patcher.clearError();
	gCpuNumber = reinterpret_cast<int (*)()>(patcher.solveSymbol(K, "_cpu_number")); patcher.clearError();
	auto rdv = reinterpret_cast<void (*)(void (*)(void *), void *)>(patcher.solveSymbol(K, "_mp_rendezvous_no_intrs")); patcher.clearError();
	if (!fn || !gQos || !gProcArray || !gCpuNumber || !rdv) { gState = 2; hcLog("kernel symbols not found"); return; }
	rdv(hcProbe, nullptr);
	for (uint32_t i = 0; i < 64; i++) {
		if (!gProcArray[i]) continue;
		if (fld<uint32_t>(gProcArray[i], kCpuIdOff) != i) { gState = 3; hcLog("processor_array[%u].cpu_id differs: kernel layout unknown", i); return; }
		if (gCoreType[i] == 0x40) gPMask |= 1ULL << i;
		else if (gCoreType[i] == 0x20) {          // Atom: LP-E has no L3 cache (CPUID.4.3 EAX == 0)
			if (gHasL3[i]) gEMask |= 1ULL << i;
			else gLpeMask |= 1ULL << i;
		}
	}
	if (gLpeMask && !gEMask) lpeAsE("no E cores");   // e.g. 4P + 4LP-E: there is no middle tier to keep apart
	else if (gLpeMask && !checkKernelArgument("-hclpe")) lpeAsE("-hclpe not set");
	if (!gPMask || !effMask()) { gState = 4; hcLog("CPU types: P 0x%llx E 0x%llx LPE 0x%llx, need P and E", gPMask, gEMask, gLpeMask); return; }
	hcLog("CPUs: P 0x%llx E 0x%llx LPE 0x%llx%s", gPMask, gEMask, gLpeMask, gLpeMask ? "" : " (two tiers)");
	schedInstall(patcher, fn);
	hwpInstall(patcher);
	perfInstall(patcher);
	labelInstall();
	// power auto-mode: boot-arg hcpower=bat,ac (e.g. hcpower=4,2) enables auto-switching by power source
	char pw[16] {};
	if (PE_parse_boot_argn("hcpower", pw, sizeof(pw))) {
		int pb, pa;
		if (sscanf(pw, "%d,%d", &pb, &pa) == 2 && pb >= 0 && pb <= 4 && pa >= 0 && pa <= 4) {
			gBatMode = pb; gAcMode = pa; gPowerAuto = true;
			hcLog("power auto: bat=%d ac=%d", gBatMode, gAcMode);
		}
	}
	sysctl_register_oid(&sysctl__debug_hc_power);
	if (gState == 1) {
		if ((gPwrTc = thread_call_allocate(pwrTick, nullptr)) && gPwrSrc) thread_call_enter(gPwrTc);
		watchPowerSource();
		watchWake();
	}
}

static const char *bootargOff[] {"-hcoff"};
static const char *bootargDebug[] {"-hcdbg"};
PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,
	bootargOff, arrsize(bootargOff),
	bootargDebug, arrsize(bootargDebug),
	nullptr, 0,
	KernelVersion::Tahoe,
	KernelVersion::Tahoe,
	[]() { lilu.onPatcherLoadForce([](void *, KernelPatcher &patcher) { hcInstall(patcher); }); },
};
