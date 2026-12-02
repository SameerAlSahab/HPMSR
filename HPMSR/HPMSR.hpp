//  HPMSR - derived from SimpleMSR (c) 2018 Juhyung Park, BSD 2-Clause (see LICENSE)
//  Tuned for HP EliteBook 1030 G2: BD_PROCHOT off + turbo forced on (also on DC),
//  applied on ALL cores, at start, on every wake and periodically (AC/DC, thermal events).
#ifndef HPMSR_h
#define HPMSR_h

#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>

// Each entry: msr = (msr & ~clear) | set   (read-modify-write, other bits untouched)
struct MsrOp { uint32_t index; uint64_t clear; uint64_t set; };
static const MsrOp msr_ops[] = {
    { 0x1FC, 1ULL << 0,  0 },  // MSR_POWER_CTL bit0: disable BD_PROCHOT
    { 0x1A0, 1ULL << 38, 0 },  // IA32_MISC_ENABLE bit38: clear turbo-disable (force Turbo Boost, incl. on battery)
};
// Re-apply interval in ms (catches AC plug/unplug, EC/thermal resets). 0 = only start + wake.
#define HPMSR_POLL_MS 2000
// Package power limits in watts (MSR 0x610). i5-7200U: TDP 15 W, cTDP-up 25 W. 0 = leave untouched.
// Skipped automatically if firmware locked the register. Weak/non-genuine battery: keep PL1 low (e.g. 10-12).
#define HPMSR_PL1_W 15
#define HPMSR_PL2_W 25

class HPMSR : public IOService
{
    OSDeclareDefaultStructors(HPMSR)
public:
    virtual bool init(OSDictionary *dictionary = 0);
    virtual void free(void);
    virtual IOService *probe(IOService *provider, SInt32 *score);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual IOReturn setPowerState(unsigned long whichState, IOService * whatDevice);
    void setMSR();
    void logState(const char *why);
private:
    IOTimerEventSource *timer = nullptr;
};

#endif /* HPMSR_h */
