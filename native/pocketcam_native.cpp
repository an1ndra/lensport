// Lensport Native — low-RAM Linux viewer/controller in C++17.
// Dependencies: libX11, libXft (Xft/Xrender/fontconfig/freetype), libjpeg, pthread.
// Build: make -C native

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <jpeglib.h>

#include <arpa/inet.h>
#include <cctype>
#include <csetjmp>
#include <fcntl.h>
#include <ifaddrs.h>
#include <iterator>
#include <net/if.h>
#include <setjmp.h>
#include <sys/time.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_run{true};

void on_signal(int) { g_run.store(false); }

long long now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

std::string trim(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

std::string url_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((char)c);
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// URL / token / tiny JSON helpers
// ---------------------------------------------------------------------------------------------

struct ParsedUrl {
    bool ok = false;
    std::string host;
    int port = 8080;
    std::string base;
    std::string error;
};

ParsedUrl parse_base_url(std::string raw) {
    ParsedUrl r;
    raw = trim(raw);
    if (raw.empty()) {
        r.error = "Enter the phone address shown in the Lensport app.";
        return r;
    }
    if (raw.find("://") == std::string::npos) raw = "http://" + raw;
    if (lower(raw.substr(0, 7)) != "http://") {
        r.error = "The phone address must start with http://.";
        return r;
    }
    std::string rest = raw.substr(7);
    size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);
    if (rest.empty()) {
        r.error = "Enter a phone address such as 192.168.1.42:8080.";
        return r;
    }
    std::string host;
    int port = 8080;
    bool ipv6 = false;
    if (rest[0] == '[') {
        size_t close = rest.find(']');
        if (close == std::string::npos) {
            r.error = "That IPv6 address is missing a closing bracket.";
            return r;
        }
        host = rest.substr(1, close - 1);
        ipv6 = true;
        if (close + 1 < rest.size()) {
            if (rest[close + 1] != ':') {
                r.error = "That phone address is not valid.";
                return r;
            }
            std::string ps = rest.substr(close + 2);
            char* end = nullptr;
            long p = strtol(ps.c_str(), &end, 10);
            if (ps.empty() || !end || *end || p < 1 || p > 65535) {
                r.error = "That phone address is not valid.";
                return r;
            }
            port = (int)p;
        }
    } else {
        size_t colon = rest.rfind(':');
        if (colon != std::string::npos && rest.find(':') == colon) {
            host = rest.substr(0, colon);
            std::string ps = rest.substr(colon + 1);
            char* end = nullptr;
            long p = strtol(ps.c_str(), &end, 10);
            if (ps.empty() || !end || *end || p < 1 || p > 65535) {
                r.error = "That phone address is not valid.";
                return r;
            }
            port = (int)p;
        } else {
            host = rest;
        }
    }
    if (host.empty()) {
        r.error = "Enter a phone address such as 192.168.1.42:8080.";
        return r;
    }
    r.ok = true;
    r.host = host;
    r.port = port;
    r.base = "http://" + std::string(ipv6 ? "[" : "") + host + (ipv6 ? "]" : "") + ":" +
             std::to_string(port);
    return r;
}

bool normalize_token(const std::string& raw, std::string& token, std::string& error) {
    std::string s;
    for (unsigned char c : raw) {
        if (c > ' ') s.push_back((char)std::toupper(c));
    }
    if (s.empty()) {
        error = "Enter the pairing code shown in the Lensport app.";
        return false;
    }
    if (s.size() != 6) {
        error = "The pairing code is six letters and numbers long.";
        return false;
    }
    for (unsigned char c : s) {
        if (!std::isalnum(c)) {
            error = "The pairing code should contain only letters and numbers.";
            return false;
        }
    }
    token = s;
    return true;
}

std::string json_raw(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
        if (i < json.size() && json[i] == ':') {
            ++i;
            while (i < json.size() && (unsigned char)json[i] <= ' ') ++i;
            return json.substr(i);
        }
        pos += pat.size();
    }
    return "";
}

std::string json_parse_string(const std::string& raw) {
    if (raw.empty() || raw[0] != '"') return "";
    std::string out;
    for (size_t i = 1; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '"') break;
        if (c == '\\' && i + 1 < raw.size()) {
            char n = raw[++i];
            switch (n) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    if (i + 4 < raw.size()) {
                        unsigned cp = 0;
                        for (int k = 0; k < 4; ++k) {
                            char h = raw[i + 1 + k];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                        }
                        i += 4;
                        if (cp < 0x80) out.push_back((char)cp);
                        else if (cp < 0x800) {
                            out.push_back((char)(0xC0 | (cp >> 6)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back((char)(0xE0 | (cp >> 12)));
                            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        }
                    }
                    break;
                }
                default: out.push_back(n); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string json_get_string(const std::string& json, const std::string& key) {
    return json_parse_string(json_raw(json, key));
}

double json_get_number(const std::string& json, const std::string& key, double fallback = 0.0) {
    std::string raw = json_raw(json, key);
    if (raw.empty()) return fallback;
    char* end = nullptr;
    double v = strtod(raw.c_str(), &end);
    return end == raw.c_str() ? fallback : v;
}

bool json_get_bool(const std::string& json, const std::string& key, bool fallback = false) {
    std::string raw = json_raw(json, key);
    if (raw.empty()) return fallback;
    return raw[0] == 't';
}

std::vector<std::string> json_get_string_array(const std::string& json, const std::string& key) {
    std::vector<std::string> out;
    std::string raw = json_raw(json, key);
    if (raw.empty() || raw[0] != '[') return out;
    size_t i = 1;
    while (i < raw.size()) {
        while (i < raw.size() && raw[i] != '"' && raw[i] != ']') ++i;
        if (i >= raw.size() || raw[i] == ']') break;
        size_t start = i;
        ++i;
        while (i < raw.size()) {
            if (raw[i] == '\\' && i + 1 < raw.size()) { i += 2; continue; }
            if (raw[i] == '"') { ++i; break; }
            ++i;
        }
        std::string value = json_parse_string(raw.substr(start, i - start));
        if (!value.empty()) out.push_back(value);
    }
    return out;
}

std::string lighting_key_label(const std::string& key) {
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

struct CameraInfo {
    std::string key;
    std::string id;
    std::string facing;
    double focal = 0;
};

struct CamStatus {
    bool valid = false;
    bool cameraReady = false;
    bool torchAvailable = false;
    bool torch = false;
    double maxZoom = 1, zoom = 0, zoomRatio = 1, fps = 0;
    int fpsLimit = 20, rotation = 0, faces = 0;
    bool faceAuto = true, faceAutoAvailable = false;
    bool autoFocusAvailable = false;
    std::string afState = "off";
    bool backgroundBlur = false;
    double brightness = 0, exposureEv = 0, exposureMinEv = 0, exposureMaxEv = 0;
    std::string lighting = "auto";
    std::vector<std::string> lightingModes;
    long clients = 0, frameSeq = 0;
    int width = 0, height = 0;
    std::string quality = "medium";
    std::string facing;
    std::string cameraKey;
    std::string error;
    std::vector<CameraInfo> cameras;
};

CamStatus parse_status(const std::string& json) {
    CamStatus s;
    s.valid = true;
    s.cameraReady = json_get_bool(json, "cameraReady");
    s.torchAvailable = json_get_bool(json, "torchAvailable");
    s.torch = json_get_bool(json, "torch");
    s.maxZoom = json_get_number(json, "maxZoom", 1.0);
    s.zoom = json_get_number(json, "zoom", 0.0);
    s.zoomRatio = json_get_number(json, "zoomRatio", 1.0);
    s.fps = json_get_number(json, "fps", 0.0);
    s.fpsLimit = (int)json_get_number(json, "fpsLimit", 20.0);
    s.rotation = (int)json_get_number(json, "rotation", 0.0);
    s.faces = (int)json_get_number(json, "faces", 0.0);
    s.faceAuto = json_get_bool(json, "faceAuto", true);
    s.faceAutoAvailable = json_get_bool(json, "faceAutoAvailable", false);
    s.autoFocusAvailable = json_get_bool(json, "autoFocusAvailable", false);
    s.afState = json_get_string(json, "afState");
    if (s.afState.empty()) s.afState = "off";
    s.backgroundBlur = json_get_bool(json, "backgroundBlur", false);
    s.brightness = json_get_number(json, "brightness", 0.0);
    s.exposureEv = json_get_number(json, "exposureEv", 0.0);
    s.exposureMinEv = json_get_number(json, "exposureMinEv", 0.0);
    s.exposureMaxEv = json_get_number(json, "exposureMaxEv", 0.0);
    s.lighting = json_get_string(json, "lighting");
    if (s.lighting.empty()) s.lighting = "auto";
    s.lightingModes = json_get_string_array(json, "lightingModes");
    s.clients = (long)json_get_number(json, "clients", 0);
    s.frameSeq = (long)json_get_number(json, "frameSeq", 0);
    s.width = (int)json_get_number(json, "width", 0);
    s.height = (int)json_get_number(json, "height", 0);
    s.quality = json_get_string(json, "quality");
    if (s.quality.empty()) s.quality = "medium";
    s.facing = json_get_string(json, "facing");
    s.cameraKey = json_get_string(json, "cameraKey");
    if (s.cameraKey.empty()) s.cameraKey = s.facing.empty() ? "back" : s.facing;
    s.error = json_get_string(json, "error");
    std::string cams = json_raw(json, "cameras");
    if (!cams.empty() && cams[0] == '[') {
        size_t pos = 1;
        while (pos < cams.size()) {
            size_t open = cams.find('{', pos);
            if (open == std::string::npos) break;
            size_t close = cams.find('}', open);
            if (close == std::string::npos) break;
            std::string obj = cams.substr(open, close - open + 1);
            CameraInfo ci;
            ci.key = json_get_string(obj, "key");
            ci.id = json_get_string(obj, "id");
            ci.facing = json_get_string(obj, "facing");
            ci.focal = json_get_number(obj, "focalLengthMm", 0.0);
            if (!ci.key.empty()) s.cameras.push_back(ci);
            pos = close + 1;
        }
    }
    return s;
}

// ---------------------------------------------------------------------------------------------
// HTTP / socket helpers
// ---------------------------------------------------------------------------------------------

bool set_socket_timeouts(int fd, int timeout_ms) {
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return true;
}

bool connect_tcp(const std::string& host, int port, int timeout_ms, int& out_fd, std::string& err) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string portstr = std::to_string(port);
    int gai = getaddrinfo(host.c_str(), portstr.c_str(), &hints, &res);
    if (gai != 0) {
        err = std::string("unknown host (") + gai_strerror(gai) + ")";
        return false;
    }
    long long deadline = now_ms() + timeout_ms;
    std::string last_err = "connection failed";
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno != EINPROGRESS) {
            last_err = strerror(errno);
            close(fd);
            continue;
        }
        if (rc != 0) {
            int remaining = (int)std::max(1LL, deadline - now_ms());
            pollfd pfd{fd, POLLOUT, 0};
            int pr = poll(&pfd, 1, remaining);
            if (pr <= 0) {
                last_err = pr == 0 ? "timed out" : strerror(errno);
                close(fd);
                continue;
            }
            int soerr = 0;
            socklen_t slen = sizeof(soerr);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
            if (soerr != 0) {
                last_err = strerror(soerr);
                close(fd);
                continue;
            }
        }
        fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        freeaddrinfo(res);
        out_fd = fd;
        return true;
    }
    freeaddrinfo(res);
    err = last_err;
    return false;
}

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

std::string http_error_message(const std::string& body) {
    std::string message = json_get_string(body, "message");
    if (message.empty()) message = json_get_string(body, "error");
    return message;
}

// Returns true if an HTTP response was received (any status). status_code is set.
bool http_request(const std::string& host, int port, const std::string& method,
                  const std::string& path, const std::string& token, int timeout_ms,
                  std::string& body, int& status_code, std::string& err) {
    int fd = -1;
    if (!connect_tcp(host, port, timeout_ms, fd, err)) return false;
    set_socket_timeouts(fd, timeout_ms);
    std::string host_header = host;
    if (host.find(':') != std::string::npos) host_header = "[" + host + "]";
    host_header += ":" + std::to_string(port);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host_header +
                      "\r\nUser-Agent: Lensport-Native/1.0\r\nX-PocketCam-Token: " + token +
                      "\r\nAccept: */*\r\nConnection: close\r\n";
    if (method == "POST") req += "Content-Length: 0\r\n";
    req += "\r\n";
    if (!send_all(fd, req.data(), req.size())) {
        err = std::string("send failed: ") + strerror(errno);
        close(fd);
        return false;
    }
    std::string resp;
    resp.reserve(8192);
    size_t header_end = std::string::npos;
    long long content_length = -1;
    char buf[16384];
    bool complete = false;
    while (!complete) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            resp.append(buf, (size_t)n);
            if (header_end == std::string::npos) {
                header_end = resp.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    std::string head = resp.substr(0, header_end);
                    std::string low = lower(head);
                    size_t cl = low.find("content-length:");
                    if (cl != std::string::npos) {
                        content_length = strtol(low.c_str() + cl + 15, nullptr, 10);
                    }
                }
            }
            if (header_end != std::string::npos && content_length >= 0 &&
                resp.size() >= header_end + 4 + (size_t)content_length) {
                complete = true;
            }
            if (header_end == std::string::npos && resp.size() > 65536) {
                err = "invalid response from phone";
                close(fd);
                return false;
            }
        } else if (n == 0) {
            complete = true;
        } else {
            if (errno == EINTR) continue;
            if (header_end != std::string::npos &&
                (content_length < 0 || resp.size() >= header_end + 4 + (size_t)content_length)) {
                complete = true;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                err = "timed out";
                close(fd);
                return false;
            } else {
                err = strerror(errno);
                close(fd);
                return false;
            }
        }
    }
    close(fd);
    header_end = resp.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        err = "incomplete response from phone";
        return false;
    }
    std::string head = resp.substr(0, header_end);
    std::string first = head.substr(0, head.find("\r\n"));
    int code = 0;
    size_t sp = first.find(' ');
    if (sp != std::string::npos) code = atoi(first.c_str() + sp + 1);
    if (code <= 0) {
        err = "invalid HTTP response from phone";
        return false;
    }
    body = resp.substr(header_end + 4);
    if (content_length >= 0 && body.size() > (size_t)content_length) {
        body.resize((size_t)content_length);
    }
    status_code = code;
    return true;
}

bool api_status(const std::string& host, int port, const std::string& token, CamStatus& out,
                std::string& err) {
    std::string body;
    int code = 0;
    if (!http_request(host, port, "GET", "/status", token, 2500, body, code, err)) {
        err = "Could not reach the phone (" + err + "). Check streaming, address, network or USB forward.";
        return false;
    }
    if (code != 200) {
        std::string m = http_error_message(body);
        err = m.empty() ? ("Phone returned HTTP " + std::to_string(code) + ".") : m;
        return false;
    }
    out = parse_status(body);
    return true;
}

bool api_control(const std::string& host, int port, const std::string& token,
                 const std::string& action, const std::string& value, std::string& message) {
    std::string path = "/control?action=" + url_encode(action);
    if (!value.empty()) path += "&value=" + url_encode(value);
    std::string body, err;
    int code = 0;
    if (!http_request(host, port, "POST", path, token, 4000, body, code, err)) {
        message = err;
        return false;
    }
    std::string m = http_error_message(body);
    if (code == 200) {
        message = m.empty() ? "OK" : m;
        return true;
    }
    message = m.empty() ? ("Phone rejected the request (HTTP " + std::to_string(code) + ").") : m;
    return false;
}

std::string timestamp_name() {
    time_t t = time(nullptr);
    tm lt{};
    localtime_r(&t, &lt);
    char buf[64];
    strftime(buf, sizeof(buf), "pocketcam-%Y%m%d-%H%M%S.jpg", &lt);
    return buf;
}

bool api_snapshot(const std::string& host, int port, const std::string& token, std::string& message) {
    std::string body, err;
    int code = 0;
    if (!http_request(host, port, "GET", "/snapshot", token, 10000, body, code, err)) {
        message = err;
        return false;
    }
    if (code != 200) {
        std::string m = http_error_message(body);
        message = m.empty() ? ("Snapshot failed (HTTP " + std::to_string(code) + ").") : m;
        return false;
    }
    const char* home = getenv("HOME");
    std::string dir = home ? home : ".";
    struct stat st{};
    if (stat((dir + "/Pictures").c_str(), &st) == 0 && S_ISDIR(st.st_mode)) dir += "/Pictures";
    std::string path = dir + "/" + timestamp_name();
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        message = "Could not write snapshot to " + path;
        return false;
    }
    f.write(body.data(), (std::streamsize)body.size());
    if (!f.good()) {
        message = "Could not write snapshot to " + path;
        return false;
    }
    message = "Snapshot saved to " + path;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Auto-discovery (USB via adb, Wi-Fi / wired LAN via UDP broadcast) and local token cache
