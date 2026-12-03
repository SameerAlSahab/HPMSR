//  HPMSR - derived from SimpleMSR (c) 2018 Juhyung Park, BSD 2-Clause (see LICENSE)
//  Idea for the all-core rendezvous write: nanoant/DisableTurboBoost.kext (MIT).
#include <IOKit/IOLib.h>
#include <i386/proc_reg.h>
#include <pexpert/pexpert.h>
#include "HPMSR.hpp"

extern "C" void mp_rendezvous_no_intrs(void (*action_func)(void *), void *arg);

#define kPowerStates 2
#define kIOPMPowerOff 0
#define super IOService
#define TAG "HPMSR: "

#define BIT64(n) (1ULL << (n))

// Intel SDM register numbers
enum : uint32_t {
    MSR_MISC_ENABLE = 0x1A0,   // bit 38 = IDA/Turbo disengage (1 = turbo OFF)
    MSR_POWER_CTL   = 0x1FC,   // bit 0  = BD_PROCHOT response enable
    MSR_TURBO_RATIO = 0x1AD,   // read-only on client parts, diagnostics only
    MSR_RAPL_UNIT   = 0x606,
    MSR_PKG_LIMIT   = 0x610,   // PL1 [14:0] en[15], PL2 [46:32] en[47], lock [63]
    MSR_TURBO_ACT   = 0x64C,   // [7:0] turbo activation ratio, lock [31]
    MSR_VR_CURRENT  = 0x601,   // VR current config (PL4/IccMax), diagnostics only
    MSR_PSYS_LIMIT  = 0x65C,   // platform (PSys) power limit PL1/PL2, opt-in via hpmsr_psys=1
    MSR_PERF_LIMIT  = 0x64F,   // core perf limit reasons: [15:0] live status, [31:16] sticky log
};

// Configuration. Plain globals because the rendezvous callback gets no context.
static struct {
    bool     off      = false;
    bool     dbg      = false;
    uint32_t pollMs   = 250;
    uint32_t pl1W     = 0;
    uint32_t pl2W     = 0;
    uint32_t tact     = 0xFFFF;   // 0xFFFF = untouched
    bool     psys     = false;    // read (and optionally write) MSR 0x65C
    uint32_t psysPl1W = 0;
    uint32_t psysPl2W = 0;
    bool     extDiag  = false;    // safe to read 0x1AD / 0x64C on this CPU model
} gCfg;

OSDefineMetaClassAndStructors(HPMSR, IOService)

static uint32_t bootArg(const char *name, uint32_t def)
{
    uint32_t v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : def;
}

static bool bootFlag(const char *name)
{
    uint32_t v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v));
}

static void cpuidModel(uint32_t &family, uint32_t &model)
{
    uint32_t a = 1, b = 0, c = 0, d = 0;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    family = (a >> 8) & 0xF;
    model  = ((a >> 4) & 0xF) | ((a >> 12) & 0xF0);
}

// Runs on every logical CPU with interrupts off.
static void applyOnCpu(void *)
{
    uint64_t v = rdmsr64(MSR_POWER_CTL);
    if (v & BIT64(0)) wrmsr64(MSR_POWER_CTL, v & ~BIT64(0));          // BD_PROCHOT off

    v = rdmsr64(MSR_MISC_ENABLE);
    if (v & BIT64(38)) wrmsr64(MSR_MISC_ENABLE, v & ~BIT64(38));      // turbo allowed (also on DC)
}

