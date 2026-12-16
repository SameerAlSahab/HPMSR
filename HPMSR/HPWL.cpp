//  HPWL - see HPWL.hpp. BSD 2-Clause (see LICENSE). Firmware interface knowledge taken from the
//  Linux hp-wmi.c / wireless-hotkey.c drivers; no GPL code is reproduced.
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#include "HPWL.hpp"

#define super IOService
#define TAG "HPWL: "

#define kHPWLPowerStates 2
#ifndef kIOPMPowerOff
#define kIOPMPowerOff 0
#endif

// ---- HP WMI constants (from hp-wmi.c) --------------------------------------------------------
enum : UInt32 {
    kHPSignature     = 0x55434553,   // bios_args.signature
    kCmdRead         = 0x01,         // HPWMI_READ
    kCmdWrite        = 0x02,         // HPWMI_WRITE
    kQueryHardware   = 0x04,         // HPWMI_HARDWARE_QUERY (used to detect zero-insize BIOSes)
    kQueryWireless   = 0x05,         // HPWMI_WIRELESS_QUERY (legacy: wifi/bt/wwan bitfield)
    kQueryWireless2  = 0x1B,         // HPWMI_WIRELESS2_QUERY (device table)
    kRetInvalidParam = 0x05,         // HPWMI_RET_INVALID_PARAMETERS
    kEventWireless   = 0x05,         // HPWMI_WIRELESS event id from _WED
};

#define kHdrSize      16             // sizeof(struct bios_args) without data[]
#define kMinData      128            // BIOS always gets at least 128 bytes of data
#define kMaxRfkill2   7              // HPWMI_MAX_RFKILL2_DEVICES

// _WDG GUIDs in their in-memory (mixed endian) form
static const UInt8 kBiosGuid[16]  = {0x34,0xF0,0xB7,0x5F,0x63,0x2C,0xE9,0x45,0xBE,0x91,0x3D,0x44,0xE2,0xC7,0x07,0xE4}; // 5FB7F034-2C63-45E9-BE91-3D44E2C707E4
static const UInt8 kEventGuid[16] = {0x79,0x42,0xF2,0x95,0x7B,0x4D,0x34,0x43,0x93,0x87,0xAC,0xCD,0xC6,0x7E,0xF6,0x1C}; // 95F24279-4D7B-4334-9387-ACCDC67EF61C

OSDefineMetaClassAndStructors(HPWirelessLED, IOService)

static UInt32 bootArg(const char *name, UInt32 def)
{
    UInt32 v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : def;
}

static bool bootHas(const char *name)
{
    UInt32 v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v));
}

// ------------------------------------------------------------------------------------------------
// _WDG parsing: 20-byte entries {GUID[16], object_id[2], instance_count, flags}
// ------------------------------------------------------------------------------------------------
bool HPWirelessLED::parseWdg(IOACPIPlatformDevice *dev, bool &bios, char method[5], bool &event, UInt8 &notifyId)
{
    bios = false;
    event = false;
    method[0] = 0;
    notifyId = 0;

    OSObject *res = nullptr;
    if (dev->evaluateObject("_WDG", &res) != kIOReturnSuccess || !res)
        return false;

    OSData *data = OSDynamicCast(OSData, res);
    if (data) {
        const UInt8 *p = static_cast<const UInt8 *>(data->getBytesNoCopy());
        UInt32 n = data->getLength() / 20;
        for (UInt32 i = 0; p && i < n; i++) {
            const UInt8 *e = p + i * 20;
            UInt8 flagsByte = e[19];
            if (!bios && bcmp(e, kBiosGuid, 16) == 0 && (flagsByte & 0x02)) {   // ACPI_WMI_METHOD
                method[0] = 'W'; method[1] = 'M'; method[2] = (char)e[16]; method[3] = (char)e[17]; method[4] = 0;
                bios = true;
            } else if (!event && bcmp(e, kEventGuid, 16) == 0 && (flagsByte & 0x08)) { // ACPI_WMI_EVENT
                notifyId = e[16];
                event = true;
            }
        }
    }
    res->release();
    return data != nullptr;
}

