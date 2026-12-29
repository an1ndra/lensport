// Lensport for Windows — native Win32 + GDI+ client.
// Cross-compile from Linux with Zig:
//   zig c++ -target x86_64-windows-gnu -O2 -std=c++17 windows/pocketcam_windows.cpp \
//     -o windows/pocketcam-windows.exe -mwindows -static \
//     -lws2_32 -lgdiplus -lole32 -luuid -lshlwapi -lcomctl32 -luxtheme -ldwmapi
// Shares the same phone HTTP/MJPEG API as the Linux GTK/Qt/X11 frontends.

#define UNICODE
#define _UNICODE
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <objidl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace Gdiplus;

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")

namespace {

// ---------- tiny UTF-8 / UTF-16 helpers ----------
std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
std::string get_text(HWND h) {
    int n = GetWindowTextLengthW(h);
    if (n <= 0) return "";
    std::wstring w((size_t)n + 1, L'\0');
    GetWindowTextW(h, w.data(), n + 1);
    w.resize((size_t)n);
    return narrow(w);
}
void set_text(HWND h, const std::string& s) {
    std::wstring w = widen(s);
    SetWindowTextW(h, w.c_str());
}

// ---------- URL / token / JSON / HTTP ----------
struct Url { bool ok = false; std::string host, base, error; int port = 8080; };
Url parse_url(std::string raw) {
    Url r;
    while (!raw.empty() && (unsigned char)raw.back() <= ' ') raw.pop_back();
    size_t a = 0; while (a < raw.size() && (unsigned char)raw[a] <= ' ') ++a;
    raw = raw.substr(a);
    if (raw.empty()) { r.error = "Enter the phone address (e.g. 192.168.1.42:8080)."; return r; }
    if (raw.find("://") == std::string::npos) raw = "http://" + raw;
    std::string low = raw.substr(0, 7);
    for (char& c : low) c = (char)tolower((unsigned char)c);
    if (low != "http://") { r.error = "The phone address must start with http://."; return r; }
    std::string rest = raw.substr(7);
    size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);
    size_t colon = rest.rfind(':');
    if (colon != std::string::npos && rest.find(':') == colon) {
        r.host = rest.substr(0, colon);
        try { r.port = std::stoi(rest.substr(colon + 1)); } catch (...) { r.error = "Invalid port."; return r; }
        if (r.port < 1 || r.port > 65535) { r.error = "Invalid port."; return r; }
    } else r.host = rest;
    if (r.host.empty()) { r.error = "Enter a phone address such as 192.168.1.42:8080."; return r; }
    r.ok = true;
    r.base = "http://" + r.host + ":" + std::to_string(r.port);
    return r;
}
bool normalize_token(std::string raw, std::string& out, std::string& err) {
    std::string t;
    for (unsigned char c : raw) if (c > ' ') t.push_back((char)toupper(c));
    if (t.empty()) { err = "Enter the pairing code shown in the Lensport app."; return false; }
    if (t.size() != 6) { err = "The pairing code is six letters and numbers long."; return false; }
    for (unsigned char c : t) if (!isalnum(c)) { err = "The pairing code should contain only letters and numbers."; return false; }
    out = t;
    return true;
}
std::string json_get_string(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
        if (i < json.size() && json[i] == ':') {
            ++i; while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
            if (i >= json.size() || json[i] != '"') return "";
            std::string out; ++i;
            while (i < json.size() && json[i] != '"') {
                if (json[i] == '\\' && i + 1 < json.size()) { ++i; char c = json[i]; out += (c == 'n' ? '\n' : c); }
                else out.push_back(json[i]);
                ++i;
            }
            return out;
        }
        pos += pat.size();
    }
    return "";
}
double json_get_number(const std::string& json, const std::string& key, double def = 0) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
        if (i < json.size() && json[i] == ':') {
            ++i; while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
            try { return std::stod(json.substr(i)); } catch (...) { return def; }
        }
        pos += pat.size();
    }
    return def;
}
bool json_get_bool(const std::string& json, const std::string& key, bool def = false) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
        if (i < json.size() && json[i] == ':') {
            ++i; while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
            return i < json.size() && json[i] == 't';
        }
        pos += pat.size();
    }
    return def;
}
std::vector<std::string> json_get_string_array(const std::string& json, const std::string& key) {
    std::vector<std::string> out;
    std::string pat = "\"" + key + "\"";
    size_t pos = json.find(pat);
    if (pos == std::string::npos) return out;
    pos = json.find('[', pos);
    if (pos == std::string::npos) return out;
    ++pos;
    while (pos < json.size()) {
        while (pos < json.size() && json[pos] != '"' && json[pos] != ']') ++pos;
        if (pos >= json.size() || json[pos] == ']') break;
        ++pos;
        std::string s;
        while (pos < json.size() && json[pos] != '"') {
            if (json[pos] == '\\' && pos + 1 < json.size()) { ++pos; s.push_back(json[pos]); }
            else s.push_back(json[pos]);
            ++pos;
        }
        if (pos < json.size()) ++pos;
        out.push_back(s);
    }
    return out;
}

