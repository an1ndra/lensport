// Lensport for Linux — native GTK 4 + Libadwaita desktop client (C++17).
// All colours/typography come from the system Adwaita theme: no CSS overrides and no
// hardcoded hex colours. Icons are Hugeicons Free (MIT), bundled as symbolic SVGs and
// recoloured by the theme.
//
// Build: make -C native     (produces native/pocketcam-gtk; default ./pocketcam runs it)

#include "core/pocketcam_core.hpp"
#include <adwaita.h>
#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <cairo.h>

#include <arpa/inet.h>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ifaddrs.h>
#include <iterator>
#include <limits.h>
#include <memory>
#include <mutex>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <atomic>

namespace {
using namespace pocketcam;

// Small view/formatting helpers (not backend state/logic; those live in libpocketcam-core).
static std::string trim(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}
static std::string url_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { char b[4]; snprintf(b, sizeof(b), "%%%02X", c); out += b; }
    }
    return out;
}
static std::string stripped_home(const std::string& path) {
    const char* home = getenv("HOME");
    if (!home) return path;
    std::string h = home;
    if (path == h) return "~";
    if (path.rfind(h + "/", 0) == 0) return "~" + path.substr(h.size());
    return path;
}
static std::string config_directory() { return Core::config_directory(); }
static std::string lighting_key_label(const std::string& key) {
    if (key == "auto") return "Auto";
    if (key == "daylight") return "Daylight";
    if (key == "cloudy") return "Cloudy";
    if (key == "incandescent") return "Tungsten";
    if (key == "fluorescent") return "Fluorescent";
    if (key == "warm_fluorescent") return "Warm white";
    if (key == "twilight") return "Twilight";
    if (key == "shade") return "Shade";
    return key;
}
static std::string read_cached_token() {
    std::ifstream in(config_directory() + "/token");
    if (!in) return "";
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string token;
    for (unsigned char c : raw) if (c > ' ') token.push_back((char)std::toupper(c));
    if (token.size() != 6) return "";
    for (unsigned char c : token) if (!std::isalnum(c)) return "";
    return token;
}

// ============================================================================================
// Hugeicons (bundled symbolic SVG names)
// ============================================================================================

const char* I_CAMERA = "huge-camera-01-symbolic";
const char* I_BRAND = "huge-camera-video-symbolic";
const char* I_CAMERA_OFF = "huge-camera-off-01-symbolic";
const char* I_TORCH = "huge-flashlight-symbolic";
const char* I_SWITCH = "huge-switch-camera-symbolic";
const char* I_SIDEBAR = "huge-sidebar-right-symbolic";
const char* I_COPY = "huge-copy-01-symbolic";
const char* I_MENU = "huge-menu-02-symbolic";
const char* I_REFRESH = "huge-refresh-symbolic";
const char* I_FIT = "huge-fit-to-screen-symbolic";
const char* I_FILL = "huge-expand-symbolic";
const char* I_GRID = "huge-grid-02-symbolic";
const char* I_OSD = "huge-activity-01-symbolic";
const char* I_ZOOM = "huge-zoom-in-symbolic";
const char* I_FULLSCREEN = "huge-fullscreen-symbolic";
const char* I_ALERT = "huge-alert-01-symbolic";
const char* I_FOLDER = "huge-folder-01-symbolic";
const char* I_SUN = "huge-sun-03-symbolic";
const char* I_BLUR = "huge-blur-symbolic";
const char* I_IMAGE = "huge-image-01-symbolic";
const char* I_VIDEO = "huge-video-01-symbolic";

std::string icon_dir_from_exe() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = 0;
    std::string exe = buf;
    size_t slash = exe.rfind('/');
    if (slash == std::string::npos) return "";
    return exe.substr(0, slash) + "/../linux/icons";
}

// ============================================================================================
// Stream worker + viewer-side blur
// ============================================================================================

struct App;

// ============================================================================================
// App state and GUI
// ============================================================================================

struct App : public CoreListener {
    GtkApplication* gtk_app = nullptr;
    GtkWidget* window = nullptr;
    bool shutting_down = false;
    bool built = false;
    std::string initial_url;
    std::string initial_token;
    bool usb = false;
    std::string startup_error;

    // State machine
    enum State { DISCONNECTED, CONNECTING, STREAMING, DEGRADED, ERROR } state = DISCONNECTED;
    bool active = false;
    std::string base_url;
    std::string token;
    std::string transport_hint;
    CamStatus status;
    int session_gen = 0;
    std::atomic<int> gen_atomic{0};
    std::string error_message;
    std::string degraded_reason;
    long long degraded_since_ms = 0;
    double latency_ms = -1;
    long long dropped_frames = 0;
    long last_seq = -1;
    long last_worker_frames = 0;
    long last_worker_bytes = 0;
    long long last_bitrate_ms = 0;
    double bitrate_bps = 0;
    bool camera_ready = false;
    bool status_inflight = false;
    int poll_failures = 0;
    bool discovering = false;
    bool syncing = false;
    bool entries_syncing = false;
    bool saving_snapshot = false;
    bool reconnect_scheduled = false;
    bool blur_enabled = false;
    bool has_frame = false;
    long long last_frame_ms = 0;
    bool auto_connect = false;
    bool vcam_active = false;
    pid_t vcam_pid = -1;
    guint vcam_monitor_id = 0;
    guint health_id = 0;
    guint poll_id = 0;
    guint hide_controls_id = 0;
    guint brightness_debounce_id = 0;
    guint zoom_debounce_id = 0;
    guint reconnect_id = 0;
    bool vcam_device_ready = false;
    std::string vcam_device = "/dev/video10";
    std::string snapshot_dir;
    std::string lighting_keys_sig;
    std::string cameras_sig;
    double exposure_min = -2.0, exposure_max = 2.0, zoom_max = 1.0;
    int inspector_page = 0;

    // Frame handoff (worker thread -> main loop)
    std::mutex frame_mutex;
    GdkPixbuf* pending_pixbuf = nullptr;
    int pending_gen = -1;
    bool frame_pending = false;
    std::unique_ptr<Core> core;
    std::string vcam_subtitle;
    long worker_frames = 0;
    void on_core_state() override;
    void on_core_frame(const std::shared_ptr<const Frame>& frame) override;
    void on_core_toast(const std::string& title, const std::string& button_label,
                       const std::string& action, const std::string& arg) override;
    void on_core_entries(const std::string& url, const std::string& token, bool set_url, bool set_token) override;
    void on_core_vcam_details() override;

    // ---- widgets
    AdwToastOverlay* toast_overlay = nullptr;
    AdwHeaderBar* header = nullptr;
    GtkWidget* status_dot = nullptr;
    GtkWidget* status_text = nullptr;
    GtkWidget* status_button = nullptr;
    GtkWidget* connection_popover = nullptr;
    GtkWidget* pop_url = nullptr;
    GtkWidget* pop_token = nullptr;
    GtkWidget* page_url = nullptr;
    GtkWidget* page_token = nullptr;
    GtkWidget* pop_connect = nullptr;
    GtkWidget* pop_disconnect = nullptr;
    GtkWidget* pop_detect = nullptr;
    GtkWidget* page_connect = nullptr;
    GtkWidget* page_detect = nullptr;
    GtkWidget* pop_latency = nullptr;
    GtkWidget* pop_transport = nullptr;
    GtkWidget* pop_codec = nullptr;

    GtkWidget* view_stack = nullptr;
    GtkWidget* page_disconnected = nullptr;
    GtkWidget* page_connecting = nullptr;
    GtkWidget* page_error = nullptr;
    GtkWidget* page_video = nullptr;
    GtkWidget* connecting_spinner = nullptr;
    GtkWidget* connecting_label = nullptr;
    GtkWidget* error_label = nullptr;
    GtkWidget* page_status = nullptr;

    GtkWidget* picture = nullptr;
    GtkWidget* grid_area = nullptr;
    GtkWidget* osd_chip = nullptr;
    GtkWidget* osd_dot = nullptr;
    GtkWidget* osd_live = nullptr;
    GtkWidget* osd_fps = nullptr;
    GtkWidget* osd_res = nullptr;
    GtkWidget* osd_viewers = nullptr;
    GtkWidget* osd_rotation = nullptr;
    GtkWidget* controls_revealer = nullptr;
    GtkWidget* strip_torch = nullptr;

    GtkWidget* fit_toggle = nullptr;
    GtkWidget* grid_toggle = nullptr;
    GtkWidget* osd_toggle = nullptr;
    GtkWidget* header_torch = nullptr;
    GtkWidget* header_lens = nullptr;
    GtkWidget* sidebar_toggle = nullptr;
    GtkWidget* header_snapshot = nullptr;
    GtkWidget* header_vcam = nullptr;

    GtkWidget* split_view = nullptr;
    GtkWidget* inspector_stack = nullptr;
    GtkWidget* quality_row = nullptr;
    GtkWidget* fps_row = nullptr;
    GtkWidget* protocol_row = nullptr;
    GtkWidget* bitrate_row = nullptr;
    GtkWidget* dropped_row = nullptr;
    GtkWidget* lens_row = nullptr;
    GtkWidget* lens_box = nullptr;
    GtkWidget* torch_row = nullptr;
    GtkWidget* focus_row = nullptr;
    GtkWidget* focus_btn = nullptr;
    GtkWidget* face_row = nullptr;
    GtkWidget* blur_row = nullptr;
    GtkWidget* blur_strength_box = nullptr;
    GtkWidget* blur_strength_scale = nullptr;
    GtkWidget* blur_strength_label = nullptr;
    GtkWidget* mirror_row = nullptr;
    GtkWidget* lighting_row = nullptr;
    GtkWidget* brightness_scale = nullptr;
    GtkWidget* brightness_label = nullptr;
    GtkWidget* rotation_box = nullptr;
    GtkWidget* zoom_scale = nullptr;
    GtkWidget* zoom_label = nullptr;
    GtkWidget* vcam_row = nullptr;
    GtkWidget* preferred_ui_row = nullptr;
    GtkWidget* preferred_ui_restart_btn = nullptr;
    GtkWidget* snapshot_dir_row = nullptr;
    GtkWidget* save_snapshot_btn = nullptr;
    GtkWidget* diag_url_row = nullptr;
    GtkWidget* diag_token_row = nullptr;
    GtkWidget* diag_health_row = nullptr;

    GtkWidget* tele_viewers = nullptr;
    GtkWidget* tele_viewers_cap = nullptr;
    GtkWidget* tele_fps = nullptr;
    GtkWidget* tele_res = nullptr;
    GtkWidget* bottom_vcam = nullptr;
    GtkWidget* bottom_dir = nullptr;
    GtkWidget* bottom_latency = nullptr;

    AdwBanner* banner = nullptr;
    int banner_mode = 0; // 0 none, 1 degraded, 2 vcam
    GtkWidget* shortcuts_window = nullptr;
    GtkWidget* about_window = nullptr;

    // ---- methods (declarations)
    void build();
    void build_window();
    GtkWidget* build_connection_popover();
    GtkWidget* build_viewport();
    GtkWidget* build_inspector();
    GtkWidget* build_stream_page();
    GtkWidget* build_camera_page();
    GtkWidget* build_image_page();
    GtkWidget* build_output_page();
    void rebuild_lens_buttons(const std::vector<CameraInfo>& cams, const std::string& active);
    void build_rotation_buttons();
    void register_actions();
    void load_settings();
    void save_settings();
    void apply_saved_ui();
    std::string diag_url() const;
    std::string endpoint() const;
    std::string transport_name() const;

    void startup();
    void set_entries(const std::string* url, const std::string* tok);
    void set_page_status(const std::string& msg);
    void toast(const std::string& title, const std::string& button = "", const std::string& action = "",
               GVariant* target = nullptr);
    void copy_clipboard(const std::string& text);
    void set_state(State s, const std::string& message = "");
    void refresh_connection_ui();
    void refresh_controls_state();
    void refresh_banner();
    void refresh_vcam_row();
    void show_vcam_details();

    void detect(bool manual, bool auto_start);
    void connect_clicked();
    void disconnect();
    void reconnect();
    void send_control(const std::string& action, const std::string& value = "");
    void apply_status(const CamStatus& s);

    void on_quality_changed();
    void on_fps_changed();
    void on_torch_changed(GtkWidget* source);
    void on_face_changed();
    void on_lighting_changed();
    void on_brightness_changed();
    void commit_brightness();
    void reset_brightness();
    void on_zoom_changed();
    void commit_zoom();
    void reset_zoom();
    void on_blur_changed();
    void on_blur_strength_changed();
    void reset_blur_strength();
    void on_mirror_changed();
    void on_lens_clicked(const std::string& key);
    void on_rotation_clicked(int degrees);

    void save_snapshot();
    void choose_snapshot_dir();
    void on_snapshot_folder(GObject* source, GAsyncResult* result);
    void open_folder(const std::string& dir);
    void restart_with_selected_ui();

    void on_vcam_toggled();

    void toggle_fullscreen();
    void reset_fit();
    void show_page(int index);
    void show_shortcuts();
    void show_about();
    void viewport_motion();
    bool hide_viewport_controls();
    void cleanup();

    bool controls_ready() const { return (state == STREAMING || state == DEGRADED) && camera_ready; }
    bool streaming() const { return state == STREAMING || state == DEGRADED; }
};

void post(std::function<void()> fn) {
    auto* f = new std::function<void()>(std::move(fn));
    g_idle_add(
        [](gpointer p) -> gboolean {
            auto* fn = static_cast<std::function<void()>*>(p);
            if (*fn) (*fn)();
            delete fn;
            return G_SOURCE_REMOVE;
        },
        f);
}

// ============================================================================================
// GTK helpers
// ============================================================================================

GtkWidget* label_new(const std::string& text, std::initializer_list<const char*> classes = {}) {
    GtkWidget* w = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(w), 0.0f);
    for (const char* c : classes) if (c && *c) gtk_widget_add_css_class(w, c);
    return w;
}

