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

## Boot-args (all optional)

| arg | meaning | default |
|---|---|---|
| `-hpmsroff` | load but do nothing | |
| `-hpmsrdbg` | extra IOLog output | |
| `hpmsr_poll=<ms>` | poll interval, `0` = only start + wake | `250` |
| `hpmsr_pl1=<W>` / `hpmsr_pl2=<W>` | package power limits, `0` = leave alone | `0` |
| `hpmsr_tact=<n>` | write MSR 0x64C turbo activation ratio | untouched |
| `hpmsr_force=1` | keep requesting turbo on battery: all cores, HWP request min=base/max=turbo/EPP 0 (or PERF_CTL ratio if HWP is off) and EPB 0, re-applied every `hpmsr_force_ms` | off |
| `hpmsr_force_ms=<ms>` | forcing interval (min 20) | `100` |
| `hpmsr_minratio=<n>` | HWP minimum ratio while forcing, `0` = base ratio | `0` |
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

- `HWPEnabled`, `EPB`, `CurrentRatio`, `PerfCtlRatioRequest`, `MSR_774_HWP_REQUEST_cpu`: what macOS asks for. Run the same command on battery and on AC and compare.
- `PerfLimitLog_sticky`: limit reasons since boot (bit 0 PROCHOT, 1 thermal, 4 PL1, 5 PL2, 6 current, 8 VR thermal...).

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