bool http_request(const std::string& host, int port, const std::string& method, const std::string& path,
                  const std::string& token, int timeout_ms, std::string& body, int& code, std::string& err) {
    addrinfo hints{}; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        err = "unknown host"; return false;
    }
    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        DWORD tv = (DWORD)timeout_ms;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
        if (connect(sock, ai->ai_addr, (int)ai->ai_addrlen) == 0) break;
        closesocket(sock); sock = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (sock == INVALID_SOCKET) { err = "Could not reach the phone"; return false; }
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUser-Agent: PocketCam-Windows/1.0\r\nX-PocketCam-Token: " + token +
                      "\r\nAccept: */*\r\nConnection: close\r\n";
    if (method == "POST") req += "Content-Length: 0\r\n";
    req += "\r\n";
    send(sock, req.data(), (int)req.size(), 0);
    std::string resp; char buf[16384];
    long long clen = -1; size_t hend = std::string::npos;
    while (true) {
        int n = recv(sock, buf, sizeof(buf), 0);
        if (n > 0) {
            resp.append(buf, (size_t)n);
            if (hend == std::string::npos) {
                hend = resp.find("\r\n\r\n");
                if (hend != std::string::npos) {
                    std::string head = resp.substr(0, hend);
                    for (char& c : head) c = (char)tolower((unsigned char)c);
                    size_t p = head.find("content-length:");
                    if (p != std::string::npos) clen = strtoll(head.c_str() + p + 15, nullptr, 10);
                }
            }
            if (hend != std::string::npos && clen >= 0 && resp.size() >= hend + 4 + (size_t)clen) break;
        } else break;
    }
    closesocket(sock);
    if (hend == std::string::npos) { err = "Invalid response from phone"; return false; }
    std::string first = resp.substr(0, resp.find("\r\n"));
    size_t sp = first.find(' ');
    code = sp == std::string::npos ? 0 : atoi(first.c_str() + sp + 1);
    body = resp.substr(hend + 4);
    if (clen >= 0 && body.size() > (size_t)clen) body.resize((size_t)clen);
    return code > 0;
}

std::string config_dir() {
    const char* appdata = getenv("APPDATA");
    if (!appdata || !*appdata) return ".";
    std::string dir = std::string(appdata) + "\\PocketCam";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}
std::string token_file() { return config_dir() + "\\token"; }
std::string read_cached_token() {
    FILE* f = fopen(token_file().c_str(), "rb"); if (!f) return "";
    char b[32]{}; size_t n = fread(b, 1, sizeof(b) - 1, f); fclose(f);
    std::string t;
    for (size_t i = 0; i < n; ++i) if ((unsigned char)b[i] > ' ') t.push_back((char)toupper((unsigned char)b[i]));
    return t.size() == 6 ? t : "";
}
void write_cached_token(const std::string& t) {
    FILE* f = fopen(token_file().c_str(), "wb");
    if (f) { fwrite(t.data(), 1, t.size(), f); fclose(f); }
}
std::string snapshot_dir() {
    const char* up = getenv("USERPROFILE");
    std::string dir = (up && *up) ? (std::string(up) + "\\Pictures\\PocketCam") : "Pictures\\PocketCam";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

// ---------- UI globals ----------
enum {
    ID_URL = 100, ID_TOKEN, ID_DETECT, ID_CONNECT, ID_DISCONNECT, ID_STATUS = 110,
    ID_QUALITY, ID_FPS, ID_LENS, ID_TORCH, ID_FACE, ID_FOCUS, ID_LIGHTING,
    ID_ROTATION, ID_MIRROR, ID_BRIGHT, ID_BRIGHT_LBL, ID_ZOOM, ID_ZOOM_LBL,
    ID_VCAM_INFO, ID_COPY_URL, ID_SAVE, ID_OPEN_FOLDER, ID_TELEMETRY,
    WM_APP_FRAME = WM_APP + 1, WM_APP_STATUS = WM_APP + 2, WM_APP_MSG = WM_APP + 3
};
const wchar_t* kViewClass = L"PocketCamView";
const wchar_t* kMainClass = L"PocketCamMain";

struct Status {
    bool ready = false;
    bool cameraReady = false;
    bool torchAvailable = false, torch = false;
    bool faceAuto = true, faceAutoAvailable = false;
    bool autoFocusAvailable = false;
    std::string afState = "off", lighting = "auto";
    std::vector<std::string> lightingModes;
    double maxZoom = 1, zoomRatio = 1, fps = 0, exposureEv = 0, exposureMinEv = -2, exposureMaxEv = 2;
    int fpsLimit = 20, rotation = 0, faces = 0, width = 0, height = 0;
    long clients = 0;
    std::string quality = "medium", facing = "back", cameraKey = "back";
};

struct AppState {
    HWND main = nullptr, view = nullptr;
    HWND url = nullptr, token = nullptr, detect = nullptr, connect = nullptr, disconnect = nullptr, status = nullptr;
    HWND quality = nullptr, fps = nullptr, lens = nullptr, torch = nullptr, face = nullptr, focus = nullptr;
    HWND lighting = nullptr, rotation = nullptr, mirror = nullptr;
    HWND bright = nullptr, brightLbl = nullptr, zoom = nullptr, zoomLbl = nullptr;
    HWND telemetry = nullptr, vcamInfo = nullptr, copyUrl = nullptr, save = nullptr, openFolder = nullptr;
    HFONT font = nullptr, fontBold = nullptr, fontBig = nullptr, fontTitle = nullptr;
    HBRUSH darkBrush = nullptr, panelBrush = nullptr;
    std::atomic<bool> active{false};
    std::string baseUrl, host, tokenStr;
    int port = 8080;
    std::atomic<bool> updating{false};
    std::atomic<bool> statusInflight{false};
    Status st;
    std::string lastStatusJson;
    std::string lightingSig;
    // view
    std::mutex frameMutex;
    Bitmap* frame = nullptr;
    std::atomic<int> mirrorOn{0};
    std::atomic<int> rotationDeg{0};
    bool fitFill = false;
    // worker
    std::atomic<bool> stopVideo{false};
    std::thread videoThread;
    SOCKET videoSock = INVALID_SOCKET;
    std::mutex videoSockMutex;
    long long frameSeq = 0;
    long long lastFrameTick = 0;
    long cachedFrames = 0;
    std::string userSnapshotDir;
};
AppState* g = nullptr;

COLORREF C(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
void setFont(HWND h, HFONT f) { SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE); }

HWND makeButton(HWND parent, const wchar_t* text, int id) {
    HWND h = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    setFont(h, g->font);
    return h;
}
HWND makeCheck(HWND parent, const wchar_t* text, int id) {
    HWND h = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    setFont(h, g->font);
    return h;
}
HWND makeStatic(HWND parent, const wchar_t* text, bool bold = false) {
    HWND h = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                             0, 0, 10, 10, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    setFont(h, bold ? g->fontBold : g->font);
    return h;
}
HWND makeCombo(HWND parent, int id) {
    HWND h = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                             0, 0, 10, 160, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    setFont(h, g->font);
    return h;
}
void comboSet(HWND h, const std::vector<std::wstring>& items) {
    SendMessageW(h, CB_RESETCONTENT, 0, 0);
    for (auto& s : items) SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)s.c_str());
}
void postMsg(const std::string& text) {
    auto* copy = new std::string(text);
    PostMessageW(g->main, WM_APP_MSG, 0, (LPARAM)copy);
}

