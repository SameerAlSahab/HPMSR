//  HPWL - HP wireless key LED control for macOS (no hotkey handling)
//
//  HP's Windows driver (WirelessButtonDriver64.sys 2.1.17.45138) drives this LED with one call:
//  ACPI method WLED on device HPQ6001, single integer argument 0 or 1. This kext does the same
//  at start, after every wake and (optionally) on a timer.
//
//  Boot-args (all optional):
//    -hpwloff           attach but do nothing
//    hpwl_led=<0|1>     value passed to WLED (default 0)
//    hpwl_delay=<ms>    delay before the first write after boot   (default 2000)
//    hpwl_poll=<ms>     write again periodically, 0 = off        (default 0)
//    hpwl_blink=1       test: alternate 0/1 every 2 s
//
//  Live state:   ioreg -l -c HPWirelessLED -w0 | grep Wled
#ifndef HPWL_h
#define HPWL_h

#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>

class HPWirelessLED : public IOService
{
    OSDeclareDefaultStructors(HPWirelessLED)
public:
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPowerState(unsigned long whichState, IOService *whatDevice) APPLE_KEXT_OVERRIDE;

private:
    void writeLed(void);
    static void onTimer(OSObject *owner, IOTimerEventSource *sender);

    IOACPIPlatformDevice *acpi = nullptr;    // provider (not retained)
    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *timer = nullptr;

    UInt32 led = 0;
    UInt32 pollMs = 0;
    bool   blink = false;
    UInt32 writes = 0;
};

#endif /* HPWL_h */