// ---------------------------------------------------------------------------------------------

struct DiscoveredCamera {
    std::string url;
    std::string transport;
    std::string name;
};

constexpr int kDiscoveryPort = 47777;
const char* kDiscoveryRequest = "POCKETCAM_DISCOVER_V1";

std::string config_directory() {
    const char* xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/pocketcam";
    const char* home = getenv("HOME");
    return std::string(home ? home : ".") + "/.config/pocketcam";
}

std::string token_cache_path() { return config_directory() + "/token"; }

std::string read_cached_token() {
    std::ifstream in(token_cache_path());
    if (!in) return "";
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string token;
    for (unsigned char c : raw) {
        if (c > ' ') token.push_back((char)std::toupper(c));
    }
    if (token.size() != 6) return "";
    for (unsigned char c : token) if (!std::isalnum(c)) return "";
    return token;
}

void write_cached_token(const std::string& token) {
    if (token.size() != 6) return;
    std::string dir = config_directory();
    // Create the XDG parent (~/.config) when this is a fresh user account.
    if (dir.size() > 11 && dir.compare(dir.size() - 11, 11, "/pocketcam") == 0) {
        mkdir(dir.substr(0, dir.size() - 11).c_str(), 0700);
    }
    mkdir(dir.c_str(), 0700);
    std::string path = token_cache_path();
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    ssize_t ignored = write(fd, token.data(), token.size());
    (void)ignored;
    close(fd);
    chmod(path.c_str(), 0600);
}

std::string run_capture(const std::string& command) {
    std::string out;
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return out;
    char buf[1024];
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
    pclose(pipe);
    return out;
}

std::vector<DiscoveredCamera> discover_usb() {
    std::vector<DiscoveredCamera> result;
    std::string devices = run_capture("adb devices -l 2>/dev/null");
    if (devices.empty()) return result;
    std::vector<std::string> physical;
    size_t pos = devices.find('\n');
    if (pos == std::string::npos) return result;
    pos++;
    while (pos < devices.size()) {
        size_t eol = devices.find('\n', pos);
        std::string line = devices.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = (eol == std::string::npos) ? devices.size() : eol + 1;
        if (line.empty()) continue;
        if (line.find(" usb:") == std::string::npos) continue; // skip emulators
        size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        std::string serial = line.substr(0, sp);
        std::string rest = line.substr(sp + 1);
        size_t first = rest.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        rest = rest.substr(first);
        if (rest.rfind("device", 0) != 0 &&
            (rest.size() <= 6 || rest[6] != ' ')) continue;
        physical.push_back(serial);
    }
    if (physical.size() != 1) return result;
    const std::string& serial = physical[0];
    int port = -1;
    for (int candidate = 8080; candidate < 8100; ++candidate) {
        int probe = socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0) continue;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)candidate);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int rc = bind(probe, (sockaddr*)&addr, sizeof(addr));
        close(probe);
        if (rc == 0) {
            port = candidate;
            break;
        }
    }
    if (port < 0) return result;
    std::string command = "adb -s " + serial + " forward tcp:" + std::to_string(port) +
                          " tcp:8080 >/dev/null 2>&1";
    if (system(command.c_str()) != 0) return result;
    result.push_back({"http://127.0.0.1:" + std::to_string(port), "USB", "Lensport USB"});
    return result;
}

std::vector<DiscoveredCamera> discover_lan(int timeout_ms) {
    std::vector<DiscoveredCamera> result;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return result;
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = 0;
    bind(sock, (sockaddr*)&local, sizeof(local));

    std::vector<uint32_t> targets;
    targets.push_back(0xFFFFFFFFu); // 255.255.255.255
    ifaddrs* ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (ifaddrs* it = ifs; it; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
            if ((it->ifa_flags & IFF_BROADCAST) && it->ifa_broadaddr &&
                it->ifa_broadaddr->sa_family == AF_INET) {
                targets.push_back(ntohl(((sockaddr_in*)it->ifa_broadaddr)->sin_addr.s_addr));
            } else if ((it->ifa_flags & IFF_POINTOPOINT) && it->ifa_dstaddr &&
                       it->ifa_dstaddr->sa_family == AF_INET) {
                targets.push_back(ntohl(((sockaddr_in*)it->ifa_dstaddr)->sin_addr.s_addr));
            }
        }
        freeifaddrs(ifs);
    }
    for (uint32_t target : targets) {
        sockaddr_in dest{};
        dest.sin_family = AF_INET;
        dest.sin_port = htons((uint16_t)kDiscoveryPort);
        dest.sin_addr.s_addr = htonl(target);
        sendto(sock, kDiscoveryRequest, strlen(kDiscoveryRequest), 0, (sockaddr*)&dest, sizeof(dest));
    }
    long long deadline = now_ms() + timeout_ms;
    while (true) {
        long long remaining = deadline - now_ms();
        if (remaining <= 0) break;
        pollfd pfd{sock, POLLIN, 0};
        int pr = poll(&pfd, 1, (int)std::min<long long>(remaining, 250));
        if (pr <= 0) continue;
        char buf[1024];
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(sock, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &from_len);
        if (n <= 0) continue;
        buf[n] = 0;
        std::string reply(buf, (size_t)n);
        if (json_get_string(reply, "app") != "Lensport") continue;
        int port = (int)json_get_number(reply, "port", 8080.0);
        if (port < 1 || port > 65535) continue;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        std::string name = json_get_string(reply, "name");
        if (name.empty()) name = "Lensport";
        std::string url = "http://" + std::string(ip) + ":" + std::to_string(port);
        bool duplicate = false;
        for (const auto& item : result) if (item.url == url) duplicate = true;
        if (!duplicate) result.push_back({url, "Wi-Fi / wired LAN", name});
    }
    close(sock);
    return result;
}

std::vector<DiscoveredCamera> discover_devices(int lan_timeout_ms = 1200) {
    std::vector<DiscoveredCamera> results = discover_usb();
    for (auto& camera : discover_lan(lan_timeout_ms)) {
        bool duplicate = false;
        for (const auto& item : results) if (item.url == camera.url) duplicate = true;
        if (!duplicate) results.push_back(camera);
    }
    return results;
}

// ---------------------------------------------------------------------------------------------
// Shared state + worker threads
// ---------------------------------------------------------------------------------------------

struct Command {
    int gen = 0;
    std::string kind;   // "control" or "snapshot"
    std::string action;
    std::string value;
};

struct Shared {
    std::mutex m;
    std::condition_variable cv;
    std::atomic<bool> running{true};
    std::atomic<bool> active{false};
    std::atomic<int> gen{0};

    std::string host;
    int port = 8080;
    std::string token;

    std::vector<Command> commands;

    CamStatus status;
    uint64_t status_seq = 0;
    int status_gen = -1;
    std::string status_error;
    uint64_t status_error_seq = 0;
    int status_error_gen = -1;

    std::string result_message;
    uint64_t result_seq = 0;
    int result_gen = -1;

    std::shared_ptr<std::vector<unsigned char>> frame;
    uint64_t frame_seq = 0;
    int frame_gen = -1;

    bool stream_connected = false;
    std::string stream_msg;
    uint64_t stream_msg_seq = 0;

    std::string stream_fatal;
    uint64_t stream_fatal_seq = 0;

    int stream_sock = -1;
};

void wait_for_gen(Shared& sh, int gen, int ms) {
    std::unique_lock<std::mutex> lk(sh.m);
    sh.cv.wait_for(lk, std::chrono::milliseconds(ms), [&] {
        return sh.gen.load() != gen || !sh.running.load();
    });
}

void set_stream_state(Shared& sh, int gen, bool ok, const std::string& msg) {
    std::lock_guard<std::mutex> lk(sh.m);
    if (sh.gen.load() != gen) return;
    sh.stream_connected = ok;
    sh.stream_msg = msg;
    sh.stream_msg_seq++;
    sh.cv.notify_all();
}

void set_stream_fatal(Shared& sh, int gen, const std::string& msg) {
    std::lock_guard<std::mutex> lk(sh.m);
    if (sh.gen.load() != gen) return;
    sh.stream_fatal = msg;
    sh.stream_fatal_seq++;
    sh.cv.notify_all();
}

size_t find_content_length(const std::string& head) {
    std::string low = lower(head);
    size_t p = low.find("content-length:");
    if (p == std::string::npos) return 0;
    long long v = strtol(head.c_str() + p + 15, nullptr, 10);
    return v > 0 ? (size_t)v : 0;
}

int parse_http_code(const std::string& headers) {
    size_t sp = headers.find(' ');
    if (sp == std::string::npos) return 0;
    int code = atoi(headers.c_str() + sp + 1);
    return code > 0 ? code : 0;
}

void stream_main(std::shared_ptr<Shared> sh, int gen, std::string host, int port, std::string token) {
    while (sh->running.load() && sh->gen.load() == gen) {
        set_stream_state(*sh, gen, false, "Connecting to video…");
        int fd = -1;
        std::string err;
        if (!connect_tcp(host, port, 3000, fd, err)) {
            set_stream_state(*sh, gen, false, "Can't reach the phone (" + err + "). Retrying…");
            wait_for_gen(*sh, gen, 1500);
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(sh->m);
            if (sh->gen.load() != gen) {
                close(fd);
                return;
            }
            sh->stream_sock = fd;
        }
        {
            // Small receive window: stale JPEG frames cannot pile up for seconds in the kernel.
            int rcvbuf = 128 * 1024;
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        }
        set_socket_timeouts(fd, 4000);
        std::string req = "GET /video HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                          "\r\nX-PocketCam-Token: " + token +
                          "\r\nAccept: multipart/x-mixed-replace\r\nUser-Agent: Lensport-Native/1.0"
                          "\r\nConnection: close\r\n\r\n";
        if (!send_all(fd, req.data(), req.size())) {
            std::lock_guard<std::mutex> lk(sh->m);
            if (sh->stream_sock == fd) sh->stream_sock = -1;
            close(fd);
            set_stream_state(*sh, gen, false, "Video connection failed. Retrying…");
            wait_for_gen(*sh, gen, 1500);
            continue;
        }
        std::string buf;
        buf.reserve(1 << 20);
        char tmp[65536];
        size_t hdr_end = std::string::npos;
        bool header_failed = false;
        while (hdr_end == std::string::npos) {
            ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
            if (n > 0) {
                buf.append(tmp, (size_t)n);
                hdr_end = buf.find("\r\n\r\n");
                if (buf.size() > 65536 && hdr_end == std::string::npos) {
                    header_failed = true;
                    break;
                }
            } else if (n == 0) {
                header_failed = true;
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                header_failed = true;
                break;
            }
        }
        if (header_failed) {
            {
                std::lock_guard<std::mutex> lk(sh->m);
                if (sh->stream_sock == fd) sh->stream_sock = -1;
            }
            close(fd);
            if (sh->gen.load() != gen) return;
            set_stream_state(*sh, gen, false, "The video stream is unavailable. Retrying…");
            wait_for_gen(*sh, gen, 1500);
            continue;
        }
        std::string head = buf.substr(0, hdr_end);
        int code = parse_http_code(head);
        std::string leftover = buf.substr(hdr_end + 4);
        if (code == 401 || code == 400 || code == 404) {
            std::string body = leftover;
            if (body.size() < 1024) {
                ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
                if (n > 0) body.append(tmp, (size_t)n);
            }
            std::string msg = http_error_message(body);
            if (code == 401) {
                msg = msg.empty() ? "The pairing code was rejected." : msg;
            } else {
                msg = msg.empty() ? ("The phone answered HTTP " + std::to_string(code) + " for /video.")
                                  : msg;
                if (code == 404) msg = "This address does not look like a Lensport server for /video. Check the address and port.";
            }
            {
                std::lock_guard<std::mutex> lk(sh->m);
                if (sh->stream_sock == fd) sh->stream_sock = -1;
            }
            close(fd);
            set_stream_fatal(*sh, gen, msg);
            return;
        }
        if (code != 200) {
            {
                std::lock_guard<std::mutex> lk(sh->m);
                if (sh->stream_sock == fd) sh->stream_sock = -1;
            }
            close(fd);
            set_stream_state(*sh, gen, false, "Phone answered HTTP " + std::to_string(code) + " for the stream. Retrying…");
            wait_for_gen(*sh, gen, 1500);
            continue;
        }
        set_stream_state(*sh, gen, true, "Connected");
        buf = std::move(leftover);
        struct timeval no_timeout{0, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &no_timeout, sizeof(no_timeout));
        bool stream_broken = false;
        std::string break_msg = "Stream ended; reconnecting…";
        while (sh->running.load() && sh->gen.load() == gen) {
            // Extract complete multipart JPEG frames from buf (our phone sends Content-Length).
            while (true) {
                size_t he = buf.find("\r\n\r\n");
                if (he == std::string::npos) {
                    if (buf.size() > 131072) buf.erase(0, 65536);
                    break;
                }
                size_t bp = buf.rfind("--frame", he);
                if (bp == std::string::npos) {
                    buf.erase(0, he + 4);
                    continue;
                }
                if (bp > 0) {
                    buf.erase(0, bp);
                    he -= bp;
                }
                size_t cl = find_content_length(buf.substr(0, he));
                if (cl == 0 || cl > 32 * 1024 * 1024) {
                    buf.erase(0, he + 4);
                    continue;
                }
                size_t body_start = he + 4;
                if (buf.size() < body_start + cl) break;
                auto jpg = std::make_shared<std::vector<unsigned char>>(
                    buf.begin() + (long)body_start, buf.begin() + (long)(body_start + cl));
                {
                    std::lock_guard<std::mutex> lk(sh->m);
                    if (sh->gen.load() == gen) {
                        sh->frame = std::move(jpg);
                        sh->frame_seq++;
                        sh->frame_gen = gen;
                    }
                }
                buf.erase(0, body_start + cl);
                if (buf.size() > 4 * 1024 * 1024) buf.clear();
            }
            if (sh->gen.load() != gen) break;
            pollfd pfd{fd, POLLIN, 0};
            int pr = poll(&pfd, 1, 200);
            if (pr < 0) {
                if (errno == EINTR) continue;
                stream_broken = true;
                break_msg = "Stream interrupted; reconnecting…";
                break;
            }
            if (pr == 0) continue;
            ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
            if (n > 0) {
                buf.append(tmp, (size_t)n);
            } else if (n == 0) {
                stream_broken = true;
                break_msg = "Stream ended; reconnecting…";
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                stream_broken = true;
                break_msg = "Stream interrupted; reconnecting…";
                break;
            }
        }
        {
            std::lock_guard<std::mutex> lk(sh->m);
            if (sh->stream_sock == fd) sh->stream_sock = -1;
        }
        close(fd);
        if (sh->gen.load() != gen) return;
        if (stream_broken) set_stream_state(*sh, gen, false, break_msg);
        wait_for_gen(*sh, gen, 1500);
    }
}

void publish_result(Shared& sh, int gen, const std::string& msg) {
    std::lock_guard<std::mutex> lk(sh.m);
    if (sh.gen.load() != gen) return;
    sh.result_message = msg;
    sh.result_seq++;
    sh.cv.notify_all();
}