// ---------- status parsing/UI ----------
void parseStatus(const std::string& json, Status& s) {
    s.ready = true;
    s.cameraReady = json_get_bool(json, "cameraReady", false);
    s.torchAvailable = json_get_bool(json, "torchAvailable", false);
    s.torch = json_get_bool(json, "torch", false);
    s.faceAuto = json_get_bool(json, "faceAuto", true);
    s.faceAutoAvailable = json_get_bool(json, "faceAutoAvailable", false);
    s.autoFocusAvailable = json_get_bool(json, "autoFocusAvailable", false);
    s.maxZoom = json_get_number(json, "maxZoom", 1);
    s.zoomRatio = json_get_number(json, "zoomRatio", 1);
    s.fps = json_get_number(json, "fps", 0);
    s.fpsLimit = (int)json_get_number(json, "fpsLimit", 20);
    s.rotation = (int)json_get_number(json, "rotation", 0);
    s.faces = (int)json_get_number(json, "faces", 0);
    s.width = (int)json_get_number(json, "width", 0);
    s.height = (int)json_get_number(json, "height", 0);
    s.clients = (long)json_get_number(json, "clients", 0);
    s.exposureEv = json_get_number(json, "exposureEv", 0);
    s.exposureMinEv = json_get_number(json, "exposureMinEv", -2);
    s.exposureMaxEv = json_get_number(json, "exposureMaxEv", 2);
    s.quality = json_get_string(json, "quality");
    if (s.quality.empty()) s.quality = "medium";
    s.lighting = json_get_string(json, "lighting"); if (s.lighting.empty()) s.lighting = "auto";
    s.lightingModes = json_get_string_array(json, "lightingModes");
    s.afState = json_get_string(json, "afState"); if (s.afState.empty()) s.afState = "off";
    s.facing = json_get_string(json, "facing");
    s.cameraKey = json_get_string(json, "cameraKey"); if (s.cameraKey.empty()) s.cameraKey = "back";
}
std::string lightingLabel(std::string k) {
    if (k == "auto") return "Auto";
    if (k == "daylight") return "Daylight";
    if (k == "cloudy") return "Cloudy";
    if (k == "incandescent") return "Tungsten";
    if (k == "fluorescent") return "Fluorescent";
    if (k == "warm_fluorescent") return "Warm white";
    if (k == "twilight") return "Twilight";
    if (k == "shade") return "Shade";
    return k;
}
void sendControl(const std::string& action, const std::string& value = "") {
    if (!g->active.load()) return;
    std::string host = g->host, token = g->tokenStr; int port = g->port;
    std::thread([host, port, token, action, value]() {
        std::string path = "/control?action=" + action;
        if (!value.empty()) path += "&value=" + value;
        std::string body, err; int code = 0;
        if (http_request(host, port, "POST", path, token, 4000, body, code, err)) {
            if (code != 200) postMsg("Control rejected: " + json_get_string(body, "message"));
            PostMessageW(g->main, WM_APP_STATUS, 1, 0); // kick poll
        } else postMsg("Control failed: " + err);
    }).detach();
}
void refreshUi(const Status& s) {
    g->updating = true;
    std::string fps = s.fps > 0.05 ? std::to_string((int)std::lround(s.fps)) + " fps" : "-- fps";
    std::string res = s.width > 0 ? std::to_string(s.width) + "x" + std::to_string(s.height) : "--";
    std::string tele = fps + "  |  " + res + "  |  " + std::to_string(s.clients) + (s.clients == 1 ? " viewer" : " viewers");
    set_text(g->telemetry, tele);
    const char* qkeys[4] = {"low", "medium", "high", "ultra"};
    for (int i = 0; i < 4; ++i) if (s.quality == qkeys[i]) SendMessageW(g->quality, CB_SETCURSEL, i, 0);
    const int fvals[4] = {15, 20, 30, 60};
    int best = 1, bd = 999;
    for (int i = 0; i < 4; ++i) { int d = abs(fvals[i] - s.fpsLimit); if (d < bd) { bd = d; best = i; } }
    SendMessageW(g->fps, CB_SETCURSEL, best, 0);
    SendMessageW(g->torch, BM_SETCHECK, (s.torch && s.torchAvailable) ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(g->torch, g->active.load() && s.cameraReady && s.torchAvailable);
    SendMessageW(g->face, BM_SETCHECK, (s.faceAuto && s.faceAutoAvailable) ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(g->face, g->active.load() && s.cameraReady && s.faceAutoAvailable);
    EnableWindow(g->focus, g->active.load() && s.autoFocusAvailable);
    std::string sig; for (auto& m : s.lightingModes) sig += m + "|";
    if (sig != g->lightingSig && !s.lightingModes.empty()) {
        g->lightingSig = sig;
        SendMessageW(g->lighting, CB_RESETCONTENT, 0, 0);
        for (auto& m : s.lightingModes) SendMessageW(g->lighting, CB_ADDSTRING, 0, (LPARAM)widen(lightingLabel(m)).c_str());
        std::vector<std::wstring> items;
    }
    for (size_t i = 0; i < s.lightingModes.size(); ++i)
        if (s.lightingModes[i] == s.lighting) SendMessageW(g->lighting, CB_SETCURSEL, i, 0);
    EnableWindow(g->lighting, g->active.load() && s.cameraReady && !s.lightingModes.empty());
    int rotIdx = ((s.rotation % 360) + 360) % 360; rotIdx = rotIdx == 270 ? 3 : rotIdx == 180 ? 2 : rotIdx == 90 ? 1 : 0;
    SendMessageW(g->rotation, CB_SETCURSEL, rotIdx, 0);
    double minEv = s.exposureMinEv != 0 ? s.exposureMinEv : -2, maxEv = s.exposureMaxEv != 0 ? s.exposureMaxEv : 2;
    SendMessageW(g->bright, TBM_SETRANGE, TRUE, MAKELONG((int)lround(minEv * 100), (int)lround(maxEv * 100)));
    SendMessageW(g->bright, TBM_SETPOS, TRUE, (int)lround(s.exposureEv * 100));
    char evb[32]; snprintf(evb, sizeof(evb), "%+.1f EV", s.exposureEv);
    set_text(g->brightLbl, evb);
    EnableWindow(g->bright, g->active.load() && s.cameraReady);
    double maxZ = s.maxZoom > 1 ? s.maxZoom : 1;
    SendMessageW(g->zoom, TBM_SETRANGE, TRUE, MAKELONG(10, (int)lround(maxZ * 10)));
    SendMessageW(g->zoom, TBM_SETPOS, TRUE, (int)lround(s.zoomRatio * 10));
    char zb[32]; snprintf(zb, sizeof(zb), "%.1f×", s.zoomRatio);
    set_text(g->zoomLbl, zb);
    EnableWindow(g->zoom, g->active.load() && s.cameraReady && maxZ > 1.001);
    bool stream = g->active.load() && s.cameraReady;
    EnableWindow(g->detect, !g->active.load());
    EnableWindow(g->connect, !g->active.load());
    EnableWindow(g->disconnect, g->active.load());
    EnableWindow(g->quality, stream);
    EnableWindow(g->fps, stream);
    EnableWindow(g->lens, stream);
    EnableWindow(g->rotation, stream);
    EnableWindow(g->save, stream);
    std::string health = g->active.load() ? (fps + "  |  " + res + "  |  " + std::to_string(s.faces) + " faces") : "Offline";
    std::string vcam = "Virtual camera: use OBS Media Source -> " +
                       (g->baseUrl.empty() ? std::string("(connect first)") : g->baseUrl + "/video?token=" + g->tokenStr);
    set_text(g->vcamInfo, vcam);
    g->updating = false;
}

void pollStatusOnce() {
    if (!g->active.load() || g->statusInflight.exchange(true)) return;
    std::string host = g->host, token = g->tokenStr; int port = g->port;
    std::thread([host, port, token]() {
        std::string body, err; int code = 0;
        if (http_request(host, port, "GET", "/status", token, 3000, body, code, err) && code == 200) {
            auto* copy = new std::string(body);
            PostMessageW(g->main, WM_APP_STATUS, 2, (LPARAM)copy);
        } else {
            PostMessageW(g->main, WM_APP_STATUS, 3, 0);
        }
        g->statusInflight = false;
    }).detach();
}

// ---------- MJPEG video worker ----------
void stopVideo();
void startVideo(const std::string& host, int port, const std::string& token);
void videoWorker(std::string host, int port, std::string token) {
    addrinfo hints{}; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        postMsg("Could not resolve phone address"); return;
    }
    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        DWORD tv = 6000; setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
        if (connect(sock, ai->ai_addr, (int)ai->ai_addrlen) == 0) break;
        closesocket(sock); sock = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (sock == INVALID_SOCKET) { postMsg("Could not reach phone video stream"); return; }
    { std::lock_guard<std::mutex> lk(g->videoSockMutex); g->videoSock = sock; }
    std::string req = "GET /video HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nX-PocketCam-Token: " + token +
                      "\r\nAccept: multipart/x-mixed-replace\r\nUser-Agent: PocketCam-Windows/1.0\r\nConnection: close\r\n\r\n";
    send(sock, req.data(), (int)req.size(), 0);
    std::string buf; char rbuf[32768];
    size_t hend = std::string::npos; int code = 0;
    while (!g->stopVideo.load() && hend == std::string::npos) {
        int n = recv(sock, rbuf, sizeof(rbuf), 0);
        if (n <= 0) break;
        buf.append(rbuf, (size_t)n);
        hend = buf.find("\r\n\r\n");
        if (buf.size() > 131072 && hend == std::string::npos) break;
    }
    if (hend == std::string::npos) { closesocket(sock); if (!g->stopVideo.load()) postMsg("Video stream ended"); return; }
    std::string first = buf.substr(0, buf.find("\r\n")); size_t sp = first.find(' ');
    if (sp != std::string::npos) code = atoi(first.c_str() + sp + 1);
    if (code != 200) { closesocket(sock); postMsg("Video stream rejected (HTTP " + std::to_string(code) + ")"); return; }
    buf.erase(0, hend + 4);
    while (!g->stopVideo.load()) {
        bool progress = true;
        while (progress) {
            progress = false;
            size_t he = buf.find("\r\n\r\n");
            if (he == std::string::npos) break;
            std::string header = buf.substr(0, he);
            if (header.rfind("--frame", 0) != 0) { buf.erase(0, he + 4); progress = true; continue; }
            long long len = -1;
            std::string low = header; for (char& c : low) c = (char)tolower((unsigned char)c);
            size_t cp = low.find("content-length:");
            if (cp != std::string::npos) len = strtoll(low.c_str() + cp + 15, nullptr, 10);
            size_t bs = he + 4, be = 0;
            if (len > 0) { be = bs + (size_t)len; if (buf.size() < be) break; }
            else { size_t eoi = buf.find("\xff\xd9", bs); if (eoi == std::string::npos) break; be = eoi + 2; }
            std::string jpg = buf.substr(bs, be - bs);
            buf.erase(0, be); if (buf.rfind("\r\n", 0) == 0) buf.erase(0, 2);
            // decode with GDI+ via memory stream
            HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, jpg.size());
            if (!mem) continue;
            void* p = GlobalLock(mem); if (p) { memcpy(p, jpg.data(), jpg.size()); GlobalUnlock(mem); }
            IStream* stream = nullptr;
            if (SUCCEEDED(CreateStreamOnHGlobal(mem, TRUE, &stream)) && stream) {
                Bitmap* bmp = Bitmap::FromStream(stream);
                stream->Release();
                if (bmp && bmp->GetLastStatus() == Ok) {
                    g->frameSeq++;
                    PostMessageW(g->main, WM_APP_FRAME, 0, (LPARAM)bmp);
                } else delete bmp;
            }
            progress = true;
        }
        int n = recv(sock, rbuf, sizeof(rbuf), 0);
        if (n > 0) buf.append(rbuf, (size_t)n);
        else if (n == 0) break;
        else if (WSAGetLastError() != WSAETIMEDOUT && WSAGetLastError() != WSAEWOULDBLOCK) break;
    }
    closesocket(sock);
    { std::lock_guard<std::mutex> lk(g->videoSockMutex); if (g->videoSock == sock) g->videoSock = INVALID_SOCKET; }
    if (!g->stopVideo.load()) PostMessageW(g->main, WM_APP_MSG, 0, (LPARAM)new std::string("Video stream disconnected"));
}
void startVideo(const std::string& host, int port, const std::string& token) {
    stopVideo();
    g->stopVideo.store(false);
    g->videoThread = std::thread(videoWorker, host, port, token);
}
void stopVideo() {
    g->stopVideo.store(true);
    { std::lock_guard<std::mutex> lk(g->videoSockMutex); if (g->videoSock != INVALID_SOCKET) shutdown(g->videoSock, SD_BOTH); }
    if (g->videoThread.joinable()) g->videoThread.join();
}
void startSession(const std::string& urlText, const std::string& tokenText, bool notify = true) {
    Url u = parse_url(urlText);
    if (!u.ok) { if (notify) postMsg(u.error); return; }
    std::string tok, err;
    if (!normalize_token(tokenText, tok, err)) { if (notify) postMsg(err); return; }
    stopVideo();
    // validate with one status request on a short worker, then start
    std::thread([u, tok]() {
        std::string body, err; int code = 0;
        if (!http_request(u.host, u.port, "GET", "/status", tok, 4000, body, code, err) || code != 200) {
            postMsg("Connect failed: " + (code == 401 ? "pairing code rejected" : (err.empty() ? "HTTP " + std::to_string(code) : err)));
            return;
        }
        g->baseUrl = u.base; g->host = u.host; g->port = u.port; g->tokenStr = tok;
        g->active.store(true);
        write_cached_token(tok);
        auto* b = new std::string(body);
        PostMessageW(g->main, WM_APP_STATUS, 2, (LPARAM)b);
        PostMessageW(g->main, WM_APP_MSG, 10, 0); // connected -> start video
    }).detach();
}
void disconnectSession() {
    stopVideo();
    g->active.store(false);
    { std::lock_guard<std::mutex> lk(g->frameMutex); delete g->frame; g->frame = nullptr; }
    if (g->view) InvalidateRect(g->view, nullptr, FALSE);
    postMsg("Disconnected");
    PostMessageW(g->main, WM_APP_STATUS, 4, 0);
}
void detectPhone() {
    postMsg("Detecting Lensport over USB / LAN...");
    std::thread([]() {
        std::string foundUrl;
        // USB via adb forward
        FILE* p = _popen("adb devices -l 2>nul", "r");
        if (p) {
            char line[512]; bool hasUsb = false;
            while (fgets(line, sizeof(line), p)) if (strstr(line, " usb:") && strstr(line, "device")) hasUsb = true;
            _pclose(p);
            if (hasUsb) {
                if (system("adb forward tcp:18080 tcp:8080 >nul 2>&1") == 0) {
                    std::string body, err; int code = 0;
                    if (http_request("127.0.0.1", 18080, "GET", "/status", read_cached_token(), 1200, body, code, err) && code == 200)
                        foundUrl = "http://127.0.0.1:18080";
                }
            }
        }
        if (foundUrl.empty()) {
            // UDP broadcast discovery on 47777
            SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s != INVALID_SOCKET) {
                BOOL yes = TRUE; setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes));
                DWORD tv = 1500; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
                sockaddr_in to{}; to.sin_family = AF_INET; to.sin_port = htons(47777); to.sin_addr.s_addr = INADDR_BROADCAST;
                const char* msg = "POCKETCAM_DISCOVER_V1";
                sendto(s, msg, (int)strlen(msg), 0, (sockaddr*)&to, sizeof(to));
                char buf[1024]; sockaddr_in from{}; int fl = sizeof(from);
                int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
                if (n > 0) {
                    buf[n] = 0; std::string reply(buf, (size_t)n);
                    if (json_get_string(reply, "app") == "Lensport") {
                        int port = (int)json_get_number(reply, "port", 8080);
                        char ip[64]{}; inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                        foundUrl = "http://" + std::string(ip) + ":" + std::to_string(port);
                    }
                }
                closesocket(s);
            }
        }
        if (!foundUrl.empty()) {
            auto* copy = new std::string(foundUrl);
            PostMessageW(g->main, WM_APP_MSG, 11, (LPARAM)copy);
        } else postMsg("No Lensport found. Start streaming on the phone (USB or same Wi-Fi).");
    }).detach();
}

