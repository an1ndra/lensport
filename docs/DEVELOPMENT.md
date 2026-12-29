# Lensport

Use an Android phone as a wireless **or wired** camera for a Linux desktop.

- **Android app** (`app/`): Kotlin + Jetpack Compose + Camera2. Streams JPEG frames as MJPEG over HTTP and runs in a foreground service, so it keeps working with the screen off.
- **Linux app — dual native frontend on one shared C++ core (`native/`)**:
  - **`libpocketcam-core.so`** (`native/core/`): toolkit-agnostic backend — HTTP/MJPEG stream client, decoded RGBA frames, viewer-side blur, telemetry (viewers/fps/resolution/bitrate/dropped/latency), detection, lens/torch/focus/face/lighting/brightness/rotation/zoom, virtual camera, snapshots, discovery and persisted settings. Frontends talk to it only via `Core` commands + `CoreListener`.
  - **GTK 4 + Libadwaita** (`native/pocketcam-gtk`): `./pocketcam --ui=gtk`.
  - **KDE Plasma / Qt 6 Widgets + Breeze** (`native/pocketcam-kde`): `./pocketcam --ui=qt` (alias `./pocketcam-kde`) — `QMainWindow`, `QToolBar`, right `QDockWidget` inspector with Stream/Camera/Image/Output tabs, palette roles (no hardcoded colours beyond the required `#0a0a0a` viewport surround and translucent OSD), Breeze icons, Wayland fractional scaling.
  - **Low-RAM legacy X11/Xft** (`native/pocketcam-native`): `./pocketcam --ui=x11` (alias `./pocketcam-x11`), ~20.8 MB RSS. Carries all controls including Mirror video and Blur strength (25/50/75/100%).
  - Switch UI with `--ui=gtk|qt|x11`; persisted **Preferred UI** toggle lives in Output → Application in both GTK and Qt UIs (`~/.config/pocketcam/core.ini`, key `preferred_ui`: `gtk`, `qt`, or `x11`) and is used by `./pocketcam` when no `--ui` is given (KDE sessions default to Qt, others to GTK). Both UIs also have a **Switch frontend → Restart** button. Three `.desktop` entries installed: **Lensport (KDE / Qt)**, **Lensport (GNOME / GTK)** and **Lensport (Low RAM / X11)** (`native/desktop/install-desktop.sh`).
- **GTK frontend details** (`native/pocketcam-gtk`, launched by `./pocketcam --ui=gtk`). `AdwApplicationWindow` + `AdwToolbarView`, connection popover, banners, viewport OSD/chips, auto-hiding control strip, inspector sidebar with Stream / Camera / Image / Output pages, toasts, `GtkShortcutsWindow`, Hugeicons Free (MIT) symbolic icons, automatic reconnection and virtual-camera control. Uses the requested dark camera-tool palette via `AdwStyleManager` (`FORCE_DARK`) and a single scoped palette stylesheet: window/header `#1a1a1a`, viewport surround `#0a0a0a`, sidebar `#171717`, cards/rows `#232323` (hover `#2b2b2b`), popovers `#242424`, borders `rgba(255,255,255,0.08)`, text `#f2f2f2` / dim `rgba(255,255,255,0.58)`, accent `#3584e4`.
- **Optional legacy Linux client** (`linux/`): Python + PySide6 (same features, much heavier); run with `./pocketcam-python`.
- **Headless CLI** (C++): `--status`, `--snapshot`, `--control`, `--discover`, `--usb`, `--virtual-camera`.

Works over **Wi-Fi**, **wired Ethernet** (phone on a USB-C Ethernet adapter, desktop on the same LAN), **USB tethering**, or a plain **USB cable** using `adb forward` — no Wi-Fi required for the USB path.

---

## 1. Quick start

### Android phone

A debug APK is already built at:

```
app/build/outputs/apk/debug/app-debug.apk
```

Install and open it:

```bash
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n com.pocketcam.app/.MainActivity
```

On the phone:

1. Tap **Start camera** and allow camera access (and notifications on Android 13+).
2. The app shows a **Phone address** (`http://192.168.x.x:8080`) and a six-character **Pairing code**.
3. Leave the app; streaming continues in the background until you tap **Stop camera** (in the app or the ongoing notification).

To rebuild the APK:

```bash
./gradlew :app:assembleDebug        # needs Android SDK + JDK 17+
```

### Linux desktop

The default `./pocketcam` is the **native C++ GTK 4 + Libadwaita client** (`native/pocketcam-gtk`). It is already built; to rebuild both it and the C++ headless/legacy backend:

```bash
make -C native
```

Tested against **GTK 4.14.5 + libadwaita 1.5.0** on this system. The code also supports libadwaita 1.6's `adw_header_bar_set_centered` when compiled against 1.6 headers; libadwaita headers are vendored at `native/third_party/libadwaita` so no `libadwaita-1-dev` package is required for the build (runtime `libadwaita-1.so.0` must be installed).

Run it with no arguments. It opens the GUI and auto-detects the phone on **USB first, then Wi-Fi / wired LAN**:

```bash
./pocketcam
```

The pairing code is cached at `~/.config/pocketcam/token` (mode `600`) after the first successful live session, so the next run reconnects without typing. You can also set the address/code explicitly:

```bash
./pocketcam --url 192.168.1.42:8080 --token ABC123 --connect
POCKETCAM_TOKEN=ABC123 ./pocketcam --usb --connect
```

Build dependencies on Debian/Ubuntu: `g++ make pkg-config libgtk-4-dev libcairo2-dev libadwaita-1-0 qt6-base-dev qt6-wayland kde-style-breeze libglib2.0-dev libjpeg-dev` (and `libx11-dev libxft-dev` only for the legacy X11/headless backend). `make -C native` builds `libpocketcam-core.so`, `pocketcam-gtk`, `pocketcam-kde` and `pocketcam-native`.

Frontend selection / packaging:
```bash
./pocketcam --ui=gtk          # GNOME / GTK 4 + Libadwaita
./pocketcam --ui=qt           # KDE Plasma / Qt 6 + Breeze (or ./pocketcam-kde)
./pocketcam --ui=x11          # low-RAM legacy X11/Xft frontend (~21 MB RSS; or ./pocketcam-x11)
./pocketcam                   # uses Preferred UI from ~/.config/pocketcam/core.ini
sh native/desktop/install-desktop.sh   # installs both .desktop entries (already run)
```
The Qt frontend forces `QT_QPA_PLATFORM=wayland` when `WAYLAND_DISPLAY` is set and `QT_QPA_PLATFORMTHEME=kde` unless overridden.

