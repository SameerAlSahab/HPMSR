# HPMSR (HP EliteBook 1030 G2)

Fork of arter97/SimpleMSR for Kaby Lake-U HP laptops whose firmware blocks **Turbo Boost on DC**
(e.g. with a non-genuine battery: "battery does not meet minimum system requirements").
It runs after boot, so it does not need the locked BIOS setting.

On every logical CPU, at start, on every wake and while polling, it:

- clears `IA32_MISC_ENABLE` (0x1A0) bit 38 (turbo disable)
- clears `MSR_POWER_CTL` (0x1FC) bit 0 (BD_PROCHOT response)
- optionally sets PL1/PL2 (0x610) and the turbo activation ratio (0x64C), if the firmware did not lock them

Polling is cheap: it reads the MSRs on one core and only sends the all-core rendezvous when
the firmware undid something (plus a safety re-apply every 8th tick).

## Install

`HPMSR.kext` goes in `EFI/OC/Kexts/` (not `UEFI/Drivers`) with a `Kernel -> Add` entry:
`BundlePath` `HPMSR.kext`, `ExecutablePath` `Contents/MacOS/HPMSR`, `PlistPath` `Contents/Info.plist`.

## Wireless LED / F11 key (HPWirelessLED)

Second driver in the same kext (`HPWL.cpp`). Fixes the airplane-mode/wireless key LED that stays lit
under macOS. The firmware interface is taken from the Linux
[`hp-wmi.c`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/hp/hp-wmi.c) and
[`wireless-hotkey.c`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/wireless-hotkey.c).

The EC drives that LED from the radio state the OS reports through the HP WMI BIOS method. Windows/Linux
report it at boot; macOS never does, so the EC keeps its power-on default (LED lit). Patching ACPI
names (e.g. `WLBU`) only changes the ACPI side, not what the EC was told. The kext does what Linux does:

- finds the WMI device by parsing `_WDG` (BIOS GUID `5FB7F034-2C63-45E9-BE91-3D44E2C707E4`, normally `WMBB`)
- reads query `0x05` (legacy), falls back to `0x1b` (wireless2), exactly like `hp_wmi_rfkill_setup()`
- writes "radios unblocked" at boot, on wake, and after every key event
- key events: `HPQ6001` ACPI `Notify(0x80)` and the HP WMI event GUID (`_WED`, event id `0x05`)

It attaches to `HPQ6001` and `PNP0C14` ACPI devices (`IOProviderClass IOACPIPlatformDevice`). Your DSDT
must keep those devices visible to macOS and the WMI method must run (some HP BIOSes check `_OSI`).

| arg | meaning | default |
|---|---|---|
| `-hpwloff` | load but do nothing | |
| `-hpwldbg` | verbose IOLog | |
| `hpwl_mode=<n>` | `1` radios unblocked (LED off), `2` radios blocked (LED on, to test polarity), `0` read-only diagnostics | `1` |
| `hpwl_delay=<ms>` | delay before first apply after boot | `2000` |
| `hpwl_evdelay=<ms>` | delay between key event and re-apply | `300` |
| `hpwl_poll=<ms>` | re-check periodically (writes only on mismatch), `0` = off | `0` |
| `hpwl_hk=0` | ignore key events | |
| `hpwl_acpi=<NAME>` / `hpwl_acpiarg=<n>` | also call this ACPI method (e.g. `WLBU`) with an optional integer on every apply | off |

Check it (`ioreg -l -c HPWirelessLED | grep -iE "role|wmi|wireless|rfkill|last|count|hook"`):

- `Role` is `wmi` or `hotkey` (you should see one instance per matched device)
- `WmiMethod` = `WMBB`, `HasBiosGuid = 1`: the BIOS GUID was found in `_WDG`
- `LastWmiReturn = 0`: last query succeeded (`3/4/5` = BIOS rejected it, `4294967295` and similar = ACPI evaluation failed)
- `Wireless_Raw`, `Wifi_SwOn`, `Wifi_HwOn`, ...: what the BIOS reports; `ApplyPath` = `legacy` or `wireless2`
- `EventCount`/`LastNotify`/`LastWmiEventId`: press the key; these should change

Troubleshooting: boot once with `hpwl_mode=2 -hpwldbg`. If the LED turns **on**/stays on and `hpwl_mode=1` turns it
**off**, the interface works. If `LastWmiReturn` is non-zero or `HasBiosGuid = 0`, send that ioreg output.

## Boot-args (all optional)

| arg | meaning | default |
|---|---|---|
| `-hpmsroff` | load but do nothing | |
| `-hpmsrdbg` | extra IOLog output | |
| `hpmsr_poll=<ms>` | poll interval, `0` = only start + wake | `250` |
| `hpmsr_pl1=<W>` / `hpmsr_pl2=<W>` | package power limits, `0` = leave alone | `0` |
| `hpmsr_tact=<n>` | write MSR 0x64C turbo activation ratio | untouched |
| `hpmsr_psys=1` | read platform (PSys) power limit MSR 0x65C into ioreg | off |
| `hpmsr_psys_pl1=<W>` / `hpmsr_psys_pl2=<W>` | write PSys PL1/PL2 (needs `hpmsr_psys=1`, only if unlocked) | `0` |

## Check that it works (no log access needed)

```
ioreg -l -c HPMSR | grep -iE "msr|count|poll|bit"
```

- `TurboDisabledBit38 = 0` and `BDPROCHOTBit0 = 0`: the bits are clear on this core.
- `ReapplyCount > 0`: firmware/EC sets them again after HPMSR cleared them (lower `hpmsr_poll`).
- `PkgLimitLocked = 1`: PL1/PL2 cannot be changed from the OS.
- `MSR_1AD_TURBO_RATIO`, `MSR_64C_TURBO_ACT`, `MSR_601_VR_CURRENT`: extra limits to compare against `powermetrics`.
- `PerfLimitSeen_16bit`: OR of the live "limit reasons" bits (MSR 0x64F) seen while polling. Run a load, then read it: it names what holds the clock down (PROCHOT, thermal, VR, power limit...).

Then run a 4-thread load on battery and watch the frequency (Intel Power Gadget or
`sudo powermetrics --samplers cpu_power -i 1000`).

## Build

Like the acidanthera kexts, against [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK):

```
git clone https://github.com/acidanthera/MacKernelSDK
xcodebuild -jobs 1 -configuration Release   # -> build/Release/HPMSR-<version>-RELEASE.zip
```

CI (`.github/workflows/build.yml`) does the same, plus a clang analyzer job.

---
# Upstream: SimpleMSR
SimpleMSR is an extremely simple kernel extension for macOS, writing MSR values.
It uses native macOS PM callbacks to restore MSR values without sleep/resume watchers.
Thanks also to nanoant/DisableTurboBoost.kext for the all-core `mp_rendezvous_no_intrs` MSR write.