bool HPWirelessLED::ensureWmi(void)
{
    if (wmi) return true;

    // HPQ6001 (hotkey) instance, or a WMI device that only carries events: look for the BIOS GUID owner.
    OSDictionary *match = IOService::nameMatching("PNP0C14");
    if (!match) return false;
    OSIterator *it = IOService::getMatchingServices(match);
    match->release();
    if (!it) return false;

    OSObject *o;
    while ((o = it->getNextObject())) {
        IOACPIPlatformDevice *d = OSDynamicCast(IOACPIPlatformDevice, o);
        if (!d) continue;
        bool bios, ev; UInt8 nid; char m[5];
        if (parseWdg(d, bios, m, ev, nid) && bios) {
            d->retain();
            wmi = d;
            memcpy(biosMethod, m, sizeof(biosMethod));
            break;
        }
    }
    it->release();
    if (wmi) {
        setProperty("WmiDevice", wmi->getName());
        setProperty("WmiMethod", biosMethod);
    }
    return wmi != nullptr;
}

// ------------------------------------------------------------------------------------------------
// WMI BIOS query (hp_wmi_perform_query equivalent).
// returns 0 on success, >0 BIOS return_code, <0 ACPI/evaluation failure.
// ------------------------------------------------------------------------------------------------
int HPWirelessLED::wmiQuery(UInt32 query, UInt32 command, void *buf, UInt32 insize, UInt32 outsize)
{
    if (!wmi || !biosMethod[0] || insize > kMinData || outsize > kMinData) return lastWmiRet = -1;

    UInt32 mid = outsize > 4 ? 3 : (outsize > 0 ? 2 : 1);   // encode_outsize_for_pvsz()

    UInt8 raw[kHdrSize + kMinData];
    bzero(raw, sizeof(raw));
    UInt32 *h = reinterpret_cast<UInt32 *>(raw);
    h[0] = kHPSignature;
    h[1] = command;
    h[2] = query;
    h[3] = insize;
    if (insize && buf) memcpy(raw + kHdrSize, buf, insize);

    OSNumber *inst = OSNumber::withNumber((UInt64)0, 32);
    OSNumber *midN = OSNumber::withNumber((UInt64)mid, 32);
    OSData   *args = OSData::withBytes(raw, sizeof(raw));
    if (inst == nullptr || midN == nullptr || !args) {
        OSSafeReleaseNULL(inst); OSSafeReleaseNULL(midN); OSSafeReleaseNULL(args);
        return lastWmiRet = -2;
    }

    OSObject *params[3] = { inst, midN, args };
    OSObject *res = nullptr;
    IOReturn r = wmi->evaluateObject(biosMethod, &res, params, 3);
    inst->release(); midN->release(); args->release();

    if (r != kIOReturnSuccess || !res) {
        OSSafeReleaseNULL(res);
        if (cfg.dbg) IOLog(TAG "%s(q=0x%x cmd=%u) failed: 0x%x\n", biosMethod, query, command, r);
        return lastWmiRet = -3;
    }

    int ret = -4;
    OSData *out = OSDynamicCast(OSData, res);
    if (out && out->getLength() >= 8) {
        const UInt8 *ob = static_cast<const UInt8 *>(out->getBytesNoCopy());
        UInt32 rc = reinterpret_cast<const UInt32 *>(ob)[1];            // bios_return.return_code
        if (rc) {
            ret = (int)rc;
        } else {
            if (outsize && buf) {
                UInt32 avail = out->getLength() - 8;
                UInt32 n = avail < outsize ? avail : outsize;
                memcpy(buf, ob + 8, n);
                if (n < outsize) bzero(static_cast<UInt8 *>(buf) + n, outsize - n);
            }
            ret = 0;
        }
    }
    res->release();
    if (cfg.dbg && ret) IOLog(TAG "%s(q=0x%x cmd=%u) returned %d\n", biosMethod, query, command, ret);
    return lastWmiRet = ret;
}