void set_label(GtkWidget* w, const std::string& text) { gtk_label_set_text(GTK_LABEL(w), text.c_str()); }

GtkWidget* icon_image(const char* icon, int size = 16) {
    GtkWidget* img = gtk_image_new_from_icon_name(icon);
    gtk_image_set_pixel_size(GTK_IMAGE(img), size);
    return img;
}

void a11y_label(GtkWidget* w, const char* text) {
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
}

GtkWidget* icon_button(const char* icon, const char* tooltip, bool flat = true, bool circular = false) {
    GtkWidget* b = gtk_button_new_from_icon_name(icon);
    if (flat) gtk_widget_add_css_class(b, "flat");
    if (circular) gtk_widget_add_css_class(b, "circular");
    if (tooltip) {
        gtk_widget_set_tooltip_text(b, tooltip);
        a11y_label(b, tooltip);
    }
    return b;
}

GtkWidget* icon_toggle(const char* icon, const char* tooltip) {
    GtkWidget* b = gtk_toggle_button_new();
    gtk_button_set_child(GTK_BUTTON(b), icon_image(icon, 16));
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_add_css_class(b, "circular");
    gtk_widget_set_tooltip_text(b, tooltip);
    a11y_label(b, tooltip);
    return b;
}

GtkWidget* icon_label_button(const char* icon, const char* text, const char* tooltip = "", bool suggested = false) {
    GtkWidget* b = gtk_button_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), icon_image(icon, 16));
    gtk_box_append(GTK_BOX(box), gtk_label_new(text));
    gtk_button_set_child(GTK_BUTTON(b), box);
    if (suggested) gtk_widget_add_css_class(b, "suggested-action");
    if (tooltip && *tooltip) {
        gtk_widget_set_tooltip_text(b, tooltip);
        a11y_label(b, tooltip);
    }
    return b;
}

void set_margins(GtkWidget* w, int top, int bottom, int start, int end) {
    gtk_widget_set_margin_top(w, top);
    gtk_widget_set_margin_bottom(w, bottom);
    gtk_widget_set_margin_start(w, start);
    gtk_widget_set_margin_end(w, end);
}

// ============================================================================================
// App methods: settings
// ============================================================================================

void App::load_settings() {
    if (snapshot_dir.empty()) snapshot_dir = core ? core->state().snapshot_dir : std::string();
    std::string cfg = config_directory() + "/desktop.ini";
    GKeyFile* kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, cfg.c_str(), G_KEY_FILE_NONE, nullptr)) {
        gint w = g_key_file_get_integer(kf, "desktop", "width", nullptr);
        gint h = g_key_file_get_integer(kf, "desktop", "height", nullptr);
        if (w >= 900 && h >= 600) gtk_window_set_default_size(GTK_WINDOW(window), w, h);
        if (g_key_file_get_boolean(kf, "desktop", "maximized", nullptr)) gtk_window_maximize(GTK_WINDOW(window));
        inspector_page = g_key_file_get_integer(kf, "desktop", "page", nullptr);
        if (inspector_page < 0 || inspector_page > 3) inspector_page = 0;
        gboolean sidebar = g_key_file_get_boolean(kf, "desktop", "sidebar", nullptr);
        gboolean fit = g_key_file_get_boolean(kf, "desktop", "fit", nullptr);
        gboolean grid = g_key_file_get_boolean(kf, "desktop", "grid", nullptr);
        gboolean osd = g_key_file_get_boolean(kf, "desktop", "osd", nullptr);
        adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view), sidebar);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fit_toggle), fit);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(grid_toggle), grid);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(osd_toggle), osd);
        syncing = true;
        adw_switch_row_set_active(ADW_SWITCH_ROW(blur_row), blur_enabled);
        syncing = false;
        adw_action_row_set_subtitle(ADW_ACTION_ROW(blur_row), blur_enabled ? "On · viewer-side" : "Off · viewer-side");
    } else {
        adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view), TRUE);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(osd_toggle), TRUE);
    }
    g_key_file_free(kf);
    if (snapshot_dir_row)
        adw_action_row_set_subtitle(ADW_ACTION_ROW(snapshot_dir_row), stripped_home(snapshot_dir).c_str());
    if (bottom_dir) set_label(bottom_dir, stripped_home(snapshot_dir));
    const char* pages[] = {"stream", "camera", "image", "output"};
    adw_view_stack_set_visible_child_name(ADW_VIEW_STACK(inspector_stack), pages[inspector_page]);
}

void App::save_settings() {
    if (!window) return;
    GKeyFile* kf = g_key_file_new();
    int w = gtk_widget_get_width(window);
    int h = gtk_widget_get_height(window);
    if (w < 900) w = 1280;
    if (h < 600) h = 800;
    gboolean maximized = gtk_window_is_maximized(GTK_WINDOW(window));
    if (maximized) {
        int sw = 1280, sh = 800;
        gtk_window_get_default_size(GTK_WINDOW(window), &sw, &sh);
        if (sw >= 900) { w = sw; h = sh; }
    }
    g_key_file_set_integer(kf, "desktop", "width", w);
    g_key_file_set_integer(kf, "desktop", "height", h);
    g_key_file_set_boolean(kf, "desktop", "maximized", maximized);
    g_key_file_set_boolean(kf, "desktop", "sidebar",
                           adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view)));
    g_key_file_set_boolean(kf, "desktop", "fit", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(fit_toggle)));
    g_key_file_set_boolean(kf, "desktop", "grid", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(grid_toggle)));
    g_key_file_set_boolean(kf, "desktop", "osd", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(osd_toggle)));
    g_key_file_set_integer(kf, "desktop", "page", inspector_page);
    std::string dir = config_directory();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    g_key_file_save_to_file(kf, (dir + "/desktop.ini").c_str(), nullptr);
    g_key_file_free(kf);
}

// ============================================================================================
// App methods: building UI
// ============================================================================================

void App::build() {
    core = std::make_unique<Core>();
    core->set_listener(this);
    core->set_dispatcher([](std::function<void()> fn) { post(std::move(fn)); });
    snapshot_dir = core->state().snapshot_dir;
    blur_enabled = core->state().blur_enabled;
    build_window();
    startup();
}

GtkWidget* App::build_connection_popover() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    set_margins(box, 12, 12, 12, 12);
    gtk_widget_set_size_request(box, 340, -1);
    gtk_box_append(GTK_BOX(box), label_new("Connection", {"heading"}));

    gtk_box_append(GTK_BOX(box), label_new("Server URL", {"caption", "dim-label"}));
    pop_url = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(pop_url), "http://192.168.1.42:8080");
    gtk_widget_set_hexpand(pop_url, TRUE);
    gtk_box_append(GTK_BOX(box), pop_url);

    gtk_box_append(GTK_BOX(box), label_new("Pairing code", {"caption", "dim-label"}));
    GtkWidget* token_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pop_token = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(pop_token), "6 characters");
    gtk_widget_add_css_class(pop_token, "monospace");
    gtk_widget_set_hexpand(pop_token, TRUE);
    GtkWidget* copy_btn = icon_button(I_COPY, "Copy pairing code", true, true);
    g_signal_connect_swapped(copy_btn, "clicked", G_CALLBACK(+[](App* a) {
        a->copy_clipboard(trim(gtk_editable_get_text(GTK_EDITABLE(a->pop_token))));
    }), this);
    gtk_box_append(GTK_BOX(token_row), pop_token);
    gtk_box_append(GTK_BOX(token_row), copy_btn);
    gtk_box_append(GTK_BOX(box), token_row);

    GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pop_detect = icon_label_button(I_REFRESH, "Detect", "Find a Lensport on USB or the network");
    g_signal_connect_swapped(pop_detect, "clicked", G_CALLBACK(+[](App* a) { a->detect(true, false); }), this);
    pop_connect = icon_label_button(I_CAMERA, "Connect", "Connect to the phone", true);
    g_signal_connect_swapped(pop_connect, "clicked", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);
    pop_disconnect = icon_label_button(I_CAMERA_OFF, "Disconnect", "Disconnect from the phone");
    gtk_widget_add_css_class(pop_disconnect, "destructive-action");
    g_signal_connect_swapped(pop_disconnect, "clicked", G_CALLBACK(+[](App* a) { a->disconnect(); }), this);
    gtk_box_append(GTK_BOX(actions), pop_detect);
    gtk_box_append(GTK_BOX(actions), pop_connect);
    gtk_box_append(GTK_BOX(actions), pop_disconnect);
    gtk_box_append(GTK_BOX(box), actions);

    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    const char* names[] = {"Latency", "Transport", "Stream codec"};
    GtkWidget* values[3] = {nullptr, nullptr, nullptr};
    pop_latency = label_new("—", {"caption", "numeric"});
    pop_transport = label_new("—", {"caption"});
    pop_codec = label_new("MJPEG", {"caption"});
    values[0] = pop_latency;
    values[1] = pop_transport;
    values[2] = pop_codec;
    for (int i = 0; i < 3; ++i) {
        GtkWidget* cap = label_new(names[i], {"caption", "dim-label"});
        gtk_widget_set_hexpand(values[i], TRUE);
        gtk_label_set_xalign(GTK_LABEL(values[i]), 1.0f);
        gtk_grid_attach(GTK_GRID(grid), cap, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), values[i], 1, i, 1, 1);
    }
    gtk_box_append(GTK_BOX(box), grid);

    g_signal_connect_swapped(pop_url, "changed", G_CALLBACK(+[](App* a) {
        if (a->entries_syncing) return;
        a->entries_syncing = true;
        gtk_editable_set_text(GTK_EDITABLE(a->page_url), gtk_editable_get_text(GTK_EDITABLE(a->pop_url)));
        a->entries_syncing = false;
    }), this);
    g_signal_connect_swapped(pop_token, "changed", G_CALLBACK(+[](App* a) {
        if (a->entries_syncing) return;
        a->entries_syncing = true;
        gtk_editable_set_text(GTK_EDITABLE(a->page_token), gtk_editable_get_text(GTK_EDITABLE(a->pop_token)));
        a->entries_syncing = false;
    }), this);
    g_signal_connect_swapped(pop_url, "activate", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);
    g_signal_connect_swapped(pop_token, "activate", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);
    return box;
}

