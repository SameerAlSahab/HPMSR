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

// ---- HPWirelessRadio: radio on/off through HP WMI (test) ------------------------------------

#undef super
#define super IOService

OSDefineMetaClassAndStructors(HPWirelessRadio, IOService)

enum : UInt32 {
    kHPRead      = 0x01,
    kHPWrite     = 0x02,
    kHPWireless  = 0x05,
    kHPWireless2 = 0x1B,
    kRfSteps     = 6,       // off, on, off, on, off, on
};

// Returns the BIOS return code (0 = ok), or -1 if the ACPI call itself failed.
int HPWirelessRadio::query(UInt32 command, UInt32 type, const void *in, UInt32 inSize,
                           void *out, UInt32 outSize)
{
    UInt8 buf[16 + 128] = {};
    UInt32 head[4] = { 0x55434553 /* "SECU" */, command, type, inSize };
    if (inSize > 128) return -1;
    memcpy(buf, head, sizeof(head));
    if (inSize) memcpy(buf + 16, in, inSize);

    // WMI method id encodes the reply size: 1 = none, 2 = 4 bytes, 3 = 128 bytes
    UInt32 mid = outSize > 4 ? 3 : (outSize ? 2 : 1);

    OSNumber *instance = OSNumber::withNumber(0ULL, 32);
    OSNumber *method   = OSNumber::withNumber((UInt64)mid, 32);
    OSData   *data     = OSData::withBytes(buf, sizeof(buf));
    OSObject *result   = nullptr;
    int rc = -1;

    if (instance && method && data) {
        OSObject *params[3] = { instance, method, data };
        if (acpi->evaluateObject("WMPV", &result, params, 3) == kIOReturnSuccess) {
            OSData *reply = OSDynamicCast(OSData, result);
            if (reply && reply->getLength() >= 8) {
                const UInt8 *p = static_cast<const UInt8 *>(reply->getBytesNoCopy());
                UInt32 code = 0;
                memcpy(&code, p + 4, sizeof(code));
                rc = (int)code;
                if (outSize) {
                    UInt32 n = reply->getLength() - 8;
                    if (n > outSize) n = outSize;
                    bzero(out, outSize);
                    memcpy(out, p + 8, n);
                }
            }
        }
    }

    OSSafeReleaseNULL(result);
    OSSafeReleaseNULL(data);
    OSSafeReleaseNULL(method);
    OSSafeReleaseNULL(instance);
    return rc;
}

// Some BIOSes want an input size for reads, others want zero.
int HPWirelessRadio::read(UInt32 type, void *out, UInt32 outSize)
{
    UInt8 zero[128] = {};
    int rc = query(kHPRead, type, zero, outSize, out, outSize);
    if (rc) rc = query(kHPRead, type, nullptr, 0, out, outSize);
    return rc;
}

void HPWirelessRadio::setRadios(bool on)
{
    int rc = 0;
    if (useWireless) {
        for (UInt32 r = 0; r < 3; r++) {                     // wifi, bluetooth, wwan
            UInt32 v = (1U << (r + 8)) | ((on ? 1U : 0U) << r);
            int one = query(kHPWrite, kHPWireless, &v, sizeof(v), nullptr, 0);
            if (r == 0) rc = one;                            // wifi is the one that must work
        }
    } else {
        UInt32 count = state2[7] > 7 ? 7 : state2[7];
        for (UInt32 i = 0; i < count; i++) {
            const UInt8 *dev = state2 + 16 + i * 16;
            if (!dev[2] && !dev[3]) continue;                // vendor id 0: empty slot
            UInt8 cmd[4] = { 0x01, 0x00, dev[10], (UInt8)(on ? 1 : 0) };
            int one = query(kHPWrite, kHPWireless2, cmd, sizeof(cmd), nullptr, 0);
            if (one) rc = one;
        }
    }
    setProperty("RfRadiosOn", on ? 1ULL : 0ULL, 32);
    setProperty("RfWriteRC", (UInt64)(UInt32)rc, 32);
}

void HPWirelessRadio::onTimer(OSObject *owner, IOTimerEventSource *sender)
{
    HPWirelessRadio *self = OSDynamicCast(HPWirelessRadio, owner);
    if (!self) return;

    if (self->step == 0) {
        UInt32 value = 0;
        int rc05 = self->read(kHPWireless, &value, sizeof(value));
        int rc1b = self->read(kHPWireless2, self->state2, sizeof(self->state2));
        self->useWireless = (rc05 == 0);

        self->setProperty("Rf05RC", (UInt64)(UInt32)rc05, 32);
        self->setProperty("Rf05Value", (UInt64)value, 32);
        self->setProperty("Rf1bRC", (UInt64)(UInt32)rc1b, 32);
        self->setProperty("Rf1bData", self->state2, sizeof(self->state2));

        if (rc05 && rc1b) return;                            // BIOS refused both: stop here
    }

    self->setRadios(self->step & 1);                         // even = off, odd = on
    if (++self->step < kRfSteps) {
        self->setProperty("RfStep", (UInt64)self->step, 32);
        sender->setTimeoutMS(5000);
    } else {
        self->setProperty("RfStep", (UInt64)self->step, 32); // finished with radios on
    }
}

bool HPWirelessRadio::start(IOService *provider)
{
    UInt32 test = 0;
    if (!PE_parse_boot_argn("hpwl_rftest", &test, sizeof(test)) || !test) return false;

    acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    // several PNP0C14 devices exist, only one has WMPV
    if (!acpi || acpi->validateObject("WMPV") != kIOReturnSuccess) return false;
    if (!super::start(provider)) return false;

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) return false;
    timer = IOTimerEventSource::timerEventSource(this, &HPWirelessRadio::onTimer);
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(workLoop);
        return false;
    }
    timer->setTimeoutMS(20000);                              // let the desktop come up first
    registerService();
    return true;
}

void HPWirelessRadio::stop(IOService *provider)
{
    if (timer) {
        timer->cancelTimeout();
        if (workLoop) workLoop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);
    }
    OSSafeReleaseNULL(workLoop);
    super::stop(provider);
}