void api_main(std::shared_ptr<Shared> sh) {
    using clock = std::chrono::steady_clock;
    auto last_poll = clock::time_point::min();
    int last_poll_gen = -1;

    while (sh->running.load()) {
        Command cmd;
        bool has_cmd = false;
        {
            std::unique_lock<std::mutex> lk(sh->m);
            sh->cv.wait_for(lk, std::chrono::milliseconds(40));
            if (!sh->commands.empty()) {
                cmd = sh->commands.front();
                sh->commands.erase(sh->commands.begin());
                has_cmd = true;
            }
        }
        if (!sh->running.load()) break;

        if (has_cmd && cmd.gen == sh->gen.load() && sh->active.load()) {
            std::string host, token;
            int port = 8080;
            {
                std::lock_guard<std::mutex> lk(sh->m);
                host = sh->host;
                port = sh->port;
                token = sh->token;
            }
            if (cmd.kind == "control") {
                std::string msg;
                api_control(host, port, token, cmd.action, cmd.value, msg);
                publish_result(*sh, cmd.gen, msg);
                last_poll = clock::time_point::min(); // refresh status right after a control action
            } else if (cmd.kind == "snapshot") {
                std::string msg;
                api_snapshot(host, port, token, msg);
                publish_result(*sh, cmd.gen, msg);
            }
        }

        if (sh->active.load()) {
            int gen = sh->gen.load();
            auto now = clock::now();
            if (gen != last_poll_gen || last_poll == clock::time_point::min() ||
                now - last_poll >= std::chrono::milliseconds(1000)) {
                last_poll = now;
                last_poll_gen = gen;
                std::string host, token;
                int port = 8080;
                {
                    std::lock_guard<std::mutex> lk(sh->m);
                    host = sh->host;
                    port = sh->port;
                    token = sh->token;
                }
                CamStatus st;
                std::string err;
                bool ok = api_status(host, port, token, st, err);
                std::lock_guard<std::mutex> lk(sh->m);
                if (sh->gen.load() != gen) continue;
                if (ok) {
                    sh->status = st;
                    sh->status_gen = gen;
                    sh->status_seq++;
                } else {
                    sh->status_error = err;
                    sh->status_error_gen = gen;
                    sh->status_error_seq++;
                }
                sh->cv.notify_all();
            }
        } else {
            last_poll = clock::time_point::min();
            last_poll_gen = -1;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// JPEG decode -> XImage (DCT-scaled, then fitted into the video area)
// ---------------------------------------------------------------------------------------------

struct JpegError {
    jpeg_error_mgr pub;
    jmp_buf jb;
    char msg[JMSG_LENGTH_MAX];
};

void jpeg_error_exit(j_common_ptr cinfo) {
    JpegError* err = (JpegError*)cinfo->err;
    (*cinfo->err->format_message)(cinfo, err->msg);
    longjmp(err->jb, 1);
}

struct FitRect {
    int x = 0, y = 0, w = 1, h = 1;
};

FitRect fit_rect(int iw, int ih, int tw, int th) {
    FitRect r;
    if (iw <= 0 || ih <= 0 || tw <= 0 || th <= 0) return r;
    double s = std::min((double)tw / iw, (double)th / ih);
    r.w = std::max(1, (int)std::lround(iw * s));
    r.h = std::max(1, (int)std::lround(ih * s));
    r.x = (tw - r.w) / 2;
    r.y = (th - r.h) / 2;
    return r;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// X11 GUI
// ---------------------------------------------------------------------------------------------

namespace {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};

struct Col {
    unsigned long pixel = 0;
    XftColor xft{};
};

enum class Act { Connect, Detect, UrlField, TokenField, Camera, Torch, FaceAuto, Focus, Blur, BlurStrength, Mirror, Lighting, Brightness, Quality, Fps, Rotate, Slider, VirtualCam, Snapshot };

struct Hit {
    Rect r;
    Act act;
    std::string arg;
    bool enabled = true;
};

struct ViewState {
    std::string pill;
    std::string tone; // idle | live | busy | error
    std::string detail;
    std::string title;
    std::string body;
    bool video_error = false;
};

class App {
public:
    App(std::string initial_url, std::string initial_token, bool auto_connect);
    ~App();
    int run();

private:
    // X11 resources
    Display* dpy_ = nullptr;
    int screen_ = 0;
    Window win_ = 0;
    GC gc_ = nullptr;
    Visual* visual_ = nullptr;
    Colormap cmap_ = 0;
    int depth_ = 24;
    Atom wm_delete_ = 0;
    Pixmap back_ = 0;
    int width_ = 1120, height_ = 1056;
    bool dirty_ = true;
    XftDraw* xd_win_ = nullptr;
    XftDraw* xd_back_ = nullptr;
    XftFont* f_brand_ = nullptr;
    XftFont* f_title_ = nullptr;
    XftFont* f_ui_ = nullptr;
    XftFont* f_bold_ = nullptr;
    XftFont* f_small_ = nullptr;
    XftFont* f_tiny_ = nullptr;
    XftFont* f_mono_ = nullptr;

    // Colours
    Col c_bg_, c_surface_, c_surf_alt_, c_surf_high_, c_border_, c_text_, c_muted_, c_body_;
    Col c_accent_, c_on_accent_, c_danger_, c_video_bg_, c_divider_, c_tile_border_;
    Col c_pill_idle_bg_, c_pill_idle_fg_, c_pill_live_bg_, c_pill_live_fg_, c_pill_busy_bg_,
        c_pill_busy_fg_, c_pill_err_bg_, c_pill_err_fg_;
    Col c_disabled_bg_, c_disabled_fg_, c_disabled_border_, c_live_red_, c_badge_bg_;

    // UI layout/state
    static constexpr int kTopH = 64;
    static constexpr int kBottomH = 28;
    static constexpr int kSideW = 300;
    Rect url_rect_, token_rect_, detect_rect_, connect_rect_, video_rect_;
    std::string url_text_, token_text_;
    int active_field_ = 0; // 0 none, 1 URL, 2 token
    std::vector<Hit> hits_;
    std::string status_bar_msg_ = "Enter the phone address and pairing code, then press Connect.";
    long long status_bar_until_ = 0;

    // Session / shared state
    std::shared_ptr<Shared> sh_;
    std::thread api_thread_;
    std::thread stream_thread_;
    int gen_counter_ = 0;
    int session_gen_ = 0;
    bool session_active_ = false;
    std::string session_token_;
    CamStatus status_;
    bool has_status_ = false;
    int status_fail_count_ = 0;
    std::string status_error_msg_;
    bool stream_connected_ = false;
    std::string stream_msg_;
    std::string fatal_error_;
    bool fatal_token_problem_ = false;

    uint64_t seen_status_seq_ = 0, seen_status_err_seq_ = 0, seen_result_seq_ = 0;
    uint64_t seen_stream_msg_seq_ = 0, seen_fatal_seq_ = 0, seen_frame_seq_ = 0;

    // Zoom interaction
    bool zoom_dragging_ = false;
    double drag_zoom_ = 0.0;
    bool zoom_optimistic_ = false;
    double optimistic_zoom_ = 0.0;
    long long optimistic_until_ = 0;
    bool brightness_dragging_ = false;
    double drag_brightness_ = 0.0;
    double optimistic_brightness_ = 0.0;
    long long brightness_optimistic_until_ = 0;

    // In-app virtual camera (ffmpeg -> v4l2loopback) and transient notice toast
    std::string virtual_cam_device_ = "/dev/video10";
    pid_t virtual_cam_pid_ = -1;
    std::string notice_;
    long long notice_until_ = 0;
    bool notice_drawn_ = false;

    // Auto-discovery (USB via adb + LAN UDP broadcast) and cached pairing token
    std::thread discovery_thread_;
    std::mutex discovery_m_;
    std::vector<DiscoveredCamera> discovery_results_;
    std::atomic<uint64_t> discovery_seq_{0};
    std::atomic<bool> discovery_running_{false};
    uint64_t discovery_seen_seq_ = 0;
    bool discovery_had_result_ = false;
    bool auto_discover_enabled_ = false;
    long long next_discovery_at_ = 0;
    bool session_token_saved_ = false;

    // Frame display
    XImage* frame_img_ = nullptr;
    int frame_w_ = 0, frame_h_ = 0;
    bool image_valid_ = false;
    bool frame_pending_ = false;
    std::shared_ptr<std::vector<unsigned char>> pending_jpg_;
    std::vector<unsigned char> rgb_buf_;
    std::vector<unsigned char> scaled_rgb_;
    bool blur_view_ = false;
    int blur_strength_ = 50;
    bool mirror_view_ = false;
    std::shared_ptr<std::vector<unsigned char>> last_frame_jpg_;
    uint32_t rtab_[256]{}, gtab_[256]{}, btab_[256]{};

    // X helpers
    Col make_col(const char* hex);
    XftFont* open_font(const char* spec);
    void init_x();
    void init_colors();
    void init_fonts();
    void make_back_buffer();
    void free_back_buffer();
    void fill_rect(Drawable d, int x, int y, int w, int h, const Col& c);
    void outline_rect(Drawable d, int x, int y, int w, int h, const Col& c);
    void fill_round(Drawable d, int x, int y, int w, int h, int r, const Col& c);
    void stroke_round(Drawable d, int x, int y, int w, int h, int r, const Col& c);
    int text_width(XftFont* f, const std::string& s) const;
    std::string fit_text(XftFont* f, const std::string& s, int maxw) const;
    void draw_text(XftDraw* xd, XftFont* f, const Col& c, int x, int baseline, const std::string& s) const;
    void draw_text_centered(XftDraw* xd, XftFont* f, const Col& c, int x, int y, int w, int h,
                            const std::string& s) const;
    void draw_text_right(XftDraw* xd, XftFont* f, const Col& c, int right_x, int baseline,
                         const std::string& s) const;
    void draw_camera_glyph(Drawable d, int cx, int cy, int size, const Col& c);
    std::vector<std::string> wrap_text(XftFont* f, const std::string& text, int maxw, int max_lines) const;

    // UI drawing
    void rebuild_layout();
    void render_all();
    void present_frame();
    void draw_top_bar(XftDraw* xd);
    void draw_sidebar(XftDraw* xd);
    void draw_video_placeholder(Drawable d, XftDraw* xd, const ViewState& vs);
    void draw_live_badge(Drawable d, XftDraw* xd, int x, int y);
    void draw_status_bar(XftDraw* xd);
    void draw_button(Drawable d, XftDraw* xd, const Rect& r, const std::string& label,
                     const Hit& hit, bool selected, bool primary = false);
    ViewState compute_view() const;
    bool controls_ready() const;
    double display_zoom() const;
    double display_brightness() const;

    // Input
    void on_event(XEvent& ev);
    void on_button_press(int mx, int my);
    void on_motion(int mx, int my);
    void on_button_release(int mx, int my);
    void on_key(XKeyEvent& kev);
    void send_control(const std::string& action, const std::string& value);
    bool status_gen_check_placeholder(const std::shared_ptr<Shared>& sh) const;
    void kick_discovery();
    void process_discovery();
    void show_notice(const std::string& text, long long ms = 9000);
    bool virtual_cam_running();
    bool start_virtual_camera();
    void stop_virtual_camera();
    void toggle_virtual_camera();
    void draw_notice(XftDraw* xd);

    // Session / state
    void connect_clicked();
    void open_session(const ParsedUrl& url, const std::string& token);
    void disconnect_internal();
    void disconnect_clicked();
    void process_shared();
    std::string cameras_label(const std::string& key) const;

    // Video decoding
    void ensure_frame_image(int w, int h);
    bool decode_image_to_frame(const std::vector<unsigned char>& jpg);
    void draw_frame_into(Drawable d, XftDraw* xd);
};

// ---------- construction / X init ----------

App::App(std::string initial_url, std::string initial_token, bool auto_connect) {
    sh_ = std::make_shared<Shared>();
    sh_->running.store(true);
    api_thread_ = std::thread(api_main, sh_);

    url_text_ = trim(initial_url);
    token_text_ = upper(trim(initial_token));
    if (token_text_.empty()) token_text_ = read_cached_token();
    init_x();
    if (auto_connect && !url_text_.empty()) {
        connect_clicked();
    } else {
        if (url_text_.empty()) {
            // No address given: look for a phone on USB, Wi-Fi or wired LAN right away.
            auto_discover_enabled_ = true;
            next_discovery_at_ = now_ms();
        }
        dirty_ = true;
    }
}

App::~App() {
    auto_discover_enabled_ = false;
    stop_virtual_camera();
    disconnect_internal();
    if (discovery_thread_.joinable()) discovery_thread_.join();
    sh_->running.store(false);
    sh_->cv.notify_all();
    if (api_thread_.joinable()) api_thread_.join();
    if (xd_win_) XftDrawDestroy(xd_win_);
    if (xd_back_) XftDrawDestroy(xd_back_);
    free_back_buffer();
    if (frame_img_) {
        XDestroyImage(frame_img_);
        frame_img_ = nullptr;
    }
    if (f_brand_) XftFontClose(dpy_, f_brand_);
    if (f_title_) XftFontClose(dpy_, f_title_);
    if (f_ui_) XftFontClose(dpy_, f_ui_);
    if (f_bold_) XftFontClose(dpy_, f_bold_);
    if (f_small_) XftFontClose(dpy_, f_small_);
    if (f_tiny_) XftFontClose(dpy_, f_tiny_);
    if (f_mono_) XftFontClose(dpy_, f_mono_);
    if (gc_) XFreeGC(dpy_, gc_);
    if (win_) XDestroyWindow(dpy_, win_);
    if (dpy_) XCloseDisplay(dpy_);
}

Col App::make_col(const char* hex) {
    Col c;
    XColor xc{};
    XRenderColor rc{};
    unsigned int r = 0, g = 0, b = 0;
    sscanf(hex, "#%02x%02x%02x", &r, &g, &b);
    xc.red = (unsigned short)(r * 257);
    xc.green = (unsigned short)(g * 257);
    xc.blue = (unsigned short)(b * 257);
    xc.flags = DoRed | DoGreen | DoBlue;
    XAllocColor(dpy_, cmap_, &xc);
    c.pixel = xc.pixel;
    rc.red = xc.red;
    rc.green = xc.green;
    rc.blue = xc.blue;
    XftColorAllocValue(dpy_, visual_, cmap_, &rc, &c.xft);
    return c;
}

XftFont* App::open_font(const char* spec) {
    XftFont* f = XftFontOpenName(dpy_, screen_, spec);
    if (!f) f = XftFontOpenName(dpy_, screen_, "fixed");
    return f;
}

void App::init_colors() {
    visual_ = DefaultVisual(dpy_, screen_);
    depth_ = DefaultDepth(dpy_, screen_);
    cmap_ = DefaultColormap(dpy_, screen_);

    // Quiet graphite ramp; one signal accent; red is reserved for the live tally/errors.
    c_bg_ = make_col("#0e0e10");
    c_surface_ = make_col("#0f0f11");
    c_surf_alt_ = make_col("#19191c");
    c_surf_high_ = make_col("#232327");
    c_border_ = make_col("#2c2c30");
    c_text_ = make_col("#ededed");
    c_muted_ = make_col("#8a8a90");
    c_body_ = make_col("#b4b4b9");
    c_accent_ = make_col("#5fd4c4");
    c_on_accent_ = make_col("#06231f");
    c_danger_ = make_col("#f47c7c");
    c_video_bg_ = make_col("#050506");
    c_divider_ = make_col("#26262a");
    c_tile_border_ = make_col("#26262a");
    c_pill_idle_bg_ = make_col("#19191c");
    c_pill_idle_fg_ = make_col("#b4b4b9");
    c_pill_live_bg_ = make_col("#19191c");
    c_pill_live_fg_ = make_col("#ededed");
    c_pill_busy_bg_ = make_col("#19191c");
    c_pill_busy_fg_ = make_col("#b4b4b9");
    c_pill_err_bg_ = make_col("#19191c");
    c_pill_err_fg_ = make_col("#f47c7c");
    c_disabled_bg_ = make_col("#121214");
    c_disabled_fg_ = make_col("#5d5d63");
    c_disabled_border_ = make_col("#1f1f22");
    c_live_red_ = make_col("#ff5a5f");
    c_badge_bg_ = make_col("#0f0f11");

    // Fast RGB->pixel lookup tables from the TrueColor visual masks.
    unsigned long rm = visual_->red_mask, gm = visual_->green_mask, bm = visual_->blue_mask;
    int rs = 0, gs = 0, bs = 0;
    while (rm && !(rm & 1)) { rm >>= 1; rs++; }
    while (gm && !(gm & 1)) { gm >>= 1; gs++; }
    while (bm && !(bm & 1)) { bm >>= 1; bs++; }
    for (int i = 0; i < 256; ++i) {
        rtab_[i] = (uint32_t)(((unsigned long)i * rm / 255UL) << rs);
        gtab_[i] = (uint32_t)(((unsigned long)i * gm / 255UL) << gs);
        btab_[i] = (uint32_t)(((unsigned long)i * bm / 255UL) << bs);
    }
}

void App::init_fonts() {
    // Noto Sans for text, Hack for figures: calm instrument, not a display face.
    XftFont* f;
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=18:weight=medium");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=18:weight=medium");
    f_brand_ = f ? f : open_font("fixed");
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=15:weight=medium");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=15:weight=medium");
    f_title_ = f ? f : open_font("fixed");
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=13:weight=regular");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=13");
    f_ui_ = f ? f : open_font("fixed");
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=13:weight=medium");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=13:weight=medium");
    f_bold_ = f ? f : f_ui_;
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=12:weight=regular");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=12");
    f_small_ = f ? f : f_ui_;
    f = XftFontOpenName(dpy_, screen_, "Noto Sans:pixelsize=11:weight=regular");
    if (!f) f = XftFontOpenName(dpy_, screen_, "sans:pixelsize=11");
    f_tiny_ = f ? f : f_small_;
    f = XftFontOpenName(dpy_, screen_, "Hack:pixelsize=12:weight=regular");
    if (!f) f = XftFontOpenName(dpy_, screen_, "monospace:pixelsize=12");
    f_mono_ = f ? f : f_ui_;
}

