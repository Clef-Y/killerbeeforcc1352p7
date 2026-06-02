# Beehive Firmware — Status & Handoff

**Project:** Custom firmware (`Beehive`) + KillerBee driver (`dev_sl_beehive.py`) adding LP-CC1352P7-1 support to KillerBee for 802.15.4 / ZigBee sniff + inject + jam + SyncWord override.

**For a fresh Claude Code instance:** read this file first, then look at the actual files referenced. Everything past "discovered facts" is verified from real output during the previous session. Don't re-discover what's already in here.

---

## How to use this document

1. **Skim §1 (current blocker)** — that's where the work resumes.
2. **§2 (env)** — paths, env vars, what's installed where.
3. **§3 (files)** — what each source file is, current state, last modification.
4. **§4 (decisions)** — design choices already made. Do NOT relitigate.
5. **§5 (resolved issues)** — past bugs and their fixes, in order. Helps recognize regressions.
6. **§6 (next steps)** — concrete plan to first `.hex` and beyond.
7. **§7 (gotchas)** — surprises learned the hard way.

---

## 1. Current Blocker — `make` produces compile errors

The Makefile builds, `make` runs, the compiler finds all the headers, but `radio.c` fails with:

```
src/radio.c:52: error: unknown type name 'rfc_dataEntryGeneral_t'
src/radio.c:68: error: 'rfc_dataEntryGeneral_t' undeclared
... (multiple related errors from the same root cause)
```

**Diagnosis:** missing `#include` for `rf_data_entry.h`. The type is defined there, not in `rf_common_cmd.h`.

**Fix (one line, in `src/radio.c`):** add this directly after the `rf_common_cmd.h` include:

```c
#include DeviceFamily_constructPath(driverlib/rf_data_entry.h)
```

After the fix, run `make` again. Expect more errors — work through them iteratively. They will all be of the same character: missing includes, occasional type mismatch, occasional missing extern. Each is mechanical.

**Likely next errors** (predict and pre-empt):

- `HWREG` / `FCFG1_BASE` undeclared → add `#include DeviceFamily_constructPath(inc/hw_types.h)`
- `RF_TxPowerTable_*` types missing → already covered by `<ti/drivers/rf/RF.h>`, but if not, add `<ti/drivers/rf/RFCC26X2.h>`
- `TRIG_NEVER` / `COND_NEVER` undeclared → already in `rf_common_cmd.h`, should be fine
- Linker `undefined reference to RF_*` → library order issue in Makefile, swap order

---

## 2. Environment

### 2.1 Host
- Hardware: MacBook M4 (Apple Silicon)
- Host OS: macOS 26.5
- VM: UTM running QEMU emulating **x86_64** Ubuntu 24.04 Server
- Username inside VM: `mike`
- Compilation speed: 3–10× slower than native due to QEMU x86_64 emulation. **Be patient with `make` runs.**
- USB passthrough: working. The LP-CC1352P7-1 board (XDS110 debugger) is accessible inside the VM:
  - VID `0x0451` PID `0xbef3`
  - Serial: `L45003IW`
  - XDS110 firmware: `03.00.00.15`
  - Device nodes when connected: `/dev/ttyACM0` (XDS110 cmd port), `/dev/ttyACM1` (UART)