// Package-scope registers, written once from the calling CPU.
static void applyPackage(void)
{
    if (gCfg.pl1W || gCfg.pl2W) {
        uint64_t u = rdmsr64(MSR_RAPL_UNIT) & 0xF;                    // power unit = 1/2^u W
        uint64_t v = rdmsr64(MSR_PKG_LIMIT), n = v;
        if (!(v >> 63)) {                                             // firmware did not lock it
            if (gCfg.pl1W)
                n = (n & ~0x7FFFULL) | (((uint64_t)gCfg.pl1W << u) & 0x7FFF) | BIT64(15);
            if (gCfg.pl2W)
                n = (n & ~(0x7FFFULL << 32)) | ((((uint64_t)gCfg.pl2W << u) & 0x7FFF) << 32) | BIT64(47);
            if (n != v) wrmsr64(MSR_PKG_LIMIT, n);
        }
    }
    if (gCfg.extDiag && gCfg.psys && (gCfg.psysPl1W || gCfg.psysPl2W)) {
        uint64_t u = rdmsr64(MSR_RAPL_UNIT) & 0xF;
        uint64_t v = rdmsr64(MSR_PSYS_LIMIT), n = v;
        if (!(v >> 63)) {                                             // not locked
            if (gCfg.psysPl1W)
                n = (n & ~0x7FFFULL) | (((uint64_t)gCfg.psysPl1W << u) & 0x7FFF) | BIT64(15);
            if (gCfg.psysPl2W)
                n = (n & ~(0x7FFFULL << 32)) | ((((uint64_t)gCfg.psysPl2W << u) & 0x7FFF) << 32) | BIT64(47);
            if (n != v) wrmsr64(MSR_PSYS_LIMIT, n);
        }
    }
    if (gCfg.extDiag && gCfg.tact != 0xFFFF) {
        uint64_t v = rdmsr64(MSR_TURBO_ACT);
        if (!(v & BIT64(31))) {                                       // not locked
            uint64_t n = (v & ~0xFFULL) | (gCfg.tact & 0xFF);
            if (n != v) wrmsr64(MSR_TURBO_ACT, n);
        }
    }
}

bool HPMSR::init(OSDictionary *dict)
{
    return super::init(dict);
}

void HPMSR::free(void)
{
    super::free();
}

IOService *HPMSR::probe(IOService *provider, SInt32 *score)
{
    return super::probe(provider, score);
}

void HPMSR::publish(const char *why)
{
    // Read on the calling CPU. Check with:  ioreg -l -c HPMSR | grep -iE "msr|count|poll"
    uint64_t misc = rdmsr64(MSR_MISC_ENABLE), pctl = rdmsr64(MSR_POWER_CTL), pkg = rdmsr64(MSR_PKG_LIMIT);
    setProperty("MSR_1A0_MISC_ENABLE", misc, 64);
    setProperty("TurboDisabledBit38", (misc & BIT64(38)) ? 1ULL : 0ULL, 32);
    setProperty("MSR_1FC_POWER_CTL", pctl, 64);
    setProperty("BDPROCHOTBit0", (pctl & BIT64(0)) ? 1ULL : 0ULL, 32);
    setProperty("MSR_610_PKG_LIMIT", pkg, 64);
    setProperty("PkgLimitLocked", (pkg >> 63) ? 1ULL : 0ULL, 32);
    if (gCfg.extDiag) {
        setProperty("MSR_1AD_TURBO_RATIO", rdmsr64(MSR_TURBO_RATIO), 64);
        setProperty("MSR_64C_TURBO_ACT", rdmsr64(MSR_TURBO_ACT), 64);
        setProperty("MSR_601_VR_CURRENT", rdmsr64(MSR_VR_CURRENT), 64);
        if (gCfg.psys) {
            uint64_t ps = rdmsr64(MSR_PSYS_LIMIT);
            setProperty("MSR_65C_PSYS_LIMIT", ps, 64);
            setProperty("PsysLocked", (ps >> 63) ? 1ULL : 0ULL, 32);
        }
        setProperty("MSR_64F_PERF_LIMIT_NOW", rdmsr64(MSR_PERF_LIMIT), 64);
        // OR of every live status bit [15:0] seen while polling: run a load, then read this.
        setProperty("PerfLimitSeen_16bit", (uint64_t)limitSeen, 64);
    }
    setProperty("ApplyCount", applyCount, 64);
    setProperty("ReapplyCount", reapplyCount, 64);   // > 0 means firmware/EC re-sets the bits after us
    setProperty("PollMs", (uint64_t)gCfg.pollMs, 32);
    setProperty("LastReason", why);
    if (gCfg.dbg)
        IOLog(TAG "%s: MISC=0x%llx POWER_CTL=0x%llx PKG=0x%llx apply=%lu reapply=%lu\n",
              why, misc, pctl, pkg, applyCount, reapplyCount);
}