GtkWidget* App::build_viewport() {
    view_stack = gtk_stack_new();
    gtk_widget_set_hexpand(view_stack, TRUE);
    gtk_widget_set_vexpand(view_stack, TRUE);
    gtk_stack_set_transition_type(GTK_STACK(view_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_add_css_class(view_stack, "view");
    gtk_widget_add_css_class(view_stack, "viewport");

    // ---- disconnected
    page_disconnected = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(page_disconnected), I_CAMERA);
    adw_status_page_set_title(ADW_STATUS_PAGE(page_disconnected), "Connect to Lensport");
    adw_status_page_set_description(ADW_STATUS_PAGE(page_disconnected),
                                    "Use your Android phone as a camera over USB, Wi-Fi or wired LAN.");
    GtkWidget* clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 400);
    GtkWidget* form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_box_append(GTK_BOX(form), label_new("Server URL", {"caption", "dim-label"}));
    page_url = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(page_url), "http://192.168.1.42:8080");
    gtk_widget_set_hexpand(page_url, TRUE);
    gtk_box_append(GTK_BOX(form), page_url);
    gtk_box_append(GTK_BOX(form), label_new("Pairing code", {"caption", "dim-label"}));
    GtkWidget* token_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    page_token = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(page_token), "6 characters");
    gtk_widget_add_css_class(page_token, "monospace");
    gtk_widget_set_hexpand(page_token, TRUE);
    GtkWidget* copy_btn = icon_button(I_COPY, "Copy pairing code", true, true);
    g_signal_connect_swapped(copy_btn, "clicked", G_CALLBACK(+[](App* a) {
        a->copy_clipboard(trim(gtk_editable_get_text(GTK_EDITABLE(a->page_token))));
    }), this);
    gtk_box_append(GTK_BOX(token_row), page_token);
    gtk_box_append(GTK_BOX(token_row), copy_btn);
    gtk_box_append(GTK_BOX(form), token_row);
    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(btn_row, GTK_ALIGN_CENTER);
    page_detect = icon_label_button(I_REFRESH, "Detect", "Find a Lensport on USB or the network");
    g_signal_connect_swapped(page_detect, "clicked", G_CALLBACK(+[](App* a) { a->detect(true, false); }), this);
    page_connect = icon_label_button(I_CAMERA, "Connect", "Connect to the phone", true);
    g_signal_connect_swapped(page_connect, "clicked", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);
    gtk_box_append(GTK_BOX(btn_row), page_detect);
    gtk_box_append(GTK_BOX(btn_row), page_connect);
    gtk_box_append(GTK_BOX(form), btn_row);
    page_status = label_new("", {"caption", "dim-label"});
    gtk_label_set_xalign(GTK_LABEL(page_status), 0.5f);
    gtk_label_set_wrap(GTK_LABEL(page_status), TRUE);
    gtk_box_append(GTK_BOX(form), page_status);
    adw_clamp_set_child(ADW_CLAMP(clamp), form);
    adw_status_page_set_child(ADW_STATUS_PAGE(page_disconnected), clamp);
    gtk_stack_add_named(GTK_STACK(view_stack), page_disconnected, "disconnected");

    g_signal_connect_swapped(page_url, "changed", G_CALLBACK(+[](App* a) {
        if (a->entries_syncing) return;
        a->entries_syncing = true;
        gtk_editable_set_text(GTK_EDITABLE(a->pop_url), gtk_editable_get_text(GTK_EDITABLE(a->page_url)));
        a->entries_syncing = false;
    }), this);
    g_signal_connect_swapped(page_token, "changed", G_CALLBACK(+[](App* a) {
        if (a->entries_syncing) return;
        a->entries_syncing = true;
        gtk_editable_set_text(GTK_EDITABLE(a->pop_token), gtk_editable_get_text(GTK_EDITABLE(a->page_token)));
        a->entries_syncing = false;
    }), this);
    g_signal_connect_swapped(page_url, "activate", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);
    g_signal_connect_swapped(page_token, "activate", G_CALLBACK(+[](App* a) { a->connect_clicked(); }), this);

    // ---- connecting
    page_connecting = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_halign(page_connecting, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(page_connecting, GTK_ALIGN_CENTER);
    connecting_spinner = gtk_spinner_new();
    gtk_widget_set_size_request(connecting_spinner, 32, 32);
    gtk_box_append(GTK_BOX(page_connecting), connecting_spinner);
    connecting_label = label_new("Connecting…", {"title-4"});
    gtk_label_set_xalign(GTK_LABEL(connecting_label), 0.5f);
    gtk_box_append(GTK_BOX(page_connecting), connecting_label);
    GtkWidget* cancel = gtk_button_new_with_label("Cancel");
    gtk_widget_set_halign(cancel, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(cancel, "Cancel connecting");
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(+[](App* a) { a->disconnect(); }), this);
    gtk_box_append(GTK_BOX(page_connecting), cancel);
    gtk_stack_add_named(GTK_STACK(view_stack), page_connecting, "connecting");

    // ---- error
    page_error = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(page_error), I_ALERT);
    adw_status_page_set_title(ADW_STATUS_PAGE(page_error), "Camera unavailable");
    GtkWidget* err_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(err_clamp), 420);
    GtkWidget* err_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    error_label = label_new("", {"body"});
    gtk_label_set_xalign(GTK_LABEL(error_label), 0.5f);
    gtk_label_set_wrap(GTK_LABEL(error_label), TRUE);
    gtk_box_append(GTK_BOX(err_box), error_label);
    GtkWidget* retry = icon_label_button(I_REFRESH, "Retry", "Try connecting again", true);
    gtk_widget_set_halign(retry, GTK_ALIGN_CENTER);
    g_signal_connect_swapped(retry, "clicked", G_CALLBACK(+[](App* a) { a->reconnect(); }), this);
    gtk_box_append(GTK_BOX(err_box), retry);
    adw_clamp_set_child(ADW_CLAMP(err_clamp), err_box);
    adw_status_page_set_child(ADW_STATUS_PAGE(page_error), err_clamp);
    gtk_stack_add_named(GTK_STACK(view_stack), page_error, "error");

    // ---- video
    page_video = gtk_overlay_new();
    gtk_widget_set_hexpand(page_video, TRUE);
    gtk_widget_set_vexpand(page_video, TRUE);
    picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    gtk_widget_set_hexpand(picture, TRUE);
    gtk_widget_set_vexpand(picture, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(page_video), picture);

    grid_area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(grid_area, TRUE);
    gtk_widget_set_vexpand(grid_area, TRUE);
    gtk_widget_set_can_target(grid_area, FALSE);
    gtk_widget_set_visible(grid_area, FALSE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(grid_area), +[](GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer self) {
        App* a = static_cast<App*>(self);
        GdkRGBA color{};
        gtk_widget_get_color(a->grid_area, &color);
        cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.38);
        cairo_set_line_width(cr, 1.0);
        for (int i = 1; i <= 2; ++i) {
            double x = w * i / 3.0;
            cairo_move_to(cr, x, 0); cairo_line_to(cr, x, h);
            double y = h * i / 3.0;
            cairo_move_to(cr, 0, y); cairo_line_to(cr, w, y);
        }
        cairo_stroke(cr);
    }, this, nullptr);
    gtk_overlay_add_overlay(GTK_OVERLAY(page_video), grid_area);

    osd_chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(osd_chip, "osd");
    gtk_widget_add_css_class(osd_chip, "toolbar");
    gtk_widget_set_halign(osd_chip, GTK_ALIGN_START);
    gtk_widget_set_valign(osd_chip, GTK_ALIGN_START);
    set_margins(osd_chip, 12, 0, 12, 0);
    GtkWidget* osd_inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    set_margins(osd_inner, 5, 5, 11, 11);
    osd_dot = label_new("●", {"success", "caption"});
    osd_live = label_new("LIVE", {"caption"});
    osd_fps = label_new("— fps", {"caption", "numeric"});
    osd_res = label_new("—", {"caption", "numeric"});
    osd_viewers = label_new("0 Viewers", {"caption", "numeric"});
    osd_rotation = label_new("", {"caption", "numeric"});
    gtk_widget_set_visible(osd_rotation, FALSE);
    for (GtkWidget* w : {osd_dot, osd_live, osd_fps, osd_res, osd_viewers, osd_rotation})
        gtk_box_append(GTK_BOX(osd_inner), w);
    gtk_box_append(GTK_BOX(osd_chip), osd_inner);
    gtk_overlay_add_overlay(GTK_OVERLAY(page_video), osd_chip);

    controls_revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(controls_revealer), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(controls_revealer), FALSE);
    gtk_widget_set_halign(controls_revealer, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(controls_revealer, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(controls_revealer, 14);
    GtkWidget* strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(strip, "osd");
    gtk_widget_add_css_class(strip, "toolbar");
    GtkWidget* linked = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(linked, "linked");
    set_margins(linked, 4, 4, 4, 4);

    GtkWidget* b_snap = icon_button(I_CAMERA, "Save snapshot (Ctrl+S)");
    g_signal_connect_swapped(b_snap, "clicked", G_CALLBACK(+[](App* a) { a->save_snapshot(); }), this);
    strip_torch = gtk_toggle_button_new();
    gtk_button_set_child(GTK_BUTTON(strip_torch), icon_image(I_TORCH, 16));
    gtk_widget_set_tooltip_text(strip_torch, "Torch (T)");
    g_signal_connect_swapped(strip_torch, "toggled", G_CALLBACK(+[](App* a) { a->on_torch_changed(a->strip_torch); }), this);
    GtkWidget* b_lens = icon_button(I_SWITCH, "Switch lens (L)");
    g_signal_connect_swapped(b_lens, "clicked", G_CALLBACK(+[](App* a) { a->send_control("camera", "switch"); }), this);
    GtkWidget* b_full = icon_button(I_FULLSCREEN, "Fullscreen (F11)");
    g_signal_connect_swapped(b_full, "clicked", G_CALLBACK(+[](App* a) { a->toggle_fullscreen(); }), this);
    GtkWidget* b_fit = icon_button(I_FIT, "Reset fit / zoom view");
    g_signal_connect_swapped(b_fit, "clicked", G_CALLBACK(+[](App* a) { a->reset_fit(); }), this);
    for (GtkWidget* b : {b_snap, strip_torch, b_lens, b_full, b_fit}) gtk_box_append(GTK_BOX(linked), b);
    gtk_box_append(GTK_BOX(strip), linked);
    gtk_revealer_set_child(GTK_REVEALER(controls_revealer), strip);
    gtk_overlay_add_overlay(GTK_OVERLAY(page_video), controls_revealer);

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect_swapped(motion, "motion", G_CALLBACK(+[](App* a) { a->viewport_motion(); }), this);
    gtk_widget_add_controller(page_video, motion);

    gtk_stack_add_named(GTK_STACK(view_stack), page_video, "video");
    return view_stack;
}

void App::rebuild_lens_buttons(const std::vector<CameraInfo>& cams, const std::string& active) {
    std::string sig;
    for (const auto& c : cams) sig += c.key + "|";
    if (sig == cameras_sig && gtk_widget_get_first_child(lens_box)) {
        // just update selection
        for (GtkWidget* child = gtk_widget_get_first_child(lens_box); child; child = gtk_widget_get_next_sibling(child)) {
            const char* key = static_cast<const char*>(g_object_get_data(G_OBJECT(child), "cam-key"));
            bool is_active = key && active == key;
            syncing = true;
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(child), is_active);
            syncing = false;
        }
        return;
    }
    cameras_sig = sig;
    GtkWidget* child = gtk_widget_get_first_child(lens_box);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(lens_box), child);
        child = next;
    }
    GtkWidget* first = nullptr;
    for (const auto& c : cams) {
        std::string lbl = c.key;
        if (c.key == "back") lbl = "Back";
        else if (c.key == "front") lbl = "Front";
        else if (c.key.rfind("back_", 0) == 0) lbl = "Back " + c.key.substr(5);
        else if (c.key.rfind("front_", 0) == 0) lbl = "Front " + c.key.substr(6);
        GtkWidget* btn = gtk_toggle_button_new_with_label(lbl.c_str());
        gtk_widget_set_focus_on_click(btn, FALSE);
        g_object_set_data_full(G_OBJECT(btn), "cam-key", g_strdup(c.key.c_str()), g_free);
        if (first) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(btn), GTK_TOGGLE_BUTTON(first));
        else first = btn;
        g_signal_connect(btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer p) {
            App* a = static_cast<App*>(p);
            if (a->syncing || !gtk_toggle_button_get_active(b)) return;
            const char* key = static_cast<const char*>(g_object_get_data(G_OBJECT(b), "cam-key"));
            if (key) a->on_lens_clicked(key);
        }), this);
        gtk_box_append(GTK_BOX(lens_box), btn);
        syncing = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(btn), active == c.key);
        syncing = false;
    }
}

void App::build_rotation_buttons() {
    GtkWidget* first = nullptr;
    const int degrees[4] = {0, 90, 180, 270};
    const char* labels[4] = {"0°", "90°", "180°", "270°"};
    for (int i = 0; i < 4; ++i) {
        GtkWidget* btn = gtk_toggle_button_new_with_label(labels[i]);
        gtk_widget_set_focus_on_click(btn, FALSE);
        g_object_set_data(G_OBJECT(btn), "deg", GINT_TO_POINTER(degrees[i]));
        if (first) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(btn), GTK_TOGGLE_BUTTON(first));
        else first = btn;
        g_signal_connect(btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer p) {
            App* a = static_cast<App*>(p);
            if (a->syncing || !gtk_toggle_button_get_active(b)) return;
            int deg = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "deg"));
            a->on_rotation_clicked(deg);
        }), this);
        gtk_box_append(GTK_BOX(rotation_box), btn);
    }
}

GtkWidget* App::build_stream_page() {
    GtkWidget* page = adw_preferences_page_new();
    gtk_widget_set_vexpand(page, TRUE);

    GtkWidget* g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Telemetry");
    GtkWidget* tele = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(tele), TRUE);
    set_margins(tele, 10, 10, 12, 12);
    tele_viewers = label_new("—", {"title-4", "numeric"});
    tele_fps = label_new("—", {"title-4", "numeric"});
    tele_res = label_new("—", {"title-4", "numeric"});
    GtkWidget* vals[3] = {tele_viewers, tele_fps, tele_res};
    const char* caps[3] = {"Viewers", "Frame Rate", "Resolution"};
    for (int i = 0; i < 3; ++i) {
        GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_box_append(GTK_BOX(col), vals[i]);
        GtkWidget* cap_lbl = label_new(caps[i], {"caption", "dim-label"});
        if (i == 0) tele_viewers_cap = cap_lbl;
        gtk_box_append(GTK_BOX(col), cap_lbl);
        gtk_box_append(GTK_BOX(tele), col);
    }
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), tele);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));

    g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Stream");
    quality_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(quality_row), "Max Quality");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(quality_row), "Negotiated: —");
    adw_combo_row_set_use_subtitle(ADW_COMBO_ROW(quality_row), TRUE);
    const char* qlabels[] = {"480p", "720p", "1080p", "4K", nullptr};
    GtkStringList* qmodel = gtk_string_list_new(qlabels);
    adw_combo_row_set_model(ADW_COMBO_ROW(quality_row), G_LIST_MODEL(qmodel));
    g_object_unref(qmodel);
    g_signal_connect_swapped(quality_row, "notify::selected", G_CALLBACK(+[](App* a) { a->on_quality_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), quality_row);

    fps_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(fps_row), "Frame Rate Limit");
    const char* flabels[] = {"15 fps", "20 fps", "30 fps", "60 fps", nullptr};
    GtkStringList* fmodel = gtk_string_list_new(flabels);
    adw_combo_row_set_model(ADW_COMBO_ROW(fps_row), G_LIST_MODEL(fmodel));
    g_object_unref(fmodel);
    g_signal_connect_swapped(fps_row, "notify::selected", G_CALLBACK(+[](App* a) { a->on_fps_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), fps_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));

    g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Transport Info");
    protocol_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(protocol_row), "Protocol");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(protocol_row), "MJPEG over HTTP");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(protocol_row), FALSE);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), protocol_row);
    bitrate_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(bitrate_row), "Bitrate");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(bitrate_row), "—");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(bitrate_row), FALSE);
    gtk_widget_add_css_class(bitrate_row, "numeric");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), bitrate_row);
    dropped_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(dropped_row), "Dropped frames");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(dropped_row), "0");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(dropped_row), FALSE);
    gtk_widget_add_css_class(dropped_row, "numeric");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), dropped_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
    return page;
}

GtkWidget* App::build_camera_page() {
    GtkWidget* page = adw_preferences_page_new();
    gtk_widget_set_vexpand(page, TRUE);
    GtkWidget* g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Camera");

    lens_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(lens_row), "Lens");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(lens_row), FALSE);
    lens_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(lens_box, "linked");
    adw_action_row_add_suffix(ADW_ACTION_ROW(lens_row), lens_box);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), lens_row);

    torch_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(torch_row), "Torch");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(torch_row), "Unavailable");
    g_signal_connect_swapped(torch_row, "notify::active", G_CALLBACK(+[](App* a) { a->on_torch_changed(a->torch_row); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), torch_row);

    focus_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(focus_row), "Autofocus");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(focus_row), "Ready");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(focus_row), FALSE);
    focus_btn = gtk_button_new_with_label("Focus");
    gtk_widget_add_css_class(focus_btn, "flat");
    gtk_widget_set_tooltip_text(focus_btn, "Trigger autofocus now (back lens)");
    g_signal_connect_swapped(focus_btn, "clicked", G_CALLBACK(+[](App* a) { a->send_control("focus", "trigger"); }), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(focus_row), focus_btn);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), focus_row);

    face_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(face_row), "Face Auto");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(face_row), "Searching");
    g_signal_connect_swapped(face_row, "notify::active", G_CALLBACK(+[](App* a) { a->on_face_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), face_row);

    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
    return page;
}