// ------------------------------------------------------------------------------------------------
// Legacy wireless query 0x05.
//   read value bits: 0x1 wifi present, 0x2 bluetooth, 0x4 wwan
//                    sw state  bit = 0x200 << (8*r)  (set = radio on)
//                    hw state  bit = 0x800 << (8*r)  (set = radio on)
//   write value:     BIT(r+8) | (on << r)
// ------------------------------------------------------------------------------------------------
int HPWirelessLED::readLegacy(UInt32 &value)
{
    UInt32 v = 0;
    int rc = wmiQuery(kQueryWireless, kCmdRead, &v, zeroInsize ? 0 : sizeof(v), sizeof(v));
    if (rc == 0) {
        value = v;
        lastWireless = v;
        lastWirelessValid = true;
    }
    return rc;
}

int HPWirelessLED::applyLegacy(UInt32 value, bool block, bool force)
{
    int changed = 0;

    if (!handshakeDone) {
        // hp_wmi_rfkill_setup() writes the value it just read back once; do the same.
        UInt32 v = value;
        wmiQuery(kQueryWireless, kCmdWrite, &v, sizeof(v), 0);
        handshakeDone = true;
    }

    for (UInt32 r = 0; r < 3; r++) {                    // wifi, bluetooth, wwan
        if (!(value & (1u << r))) continue;             // radio not present
        bool swOn = (value & (0x200u << (r * 8))) != 0;
        if (!force && swOn == !block) continue;
        UInt32 q = (1u << (r + 8)) | ((block ? 0u : 1u) << r);
        if (wmiQuery(kQueryWireless, kCmdWrite, &q, sizeof(q), 0) == 0) changed++;
    }
    return changed;
}

// ------------------------------------------------------------------------------------------------
// Wireless2 query 0x1b (device table, newer BIOSes)
// ------------------------------------------------------------------------------------------------
int HPWirelessLED::applyRfkill2(bool block, bool force)
{
    UInt8 st[kMinData];
    bzero(st, sizeof(st));
    int rc = wmiQuery(kQueryWireless2, kCmdRead, st, zeroInsize ? 0 : sizeof(st), sizeof(st));
    if (rc) return -1;

    UInt32 count = st[7];
    if (count > kMaxRfkill2) return -1;
    setProperty("Rfkill2Count", (UInt64)count, 32);

    int changed = 0;
    for (UInt32 i = 0; i < count; i++) {
        const UInt8 *d = st + 16 + i * 16;              // struct bios_rfkill2_device_state
        UInt16 vendor = (UInt16)(d[2] | (d[3] << 8));
        if (!vendor) continue;
        UInt8 id = d[12], power = d[13];

        char key[32];
        snprintf(key, sizeof(key), "Rfkill2Dev%u", (unsigned)i);
        setProperty(key, (UInt64)((UInt32)d[0] << 16 | (UInt32)id << 8 | power), 32);   // type<<16 | id<<8 | power

        bool swBlocked = !(power & 0x02);               // HPWMI_POWER_SOFT
        if (!force && swBlocked == block) continue;
        UInt8 w[4] = { 0x01, 0x00, id, (UInt8)(block ? 0 : 1) };
        if (wmiQuery(kQueryWireless2, kCmdWrite, w, sizeof(w), 0) == 0) changed++;
    }
    return changed;
}

