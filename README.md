# Lensport

**Turn your Android phone into a wireless or USB webcam for your Linux / Windows computer.**

Lensport streams your phone camera to a desktop viewer and can expose it as a real virtual webcam for Google Meet, Zoom, OBS, and any other application that accepts a camera device. Connect over the same Wi-Fi/LAN, a USB cable with `adb forward`, or USB tethering — no internet connection is used.

<p align="center">
  <img src="assets/icon/pocketcam-1024.png" width="144" alt="Lensport icon">
</p>

## Screenshots

| Android app | Live stream on Linux |
|---|---|
| ![Android idle](docs/android-idle.png) | ![Lensport Linux client](docs/linux-app.png) |
| ![Android streaming](docs/android-active.png) | ![Virtual camera / UI concept](design/pocketcam-ui-concept.png) |

| Phone snapshot | Linux viewer snapshot |
|---|---|
| ![Phone snapshot](docs/snapshot-phone.jpg) | ![Linux CLI snapshot](docs/snapshot-linux-cli.jpg) |

## Features

- **Phone as a webcam** — Android app (Kotlin, Jetpack Compose, Camera2) streams live MJPEG over HTTP.
- **Linux desktop** — native GTK 4 + Libadwaita, Qt 6 + Breeze, or low-RAM X11/Xft frontend sharing one C++ core (`libpocketcam-core.so`).
- **Windows desktop** — native Win32 + GDI+ viewer/controller (`pocketcam-windows.exe`).
- **Works wired or wireless** — same Wi-Fi/LAN, USB cable via `adb forward`, or USB tethering.
- **Camera controls** — lens switch, torch, zoom, focus, exposure/brightness, white balance, rotation, mirror, quality, frame rate.
- **Virtual camera output** — expose the stream as a V4L2 device (`v4l2loopback`) for Meet/Zoom/OBS.
- **Portrait background blur** — viewer-side bokeh without changing the phone stream.
- **Snapshots** — save full-resolution JPEGs from the phone to the desktop.
- **Pairing code security** — every stream/control endpoint requires the six-character code shown in the phone app.
- **Demo/emulator friendly** — test the Android app directly in an emulator with its virtual camera.

## Download

Prebuilt packages are attached automatically to every GitHub Release (published by the **Release** workflow):

| Platform | File |
|---|---|
| Android | `Lensport-<version>-android.apk` |
| Debian / Ubuntu | `lensport_<version>_amd64.deb` |
| Fedora / RHEL | `lensport-<version>-1.x86_64.rpm` |
| Any Linux (AppImage) | `Lensport-<version>-x86_64.AppImage` |
| Windows x64 | `Lensport-<version>-windows-x64.exe` + `pocketcam.ico` |
| VirusTotal report | `virustotal-apk.txt` |

Releases are created from version tags:

```bash
git tag v1.0.0
git push origin v1.0.0
```

Or run **Actions → Release → Run workflow** and enter a version number.

> The APK is signed with the debug key unless repository secrets `ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, and `ANDROID_KEY_PASSWORD` are configured. The workflow automatically decodes and uses them when present.

## Quick start

### 1. Install the Android app

Download the latest APK from the Releases page, or build it:

```bash
./gradlew :app:assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Open **Lensport**, tap **Start camera**, allow camera/notification permissions, and note the **Phone address** and **Pairing code**.

### 2. Install a desktop client

- **Linux:** install the `.deb`, `.rpm`, or run the `.AppImage` (`chmod +x Lensport-*.AppImage`), or build from source below.
- **Windows:** run `Lensport-*-windows-x64.exe` and keep `pocketcam.ico` next to it for the window icon.

Start **Lensport** from your launcher/menu or run `lensport` in a terminal. It auto-detects the phone over USB first, then Wi-Fi/LAN.

### 3. Connect

| Path | Setup |
|---|---|
| **Wi-Fi / LAN** | Phone and computer on the same network. Use the phone address shown in the app. |
| **USB cable** | Enable Developer options → USB debugging, connect the cable, accept the RSA prompt. Lensport runs `adb forward` automatically. |
| **USB tethering** | Enable USB tethering on the phone and use its tethering address (often `192.168.42.129:8080`). |
| **Manual** | `lensport --url 192.168.1.42:8080 --token ABC123 --connect` |

### Virtual camera (Linux)