GtkWidget* make_slider_row(const char* title, const char* icon, GtkWidget** out_scale, GtkWidget** out_readout,
                           GCallback on_changed, GCallback on_reset, gpointer app) {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    set_margins(box, 10, 10, 12, 12);
    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(top), icon_image(icon, 16));
    GtkWidget* tl = label_new(title, {"body"});
    gtk_widget_set_hexpand(tl, TRUE);
    gtk_box_append(GTK_BOX(top), tl);
    GtkWidget* readout = label_new("", {"body", "numeric"});
    gtk_box_append(GTK_BOX(top), readout);
    GtkWidget* reset = icon_button(I_REFRESH, "Reset", true, true);
    g_signal_connect_swapped(reset, "clicked", on_reset, app);
    gtk_box_append(GTK_BOX(top), reset);
    gtk_box_append(GTK_BOX(box), top);
    GtkWidget* scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.0, 0.1);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_range_set_round_digits(GTK_RANGE(scale), 1);
    g_signal_connect_swapped(scale, "value-changed", on_changed, app);
    gtk_box_append(GTK_BOX(box), scale);
    *out_scale = scale;
    *out_readout = readout;
    return box;
}

GtkWidget* App::build_image_page() {
    GtkWidget* page = adw_preferences_page_new();
    gtk_widget_set_vexpand(page, TRUE);
    GtkWidget* g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Image");

    blur_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(blur_row), "Background Blur");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(blur_row), blur_enabled ? "On · viewer-side" : "Off · viewer-side");
    adw_switch_row_set_active(ADW_SWITCH_ROW(blur_row), blur_enabled);
    g_signal_connect_swapped(blur_row, "notify::active", G_CALLBACK(+[](App* a) { a->on_blur_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), blur_row);

    blur_strength_box = make_slider_row("Blur strength", I_BLUR, &blur_strength_scale, &blur_strength_label,
        G_CALLBACK(+[](App* a) { a->on_blur_strength_changed(); }),
        G_CALLBACK(+[](App* a) { a->reset_blur_strength(); }), this);
    gtk_range_set_range(GTK_RANGE(blur_strength_scale), 0.0, 100.0);
    gtk_range_set_increments(GTK_RANGE(blur_strength_scale), 1.0, 10.0);
    gtk_range_set_round_digits(GTK_RANGE(blur_strength_scale), 0);
    gtk_widget_set_tooltip_text(blur_strength_scale, "Viewer-side background blur strength");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), blur_strength_box);

    mirror_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(mirror_row), "Mirror video");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(mirror_row), "Off · viewer-side");
    g_signal_connect_swapped(mirror_row, "notify::active", G_CALLBACK(+[](App* a) { a->on_mirror_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), mirror_row);

    lighting_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(lighting_row), "Lighting");
    const char* l0[] = {"Auto", nullptr};
    GtkStringList* lm = gtk_string_list_new(l0);
    adw_combo_row_set_model(ADW_COMBO_ROW(lighting_row), G_LIST_MODEL(lm));
    g_object_unref(lm);
    g_signal_connect_swapped(lighting_row, "notify::selected", G_CALLBACK(+[](App* a) { a->on_lighting_changed(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), lighting_row);

    GtkWidget* bright_box = make_slider_row("Brightness", I_SUN, &brightness_scale, &brightness_label,
                                            G_CALLBACK(+[](App* a) { a->on_brightness_changed(); }),
                                            G_CALLBACK(+[](App* a) { a->reset_brightness(); }), this);
    gtk_range_set_range(GTK_RANGE(brightness_scale), -2.0, 2.0);
    gtk_range_set_increments(GTK_RANGE(brightness_scale), 0.1, 0.5);
    gtk_widget_set_tooltip_text(brightness_scale, "Exposure compensation");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), bright_box);

    rotation_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(rotation_box, "linked");
    build_rotation_buttons();
    GtkWidget* rot_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(rot_row), "Rotation");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(rot_row), FALSE);
    adw_action_row_add_suffix(ADW_ACTION_ROW(rot_row), rotation_box);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), rot_row);

    GtkWidget* zoom_box = make_slider_row("Zoom", I_ZOOM, &zoom_scale, &zoom_label,
                                          G_CALLBACK(+[](App* a) { a->on_zoom_changed(); }),
                                          G_CALLBACK(+[](App* a) { a->reset_zoom(); }), this);
    gtk_range_set_range(GTK_RANGE(zoom_scale), 1.0, 5.0);
    gtk_range_set_increments(GTK_RANGE(zoom_scale), 0.1, 0.5);
    gtk_widget_set_tooltip_text(zoom_scale, "Digital zoom");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), zoom_box);

    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
    return page;
}

GtkWidget* App::build_output_page() {
    GtkWidget* page = adw_preferences_page_new();
    gtk_widget_set_vexpand(page, TRUE);
    GtkWidget* g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Output");

    vcam_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(vcam_row), "Virtual Camera");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(vcam_row), "v4l2loopback inactive");
    g_signal_connect_swapped(vcam_row, "notify::active", G_CALLBACK(+[](App* a) { a->on_vcam_toggled(); }), this);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), vcam_row);

    snapshot_dir_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(snapshot_dir_row), "Snapshot Destination");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(snapshot_dir_row), stripped_home(snapshot_dir).c_str());
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(snapshot_dir_row), FALSE);
    GtkWidget* choose = gtk_button_new_with_label("Choose…");
    gtk_widget_add_css_class(choose, "flat");
    gtk_widget_set_tooltip_text(choose, "Choose the snapshot folder");
    g_signal_connect_swapped(choose, "clicked", G_CALLBACK(+[](App* a) { a->choose_snapshot_dir(); }), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(snapshot_dir_row), choose);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), snapshot_dir_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));

    GtkWidget* sg = adw_preferences_group_new();
    GtkWidget* save_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    set_margins(save_wrap, 6, 6, 12, 12);
    save_snapshot_btn = icon_label_button(I_CAMERA, "Save Snapshot", "Capture a full-resolution JPEG from the phone (Ctrl+S)", true);
    gtk_widget_set_hexpand(save_snapshot_btn, TRUE);
    g_signal_connect_swapped(save_snapshot_btn, "clicked", G_CALLBACK(+[](App* a) { a->save_snapshot(); }), this);
    gtk_box_append(GTK_BOX(save_wrap), save_snapshot_btn);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(sg), save_wrap);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(sg));

    g = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), "Device Diagnostics");
    diag_url_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(diag_url_row), "Stream URL");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_url_row), "—");
    adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(diag_url_row), TRUE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(diag_url_row), FALSE);
    GtkWidget* copy_url = icon_button(I_COPY, "Copy stream URL", true, true);
    g_signal_connect_swapped(copy_url, "clicked", G_CALLBACK(+[](App* a) { a->copy_clipboard(a->diag_url()); }), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(diag_url_row), copy_url);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), diag_url_row);

    diag_token_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(diag_token_row), "Pairing code");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_token_row), "—");
    adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(diag_token_row), TRUE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(diag_token_row), FALSE);
    GtkWidget* copy_tok = icon_button(I_COPY, "Copy pairing code", true, true);
    g_signal_connect_swapped(copy_tok, "clicked", G_CALLBACK(+[](App* a) { a->copy_clipboard(a->token); }), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(diag_token_row), copy_tok);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), diag_token_row);

    diag_health_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(diag_health_row), "Stream health");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_health_row), "Idle");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(diag_health_row), FALSE);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), diag_health_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));

    // Preferred UI toggle: persisted in core.ini, used when launched without --ui.
    GtkWidget* ag = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(ag), "Application");
    GtkWidget* pref = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pref), "Preferred UI");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(pref), "Used when launched without --ui");
    adw_combo_row_set_use_subtitle(ADW_COMBO_ROW(pref), TRUE);
    const char* prefs[] = {"GNOME (GTK)", "KDE (Qt)", "Low RAM (Legacy X11)", nullptr};
    GtkStringList* pm = gtk_string_list_new(prefs);
    adw_combo_row_set_model(ADW_COMBO_ROW(pref), G_LIST_MODEL(pm));
    g_object_unref(pm);
    {
        std::string pref_ui = Core::preferred_ui();
        adw_combo_row_set_selected(ADW_COMBO_ROW(pref), pref_ui == "qt" ? 1 : pref_ui == "x11" ? 2 : 0);
    }
    g_signal_connect_swapped(pref, "notify::selected", G_CALLBACK(+[](App* a) {
        if (a->syncing) return;
        guint idx = adw_combo_row_get_selected(ADW_COMBO_ROW(a->preferred_ui_row));
        Core::set_preferred_ui(idx == 2 ? "x11" : idx == 1 ? "qt" : "gtk");
        if (a->preferred_ui_restart_btn)
            gtk_widget_set_sensitive(a->preferred_ui_restart_btn, TRUE);
    }), this);
    preferred_ui_row = pref;
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(ag), pref);

    GtkWidget* switch_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(switch_row), "Switch frontend");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(switch_row), "Restart Lensport using the Preferred UI");
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(switch_row), FALSE);
    preferred_ui_restart_btn = gtk_button_new_with_label("Restart");
    gtk_widget_add_css_class(preferred_ui_restart_btn, "flat");
    gtk_widget_set_tooltip_text(preferred_ui_restart_btn, "Restart now in the selected frontend");
    g_signal_connect_swapped(preferred_ui_restart_btn, "clicked", G_CALLBACK(+[](App* a) { a->restart_with_selected_ui(); }), this);
    adw_action_row_add_suffix(ADW_ACTION_ROW(switch_row), preferred_ui_restart_btn);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(ag), switch_row);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(ag));
    return page;
}

GtkWidget* App::build_inspector() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(box, "inspector");
    GtkWidget* sw = adw_view_switcher_new();
    adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(sw), ADW_VIEW_STACK(inspector_stack));
    adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(sw), ADW_VIEW_SWITCHER_POLICY_WIDE);
    set_margins(sw, 8, 6, 10, 10);
    gtk_box_append(GTK_BOX(box), sw);

    AdwViewStack* stack = ADW_VIEW_STACK(inspector_stack);
    gtk_widget_set_hexpand(GTK_WIDGET(stack), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(stack), TRUE);
    adw_view_stack_add_titled_with_icon(stack, build_stream_page(), "stream", "Stream", I_VIDEO);
    adw_view_stack_add_titled_with_icon(stack, build_camera_page(), "camera", "Camera", I_CAMERA);
    adw_view_stack_add_titled_with_icon(stack, build_image_page(), "image", "Image", I_IMAGE);
    adw_view_stack_add_titled_with_icon(stack, build_output_page(), "output", "Output", I_BRAND);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(stack));
    return box;
}

void App::build_window() {
    window = adw_application_window_new(gtk_app);
    gtk_window_set_title(GTK_WINDOW(window), "Lensport");
    gtk_window_set_icon_name(GTK_WINDOW(window), "pocketcam");
    gtk_window_set_default_size(GTK_WINDOW(window), 1280, 800);
    gtk_widget_set_size_request(window, 900, 600);
    g_signal_connect_swapped(window, "close-request", G_CALLBACK(+[](App* a) -> gboolean {
        a->save_settings();
        a->cleanup();
        return FALSE;
    }), this);

    toast_overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), GTK_WIDGET(toast_overlay));
    GtkWidget* toolbar = adw_toolbar_view_new();
    adw_toast_overlay_set_child(toast_overlay, toolbar);

    header = ADW_HEADER_BAR(adw_header_bar_new());
#ifdef ADW_MAJOR_VERSION
    // libadwaita >= 1.6 exposes `centered`; 1.5 uses centering-policy.
#endif
#if ADW_CHECK_VERSION(1, 6, 0)
    adw_header_bar_set_centered(header, FALSE);
#else
    adw_header_bar_set_centering_policy(header, ADW_CENTERING_POLICY_LOOSE);