void HPWirelessLED::applyRadios(const char *why, bool force)
{
    if (!ensureWmi()) {
        setProperty("LastError", "no WMI device with HP BIOS GUID (5FB7F034-...) found");
        publish(why);
        return;
    }

    if (!zeroChecked) {
        UInt32 t = 0;
        if (wmiQuery(kQueryHardware, kCmdRead, &t, sizeof(t), sizeof(t)) == (int)kRetInvalidParam)
            zeroInsize = true;
        zeroChecked = true;
    }

    bool block = (cfg.mode == 2);
    int changed = 0;
    const char *path = "legacy";

    UInt32 w = 0;
    if (readLegacy(w) == 0) {
        if (cfg.mode) changed = applyLegacy(w, block, force);
        // read back so ioreg shows what the BIOS thinks now
        readLegacy(w);
    } else {
        path = "wireless2";
        if (cfg.mode) changed = applyRfkill2(block, force);
        if (changed < 0) { path = "none"; changed = 0; }
    }

    applyAcpiHook();
    applyCount++;
    setProperty("ApplyPath", path);
    setProperty("LastChanged", (UInt64)changed, 32);
    publish(why);
}

// Optional escape hatch: call an ACPI method (WLBU, ...) on the hotkey/WMI device on every apply.
void HPWirelessLED::applyAcpiHook(void)
{
    if (!cfg.acpiName[0]) return;

    IOACPIPlatformDevice *target = nullptr;
    if (acpi && acpi->validateObject(cfg.acpiName) == kIOReturnSuccess) target = acpi;
    else if (wmi && wmi->validateObject(cfg.acpiName) == kIOReturnSuccess) target = wmi;
    if (!target) {
        setProperty("AcpiHookResult", "method not found on provider or WMI device");
        return;
    }

    OSNumber *arg = cfg.hasAcpiArg ? OSNumber::withNumber((UInt64)cfg.acpiArg, 32) : nullptr;
    OSObject *params[1] = { arg };
    OSObject *res = nullptr;
    IOReturn r = target->evaluateObject(cfg.acpiName, &res, cfg.hasAcpiArg ? params : nullptr,
                                        cfg.hasAcpiArg ? 1 : 0);
    OSSafeReleaseNULL(arg);

    setProperty("AcpiHookIOReturn", (UInt64)(UInt32)r, 32);
    OSNumber *n = OSDynamicCast(OSNumber, res);
    if (n != nullptr) setProperty("AcpiHookValue", n->unsigned64BitValue(), 64);
    OSSafeReleaseNULL(res);
}

// ------------------------------------------------------------------------------------------------
// Events
// ------------------------------------------------------------------------------------------------
void HPWirelessLED::evalWed(UInt32 notifyValue)
{
    OSNumber *arg = OSNumber::withNumber((UInt64)notifyValue, 32);
    if (arg == nullptr) return;
    OSObject *params[1] = { arg };
    OSObject *res = nullptr;
    IOReturn r = acpi->evaluateObject("_WED", &res, params, 1);
    arg->release();

    OSData *d = OSDynamicCast(OSData, res);
    if (r == kIOReturnSuccess && d && (d->getLength() == 8 || d->getLength() == 16)) {
        const UInt32 *p = static_cast<const UInt32 *>(d->getBytesNoCopy());
        UInt32 id = p[0];
        UInt32 data = d->getLength() == 8 ? p[1] : p[2];    // see hp_wmi_notify()
        setProperty("LastWmiEventId", (UInt64)id, 32);
        setProperty("LastWmiEventData", (UInt64)data, 32);
        if (cfg.dbg) IOLog(TAG "WMI event id=0x%x data=0x%x\n", id, data);
        if (id == kEventWireless) OSBitOrAtomic(FlagKeyEvent, &flags);
    } else if (cfg.dbg) {
        IOLog(TAG "_WED(0x%x) -> 0x%x len=%u\n", notifyValue, r, d ? d->getLength() : 0);
    }
    OSSafeReleaseNULL(res);
}