void App::free_back_buffer() {
    if (xd_back_) {
        XftDrawDestroy(xd_back_);
        xd_back_ = nullptr;
    }
    if (back_) {
        XFreePixmap(dpy_, back_);
        back_ = 0;
    }
}

void App::make_back_buffer() {
    free_back_buffer();
    back_ = XCreatePixmap(dpy_, win_, (unsigned)std::max(1, width_), (unsigned)std::max(1, height_),
                          (unsigned)depth_);
    xd_back_ = XftDrawCreate(dpy_, back_, visual_, cmap_);
}

void App::init_x() {
    dpy_ = XOpenDisplay(nullptr);
    if (!dpy_) {
        fprintf(stderr, "pocketcam-native: cannot open X display (is DISPLAY set?)\n");
        exit(1);
    }
    screen_ = DefaultScreen(dpy_);
    init_colors();
    init_fonts();

    win_ = XCreateSimpleWindow(dpy_, RootWindow(dpy_, screen_), 40, 40, (unsigned)width_,
                               (unsigned)height_, 0, c_border_.pixel, c_bg_.pixel);
    XStoreName(dpy_, win_, "Lensport Native");
    XClassHint ch{};
    ch.res_name = (char*)"pocketcam-native";
    ch.res_class = (char*)"LensportNative";
    XSetClassHint(dpy_, win_, &ch);
    XSizeHints* sh = XAllocSizeHints();
    if (sh) {
        sh->flags = PMinSize;
        sh->min_width = 1024;
        sh->min_height = 1012;
        XSetWMNormalHints(dpy_, win_, sh);
        XFree(sh);
    }
    wm_delete_ = XInternAtom(dpy_, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy_, win_, &wm_delete_, 1);
    XSelectInput(dpy_, win_,
                 ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask | StructureNotifyMask | FocusChangeMask);
    gc_ = XCreateGC(dpy_, win_, 0, nullptr);
    XMapWindow(dpy_, win_);
    xd_win_ = XftDrawCreate(dpy_, win_, visual_, cmap_);
    make_back_buffer();
    XFlush(dpy_);
}

// ---------- drawing primitives ----------

void App::fill_rect(Drawable d, int x, int y, int w, int h, const Col& c) {
    if (w <= 0 || h <= 0) return;
    XSetForeground(dpy_, gc_, c.pixel);
    XFillRectangle(dpy_, d, gc_, x, y, (unsigned)w, (unsigned)h);
}

void App::outline_rect(Drawable d, int x, int y, int w, int h, const Col& c) {
    if (w <= 0 || h <= 0) return;
    XSetForeground(dpy_, gc_, c.pixel);
    XDrawRectangle(dpy_, d, gc_, x, y, (unsigned)std::max(0, w - 1), (unsigned)std::max(0, h - 1));
}

void App::fill_round(Drawable d, int x, int y, int w, int h, int r, const Col& c) {
    if (w <= 0 || h <= 0) return;
    r = std::max(0, std::min(r, std::min(w, h) / 2));
    XSetForeground(dpy_, gc_, c.pixel);
    if (r == 0) {
        XFillRectangle(dpy_, d, gc_, x, y, (unsigned)w, (unsigned)h);
        return;
    }
    XFillRectangle(dpy_, d, gc_, x + r, y, (unsigned)(w - 2 * r), (unsigned)h);
    XFillRectangle(dpy_, d, gc_, x, y + r, (unsigned)w, (unsigned)(h - 2 * r));
    int d2 = 2 * r;
    XFillArc(dpy_, d, gc_, x, y, (unsigned)d2, (unsigned)d2, 90 * 64, 90 * 64);
    XFillArc(dpy_, d, gc_, x + w - d2, y, (unsigned)d2, (unsigned)d2, 0, 90 * 64);
    XFillArc(dpy_, d, gc_, x + w - d2, y + h - d2, (unsigned)d2, (unsigned)d2, 270 * 64, 90 * 64);
    XFillArc(dpy_, d, gc_, x, y + h - d2, (unsigned)d2, (unsigned)d2, 180 * 64, 90 * 64);
}

void App::stroke_round(Drawable d, int x, int y, int w, int h, int r, const Col& c) {
    if (w <= 0 || h <= 0) return;
    r = std::max(0, std::min(r, std::min(w, h) / 2));
    XSetForeground(dpy_, gc_, c.pixel);
    if (r == 0) {
        XDrawRectangle(dpy_, d, gc_, x, y, (unsigned)std::max(0, w - 1), (unsigned)std::max(0, h - 1));
        return;
    }
    XDrawLine(dpy_, d, gc_, x + r, y, x + w - r - 1, y);
    XDrawLine(dpy_, d, gc_, x + r, y + h - 1, x + w - r - 1, y + h - 1);
    XDrawLine(dpy_, d, gc_, x, y + r, x, y + h - r - 1);
    XDrawLine(dpy_, d, gc_, x + w - 1, y + r, x + w - 1, y + h - r - 1);
    int d2 = 2 * r;
    XDrawArc(dpy_, d, gc_, x, y, (unsigned)d2, (unsigned)d2, 90 * 64, 90 * 64);
    XDrawArc(dpy_, d, gc_, x + w - d2 - 1, y, (unsigned)d2, (unsigned)d2, 0, 90 * 64);
    XDrawArc(dpy_, d, gc_, x + w - d2 - 1, y + h - d2 - 1, (unsigned)d2, (unsigned)d2, 270 * 64, 90 * 64);
    XDrawArc(dpy_, d, gc_, x, y + h - d2 - 1, (unsigned)d2, (unsigned)d2, 180 * 64, 90 * 64);
}

int App::text_width(XftFont* f, const std::string& s) const {
    if (!f || s.empty()) return 0;
    XGlyphInfo gi{};
    XftTextExtentsUtf8(dpy_, f, (const FcChar8*)s.data(), (int)s.size(), &gi);
    return gi.xOff;
}

std::string App::fit_text(XftFont* f, const std::string& s, int maxw) const {
    if (maxw <= 0) return "";
    if (text_width(f, s) <= maxw) return s;
    std::string t = s;
    while (!t.empty() && text_width(f, t + "...") > maxw) {
        do {
            t.pop_back();
        } while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80);
    }
    return t + "...";
}

void App::draw_text(XftDraw* xd, XftFont* f, const Col& c, int x, int baseline,
                    const std::string& s) const {
    if (!xd || !f || s.empty()) return;
    XftDrawStringUtf8(xd, &c.xft, f, x, baseline, (const FcChar8*)s.data(), (int)s.size());
}

void App::draw_text_centered(XftDraw* xd, XftFont* f, const Col& c, int x, int y, int w, int h,
                             const std::string& s) const {
    int tw = text_width(f, s);
    int baseline = y + (h + f->ascent - f->descent) / 2;
    draw_text(xd, f, c, x + (w - tw) / 2, baseline, s);
}

void App::draw_text_right(XftDraw* xd, XftFont* f, const Col& c, int right_x, int baseline,
                          const std::string& s) const {
    draw_text(xd, f, c, right_x - text_width(f, s), baseline, s);
}

void App::draw_camera_glyph(Drawable d, int cx, int cy, int size, const Col& c) {
    XSetForeground(dpy_, gc_, c.pixel);
    int bw = size * 60 / 100, bh = size * 44 / 100;
    int bx = cx - size * 42 / 100, by = cy - bh / 2;
    XFillRectangle(dpy_, d, gc_, bx, by, (unsigned)bw, (unsigned)bh);
    XPoint pts[4] = {
        {(short)(cx + size * 17 / 100), (short)(cy - size * 2 / 100)},
        {(short)(cx + size * 44 / 100), (short)(cy - size * 25 / 100)},
        {(short)(cx + size * 44 / 100), (short)(cy + size * 25 / 100)},
        {(short)(cx + size * 17 / 100), (short)(cy + size * 2 / 100)},
    };
    XFillPolygon(dpy_, d, gc_, pts, 4, Convex, CoordModeOrigin);
}

std::vector<std::string> App::wrap_text(XftFont* f, const std::string& text, int maxw,
                                        int max_lines) const {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        std::string para = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        std::string cur;
        size_t i = 0;
        while (i < para.size()) {
            while (i < para.size() && para[i] == ' ') ++i;
            size_t j = i;
            while (j < para.size() && para[j] != ' ') ++j;
            std::string word = para.substr(i, j - i);
            i = j;
            if (word.empty()) continue;
            std::string cand = cur.empty() ? word : cur + " " + word;
            if (text_width(f, cand) <= maxw) {
                cur = cand;
            } else {
                if (!cur.empty()) lines.push_back(cur);
                cur = fit_text(f, word, maxw);
            }
        }
        if (!cur.empty()) lines.push_back(cur);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    if (lines.empty()) lines.push_back("");
    if ((int)lines.size() > max_lines) {
        lines.resize((size_t)max_lines);
        lines.back() = fit_text(f, lines.back() + "...", maxw);
    }
    return lines;
}

// ---------- state helpers ----------

bool App::controls_ready() const {
    return session_active_ && has_status_ && status_.cameraReady && status_.error.empty() &&
           status_fail_count_ < 2;
}

double App::display_zoom() const {
    if (zoom_dragging_) return drag_zoom_;
    if (zoom_optimistic_ && now_ms() < optimistic_until_) return optimistic_zoom_;
    return status_.zoom;
}

double App::display_brightness() const {
    if (brightness_dragging_) return drag_brightness_;
    if (now_ms() < brightness_optimistic_until_) return optimistic_brightness_;
    return status_.brightness;
}

std::string App::cameras_label(const std::string& key) const {
    if (key == "back") return "Back";
    if (key == "front") return "Front";
    size_t us = key.rfind('_');
    if (us != std::string::npos) {
        std::string head = key.substr(0, us), tail = key.substr(us + 1);
        bool digits = !tail.empty();
        for (char c : tail) if (!std::isdigit((unsigned char)c)) digits = false;
        if (digits && (head == "back" || head == "front")) {
            return (head == "back" ? "Back " : "Front ") + tail;
        }
    }
    return key;
}

ViewState App::compute_view() const {
    ViewState v;
    if (!session_active_) {
        if (!fatal_error_.empty()) {
            v.pill = "Not connected";
            v.tone = "error";
            v.detail = fatal_error_;
            v.title = fatal_token_problem_ ? "Pairing code rejected" : "Cannot open video";
            v.body = fatal_error_;
            v.video_error = true;
        } else {
            v.pill = "Not connected";
            v.tone = "idle";
            v.title = "No camera connected";
            v.body = "Enter the phone's address and pairing code, then press Connect. "
                     "For USB use adb forward and http://127.0.0.1:8080";
        }
        return v;
    }
    if (!has_status_) {
        if (status_fail_count_ >= 2) {
            v.pill = "Unreachable";
            v.tone = "error";
            v.detail = status_error_msg_;
            v.title = "Can't reach the phone";
            v.body = status_error_msg_;
            v.video_error = true;
        } else {
            v.pill = "Connecting";
            v.tone = "busy";
            v.detail = "Waiting for the phone";
            v.title = "Connecting to camera";
            v.body = "Looking for Lensport at http://" + url_text_;
        }
        return v;
    }
    if (!status_.error.empty()) {
        v.pill = "Camera error";
        v.tone = "error";
        v.detail = status_.error;
        v.title = "Camera unavailable";
        v.body = status_.error;
        v.video_error = true;
        return v;
    }
    if (!status_.cameraReady) {
        v.pill = "Starting camera";
        v.tone = "busy";
        v.detail = "The phone is opening the camera";
        v.title = "Starting camera";
        v.body = "Waiting for the first frames from the phone";
        return v;
    }
    if (stream_connected_) {
        v.pill = "Live";
        v.tone = "live";
        return v;
    }
    if (status_fail_count_ >= 2) {
        v.pill = "Unreachable";
        v.tone = "error";
        v.detail = status_error_msg_;
        v.title = "Can't reach the phone";
        v.body = status_error_msg_;
        v.video_error = true;
        return v;
    }
    v.pill = "Reconnecting";
    v.tone = "busy";
    v.detail = stream_msg_.empty() ? "The video stream stopped. Retrying automatically" : stream_msg_;
    v.title = "Reconnecting to video";
    v.body = v.detail;
    return v;
}

// ---------- top bar / sidebar / video / status ----------

void App::rebuild_layout() {
    int url_w = std::clamp(width_ - 24 - 108 - 8 - 76 - 8 - 136 - 8 - 300, 200, 430);
    connect_rect_ = {width_ - 24 - 108, 14, 108, 36};
    detect_rect_ = {connect_rect_.x - 8 - 76, 14, 76, 36};
    token_rect_ = {detect_rect_.x - 8 - 136, 14, 136, 36};
    url_rect_ = {token_rect_.x - 8 - url_w, 14, url_w, 36};
    video_rect_ = {0, kTopH, std::max(1, width_ - kSideW), std::max(1, height_ - kTopH - kBottomH)};
}

void App::draw_top_bar(XftDraw* xd) {
    fill_rect(back_, 0, 0, width_, kTopH, c_surface_);
    fill_rect(back_, 0, kTopH - 1, width_, 1, c_divider_);

    // Flat camera glyph as the mark, then the wordmark. No tile, no meta line.
    draw_camera_glyph(back_, 35, 32, 22, c_text_);
    int brand_base = 32 + (f_brand_->ascent - f_brand_->descent) / 2;
    draw_text(xd, f_brand_, c_text_, 58, brand_base, "Lensport");

    auto draw_field = [&](const Rect& r, const std::string& value, const std::string& placeholder,
                          bool focused, bool enabled, Act act, XftFont* font) {
        fill_round(back_, r.x, r.y, r.w, r.h, 8, enabled ? c_surf_alt_ : c_disabled_bg_);
        stroke_round(back_, r.x, r.y, r.w, r.h, 8,
                     focused ? c_accent_ : (enabled ? c_border_ : c_disabled_border_));
        bool empty = value.empty();
        std::string shown = empty ? placeholder : value;
        std::string vis = fit_text(font, shown, r.w - 24);
        const Col& tc = empty ? c_disabled_fg_ : (enabled ? c_text_ : c_muted_);
        int baseline = r.y + (r.h + font->ascent - font->descent) / 2;
        draw_text(xd, font, tc, r.x + 12, baseline, vis);
        if (focused && enabled && !empty && text_width(font, value) + 18 < r.w) {
            int cx = r.x + 12 + text_width(font, value) + 1;
            fill_rect(back_, cx, r.y + 9, 1, r.h - 18, c_accent_);
        }
        Hit h;
        h.r = r;
        h.act = act;
        h.enabled = enabled;
        hits_.push_back(h);
    };

    bool fields_enabled = !session_active_;
    draw_field(url_rect_, url_text_, "Phone address, e.g. 192.168.1.42:8080", active_field_ == 1,
               fields_enabled, Act::UrlField, f_ui_);
    draw_field(token_rect_, token_text_, "Pairing code", active_field_ == 2, fields_enabled,
               Act::TokenField, f_mono_);

    // Detect: manual re-scan for phones on USB, Wi-Fi or wired LAN.
    {
        bool enabled = !session_active_;
        fill_round(back_, detect_rect_.x, detect_rect_.y, detect_rect_.w, detect_rect_.h, 8,
                   enabled ? c_surf_alt_ : c_disabled_bg_);
        stroke_round(back_, detect_rect_.x, detect_rect_.y, detect_rect_.w, detect_rect_.h, 8,
                     enabled ? c_border_ : c_disabled_border_);
        draw_text_centered(xd, f_bold_, enabled ? c_body_ : c_disabled_fg_, detect_rect_.x,
                           detect_rect_.y, detect_rect_.w, detect_rect_.h, "Detect");
        Hit dh;
        dh.r = detect_rect_;
        dh.act = Act::Detect;
        dh.enabled = enabled;
        hits_.push_back(dh);
    }

    const std::string clabel = session_active_ ? "Disconnect" : "Connect";
    if (session_active_) {
        fill_round(back_, connect_rect_.x, connect_rect_.y, connect_rect_.w, connect_rect_.h, 8, c_surf_alt_);
        stroke_round(back_, connect_rect_.x, connect_rect_.y, connect_rect_.w, connect_rect_.h, 8, c_border_);
        draw_text_centered(xd, f_bold_, c_text_, connect_rect_.x, connect_rect_.y, connect_rect_.w,
                           connect_rect_.h, clabel);
    } else {
        fill_round(back_, connect_rect_.x, connect_rect_.y, connect_rect_.w, connect_rect_.h, 8, c_text_);
        draw_text_centered(xd, f_bold_, c_bg_, connect_rect_.x, connect_rect_.y, connect_rect_.w,
                           connect_rect_.h, clabel);
    }
    Hit ch;
    ch.r = connect_rect_;
    ch.act = Act::Connect;
    ch.enabled = true;
    hits_.push_back(ch);
}