#endif

    GtkWidget* title_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(title_box), icon_image(I_BRAND, 18));
    GtkWidget* app_title = gtk_label_new("Lensport");
    gtk_widget_add_css_class(app_title, "title");
    gtk_box_append(GTK_BOX(title_box), app_title);

    GtkWidget* status_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    status_dot = label_new("●", {"dim-label", "caption"});
    status_text = label_new("Offline", {"caption"});
    gtk_box_append(GTK_BOX(status_box), status_dot);
    gtk_box_append(GTK_BOX(status_box), status_text);
    status_button = gtk_menu_button_new();
    gtk_menu_button_set_child(GTK_MENU_BUTTON(status_button), status_box);
    gtk_widget_add_css_class(status_button, "flat");
    gtk_widget_set_tooltip_text(status_button, "Connection details");
    a11y_label(status_button, "Connection details");
    connection_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(connection_popover), build_connection_popover());
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(status_button), GTK_WIDGET(connection_popover));
    gtk_box_append(GTK_BOX(title_box), status_button);

    GtkWidget* viewport_tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(viewport_tools, "linked");
    fit_toggle = icon_toggle(I_FIT, "Fit / fill viewport");
    g_signal_connect_swapped(fit_toggle, "toggled", G_CALLBACK(+[](App* a) {
        bool fill = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->fit_toggle));
        gtk_picture_set_content_fit(GTK_PICTURE(a->picture), fill ? GTK_CONTENT_FIT_COVER : GTK_CONTENT_FIT_CONTAIN);
        gtk_button_set_child(GTK_BUTTON(a->fit_toggle), icon_image(fill ? I_FILL : I_FIT, 16));
        a->save_settings();
    }), this);
    grid_toggle = icon_toggle(I_GRID, "Safe-area / grid overlay");
    g_signal_connect_swapped(grid_toggle, "toggled", G_CALLBACK(+[](App* a) {
        bool on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->grid_toggle));
        gtk_widget_set_visible(a->grid_area, on && a->streaming());
        gtk_widget_queue_draw(a->grid_area);
        a->save_settings();
    }), this);
    osd_toggle = icon_toggle(I_OSD, "Telemetry overlay (FPS / resolution / viewers)");
    g_signal_connect_swapped(osd_toggle, "toggled", G_CALLBACK(+[](App* a) {
        bool on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->osd_toggle));
        gtk_widget_set_visible(a->osd_chip, on && a->streaming());
        a->save_settings();
    }), this);
    gtk_box_append(GTK_BOX(viewport_tools), fit_toggle);
    gtk_box_append(GTK_BOX(viewport_tools), grid_toggle);
    gtk_box_append(GTK_BOX(viewport_tools), osd_toggle);

    GtkWidget* center = gtk_center_box_new();
    gtk_widget_set_hexpand(center, TRUE);
    gtk_center_box_set_start_widget(GTK_CENTER_BOX(center), title_box);
    gtk_center_box_set_center_widget(GTK_CENTER_BOX(center), viewport_tools);
    adw_header_bar_set_title_widget(header, center);

    GtkWidget* right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    header_vcam = icon_toggle(I_VIDEO, "Virtual camera (/dev/video10)");
    gtk_widget_add_css_class(header_vcam, "flat");
    g_signal_connect_swapped(header_vcam, "toggled", G_CALLBACK(+[](App* a) {
        if (a->syncing) return;
        if (a->core) a->core->set_virtual_camera(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->header_vcam)));
    }), this);
    gtk_box_append(GTK_BOX(right), header_vcam);
    header_snapshot = icon_button(I_CAMERA, "Save snapshot (Ctrl+S)", true, false);
    g_signal_connect_swapped(header_snapshot, "clicked", G_CALLBACK(+[](App* a) { a->save_snapshot(); }), this);
    gtk_box_append(GTK_BOX(right), header_snapshot);
    // Torch and Lens flip live in the Camera page and the bottom OSD strip; the header stays
    // limited to Snapshot, Inspector toggle and the menu to avoid duplicate controls.
    sidebar_toggle = icon_button(I_SIDEBAR, "Toggle inspector sidebar (Ctrl+B)", true, false);
    g_signal_connect_swapped(sidebar_toggle, "clicked", G_CALLBACK(+[](App* a) {
        bool on = adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(a->split_view));
        adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(a->split_view), !on);
        a->save_settings();
    }), this);
    gtk_box_append(GTK_BOX(right), sidebar_toggle);
    GtkWidget* menu_btn = gtk_menu_button_new();
    gtk_menu_button_set_child(GTK_MENU_BUTTON(menu_btn), icon_image(I_MENU, 16));
    gtk_widget_add_css_class(menu_btn, "flat");
    gtk_widget_set_tooltip_text(menu_btn, "Main menu");
    GMenu* menu = g_menu_new();
    g_menu_append(menu, "Keyboard Shortcuts", "win.shortcuts");
    g_menu_append(menu, "About Lensport", "win.about");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_btn), G_MENU_MODEL(menu));
    g_object_unref(menu);
    gtk_box_append(GTK_BOX(right), menu_btn);
    adw_header_bar_pack_end(header, right);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(header));

    banner = ADW_BANNER(adw_banner_new(""));
    adw_banner_set_revealed(banner, FALSE);
    g_signal_connect_swapped(banner, "button-clicked", G_CALLBACK(+[](App* a) {
        if (a->banner_mode == 1) a->reconnect();
        else if (a->banner_mode == 2) a->show_vcam_details();
    }), this);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(banner));

    inspector_stack = adw_view_stack_new();

    GtkWidget* viewport = build_viewport();
    GtkWidget* inspector = build_inspector();
    split_view = adw_overlay_split_view_new();
    adw_overlay_split_view_set_sidebar_position(ADW_OVERLAY_SPLIT_VIEW(split_view), GTK_PACK_END);
    adw_overlay_split_view_set_min_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(split_view), 360);
    adw_overlay_split_view_set_max_sidebar_width(ADW_OVERLAY_SPLIT_VIEW(split_view), 420);
    adw_overlay_split_view_set_sidebar_width_fraction(ADW_OVERLAY_SPLIT_VIEW(split_view), 0.33);
    adw_overlay_split_view_set_content(ADW_OVERLAY_SPLIT_VIEW(split_view), viewport);
    adw_overlay_split_view_set_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view), inspector);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), split_view);

    GtkWidget* bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(bottom, "status-strip");
    set_margins(bottom, 7, 7, 10, 10);
    bottom_vcam = label_new("Virtual cam: /dev/video10 (inactive)", {"caption", "dim-label"});
    bottom_dir = label_new(stripped_home(snapshot_dir).c_str(), {"caption", "dim-label"});
    bottom_latency = label_new("— ms", {"caption", "dim-label", "numeric"});
    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(bottom), bottom_vcam);
    gtk_box_append(GTK_BOX(bottom), spacer);
    gtk_box_append(GTK_BOX(bottom), bottom_dir);
    gtk_box_append(GTK_BOX(bottom), bottom_latency);
    adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(toolbar), bottom);

    register_actions();
    vcam_device_ready = access(vcam_device.c_str(), F_OK) == 0;

    // Apply saved UI state now that all widgets exist.
    load_settings();
    refresh_vcam_row();
    refresh_connection_ui();
    refresh_controls_state();
    set_state(DISCONNECTED);
}

void App::register_actions() {
    auto add_simple = [this](const char* name, std::function<void()> fn) {
        GSimpleAction* act = g_simple_action_new(name, nullptr);
        auto* holder = new std::function<void()>(std::move(fn));
        g_object_set_data_full(G_OBJECT(act), "fn", holder, [](gpointer p) { delete static_cast<std::function<void()>*>(p); });
        g_signal_connect(act, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant*, gpointer p) {
            auto* f = static_cast<std::function<void()>*>(p);
            if (f && *f) (*f)();
        }), holder);
        g_action_map_add_action(G_ACTION_MAP(window), G_ACTION(act));
        g_object_unref(act);
    };
    add_simple("snapshot", [this]() { save_snapshot(); });
    add_simple("connect", [this]() { connect_clicked(); });
    add_simple("disconnect", [this]() { disconnect(); });
    add_simple("toggle-fullscreen", [this]() { toggle_fullscreen(); });
    add_simple("toggle-sidebar", [this]() {
        bool on = adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view));
        adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view), !on);
        save_settings();
    });
    add_simple("toggle-torch", [this]() {
        if (!controls_ready()) return;
        send_control("torch", status.torch ? "off" : "on");
    });
    add_simple("switch-lens", [this]() { send_control("camera", "switch"); });
    add_simple("reset-fit", [this]() { reset_fit(); });
    add_simple("shortcuts", [this]() { show_shortcuts(); });
    add_simple("about", [this]() { show_about(); });
    for (int i = 1; i <= 4; ++i) add_simple(("page-" + std::to_string(i)).c_str(), [this, i]() { show_page(i - 1); });

    GSimpleAction* open_folder = g_simple_action_new("open-snapshot-folder", G_VARIANT_TYPE_STRING);
    g_signal_connect(open_folder, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant* param, gpointer p) {
        App* a = static_cast<App*>(p);
        std::string dir = param ? g_variant_get_string(param, nullptr) : a->snapshot_dir;
        a->open_folder(dir);
    }), this);
    g_action_map_add_action(G_ACTION_MAP(window), G_ACTION(open_folder));
    g_object_unref(open_folder);

    GtkEventController* keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_set_scope(GTK_SHORTCUT_CONTROLLER(keys), GTK_SHORTCUT_SCOPE_GLOBAL);
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    struct Binding { const char* accel; const char* action; };
    const Binding bindings[] = {
        {"<Primary>s", "win.snapshot"}, {"<Primary>c", "win.connect"}, {"<Primary>d", "win.disconnect"},
        {"F11", "win.toggle-fullscreen"}, {"<Primary>b", "win.toggle-sidebar"},
        {"t", "win.toggle-torch"}, {"l", "win.switch-lens"},
        {"1", "win.page-1"}, {"2", "win.page-2"}, {"3", "win.page-3"}, {"4", "win.page-4"},
        {"F1", "win.shortcuts"},
    };
    for (const auto& b : bindings) {
        GtkShortcutTrigger* trig = gtk_shortcut_trigger_parse_string(b.accel);
        GtkShortcutAction* act = gtk_named_action_new(b.action);
        GtkShortcut* sc = gtk_shortcut_new(trig, act);
        gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys), sc);
    }
    gtk_widget_add_controller(window, keys);
}

// ============================================================================================
// Helpers: labels, dialogs, toast, clipboard
// ============================================================================================

std::string App::diag_url() const {
    if (base_url.empty() || token.empty()) return "";
    return base_url + "/video?token=" + url_encode(token);
}

std::string App::endpoint() const {
    if (base_url.empty()) return "";
    size_t p = base_url.find("://");
    return p == std::string::npos ? base_url : base_url.substr(p + 3);
}

std::string App::transport_name() const {
    if (!transport_hint.empty()) return transport_hint;
    if (base_url.empty()) return "—";
    return endpoint().rfind("127.0.0.1", 0) == 0 || endpoint().rfind("localhost", 0) == 0
               ? "USB (adb forward)" : "Wi-Fi / wired LAN";
}

void App::toast(const std::string& title, const std::string& button, const std::string& action, GVariant* target) {
    if (!toast_overlay) return;
    AdwToast* t = adw_toast_new(title.c_str());
    adw_toast_set_timeout(t, 4);
    if (!button.empty()) adw_toast_set_button_label(t, button.c_str());
    if (!action.empty()) {
        adw_toast_set_action_name(t, action.c_str());
        if (target) adw_toast_set_action_target_value(t, target);
    }
    adw_toast_overlay_add_toast(toast_overlay, t);
}

void App::copy_clipboard(const std::string& text) {
    if (text.empty()) return;
    GdkClipboard* cb = gtk_widget_get_clipboard(window);
    if (cb) gdk_clipboard_set_text(cb, text.c_str());
    toast("Copied to clipboard");
}

void App::set_page_status(const std::string& msg) { set_label(page_status, msg); }

void App::set_entries(const std::string* url, const std::string* tok) {
    entries_syncing = true;
    if (url) {
        gtk_editable_set_text(GTK_EDITABLE(pop_url), url->c_str());
        gtk_editable_set_text(GTK_EDITABLE(page_url), url->c_str());
    }
    if (tok) {
        gtk_editable_set_text(GTK_EDITABLE(pop_token), tok->c_str());
        gtk_editable_set_text(GTK_EDITABLE(page_token), tok->c_str());
    }
    entries_syncing = false;
}

// ============================================================================================
// State machine / banners / control sensitivity
// ============================================================================================

void App::set_state(State s, const std::string& message) {
    state = s;
    if (s == ERROR) error_message = message;
    const char* page = "disconnected";
    if (s == CONNECTING) page = "connecting";
    else if (s == ERROR) page = "error";
    else if (s == STREAMING || s == DEGRADED) page = "video";
    gtk_stack_set_visible_child_name(GTK_STACK(view_stack), page);
    if (s == CONNECTING) {
        std::string ep = endpoint();
        set_label(connecting_label, "Connecting to " + (ep.empty() ? std::string("the phone") : ep) + "…");
        gtk_spinner_start(GTK_SPINNER(connecting_spinner));
    } else {
        gtk_spinner_stop(GTK_SPINNER(connecting_spinner));
    }
    if (s == ERROR) set_label(error_label, message.empty() ? "The camera could not be opened." : message);
    refresh_connection_ui();
    refresh_banner();
    refresh_controls_state();
}

void App::refresh_connection_ui() {
    bool connected = state == STREAMING || state == DEGRADED;
    bool connecting = state == CONNECTING;
    bool active_any = connected || connecting;
    gtk_widget_remove_css_class(status_dot, "success");
    gtk_widget_remove_css_class(status_dot, "warning");
    gtk_widget_remove_css_class(status_dot, "dim-label");
    if (state == STREAMING) {
        gtk_widget_add_css_class(status_dot, "success");
        set_label(status_text, endpoint());
    } else if (state == DEGRADED) {
        gtk_widget_add_css_class(status_dot, "warning");
        set_label(status_text, endpoint());
    } else if (connecting) {
        gtk_widget_add_css_class(status_dot, "warning");
        set_label(status_text, endpoint().empty() ? "Connecting…" : endpoint());
    } else {
        gtk_widget_add_css_class(status_dot, "dim-label");
        set_label(status_text, "Offline");
    }
    bool can_connect = !active_any;
    for (GtkWidget* e : {pop_url, pop_token, page_url, page_token})
        gtk_widget_set_sensitive(e, can_connect);
    for (GtkWidget* b : {pop_connect, pop_detect, page_connect, page_detect})
        gtk_widget_set_sensitive(b, can_connect && !discovering);
    gtk_widget_set_visible(pop_connect, !active_any);
    gtk_widget_set_visible(page_connect, !active_any);
    gtk_widget_set_visible(pop_disconnect, active_any);
    gtk_widget_set_sensitive(pop_disconnect, active_any);

    gtk_widget_set_visible(osd_chip, connected && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(osd_toggle)));
    gtk_widget_set_visible(grid_area, connected && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(grid_toggle)));
    gtk_picture_set_content_fit(GTK_PICTURE(picture),
                                gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(fit_toggle))
                                    ? GTK_CONTENT_FIT_COVER : GTK_CONTENT_FIT_CONTAIN);
}