IOReturn HPWirelessLED::message(UInt32 type, IOService *provider, void *argument)
{
    if (type == kIOACPIMessageDeviceNotification && !cfg.off && started) {
        UInt32 ev = argument ? *static_cast<UInt32 *>(argument) : 0;
        eventCount++;
        setProperty("LastNotify", (UInt64)ev, 32);

        if (role == RoleHotkey) {
            // wireless-hotkey.c: HPQ6001 sends Notify(0x80) on the key press
            if (cfg.hotkeys && ev == 0x80) schedule(FlagKeyEvent, cfg.evDelayMs);
        } else if (role == RoleWmi && haveEvent && cfg.hotkeys && ev == eventNotify) {
            lastNotify = ev;
            OSIncrementAtomic(&pendingEvents);
            schedule(0, 10);                            // evaluate _WED soon, outside ACPI's thread
        }
    }
    return super::message(type, provider, argument);
}

void HPWirelessLED::schedule(UInt32 flag, UInt32 ms)
{
    if (flag) OSBitOrAtomic(flag, &flags);
    if (timer) timer->setTimeoutMS(ms);
}

void HPWirelessLED::onTimer(void)
{
    if (cfg.off) return;

    while (pendingEvents > 0) {
        OSDecrementAtomic(&pendingEvents);
        evalWed(lastNotify);
    }

    UInt32 f = OSBitAndAtomic(0, &flags);               // fetch and clear
    if (f & FlagKeyEvent) {
        // The BIOS/EC may flip its own state on the key press; put it back where we want it.
        setProperty("KeyEvents", (UInt64)eventCount, 32);
        applyRadios("key", true);
    } else if (f & FlagApply) {
        applyRadios("apply", true);
    } else if (cfg.pollMs) {
        applyRadios("poll", false);                     // cheap: writes only on mismatch
    }
}

// ------------------------------------------------------------------------------------------------
// IOService
// ------------------------------------------------------------------------------------------------
void HPWirelessLED::publish(const char *why)
{
    setProperty("Role", role == RoleWmi ? "wmi" : (role == RoleHotkey ? "hotkey" : "none"));
    setProperty("ApplyCount", (UInt64)applyCount, 32);
    setProperty("EventCount", (UInt64)eventCount, 32);
    setProperty("LastReason", why);
    setProperty("LastWmiReturn", (UInt64)(UInt32)lastWmiRet, 32);   // 0 ok, 3/4/5 BIOS codes, 0xFFFFFFFx eval failure
    setProperty("ZeroInsize", zeroInsize ? 1ULL : 0ULL, 32);
    setProperty("Mode", (UInt64)cfg.mode, 32);
    if (lastWirelessValid) {
        setProperty("Wireless_Raw", (UInt64)lastWireless, 32);
        for (UInt32 r = 0; r < 3; r++) {
            if (!(lastWireless & (1u << r))) continue;
            static const char *names[3] = { "Wifi", "Bluetooth", "Wwan" };
            char k[24];
            snprintf(k, sizeof(k), "%s_SwOn", names[r]);
            setProperty(k, (lastWireless & (0x200u << (r * 8))) ? 1ULL : 0ULL, 32);
            snprintf(k, sizeof(k), "%s_HwOn", names[r]);
            setProperty(k, (lastWireless & (0x800u << (r * 8))) ? 1ULL : 0ULL, 32);
        }
    }
    if (cfg.dbg) IOLog(TAG "%s: apply=%u events=%u ret=%d raw=0x%x\n", why, applyCount, eventCount, lastWmiRet, lastWireless);
}

IOService *HPWirelessLED::probe(IOService *provider, SInt32 *score)
{
    if (!OSDynamicCast(IOACPIPlatformDevice, provider)) return nullptr;
    return super::probe(provider, score);
}