void App::draw_button(Drawable d, XftDraw* xd, const Rect& r, const std::string& label,
                      const Hit& hit, bool selected, bool primary) {
    const Col* bg;
    const Col* fg;
    const Col* border;
    if (!hit.enabled) {
        bg = selected ? &c_surf_alt_ : &c_disabled_bg_;
        fg = &c_disabled_fg_;
        border = &c_disabled_border_;
    } else if (primary) {
        bg = &c_text_;
        fg = &c_bg_;
        border = &c_text_;
    } else if (selected) {
        bg = &c_surf_high_;
        fg = &c_text_;
        border = &c_border_;
    } else {
        bg = &c_surf_alt_;
        fg = &c_body_;
        border = &c_border_;
    }
    fill_round(d, r.x, r.y, r.w, r.h, 8, *bg);
    stroke_round(d, r.x, r.y, r.w, r.h, 8, *border);
    std::string vis = fit_text(f_bold_, label, r.w - 12);
    draw_text_centered(xd, f_bold_, *fg, r.x, r.y, r.w, r.h, vis);
    if (selected && hit.enabled && !primary) {
        // One small teal signal instead of filling every selected control with colour.
        fill_rect(d, r.x + 10, r.y + r.h - 2, r.w - 20, 2, c_accent_);
    }
}