void App::refresh_controls_state() {
    bool stream = streaming();
    bool ready = stream && camera_ready;
    const char* connect_reason = "Connect to the phone first";
    const char* idle_reason = "Camera is not ready";

    gtk_widget_set_sensitive(quality_row, ready);
    gtk_widget_set_tooltip_text(quality_row, ready ? nullptr : (stream ? idle_reason : connect_reason));
    gtk_widget_set_sensitive(fps_row, ready);
    gtk_widget_set_tooltip_text(fps_row, ready ? nullptr : (stream ? idle_reason : connect_reason));

    gtk_widget_set_sensitive(lens_box, ready && status.cameras.size() > 1);
    gtk_widget_set_sensitive(torch_row, ready && status.torchAvailable);
    gtk_widget_set_tooltip_text(torch_row, (ready && status.torchAvailable) ? nullptr
        : (!ready ? (stream ? idle_reason : connect_reason) : "No flash on this lens"));
    bool focus_ok = stream && status.autoFocusAvailable;
    gtk_widget_set_sensitive(focus_row, focus_ok);
    gtk_widget_set_sensitive(focus_btn, focus_ok);
    gtk_widget_set_tooltip_text(focus_row, focus_ok ? nullptr : (stream ? "This lens has fixed focus" : connect_reason));
    bool face_ok = ready && status.faceAutoAvailable;
    gtk_widget_set_sensitive(face_row, face_ok);
    gtk_widget_set_tooltip_text(face_row, face_ok ? nullptr : (stream ? "Face auto is unavailable on this lens" : connect_reason));
    gtk_widget_set_sensitive(blur_row, stream);
    gtk_widget_set_tooltip_text(blur_row, stream ? nullptr : connect_reason);
    gtk_widget_set_sensitive(lighting_row, ready && !status.lightingModes.empty());
    gtk_widget_set_tooltip_text(lighting_row, ready ? nullptr : (stream ? idle_reason : connect_reason));
    bool bright_ok = ready && (exposure_max > 0 || exposure_min < 0);
    gtk_widget_set_sensitive(brightness_scale, bright_ok);
    gtk_widget_set_tooltip_text(brightness_scale, bright_ok ? "Exposure compensation" : (stream ? idle_reason : connect_reason));
    gtk_widget_set_sensitive(rotation_box, ready);
    gtk_widget_set_tooltip_text(rotation_box, ready ? nullptr : (stream ? idle_reason : connect_reason));
    gtk_widget_set_sensitive(zoom_scale, ready && zoom_max > 1.001);
    gtk_widget_set_tooltip_text(zoom_scale, (ready && zoom_max > 1.001) ? "Digital zoom" : (stream ? idle_reason : connect_reason));
    refresh_vcam_row();

    if (header_vcam) {
        gtk_widget_set_sensitive(header_vcam, stream || vcam_active);
        gtk_widget_set_tooltip_text(header_vcam, vcam_active ? "Virtual camera active — click to stop" : "Virtual camera (/dev/video10)");
        syncing = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(header_vcam), vcam_active);
        syncing = false;
    }
    bool snap_ok = stream && !saving_snapshot;
    gtk_widget_set_sensitive(header_snapshot, snap_ok);
    gtk_widget_set_sensitive(save_snapshot_btn, snap_ok);
    gtk_widget_set_tooltip_text(header_snapshot, stream ? "Save snapshot (Ctrl+S)" : connect_reason);
    gtk_widget_set_tooltip_text(save_snapshot_btn, stream ? "Capture a full-resolution JPEG from the phone (Ctrl+S)" : connect_reason);
    gtk_widget_set_sensitive(strip_torch, ready && status.torchAvailable);
}

void App::refresh_banner() {
    if (state == DEGRADED) {
        banner_mode = 1;
        adw_banner_set_title(banner, degraded_reason.empty() ? "Stream unstable — frames delayed" : degraded_reason.c_str());
        adw_banner_set_button_label(banner, "Reconnect");
        adw_banner_set_revealed(banner, TRUE);
        return;
    }
    if (state == STREAMING && !vcam_device_ready) {
        banner_mode = 2;
        adw_banner_set_title(banner, "Virtual camera unavailable — v4l2loopback module not loaded");
        adw_banner_set_button_label(banner, "Details");
        adw_banner_set_revealed(banner, TRUE);
        return;
    }
    banner_mode = 0;
    adw_banner_set_revealed(banner, FALSE);
}

void App::show_vcam_details() {
    std::string body = "The v4l2loopback kernel module is not loaded. Load it once with:\n\n"
                       "sudo modprobe v4l2loopback exclusive_caps=1 card_label=\"Lensport\" video_nr=10\n"
                       "sudo chmod a+rw " + vcam_device +
                       "\n\nThen turn Virtual Camera on again. OBS and Meet will list “Lensport”.";
    GtkWidget* dlg = adw_message_dialog_new(GTK_WINDOW(window), "Virtual camera unavailable", body.c_str());
    adw_message_dialog_add_response(ADW_MESSAGE_DIALOG(dlg), "close", "Close");
    adw_message_dialog_set_default_response(ADW_MESSAGE_DIALOG(dlg), "close");
    gtk_window_present(GTK_WINDOW(dlg));
}

// ============================================================================================
// Network actions: startup / detect / connect / disconnect / polling
// ============================================================================================

void App::startup() {
    if (!core) return;
    core->start(initial_url, initial_token, auto_connect, usb);
}

void App::detect(bool manual, bool) {
    if (core) core->detect(manual);
}

void App::connect_clicked() {
    if (!core) return;
    core->connect(trim(gtk_editable_get_text(GTK_EDITABLE(pop_url))),
                  trim(gtk_editable_get_text(GTK_EDITABLE(pop_token))));
}

void App::disconnect() {
    if (core) core->disconnect();
}

void App::reconnect() {
    if (core) core->reconnect();
}

void App::send_control(const std::string& action, const std::string& value) {
    if (core) core->send_control(action, value);
}

void App::apply_status(const CamStatus& s) {
    status = s;
    camera_ready = s.cameraReady;

    // telemetry + OSD
    int viewers = (int)s.clients;
    std::string fps_text = s.fps > 0.05 ? std::to_string((int)lround(s.fps)) + " fps" : "— fps";
    std::string res_text = s.width > 0 ? std::to_string(s.width) + "×" + std::to_string(s.height) : "—";
    set_label(tele_viewers, std::to_string(viewers));
    set_label(tele_viewers_cap, viewers == 1 ? "Viewer" : "Viewers");
    set_label(tele_fps, fps_text);
    set_label(tele_res, res_text);
    set_label(osd_fps, fps_text);
    set_label(osd_res, res_text);
    set_label(osd_viewers, std::to_string(viewers) + (viewers == 1 ? " Viewer" : " Viewers"));
    int rot_deg = ((s.rotation % 360) + 360) % 360;
    if (rot_deg == 0) {
        gtk_widget_set_visible(osd_rotation, FALSE);
    } else {
        char rb[32];
        snprintf(rb, sizeof(rb), "· Rot %d°", rot_deg);
        set_label(osd_rotation, rb);
        gtk_widget_set_visible(osd_rotation, TRUE);
    }
    adw_action_row_set_subtitle(ADW_ACTION_ROW(quality_row), ("Negotiated: " + res_text).c_str());

    // stream combos
    const char* qkeys[4] = {"low", "medium", "high", "ultra"};
    for (int i = 0; i < 4; ++i) {
        if (s.quality == qkeys[i]) {
            syncing = true;
            adw_combo_row_set_selected(ADW_COMBO_ROW(quality_row), (guint)i);
            syncing = false;
            break;
        }
    }
    const int fvals[4] = {15, 20, 30, 60};
    int best = 1, bestd = 1000;
    for (int i = 0; i < 4; ++i) {
        int d = std::abs(fvals[i] - s.fpsLimit);
        if (d < bestd) { bestd = d; best = i; }
    }
    syncing = true;
    adw_combo_row_set_selected(ADW_COMBO_ROW(fps_row), (guint)best);
    syncing = false;

    // lens group
    rebuild_lens_buttons(s.cameras, s.cameraKey);

    // torch
    syncing = true;
    adw_switch_row_set_active(ADW_SWITCH_ROW(torch_row), s.torch && s.torchAvailable);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(strip_torch), s.torch && s.torchAvailable);
    syncing = false;
    adw_action_row_set_subtitle(ADW_ACTION_ROW(torch_row),
                                !s.torchAvailable ? "No flash on this lens" : (s.torch ? "On" : "Off"));

    // autofocus
    if (!s.autoFocusAvailable) adw_action_row_set_subtitle(ADW_ACTION_ROW(focus_row), "Fixed focus");
    else {
        std::string sub = "Ready";
        if (s.afState == "focusing") sub = "Focusing…";
        else if (s.afState == "focused") sub = "Focused";
        else if (s.afState == "not_focused") sub = "Not focused";
        adw_action_row_set_subtitle(ADW_ACTION_ROW(focus_row), sub.c_str());
    }

    // face auto
    std::string face_sub;
    if (!s.faceAutoAvailable) face_sub = "Not available on this lens";
    else if (!s.faceAuto) face_sub = "Disabled";
    else if (s.faces > 0) face_sub = "Tracking · " + std::to_string(s.faces) + (s.faces == 1 ? " face" : " faces");
    else face_sub = "Searching";
    adw_action_row_set_subtitle(ADW_ACTION_ROW(face_row), face_sub.c_str());
    syncing = true;
    adw_switch_row_set_active(ADW_SWITCH_ROW(face_row), s.faceAuto && s.faceAutoAvailable);
    syncing = false;

    // lighting
    std::string sig;
    for (const auto& m : s.lightingModes) sig += m + "|";
    if (!s.lightingModes.empty() && sig != lighting_keys_sig) {
        lighting_keys_sig = sig;
        // GtkStringList copies strings; build vector<string> for stable storage first.
        std::vector<std::string> storage;
        for (const auto& m : s.lightingModes) storage.push_back(lighting_key_label(m));
        std::vector<const char*> ptrs;
        for (const auto& x : storage) ptrs.push_back(x.c_str());
        ptrs.push_back(nullptr);
        GtkStringList* model = gtk_string_list_new(ptrs.data());
        syncing = true;
        adw_combo_row_set_model(ADW_COMBO_ROW(lighting_row), G_LIST_MODEL(model));
        g_object_unref(model);
        syncing = false;
    }
    if (!s.lightingModes.empty()) {
        for (size_t i = 0; i < s.lightingModes.size(); ++i) {
            if (s.lightingModes[i] == s.lighting) {
                syncing = true;
                adw_combo_row_set_selected(ADW_COMBO_ROW(lighting_row), (guint)i);
                syncing = false;
                break;
            }
        }
    }

    // exposure / brightness
    exposure_min = s.exposureMinEv;
    exposure_max = s.exposureMaxEv;
    if (exposure_min == 0 && exposure_max == 0) { exposure_min = -2.0; exposure_max = 2.0; }
    syncing = true;
    if (std::fabs(gtk_adjustment_get_lower(gtk_range_get_adjustment(GTK_RANGE(brightness_scale))) - (double)exposure_min) > 0.001 ||
        std::fabs(gtk_adjustment_get_upper(gtk_range_get_adjustment(GTK_RANGE(brightness_scale))) - (double)exposure_max) > 0.001) {
        gtk_range_set_range(GTK_RANGE(brightness_scale), exposure_min, exposure_max);
    }
    gtk_range_set_value(GTK_RANGE(brightness_scale), s.exposureEv);
    char evbuf[32];
    snprintf(evbuf, sizeof(evbuf), "%+.1f EV", s.exposureEv);
    set_label(brightness_label, evbuf);
    syncing = false;

    // rotation
    int deg = s.rotation;
    for (GtkWidget* child = gtk_widget_get_first_child(rotation_box); child; child = gtk_widget_get_next_sibling(child)) {
        int d = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(child), "deg"));
        syncing = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(child), d == deg);
        syncing = false;
    }

    // zoom
    zoom_max = std::max(1.0, s.maxZoom);
    syncing = true;
    if (std::fabs(gtk_adjustment_get_upper(gtk_range_get_adjustment(GTK_RANGE(zoom_scale))) - zoom_max) > 0.001)
        gtk_adjustment_set_upper(gtk_range_get_adjustment(GTK_RANGE(zoom_scale)), zoom_max);
    gtk_range_set_value(GTK_RANGE(zoom_scale), s.zoomRatio);
    char zbuf[32];
    snprintf(zbuf, sizeof(zbuf), "%.1f×", s.zoomRatio);
    set_label(zoom_label, zbuf);
    syncing = false;

    // diagnostics / popover
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_url_row), diag_url().empty() ? "—" : diag_url().c_str());
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_token_row), token.empty() ? "—" : token.c_str());
    std::string lat = latency_ms >= 0 ? std::to_string((int)lround(latency_ms)) + " ms" : "— ms";
    set_label(pop_latency, lat);
    set_label(pop_transport, transport_name());
    set_label(pop_codec, "MJPEG");
    set_label(bottom_latency, lat);

    if (bitrate_bps >= 1e6) {
        char b[64]; snprintf(b, sizeof(b), "%.1f Mbps", bitrate_bps / 1e6);
        adw_action_row_set_subtitle(ADW_ACTION_ROW(bitrate_row), b);
    } else if (bitrate_bps > 0) {
        char b[64]; snprintf(b, sizeof(b), "%.0f kbps", bitrate_bps / 1000.0);
        adw_action_row_set_subtitle(ADW_ACTION_ROW(bitrate_row), b);
    } else {
        adw_action_row_set_subtitle(ADW_ACTION_ROW(bitrate_row), "—");
    }
    adw_action_row_set_subtitle(ADW_ACTION_ROW(dropped_row), std::to_string(dropped_frames).c_str());
    std::string health = "Idle";
    if (state == DEGRADED) health = degraded_reason.empty() ? "Degraded" : degraded_reason;
    else if (state == STREAMING) {
        health = "Stable · " + lat;
        if (dropped_frames > 0 && worker_frames > 0) {
            char lb[48];
            double pct = 100.0 * (double)dropped_frames / (double)(dropped_frames + worker_frames);
            snprintf(lb, sizeof(lb), " · loss %.1f%%", pct);
            health += lb;
        }
    }
    adw_action_row_set_subtitle(ADW_ACTION_ROW(diag_health_row), health.c_str());
    refresh_vcam_row();
    refresh_controls_state();
}