**Wayland, fractional scaling & font sharpness (GTK 4.14+):** `./pocketcam` now forces the **native Wayland** backend whenever `WAYLAND_DISPLAY` is set (`GDK_BACKEND=wayland` unless you set `GDK_BACKEND` yourself), and the binary does the same when launched directly. This avoids XWayland's integer-scale-then-downscale path under fractional desktop scaling (125%/150%), which is the usual cause of blurry GTK text/icons. It also enables `gtk-hint-font-metrics=1` at runtime and added it to `~/.config/gtk-4.0/settings.ini` so GTK4's grayscale text stays crisp.

Diagnose/override:
```bash
echo $XDG_SESSION_TYPE                     # wayland / x11
POCKETCAM_DEBUG_BACKEND=1 ./pocketcam      # prints e.g. "Lensport display backend: wayland-1"
GDK_BACKEND=x11 ./pocketcam                # compare X11/XWayland (explicit override is respected)
GDK_DEBUG=gl-no-fractional ./pocketcam     # fallback if the GL fractional path misbehaves
```
For compositor-level XWayland fixes on Hyprland/Sway enable `xwayland:force_zero_scaling` (and `GDK_SCALE=2` for X11-only apps). KDE/KWin and GNOME already send fractional scale to native Wayland GTK 4.14 clients.

**Auto-detect:** on startup the client searches **USB** (via `adb`), **Wi-Fi** and **wired LAN** (UDP broadcast to port `47777`), in that order. The phone answers only while streaming; its reply contains app name, port and device name, never the pairing code. **Detect** in the top bar (or `--discover`) re-scans manually. Plain discovery never includes the code.

Headless C++ CLI options (delegated to `native/pocketcam-native` by the launcher):

```bash
./pocketcam --discover                 # list phones on USB / LAN
./pocketcam --status                   # JSON status (auto-detects target; uses cached code)
./pocketcam --snapshot shot.jpg
./pocketcam --control fps=15 --control rotate=90 --control torch=on
./pocketcam --usb --connect            # force the USB (adb forward) path
./pocketcam --virtual-camera /dev/video10   # real camera device for Meet/Zoom/OBS
```

Python/PySide6 remains only as an optional legacy client (`./pocketcam-python`, after `.venv/bin/pip install -r linux/requirements.txt`); it is not the default and uses far more RAM.

---

## 2. Connection methods

The phone's HTTP server listens on **all interfaces** (`0.0.0.0`), so whichever network path reaches the phone works.

| Path | Setup | Address on Linux |
|---|---|---|
| **Wi-Fi / LAN** | Phone and desktop on the same Wi-Fi or wired LAN | `http://<phone-ip>:8080` from the phone app |
| **Wired Ethernet** | Phone connected through a USB-C Ethernet adapter / dock; desktop on the same LAN | Same: use the phone address shown in the app |
| **USB cable (recommended wired path)** | Enable **Developer options → USB debugging**, connect cable, unlock phone and accept the RSA prompt | Automatic on app start (or click **Detect** / `./pocketcam --usb`); runs `adb forward` and uses `http://127.0.0.1:<port>` |
| **USB tethering** | Enable USB tethering on the phone (no USB debugging needed) | Use the phone's tethering IP, often `192.168.42.129:8080` (find it with `ip addr` on Linux / the phone's hotspot settings) |

Notes:

- `adb` must be in `PATH` for USB auto-detection / `--usb`.
- If exactly one USB-attached phone is connected, auto-detection / `--usb` selects it automatically, even when emulators are also listed. If several physical phones are attached, set `ANDROID_SERIAL=<serial>` (see `adb devices -l`).
- USB auto-detection works like this: `adb forward tcp:<free-local-port> tcp:8080`, then the Linux app talks to `127.0.0.1:<port>`. If a pairing code is cached or typed, it connects immediately.
- If port `8080` is busy on the phone, the phone uses the next free port (`8081`…`8100`) and shows the real address. `adb forward` targets `8080`, so on a fallback port use the displayed LAN address or USB tethering instead of the USB path.

Headless USB check:

```bash
export POCKETCAM_TOKEN=ABC123
ANDROID_SERIAL=emulator-5558 ./pocketcam --usb --status
```

---

## 3. Using it in OBS and Google Meet

Lensport serves a standard HTTP MJPEG stream; it does not install a camera driver by itself.

- **Direct external camera device**: Lensport can expose the stream as a real V4L2 camera (`Lensport`) so Google Meet, Zoom, OBS (Video Capture Device) and browsers list it like a USB webcam.
- **OBS**: consume the stream directly as a **Media Source** or **Browser Source**.
- **Google Meet**: if you use OBS instead, start OBS Virtual Camera and pick that in Meet.

### A. Direct external camera (no OBS)

The Linux client feeds the MJPEG stream into a `v4l2loopback` device with `ffmpeg`.

1. Load the module once per boot (needs your admin password; `v4l2loopback` 0.15.3 is already installed on this machine):
   ```bash
   sudo modprobe v4l2loopback exclusive_caps=1 card_label="Lensport" video_nr=10
   ls -l /dev/video10
   # if your user cannot open it:
   sudo chmod a+rw /dev/video10
   ```
2. Start the virtual camera with the **Virtual camera** toggle in the native GUI sidebar (it turns **On** and shows `/dev/video10`), or headlessly:
   ```bash
   cd ~/Develop/pocketcam
   ./pocketcam --virtual-camera /dev/video10
   ```
   Click the toggle again (or press `Ctrl+C` for the CLI) to stop. If `/dev/video10` does not exist yet, the toggle shows a notice with the exact `modprobe` / `chmod` commands instead of failing silently.
3. In Meet/Zoom choose camera **Lensport**; in OBS add **Video Capture Device → Lensport**.

For 4K, switch the phone to the 4K quality first, wait for it to become ready, then start the virtual camera:
```bash
./pocketcam --usb --token YOUR_CODE --control quality=ultra
./pocketcam --usb --token YOUR_CODE --virtual-camera /dev/video10
```
Changing lens/quality while the virtual camera is running restarts the phone stream; restart the virtual camera if a player does not pick up the new frame size.

