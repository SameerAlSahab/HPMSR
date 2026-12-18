//  HPMSR - derived from SimpleMSR (c) 2018 Juhyung Park, BSD 2-Clause (see LICENSE)
//  Tuned for HP EliteBook 1030 G2 (Kaby Lake-U): keep Turbo Boost usable on battery (DC),
//  BD_PROCHOT off, applied on ALL cores at start, on every wake and while polling.
//
//  Boot-args (all optional):
//    -hpmsroff        do nothing (kext still loads)
//    -hpmsrdbg        extra IOLog output
//    hpmsr_poll=<ms>  poll interval, 0 = only start + wake   (default 250)
//    hpmsr_pl1=<W>    package PL1 in watts, 0 = leave alone  (default 0)
//    hpmsr_pl2=<W>    package PL2 in watts, 0 = leave alone  (default 0)
//    hpmsr_tact=<n>   MSR 0x64C turbo activation ratio, 0xFFFF = leave alone (default)
//
//    hpmsr_force=1    keep the CPU requesting turbo on battery: sets HWP request (min=base, max=turbo,
//                     EPP 0) or PERF_CTL ratio, and EPB 0, on all cores   (default off)
//    hpmsr_force_ms=<ms>  re-apply interval while forcing, min 20   (default 100)
//    hpmsr_minratio=<n>   HWP minimum ratio while forcing, 0 = base (guaranteed) ratio
//
//  Live state (no log access needed):   ioreg -l -c HPMSR | grep -iE "msr|count|poll"
#ifndef HPMSR_h
#define HPMSR_h

#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>

class HPMSR : public IOService
{
    OSDeclareDefaultStructors(HPMSR)
public:
    virtual bool init(OSDictionary *dictionary = 0) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;
    virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPowerState(unsigned long whichState, IOService *whatDevice) APPLE_KEXT_OVERRIDE;

private:
    void applyAll(const char *why);      // write MSRs on every logical CPU (+ package registers)
    void poll();                         // cheap check, full apply only when firmware undid something
    void publish(const char *why);       // expose MSR values in the IORegistry

    IOWorkLoop *workLoop = nullptr;      // own work loop: IOResources provides none
    IOTimerEventSource *timer = nullptr;
    unsigned long applyCount = 0;        // full applies done
    unsigned long reapplyCount = 0;      // times poll() found turbo-disable / PROCHOT set again
    unsigned long pollTicks = 0;
    uint64_t limitSeen = 0;              // OR of MSR 0x64F status bits seen while polling
};

#endif /* HPMSR_h */