// ============================================================================================
// UI event handlers
// ============================================================================================

void App::on_quality_changed() {
    if (syncing || !active) return;
    guint idx = adw_combo_row_get_selected(ADW_COMBO_ROW(quality_row));
    const char* qkeys[4] = {"low", "medium", "high", "ultra"};
    if (idx < 4) send_control("quality", qkeys[idx]);
}

void App::on_fps_changed() {
    if (syncing || !active) return;
    guint idx = adw_combo_row_get_selected(ADW_COMBO_ROW(fps_row));
    const int fvals[4] = {15, 20, 30, 60};
    if (idx < 4) send_control("fps", std::to_string(fvals[idx]));
}

void App::on_torch_changed(GtkWidget* source) {
    if (syncing || !active) return;
    bool on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(source));
    send_control("torch", on ? "on" : "off");
}

void App::on_face_changed() {
    if (syncing || !active) return;
    bool on = adw_switch_row_get_active(ADW_SWITCH_ROW(face_row));
    send_control("face", on ? "on" : "off");
}

void App::on_lighting_changed() {
    if (syncing || !active) return;
    guint idx = adw_combo_row_get_selected(ADW_COMBO_ROW(lighting_row));
    if (idx < status.lightingModes.size()) send_control("lighting", status.lightingModes[idx]);
}

void App::on_brightness_changed() {
    if (syncing) return;
    double v = gtk_range_get_value(GTK_RANGE(brightness_scale));
    char b[32];
    snprintf(b, sizeof(b), "%+.1f EV", v);
    set_label(brightness_label, b);
    if (brightness_debounce_id) g_source_remove(brightness_debounce_id);
    brightness_debounce_id = g_timeout_add(180, +[](gpointer p) -> gboolean {
        App* a = static_cast<App*>(p);
        a->brightness_debounce_id = 0;
        a->commit_brightness();
        return G_SOURCE_REMOVE;
    }, this);
}

void App::commit_brightness() {
    if (!active) return;
    double v = gtk_range_get_value(GTK_RANGE(brightness_scale));
    double norm;
    if (v >= 0 && exposure_max > 0) norm = v / exposure_max;
    else if (v < 0 && exposure_min < 0) norm = v / std::fabs(exposure_min);
    else return;
    char b[32];
    snprintf(b, sizeof(b), "%.3f", norm);
    send_control("brightness", b);
}

void App::reset_brightness() {
    if (!gtk_widget_get_sensitive(brightness_scale)) return;
    syncing = true;
    gtk_range_set_value(GTK_RANGE(brightness_scale), 0.0);
    syncing = false;
    set_label(brightness_label, "+0.0 EV");
    if (brightness_debounce_id) { g_source_remove(brightness_debounce_id); brightness_debounce_id = 0; }
    commit_brightness();
}

void App::on_zoom_changed() {
    if (syncing) return;
    double v = gtk_range_get_value(GTK_RANGE(zoom_scale));
    char b[32];
    snprintf(b, sizeof(b), "%.1f×", v);
    set_label(zoom_label, b);
    if (zoom_debounce_id) g_source_remove(zoom_debounce_id);
    zoom_debounce_id = g_timeout_add(180, +[](gpointer p) -> gboolean {
        App* a = static_cast<App*>(p);
        a->zoom_debounce_id = 0;
        a->commit_zoom();
        return G_SOURCE_REMOVE;
    }, this);
}

void App::commit_zoom() {
    if (!active || zoom_max <= 1.001) return;
    double v = gtk_range_get_value(GTK_RANGE(zoom_scale));
    double norm = std::clamp((v - 1.0) / (zoom_max - 1.0), 0.0, 1.0);
    char b[32];
    snprintf(b, sizeof(b), "%.3f", norm);
    send_control("zoom", b);
}

void App::reset_zoom() {
    if (!gtk_widget_get_sensitive(zoom_scale)) return;
    syncing = true;
    gtk_range_set_value(GTK_RANGE(zoom_scale), 1.0);
    syncing = false;
    set_label(zoom_label, "1.0×");
    if (zoom_debounce_id) { g_source_remove(zoom_debounce_id); zoom_debounce_id = 0; }
    commit_zoom();
}

void App::on_blur_changed() {
    if (syncing) return;
    bool on = adw_switch_row_get_active(ADW_SWITCH_ROW(blur_row));
    adw_action_row_set_subtitle(ADW_ACTION_ROW(blur_row), on ? "On · viewer-side" : "Off · viewer-side");
    if (core) core->set_blur(on);
}

void App::on_blur_strength_changed() {
    if (syncing) return;
    int pct = (int)std::lround(gtk_range_get_value(GTK_RANGE(blur_strength_scale)));
    pct = std::clamp(pct, 0, 100);
    char b[24];
    snprintf(b, sizeof(b), "%d%%", pct);
    set_label(blur_strength_label, b);
    if (core) core->set_blur_strength(pct);
}

void App::reset_blur_strength() {
    if (syncing) return;
    syncing = true;
    gtk_range_set_value(GTK_RANGE(blur_strength_scale), 50.0);
    syncing = false;
    set_label(blur_strength_label, "50%");
    if (core) core->set_blur_strength(50);
}

void App::on_mirror_changed() {
    if (syncing) return;
    bool on = adw_switch_row_get_active(ADW_SWITCH_ROW(mirror_row));
    adw_action_row_set_subtitle(ADW_ACTION_ROW(mirror_row), on ? "On · viewer-side" : "Off · viewer-side");
    if (core) core->set_mirror(on);
}

void App::on_lens_clicked(const std::string& key) {
    send_control("camera", key);
}

void App::on_rotation_clicked(int degrees) {
    send_control("rotate", std::to_string(degrees));
}

void App::save_snapshot() {
    if (core) core->save_snapshot();
}

void App::open_folder(const std::string& dir) {
    gchar* uri = g_filename_to_uri(dir.c_str(), nullptr, nullptr);
    if (!uri) { toast("Could not open folder"); return; }
    GError* err = nullptr;
    if (!g_app_info_launch_default_for_uri(uri, nullptr, &err)) {
        toast(std::string("Could not open folder: ") + (err ? err->message : "no handler"));
        if (err) g_error_free(err);
    }
    g_free(uri);
}

void App::restart_with_selected_ui() {
    if (!preferred_ui_row) return;
    guint idx = adw_combo_row_get_selected(ADW_COMBO_ROW(preferred_ui_row));
    const char* ui = idx == 2 ? "x11" : idx == 1 ? "qt" : "gtk";
    Core::set_preferred_ui(ui);
    char* exe = g_file_read_link("/proc/self/exe", nullptr);
    std::string launcher;
    if (exe) {
        std::string path(exe);
        g_free(exe);
        size_t a = path.rfind('/');
        size_t b = (a == std::string::npos) ? std::string::npos : path.rfind('/', a - 1);
        if (b != std::string::npos) launcher = path.substr(0, b) + "/pocketcam";
    }
    if (launcher.empty()) { toast("Could not locate the pocketcam launcher"); return; }
    std::string arg = std::string("--ui=") + ui;
    pid_t pid = fork();
    if (pid == 0) {
        execl(launcher.c_str(), launcher.c_str(), arg.c_str(), (char*)nullptr);
        _exit(127);
    }
    if (pid > 0) {
        gtk_window_close(GTK_WINDOW(window));
    } else {
        toast("Could not restart Lensport");
    }
}

void App::choose_snapshot_dir() {
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Choose snapshot folder");
    gtk_file_dialog_set_modal(dlg, TRUE);
    GFile* initial = g_file_new_for_path(snapshot_dir.c_str());
    gtk_file_dialog_set_initial_folder(dlg, initial);
    g_object_unref(initial);
    gtk_file_dialog_select_folder(dlg, GTK_WINDOW(window), nullptr,
        +[](GObject* source, GAsyncResult* result, gpointer p) {
            App* a = static_cast<App*>(p);
            a->on_snapshot_folder(source, result);
        }, this);
    g_object_unref(dlg);
}

void App::on_snapshot_folder(GObject* source, GAsyncResult* result) {
    GError* err = nullptr;
    GFile* folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, &err);
    if (!folder) { if (err) g_error_free(err); return; }
    char* path = g_file_get_path(folder);
    if (path && *path) {
        snapshot_dir = path;
        adw_action_row_set_subtitle(ADW_ACTION_ROW(snapshot_dir_row), stripped_home(snapshot_dir).c_str());
        set_label(bottom_dir, stripped_home(snapshot_dir));
        if (core) core->set_snapshot_dir(path);
    }
    g_free(path);
    g_object_unref(folder);
}

// ---- virtual camera
void App::refresh_vcam_row() {
    std::string sub = vcam_subtitle.empty() ? "v4l2loopback inactive" : vcam_subtitle;
    syncing = true;
    adw_switch_row_set_active(ADW_SWITCH_ROW(vcam_row), vcam_active);
    syncing = false;
    adw_action_row_set_subtitle(ADW_ACTION_ROW(vcam_row), sub.c_str());
    bool sens = streaming() || vcam_active;
    gtk_widget_set_sensitive(vcam_row, sens);
    gtk_widget_set_tooltip_text(vcam_row, sens ? nullptr : "Connect to the phone first");
    set_label(bottom_vcam, "Virtual cam: " + vcam_device + " (" + (vcam_active ? "active" : "inactive") + ")");
}

void App::on_vcam_toggled() {
    if (syncing) return;
    if (core) core->set_virtual_camera(adw_switch_row_get_active(ADW_SWITCH_ROW(vcam_row)));
}

// ---- viewport / global actions
void App::viewport_motion() {
    if (!streaming()) return;
    gtk_revealer_set_reveal_child(GTK_REVEALER(controls_revealer), TRUE);
    if (hide_controls_id) g_source_remove(hide_controls_id);
    hide_controls_id = g_timeout_add(2000, +[](gpointer p) -> gboolean {
        App* a = static_cast<App*>(p);
        a->hide_controls_id = 0;
        return a->hide_viewport_controls() ? G_SOURCE_REMOVE : G_SOURCE_REMOVE;
    }, this);
}

bool App::hide_viewport_controls() {
    gtk_revealer_set_reveal_child(GTK_REVEALER(controls_revealer), FALSE);
    return false;
}

void App::toggle_fullscreen() {
    if (!streaming()) return;
    if (gtk_window_is_fullscreen(GTK_WINDOW(window))) gtk_window_unfullscreen(GTK_WINDOW(window));
    else gtk_window_fullscreen(GTK_WINDOW(window));
}

void App::reset_fit() {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fit_toggle), FALSE);
    if (gtk_widget_get_sensitive(zoom_scale) && std::fabs(gtk_range_get_value(GTK_RANGE(zoom_scale)) - 1.0) > 0.05) reset_zoom();
}

void App::show_page(int index) {
    const char* pages[] = {"stream", "camera", "image", "output"};
    if (index < 0 || index > 3) return;
    inspector_page = index;
    adw_view_stack_set_visible_child_name(ADW_VIEW_STACK(inspector_stack), pages[index]);
    if (!adw_overlay_split_view_get_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view)))
        adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split_view), TRUE);
    save_settings();
}

void App::show_shortcuts() {
    if (!shortcuts_window) {
        shortcuts_window = GTK_WIDGET(g_object_new(GTK_TYPE_SHORTCUTS_WINDOW,
                                        "transient-for", window, "title", "Keyboard Shortcuts", nullptr));
        GtkShortcutsSection* section = GTK_SHORTCUTS_SECTION(g_object_new(
            GTK_TYPE_SHORTCUTS_SECTION, "section-name", "shortcuts", "visible", TRUE, nullptr));
        GtkShortcutsGroup* group = GTK_SHORTCUTS_GROUP(g_object_new(
            GTK_TYPE_SHORTCUTS_GROUP, "title", "General", nullptr));
        struct SC { const char* title; const char* accel; };
        const SC items[] = {
            {"Save snapshot", "<Primary>s"}, {"Connect", "<Primary>c"}, {"Disconnect", "<Primary>d"},
            {"Toggle fullscreen", "F11"}, {"Toggle inspector sidebar", "<Primary>b"},
            {"Toggle torch", "t"}, {"Switch lens", "l"},
            {"Stream inspector tab", "1"}, {"Camera inspector tab", "2"},
            {"Image inspector tab", "3"}, {"Output inspector tab", "4"},
            {"Keyboard shortcuts", "F1"},
        };
        for (const auto& it : items) {
            GtkShortcutsShortcut* sc = GTK_SHORTCUTS_SHORTCUT(g_object_new(
                GTK_TYPE_SHORTCUTS_SHORTCUT, "title", it.title, "accelerator", it.accel, nullptr));
            gtk_shortcuts_group_add_shortcut(group, sc);
        }
        gtk_shortcuts_section_add_group(section, group);
        gtk_shortcuts_window_add_section(GTK_SHORTCUTS_WINDOW(shortcuts_window), section);
    }
    gtk_window_present(GTK_WINDOW(shortcuts_window));
}

