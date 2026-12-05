//  HPWL - HP wireless (F11/F12 airplane-mode) LED + hotkey handling for macOS
//
//  Derived from the behaviour of the Linux drivers:
//    drivers/platform/x86/hp/hp-wmi.c        (GPL-2.0+, WMI BIOS queries 0x05 / 0x1b, event 0x05)
//    drivers/platform/x86/wireless-hotkey.c  (GPL-2.0+, HPQ6001 ACPI Notify 0x80)
//  No Linux code is copied; only the firmware interface (GUIDs, query numbers, buffer layout)
//  that those drivers document is reimplemented here for IOACPIPlatformDevice.
//
//  What it does
//    The HP BIOS/EC drives the wireless LED from the radio state it is told about through the
//    HP WMI BIOS method. Linux/Windows drivers write that state at boot; macOS never does, so the
//    EC keeps its power-on default (LED lit). This driver writes "radios unblocked" at start, on
//    wake and after every wireless key event, which makes the EC switch the LED off.
//
//  Boot-args (all optional):
//    -hpwloff           attach but do nothing
//    -hpwldbg           verbose IOLog
//    hpwl_mode=<n>      1 = radios unblocked (LED off, default), 2 = radios blocked (LED on, polarity test),
//                       0 = diagnostics only (read, never write)
//    hpwl_delay=<ms>    delay before the first apply after boot           (default 2000)
//    hpwl_evdelay=<ms>  delay between a key event and re-apply            (default 300)
//    hpwl_poll=<ms>     re-check state periodically, 0 = off              (default 0)
//    hpwl_hk=0          ignore key events (apply only at start + wake)
//    hpwl_acpi=<NAME>   extra: evaluate this ACPI method (e.g. WLBU) on every apply
//    hpwl_acpiarg=<n>   integer argument for hpwl_acpi (omit for no argument)
//
//  Live state:   ioreg -l -c HPWirelessLED | grep -iE "hpwl|wmi|wireless|rfkill|last|count"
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
    virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPowerState(unsigned long whichState, IOService *whatDevice) APPLE_KEXT_OVERRIDE;
    virtual IOReturn message(UInt32 type, IOService *provider, void *argument = 0) APPLE_KEXT_OVERRIDE;

private:
    enum Role { RoleNone = 0, RoleWmi = 1, RoleHotkey = 2 };
    enum : UInt32 { FlagApply = 1, FlagKeyEvent = 2 };

    struct Config {
        bool     off = false;
        bool     dbg = false;
        UInt32   mode = 1;
        UInt32   delayMs = 2000;
        UInt32   evDelayMs = 300;
        UInt32   pollMs = 0;
        bool     hotkeys = true;
        char     acpiName[8] = {0};
        bool     hasAcpiArg = false;
        UInt32   acpiArg = 0;
    } cfg;

    // _WDG parsing / WMI plumbing
    bool parseWdg(IOACPIPlatformDevice *dev, bool &bios, char method[5], bool &event, UInt8 &notifyId);
    bool ensureWmi(void);
    int  wmiQuery(UInt32 query, UInt32 command, void *buf, UInt32 insize, UInt32 outsize);

    // radio state
    int  readLegacy(UInt32 &value);
    int  applyLegacy(UInt32 value, bool block, bool force);
    int  applyRfkill2(bool block, bool force);
    void applyRadios(const char *why, bool force);
    void applyAcpiHook(void);

    // events / scheduling
    void evalWed(UInt32 notifyValue);
    void onTimer(void);
    void schedule(UInt32 flag, UInt32 ms);
    void publish(const char *why);

    Role   role = RoleNone;
    IOACPIPlatformDevice *acpi = nullptr;    // provider (not retained)
    IOACPIPlatformDevice *wmi = nullptr;     // device that owns the HP BIOS GUID (retained)
    char   biosMethod[5] = {0};              // "WM" + object id from _WDG, normally WMBB
    bool   haveEvent = false;
    UInt8  eventNotify = 0;

    bool   zeroChecked = false;
    bool   zeroInsize = false;               // BIOS wants insize 0 for reads (see hp-wmi.c)
    bool   handshakeDone = false;
    bool   started = false;

    volatile UInt32 flags = 0;
    volatile SInt32 pendingEvents = 0;
    volatile UInt32 lastNotify = 0;

    UInt32 applyCount = 0;
    UInt32 eventCount = 0;
    SInt32 lastWmiRet = 0;                   // 0 ok, >0 BIOS return code, <0 ACPI eval failure
    UInt32 lastWireless = 0;
    bool   lastWirelessValid = false;

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *timer = nullptr;
};

#endif /* HPWL_h */
