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

bool HPMSR::start(IOService *provider)
{
    if (!super::start(provider)) return false;
    IOLog(TAG "Starting\n");

    setMSR();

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
        if (timer) timer->setTimeoutMS(1000);       // firmware may reset again shortly after wake
    }
    return kIOPMAckImplied;
}