Writing to `/dev/video10` was not testable in this workspace because loading the kernel module requires your password. The preflight check, FFmpeg decoding of the phone stream, and `ffmpeg -f v4l2` command path are in place.

### B. OBS as a source

**Media Source (direct stream)**

1. Sources → `+` → **Media Source**.
2. Uncheck **Local File**.
3. **Input**:
   ```
   http://PHONE_IP:8080/video?token=YOUR_CODE
   ```
   Leave **Input Format** empty (put `mpjpeg` if your OBS does not auto-detect it).
4. The `token` query parameter is used because OBS Media Source cannot send the `X-PocketCam-Token` header.

This format was verified with FFmpeg 6.1 (the engine behind OBS Media Source): `ffprobe` reports `codec_name=mjpeg`, and decoding the multipart stream succeeds.

**Browser Source (HTML wrapper)**

```
http://PHONE_IP:8080/view?token=YOUR_CODE
```

`/view` is a minimal black page with an `<img>` that plays `/video` full-size (`object-fit: contain`), so it fills a Browser Source at any resolution. This works in any browser too.

For 720p vs 1080p vs 4K: 720p is lightest; 1080p is a good default for calls; 4K is much heavier on Wi-Fi and the phone's JPEG encoder.

### C. Google Meet with OBS Virtual Camera

1. Add Lensport as an OBS source (above).
2. In OBS, click **Start Virtual Camera** (Controls dock).
   - On this machine OBS 30.0.2 and the `v4l2loopback` 0.15.3 module for kernel `7.0.0-56` are installed. The first time, OBS runs `pkexec modprobe v4l2loopback exclusive_caps=1 card_label='OBS Virtual Camera'`, so a desktop admin/polkit password prompt appears. Approve it.
   - If that fails, load it manually once, then restart OBS:
     ```bash
     sudo modprobe v4l2loopback exclusive_caps=1 card_label='OBS Virtual Camera'
     ls -l /dev/video*        # a new loopback device should appear, e.g. /dev/video2
     ```
3. Open Google Meet in Chrome/Helium → **Settings → Video** → choose **OBS Virtual Camera**.
4. If the camera does not appear, check the loopback device is readable by your user (add yourself to the `video` group and log back in if needed) and press **Start Virtual Camera** after OBS has started.

### Google Meet without OBS (`ffmpeg` + `v4l2loopback`)

If you do not need OBS, the stream can drive a virtual camera directly:

```bash
# One-time until reboot (needs admin):
sudo modprobe v4l2loopback exclusive_caps=1 card_label="Lensport" video_nr=10

# While streaming:
ffmpeg -hide_banner -loglevel warning \
  -i "http://PHONE_IP:8080/video?token=YOUR_CODE" \
  -vf "fps=15,format=yuv420p" \
  -f v4l2 /dev/video10
```

Then select **Lensport** in Meet's camera list. FFmpeg decoding of the Lensport stream is verified; writing to a `v4l2loopback` device was not testable here because loading kernel modules requires your admin password.

### D. Frame rate, 4K, 60/120 fps, and second rear cameras

- **30 fps now works at every quality** on the iQOO Neo7: back `low` ≈27 fps, `medium` ≈29–30 fps, `high` ≈29–31 fps, `ultra` (4K) ≈26–30 fps; front ≈30 fps. The earlier 15 fps ceiling was the camera's default AE range (`[15,15]`); the app now requests its fastest normal range (`[30,30]`).
- **4K** is the `ultra` quality (`4K` button, `quality=ultra`, aliases `4k`/`2160p`). On the back camera it captures `3840×2160`; a test snapshot was a valid `2160×3840` portrait JPEG.
- **60/120 fps is not available to third-party apps on this phone.**
  - Camera2 high-speed capture requires the camera to advertise `REQUEST_AVAILABLE_CAPABILITIES_CONSTRAINED_HIGH_SPEED_VIDEO` and then use `CameraDevice.createConstrainedHighSpeedCaptureSession()` / `CameraConstrainedHighSpeedCaptureSession.createHighSpeedRequestList()`.
  - The phone's HAL metadata lists 120 fps high-speed sizes for 720p/1080p, but public camera `0` does **not** have the constrained-high-speed capability. A forced normal `[60,60]` AE request is silently clamped to 30 fps, and a constrained high-speed session is rejected with “Try to create a constrained high speed configuration on a device that doesn't support it.” Only a hidden system-only camera has that capability.
  - A Camera1 probe (`Camera.getNumberOfCameras()`) reports **2 cameras** (back `0`, front `1`) with preview fps ranges topping out at 30. Camera1 does list `CamcorderProfile` high-speed recording profiles (`HS1080=120`), but those are for `MediaRecorder` file recording, not a preview/webcam frame stream, so they do not provide live 60/120 fps frames to this app.
- **Second rear camera is physically present but OEM-blocked for third-party apps.** Camera2 lists only IDs `0` (back main, 4.84 mm) and `1` (front, 3.74 mm). The second rear camera is HAL camera `2` (2.02 mm): `getCameraCharacteristics("2")` throws `CAMERA_ERROR: ... system only device`, and Camera1 also exposes only two cameras. The app does expose every public back/front camera it is given, as `back`, `back_2`, … and `front`, `front_2`, …; Linux lens buttons are generated from that list. On this phone only **Back** and **Front** can be shown.

---

## 4. What you can control from Linux