void HPMSR::applyAll(const char *why)
{
    mp_rendezvous_no_intrs(applyOnCpu, nullptr);   // every logical CPU
    applyPackage();
    applyCount++;
    publish(why);
}

void HPMSR::poll()
{
    // Cheap path: look at this CPU only. Full rendezvous (IPI to all cores) only when something was
    // undone, plus a safety re-apply every 8th tick for bits that flipped on another core.
    if (gCfg.extDiag) limitSeen |= (rdmsr64(MSR_PERF_LIMIT) & 0xFFFF);
    bool undone = (rdmsr64(MSR_MISC_ENABLE) & BIT64(38)) || (rdmsr64(MSR_POWER_CTL) & BIT64(0));
    if (undone) reapplyCount++;
    if (undone || (++pollTicks & 7) == 0)
        applyAll(undone ? "poll-reapply" : "poll");
}

bool HPMSR::start(IOService *provider)
{
    if (!super::start(provider)) return false;

    gCfg.off    = bootFlag("-hpmsroff");
    gCfg.dbg    = bootFlag("-hpmsrdbg");
    gCfg.pollMs = bootArg("hpmsr_poll", 250);
    gCfg.pl1W   = bootArg("hpmsr_pl1", 0);
    gCfg.pl2W   = bootArg("hpmsr_pl2", 0);
    gCfg.tact   = bootArg("hpmsr_tact", 0xFFFF);
    gCfg.psys    = bootArg("hpmsr_psys", 0) != 0;      // reads MSR 0x65C: Skylake..Coffee only
    gCfg.psysPl1W = bootArg("hpmsr_psys_pl1", 0);
    gCfg.psysPl2W = bootArg("hpmsr_psys_pl2", 0);

    // 0x1AD / 0x64C only exist on Skylake-era client cores: Skylake/Kaby/Coffee (family 6).
    uint32_t fam = 0, mod = 0;
    cpuidModel(fam, mod);
    gCfg.extDiag = (fam == 6) && (mod == 0x4E || mod == 0x5E || mod == 0x8E || mod == 0x9E);
    setProperty("CpuModel", (uint64_t)mod, 32);

    if (gCfg.off) {
        IOLog(TAG "disabled by -hpmsroff\n");
        setProperty("LastReason", "disabled");
        registerService();
        return true;
    }

    applyAll("start");

    PMinit();
    provider->joinPMtree(this);
    static IOPMPowerState myPowerStates[kPowerStates] = {
        {1, kIOPMPowerOff, kIOPMPowerOff, kIOPMPowerOff, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
    };
    registerPowerDriver(this, myPowerStates, kPowerStates);

    if (gCfg.pollMs) {
        // IOResources has no work loop (getWorkLoop() can return NULL), so own one.
        workLoop = IOWorkLoop::workLoop();
        if (workLoop) {
            timer = IOTimerEventSource::timerEventSource(this, [](OSObject *o, IOTimerEventSource *t) {
                HPMSR *self = OSDynamicCast(HPMSR, o);
                if (!self) return;
                self->poll();
                t->setTimeoutMS(gCfg.pollMs);
            });
            if (timer && workLoop->addEventSource(timer) == kIOReturnSuccess) {
                timer->setTimeoutMS(gCfg.pollMs);
            } else {
                IOLog(TAG "timer setup failed, polling disabled\n");
                OSSafeReleaseNULL(timer);
            }
        }
        setProperty("PollingActive", timer ? 1ULL : 0ULL, 32);
    }

    registerService();
    return true;
}

void HPMSR::stop(IOService *provider)
{
    if (timer) {
        timer->cancelTimeout();
        if (workLoop) workLoop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);
    }
    OSSafeReleaseNULL(workLoop);
    PMstop();
    super::stop(provider);
}

IOReturn HPMSR::setPowerState(unsigned long whichState, IOService *)
{
    if (kIOPMPowerOff != whichState && !gCfg.off) {
        applyAll("wake");                           // firmware may reset registers on resume
        if (timer) timer->setTimeoutMS(1000);       // and again shortly after wake
    }
    return kIOPMAckImplied;
}
