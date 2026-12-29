// PocketCam shared core: toolkit-agnostic backend for the GTK and Qt frontends.
// No GTK/Qt types appear in this interface. Frontends call command methods on the UI
// thread and receive notifications through CoreListener, dispatched back to their loop.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pocketcam {

struct CameraInfo {
    std::string key, id, facing;
    double focal = 0;
};

struct CamStatus {
    bool cameraReady = false, torchAvailable = false, torch = false;
    double maxZoom = 1, zoom = 0, zoomRatio = 1, fps = 0;
    int fpsLimit = 20, rotation = 0, faces = 0;
    bool faceAuto = true, faceAutoAvailable = false;
    bool autoFocusAvailable = false;
    std::string afState = "off";
    double exposureEv = 0, exposureMinEv = 0, exposureMaxEv = 0;
    std::string lighting = "auto";
    std::vector<std::string> lightingModes;
    long clients = 0, frameSeq = 0;
    int width = 0, height = 0;
    std::string quality = "medium";
    std::string facing, cameraKey;
    std::string error;
    std::vector<CameraInfo> cameras;
};

struct DiscoveredCamera {
    std::string url, transport, name;
};

struct Frame {
    int width = 0;
    int height = 0;
    // tightly packed RGBA8, alpha = 255; viewer-side blur already applied by the core.
    std::vector<uint8_t> rgba;
    uint64_t seq = 0;
};

enum class ConnState { Disconnected, Connecting, Streaming, Degraded, Error };

struct CoreState {
    ConnState state = ConnState::Disconnected;
    bool active = false;
    bool camera_ready = false;
    bool discovering = false;
    std::string base_url, token, transport_hint;
    std::string error_message, degraded_reason, page_status;
    CamStatus status;
    double latency_ms = -1;
    long dropped_frames = 0;
    double bitrate_bps = 0;
    long long worker_frames = 0;
    bool vcam_active = false;
    bool vcam_device_ready = false;
    std::string vcam_device = "/dev/video10";
    std::string vcam_subtitle = "v4l2loopback inactive";
    std::string snapshot_dir;
    bool blur_enabled = false;
    int blur_strength = 50; // 0..100 viewer-side blur amount
    bool mirror = false;    // viewer-side horizontal mirror
    bool saving_snapshot = false;
    std::string preferred_ui = "gtk";
    bool has_frame = false;
    long frame_seq_delta = 0;
};

class CoreListener {
public:
    virtual ~CoreListener() = default;
    // State/status/telemetry changed; call core.state() for the new snapshot.
    virtual void on_core_state() = 0;
    // A decoded frame (RGBA, blur applied if enabled). Delivered on the UI loop.
    virtual void on_core_frame(const std::shared_ptr<const Frame>& frame) = 0;
    // Transient notification. action name is toolkit-neutral: "open_folder" with dir arg.
    virtual void on_core_toast(const std::string& title, const std::string& button_label,
                               const std::string& action, const std::string& arg) = 0;
    // Auto-fill URL/token entries (discovery or cached token).
    virtual void on_core_entries(const std::string& url, const std::string& token,
                                 bool set_url, bool set_token) = 0;
    // Show virtual-camera setup instructions dialog.
    virtual void on_core_vcam_details() = 0;
};

class Core {
public:
    Core();
    ~Core();

    void set_listener(CoreListener* listener);
    void set_dispatcher(std::function<void(std::function<void()>)> post_to_ui);

    // Startup / lifecycle
    void start(const std::string& initial_url, const std::string& initial_token,
               bool auto_connect, bool usb);
    void shutdown();

    // Connection / discovery commands
    void connect(const std::string& url_text, const std::string& token_text);
    void disconnect();
    void reconnect();
    void detect(bool manual);

    // Device / stream commands
    void send_control(const std::string& action, const std::string& value = "");
    void set_quality_index(int index);
    void set_fps_value(int fps);
    void set_torch(bool on);
    void set_face_auto(bool on);
    void trigger_focus();
    void set_lighting_index(int index);
    void set_rotation(int degrees);
    void set_camera(const std::string& key);
    void switch_camera();
    void set_brightness_normalized(double normalized); // -1..1 over camera EV range
    void set_zoom_normalized(double normalized);       // 0..1 over maxZoom
    void set_blur(bool on);
    void set_blur_strength(int percent);
    void set_mirror(bool on);
    void set_snapshot_dir(const std::string& dir);
    void save_snapshot();
    void set_virtual_camera(bool on);

    // Getters (UI thread; valid until the next notification)
    const CoreState& state() const { return state_; }
    std::string diag_url() const;
    std::string endpoint() const;
    std::string transport_name() const;
    bool vcam_device_exists() const;

    // Shared config helpers (core.ini under ~/.config/pocketcam)
    static std::string preferred_ui();
    static void set_preferred_ui(const std::string& ui);
    static std::string config_directory();
    std::string stripped_home(const std::string& path) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    CoreState state_;
};

} // namespace pocketcam