| Control | Linux UI | HTTP control action | CLI example |
|---|---|---|---|
| Switch lens | **Back / Back 2 / Front …** (from `/status` cameras) | `camera=back\|front\|back_2\|switch` | `--control camera=front` |
| Torch | **Torch** toggle | `torch=on\|off\|toggle` | `--control torch=on` |
| Quality | **480p / 720p / 1080p / 4K** | `quality=low\|medium\|high\|ultra` | `--control quality=ultra` |
| Frame-rate limit | **15 / 20 / 30 fps** | `fps=15\|20\|30` | `--control fps=15` |
| Rotation | Native: **0° / 90° / 180° / 270°** buttons · Phone: **rotate icon on the preview** (cycles 90°) | `rotate=0\|90\|180\|270` | `--control rotate=90` |
| Face auto | **Face auto** switch + face count/focus status; face-priority AF (back lens) and AE on the largest face | `face=on\|off\|toggle` | `--control face=on` |
| Autofocus | **Autofocus** status + **Focus** button (manual AF scan; back lens only) | `focus=trigger` (or `focus=auto`) | `--control focus=trigger` |
| Lighting | **Lighting** button cycles Auto / Daylight / Cloudy / Tungsten / Fluorescent / Warm white / Twilight / Shade | `lighting=auto\|daylight\|cloudy\|incandescent\|fluorescent\|warm_fluorescent\|twilight\|shade` | `--control lighting=daylight` |
| Brightness | **Brightness** slider `-1.0 … +1.0` (shows actual EV; camera supports **-2 … +2 EV**) | `brightness=0.6` | `--control brightness=0.6` |
| Virtual camera device | `--virtual-camera [DEVICE]` | — | `--virtual-camera /dev/video10` |
| Zoom | Phone: **two-finger pinch on the preview**, level shown on the preview · Native: slider (digital zoom, `0.0`–`1.0` normalized) | `zoom=<0..1>` | `--control zoom=0.5` |
| Background blur | Native sidebar **Background blur** toggle (viewer-side portrait bokeh) | — (local to C++ viewer) | — |
| Keep screen on | Phone **Look** tab → **Keep screen on** switch (persisted; prevents display timeout while streaming) | `screen=on\|off\|toggle` | `--control screen=on` |
| Save snapshot | **Save snapshot** / `Ctrl+S` | `GET /snapshot` | `--snapshot shot.jpg` |
| Retry a failed camera open | phone UI | `retry` | `--control retry` |

- Zoom is applied with `SCALER_CROP_REGION` up to the camera's `maxDigitalZoom`. The phone preview supports **two-finger pinch** and shows the magnification chip (`1.0×`, `1.4×`, …) on the preview itself; the native sidebar keeps its slider. Status reports `zoomRatio`.
- **Phone UI — control deck (fewer visible controls):** lens selection stays on top, then a three-tab segmented row **Camera / Look / Stream**:
  - **Camera:** Torch, Face auto (+ live face/focus status), Autofocus (**Focus now**).
  - **Look:** Lighting (single cycling button over all 8 presets), Brightness slider (live EV).
  - **Stream:** Quality, Frame rate. Rotation moved to a **rotate icon on the preview**; Zoom moved to **pinch on the preview** with the level chip shown there.
  Design mockup generated with PhotoCraft CLI: `design/pocketcam-ui-concept.png`.
- **Keep screen on:** persisted `keepScreenOn` preference; while the camera is running the Activity applies `WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON` so the phone display will not time out (`/status` reports `keepScreenOn`; control `screen=on|off|toggle`). The phone **Look** tab has the switch; verified on the phone: `dumpsys window` showed `fl=KEEP_SCREEN_ON` on the Lensport window and a `SCREEN_BRIGHT_WAKE_LOCK` was held while streaming.
- **Lens switch without screen reload:** the preview keeps the last frame (dimmed) while the new lens opens instead of clearing to a spinner, and the controls card stays mounted; stats/rows update in place when `onOpened` arrives. Verified by tapping **Front**: mid-switch frame showed the previous preview + controls intact, then the front camera live preview, with no layout jump or cleared screen.
- **Native background blur (C++ viewer):** the sidebar **Background blur** row toggles a fast viewer-side portrait bokeh — the decoded frame is packed once while pixels outside a feathered center oval blend toward a 14×-downsampled blur buffer. It runs on the desktop CPU and does not change the phone stream, OBS Media Source or virtual-camera output. Verified via XTEST click: corner high-frequency variance dropped (std-dev 0.0225 → 0.0139) with the toggle on.
- Torch is only available where the lens has a flash (`torchAvailable`). Switching lenses resets torch and zoom.
- Quality picks the closest JPEG size the phone actually supports (e.g. 4:3-only sensors use 1280×960 for "720p"); status `width`/`height` report the Camera2 capture-buffer size. A portrait-held phone may encode the JPEG rotated (e.g. a `1280×720` buffer arrives as a `720×1280` image); players and OBS use the encoded image dimensions.
- **Phone-side clarity:** sharper video is produced on the phone before JPEG encoding, not sharpened in the desktop viewer. The capture request uses `EDGE_MODE_HIGH_QUALITY`, `NOISE_REDUCTION_MODE_MINIMAL`, high-quality color-aberration correction, lens shading correction and hot-pixel correction where the HAL supports them (`FAST` fallbacks), JPEG quality is **92**, and **1080p** is the default quality. OBS, the virtual camera, snapshots and both GUIs therefore receive the same clearer frames.
- **Face auto / face-priority autofocus (phone Camera2):** when the camera supports `STATISTICS_FACE_DETECT_MODE_SIMPLE/FULL`, the largest detected face drives the AF and AE metering regions. On a lens with hardware autofocus (the iQOO **back** camera: `AUTO`, `CONTINUOUS_PICTURE`, `CONTINUOUS_VIDEO`, `MACRO`), Lensport switches AF to `CONTINUOUS_PICTURE`, sets the AF/AE regions to the face, and fires an explicit `CONTROL_AF_TRIGGER_START` scan whenever a face appears or moves noticeably, so focus actually re-runs on the face like Windows Camera's face auto-focus. When the face leaves, metering returns to the full frame and a normal scan is triggered. `/status` exposes `faceAuto`, `faceAutoAvailable`, `faces`, `autoFocusAvailable`, `afState` (`off`, `idle`, `focusing`, `focused`, `not_focused`); the phone UI and native C++ sidebar show the face count + focus state (`2 faces · focused`, `Focusing`, …). `face=on|off|toggle` controls it.
- **Autofocus / fixed-focus front lens:** the iQOO **front** camera reports only `CONTROL_AF_MODE_OFF` (fixed focus — no autofocus hardware), so face auto there still tracks a face for **exposure metering** and reports `autoFocusAvailable: false`; no app can move that lens. On the back camera, the **Focus** button in the native sidebar (and **Focus now** in the phone app), `focus=trigger` or `focus=auto` forces an immediate AF scan and the row/label shows `Focusing` → `Focused` or `Not focused`.
- **Lighting (white balance):** Camera2 `CONTROL_AWB_MODE` presets exposed as **Auto, Daylight, Cloudy, Tungsten, Fluorescent, Warm white, Twilight, Shade** where the HAL supports them (`lightingModes` in `/status`). The native sidebar **Lighting** button cycles the available presets; the phone UI shows them as a button row. API: `lighting=<mode>`.
- **Brightness (exposure compensation):** maps `-1..+1` onto the camera's real `CONTROL_AE_EXPOSURE_COMPENSATION` range (the iQOO supports **-2 … +2 EV**, reported as `exposureMinEv` / `exposureMaxEv`). Normalized value = `brightness`, actual value = `exposureEv` in `/status`. Native sidebar has a **Brightness** slider with live EV readout; phone UI has the same slider. API: `brightness=<value>`.
- **Not an AI upscaler:** real-time generative super-resolution at 1080p/20 fps is not feasible on this phone without unacceptable latency/heat; no fake "AI" filter is applied. Clarity is the hardware/ISP + JPEG pipeline above, and face detection is the camera's built-in detector.
- **Save snapshot** fetches a full-resolution JPEG from the phone, separate from the video preview.
- The Linux app reconnects the video stream automatically if the phone restarts; the UI shows **Reconnecting…** then **Live**. User-initiated **Disconnect** stops both the stream and polling.
- **Frame-rate limit** controls how many frames are encoded/sent by the phone: `15` (cool), `20` (balanced default) or `30` (smooth). The phone may emit 30 fps internally, so the app paces frames to the chosen limit (measured: 15→~16, 20→~21, 30→~31).
- **Rotation** adds a clockwise offset on the phone before JPEG encoding, so the Linux GUI, native C++ client, OBS, virtual camera and snapshots all receive the rotated image. `0`/`180` keep the current orientation; `90`/`270` swap portrait and landscape (verified: snapshot dimensions swapped between `720×1280` and `1280×720`).