void App::draw_sidebar(XftDraw* xd) {
    int sx = width_ - kSideW;
    fill_rect(back_, sx, kTopH, kSideW, height_ - kTopH - kBottomH, c_surface_);
    fill_rect(back_, sx, kTopH, 1, height_ - kTopH - kBottomH, c_divider_);
    int x = sx + 24;
    int right = sx + kSideW - 24;
    int cw = kSideW - 48;
    int y = kTopH + 24;
    ViewState vs = compute_view();
    bool ready = controls_ready();

    // Header: plain title on the left, quiet state text with a small semantic dot on the right.
    draw_text(xd, f_title_, c_text_, x, y + 15, "Camera controls");
    {
        int sw = text_width(f_tiny_, vs.pill);
        const Col* sc = &c_muted_;
        if (vs.tone == "live") sc = &c_text_;
        else if (vs.tone == "error") sc = &c_danger_;
        else if (vs.tone == "busy") sc = &c_body_;
        int base = y + (24 + f_tiny_->ascent - f_tiny_->descent) / 2;
        draw_text(xd, f_tiny_, *sc, right - sw, base, vs.pill);
        const Col* dotc = &c_disabled_fg_;
        if (vs.tone == "live") dotc = &c_live_red_;
        else if (vs.tone == "error") dotc = &c_danger_;
        else if (vs.tone == "busy") dotc = &c_accent_;
        fill_round(back_, right - sw - 12, y + 9, 6, 6, 3, *dotc);
    }
    y += 24;

    if (!vs.detail.empty()) {
        auto lines = wrap_text(f_tiny_, vs.detail, cw, 2);
        for (size_t i = 0; i < lines.size(); ++i) draw_text(xd, f_tiny_, c_muted_, x, y + 12 + (int)i * 16, lines[i]);
        y += 12 + (int)lines.size() * 16 + 4;
    }
    y += 8;

    // Numeric readout: one open strip with hairline, mono figures, no boxed stat cards.
    if (session_active_ && has_status_) {
        int colw = cw / 3;
        std::string vals[3];
        vals[0] = std::to_string(status_.clients);
        vals[1] = status_.fps > 0.05 ? std::to_string((int)std::lround(status_.fps)) + " fps" : "-";
        vals[2] = status_.width > 0 ? std::to_string(status_.width) + "x" + std::to_string(status_.height) : "-";
        const char* caps[3] = {"Viewers", "Frame rate", "Resolution"};
        for (int i = 0; i < 3; ++i) {
            int vx = x + i * colw;
            if (i > 0) fill_rect(back_, vx - 8, y + 2, 1, 34, c_divider_);
            draw_text(xd, f_mono_, i == 1 ? c_accent_ : c_text_, vx, y + 15, fit_text(f_mono_, vals[i], colw - 12));
            draw_text(xd, f_tiny_, c_muted_, vx, y + 33, caps[i]);
        }
        y += 42;
        fill_rect(back_, x, y, cw, 1, c_divider_);
        y += 16;
    } else {
        y += 8;
    }

    // Lens
    draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Lens");
    y += 18;
    {
        std::vector<CameraInfo> cams = (session_active_ && has_status_) ? status_.cameras
                                                                         : std::vector<CameraInfo>{};
        if (cams.empty()) {
            draw_text(xd, f_tiny_, c_disabled_fg_, x, y + 22, "No cameras reported");
        } else {
            int n = (int)cams.size();
            int gap = 8;
            int bw = (cw - gap * (n - 1)) / n;
            for (int i = 0; i < n; ++i) {
                Rect r{x + i * (bw + gap), y, bw, 36};
                bool selected = cams[i].key == status_.cameraKey;
                Hit h{r, Act::Camera, cams[i].key, ready};
                draw_button(back_, xd, r, cameras_label(cams[i].key), h, selected);
                if (h.enabled) hits_.push_back(h);
            }
        }
        y += 36 + 16;
    }

    // Torch: label + small inline note when unavailable, compact switch at the right.
    {
        bool torch_avail = session_active_ && has_status_ && status_.torchAvailable;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Torch");
        if (!torch_avail) {
            int tw = text_width(f_ui_, "Torch");
            draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base, "No flash");
        }
        Rect r{right - 64, y, 64, 32};
        Hit h{r, Act::Torch, "toggle", ready && torch_avail};
        bool on = session_active_ && has_status_ && status_.torch;
        draw_button(back_, xd, r, on ? "On" : "Off", h, on);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Stream quality
    draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Stream quality");
    y += 18;
    {
        static const char* keys[4] = {"low", "medium", "high", "ultra"};
        static const char* labels[4] = {"480p", "720p", "1080p", "4K"};
        int gap = 8;
        int bw = (cw - 3 * gap) / 4;
        for (int i = 0; i < 4; ++i) {
            Rect r{x + i * (bw + gap), y, bw, 36};
            bool selected = session_active_ && has_status_ && status_.quality == keys[i];
            Hit h{r, Act::Quality, keys[i], ready};
            draw_button(back_, xd, r, labels[i], h, selected);
            if (h.enabled) hits_.push_back(h);
        }
        y += 36 + 16;
    }

    // Frame-rate limit
    draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Frame rate");
    y += 18;
    {
        static const int limits[3] = {15, 20, 30};
        int gap = 8;
        int bw = (cw - 2 * gap) / 3;
        for (int i = 0; i < 3; ++i) {
            Rect r{x + i * (bw + gap), y, bw, 36};
            bool selected = session_active_ && has_status_ && status_.fpsLimit == limits[i];
            Hit h{r, Act::Fps, std::to_string(limits[i]), ready};
            draw_button(back_, xd, r, std::to_string(limits[i]) + " fps", h, selected);
            if (h.enabled) hits_.push_back(h);
        }
        y += 36 + 16;
    }

    // Face auto: camera face detection drives AF/AE on the largest face.
    {
        bool supported = session_active_ && has_status_ && status_.faceAutoAvailable;
        bool on = supported && status_.faceAuto;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Face auto");
        int tw = text_width(f_ui_, "Face auto");
        std::string sub;
        if (!supported) sub = "Not available";
        else if (!on) sub = "Off";
        else if (status_.faces > 0) {
            std::string count = std::to_string(status_.faces) +
                                (status_.faces == 1 ? " face" : " faces");
            if (!status_.autoFocusAvailable) sub = count + " · exposure";
            else if (status_.afState == "focused") sub = count + " · focused";
            else if (status_.afState == "focusing") sub = count + " · focusing";
            else sub = count;
        } else sub = "Searching";
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base,
                  fit_text(f_tiny_, sub, right - 64 - (x + tw + 18)));
        Rect r{right - 64, y, 64, 32};
        Hit h{r, Act::FaceAuto, "", ready && supported};
        draw_button(back_, xd, r, on ? "On" : "Off", h, on);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Autofocus: explicit AF scan + live focus state. Front lens is fixed focus.
    {
        bool supported = session_active_ && has_status_ && status_.autoFocusAvailable;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Autofocus");
        int tw = text_width(f_ui_, "Autofocus");
        std::string sub;
        if (!supported) sub = "Fixed focus";
        else if (status_.afState == "focusing") sub = "Focusing";
        else if (status_.afState == "focused") sub = "Focused";
        else if (status_.afState == "not_focused") sub = "Not focused";
        else sub = "Ready";
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base,
                  fit_text(f_tiny_, sub, right - 96 - (x + tw + 18)));
        Rect r{right - 96, y, 96, 32};
        Hit h{r, Act::Focus, "", ready && supported};
        draw_button(back_, xd, r, "Focus", h, false);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Background blur: native viewer-side portrait bokeh (fast, local to this window).
    {
        bool on = blur_view_;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Background blur");
        int tw = text_width(f_ui_, "Background blur");
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base,
                  fit_text(f_tiny_, on ? "On · viewer only" : "Off", right - 64 - (x + tw + 18)));
        Rect r{right - 64, y, 64, 32};
        Hit h{r, Act::Blur, "", ready};
        draw_button(back_, xd, r, on ? "On" : "Off", h, on);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Blur strength: 25 / 50 / 75 / 100 % (viewer-side bokeh amount)
    {
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Blur strength");
        int tw = text_width(f_ui_, "Blur strength");
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base,
                  fit_text(f_tiny_, "Viewer-side", right - 72 - (x + tw + 18)));
        Rect r{right - 72, y, 72, 32};
        Hit h{r, Act::BlurStrength, "", ready};
        draw_button(back_, xd, r, std::to_string(blur_strength_) + "%", h, false);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Mirror video (viewer-side horizontal flip; also used by the virtual camera)
    {
        bool on = mirror_view_;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Mirror video");
        int tw = text_width(f_ui_, "Mirror video");
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base,
                  fit_text(f_tiny_, on ? "On · viewer only" : "Off", right - 64 - (x + tw + 18)));
        Rect r{right - 64, y, 64, 32};
        Hit h{r, Act::Mirror, "", ready};
        draw_button(back_, xd, r, on ? "On" : "Off", h, on);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Lighting / white balance preset (tap to cycle; API accepts an exact key)
    {
        bool can = ready && status_.lightingModes.size() > 1;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Lighting");
        Rect r{right - 112, y, 112, 32};
        Hit h{r, Act::Lighting, "", can};
        std::string label = lighting_key_label(status_.lighting);
        draw_button(back_, xd, r, label, h, false);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Brightness = exposure compensation over the camera's EV range
    {
        bool avail = ready && (status_.exposureMaxEv > 0.0 || status_.exposureMinEv < 0.0);
        double b = std::clamp(display_brightness(), -1.0, 1.0);
        double ev = b >= 0.0 ? b * status_.exposureMaxEv : b * std::fabs(status_.exposureMinEv);
        draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Brightness");
        char evbuf[32];
        snprintf(evbuf, sizeof(evbuf), "%+.1f EV", ev);
        draw_text_right(xd, f_mono_, (avail || brightness_dragging_) ? c_text_ : c_disabled_fg_,
                        right, y + 12, (avail || brightness_dragging_) ? evbuf : "-");
        y += 20;
        int track_y = y + 8;
        int track_h = 4;
        fill_round(back_, x, track_y, cw, track_h, 2, c_surf_high_);
        int center_x = x + cw / 2;
        int knob_x = x + (int)std::lround((b + 1.0) * 0.5 * (double)cw);
        int x0 = std::min(center_x, knob_x), x1 = std::max(center_x, knob_x);
        if (x1 - x0 > 0) {
            fill_round(back_, x0, track_y, std::max(2, x1 - x0), track_h, 2,
                       avail ? c_accent_ : c_disabled_border_);
        }
        int hr = 6;
        fill_round(back_, knob_x - hr, track_y + track_h / 2 - hr, 2 * hr, 2 * hr, hr,
                   avail ? c_text_ : c_disabled_fg_);
        if (avail) {
            Hit h;
            h.r = {x, track_y - 10, cw, 28};
            h.act = Act::Brightness;
            h.enabled = true;
            hits_.push_back(h);
        }
        y = track_y + track_h + 16;
    }

    // Rotation (clockwise)
    draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Rotation");
    y += 18;
    {
        static const int degs[4] = {0, 90, 180, 270};
        static const char* labels[4] = {"0\xC2\xB0", "90\xC2\xB0", "180\xC2\xB0", "270\xC2\xB0"};
        int gap = 8;
        int bw = (cw - 3 * gap) / 4;
        for (int i = 0; i < 4; ++i) {
            Rect r{x + i * (bw + gap), y, bw, 36};
            bool selected = session_active_ && has_status_ && status_.rotation == degs[i];
            Hit h{r, Act::Rotate, std::to_string(degs[i]), ready};
            draw_button(back_, xd, r, labels[i], h, selected);
            if (h.enabled) hits_.push_back(h);
        }
        y += 36 + 16;
    }

    // Zoom
    {
        bool zoom_avail = ready && status_.maxZoom > 1.001;
        double z = std::clamp(display_zoom(), 0.0, 1.0);
        double maxz = (session_active_ && has_status_) ? std::max(1.0, status_.maxZoom) : 1.0;
        char ratio[32];
        snprintf(ratio, sizeof(ratio), "%.1fx", 1.0 + (maxz - 1.0) * z);
        draw_text(xd, f_tiny_, c_muted_, x, y + 11, "Zoom");
        draw_text_right(xd, f_mono_, c_text_, right, y + 12, ratio);
        y += 20;
        int track_y = y + 8;
        int track_h = 4;
        fill_round(back_, x, track_y, cw, track_h, 2, c_surf_high_);
        int fill_w = (int)std::lround(cw * z);
        if (fill_w > 0) {
            fill_round(back_, x, track_y, std::max(fill_w, 4), track_h, 2,
                       zoom_avail ? c_accent_ : c_disabled_border_);
        }
        int hx = x + (int)std::lround(cw * z);
        int hr = 6;
        Col hc = zoom_avail ? c_text_ : c_disabled_fg_;
        fill_round(back_, hx - hr, track_y + track_h / 2 - hr, 2 * hr, 2 * hr, hr, hc);
        if (zoom_avail) {
            Hit h;
            h.r = {x, track_y - 10, cw, 28};
            h.act = Act::Slider;
            h.enabled = true;
            hits_.push_back(h);
        }
        y = track_y + track_h + 16;
    }

    // Virtual camera: ffmpeg feeds the phone stream into a v4l2loopback device for OBS/Meet.
    {
        bool running = virtual_cam_running();
        bool device_ready = access(virtual_cam_device_.c_str(), F_OK) == 0 &&
                            access(virtual_cam_device_.c_str(), W_OK) == 0;
        int base = y + (32 + f_ui_->ascent - f_ui_->descent) / 2;
        draw_text(xd, f_ui_, c_text_, x, base, "Virtual camera");
        int tw = text_width(f_ui_, "Virtual camera");
        std::string sub = running ? virtual_cam_device_ : (device_ready ? "" : "No device");
        draw_text(xd, f_tiny_, c_muted_, x + tw + 10, base, fit_text(f_tiny_, sub, right - 64 - (x + tw + 18)));
        Rect r{right - 64, y, 64, 32};
        Hit h{r, Act::VirtualCam, "", running || ready};
        draw_button(back_, xd, r, running ? "On" : "Off", h, running);
        if (h.enabled) hits_.push_back(h);
        y += 32 + 16;
    }

    // Snapshot: secondary filled surface, not the primary action.
    {
        Rect r{x, y, cw, 36};
        Hit h{r, Act::Snapshot, "", ready};
        draw_button(back_, xd, r, "Save snapshot", h, false);
        if (h.enabled) hits_.push_back(h);
    }
}

void App::draw_video_placeholder(Drawable d, XftDraw* xd, const ViewState& vs) {
    int vx = video_rect_.x, vy = video_rect_.y, vw = video_rect_.w, vh = video_rect_.h;
    fill_rect(d, vx, vy, vw, vh, c_video_bg_);
    int cx = vx + vw / 2;
    int cy = vy + vh / 2;
    draw_camera_glyph(d, cx, cy - 56, 34, vs.video_error ? c_danger_ : c_disabled_fg_);
    int maxw = std::min(vw - 96, 560);
    if (maxw < 120) maxw = std::max(60, vw - 24);
    draw_text_centered(xd, f_title_, vs.video_error ? c_danger_ : c_text_, vx, cy - 20, vw, 28,
                       fit_text(f_title_, vs.title, maxw));
    auto lines = wrap_text(f_small_, vs.body, maxw, 4);
    int ly = cy + 24;
    for (const auto& ln : lines) {
        int tw = text_width(f_small_, ln);
        draw_text(xd, f_small_, c_body_, cx - tw / 2, ly, ln);
        ly += 19;
    }
}

void App::draw_live_badge(Drawable d, XftDraw* xd, int x, int y) {
    // Small tally tag, square-ish corners, sentence case, red dot only.
    Rect r{x, y, 62, 24};
    fill_round(d, r.x, r.y, r.w, r.h, 4, c_badge_bg_);
    stroke_round(d, r.x, r.y, r.w, r.h, 4, c_border_);
    XSetForeground(dpy_, gc_, c_live_red_.pixel);
    XFillArc(dpy_, d, gc_, r.x + 9, r.y + 9, 6, 6, 0, 360 * 64);
    draw_text(xd, f_tiny_, c_text_, r.x + 22, r.y + 16, "Live");
}

void App::draw_frame_into(Drawable d, XftDraw* xd) {
    if (frame_img_ && image_valid_) {
        XPutImage(dpy_, d, gc_, frame_img_, 0, 0, video_rect_.x, video_rect_.y,
                  (unsigned)frame_w_, (unsigned)frame_h_);
        draw_live_badge(d, xd, video_rect_.x + 16, video_rect_.y + 16);
    }
}

void App::draw_status_bar(XftDraw* xd) {
    int y = height_ - kBottomH;
    fill_rect(back_, 0, y, width_, kBottomH, c_bg_);
    fill_rect(back_, 0, y, width_, 1, c_divider_);
    if (!status_bar_msg_.empty()) {
        std::string msg = status_bar_msg_;
        if (msg.size() > 1 && msg.back() == '.') msg.pop_back();
        std::string vis = fit_text(f_tiny_, msg, width_ - 48);
        int base = y + (kBottomH + f_tiny_->ascent - f_tiny_->descent) / 2;
        draw_text(xd, f_tiny_, c_muted_, 24, base, vis);
    }
}

void App::render_all() {
    rebuild_layout();
    if (!back_) make_back_buffer();
    hits_.clear();
    int side_x = width_ - kSideW;

    // Base background and video area
    fill_rect(back_, 0, 0, width_, height_, c_bg_);
    ViewState vs = compute_view();
    bool show_image = image_valid_ && frame_img_ && session_active_ && has_status_ &&
                      status_.cameraReady && status_.error.empty() && stream_connected_;
    if (show_image) {
        XSetForeground(dpy_, gc_, c_video_bg_.pixel);
        XFillRectangle(dpy_, back_, gc_, video_rect_.x, video_rect_.y,
                       (unsigned)video_rect_.w, (unsigned)video_rect_.h);
        draw_frame_into(back_, xd_back_);
    } else {
        draw_video_placeholder(back_, xd_back_, vs);
    }

    draw_top_bar(xd_back_);
    draw_sidebar(xd_back_);
    draw_status_bar(xd_back_);
    draw_notice(xd_back_);
    notice_drawn_ = !notice_.empty() && now_ms() < notice_until_;
    (void)side_x;
    XCopyArea(dpy_, back_, win_, gc_, 0, 0, (unsigned)width_, (unsigned)height_, 0, 0);
    XFlush(dpy_);
    dirty_ = false;
}

void App::present_frame() {
    if (!frame_img_ || !image_valid_) return;
    XPutImage(dpy_, win_, gc_, frame_img_, 0, 0, video_rect_.x, video_rect_.y,
              (unsigned)frame_w_, (unsigned)frame_h_);
    draw_live_badge(win_, xd_win_, video_rect_.x + 16, video_rect_.y + 16);
    XFlush(dpy_);
}

// ---------- image decoding ----------

void App::ensure_frame_image(int w, int h) {
    if (frame_img_ && frame_w_ == w && frame_h_ == h) return;
    if (frame_img_) {
        XDestroyImage(frame_img_);
        frame_img_ = nullptr;
    }
    frame_w_ = frame_h_ = 0;
    image_valid_ = false;
    if (w <= 0 || h <= 0) return;
    char* data = (char*)malloc((size_t)w * (size_t)h * 4);
    if (!data) return;
    memset(data, 0, (size_t)w * (size_t)h * 4);
    frame_img_ = XCreateImage(dpy_, visual_, depth_, ZPixmap, 0, data, (unsigned)w, (unsigned)h, 32, 0);
    if (!frame_img_) {
        free(data);
        return;
    }
    frame_w_ = w;
    frame_h_ = h;
}

bool App::decode_image_to_frame(const std::vector<unsigned char>& jpg) {
    if (jpg.empty() || !frame_img_) return false;
    jpeg_decompress_struct cinfo{};
    JpegError jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, jpg.data(), (unsigned long)jpg.size());
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    cinfo.out_color_space = JCS_RGB;
    int iw = (int)cinfo.image_width, ih = (int)cinfo.image_height;
    FitRect fit = fit_rect(iw, ih, frame_w_, frame_h_);
    int denom = 1;
    // Keep ~25% extra resolution beyond the on-screen fit before bilinear scaling; aggressive
    // DCT downsampling made the preview soft.
    const int dens[4] = {8, 4, 2, 1};
    for (int d : dens) {
        int sw = (iw + d - 1) / d, sh = (ih + d - 1) / d;
        // 1080p can decode at 1/2 (960x540) for a typical 820x461 pane; the old 1.25x
        // margin forced a full 1080p decode every frame and added avoidable latency.
        if (sw >= fit.w && sh >= fit.h) {
            denom = d;
            break;
        }
    }
    cinfo.scale_num = 1;
    cinfo.scale_denom = (unsigned)denom;
    jpeg_start_decompress(&cinfo);
    int ow = (int)cinfo.output_width, oh = (int)cinfo.output_height;
    if (ow <= 0 || oh <= 0 || cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    rgb_buf_.resize((size_t)ow * (size_t)oh * 3);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = rgb_buf_.data() + (size_t)cinfo.output_scanline * (size_t)ow * 3;
        if (jpeg_read_scanlines(&cinfo, &row, 1) != 1) {
            jpeg_destroy_decompress(&cinfo);
            return false;
        }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);

    memset(frame_img_->data, 0, (size_t)frame_img_->bytes_per_line * (size_t)frame_h_);
    if (fit.w <= 0 || fit.h <= 0) return true;

    // Pass 1: bilinear resample the decoded frame to the on-screen fit rectangle.
    scaled_rgb_.assign((size_t)fit.w * (size_t)fit.h * 3, 0);
    std::vector<int> x0s((size_t)fit.w), x1s((size_t)fit.w);
    std::vector<float> wxs((size_t)fit.w);
    for (int dx = 0; dx < fit.w; ++dx) {
        float fx = ((float)dx + 0.5f) * (float)ow / (float)fit.w - 0.5f;
        int x0 = (int)std::floor(fx);
        float wx = fx - (float)x0;
        if (x0 < 0) { x0 = 0; wx = 0.0f; }
        if (x0 >= ow - 1) { x0 = ow - 1; wx = 0.0f; }
        x0s[(size_t)dx] = x0;
        x1s[(size_t)dx] = std::min(x0 + 1, ow - 1);
        wxs[(size_t)dx] = wx;
    }
    for (int dy = 0; dy < fit.h; ++dy) {
        float fy = ((float)dy + 0.5f) * (float)oh / (float)fit.h - 0.5f;
        int y0 = (int)std::floor(fy);
        float wy = fy - (float)y0;
        if (y0 < 0) { y0 = 0; wy = 0.0f; }
        if (y0 >= oh - 1) { y0 = oh - 1; wy = 0.0f; }
        int y1 = std::min(y0 + 1, oh - 1);
        const unsigned char* row0 = rgb_buf_.data() + (size_t)y0 * (size_t)ow * 3;
        const unsigned char* row1 = rgb_buf_.data() + (size_t)y1 * (size_t)ow * 3;
        unsigned char* dstRow = scaled_rgb_.data() + (size_t)dy * (size_t)fit.w * 3;
        for (int dx = 0; dx < fit.w; ++dx) {
            int x0 = x0s[(size_t)dx], x1 = x1s[(size_t)dx];
            float wx = wxs[(size_t)dx];
            float w00 = (1.0f - wx) * (1.0f - wy), w10 = wx * (1.0f - wy);
            float w01 = (1.0f - wx) * wy, w11 = wx * wy;
            const unsigned char* p00 = row0 + (size_t)x0 * 3;
            const unsigned char* p10 = row0 + (size_t)x1 * 3;
            const unsigned char* p01 = row1 + (size_t)x0 * 3;
            const unsigned char* p11 = row1 + (size_t)x1 * 3;
            unsigned char* d = dstRow + (size_t)dx * 3;
            for (int c = 0; c < 3; ++c) {
                d[c] = (unsigned char)std::clamp(
                    (int)(p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11 + 0.5f),
                    0, 255);
            }
        }
    }

    const unsigned char* src = scaled_rgb_.data();

    // Optional native background blur: downsample the frame to a tiny bokeh buffer, then in the
    // pack pass blend it over everything outside a feathered center oval. Downsample + bilinear
    // lookup is a few milliseconds at viewer resolution and runs entirely on this desktop.
    int bw = 0, bh = 0;
    std::vector<unsigned char> blur_small;
    if (blur_view_ && fit.w > 8 && fit.h > 8) {
        const int block = std::clamp((int)std::lround(4.0 + blur_strength_ * 0.20), 4, 24);
        bw = std::max(2, fit.w / block);
        bh = std::max(2, fit.h / block);
        std::vector<unsigned int> acc((size_t)bw * (size_t)bh * 3, 0), cnt((size_t)bw * (size_t)bh, 0);
        for (int y = 0; y < fit.h; ++y) {
            int by = std::min(bh - 1, y * bh / fit.h);
            const unsigned char* srow = src + (size_t)y * (size_t)fit.w * 3;
            for (int x = 0; x < fit.w; ++x) {
                int bx = std::min(bw - 1, x * bw / fit.w);
                size_t bi = (size_t)by * (size_t)bw + (size_t)bx;
                const unsigned char* p = srow + (size_t)x * 3;
                acc[bi * 3] += p[0];
                acc[bi * 3 + 1] += p[1];
                acc[bi * 3 + 2] += p[2];
                cnt[bi]++;
            }
        }
        blur_small.assign((size_t)bw * (size_t)bh * 3, 0);
        for (size_t i = 0; i < cnt.size(); ++i) {
            if (!cnt[i]) continue;
            blur_small[i * 3] = (unsigned char)(acc[i * 3] / cnt[i]);
            blur_small[i * 3 + 1] = (unsigned char)(acc[i * 3 + 1] / cnt[i]);
            blur_small[i * 3 + 2] = (unsigned char)(acc[i * 3 + 2] / cnt[i]);
        }
    }
    const bool use_blur = !blur_small.empty();
    const float cx = (float)fit.w * 0.5f, cy = (float)fit.h * 0.44f;
    const float rx = std::max(1.0f, (float)fit.w * 0.37f), ry = std::max(1.0f, (float)fit.h * 0.45f);

    // Pass 2: pack RGB into the XImage pixels (with optional feathered background blur).
    for (int dy = 0; dy < fit.h; ++dy) {
        const unsigned char* srow = src + (size_t)dy * (size_t)fit.w * 3;
        uint32_t* drow = (uint32_t*)(frame_img_->data + (size_t)(fit.y + dy) * (size_t)frame_img_->bytes_per_line) + fit.x;
        for (int dx = 0; dx < fit.w; ++dx) {
            const unsigned char* p = srow + (size_t)dx * 3;
            int out_dx = mirror_view_ ? (fit.w - 1 - dx) : dx;
            if (!use_blur) {
                drow[out_dx] = rtab_[p[0]] | gtab_[p[1]] | btab_[p[2]];
                continue;
            }
            float nx = ((float)dx + 0.5f - cx) / rx;
            float ny = ((float)dy + 0.5f - cy) / ry;
            float d = std::sqrt(nx * nx + ny * ny);
            if (d <= 0.70f) {
                drow[out_dx] = rtab_[p[0]] | gtab_[p[1]] | btab_[p[2]];
                continue;
            }
            float t = std::clamp((d - 0.70f) / 0.25f, 0.0f, 1.0f);
            float fx = ((float)dx + 0.5f) * (float)bw / (float)fit.w - 0.5f;
            float fy = ((float)dy + 0.5f) * (float)bh / (float)fit.h - 0.5f;
            int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
            float wx = fx - (float)x0, wy = fy - (float)y0;
            if (x0 < 0) { x0 = 0; wx = 0.0f; }
            if (y0 < 0) { y0 = 0; wy = 0.0f; }
            if (x0 >= bw - 1) { x0 = std::max(0, bw - 2); wx = 1.0f; }
            if (y0 >= bh - 1) { y0 = std::max(0, bh - 2); wy = 1.0f; }
            int x1 = std::min(x0 + 1, bw - 1), y1 = std::min(y0 + 1, bh - 1);
            const unsigned char* q00 = &blur_small[((size_t)y0 * (size_t)bw + (size_t)x0) * 3];
            const unsigned char* q10 = &blur_small[((size_t)y0 * (size_t)bw + (size_t)x1) * 3];
            const unsigned char* q01 = &blur_small[((size_t)y1 * (size_t)bw + (size_t)x0) * 3];
            const unsigned char* q11 = &blur_small[((size_t)y1 * (size_t)bw + (size_t)x1) * 3];
            unsigned char out[3];
            for (int c = 0; c < 3; ++c) {
                float b = q00[c] * (1 - wx) * (1 - wy) + q10[c] * wx * (1 - wy) +
                          q01[c] * (1 - wx) * wy + q11[c] * wx * wy;
                out[c] = (unsigned char)std::clamp((float)p[c] * (1.0f - t) + b * t + 0.5f, 0.0f, 255.0f);
            }
            drow[out_dx] = rtab_[out[0]] | gtab_[out[1]] | btab_[out[2]];
        }
    }
    return true;
}

// ---------- session control ----------

void App::disconnect_internal() {
    bool was_active = session_active_;
    sh_->active.store(false);
    sh_->gen++;
    int fd = -1;
    {
        std::lock_guard<std::mutex> lk(sh_->m);
        sh_->commands.clear();
        fd = sh_->stream_sock;
        sh_->stream_sock = -1;
        sh_->cv.notify_all();
    }
    if (fd >= 0) shutdown(fd, SHUT_RDWR);
    if (stream_thread_.joinable()) stream_thread_.join();
    {
        std::lock_guard<std::mutex> lk(sh_->m);
        sh_->frame.reset();
        sh_->stream_connected = false;
        sh_->stream_msg.clear();
        sh_->stream_fatal.clear();
    }
    session_active_ = false;
    has_status_ = false;
    status_ = CamStatus();
    stream_connected_ = false;
    stream_msg_.clear();
    status_fail_count_ = 0;
    status_error_msg_.clear();
    image_valid_ = false;
    zoom_dragging_ = false;
    zoom_optimistic_ = false;
    seen_frame_seq_ = sh_->frame_seq;
    (void)was_active;
}