```bash
sudo modprobe v4l2loopback exclusive_caps=1 card_label="Lensport" video_nr=10
lensport --virtual-camera /dev/video10
```

Then choose **Lensport** as the camera in Meet/Zoom/OBS.

## Build from source

### Android

Requirements: JDK 17+, Android SDK (`compileSdk 37`).

```bash
./gradlew :app:assembleDebug
# release APK (signed with debug key unless LENSPORT_KEYSTORE is set)
./gradlew :app:assembleRelease
```

### Linux

Requirements (Debian/Ubuntu):

```bash
sudo apt-get install -y build-essential pkg-config \
  libgtk-4-dev libcairo2-dev libadwaita-1-0 libglib2.0-dev libjpeg-dev \
  qt6-base-dev qt6-wayland libx11-dev libxft-dev libxrender-dev
make -C native -j$(nproc)
./pocketcam              # default UI (GTK on GNOME, Qt on KDE)
./pocketcam --ui=qt      # KDE/Qt frontend
./pocketcam --ui=gtk     # GNOME/GTK frontend
./pocketcam --ui=x11     # low-RAM X11 frontend
```

### Windows

Cross-compile the native Win32 client with MinGW-w64:

```bash
zig c++ -target x86_64-windows-gnu -O2 -std=c++17 windows/pocketcam_windows.cpp \
  -o Lensport-windows-x64.exe -mwindows -static \
  -lws2_32 -lgdiplus -lgdi32 -luser32 -lole32 -luuid -lshlwapi -lcomctl32 -luxtheme -ldwmapi
```

### Linux packages locally

```bash
packaging/build_linux.sh 1.0.0
# outputs: dist/lensport_1.0.0_amd64.deb
#          dist/lensport-1.0.0-1.x86_64.rpm
#          dist/Lensport-1.0.0-x86_64.AppImage
```

## Release workflow & VirusTotal

`.github/workflows/release.yml` builds all release artifacts on every `v*` tag or manual dispatch:

1. **Android** — builds the release APK, optionally uploads it to VirusTotal, and stores `virustotal-apk.txt` with the SHA-256, report link, engine stats, and any detections.
2. **Linux** — compiles the C++ core/frontends, then packages `.deb`, `.rpm`, and `.AppImage`.
3. **Windows** — cross-compiles the Win32 `.exe`.
4. **Release** — publishes all assets to the GitHub Release.

To enable VirusTotal scanning, add a repository secret named **`VIRUSTOTAL_API_KEY`** (a free VirusTotal API key). You can also scan locally:

```bash
VIRUSTOTAL_API_KEY=... python3 tools/virustotal_scan.py dist/Lensport-1.0.0-android.apk
```

## Project layout

```text
app/                    Android app (Kotlin + Compose + Camera2)
native/                 C++ core + GTK/Qt/X11 Linux frontends
linux/                  Optional legacy Python/PySide6 client
windows/                Native Win32 + GDI+ client
packaging/              Linux .deb/.rpm/.AppImage build script + desktop entry
assets/icon/            App icon master (SVG + 1024px PNG) and design variants
linux/icons/            Hugeicons symbolic icons + hicolor icons
docs/                   Screenshots and detailed development notes
tools/                  Icon generator + VirusTotal scan helper
.github/workflows/      Release CI
```

The full feature/API/development notes are in [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md).

## Troubleshooting

- **Phone not detected:** make sure streaming is running on the phone, both devices are on the same LAN, or enable USB debugging and accept the RSA prompt.
- **Pairing fails:** use the six-character code shown on the phone; the cached code is stored in `~/.config/pocketcam/token`.
- **Virtual camera missing:** load `v4l2loopback` as shown above; some systems need `sudo chmod 666 /dev/video10`.
- **OEM battery savers** may stop background streaming; exempt Lensport from battery optimization.
- **AppImage on minimal systems:** the AppImage bundles the Lensport binaries and icon but uses your system's GTK 4 / Qt 6 / X11 libraries.

## License

**GNU GPL v3.0 with a No-AI-Training Addendum** — a custom source-available license.

- [`LICENSE`](LICENSE) — GNU General Public License v3.0 text
- [`LICENSE-ADDENDUM.md`](LICENSE-ADDENDUM.md) — prohibits using the code, assets, or documentation for AI/ML training

Because the addendum adds a restriction to GPL-3.0, these combined terms are **not** the standard OSI-approved GPL-3.0.