### Cooling / heat on the phone

If the phone gets hot or laggy while being used as a camera:

- **Use 720p and 15 fps for calls/Meet/OBS.** 4K at 20–30 fps is very heavy (JPEG encoding + Wi-Fi/USB transfer + preview) and will heat the phone; save 4K for short shots.
- **Screen off / app in background:** the on-phone preview now decodes only while the Activity is visible, at ~9 updates/s with reduced sample size. With the screen off the stream continues through the foreground service but preview decoding stops.
- **Stop streaming when not in use:** tap **Stop camera** in the app/notification. The camera keeps encoding even with no Linux viewer connected.
- **Avoid charging while streaming** and remove thick cases if the phone is already warm; Android will thermally throttle and drop frames when hot, which looks like lag.
- **Latency:** the video socket runs with `TCP_NODELAY` and a 128 KB send + receive buffer, and the phone always sends the newest frame once the previous write returns, so stale frames do not pile up in kernel queues. The native C++ viewer decodes 1080p at half-scale (960×540) and bilinear-scales to the pane, which is much faster than decoding every 1080p frame. For the lowest delay use 720p at 20–30 fps, keep only one viewer connected, and prefer USB or 5 GHz Wi-Fi; two simultaneous clients (e.g. viewer + OBS Media Source) double the phone's upload.
- 15 fps + 720p is the coolest usable live combination; 480p is cooler still if you only need a small preview.

Headless examples:

```bash
export POCKETCAM_TOKEN=ABC123
./pocketcam --url 192.168.1.42:8080 --status
./pocketcam --url 192.168.1.42:8080 --snapshot ~/Pictures/phone-snap.jpg
./pocketcam --url 192.168.1.42:8080 --control torch=on --control zoom=0.5 --control quality=high
./pocketcam --usb --control camera=front
```

Errors (wrong code, unreachable phone, unknown action, unavailable torch/zoom) are printed to stderr and exit with code 1.

---

## 5. How it works

```
Android phone                                   Linux desktop
┌──────────────────────────────┐               ┌───────────────────────────────┐
│ Lensport app (Compose UI)   │               │ ./pocketcam (C++/X11 UI)      │
│  └─ CameraRuntime (singleton)│               │  ├─ StreamWorker (thread)     │
│      ├─ Camera2 JPEG frames  │  HTTP :8080   │  │   GET /video  ────────────┼─► MJPEG frames
│      └─ CameraHttpServer     │◄──────────────┤  ├─ status poll every 1 s    │
│          ├─ /video  (MJPEG)  │               │  └─ controls → POST /control │
│          ├─ /snapshot        │               │                               │
│          ├─ /status          │               │  USB: adb forward             │
│          └─ /control         │               │  LAN: UDP discovery on 47777  │
│ Foreground Service (camera)  │               └───────────────────────────────┘
└──────────────────────────────┘
```

- **Video**: MJPEG (`multipart/x-mixed-replace; boundary=frame`) at up to ~30 fps, with a `Content-Length` for every JPEG part. 1080p is the default. `/status` includes `cameraKey`, `cameraId`, and a `cameras` array (key, Camera2 id, facing, focal length).
- **Auth**: every endpoint except `/` needs the pairing code, sent as `X-PocketCam-Token: <CODE>` or `?token=<CODE>`. `/` returns only a short plain-text landing line.
- **Android backgrounding**: `CameraService` is a foreground service of type `camera` with a partial wake lock and an ongoing notification (Switch / Stop actions). The phone screen can be off.
- **Default port**: `8080`, with automatic fallback to the next free port up to `8100`.

### HTTP API

| Method | Path | Auth | Result |
|---|---|---|---|
| `GET` | `/` | no | plain-text “Lensport is running.” |
| `GET` | `/status` | yes | JSON snapshot (below) |
| `GET` | `/view` | yes | HTML page embedding `/video` in an `<img>` (OBS Browser Source / browser) |
| `GET` | `/video` | yes | `multipart/x-mixed-replace` MJPEG stream |
| `GET` | `/snapshot` | yes | one JPEG (`503` until the first frame) |
| `POST` (or `GET`) | `/control?action=…&value=…` | yes | JSON `{"ok":true,"message":"…"}` or `409` on rejection |

`/status` example:

