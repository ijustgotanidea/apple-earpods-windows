# Apple EarPods Bridge (USB-C to Lightning Adapter on Windows)

**English** | [Português](README.pt.md)

Lightweight native user-mode audio bridge (C++ / WinUSB + WASAPI) that makes the **Apple USB-C to Lightning Adapter** (`USB\VID_05AC&PID_1710`, Model **A2868** / **MUQX3AM/A**, **MUQX3ZM/A**, **MUQX3BE/A**) with **Lightning EarPods** work seamlessly on **Windows 10 & Windows 11** — fixing Device Manager **Code 10 ("This device cannot start")** (`0xC000000E` / `0xC0440025` on `usbaudio2.sys`), while keeping native Windows volume control, physical inline `+/-` & `Play/Pause` cable buttons, a dark Windows 11 mini UI (EN/PT), connect/disconnect chimes, and Windows Startup support.

> **Quick download (no compiler required):** grab the prebuilt `AppleEarPodsBridge.exe` from [Releases](https://github.com/ijustgotanidea/apple-earpods-windows/releases/latest) after completing Steps 1–3 below (or build it yourself in Step 4).

---

## Why it does not work natively on Windows (while working on macOS)

The adapter exposes a standard **USB Audio Class 2.0 (UAC2)** + **HID** composite device, but hits **3 Windows-specific blockers**:

1. **BOS Descriptor validation failure (`bcdUSB = 0x0210`):** `usbhub3.sys` queries the Binary Object Store (BOS) descriptor and fails validation (`DescriptorValidationInfo4` bit `0x02000000`).
2. **Serial Number String Descriptor validation failure:** `usbhub3.sys` rejects the serial number descriptor (`Validation Failure of Serial Number String Descriptor`), retries enumeration 4 times (`EnumerationRetryCount = 4`), and fails `usbccgp.sys` with **Code 10 (`0xC000000E` / `STATUS_NO_SUCH_DEVICE`)** before audio interfaces are even created.
3. **No Implicit Feedback support in `usbaudio2.sys`:** once USB enumeration succeeds, Microsoft's inbox `usbaudio2.sys` fails to start with **Code 10 / `0xC0440025`** (System Event ID 37):
   > `The driver could not find a feedback endpoint for an asynchronous data OUT endpoint`

   The adapter uses an asynchronous isochronous OUT endpoint (`EP 0x01`, `bmAttributes = 0x05`, 16/24-bit stereo) clocked via **Implicit Feedback** from the microphone IN endpoint (`EP 0x81`, `bmAttributes = 0x25`, 16/24-bit mono). macOS and Linux support Implicit Feedback; Windows' `usbaudio2.sys` explicitly does not.

### How this bridge solves it

```text
Windows Apps (YouTube, games, Discord...)
        │  (Windows output set to: "CABLE Input")
        ▼
   [ VB-Cable ]
        │  (WASAPI Capture on "CABLE Output" @ 48 kHz 16-bit stereo)
        ▼
[ AppleEarPodsBridge.exe ] ──(WinUSB Isochronous OUT EP 0x01 + Implicit Feedback IN EP 0x81)──► Apple Adapter → EarPods
```

Interface `MI_03` (HID) stays on Windows' native `HidUsb` driver, so the inline cable buttons keep working automatically.

---

## Complete step-by-step setup (all commands)

> **Hardware note:** plug the **Lightning EarPods into the adapter** before connecting to your PC (the adapter only enumerates on USB when a Lightning accessory is attached). If your motherboard has no USB-C port, a USB-A hub with a USB-C port works (tested on a UGREEN hub).

### Step 1 — Unblock USB enumeration in the Windows Registry

Open **Command Prompt (CMD) or PowerShell as Administrator** and run:

```cmd
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v SkipBOSDescriptorQuery /t REG_DWORD /d 1 /f
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v IgnoreHWSerNum /t REG_BINARY /d 01 /f
reg add HKLM\SYSTEM\CurrentControlSet\Control\usbflags /v IgnoreHWSerNum05AC1710 /t REG_BINARY /d 01 /f
```

> **Firmware revision note (`2018`):** this adapter reports `REV_2018` (`USB\VID_05AC&PID_1710&REV_2018`). If yours has a different revision (e.g. `REV_1116`), check its Hardware ID with:
> ```powershell
> Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match 'VID_05AC&PID_1710' } | ForEach-Object { (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_HardwareIds).Data }
> ```
> and replace `2018` in the first two `reg add` commands.

Unplug and replug the adapter (with EarPods connected):
- `USB Composite Device` (`VID_05AC&PID_1710`) becomes **`OK`**.
- `USB Input Device` / `HID-compliant consumer control device` (`MI_03`, cable buttons) become **`OK`**.
- `USB-C to Lightning Adapter` (`MI_00`) appears under *Sound, video and game controllers* with Code 10 (`0xC0440025`) on `usbaudio2.sys` (expected before Step 2).

---

### Step 2 — Bind only the audio interface (`MI_00`) to WinUSB using Zadig

1. Download and run **[Zadig](https://zadig.akeo.ie/)**.
2. Open **Options** → check **List All Devices** *(keep **Ignore Hubs or Composite Parents** checked)*.
3. Select **`USB-C to Lightning Adapter (Interface 0)`** and verify:
   - **USB ID:** `05AC` `1710` `00`
   - **Current driver:** `usbaudio2`
   - **Do not touch** `Interface 3` (inline remote buttons).
4. Set the target driver on the right to **`WinUSB`** and click **Replace Driver**.

*(Optional — direct hardware audio check before VB-Cable)*: build the CLI (`.\build.ps1 -Cli`) and run `.\AppleEarPodsBridgeCli.exe --tone-test` to play a gentle 3-note chime (2.5s) directly to the EarPods and inspect the mic peak.

---

### Step 3 — Install VB-Cable (and optionally Hi-Fi Cable for Microphone)

1. Download the **VBCABLE Driver Pack** from **[vb-audio.com/Cable](https://vb-audio.com/Cable/)**.
2. Extract the zip, right-click **`VBCABLE_Setup_x64.exe`** → **Run as administrator** → **Install Driver**.
3. *(Optional — for the EarPods microphone)* Download **[VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/#DownloadASIOBridge)** (free, same page) and run its `x64` installer as Administrator → **Install Driver**.
4. **Reboot Windows.**
5. After reboot:
   - In Windows Sound (taskbar speaker icon), select **`CABLE Input (VB-Audio Virtual Cable)`** as your **Output** device.
   - *(If using the microphone)* Open `mmsys.cpl` (`Win + R` → `mmsys.cpl`) → **Recording** tab → right-click **`Hi-Fi Cable Output`** → **Properties → Advanced** → set to **`2 channel, 24 bit, 48000 Hz`** (must match `Hi-Fi Cable Input`'s `48000 Hz` or Hi-Fi Cable will stay silent), then select **`Hi-Fi Cable Output`** as your microphone in Windows / Discord / games.
   - *(If NOT using the EarPods mic)* Verify in Sound Recording settings that your main microphone wasn't switched to `CABLE Output`.

---

### Step 4 — Build and run

Tested with **MinGW-w64 / WinLibs GCC** (`g++`, `windres`) on Windows 11.

```powershell
# Build main tray + dark UI app (AppleEarPodsBridge.exe)
.\build.ps1

# Build console binary (AppleEarPodsBridgeCli.exe) and run self-tests
.\build.ps1 -Test

# Direct hardware tone + mic peak test (3 notes @ 48 kHz)
.\AppleEarPodsBridgeCli.exe --tone-test

# Run bridge in console mode for 5 seconds with live stats
.\AppleEarPodsBridgeCli.exe --seconds 5
```

#### Command-line flags
- `--minimized` — starts hidden in the system tray (used automatically by Windows Startup).
- `--rename-devices` — renames `CABLE Input` → **`Apple EarPods`** and `Hi-Fi Cable Output` → **`Apple EarPods Mic`** in Windows Sound (also available in the tray right-click menu).
- `--reset-names` — restores the default `CABLE Input` and `Hi-Fi Cable Output` names.
- `--self-test` — verifies SPSC ring buffer overflow/drain, `FbQueue`, DAC volume clamping, `ChimeGen`, and `+-100 ppm` clock-drift resampling.
- `--tone-test` — plays a gentle 3-note test chime (2.5s) directly over WinUSB and reports mic peak (defaults to `-15 dB`).
- `--console` — runs in console mode printing stats every 2s (`pkts`, `errs`, `fill`, `underruns`).
- `--seconds <N>` — runs in console mode for `N` seconds then exits.
- `--vol <dB>` — sets initial Feature Unit 2 hardware gain in dB (default `0.0`, range `-76.0` to `0.0`).

#### Start with Windows (Startup)
Toggle **Start with Windows** in the UI panel (left-click tray icon) or tray right-click menu. It manages:
```cmd
reg add HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v AppleEarPodsBridge /t REG_SZ /d "\"C:\path\to\AppleEarPodsBridge.exe\" --minimized" /f
```

---

## USB diagnostics (commands used during investigation)

```cmd
:: 1. Capture USB enumeration ETW trace (Run as Administrator)
logman start usbtrace -p Microsoft-Windows-USB-USBHUB3 -o C:\Temp\usbtrace.etl -ets
:: (unplug and replug the adapter, wait 3 seconds)
logman stop usbtrace -ets
```

```powershell
# 2. Inspect non-rundown USBHUB3 enumeration events
Get-WinEvent -Path 'C:\Temp\usbtrace.etl' -Oldest | Where-Object { $_.TaskDisplayName -ne 'USB 3.0 Hub Driver Rundown' }

# 3. Inspect usbaudio2 System Event Log errors
Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='usbaudio2'} -MaxEvents 10 | Format-List
```

---

## Uninstall / rollback

1. Quit `AppleEarPodsBridge.exe` (tray right-click → **Quit**).
2. Remove the registry flags (CMD/PowerShell as Administrator):
   ```cmd
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v SkipBOSDescriptorQuery /f
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags\05AC17102018 /v IgnoreHWSerNum /f
   reg delete HKLM\SYSTEM\CurrentControlSet\Control\usbflags /v IgnoreHWSerNum05AC1710 /f
   reg delete HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v AppleEarPodsBridge /f
   ```
3. In **Device Manager**, right-click `USB-C to Lightning Adapter` (under *Universal Serial Bus devices*) → **Uninstall device** (check *Delete the driver software*) and replug to revert to `usbaudio2`.
4. Optionally uninstall VB-Cable via `VBCABLE_Setup_x64.exe` (as Administrator) → **Remove Driver**.

---

## Repository structure

- `src/audio_sync.h` — lock-free SPSC `StereoRing`, adaptive resampler (`AdaptivePuller`), `FbQueue`, and synthesized `ChimeGen` (OS-independent).
- `src/usb_audio.h` / `src/usb_audio.cpp` — dynamic `winusb.dll` loader, `05AC:1710` discovery, RAII session with safe `CancelIoEx` IRP drain, isochronous OUT + Implicit Feedback IN streaming, and `--tone-test`.
- `src/wasapi_capture.h` / `src/wasapi_capture.cpp` — WASAPI shared-mode `AUTOCONVERTPCM` capture from `CABLE Output` with COM RAII.
- `src/ui.h` / `src/ui.cpp` — dark native Win32/DWM UI (EN/PT auto-detect + live toggle), live DAC gain slider, Startup toggle, tray icon, and `TaskbarCreated` recovery.
- `src/main.cpp` — entry point, thread wiring, CLI, and `--self-test`.
- `assets/app.rc`, `assets/earpods_on.ico`, `assets/earpods_wait.ico` — tray & exe icons (connected / waiting).
- `build.ps1` — build & self-test script.