// ---------- viewport paint ----------
LRESULT CALLBACK viewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            RECT full{0, 0, rc.right, rc.bottom};
            HBRUSH bg = CreateSolidBrush(C(0x0a0a0a)); FillRect(mem, &full, bg); DeleteObject(bg);
            {
                std::lock_guard<std::mutex> lk(g->frameMutex);
                if (g->frame) {
                    Graphics gr(mem);
                    gr.SetInterpolationMode(InterpolationModeHighQualityBicubic);
                    gr.SetPixelOffsetMode(PixelOffsetModeHighQuality);
                    int iw = g->frame->GetWidth(), ih = g->frame->GetHeight();
                    int rot = g->rotationDeg.load();
                    bool swap = (rot == 90 || rot == 270);
                    double dw = swap ? ih : iw, dh = swap ? iw : ih;
                    double sx = (double)rc.right / dw, sy = (double)rc.bottom / dh;
                    double scale = std::min(sx, sy);
                    float fitW = (float)(dw * scale), fitH = (float)(dh * scale);
                    float cx = rc.right * 0.5f, cy = rc.bottom * 0.5f;
                    gr.TranslateTransform(cx, cy);
                    gr.RotateTransform((float)rot);
                    if (g->mirrorOn.load()) gr.ScaleTransform(-1.f, 1.f);
                    float uw = swap ? fitH : fitW, uh = swap ? fitW : fitH;
                    gr.DrawImage(g->frame, (int)(-uw / 2), (int)(-uh / 2), (int)uw, (int)uh);
                }
            }
            // OSD chip top-left
            {
                Graphics gr(mem);
                std::lock_guard<std::mutex> lk(g->frameMutex);
                bool live = g->frame != nullptr;
                std::string osd = std::string("● ") + (live ? "LIVE" : "OFFLINE");
                if (g->st.ready && live) {
                    char b[160]; snprintf(b, sizeof(b), "  %d fps  %dx%d  %ld Viewers", (int)lround(g->st.fps), g->st.width, g->st.height, g->st.clients);
                    osd += b;
                }
                FontFamily ff(L"Segoe UI"); Font f(&ff, 18, FontStyleRegular, UnitPixel);
                RectF measure; gr.MeasureString(widen(osd).c_str(), -1, &f, PointF(0, 0), &measure);
                RectF pill(12, 12, measure.Width + 24, 34);
                SolidBrush pillBg(Color(200, 15, 15, 15));
                GraphicsPath path;
                const float r = 12.0f;
                path.AddArc(REAL(12), REAL(12), REAL(2 * r), REAL(2 * r), REAL(180), REAL(90));
                path.AddArc(REAL(12 + pill.Width - 2 * r), REAL(12), REAL(2 * r), REAL(2 * r), REAL(270), REAL(90));
                path.AddArc(REAL(12 + pill.Width - 2 * r), REAL(12 + 34 - 2 * r), REAL(2 * r), REAL(2 * r), REAL(0), REAL(90));
                path.AddArc(REAL(12), REAL(12 + 34 - 2 * r), REAL(2 * r), REAL(2 * r), REAL(90), REAL(90));
                path.CloseFigure();
                gr.FillPath(&pillBg, &path);
                SolidBrush white(Color(255, 242, 242, 242));
                gr.DrawString(widen(osd).c_str(), -1, &f, PointF(24, 19), &white);
            }
            BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: SetFocus(hwnd); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK mainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g->main = hwnd;
            g->url = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"http://192.168.1.42:8080", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, (HMENU)ID_URL, GetModuleHandleW(nullptr), nullptr);
            g->token = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", widen(read_cached_token()).c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_UPPERCASE, 0, 0, 10, 10, hwnd, (HMENU)ID_TOKEN, GetModuleHandleW(nullptr), nullptr);
            g->detect = makeButton(hwnd, L"Detect", ID_DETECT);
            g->connect = makeButton(hwnd, L"Connect", ID_CONNECT);
            g->disconnect = makeButton(hwnd, L"Disconnect", ID_DISCONNECT);
            g->status = makeStatic(hwnd, L"Enter the phone address and pairing code, then Connect.");

            g->telemetry = makeStatic(hwnd, L"Offline");
            g->quality = makeCombo(hwnd, ID_QUALITY); comboSet(g->quality, {L"480p", L"720p", L"1080p", L"4K"});
            g->fps = makeCombo(hwnd, ID_FPS); comboSet(g->fps, {L"15 fps", L"20 fps", L"30 fps", L"60 fps"});
            g->lens = makeButton(hwnd, L"Switch lens", ID_LENS);
            g->torch = makeCheck(hwnd, L"Torch", ID_TORCH);
            g->face = makeCheck(hwnd, L"Face auto", ID_FACE);
            g->focus = makeButton(hwnd, L"Focus now", ID_FOCUS);
            g->lighting = makeCombo(hwnd, ID_LIGHTING);
            g->rotation = makeCombo(hwnd, ID_ROTATION); comboSet(g->rotation, {L"0°", L"90°", L"180°", L"270°"});
            g->mirror = makeCheck(hwnd, L"Mirror video", ID_MIRROR);
            g->brightLbl = makeStatic(hwnd, L"+0.0 EV");
            g->bright = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 0, 10, 28, hwnd, (HMENU)ID_BRIGHT, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g->bright, TBM_SETRANGE, TRUE, MAKELONG(-200, 200));
            g->zoomLbl = makeStatic(hwnd, L"1.0×");
            g->zoom = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 0, 10, 28, hwnd, (HMENU)ID_ZOOM, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g->zoom, TBM_SETRANGE, TRUE, MAKELONG(10, 100));
            SendMessageW(g->zoom, TBM_SETPOS, TRUE, 10);
            g->vcamInfo = makeStatic(hwnd, L"Virtual camera: use OBS Media Source with the stream URL.");
            g->copyUrl = makeButton(hwnd, L"Copy stream URL (OBS)", ID_COPY_URL);
            g->save = makeButton(hwnd, L"Save snapshot", ID_SAVE);
            g->openFolder = makeButton(hwnd, L"Open snapshot folder", ID_OPEN_FOLDER);
            setFont(g->telemetry, g->fontBig);

            WNDCLASSW vc{}; vc.lpfnWndProc = viewProc; vc.hInstance = GetModuleHandleW(nullptr); vc.lpszClassName = kViewClass;
            vc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&vc);
            g->view = CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
            SetTimer(hwnd, 1, 1000, nullptr);
            if (!read_cached_token().empty()) {
                // Attempt cached-token connect with current URL field.
                SetTimer(hwnd, 2, 800, nullptr);
            }
            return 0;
        }
        case WM_SIZE: {
            int W = LOWORD(lp), H = HIWORD(lp);
            MoveWindow(g->url, 90, 12, std::max(140, W / 3), 26, TRUE);
            MoveWindow(g->token, 90 + std::max(140, W / 3) + 8, 12, 86, 26, TRUE);
            int bx = 90 + std::max(140, W / 3) + 102;
            MoveWindow(g->detect, bx, 11, 70, 28, TRUE);
            MoveWindow(g->connect, bx + 76, 11, 76, 28, TRUE);
            MoveWindow(g->disconnect, bx + 158, 11, 90, 28, TRUE);
            int sideW = 340, header = 52, bottom = 28;
            int vx = 10, vy = header, vw = std::max(300, W - sideW - 10), vh = std::max(200, H - header - bottom - 10);
            MoveWindow(g->view, vx, vy, vw, vh, TRUE);
            int sx = W - sideW, y = header;
            auto place = [&](HWND h, int dy, int hh = 24) { MoveWindow(h, sx, y, sideW - 10, hh, TRUE); y += dy; };
            place(g->telemetry, 42, 32);
            place(g->quality, 34); place(g->fps, 44);
            place(g->lens, 38); place(g->torch, 26); place(g->face, 26); place(g->focus, 36); place(g->lighting, 38);
            place(g->rotation, 44); place(g->mirror, 28);
            MoveWindow(g->brightLbl, sx, y, 120, 22, TRUE); y += 22;
            place(g->bright, 36);
            MoveWindow(g->zoomLbl, sx, y, 120, 22, TRUE); y += 22;
            place(g->zoom, 40);
            MoveWindow(g->save, sx, y, (sideW - 16) / 2, 32, TRUE);
            MoveWindow(g->openFolder, sx + (sideW - 16) / 2 + 6, y, (sideW - 16) / 2, 32, TRUE); y += 42;
            place(g->copyUrl, 34);
            MoveWindow(g->vcamInfo, sx, y, sideW - 10, 40, TRUE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mm = (MINMAXINFO*)lp; mm->ptMinTrackSize = {940, 620}; return 0;
        }
        case WM_TIMER:
            if (wp == 1) { if (g->active.load()) pollStatusOnce(); }
            else if (wp == 2) { KillTimer(hwnd, 2); startSession(get_text(g->url), get_text(g->token)); }
            return 0;
        case WM_APP_FRAME: {
            auto* bmp = (Bitmap*)lp;
            {
                std::lock_guard<std::mutex> lk(g->frameMutex);
                delete g->frame; g->frame = bmp;
            }
            InvalidateRect(g->view, nullptr, FALSE);
            return 0;
        }
        case WM_APP_STATUS: {
            if (wp == 2) {
                auto* json = (std::string*)lp;
                parseStatus(*json, g->st);
                delete json;
                refreshUi(g->st);
                set_text(g->status, g->active.load() ? ("Connected to " + g->baseUrl).c_str() : "Connected");
            } else if (wp == 1) {
                pollStatusOnce();
            } else if (wp == 3 || wp == 4) {
                refreshUi(Status{});
                if (wp == 3) postMsg("Status poll failed");
            }
            return 0;
        }
        case WM_APP_MSG: {
            if (wp == 10) {
                set_text(g->status, "Connected to " + g->baseUrl);
                startVideo(g->host, g->port, g->tokenStr);
                pollStatusOnce();
            } else if (wp == 11) {
                auto* url = (std::string*)lp;
                set_text(g->url, *url);
                postMsg("Found Lensport at " + *url);
                if (!read_cached_token().empty()) startSession(*url, read_cached_token(), true);
                delete url;
            } else if (lp) {
                auto* s = (std::string*)lp;
                set_text(g->status, *s);
                delete s;
            }
            return 0;
        }
        case WM_HSCROLL: {
            if (g->updating.load()) return 0;
            HWND ctl = (HWND)lp;
            if (ctl == g->bright) {
                int v = (int)SendMessageW(g->bright, TBM_GETPOS, 0, 0);
                char b[32]; snprintf(b, sizeof(b), "%+.1f EV", v / 100.0);
                set_text(g->brightLbl, b);
                double maxEv = g->st.exposureMaxEv > 0 ? g->st.exposureMaxEv : 2.0;
                double minEv = g->st.exposureMinEv < 0 ? g->st.exposureMinEv : -2.0;
                double ev = v / 100.0;
                double norm = ev >= 0 ? ev / maxEv : ev / fabs(minEv);
                char nb[24]; snprintf(nb, sizeof(nb), "%.3f", norm);
                sendControl("brightness", nb);
            } else if (ctl == g->zoom) {
                int v = (int)SendMessageW(g->zoom, TBM_GETPOS, 0, 0);
                double ratio = v / 10.0;
                char b[32]; snprintf(b, sizeof(b), "%.1f×", ratio);
                set_text(g->zoomLbl, b);
                double maxZ = g->st.maxZoom > 1 ? g->st.maxZoom : 1.0;
                double norm = maxZ > 1.001 ? std::clamp((ratio - 1.0) / (maxZ - 1.0), 0.0, 1.0) : 0.0;
                char nb[24]; snprintf(nb, sizeof(nb), "%.3f", norm);
                sendControl("zoom", nb);
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (g->updating.load() && (id == ID_TORCH || id == ID_FACE || id == ID_MIRROR)) return 0;
            switch (id) {
                case ID_DETECT: detectPhone(); break;
                case ID_CONNECT: startSession(get_text(g->url), get_text(g->token), true); break;
                case ID_DISCONNECT: disconnectSession(); break;
                case ID_QUALITY: {
                    const char* q[4] = {"low", "medium", "high", "ultra"};
                    int i = (int)SendMessageW(g->quality, CB_GETCURSEL, 0, 0);
                    if (i >= 0 && i < 4) sendControl("quality", q[i]);
                    break;
                }
                case ID_FPS: {
                    const int f[4] = {15, 20, 30, 60};
                    int i = (int)SendMessageW(g->fps, CB_GETCURSEL, 0, 0);
                    if (i >= 0 && i < 4) sendControl("fps", std::to_string(f[i]));
                    break;
                }
                case ID_LENS: sendControl("camera", "switch"); break;
                case ID_TORCH: sendControl("torch", SendMessageW(g->torch, BM_GETCHECK, 0, 0) == BST_CHECKED ? "on" : "off"); break;
                case ID_FACE: sendControl("face", SendMessageW(g->face, BM_GETCHECK, 0, 0) == BST_CHECKED ? "on" : "off"); break;
                case ID_FOCUS: sendControl("focus", "trigger"); break;
                case ID_LIGHTING: {
                    int i = (int)SendMessageW(g->lighting, CB_GETCURSEL, 0, 0);
                    if (i >= 0 && i < (int)g->st.lightingModes.size()) sendControl("lighting", g->st.lightingModes[i]);
                    break;
                }
                case ID_ROTATION: {
                    const int d[4] = {0, 90, 180, 270};
                    int i = (int)SendMessageW(g->rotation, CB_GETCURSEL, 0, 0);
                    if (i >= 0 && i < 4) { g->rotationDeg.store(d[i]); sendControl("rotate", std::to_string(d[i])); InvalidateRect(g->view, nullptr, FALSE); }
                    break;
                }
                case ID_MIRROR:
                    g->mirrorOn.store(SendMessageW(g->mirror, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0);
                    InvalidateRect(g->view, nullptr, FALSE);
                    break;
                case ID_COPY_URL: {
                    if (!g->active.load()) { postMsg("Connect first"); break; }
                    std::string url = g->baseUrl + "/video?token=" + g->tokenStr;
                    if (OpenClipboard(hwnd)) {
                        EmptyClipboard(); HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (url.size() + 1));
                        if (mem) { memcpy(GlobalLock(mem), url.c_str(), url.size() + 1); GlobalUnlock(mem); SetClipboardData(CF_TEXT, mem); }
                        CloseClipboard();
                    }
                    postMsg("Stream URL copied");
                    break;
                }
                case ID_SAVE: {
                    if (!g->active.load()) break;
                    std::string host = g->host, token = g->tokenStr, dir = g->userSnapshotDir.empty() ? snapshot_dir() : g->userSnapshotDir;
                    int port = g->port;
                    postMsg("Saving snapshot...");
                    std::thread([host, port, token, dir]() {
                        std::string body, err; int code = 0;
                        if (!http_request(host, port, "GET", "/snapshot", token, 10000, body, code, err) || code != 200) {
                            postMsg("Snapshot failed: " + (err.empty() ? json_get_string(body, "message") : err)); return;
                        }
                        CreateDirectoryA(dir.c_str(), nullptr);
                        time_t t = time(nullptr); tm lt{}; localtime_s(&lt, &t);
                        char name[64]; strftime(name, sizeof(name), "snapshot_%Y-%m-%d_%H-%M-%S.jpg", &lt);
                        std::string path = dir + "\\" + name;
                        FILE* f = fopen(path.c_str(), "wb");
                        if (!f) { postMsg("Snapshot failed: cannot write file"); return; }
                        fwrite(body.data(), 1, body.size(), f); fclose(f);
                        postMsg("Snapshot saved to " + path);
                    }).detach();
                    break;
                }
                case ID_OPEN_FOLDER: {
                    std::string dir = g->userSnapshotDir.empty() ? snapshot_dir() : g->userSnapshotDir;
                    ShellExecuteW(hwnd, L"open", widen(dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                }
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, C(0xf2f2f2));
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)g->panelBrush;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, C(0xf2f2f2)); SetBkColor(dc, C(0x232323));
            return (LRESULT)g->darkBrush;
        }
        case WM_DESTROY:
            stopVideo(); KillTimer(hwnd, 1);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    GdiplusStartupInput gsi; ULONG_PTR gdiToken = 0;
    GdiplusStartup(&gdiToken, &gsi, nullptr);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    g = new AppState();
    g->font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g->fontBold = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g->fontBig = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g->fontTitle = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g->darkBrush = CreateSolidBrush(C(0x232323));
    g->panelBrush = CreateSolidBrush(C(0x171717));

    WNDCLASSW wc{}; wc.lpfnWndProc = mainProc; wc.hInstance = inst; wc.lpszClassName = kMainClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(C(0x171717));
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, kMainClass, L"Lensport", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1180, 760,
                                nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE
    SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
    // Window icon from pocketcam.ico beside the exe
    wchar_t exePath[MAX_PATH]{}; GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir(exePath); size_t sl = dir.find_last_of(L"\\/"); if (sl != std::wstring::npos) dir.resize(sl);
    std::wstring ico = dir + L"\\pocketcam.ico";
    HICON hIcon = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (hIcon) { SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIcon); SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIcon); }
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    GdiplusShutdown(gdiToken);
    WSACleanup();
    return 0;
}