```json
{
  "app": "Lensport", "version": "1.0",
  "running": true, "cameraReady": true,
  "facing": "back", "availableFacings": ["back", "front"],
  "torchAvailable": true, "torch": false,
  "zoom": 0.0, "zoomRatio": 1.0, "maxZoom": 10.0,
  "quality": "medium", "width": 1280, "height": 720,
  "fps": 20.0, "fpsLimit": 20, "rotation": 0, "clients": 0, "frameSeq": 58,
  "port": 8080, "host": "192.168.1.42", "url": "http://192.168.1.42:8080",
  "error": null
}
```

Using `curl`:

```bash
curl -H "X-PocketCam-Token: ABC123" http://192.168.1.42:8080/status
curl -H "X-PocketCam-Token: ABC123" -o snap.jpg http://192.168.1.42:8080/snapshot
curl -X POST -H "X-PocketCam-Token: ABC123" "http://192.168.1.42:8080/control?action=torch&value=on"
```

---

## 5. Project layout

```
pocketcam/
├── pocketcam                       # default launcher: native/pocketcam-gtk "$@" (headless CLI → pocketcam-native)
├── pocketcam-python                # optional legacy PySide6 launcher
├── native/                         # C++17 desktop clients + shared core
│   ├── core/pocketcam_core.{hpp,cpp} # shared backend library (libpocketcam-core.so)
│   ├── pocketcam_gtk.cpp           # GTK 4 + Libadwaita frontend
│   ├── pocketcam_kde.cpp           # KDE Plasma / Qt 6 Widgets + Breeze frontend
│   ├── libpocketcam-core.so        # built shared core
│   ├── pocketcam_kde               # built Qt binary
│   ├── pocketcam_native.cpp        # legacy X11/Xft client + C++ headless CLI backend
│   ├── desktop/                    # KDE + GNOME .desktop entries and installer
│   └── third_party/libadwaita/     # vendored libadwaita 1.5 headers (LGPL, build-time only)
├── linux/icons/                    # Hugeicons Free (MIT) symbolic SVGs + LICENSE
├── design/                         # PhotoCraft UI design mockup
├── app/                            # Android app (Kotlin, Compose, Camera2)
│   └── src/main/java/com/pocketcam/app/
│       ├── MainActivity.kt
│       ├── camera/CameraEngine.kt  # Camera2 JPEG repeating capture, torch, zoom, lens
│       ├── server/CameraHttpServer.kt
│       ├── service/CameraRuntime.kt
│       ├── service/CameraService.kt
│       └── ui/PocketCamScreen.kt
├── linux/                          # optional legacy Python client
│   ├── pocketcam.py                # entrypoint: GUI + headless CLI
│   ├── pocketcam_client.py         # stdlib HTTP/MJPEG/adb-forward client
│   ├── pocketcam_ui.py             # PySide6 viewer + controller
│   ├── requirements.txt
│   └── tests/test_client.py        # offline unit tests
├── docs/                           # screenshots / sample outputs from verification
└── gradlew, settings.gradle.kts, ...
```

Build and test commands:

```bash
./gradlew :app:assembleDebug
./gradlew :app:lintDebug                         # 0 errors, warnings only
python3 -m unittest discover -s linux/tests -v   # 8 tests
```

---

## 6. Verified

Tested in this workspace against an Android 11 / API 30 emulator with emulated front/back cameras, an iQOO Neo7 (Android 16 / API 36) over a USB cable, and the native C++/X11 client (plus the optional legacy PySide6 client) with FFmpeg 6.1:

