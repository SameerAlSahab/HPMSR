//  HPWL - see HPWL.hpp. BSD 2-Clause (see LICENSE).
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include "HPWL.hpp"

#define super IOService

OSDefineMetaClassAndStructors(HPWirelessLED, IOService)

static UInt32 bootArg(const char *name, UInt32 def)
{
    UInt32 v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : def;
}

void HPWirelessLED::writeLed(void)
{
    OSNumber *arg = OSNumber::withNumber((UInt64)led, 32);
    if (arg == nullptr) return;

    OSObject *params[1] = { arg };
    UInt32 result = 0;
    IOReturn r = acpi->evaluateInteger("WLED", &result, params, 1);
    arg->release();

    setProperty("WledArg", (UInt64)led, 32);
    setProperty("WledIOReturn", (UInt64)(UInt32)r, 32);
    setProperty("WledResult", (UInt64)result, 32);
    setProperty("WledWrites", (UInt64)++writes, 32);
}

void HPWirelessLED::onTimer(OSObject *owner, IOTimerEventSource *sender)
{
    HPWirelessLED *self = OSDynamicCast(HPWirelessLED, owner);
    if (!self) return;

    self->writeLed();
    if (self->blink) {
        self->led ^= 1;
        sender->setTimeoutMS(2000);
    } else if (self->pollMs) {
        sender->setTimeoutMS(self->pollMs);
    }
}

bool HPWirelessLED::start(IOService *provider)
{
    acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi || !super::start(provider)) return false;

    bool present = acpi->validateObject("WLED") == kIOReturnSuccess;
    setProperty("WledPresent", present ? 1ULL : 0ULL, 32);

    UInt32 off = 0;
    if (!present || PE_parse_boot_argn("-hpwloff", &off, sizeof(off))) {
        registerService();
        return true;
    }

    led    = bootArg("hpwl_led", 0) ? 1 : 0;        // HP's driver only ever passes 0 or 1
    pollMs = bootArg("hpwl_poll", 0);
    blink  = bootArg("hpwl_blink", 0) != 0;

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) return false;
    timer = IOTimerEventSource::timerEventSource(this, &HPWirelessLED::onTimer);
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(workLoop);
        return false;
    }

    PMinit();
    provider->joinPMtree(this);
    static IOPMPowerState states[2] = {
        {1, 0,           0,           0,           0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
    };
    registerPowerDriver(this, states, 2);

    timer->setTimeoutMS(bootArg("hpwl_delay", 2000));
    registerService();
    return true;
}

void HPWirelessLED::stop(IOService *provider)
{
    if (timer) {
        timer->cancelTimeout();
        if (workLoop) workLoop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);
        PMstop();
    }
    OSSafeReleaseNULL(workLoop);
    super::stop(provider);
}

IOReturn HPWirelessLED::setPowerState(unsigned long whichState, IOService *)
{
    if (whichState != 0 && timer)
        timer->setTimeoutMS(1500);          // the EC relights the LED on resume
    return kIOPMAckImplied;
}
