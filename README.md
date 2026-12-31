# ZephyrCap G16 (`zephyrcap-g16`)

**[⬇️ Download `ZephyrCap.exe` (Recorder Daemon, ~513 KB)](https://github.com/astralytee/zephyrcap-g16/releases/latest/download/ZephyrCap.exe)** · **[⬇️ Download `ZephyrCapSettings.exe` (Rust Settings GUI, ~3.9 MB)](https://github.com/astralytee/zephyrcap-g16/releases/latest/download/ZephyrCapSettings.exe)** · **[📄 Project Overview PDF](https://github.com/astralytee/zephyrcap-g16/releases/latest/download/ZephyrCap_G16_Project_Overview.pdf)**

**Ultra-lightweight, zero-copy 240 FPS ShadowPlay replacement with up to a 20-minute rolling RAM replay buffer and a standalone Rust settings & telemetry companion app — engineered specifically for the ASUS ROG Zephyrus G16 (2025, Model `GU605CR`).**

Built as the next-generation evolution of [`zencap-ux434fl`](https://github.com/astralytee/zencap-ux434fl), tailored from the ground up for the **Intel Core Ultra 9 285H (Arrow Lake-H)**, **NVIDIA GeForce RTX 5070 Ti Laptop GPU (Blackwell GB205, 9th-Gen NVENC, 12 GB GDDR7)**, **Samsung 16" ROG Nebula OLED 2560×1600 @ 240 Hz**, and **32 GB LPDDR5X-7467**.

---

## Why ZephyrCap G16 Beats Stock ShadowPlay & OBS on the Zephyrus G16

1. **100% Zero-Copy VRAM Pipeline (Up to Source 2560×1600 & 2560×1280 @ 240 FPS):** Captures directly from the display-owning GPU via HDR-aware `IDXGIOutput5::DuplicateOutput1` → fixed-function `ID3D11VideoProcessor` (12-slot GPU NV12 pool) → async Hardware MFT (`IMFDXGIDeviceManager`) on **9th-Gen Blackwell NVENC** (HEVC, AV1, or H.264). Zero CPU frame readback, zero 3D compositor, zero preview window.
2. **Arrow Lake-H Hybrid Core Isolation (Zero P-Core Contention):** Dynamically queries `EfficiencyClass` via `GetLogicalProcessorInformationEx` to map the **non-contiguous** Core Ultra 9 285H topology:
   - **6 P-Cores (`0x3C03` — Cores 0, 1, 10, 11, 12, 13):** Left **100% untouched** for games.
   - **8 Compute E-Cores (`0x03FC` — Cores 2–9):** Capture, NVENC async event loop, and MMCSS WASAPI audio.
   - **2 SoC LPE-Cores (`0xC000` — Cores 14–15, EcoQoS + `THREAD_MODE_BACKGROUND_BEGIN`):** Background MP4 flush, Tray UI, and Named Pipe IPC.
3. **20-Minute Zero-Copy RAM Ring Buffer:** Uses immutable `std::shared_ptr<const std::vector<uint8_t>>` packet payloads so saving a **20-minute (1,200 s)** replay (~4.5–6 GB) executes with **~0 MB extra RAM duplication spike** and zero disk writes during gameplay. Includes a free-disk-space preflight guard before muxing.
4. **MUX Switch & Advanced Optimus Auto-Recovery:** Automatically binds to whichever GPU drives `MONITORINFOF_PRIMARY` (RTX 5070 Ti in dGPU/MUX mode, Intel Arc 140T QSV in Optimus/battery mode) and seamlessly recovers on `DXGI_ERROR_ACCESS_LOST` when Advanced Optimus switches displays.
5. **Multi-Track MP4 Audio (Separate System + Microphone Tracks):** Captures WASAPI System Loopback and Microphone into frame-locked stereo AAC-LC tracks written as independent MP4 audio tracks (`co64` >4 GB safe, `alternate_group = 0`, labeled `System Audio` / `Microphone` for DaVinci Resolve, Premiere Pro, CapCut, and Audacity). Supports **Separate (2 Tracks, default)**, **Mixed + Separate (3 Tracks)**, and **Single Mixed Track** for both instant replays and manual recordings.
6. **Standalone Rust Settings & Live Telemetry App (`ZephyrCapSettings.exe`):** Native `eframe`/`egui` desktop app talking to `ZephyrCap.exe` over Windows Named Pipe `\\.\pipe\ZephyrCapControl` — live telemetry, press-to-bind hotkeys, 15 s–20 min length slider with live RAM calculator, multi-track audio mode selector + mic noise gate, and one-click Zephyrus G16 profiles with instant live reload.

---

## Verified Hardware Smoke Tests (ASUS ROG Zephyrus G16 GU605CR)

Tested live on **Windows 11 Build 26300**, **RTX 5070 Ti Laptop GPU (Driver 610.47, dGPU Direct MUX)**, **Core Ultra 9 285H**, **Samsung OLED `SDC41A3` 2560×1600 @ 240 Hz**:

| Test Profile | Hardware Encoder (Zero-Copy D3D11) | Output MP4 | Decoded Frames Verified | Audio (48 kHz AAC 192k) | Status |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Source 2560×1600 @ 240 FPS (HEVC, Separate Audio)** | `NVIDIA HEVC Encoder MFT` | `2560×1600` | 300/300 | 2 Tracks (`System Audio` + `Microphone`) | **PASS** |
| **Source 2560×1600 @ 240 FPS (HEVC, Mixed+Separate)** | `NVIDIA HEVC Encoder MFT` | `2560×1600` | 300/300 | 3 Tracks (`Mixed` + `System` + `Mic`) | **PASS** |
| **2560×1280 @ 240 FPS (HEVC)** | `NVIDIA HEVC Encoder MFT` | `2560×1280` | 300/300 | Yes | **PASS** |
| **Source 2560×1600 @ 240 FPS (AV1)** | `NVIDIA AV1 Encoder MFT` (Blackwell 9th-Gen) | `2560×1600` | 300/300 | Yes | **PASS** |
| **1920×1080 @ 120 FPS (H.264)** | `NVIDIA H.264 Encoder MFT` | `1920×1080` | 300/300 | Yes | **PASS** |
| **Named Pipe IPC (`--status` / `--quit`)** | Live JSON Telemetry + Graceful Shutdown | — | — | Yes | **PASS** |

> **Display Note:** The ROG Zephyrus G16 OLED panel's true native resolution is **2560×1600 @ 240 Hz (16:10)**. ZephyrCap's **Source** mode captures native `2560×1600` with zero scaling overhead, and an explicit **2560×1280 @ 240 FPS** preset is built right into both the daemon and Rust Settings App.

---

## 20-Minute Replay Buffer RAM & Storage Sizing (32 GB LPDDR5X)

| Preset | Resolution & FPS | Codec | Bitrate | 5-Min RAM | 10-Min RAM | 20-Min RAM (Max) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Source 240fps Competitive** | `2560×1600 @ 240` | HEVC / AV1 | `40 Mbps` | `1.47 GB` | `2.94 GB` | `5.89 GB` |
| **Source 240fps 20-Min Archive** | `2560×1600 @ 240` | HEVC / AV1 | `30 Mbps` | `1.11 GB` | `2.21 GB` | `4.42 GB` |
| **2560×1280 @ 240fps** | `2560×1280 @ 240` | HEVC / AV1 | `35 Mbps` | `1.29 GB` | `2.58 GB` | `5.15 GB` |
| **1080p @ 120fps Lightweight** | `1920×1080 @ 120` | H.264 / HEVC | `16 Mbps` | `0.59 GB` | `1.19 GB` | `2.37 GB` |
| **Battery Saver** | `1280×720 @ 60` | HEVC | `5 Mbps` | `0.19 GB` | `0.38 GB` | `0.76 GB` |

---

## Default Global Hotkeys (Non-Conflicting with NVIDIA App)

| Action | Default Hotkey | Rebindable in Rust App? |
| :--- | :--- | :--- |
| **Save Instant Replay** | `Alt + F10` | Yes |
| **Pause / Resume Buffering** | `Ctrl + Alt + F9` | Yes |
| **Start / Stop Manual Recording** | `Ctrl + Alt + F8` | Yes |
| **Toggle Microphone Mute** | `Ctrl + Alt + M` | Yes |
| **Open Settings App** | `Ctrl + Alt + Z` | Yes |

---

## Quick Start

1. Place **`ZephyrCap.exe`** and **`ZephyrCapSettings.exe`** in the same folder.
2. Run **`ZephyrCap.exe`** (green dot appears in the Windows system tray — 240 FPS replay buffering starts immediately).
3. Double-click the tray icon or press **`Ctrl + Alt + Z`** (or launch **`ZephyrCapSettings.exe`** directly) to configure resolution, FPS, codec, replay length (15 s – 20 min), hotkeys, audio gains, and Zephyrus G16 tuning with instant live reload.
4. Press **`Alt + F10`** anytime to save the rolling replay buffer to `%USERPROFILE%\Videos\ZephyrCap\`.

---

## Building From Source

Requires **Visual Studio 2022** (or Build Tools + Windows 11 SDK), **CMake 3.21+**, and **Rust (`x86_64-pc-windows-msvc`)**:

```powershell
# 1. Build C++20 Recorder Daemon + run unit tests
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure

# 2. Build Rust Settings & Telemetry GUI + run unit tests
cd settings-app
cargo test
cargo build --release
```

Full hardware architecture deep-dive: [`docs/GU605CR_RECORDING_ARCHITECTURE.md`](docs/GU605CR_RECORDING_ARCHITECTURE.md).