- Fresh install → **Start camera** → runtime camera permission prompt → `Live` preview and HTTP server. Phone UI lens switch and **Stop camera** work; stopping disconnects the camera cleanly.
- `/status`, `/snapshot`, `/video` MJPEG streaming, pairing-code rejection (`401`), unknown-action rejection (`409`).
- Remote control from the Linux GUI, driven by real clicks in an offscreen test: lens switch, torch on/off, quality `low`/`medium`/`high` (actual sizes 640×480, 1280×720, 1920×1080), zoom slider, JPEG snapshot, disconnect/reconnect, wrong pairing code path.
- Linux headless CLI: `--status`, `--snapshot`, repeated `--control`, and `--usb`.
- **USB path**: `adb forward` + `http://127.0.0.1:<port>` verified for CLI and GUI (`--usb` / auto-detect), with no Wi-Fi networking involved on the host.
- **Physical phone (iQOO Neo7, Android 16) over USB**: installed the APK, started the foreground camera service, `/view` served its HTML page, `/snapshot` returned a valid JPEG, and `./pocketcam --usb --status` auto-selected the phone (even with an emulator listed) and reached it at `127.0.0.1:8080`.
- **Frame rate after requesting `[30,30]`** (at the 30 fps limit): measured over repeated `/status` `frameSeq` samples: back 480p ≈27–28 fps, 720p ≈29–31 fps, 1080p ≈29–31 fps, 4K ≈26–30 fps; front 480p/720p/1080p/front-4K ≈30 fps. Phone UI and Linux GUI both worked at 30 fps; 4K frames arrived in the Linux GUI as `2160×3840`.
- **Frame-rate limit + heat controls**: default is now **20 fps**; `/control?action=fps` measured 15→~16 fps, 20→~21 fps, 30→~31 fps on the phone. Android phone UI and Linux GUI both have a 15/20/30 fps selector. The phone preview is lifecycle-aware and only decodes while visible, at ~9 updates/s and reduced sample size (720p→1/2, 1080p→1/4, 4K→1/8). The phone was also tested at 720p + 15 fps for cooler running.
- **C++ GTK 4 + Libadwaita client is the default**: `./pocketcam` execs `native/pocketcam-gtk` (no Python process). Verified on the real phone over the USB forward: auto-detected `127.0.0.1:8089`, cached pairing code, live MJPEG video, header status dot/endpoint, viewport OSD (`LIVE · 29 fps · 2304×1296 · 1 viewer`), Stream/Camera/Image/Output pages, auto-hiding bottom control strip, default-blur toggle, save-snapshot toast with **Open Folder**, `Ctrl+S` snapshot saved to `~/Pictures/Lensport/snapshot_2026-12-26_02-55-40.jpg`, `Ctrl+D`/`Ctrl+C` disconnect/reconnect, `F1` `GtkShortcutsWindow` ("Keyboard Shortcuts" window created), and **Virtual Camera** switch spawning `ffmpeg … /dev/video10` and stopping it again (phone showed 2 viewers while active; bottom strip `Virtual cam: /dev/video10 (active)`). Headless C++ CLI (`--discover`, `--status`, `--snapshot`, `--control`, `--virtual-camera`) is still routed to `native/pocketcam-native`.
- **Auto-detect**: phone answers UDP discovery on `47777` (`POCKETCAM_DISCOVER_V1` → app, port, name `I2214`, never the token); Linux broadcast found `http://192.168.1.10:8080` on Wi-Fi/LAN, and USB detection found the phone through `adb forward` (`http://127.0.0.1:<port>`). Python and native C++ clients with no arguments auto-filled the address, reused cached token `63HWP9` (config file mode 600) and reached `Live` with no typing. `--discover` works in both CLIs.
- **Rotation**: `/control?action=rotate` verified on the phone: offsets 0/90/180/270 reopened the camera; snapshot dimensions were `720×1280` at 0/180 and `1280×720` at 90/270. Linux Python GUI, native C++ GUI (clicked via XTEST) and phone UI all expose rotation controls.
- **Low-latency pass**: server video sockets use `TCP_NODELAY` + 128 KB send buffer, C++ stream sockets use 128 KB `SO_RCVBUF`, the C++ decoder now uses half-scale DCT decode (960×540 → bilinear to 820×461) instead of full 1080p decode per frame, and the phone was left at **1080p + 20 fps + rotation 90°**, one viewer. C++ RSS at this profile was ~18.6 MB.
- **Brightness / lighting**: verified on the real phone: `/status` reports `exposureMinEv: -2`, `exposureMaxEv: 2` and 8 `lightingModes`; every lighting preset returned `ok`; snapshot mean luminance moved **0.292 → 0.526 → 0.699** for brightness `-0.8 / 0 / +0.8`; native C++ sidebar shows the Lighting button and Brightness slider (screenshot checked).
- **Face auto + autofocus**: enabled `STATISTICS_FACE_DETECT_MODE_SIMPLE`; `faceAutoAvailable=true` on both lenses. Back lens has hardware AF (`autoFocusAvailable=true`, detected **2–3 faces** on a real scene with `afState=focused`); face appears/moves logs `AF trigger START sent (faces=N, region=true)`. Front lens is fixed focus (`autoFocusAvailable=false`, `afState=off`; detected `faces=1` and `focus=trigger` returns *"This lens has fixed focus (no autofocus hardware)."*). Native **Focus** button click verified via XTEST + logcat (`AF trigger START sent (faces=0, region=false)`); native sidebar and phone UI show `Autofocus` status.
- **Phone-side clarity**: Camera2 now requests the strongest supported edge enhancement (`EDGE_MODE_HIGH_QUALITY`) and lightest noise reduction (`NOISE_REDUCTION_MODE_MINIMAL`, fallback `FAST`), JPEG quality 92, 1080p default. Verified on the phone: `quality=high` produced a `1920×1080` snapshot (~747 KB in the test scene) with edge/noise modes applied; desktop viewer applies only bilinear scaling (no sharpening). Phone left streaming at 1080p with its 30 fps limit and rotation 90° from the UI.
- **Legacy X11 client** (`native/pocketcam-native`, no longer the default GUI; kept for the C++ headless CLI): built with `g++ -O2` + X11/Xft/libjpeg; verified live video, lens buttons, 4K/quality buttons, frame-rate buttons (phone changed to 15 fps), rotation buttons, zoom slider, snapshot control, and **VmRSS ≈ 14–18 MB with 3 threads**. UI went through an unslop pass: neutral graphite ramp, flat wordmark glyph, quiet state text, one teal signal underline/accent, off-white primary action, no stat-card boxes or footer fluff, and a small red `Live` tally on the frame.
- **UI unslop (phone)**: Compose theme switched from wallpaper dynamic colour to neutral graphite (dark) / warm paper (light), off-white primary actions, neutral selected controls and teal reserved for the live dot; frame-rate and rotation rows added.
- **Control deck + design (PhotoCraft CLI)**: phone controls folded into Camera / Look / Stream tabs; rotation is a preview icon (cycles 0→90→180→270 via the existing `rotate` action, verified 0→90→0 through the API), zoom is two-finger pinch on the preview with a `1.4×`-style overlay chip. Mockup at `design/pocketcam-ui-concept.png` (1600×1100, generated once with `photocraft-cli run`, 135 commands).
- **Viewer-side Background blur + strength + mirror**: shared core applies feathered-oval portrait blur; Image tab has **Background Blur**, **Blur strength** (0–100%, default 50% → 4–24 px downsample block) and **Mirror video** (horizontal flip; also adds `hflip` to the virtual-camera ffmpeg filter). Both settings persist in `~/.config/pocketcam/core.ini` (`blur`, `blur_strength`, `mirror`). Shown in both GTK and Qt Image tabs.
- **Virtual camera toggle location**: Qt/KDE: header **video-display** button or right Inspector → **Output** tab → **Virtual Camera** switch; GTK: header video button or right sidebar → **Output** page → **Virtual Camera** switch; legacy X11: sidebar **Virtual camera** row. Headless CLI: `./pocketcam --virtual-camera /dev/video10`.
- **RAM (measured)**: legacy X11 frontend **~20.8 MB RSS / 3 threads**; Qt/KDE Wayland frontend **~150 MB RSS / 14 threads** (peaks ~230 MB after long sessions); GTK frontend **~255–285 MB RSS**. Shared core library ~224 KB; toolkit/theme/font/frame-buffer overhead accounts for the difference.
- **GTK dark palette & polish**: `AdwStyleManager` set to `FORCE_DARK`; stock Adwaita GTK theme selected so `GtkWindowControls` render as flat symbolic buttons; scoped palette CSS gives window/header `#1a1a1a`, viewport surround `#0a0a0a`, inspector `#171717`, cards/rows `#232323` (hover `#2b2b2b`), popover `#242424`, `rgba(255,255,255,0.08)` borders, `#f2f2f2` text, `rgba(255,255,255,0.58)` dim text, accent `#3584e4`; OSD chip/strip use `rgba(15,15,15,0.78)` with a 1px border. Verified by screenshot pixel sampling: header `(26,26,26)`, viewport surround `(10,10,10)`, card `(35,35,35)`, OSD `(14,14,14)`, bottom strip `(23,23,23)`. Telemetry caption pluralizes (`1 Viewer` / `2 Viewers`), Max Quality row shows `Negotiated: 2304×1296`, and non-zero rotation adds `· Rot 90°` to the OSD chip (verified with rotation 90). Header quick actions reduced to Snapshot, sidebar toggle (flat button) and menu; Torch/lens flip live in Camera page + bottom OSD strip. Icons are Hugeicons Free Stroke Rounded SVGs (MIT, `linux/icons/hugeicons/LICENSE.md`) bundled as `-symbolic` names under `linux/icons/hicolor/scalable/actions` and recoloured by the theme. Connection URL/pairing code live in the popover, not the header; no sidebar Live badge; no "Saving snapshot…" footer. Window default 1280×800, minimum 900×600, geometry/sidebar/page/OSD toggles persisted in `~/.config/pocketcam/desktop.ini`.
- **60/120 fps investigation**: forced normal `[60,60]` stayed at 30 fps; constrained high-speed session (H.264/MediaCodec MPEG-TS path) was rejected by camera 0 because it lacks `CONSTRAINED_HIGH_SPEED_VIDEO`; Camera1 probe showed 2 cameras and max 30 fps preview ranges, with high-speed `CamcorderProfile` values only for file recording. Experimental high-speed code was removed; see section 3D.
- **Second rear camera investigation**: Camera2 `cameraIdList = [0, 1]`; probing IDs `2/3/4` returned `CAMERA_ERROR ... system only device`; Camera1 `getNumberOfCameras() = 2` (open OK for IDs 0 and 1). Therefore only the main back lens and front lens are exposed to third-party apps on this phone; multi-camera keys (`back_2`, etc.) are implemented for phones that do expose them.
- **Linux lens buttons** are generated dynamically from `/status.cameras`; with the phone they show Back and Front, and clicking them switches the active Camera2 key.
- **In-app Virtual camera toggle (C++)**: the native sidebar has a **Virtual camera** row with an On/Off control and status (`No device` / `/dev/video10`). Clicking it while `/dev/video10` is missing shows an in-window notice with the exact `sudo modprobe v4l2loopback exclusive_caps=1 card_label="Lensport" video_nr=10` and `chmod` commands (verified via XTEST click + screenshot). With an existing writable device it forks `ffmpeg -i <phone>/video -vf format=yuv420p -f v4l2` and toggles it off again; `--virtual-camera` reports the same preflight in the CLI. Loading the kernel module still requires the admin password, so the actual `/dev/video10` write was not run here.
- **real phone stream decoded by FFmpeg** through the USB forward: `ffprobe` reported `codec_name=mjpeg` (portrait `720×1280` while the phone was held upright) and decoding 5 frames exited successfully — the same path OBS Media Source uses.
- **ffmpeg compatibility** was also checked against a synthetic stream using the exact multipart framing (`codec_name=mjpeg`, 5 frames decoded, exit 0).
- **Auto-recovery**: phone app force-stopped mid-stream → Linux shows `Reconnecting…`; phone restarted → video returns to `Live` without re-entering credentials.
- **Screen-off streaming**: after `KEYCODE_POWER`, status stays `cameraReady=true` and snapshots keep working.
- **Zoom** actually changes the captured image on the emulator (frame difference checked).
- **Android 16 / API 37 `droidsim`**: app + foreground service launched; that simulator exposes no camera device, so the app correctly reports “No camera was found on this device.”