void App::open_session(const ParsedUrl& url, const std::string& token) {
    disconnect_internal();
    fatal_error_.clear();
    fatal_token_problem_ = false;
    session_gen_ = ++gen_counter_;
    {
        std::lock_guard<std::mutex> lk(sh_->m);
        sh_->host = url.host;
        sh_->port = url.port;
        sh_->token = token;
        sh_->commands.clear();
        sh_->status = CamStatus();
        sh_->status_error.clear();
        sh_->stream_fatal.clear();
        sh_->frame.reset();
        seen_status_seq_ = sh_->status_seq;
        seen_status_err_seq_ = sh_->status_error_seq;
        seen_result_seq_ = sh_->result_seq;
        seen_stream_msg_seq_ = sh_->stream_msg_seq;
        seen_fatal_seq_ = sh_->stream_fatal_seq;
        seen_frame_seq_ = sh_->frame_seq;
        sh_->active.store(false);
        sh_->gen.store(session_gen_);
        sh_->active.store(true);
        sh_->cv.notify_all();
    }
    session_active_ = true;
    session_token_ = token;
    session_token_saved_ = false;
    url_text_ = url.base;
    token_text_ = token;
    has_status_ = false;
    status_fail_count_ = 0;
    status_bar_msg_ = "Connecting to " + url.base + " …";
    status_bar_until_ = 0;
    stream_thread_ = std::thread(stream_main, sh_, session_gen_, url.host, url.port, token);
    dirty_ = true;
}

void App::connect_clicked() {
    if (session_active_) {
        auto_discover_enabled_ = false;
        disconnect_internal();
        status_bar_msg_ = "Disconnected";
        status_bar_until_ = now_ms() + 4000;
        active_field_ = 0;
        dirty_ = true;
        return;
    }
    ParsedUrl url = parse_base_url(url_text_);
    if (!url.ok) {
        status_bar_msg_ = url.error;
        status_bar_until_ = now_ms() + 7000;
        active_field_ = 1;
        dirty_ = true;
        return;
    }
    std::string token, err;
    if (!normalize_token(token_text_, token, err)) {
        status_bar_msg_ = err;
        status_bar_until_ = now_ms() + 7000;
        active_field_ = 2;
        dirty_ = true;
        return;
    }
    open_session(url, token);
}

void App::show_notice(const std::string& text, long long ms) {
    notice_ = text;
    notice_until_ = now_ms() + ms;
    dirty_ = true;
}

bool App::virtual_cam_running() {
    if (virtual_cam_pid_ <= 0) return false;
    int status = 0;
    pid_t r = waitpid(virtual_cam_pid_, &status, WNOHANG);
    if (r == virtual_cam_pid_) {
        virtual_cam_pid_ = -1;
        return false;
    }
    if (r < 0 && errno == ECHILD) {
        virtual_cam_pid_ = -1;
        return false;
    }
    return true;
}

bool App::start_virtual_camera() {
    if (virtual_cam_running()) return true;
    if (!session_active_ || !controls_ready()) {
        show_notice("Connect to the phone camera before enabling the virtual camera");
        return false;
    }
    ParsedUrl source = parse_base_url(url_text_);
    if (!source.ok) {
        show_notice(source.error);
        return false;
    }
    if (access(virtual_cam_device_.c_str(), F_OK) != 0) {
        std::string number;
        for (size_t i = virtual_cam_device_.size(); i > 0; --i) {
            char c = virtual_cam_device_[i - 1];
            if (c >= '0' && c <= '9') number.insert(number.begin(), c);
            else break;
        }
        if (number.empty()) number = "10";
        show_notice("No " + virtual_cam_device_ +
                    " yet. Load v4l2loopback once in a terminal:\n" +
                    "sudo modprobe v4l2loopback exclusive_caps=1 card_label=\"Lensport\" video_nr=" +
                    number + "\nsudo chmod a+rw " + virtual_cam_device_ +
                    "\nThen press Virtual camera again.", 14000);
        return false;
    }
    if (access(virtual_cam_device_.c_str(), W_OK) != 0) {
        show_notice(virtual_cam_device_ +
                    " is not writable by your user. Run in a terminal:\nsudo chmod a+rw " +
                    virtual_cam_device_ + "\nThen press Virtual camera again.", 14000);
        return false;
    }
    std::string stream_url = source.base + "/video?token=" + url_encode(session_token_);
    pid_t pid = fork();
    if (pid < 0) {
        show_notice(std::string("Could not start ffmpeg: ") + strerror(errno));
        return false;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execlp("ffmpeg", "ffmpeg", "-hide_banner", "-loglevel", "warning", "-fflags", "nobuffer",
               "-flags", "low_delay", "-i", stream_url.c_str(), "-vf", "format=yuv420p",
               "-f", "v4l2", "-pix_fmt", "yuv420p", virtual_cam_device_.c_str(), (char*)nullptr);
        _exit(127);
    }
    virtual_cam_pid_ = pid;
    show_notice("Virtual camera running on " + virtual_cam_device_ +
                "\nChoose 'Lensport' in OBS (Video Capture Device) or Meet.");
    return true;
}

void App::stop_virtual_camera() {
    if (virtual_cam_pid_ <= 0) return;
    pid_t pid = virtual_cam_pid_;
    virtual_cam_pid_ = -1;
    kill(pid, SIGTERM);
    int status = 0;
    for (int i = 0; i < 20; ++i) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) return;
        usleep(50000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
}

void App::toggle_virtual_camera() {
    if (virtual_cam_running()) {
        stop_virtual_camera();
        show_notice("Virtual camera stopped");
    } else {
        start_virtual_camera();
    }
    dirty_ = true;
}

void App::draw_notice(XftDraw* xd) {
    if (notice_.empty() || now_ms() >= notice_until_) return;
    int maxw = std::min(width_ - 96, 660);
    auto lines = wrap_text(f_ui_, notice_, maxw, 5);
    int line_h = 20;
    int box_w = 0;
    for (const auto& line : lines) box_w = std::max(box_w, text_width(f_ui_, line));
    box_w = std::min(maxw + 32, box_w + 32);
    int box_h = 20 + (int)lines.size() * line_h;
    int bx = (width_ - box_w) / 2;
    int by = height_ - kBottomH - box_h - 16;
    fill_round(back_, bx, by, box_w, box_h, 10, c_surf_high_);
    stroke_round(back_, bx, by, box_w, box_h, 10, c_border_);
    int ly = by + 13 + f_ui_->ascent;
    for (const auto& line : lines) {
        draw_text(xd, f_ui_, c_text_, bx + 16, ly, line);
        ly += line_h;
    }
}

void App::kick_discovery() {
    if (discovery_running_.exchange(true)) return;
    if (discovery_thread_.joinable()) discovery_thread_.join();
    discovery_thread_ = std::thread([this]() {
        std::vector<DiscoveredCamera> found = discover_devices(1200);
        {
            std::lock_guard<std::mutex> lk(discovery_m_);
            discovery_results_ = std::move(found);
        }
        discovery_running_.store(false);
        discovery_seq_.fetch_add(1);
    });
}

void App::process_discovery() {
    uint64_t seq = discovery_seq_.load();
    if (seq != discovery_seen_seq_) {
        discovery_seen_seq_ = seq;
        std::vector<DiscoveredCamera> found;
        {
            std::lock_guard<std::mutex> lk(discovery_m_);
            found = discovery_results_;
        }
        if (!session_active_ && !found.empty()) {
            const DiscoveredCamera& chosen = found.front();
            discovery_had_result_ = true;
            url_text_ = chosen.url;
            if (token_text_.empty()) token_text_ = read_cached_token();
            status_bar_msg_ = "Found " + chosen.name + " via " + chosen.transport + " at " + chosen.url;
            status_bar_until_ = 0;
            if (auto_discover_enabled_ && !token_text_.empty()) {
                connect_clicked();
            } else if (token_text_.empty()) {
                active_field_ = 2;
            }
            dirty_ = true;
        }
    }
    if (!session_active_ && auto_discover_enabled_ && !discovery_had_result_ &&
        !discovery_running_.load() && now_ms() >= next_discovery_at_) {
        next_discovery_at_ = now_ms() + 6000;
        kick_discovery();
    }
}

void App::send_control(const std::string& action, const std::string& value) {
    if (!session_active_) return;
    Command c;
    c.gen = session_gen_;
    c.kind = "control";
    c.action = action;
    c.value = value;
    {
        std::lock_guard<std::mutex> lk(sh_->m);
        sh_->commands.push_back(c);
        sh_->cv.notify_all();
    }
    if (action == "zoom") {
        optimistic_zoom_ = std::strtod(value.c_str(), nullptr);
        zoom_optimistic_ = true;
        optimistic_until_ = now_ms() + 2500;
    }
    dirty_ = true;
}

void App::process_shared() {
    bool need_render = false;
    std::shared_ptr<std::vector<unsigned char>> new_jpg;
    {
        std::lock_guard<std::mutex> lk(sh_->m);
        if (sh_->status_seq != seen_status_seq_) {
            seen_status_seq_ = sh_->status_seq;
            if (sh_->status_gen == sh_->gen.load() && session_active_) {
                bool first_status = !has_status_;
                status_ = sh_->status;
                has_status_ = true;
                status_fail_count_ = 0;
                zoom_optimistic_ = false;
                brightness_optimistic_until_ = 0;
                if (!status_.cameraReady || !status_.error.empty()) image_valid_ = false;
                if (first_status && status_bar_msg_.rfind("Connecting to ", 0) == 0) {
                    status_bar_msg_ = "Connected to " + url_text_ + ".";
                }
                need_render = true;
            }
        }
        if (sh_->status_error_seq != seen_status_err_seq_) {
            seen_status_err_seq_ = sh_->status_error_seq;
            if (status_gen_check_placeholder(sh_)) {
                status_fail_count_++;
                status_error_msg_ = sh_->status_error;
                if (status_fail_count_ >= 2) {
                    if (!stream_connected_) image_valid_ = false;
                    need_render = true;
                }
            }
        }
        if (sh_->result_seq != seen_result_seq_) {
            seen_result_seq_ = sh_->result_seq;
            if (sh_->result_gen == sh_->gen.load() && session_active_) {
                status_bar_msg_ = sh_->result_message;
                status_bar_until_ = now_ms() + 6000;
                need_render = true;
            }
        }
        if (sh_->stream_msg_seq != seen_stream_msg_seq_) {
            seen_stream_msg_seq_ = sh_->stream_msg_seq;
            if (session_active_) {
                stream_connected_ = sh_->stream_connected;
                stream_msg_ = sh_->stream_msg;
                if (!stream_connected_) image_valid_ = false;
                need_render = true;
            }
        }
        if (sh_->stream_fatal_seq != seen_fatal_seq_) {
            seen_fatal_seq_ = sh_->stream_fatal_seq;
            if (session_active_) {
                std::string msg = sh_->stream_fatal;
                bool token_problem = lower(msg).find("pairing code") != std::string::npos ||
                                     lower(msg).find("rejected") != std::string::npos;
                // Reset shared state before clearing session_active_.
                auto_discover_enabled_ = false;
                disconnect_internal();
                fatal_error_ = msg;
                fatal_token_problem_ = token_problem;
                active_field_ = token_problem ? 2 : 1;
                status_bar_msg_ = msg;
                status_bar_until_ = now_ms() + 9000;
                need_render = true;
            }
        }
        if (sh_->frame_seq != seen_frame_seq_) {
            seen_frame_seq_ = sh_->frame_seq;
            if (session_active_ && sh_->frame && sh_->frame_gen == sh_->gen.load()) {
                new_jpg = sh_->frame;
            }
        }
    }
    if (new_jpg) {
        last_frame_jpg_ = new_jpg;
        bool can_show = controls_ready() || (has_status_ && status_.cameraReady && status_.error.empty());
        if (can_show) {
            rebuild_layout();
            ensure_frame_image(video_rect_.w, video_rect_.h);
            if (frame_img_) {
                if (decode_image_to_frame(*new_jpg)) {
                    image_valid_ = true;
                    if (!session_token_saved_ && !session_token_.empty()) {
                        write_cached_token(session_token_);
                        session_token_saved_ = true;
                    }
                    if (need_render || dirty_ || (now_ms() < notice_until_)) {
                        dirty_ = true;
                    } else {
                        present_frame();
                    }
                }
            }
        }
    }
    if (need_render) dirty_ = true;
}

// Helper to check whether a status-error update belongs to the current session.
bool App::status_gen_check_placeholder(const std::shared_ptr<Shared>& sh) const {
    return sh->status_error_gen == sh->gen.load() && session_active_;
}

// ---------- input ----------

void App::on_button_press(int mx, int my) {
    for (const Hit& h : hits_) {
        if (!h.r.contains(mx, my)) continue;
        if (h.act == Act::UrlField || h.act == Act::TokenField) {
            if (h.enabled) {
                active_field_ = (h.act == Act::UrlField) ? 1 : 2;
                dirty_ = true;
            }
            return;
        }
        if (!h.enabled) return;
        switch (h.act) {
            case Act::Connect:
                connect_clicked();
                return;
            case Act::Detect:
                if (session_active_) return;
                auto_discover_enabled_ = true;
                discovery_had_result_ = false;
                next_discovery_at_ = now_ms();
                kick_discovery();
                status_bar_msg_ = "Looking for a Lensport on USB, Wi-Fi or wired LAN";
                status_bar_until_ = 0;
                dirty_ = true;
                return;
            case Act::Camera:
                if (controls_ready() && h.arg != status_.cameraKey) send_control("camera", h.arg);
                return;
            case Act::Torch:
                if (controls_ready()) send_control("torch", status_.torch ? "off" : "on");
                return;
            case Act::Quality:
                if (controls_ready() && h.arg != status_.quality) send_control("quality", h.arg);
                return;
            case Act::Fps:
                if (controls_ready() && h.arg != std::to_string(status_.fpsLimit)) {
                    send_control("fps", h.arg);
                }
                return;
            case Act::Rotate:
                if (controls_ready() && h.arg != std::to_string(status_.rotation)) {
                    send_control("rotate", h.arg);
                }
                return;
            case Act::VirtualCam:
                toggle_virtual_camera();
                return;
            case Act::FaceAuto:
                if (controls_ready() && status_.faceAutoAvailable) {
                    send_control("face", status_.faceAuto ? "off" : "on");
                }
                return;
            case Act::Focus:
                if (controls_ready() && status_.autoFocusAvailable) {
                    send_control("focus", "trigger");
                }
                return;
            case Act::Blur:
                blur_view_ = !blur_view_;
                if (last_frame_jpg_ && frame_img_) {
                    ensure_frame_image(video_rect_.w, video_rect_.h);
                    if (frame_img_ && decode_image_to_frame(*last_frame_jpg_)) image_valid_ = true;
                }
                dirty_ = true;
                return;
            case Act::BlurStrength: {
                static const int steps[4] = {25, 50, 75, 100};
                int idx = 0;
                for (int i = 0; i < 4; ++i) if (steps[i] == blur_strength_) idx = i;
                blur_strength_ = steps[(idx + 1) % 4];
                if (last_frame_jpg_ && frame_img_ && decode_image_to_frame(*last_frame_jpg_)) image_valid_ = true;
                dirty_ = true;
                return;
            }
            case Act::Mirror:
                mirror_view_ = !mirror_view_;
                if (last_frame_jpg_ && frame_img_ && decode_image_to_frame(*last_frame_jpg_)) image_valid_ = true;
                dirty_ = true;
                return;
            case Act::Lighting: {
                if (!controls_ready() || status_.lightingModes.size() <= 1) return;
                size_t current = 0;
                for (size_t i = 0; i < status_.lightingModes.size(); ++i) {
                    if (status_.lightingModes[i] == status_.lighting) { current = i; break; }
                }
                const std::string& next = status_.lightingModes[(current + 1) % status_.lightingModes.size()];
                send_control("lighting", next);
                return;
            }
            case Act::Brightness: {
                if (!controls_ready()) return;
                brightness_dragging_ = true;
                double value = (double)(mx - h.r.x) / (double)std::max(1, h.r.w) * 2.0 - 1.0;
                drag_brightness_ = std::clamp(value, -1.0, 1.0);
                dirty_ = true;
                return;
            }
            case Act::Snapshot: {
                if (!controls_ready()) return;
                Command c;
                c.gen = session_gen_;
                c.kind = "snapshot";
                {
                    std::lock_guard<std::mutex> lk(sh_->m);
                    sh_->commands.push_back(c);
                    sh_->cv.notify_all();
                }
                status_bar_msg_ = "Saving snapshot…";
                status_bar_until_ = 0;
                dirty_ = true;
                return;
            }
            case Act::Slider: {
                if (!controls_ready()) return;
                zoom_dragging_ = true;
                double z = (double)(mx - h.r.x) / (double)std::max(1, h.r.w);
                drag_zoom_ = std::clamp(z, 0.0, 1.0);
                dirty_ = true;
                return;
            }
            default: return;
        }
    }
    if (active_field_ != 0) {
        active_field_ = 0;
        dirty_ = true;
    }
}