void App::show_about() {
    if (!about_window) {
        about_window = adw_about_window_new();
        g_object_set(about_window, "transient-for", window, nullptr);
        adw_about_window_set_application_name(ADW_ABOUT_WINDOW(about_window), "Lensport");
        adw_about_window_set_application_icon(ADW_ABOUT_WINDOW(about_window), I_BRAND);
        adw_about_window_set_version(ADW_ABOUT_WINDOW(about_window), "2.0");
        adw_about_window_set_developer_name(ADW_ABOUT_WINDOW(about_window), "Lensport");
        adw_about_window_set_comments(ADW_ABOUT_WINDOW(about_window),
            "Use an Android phone as a camera on Linux over USB, Wi-Fi or wired LAN. "
            "Native C++ GTK 4 + Libadwaita client. Icons: Hugeicons Free (MIT).");
    }
    gtk_window_present(GTK_WINDOW(about_window));
}

void App::cleanup() {
    if (shutting_down) return;
    shutting_down = true;
    save_settings();
    if (core) core->shutdown();
    for (guint* id : {&hide_controls_id, &brightness_debounce_id, &zoom_debounce_id}) {
        if (*id) { g_source_remove(*id); *id = 0; }
    }
}

// ---- shared core listener (called on the GTK main loop) ----
void App::on_core_state() {
    if (!core || shutting_down || !window) return;
    const CoreState& cs = core->state();
    State mapped = DISCONNECTED;
    if (cs.state == ConnState::Connecting) mapped = CONNECTING;
    else if (cs.state == ConnState::Streaming) mapped = STREAMING;
    else if (cs.state == ConnState::Degraded) mapped = DEGRADED;
    else if (cs.state == ConnState::Error) mapped = ERROR;
    state = mapped;
    active = cs.active;
    base_url = cs.base_url;
    token = cs.token;
    transport_hint = cs.transport_hint;
    status = cs.status;
    camera_ready = cs.camera_ready;
    latency_ms = cs.latency_ms;
    dropped_frames = cs.dropped_frames;
    bitrate_bps = cs.bitrate_bps;
    worker_frames = cs.worker_frames;
    vcam_active = cs.vcam_active;
    vcam_device_ready = cs.vcam_device_ready;
    vcam_device = cs.vcam_device;
    vcam_subtitle = cs.vcam_subtitle;
    snapshot_dir = cs.snapshot_dir;
    blur_enabled = cs.blur_enabled;
    degraded_reason = cs.degraded_reason;
    discovering = cs.discovering;
    saving_snapshot = cs.saving_snapshot;
    error_message = cs.error_message;
    has_frame = cs.has_frame;

    set_state(mapped, cs.error_message);
    if (!cs.page_status.empty() || mapped != STREAMING) set_page_status(cs.page_status);
    apply_status(status);
    if (mapped != STREAMING && mapped != DEGRADED && picture)
        gtk_picture_set_paintable(GTK_PICTURE(picture), nullptr);
    if (snapshot_dir_row)
        adw_action_row_set_subtitle(ADW_ACTION_ROW(snapshot_dir_row), stripped_home(snapshot_dir).c_str());
    if (bottom_dir) set_label(bottom_dir, stripped_home(snapshot_dir));
    if (blur_row) {
        syncing = true;
        adw_switch_row_set_active(ADW_SWITCH_ROW(blur_row), blur_enabled);
        syncing = false;
        adw_action_row_set_subtitle(ADW_ACTION_ROW(blur_row), blur_enabled ? "On · viewer-side" : "Off · viewer-side");
    }
    if (blur_strength_scale) {
        syncing = true;
        gtk_range_set_value(GTK_RANGE(blur_strength_scale), (double)cs.blur_strength);
        char b[24];
        snprintf(b, sizeof(b), "%d%%", cs.blur_strength);
        set_label(blur_strength_label, b);
        syncing = false;
    }
    if (blur_strength_box) gtk_widget_set_sensitive(blur_strength_box, cs.blur_enabled && streaming());
    if (mirror_row) {
        syncing = true;
        adw_switch_row_set_active(ADW_SWITCH_ROW(mirror_row), cs.mirror);
        syncing = false;
        adw_action_row_set_subtitle(ADW_ACTION_ROW(mirror_row), cs.mirror ? "On · viewer-side" : "Off · viewer-side");
    }
    refresh_connection_ui();
    refresh_banner();
    refresh_controls_state();
}

void App::on_core_frame(const std::shared_ptr<const Frame>& frame) {
    if (!frame || !picture || frame->rgba.empty()) return;
    GBytes* bytes = g_bytes_new(frame->rgba.data(), frame->rgba.size());
    GdkTexture* tex = gdk_memory_texture_new(frame->width, frame->height,
                                             GDK_MEMORY_R8G8B8A8, bytes, frame->width * 4);
    g_bytes_unref(bytes);
    if (tex) {
        gtk_picture_set_paintable(GTK_PICTURE(picture), GDK_PAINTABLE(tex));
        g_object_unref(tex);
    }
}

void App::on_core_toast(const std::string& title, const std::string& button_label,
                        const std::string& action, const std::string& arg) {
    if (action == "open_folder")
        toast(title, button_label, "win.open-snapshot-folder", g_variant_new_string(arg.c_str()));
    else
        toast(title, button_label.empty() ? "" : button_label);
}

void App::on_core_entries(const std::string& url, const std::string& token, bool set_url, bool set_token) {
    set_entries(set_url ? &url : nullptr, set_token ? &token : nullptr);
}

void App::on_core_vcam_details() { show_vcam_details(); }

// ============================================================================================
// Application entry
// ============================================================================================

static void on_activate(GtkApplication* app, gpointer) {
    App* a = static_cast<App*>(g_object_get_data(G_OBJECT(app), "app"));
    if (!a) {
        a = new App();
        g_object_set_data(G_OBJECT(app), "app", a);
    }
    if (!a->built) {
        a->built = true;
        a->gtk_app = app;
        a->build();
        if (getenv("POCKETCAM_DEBUG_BACKEND"))
            fprintf(stderr, "Lensport display backend: %s\n", gdk_display_get_name(gdk_display_get_default()));
    }
    gtk_window_present(GTK_WINDOW(a->window));
}

} // namespace


static const char* kDarkPaletteCss = R"CSS(
/* Lensport camera-tool dark hierarchy (explicit user-requested palette). */
@define-color accent_color #3584e4;
@define-color accent_bg_color #3584e4;
@define-color accent_fg_color #ffffff;
@define-color theme_selected_bg_color #3584e4;
@define-color theme_selected_fg_color #ffffff;
@define-color window_bg_color #1a1a1a;
@define-color window_fg_color #f2f2f2;
@define-color headerbar_bg_color #1a1a1a;
@define-color headerbar_fg_color #f2f2f2;
@define-color headerbar_border_color rgba(255,255,255,0.08);
@define-color headerbar_backdrop_color #1a1a1a;
@define-color headerbar_shade_color rgba(0,0,0,0.35);
@define-color headerbar_darker_shade_color rgba(0,0,0,0.45);
@define-color view_bg_color #0a0a0a;
@define-color view_fg_color #f2f2f2;
@define-color sidebar_bg_color #171717;
@define-color sidebar_fg_color #f2f2f2;
@define-color sidebar_backdrop_color #171717;
@define-color sidebar_shade_color rgba(0,0,0,0.35);
@define-color secondary_sidebar_bg_color #171717;
@define-color secondary_sidebar_fg_color #f2f2f2;
@define-color secondary_sidebar_backdrop_color #171717;
@define-color secondary_sidebar_shade_color rgba(0,0,0,0.35);
@define-color card_bg_color #232323;
@define-color card_fg_color #f2f2f2;
@define-color card_shade_color rgba(0,0,0,0.35);
@define-color dialog_bg_color #232323;
@define-color dialog_fg_color #f2f2f2;
@define-color popover_bg_color #242424;
@define-color popover_fg_color #f2f2f2;
@define-color popover_shade_color rgba(0,0,0,0.35);
@define-color thumbnail_bg_color #232323;
@define-color thumbnail_fg_color #f2f2f2;
@define-color shade_color rgba(0,0,0,0.35);
@define-color scrollbar_outline_color rgba(0,0,0,0.45);

window, window.background { background-color: #1a1a1a; color: #f2f2f2; }
headerbar { background-color: #1a1a1a; border-bottom: 1px solid rgba(255,255,255,0.08); box-shadow: none; }
headerbar windowcontrols button { background: none; border: none; box-shadow: none; min-width: 24px; min-height: 24px; padding: 4px; }
headerbar windowcontrols button:hover { background-color: rgba(255,255,255,0.10); }
headerbar windowcontrols button:active { background-color: rgba(255,255,255,0.16); }

stack.viewport, .viewport { background-color: #0a0a0a; color: #f2f2f2; }
.viewport picture { background-color: #0a0a0a; }
.inspector { background-color: #171717; border-left: 1px solid rgba(255,255,255,0.08); }
.inspector preferencespage, .inspector scrolledwindow, .inspector viewport { background-color: transparent; }

preferencesgroup list, preferencesgroup .boxed-list {
  background-color: #232323;
  border: 1px solid rgba(255,255,255,0.08);
  border-radius: 12px;
}
preferencesgroup list row, preferencesgroup .boxed-list row { background-color: transparent; }
preferencesgroup list row:hover, preferencesgroup .boxed-list row:hover { background-color: #2b2b2b; }
preferencesgroup list row:selected, preferencesgroup .boxed-list row:selected { background-color: #2b2b2b; }
preferencesgroup list row + row, preferencesgroup .boxed-list row + row { border-top: 1px solid rgba(255,255,255,0.08); }

popover > contents, popover.background > contents, popover.menu > contents {
  background-color: #242424;
  color: #f2f2f2;
  border: 1px solid rgba(255,255,255,0.08);
}
popover modelbutton:hover, popover menuitem:hover { background-color: #2b2b2b; }

.sidebar, .navigation-sidebar { background-color: #171717; }

label.dim-label, .dim-label { color: rgba(255,255,255,0.58); opacity: 1; }
.osd, .osd.toolbar {
  background-color: rgba(15,15,15,0.78);
  border: 1px solid rgba(255,255,255,0.10);
  border-radius: 16px;
  color: #f2f2f2;
}
.status-strip {
  background-color: #171717;
  border-top: 1px solid rgba(255,255,255,0.08);
  color: rgba(255,255,255,0.58);
}
.status-strip label { color: rgba(255,255,255,0.58); }
)CSS";

static void install_dark_palette() {
    GtkCssProvider* provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, kDarkPaletteCss);
    GdkDisplay* display = gdk_display_get_default();
    if (display) {
        gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider),
                                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    g_object_unref(provider);
}

int main(int argc, char** argv) {
    // Prefer native Wayland when launched directly (not only via ./pocketcam): crisp
    // fractional scaling in GTK 4.14+ instead of XWayland downscaling. Explicit GDK_BACKEND wins.
    if ((!getenv("GDK_BACKEND") || !*getenv("GDK_BACKEND")) && getenv("WAYLAND_DISPLAY") &&
        *getenv("WAYLAND_DISPLAY")) {
        setenv("GDK_BACKEND", "wayland", 0);
    }
    std::string initial_url;
    std::string initial_token;
    bool auto_connect = false;
    bool usb = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--url" && i + 1 < argc) initial_url = argv[++i];
        else if (arg == "--token" && i + 1 < argc) initial_token = argv[++i];
        else if (arg == "--usb") usb = true;
        else if (arg == "--connect") auto_connect = true;
        else if (arg == "--version") { printf("Lensport Linux (GTK) 2.0\n"); return 0; }
        else if (arg == "--help" || arg == "-h") {
            printf("Usage: pocketcam [--url ADDRESS] [--token CODE] [--usb] [--connect]\n"
                   "Native C++ GTK 4 + Libadwaita camera viewer and remote control.\n");
            return 0;
        }
    }
    std::string persistent_app_dir;
    {
        // Use a persistent GtkApplication so settings survive; keep app id standard.
    }
    // Libadwaita is designed against the stock Adwaita GTK theme. Selecting it avoids
    // distro themes (e.g. Breeze) replacing GtkWindowControls with filled circles or
    // altering toggle/button styles; light/dark switching still comes from AdwStyleManager.
    if (GtkSettings* settings = gtk_settings_get_default()) {
        g_object_set(settings, "gtk-theme-name", "Adwaita", nullptr);
        // GTK4 defaults to unhinted grayscale text; enable hinted font metrics so labels and
        // small captions stay crisp, matching the user's ~/.config/gtk-4.0/settings.ini tweak.
        g_object_set(settings, "gtk-hint-font-metrics", TRUE, nullptr);
    }
    // Init libadwaita before creating widgets.
    adw_init();
    AdwStyleManager* style = adw_style_manager_get_default();
    if (style) adw_style_manager_set_color_scheme(style, ADW_COLOR_SCHEME_FORCE_DARK);
    install_dark_palette();
    // Icon search path (Hugeicons bundled symbolic SVGs under linux/icons).
    std::string icon_path = icon_dir_from_exe();
    if (!icon_path.empty()) {
        GdkDisplay* display = gdk_display_get_default();
        if (display) gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(display), icon_path.c_str());
    }
    // Create app manually so initial connection fields are set before "activate".
    GtkApplication* app = GTK_APPLICATION(adw_application_new("com.pocketcam.Linux", G_APPLICATION_NON_UNIQUE));
    App* bootstrap = new App();
    bootstrap->initial_url = initial_url;
    bootstrap->initial_token = initial_token;
    bootstrap->token = initial_token.empty() ? read_cached_token() : initial_token;
    bootstrap->auto_connect = auto_connect || (!initial_url.empty() && !bootstrap->token.empty());
    bootstrap->usb = usb;
    if (!initial_url.empty()) bootstrap->initial_url = initial_url;
    g_object_set_data(G_OBJECT(app), "app", bootstrap);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), nullptr);
    int status = g_application_run(G_APPLICATION(app), 1, argv);
    g_object_unref(app);
    return status;
}