bool HPWirelessLED::start(IOService *provider)
{
    acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi || !super::start(provider)) return false;

    cfg.off       = bootHas("-hpwloff");
    cfg.dbg       = bootHas("-hpwldbg");
    cfg.mode      = bootArg("hpwl_mode", 1);
    cfg.delayMs   = bootArg("hpwl_delay", 2000);
    cfg.evDelayMs = bootArg("hpwl_evdelay", 300);
    cfg.pollMs    = bootArg("hpwl_poll", 0);
    cfg.hotkeys   = bootArg("hpwl_hk", 1) != 0;
    if (PE_parse_boot_argn("hpwl_acpi", cfg.acpiName, sizeof(cfg.acpiName)))
        cfg.acpiName[4] = 0;                            // ACPI names are 4 chars
        else
            cfg.acpiName[0] = 0;
    UInt32 a = 0;
    cfg.hasAcpiArg = PE_parse_boot_argn("hpwl_acpiarg", &a, sizeof(a));
    cfg.acpiArg = a;

    // Role: WMI device (has _WDG with HP GUIDs) or the HPQ6001 hotkey device (no _WDG).
    bool bios = false, ev = false; UInt8 nid = 0; char m[5] = {0};
    if (acpi->validateObject("_WDG") == kIOReturnSuccess) {
        if (!parseWdg(acpi, bios, m, ev, nid) || (!bios && !ev)) return false;   // someone else's WMI device
        role = RoleWmi;
        haveEvent = ev;
        eventNotify = nid;
        if (bios) {
            acpi->retain();
            wmi = acpi;
            memcpy(biosMethod, m, sizeof(biosMethod));
        }
    } else {
        role = RoleHotkey;
    }
    setProperty("HpwlName", acpi->getName());
    if (role == RoleWmi) {
        setProperty("HasBiosGuid", bios ? 1ULL : 0ULL, 32);
        setProperty("HasEventGuid", ev ? 1ULL : 0ULL, 32);
        if (bios) setProperty("WmiMethod", biosMethod);
        if (ev) setProperty("EventNotifyId", (UInt64)nid, 32);
    }
    publish("start");

    if (cfg.off) {
        IOLog(TAG "disabled by -hpwloff\n");
        setProperty("LastReason", "disabled");
        registerService();
        return true;
    }

    workLoop = IOWorkLoop::workLoop();
    if (workLoop) {
        timer = IOTimerEventSource::timerEventSource(this, [](OSObject *o, IOTimerEventSource *t) {
            HPWirelessLED *self = OSDynamicCast(HPWirelessLED, o);
            if (!self) return;
            self->onTimer();
            if (self->cfg.pollMs && !self->flags && self->pendingEvents <= 0)
                t->setTimeoutMS(self->cfg.pollMs);
        });
        if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) {
            IOLog(TAG "timer setup failed\n");
            OSSafeReleaseNULL(timer);
            OSSafeReleaseNULL(workLoop);
            return false;
        }
    } else {
        return false;
    }

    PMinit();
    provider->joinPMtree(this);
    static IOPMPowerState states[kHPWLPowerStates] = {
        {1, kIOPMPowerOff, kIOPMPowerOff, kIOPMPowerOff, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMPowerOn,  kIOPMPowerOn,  kIOPMPowerOn,  0, 0, 0, 0, 0, 0, 0, 0}
    };
    registerPowerDriver(this, states, kHPWLPowerStates);

    started = true;
    schedule(FlagApply, cfg.delayMs);   // EC/WMI may not be ready at the very first moment of boot
    registerService();
    return true;
}

void HPWirelessLED::stop(IOService *provider)
{
    started = false;
    if (timer) {
        timer->cancelTimeout();
        if (workLoop) workLoop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);
    }
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(wmi);
    PMstop();
    super::stop(provider);
}

IOReturn HPWirelessLED::setPowerState(unsigned long whichState, IOService *)
{
    if (kIOPMPowerOff != whichState && started && !cfg.off)
        schedule(FlagApply, 1500);      // EC resets the LED state on resume
        return kIOPMAckImplied;
}