### 2.2 Toolchain
| Tool | Path | Notes |
|------|------|-------|
| `arm-none-eabi-gcc` | `/usr/bin/arm-none-eabi-gcc` (13.2.1) | apt: `gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib` |
| `tiarmclang` (TI ARM-CLANG) | `/home/mike/ti/ti-cgt-armllvm_5.1.1.LTS/bin/tiarmclang` | Installed but **unused** (we chose the GCC path) |
| `openocd` | `/usr/bin/openocd` (0.12.0) | apt-installed, replaces UniFlash (UniFlash's Electron GUI deps fail on Ubuntu 24.04) |
| `sysconfig_cli.sh` | `/home/mike/ti/sysconfig_1.21.1/sysconfig_cli.sh` | Version 1.21.1+3772, matches SDK 8.32 requirement |

### 2.3 SDK and FreeRTOS
| Component | Path |
|-----------|------|
| TI SimpleLink CC13xx/CC26xx SDK 8.32 | `/home/mike/ti/simplelink_cc13xx_cc26xx_sdk_8_32_00_07/` (1.5 GB, from Linux ZIP, NOT .run installer) |
| FreeRTOS Kernel v10.4.6 | `/home/mike/ti/FreeRTOS-Kernel-10.4.6/` (downloaded from GitHub, SDK 8.32's compatible version) |

Required env vars (must be `export`ed in every shell — add to `~/.bashrc`):
```bash
export SIMPLELINK_SDK=/home/mike/ti/simplelink_cc13xx_cc26xx_sdk_8_32_00_07
export FREERTOS_INSTALL_DIR=/home/mike/ti/FreeRTOS-Kernel-10.4.6
```

### 2.4 Project paths
| Thing | Path |
|-------|------|
| Project root | `/home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/` |
| Firmware dir | `/home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/firmware/cc1352p7_beehive/` |
| Firmware source | `.../firmware/cc1352p7_beehive/src/` |
| KillerBee Python patches | `/home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/killerbee_patches/` |
| SysConfig output (already generated) | `~/beehive_build/syscfg_out/` |
| Working dir for syscfg regeneration | `~/beehive_build/` |

---

## 3. File Inventory & State

### 3.1 Firmware src/ files (in `firmware/cc1352p7_beehive/src/`)

| File | Status | Notes |
|------|--------|-------|
| `main.c` | ✅ Aligned to new symbols | Entry is `main()`, calls `Board_init()`, all radio/UART init moved into `beehive_task` (so RTOS scheduler runs first). Uses `SysCtrlSystemReset()`. |
| `radio.c` | ⚠ **Missing one include** | Symbols aligned to SysConfig output (`_ieee154` / `_fsk_200kbps`), but missing `rf_data_entry.h`. This is the **current blocker** (see §1). |
| `radio.h` | ✅ | Unchanged. Public API declarations. |
| `proto.c` / `proto.h` | ✅ | KISS-like wire protocol (0x7E delim, 0x7D escape, CRC-16/CCITT-FALSE). Note: `CMD_PING` macro name collides with TI's `rf_common_cmd.h` but only a warning, ignore it. |
| `freertos_hooks.c` | ✅ | Provides `vApplicationGetIdleTaskMemory` / `vApplicationGetTimerTaskMemory` / `vApplicationStackOverflowHook` / `vApplicationMallocFailedHook`. |
| `startup_cc1352p7_gcc.c` | ✅ Copied | From `$SIMPLELINK_SDK/source/ti/devices/cc13x2x7_cc26x2x7/startup_files/startup_gcc.c`. |
| `ti_radio_config.{c,h}` | ✅ Copied | SysConfig-generated. Contains dual-PHY RF setup (IEEE 802.15.4 2.4 GHz + 802.15.4g 200 kbps GFSK). **Do not edit by hand** — regenerate via syscfg if needed. |
| `ti_drivers_config.{c,h}` | ✅ Copied | SysConfig-generated. Defines `CONFIG_UART2_0`, `CONFIG_GPIO_GLED`, `Board_init()`. |
| `ti_devices_config.c` | ✅ Copied | SysConfig-generated. CCFG (customer config). |

### 3.2 Build files (in `firmware/cc1352p7_beehive/`)

| File | Status | Notes |
|------|--------|-------|
| `Makefile` | ✅ Final form | Uses `arm-none-eabi-gcc`, links against 4 TI prebuilt libs (paths from `ti_utils_build_linker.cmd.genlibs`) + FreeRTOS sources. `--start-group ... --end-group` wraps OBJ + LIBS to resolve cross-refs. |
| `cc1352p7_gcc.lds` | ✅ | Custom linker script. Memory: FLASH `0x00000000`–`0x000AFFA8` (704 KB minus CCFG), FLASH_CCFG `0x000AFFA8` (88 B), SRAM `0x20000000` (144 KB), GPRAM `0x11000000` (8 KB). Symbols: `_data, _edata, _ldata, _bss, _ebss, _estack`, `ENTRY(ResetISR)`. |
| `docs/PROTOCOL.md` | ✅ | Wire protocol spec. |
| `docs/99-beehive.rules` | ✅ | udev rule. To install: `sudo cp docs/99-beehive.rules /etc/udev/rules.d/` |

### 3.3 SysConfig source

`~/beehive_build/beehive.syscfg` — the script that generates `ti_radio_config.{c,h}` etc. **If you change anything radio-related** (PHY, channel, PA settings), edit this and regenerate. Successful CLI invocation:

```bash
cd ~/beehive_build
$HOME/ti/sysconfig_1.21.1/sysconfig_cli.sh \
    -o ./syscfg_out \
    -s "$SIMPLELINK_SDK/.metadata/product.json" \
    -b /ti/boards/LP_CC1352P7_1 \
    -r tirtos7 \
    --compiler gcc \
    beehive.syscfg
```

Important syscfg facts:
- Board ref is `/ti/boards/LP_CC1352P7_1` (with prefix). Without prefix it fails.
- The exit code is **always 0** even on error — check for `syscfg_out/ti_radio_config.c` existence to determine success.
- After generating, copy the outputs into the firmware `src/`:
  ```bash
  SRC=/home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/firmware/cc1352p7_beehive/src
  cp ~/beehive_build/syscfg_out/ti_radio_config.{c,h}   $SRC/
  cp ~/beehive_build/syscfg_out/ti_drivers_config.{c,h} $SRC/
  cp ~/beehive_build/syscfg_out/ti_devices_config.c     $SRC/
  ```

### 3.4 Generated symbol map (the truth — pinned from `ti_radio_config.h`)

These are the actual symbol names exported by SysConfig. Use them verbatim in `radio.c`:

**IEEE 802.15.4 2.4 GHz O-QPSK 250 kbps:**
- `RF_prop_ieee154` (RF_Mode)
- `RF_cmdRadioSetup_ieee154` (type `rfc_CMD_RADIO_SETUP_PA_t` — **note the `_PA` suffix**, CC1352P7 has high-PA)
- `RF_cmdFs_ieee154`, `RF_cmdIeeeRx_ieee154`, `RF_cmdIeeeTx_ieee154`, `RF_cmdTxTest_ieee154`
- `pOverrides_ieee154[]`
- `txPowerTable_ieee154` (macro → `txPowerTable_2400_pa5`)
- **`RF_cmdIeeeCcaReq` is NOT exported** by SysConfig (this command doesn't exist in `cmdList_ieee_15_4` options)

**Sub-GHz 2-GFSK 200 kbps (802.15.4g):**
- `RF_prop_fsk_200kbps` (RF_Mode)
- `RF_cmdPropRadioDivSetup_fsk_200kbps` (type `rfc_CMD_PROP_RADIO_DIV_SETUP_PA_t`)
- `RF_cmdFs_fsk_200kbps`, `RF_cmdPropRxAdv_fsk_200kbps`, `RF_cmdPropTxAdv_fsk_200kbps`
- `pOverrides_fsk_200kbps[]`, `pOverrides_fsk_200kbpsTxStd[]`, `pOverrides_fsk_200kbpsTx20[]`
- `RF_PROP_txPowerTable_fsk_200kbps` (table)

**Driver config (from `ti_drivers_config.h`):**
- `CONFIG_UART2_0` (XDS110 UART, TX=DIO13, RX=DIO12)
- `CONFIG_GPIO_GLED` (green LED on DIO7)
- `Board_init()` (call once before scheduler starts)

---

## 4. Architecture Decisions (DON'T relitigate)

These were debated, decided, and acted upon. Don't reopen unless a hard blocker forces it.

| # | Decision | Why |
|---|----------|-----|
| D1 | **Plan B: Custom firmware "Beehive" + new KillerBee driver `dev_sl_beehive.py`** | Plan A would have been a patched stock TI firmware — too restrictive. Plan B unlocks all features: sniff, inject, carrier jam, reflexive jam, SyncWord override, dual-PHY. |
| D2 | **GCC over TI ARM-CLANG** | Tooling more accessible, output essentially equivalent for this kind of bare-metal firmware. |
| D3 | **OpenOCD over UniFlash** | UniFlash needs 14 GUI libs incl. `libgconf-2-4` (deprecated in Ubuntu 24.04). OpenOCD apt-installs cleanly. |
| D4 | **Self-supplied FreeRTOS v10.4.6** | SDK 8.32 ships FreeRTOS as IAR-only precompiled `.a`. No GCC version exists. The SDK assumes you supply your own kernel sources. v10.4.6 is what SDK 8.32 documents as "compatible". |
| D5 | **Single `beehive.syscfg` with both PHYs `useMulti=true`** | Multi-protocol RF Core mode. CC1352P7 supports it natively. |
| D6 | **FreeRTOSConfig.h from SDK pregenerated config** | TI's `kernel/freertos/builds/.meta/cc13x2x7_cc26x2x7/release/pregenerated_configuration/FreeRTOSConfig.h` has chip-tuned interrupt priorities and tick freq. Don't write our own. |
| D7 | **CCA in IEEE TX: rely on RF Core's internal mechanism, no standalone CMD_IEEE_CCA_REQ** | SysConfig's `cmdList_ieee_15_4` doesn't export it. KillerBee's `TX_FLAG_SKIP_CCA` is still in the API as a placeholder. |
| D8 | **Jam carrier: use generated `RF_cmdTxTest_ieee154`, not hand-constructed CMD_TX_TEST** | Cleaner, leverages SysConfig overrides. |

---

## 5. Resolved Issues (chronological, for regression detection)

Each of these was hit and fixed. If they recur, root cause is probably listed here.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| R1 | Missing `rf_data_entry.h` include in early `radio.c` | Wasn't in initial draft | Added (and currently needs re-adding — see §1) |
| R2 | `e->data[0]` not valid for `rfc_dataEntryGeneral_t` | `data` is a flexible array member, accessing `[0]` warned | Changed to `(uint8_t *)e + sizeof(rfc_dataEntryGeneral_t)` |
| R3 | Linker script symbol names wrong (`__data_start__` vs `_data`) | Used CMSIS convention, TI startup uses underscored | Rewrote `.lds` with TI's expected names |
| R4 | Missing `PowerCC26X2_freertos.c` from DPL | Initial source list incomplete | Added to `DPL_SRC` in Makefile |
| R5 | Linker couldn't resolve cross-refs between TI prebuilt libs and our DPL objects | Library order issue | Wrapped `OBJ + LIBS + SYSLIBS` in `-Wl,--start-group ... --end-group` |
| R6 | `freertos_hooks.c` symbols undefined | FreeRTOS heap_4 needs hook callbacks user-provided | Created `freertos_hooks.c` with the four required hooks |
| R7 | `ClockP_freertos.c` and `ClockPCC26X2_freertos.c` defining same symbols | Both included by accident | Removed generic `ClockP_freertos.c` from DPL_SRC; keep the CC26X2-specific one |
| R8 | `driverlib.lib` path had bogus `sysconfig/` segment | Copy-paste error in Makefile | sed-fixed; correct path: `$(SDK)/source/ti/devices/$(DEV)/driverlib/bin/gcc/driverlib.lib` |
| R9 | sysconfig CLI: `--script` arg name not recognized | Arg name is positional, not flag | Pass `beehive.syscfg` as final positional arg |
| R10 | sysconfig CLI: `-b LP_CC1352P7_1` "No such resource" | Board name needs `/ti/boards/` prefix | Use `-b /ti/boards/LP_CC1352P7_1` |
| R11 | sysconfig CLI: `cmdRadioSetup` not in `cmdList_ieee_15_4` valid options | Wrong name — CC1352P7 has PA, needs `cmdRadioSetupPa` | Used `cmdRadioSetupPa` in cmdList |
| R12 | sysconfig CLI: `cmdIeeeCcaReq` not in `cmdList_ieee_15_4` valid options | Not exported by SysConfig at all | Removed from cmdList; handle CCA differently in firmware (see D7) |
| R13 | sysconfig generated SyntaxError "Unexpected token '<'" | The literal text `<paste content here>` was written into the file by mistake (placeholder not replaced) | Wrote the actual syscfg content via heredoc |

---

## 6. Next Steps (concrete, in order)

### Immediate: get to first `.hex`

1. **Fix the current blocker** (see §1) — add `rf_data_entry.h` include to `radio.c`:
   ```bash
   sed -i '/rf_common_cmd.h/a\#include DeviceFamily_constructPath(driverlib/rf_data_entry.h)' \
       /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/firmware/cc1352p7_beehive/src/radio.c
   ```

2. **Run `make`**, iterate on errors:
   ```bash
   cd /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/firmware/cc1352p7_beehive
   make 2>&1 | tee build.log
   ```
   Each error is mechanical. Don't panic. Pattern:
   - "unknown type X" → find which header defines it (`grep -r 'typedef.*X' $SIMPLELINK_SDK/source`), add include
   - "undefined reference Y" → either missing source file in Makefile or missing library link, or library order needs swapping
   - "section overflow" → linker script needs adjustment (very unlikely for a project this size)

3. **Successful build emits `cc1352p7_beehive.hex`** (Intel HEX) and `cc1352p7_beehive.out` (ELF). Expected size: 80-150 KB of FLASH, 20-40 KB of SRAM.

### Flash and smoketest

4. **Flash via OpenOCD** (XDS110, the on-board debugger):
   ```bash
   make flash
   ```
   Alternative if XDS110 acts up: ROM serial bootloader (hold BTN-1 + tap RESET first):
   ```bash
   make flash-bsl
   ```

5. **Install udev rule** (so the device shows up as `/dev/beehive`):
   ```bash
   sudo cp firmware/cc1352p7_beehive/docs/99-beehive.rules /etc/udev/rules.d/
   sudo udevadm control --reload-rules
   sudo udevadm trigger
   ```

6. **Smoketest** (CMD_PING round-trip):
   ```bash
   cd /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7
   python3 tests/smoketest_beehive.py /dev/ttyACM1
   ```
   (or `/dev/beehive` if udev rule is installed)

   Expected output: connects, sends CMD_PING, receives EVT_PONG, prints EUI-64, exits 0. CMD_PING wire bytes are `7E 01 00 3E 2E 7E` (verified byte-for-byte).

### Hook into KillerBee

7. **Set up Python venv + install patched KillerBee:**
   ```bash
   python3 -m venv ~/.venvs/killerbee
   source ~/.venvs/killerbee/bin/activate
   git clone https://github.com/riverloopsec/killerbee.git ~/killerbee
   cd ~/killerbee
   # Apply the 3 patches from killerbee_patches/
   patch -p1 < /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/killerbee_patches/__init__.py.patch
   patch -p1 < /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/killerbee_patches/kbutils.py.patch
   patch -p1 < /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/killerbee_patches/config.py.patch
   # Drop in the driver
   cp /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/killerbee_patches/dev_sl_beehive.py killerbee/
   pip install -e .
   ```

8. **Verify**: `zbid` should list `LP-CC1352P7-1 (Beehive firmware)`.

9. **Real capture** (the goal):
   ```bash
   zbdump -i /dev/beehive -f 15 -w capture.pcap
   ```
   Then open `capture.pcap` in Wireshark. Channel 15 is 2.425 GHz, common for Zigbee.

### After basic sniff works

- Test inject: `zbreplay -i /dev/beehive -r capture.pcap`
- Test jamming: `python3 tests/test_jam_carrier.py /dev/beehive`
- Test SyncWord override (custom feature): `python3 tests/test_sync_override.py /dev/beehive`

---

## 7. Gotchas / Surprises (read this before debugging weird stuff)

1. **SysConfig CLI returns exit code 0 even on error.** Always check for the existence of output files (`syscfg_out/ti_radio_config.c`) to verify success, not `$?`.

2. **SDK paths have placeholders in `imports.mak`.** Look like `/home/username/...`. Don't trust them — verify each path.

3. **Compilation in this VM is SLOW** (QEMU x86_64 emulation on M4). A full clean `make` can take 3–10 minutes. Don't assume it's hung.

4. **The XDS110 debugger has two USB serial endpoints:** `/dev/ttyACM0` is the auxiliary data/cmd port, `/dev/ttyACM1` is the application UART (where the firmware's UART2 output lands). Smoketest connects to `/dev/ttyACM1`.

5. **FreeRTOS v11.x is NOT compatible** with SDK 8.32 RF Driver. Stick with v10.4.6. (We initially tried v11.3.0 — switched after recognizing TI's "v10.4.x compatible" note.)

6. **The proxied user might appear as `user` not `mike` in some places.** Username is `mike`.

7. **Two USB cable issue early on:** USB Micro cable must be data-capable, not power-only. (Old issue, resolved, but if device suddenly stops enumerating, this is a fallback theory.)

8. **`CMD_PING` in proto.h collides with `CMD_PING` macro in TI's `rf_common_cmd.h`** — emits a `-Wmacro-redefined` warning. It's just a warning. Ignore. (Optionally rename `CMD_PING` to `BH_CMD_PING` in proto.h to silence it.)

9. **The Beehive wire protocol's CMD_PING bytes are `7E 01 00 3E 2E 7E`** — verified against C codec, Python codec, and unit tests. Don't change unless you regenerate everything.

10. **MakeFile rule for inhibiting empty-line errors:** if you `cat > Makefile <<EOF` and an empty line ends up between rules where make expects a target continuation, you get cryptic syntax errors. Remove blank lines between continuation rules.

---

## 8. Quick-Reference: How to Resume Work

If you're a fresh Claude Code instance arriving at this project, the first few commands to run for orientation:

```bash
# Confirm env
echo SDK=$SIMPLELINK_SDK
echo FRTOS=$FREERTOS_INSTALL_DIR

# See current state
cd /home/mike/killerbeeforcc1352p7/killerbee_cc1352p7/firmware/cc1352p7_beehive
ls src/
cat Makefile | head -30

# Re-attempt the build to see current error
make 2>&1 | tee build.log | tail -50

# Look at the part of radio.c that's failing
grep -n "rf_data_entry\|rfc_dataEntryGeneral" src/radio.c

# If radio.c is missing the rf_data_entry include, fix:
sed -i '/rf_common_cmd.h/a\#include DeviceFamily_constructPath(driverlib/rf_data_entry.h)' src/radio.c
make 2>&1 | tail -30
```

The main hard work is done. What remains is mostly: read errors, add includes, re-run make, loop.

Estimated time to first successful `.hex`: **20–60 minutes of iteration** with Claude Code at the wheel. After that, flashing and smoketest is another 30 minutes if the hardware behaves.
