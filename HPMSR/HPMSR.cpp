//  HPMSR - derived from SimpleMSR (c) 2018 Juhyung Park, BSD 2-Clause (see LICENSE)
#include <IOKit/IOLib.h>
#include <i386/proc_reg.h> // rdmsr64/wrmsr64
#include "HPMSR.hpp"

extern "C" void mp_rendezvous_no_intrs(void (*action_func)(void *), void *arg);

#define kPowerStates 2
#define kIOPMPowerOff 0
#define super IOService
#define TAG "HPMSR: "

OSDefineMetaClassAndStructors(HPMSR, IOService)

static void applyOnCpu(void *)
{
    for (unsigned i = 0; i < sizeof(msr_ops) / sizeof(msr_ops[0]); i++) {
        uint64_t v = rdmsr64(msr_ops[i].index);
        uint64_t n = (v & ~msr_ops[i].clear) | msr_ops[i].set;
        if (n != v) wrmsr64(msr_ops[i].index, n);
    }
#if HPMSR_PL1_W || HPMSR_PL2_W
    uint64_t u = rdmsr64(0x606) & 0xF;           // power unit = 1/2^u W
    uint64_t v = rdmsr64(0x610), n = v;
    if (!(v >> 63)) {                            // not locked
#if HPMSR_PL1_W
        n = (n & ~0x7FFFULL) | (((uint64_t)HPMSR_PL1_W << u) & 0x7FFF) | (1ULL << 15);
#endif
#if HPMSR_PL2_W
        n = (n & ~(0x7FFFULL << 32)) | ((((uint64_t)HPMSR_PL2_W << u) & 0x7FFF) << 32) | (1ULL << 47);
#endif
        if (n != v) wrmsr64(0x610, n);
    }
#endif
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

void HPMSR::setMSR()
{
    mp_rendezvous_no_intrs(applyOnCpu, nullptr); // every logical CPU
}

void HPMSR::logState(const char *why)
{
    uint64_t u = rdmsr64(0x606) & 0xF, p = rdmsr64(0x610);
    IOLog(TAG "%s: PROCHOT(0x1FC)=0x%llx MISC(0x1A0)=0x%llx PL1=%llu.%02llu W PL2=%llu.%02llu W locked=%d\n", why,
          rdmsr64(0x1FC), rdmsr64(0x1A0),
          (p & 0x7FFF) >> u, ((p & 0x7FFF) * 100 >> u) % 100,
          ((p >> 32) & 0x7FFF) >> u, (((p >> 32) & 0x7FFF) * 100 >> u) % 100, (int)(p >> 63));
}

bool HPMSR::start(IOService *provider)
{
    if (!super::start(provider)) return false;
    IOLog(TAG "Starting\n");

    setMSR();
    logState("start");

    PMinit();
    provider->joinPMtree(this);
    static IOPMPowerState myPowerStates[kPowerStates] = {
        {1, kIOPMPowerOff, kIOPMPowerOff, kIOPMPowerOff, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
    };
    registerPowerDriver(this, myPowerStates, kPowerStates);

#if HPMSR_POLL_MS
    IOWorkLoop *wl = getWorkLoop();
    if (wl) {
        timer = IOTimerEventSource::timerEventSource(this, [](OSObject *o, IOTimerEventSource *t) {
            HPMSR *self = OSDynamicCast(HPMSR, o);
            if (!self) return;
            self->setMSR();
            t->setTimeoutMS(HPMSR_POLL_MS);
        });
        if (timer && wl->addEventSource(timer) == kIOReturnSuccess)
            timer->setTimeoutMS(HPMSR_POLL_MS);
    }
#endif
    registerService();
    return true;
}

void HPMSR::stop(IOService *provider)
{
    IOLog(TAG "Stopping\n");
    if (timer) {
        timer->cancelTimeout();
        if (getWorkLoop()) getWorkLoop()->removeEventSource(timer);
        timer->release();
        timer = nullptr;
    }
    PMstop();
    super::stop(provider);
}

IOReturn HPMSR::setPowerState(unsigned long whichState, IOService *whatDevice)
{
    if (kIOPMPowerOff != whichState) {
        setMSR();                                   // woke up
        logState("wake");
        if (timer) timer->setTimeoutMS(1000);       // firmware may reset again shortly after wake
    }
    return kIOPMAckImplied;
}