Not verified: real USB-C Ethernet adapter, real USB tethering, an actual OBS Virtual Camera / Google Meet session, writing to a real `v4l2loopback` device (the module load needs your admin password), or OEM battery-management behaviour. See limitations below.

---

## 7. Limitations and safety

- **LAN-trusted use only.** Video and control traffic use plain HTTP, and the pairing code is sent in a header. Anyone who can sniff your network or guess the six-character code could view/control the camera. Do not expose port `8080` to the internet; use it on a home/office LAN or over USB.
- **No audio**, no video recording in the Linux app (snapshots only), no pan/tilt.
- **30 fps cap on this phone** (measured ~26–31 fps depending on resolution; real `fps` shown in `/status`; default limit now 20 fps) and JPEG compression (`quality=92`, 1080p default). 1080p MJPEG is noticeable bandwidth; 4K MJPEG can saturate Wi-Fi or USB 2.0 links and heats the phone quickly. Use 720p + 15 fps for long calls, 4K only for short use, and prefer USB or 5 GHz Wi-Fi for 4K.
- **Thermal throttling**: sustained camera use at 30 fps/1080p/4K can make the phone warm and laggy. Screen-off still streams; lower the fps limit and quality, stop the camera when idle, and avoid charging while streaming. Thermal state is managed by Android; the app does not force high fps past the user-selected limit.
- **60/120 fps is not available.** Normal Camera2 requests top out at 30 fps; the public camera lacks the constrained-high-speed capability, so creating a high-speed session is rejected. Camera1 also exposes only 30 fps preview ranges (its 120 fps `CamcorderProfile` is for MediaRecorder files, not live frames). A different capture path would be vendor-specific and is not implemented.
- **Second rear lens is OEM-restricted on this phone.** Only cameras returned by Android's public `cameraIdList` are offered; `back_2` etc. appear automatically when such cameras are public on other phones.
- **Camera2 JPEG repeating request** works on the emulator and both tested phone cameras, but JPEG throughput varies by phone; some devices may run at a lower frame rate at 1080p or 4K. If you hit issues, use 720p.
- **USB helper needs `adb` and USB debugging.** If you do not want to enable debugging, use USB tethering or a USB-C Ethernet adapter instead; both are ordinary network paths to the same server.
- **OEM battery savers** may still kill background apps. If streaming stops when the screen is off, exempt Lensport from battery optimization in Android settings.
- The **Retry** control for a camera-open failure is on the phone; from Linux, `./pocketcam ... --control retry` also triggers it. Torch/zoom are disabled while the camera is unavailable.
- The debug-only intent extra `pocketcam.autostart` exists for `adb`/emulator automation (`am start ... --ez pocketcam.autostart true`); it starts the camera only if the camera permission is already granted and the build is debuggable. Normal use is the **Start camera** button.