void App::on_motion(int mx, int my) {
    if (brightness_dragging_) {
        for (const Hit& h : hits_) {
            if (h.act == Act::Brightness) {
                double value = (double)(mx - h.r.x) / (double)std::max(1, h.r.w) * 2.0 - 1.0;
                drag_brightness_ = std::clamp(value, -1.0, 1.0);
                dirty_ = true;
                return;
            }
        }
        return;
    }
    if (!zoom_dragging_) return;
    for (const Hit& h : hits_) {
        if (h.act == Act::Slider) {
            double z = (double)(mx - h.r.x) / (double)std::max(1, h.r.w);
            drag_zoom_ = std::clamp(z, 0.0, 1.0);
            dirty_ = true;
            return;
        }
    }
}

void App::on_button_release(int mx, int my) {
    (void)mx;
    (void)my;
    if (brightness_dragging_) {
        brightness_dragging_ = false;
        optimistic_brightness_ = std::clamp(drag_brightness_, -1.0, 1.0);
        brightness_optimistic_until_ = now_ms() + 2500;
        char buf[32];
        snprintf(buf, sizeof(buf), "%.3f", optimistic_brightness_);
        send_control("brightness", buf);
        dirty_ = true;
        return;
    }
    if (!zoom_dragging_) return;
    zoom_dragging_ = false;
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3f", std::clamp(drag_zoom_, 0.0, 1.0));
    send_control("zoom", buf);
    dirty_ = true;
}

void App::on_key(XKeyEvent& kev) {
    char buf[32];
    KeySym ks = 0;
    int n = XLookupString(&kev, buf, sizeof(buf) - 1, &ks, nullptr);
    bool ctrl = (kev.state & ControlMask) != 0;
    if (ctrl && (ks == XK_q || ks == XK_Q)) {
        g_run.store(false);
        return;
    }
    if (active_field_ != 0 && !session_active_) {
        std::string* field = (active_field_ == 1) ? &url_text_ : &token_text_;
        size_t limit = (active_field_ == 1) ? 180 : 20;
        if (ks == XK_Escape) {
            active_field_ = 0;
            dirty_ = true;
            return;
        }
        if (ks == XK_Tab) {
            active_field_ = (active_field_ == 1) ? 2 : 1;
            dirty_ = true;
            return;
        }
        if (ks == XK_Return || ks == XK_KP_Enter) {
            connect_clicked();
            return;
        }
        if (ctrl && (ks == XK_u || ks == XK_U)) {
            field->clear();
            dirty_ = true;
            return;
        }
        if (ctrl && (ks == XK_a || ks == XK_A)) return;
        if (ks == XK_BackSpace) {
            while (!field->empty() && ((unsigned char)field->back() & 0xC0) == 0x80) field->pop_back();
            if (!field->empty()) field->pop_back();
            dirty_ = true;
            return;
        }
        if (!ctrl && n > 0) {
            for (int i = 0; i < n; ++i) {
                unsigned char c = (unsigned char)buf[i];
                if (c >= 32 && c < 127 && field->size() < limit) field->push_back((char)c);
            }
            dirty_ = true;
        }
        return;
    }
    // No field focused: useful single-key shortcuts.
    if (!ctrl && ks == XK_s) {
        if (controls_ready()) {
            Command c;
            c.gen = session_gen_;
            c.kind = "snapshot";
            {
                std::lock_guard<std::mutex> lk(sh_->m);
                sh_->commands.push_back(c);
                sh_->cv.notify_all();
            }
            status_bar_msg_ = "Saving snapshot…";
            status_bar_until_ = 0;
            dirty_ = true;
        }
    } else if (!ctrl && ks == XK_t && controls_ready()) {
        send_control("torch", status_.torch ? "off" : "on");
    }
}

void App::on_event(XEvent& ev) {
    switch (ev.type) {
        case Expose:
            if (ev.xexpose.count == 0) {
                dirty_ = true;
            }
            break;
        case ConfigureNotify:
            if (ev.xconfigure.width != width_ || ev.xconfigure.height != height_) {
                width_ = std::max(320, ev.xconfigure.width);
                height_ = std::max(240, ev.xconfigure.height);
                make_back_buffer();
                rebuild_layout();
                ensure_frame_image(video_rect_.w, video_rect_.h);
                image_valid_ = false;
                dirty_ = true;
            }
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button1) {
                XSetInputFocus(dpy_, win_, RevertToParent, CurrentTime);
                on_button_press(ev.xbutton.x, ev.xbutton.y);
            }
            break;
        case ButtonRelease:
            if (ev.xbutton.button == Button1) on_button_release(ev.xbutton.x, ev.xbutton.y);
            break;
        case MotionNotify:
            on_motion(ev.xmotion.x, ev.xmotion.y);
            break;
        case KeyPress:
            on_key(ev.xkey);
            break;
        case ClientMessage:
            if ((Atom)ev.xclient.data.l[0] == wm_delete_) g_run.store(false);
            break;
        default:
            break;
    }
}

int App::run() {
    int xfd = ConnectionNumber(dpy_);
    while (g_run.load()) {
        while (XPending(dpy_)) {
            XEvent ev;
            XNextEvent(dpy_, &ev);
            on_event(ev);
        }
        process_shared();
        process_discovery();
        if (notice_drawn_ && now_ms() >= notice_until_) dirty_ = true;
        if (dirty_) render_all();
        pollfd pfd{xfd, POLLIN, 0};
        poll(&pfd, 1, 8);
    }
    return 0;
}

bool parse_token_arg(const std::string& raw, std::string& token, std::string& err) {
    std::string out;
    for (unsigned char c : raw) {
        if (c > ' ') out.push_back((char)std::toupper(c));
    }
    if (out.empty()) {
        err = "Enter the pairing code shown in the Lensport app (--token CODE or POCKETCAM_TOKEN).";
        return false;
    }
    if (out.size() != 6) {
        err = "The pairing code is six letters and numbers long.";
        return false;
    }
    for (unsigned char c : out) {
        if (!std::isalnum(c)) {
            err = "The pairing code should contain only letters and numbers.";
            return false;
        }
    }
    token = out;
    return true;
}

bool resolve_target(const std::string& url_in, const std::string& token_in, bool usb_only,
                    ParsedUrl& parsed, std::string& token, std::string& err) {
    std::string raw = token_in.empty() ? read_cached_token() : token_in;
    if (!parse_token_arg(raw, token, err)) return false;
    if (!url_in.empty()) {
        parsed = parse_base_url(url_in);
        if (!parsed.ok) {
            err = parsed.error;
            return false;
        }
        return true;
    }
    std::vector<DiscoveredCamera> found = usb_only ? discover_usb() : discover_devices(1200);
    if (found.empty()) {
        err = usb_only ? "No USB Lensport found. Enable USB debugging and connect the phone, or start streaming on the phone."
                       : "No Lensport found on USB, Wi-Fi or wired LAN. Start streaming on the phone and connect it.";
        return false;
    }
    parsed = parse_base_url(found.front().url);
    if (!parsed.ok) {
        err = parsed.error;
        return false;
    }
    return true;
}

bool save_snapshot_to(const std::string& host, int port, const std::string& token,
                      const std::string& path, std::string& err) {
    std::string body;
    int code = 0;
    if (!http_request(host, port, "GET", "/snapshot", token, 10000, body, code, err)) return false;
    if (code != 200) {
        std::string m = http_error_message(body);
        err = m.empty() ? ("Snapshot failed (HTTP " + std::to_string(code) + ").") : m;
        return false;
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        err = "Could not write snapshot to " + path;
        return false;
    }
    out.write(body.data(), (std::streamsize)body.size());
    if (!out.good()) {
        err = "Could not write snapshot to " + path;
        return false;
    }
    return true;
}

int run_virtual_camera_cli(const ParsedUrl& target, const std::string& token,
                           const std::string& device) {
    if (access(device.c_str(), F_OK) != 0) {
        std::string number;
        for (size_t i = device.size(); i > 0; --i) {
            char c = device[i - 1];
            if (c >= '0' && c <= '9') number.insert(number.begin(), c);
            else break;
        }
        if (number.empty()) number = "10";
        fprintf(stderr,
                "pocketcam: %s does not exist yet. Load the v4l2loopback module once (admin password needed):\n"
                "  sudo modprobe v4l2loopback exclusive_caps=1 card_label=\"Lensport\" video_nr=%s\n"
                "Then run the same command again.\n",
                device.c_str(), number.c_str());
        return 1;
    }
    if (access(device.c_str(), W_OK) != 0) {
        fprintf(stderr,
                "pocketcam: %s is not writable by your user. Give access with:\n"
                "  sudo chmod a+rw %s\n"
                "(or add yourself to the video group and log in again).\n",
                device.c_str(), device.c_str());
        return 1;
    }
    std::string stream_url = target.base + "/video?token=" + url_encode(token);
    printf("Exposing Lensport as %s. In Meet/Zoom/OBS choose the 'Lensport' camera.\n", device.c_str());
    printf("Keep this terminal open; press Ctrl+C to stop the virtual camera.\n");
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "pocketcam: could not fork ffmpeg: %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        execlp("ffmpeg", "ffmpeg", "-hide_banner", "-loglevel", "warning", "-fflags", "nobuffer",
               "-flags", "low_delay", "-i", stream_url.c_str(), "-vf", "format=yuv420p", "-f",
               "v4l2", "-pix_fmt", "yuv420p", device.c_str(), (char*)nullptr);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            fprintf(stderr, "pocketcam: waitpid failed: %s\n", strerror(errno));
            return 1;
        }
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGINT) return 130;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 130) return 130;
    fprintf(stderr,
            "pocketcam: ffmpeg exited with code %d. Check that %s is a v4l2loopback output device "
            "and that no other program is writing to it.\n",
            WIFEXITED(status) ? WEXITSTATUS(status) : -1, device.c_str());
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    std::string url, token, arg;
    std::string snapshot_path;
    std::string virtual_device = "/dev/video10";
    std::vector<std::string> controls;
    bool auto_connect = false;
    bool discover_only = false;
    bool usb_flag = false;
    bool status_only = false;
    bool virtual_camera = false;
    const char* env_token = getenv("POCKETCAM_TOKEN");
    if (env_token) token = env_token;

    for (int i = 1; i < argc; ++i) {
        arg = argv[i];
        if (arg == "--url" && i + 1 < argc) {
            url = argv[++i];
        } else if (arg == "--token" && i + 1 < argc) {
            token = argv[++i];
        } else if (arg == "--connect") {
            auto_connect = true;
        } else if (arg == "--usb") {
            usb_flag = true;
        } else if (arg == "--discover") {
            discover_only = true;
        } else if (arg == "--status") {
            status_only = true;
        } else if (arg == "--snapshot") {
            if (i + 1 >= argc) {
                fprintf(stderr, "pocketcam: --snapshot needs a destination file\n");
                return 2;
            }
            snapshot_path = argv[++i];
        } else if (arg == "--control") {
            if (i + 1 >= argc) {
                fprintf(stderr, "pocketcam: --control needs ACTION[=VALUE]\n");
                return 2;
            }
            controls.push_back(argv[++i]);
        } else if (arg == "--virtual-camera") {
            virtual_camera = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') virtual_device = argv[++i];
        } else if (arg == "--version") {
            printf("pocketcam 1.0 native C++/X11/Xft/libjpeg (RAM ~14-18 MB)\n");
            return 0;
        } else if (arg == "--help" || arg == "-h") {
            printf("Usage: pocketcam [options]\n"
                   "\n"
                   "Low-RAM native C++ client (X11/Xft/libjpeg) for Lensport.\n"
                   "With no arguments it opens the GUI and auto-detects a phone on USB, Wi-Fi or wired LAN.\n"
                   "\n"
                   "  --url ADDRESS          phone address, e.g. 192.168.1.42:8080 or http://127.0.0.1:8080\n"
                   "  --token CODE           six-character pairing code (or POCKETCAM_TOKEN; cached after first use)\n"
                   "  --connect              connect immediately when an address is given\n"
                   "  --usb                  force the USB path (adb forward); with no --url it also connects\n"
                   "  --discover             find Lensport on USB, Wi-Fi or wired LAN, print it and exit\n"
                   "  --status               print the phone's JSON status and exit\n"
                   "  --snapshot FILE        save a full-resolution JPEG and exit\n"
                   "  --control ACTION[=V]   send a control command and exit; repeatable\n"
                   "                         e.g. torch=on, camera=front, quality=high, fps=15, rotate=90, zoom=0.5\n"
                   "  --virtual-camera [DEV] expose the stream as a real camera via v4l2loopback + ffmpeg\n"
                   "                         (default /dev/video10; Ctrl+C stops it)\n"
                   "\n"
                   "Keys: type in address/code fields, Tab switches fields, Enter connects,\n"
                   "      Ctrl+Q quits, S saves a snapshot, T toggles the torch.\n");
            return 0;
        } else {
            fprintf(stderr, "pocketcam: unknown argument '%s' (try --help)\n", arg.c_str());
            return 2;
        }
    }

    if (discover_only) {
        auto found = discover_devices(1200);
        for (const auto& camera : found) {
            printf("%s\t%s\t%s\n", camera.transport.c_str(), camera.name.c_str(), camera.url.c_str());
        }
        if (found.empty()) {
            fprintf(stderr, "pocketcam: no Lensport found on USB, Wi-Fi or wired LAN\n");
            return 1;
        }
        return 0;
    }

    bool headless = status_only || !snapshot_path.empty() || !controls.empty() || virtual_camera;
    if (headless) {
        ParsedUrl target;
        std::string resolved_token, err;
        if (!resolve_target(url, token, usb_flag, target, resolved_token, err)) {
            fprintf(stderr, "pocketcam: %s\n", err.c_str());
            return 1;
        }
        if (virtual_camera) {
            return run_virtual_camera_cli(target, resolved_token, virtual_device);
        }
        if (status_only) {
            std::string body;
            int code = 0;
            if (!http_request(target.host, target.port, "GET", "/status", resolved_token, 4000, body, code, err)) {
                fprintf(stderr, "pocketcam: %s\n", err.c_str());
                return 1;
            }
            if (code != 200) {
                std::string m = http_error_message(body);
                fprintf(stderr, "pocketcam: %s\n",
                        m.empty() ? ("Phone returned HTTP " + std::to_string(code) + ".").c_str() : m.c_str());
                return 1;
            }
            printf("%s\n", body.c_str());
            return 0;
        }
        if (!snapshot_path.empty()) {
            if (!save_snapshot_to(target.host, target.port, resolved_token, snapshot_path, err)) {
                fprintf(stderr, "pocketcam: %s\n", err.c_str());
                return 1;
            }
            printf("Snapshot saved to %s\n", snapshot_path.c_str());
            return 0;
        }
        for (const auto& command : controls) {
            std::string action = command.substr(0, command.find('='));
            std::string value;
            size_t eq = command.find('=');
            if (eq != std::string::npos) value = command.substr(eq + 1);
            action = trim(action);
            if (action.empty()) {
                fprintf(stderr, "pocketcam: empty --control action\n");
                return 1;
            }
            std::string message;
            if (!api_control(target.host, target.port, resolved_token, action, value, message)) {
                fprintf(stderr, "pocketcam: %s\n", message.c_str());
                return 1;
            }
            printf("%s\n", message.c_str());
        }
        return 0;
    }

    // GUI mode.
    if (usb_flag && url.empty()) {
        auto usb = discover_usb();
        if (usb.empty()) {
            fprintf(stderr,
                    "pocketcam: no USB Lensport found. Enable USB debugging, unlock the phone and "
                    "accept the prompt, or omit --usb to auto-detect over Wi-Fi / wired LAN.\n");
            return 1;
        }
        url = usb.front().url;
        auto_connect = true;
    }
    App app(url, token, auto_connect);
    return app.run();
}
