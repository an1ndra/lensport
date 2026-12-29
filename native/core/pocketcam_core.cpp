// Lensport shared core implementation (toolkit-agnostic backend).
#include "pocketcam_core.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cmath>
#include <csignal>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <ifaddrs.h>
#include <iterator>
#include <jpeglib.h>
#include <limits.h>
#include <memory>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <setjmp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>

#include <glib.h>

namespace pocketcam {
namespace {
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

std::string url_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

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
    if (raw.empty()) { r.error = "Enter the phone address shown in the Lensport app."; return r; }
    if (raw.find("://") == std::string::npos) raw = "http://" + raw;
    if (lower(raw.substr(0, 7)) != "http://") { r.error = "The phone address must start with http://."; return r; }
    std::string rest = raw.substr(7);
    size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);
    if (rest.empty()) { r.error = "Enter a phone address such as 192.168.1.42:8080."; return r; }
    std::string host;
    int port = 8080;
    bool ipv6 = false;
    if (rest[0] == '[') {
        size_t close = rest.find(']');
        if (close == std::string::npos) { r.error = "That IPv6 address is missing a closing bracket."; return r; }
        host = rest.substr(1, close - 1);
        ipv6 = true;
        if (close + 1 < rest.size()) {
            if (rest[close + 1] != ':') { r.error = "That phone address is not valid."; return r; }
            std::string ps = rest.substr(close + 2);
            char* end = nullptr;
            long p = strtol(ps.c_str(), &end, 10);
            if (ps.empty() || !end || *end || p < 1 || p > 65535) { r.error = "That phone address is not valid."; return r; }
            port = (int)p;
        }
    } else {
        size_t colon = rest.rfind(':');
        if (colon != std::string::npos && rest.find(':') == colon) {
            host = rest.substr(0, colon);
            std::string ps = rest.substr(colon + 1);
            char* end = nullptr;
            long p = strtol(ps.c_str(), &end, 10);
            if (ps.empty() || !end || *end || p < 1 || p > 65535) { r.error = "That phone address is not valid."; return r; }
            port = (int)p;
        } else {
            host = rest;
        }
    }
    if (host.empty()) { r.error = "Enter a phone address such as 192.168.1.42:8080."; return r; }
    r.ok = true;
    r.host = host;
    r.port = port;
    r.base = "http://" + std::string(ipv6 ? "[" : "") + host + (ipv6 ? "]" : "") + ":" + std::to_string(port);
    return r;
}

bool normalize_token(const std::string& raw, std::string& token, std::string& error) {
    std::string s;
    for (unsigned char c : raw) if (c > ' ') s.push_back((char)std::toupper(c));
    if (s.empty()) { error = "Enter the pairing code shown in the Lensport app."; return false; }
    if (s.size() != 6) { error = "The pairing code is six letters and numbers long."; return false; }
    for (unsigned char c : s) if (!std::isalnum(c)) { error = "The pairing code should contain only letters and numbers."; return false; }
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
        } else out.push_back(c);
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



CamStatus parse_status(const std::string& json) {
    CamStatus s;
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

// ============================================================================================
// Sockets / HTTP / discovery / token cache
// ============================================================================================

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
    if (gai != 0) { err = std::string("unknown host (") + gai_strerror(gai) + ")"; return false; }
    long long deadline = now_ms() + timeout_ms;
    std::string last_err = "connection failed";
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno != EINPROGRESS) { last_err = strerror(errno); close(fd); continue; }
        if (rc != 0) {
            int remaining = (int)std::max(1LL, deadline - now_ms());
            pollfd pfd{fd, POLLOUT, 0};
            int pr = poll(&pfd, 1, remaining);
            if (pr <= 0) { last_err = pr == 0 ? "timed out" : strerror(errno); close(fd); continue; }
            int soerr = 0;
            socklen_t slen = sizeof(soerr);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
            if (soerr != 0) { last_err = strerror(soerr); close(fd); continue; }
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
        if (n > 0) sent += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

std::string http_error_message(const std::string& body) {
    std::string message = json_get_string(body, "message");
    if (message.empty()) message = json_get_string(body, "error");
    return message;
}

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
                      "\r\nUser-Agent: Lensport-GTK/2.0\r\nX-PocketCam-Token: " + token +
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
                    std::string low = lower(resp.substr(0, header_end));
                    size_t cl = low.find("content-length:");
                    if (cl != std::string::npos) content_length = strtol(low.c_str() + cl + 15, nullptr, 10);
                }
            }
            if (header_end != std::string::npos && content_length >= 0 &&
                resp.size() >= header_end + 4 + (size_t)content_length) complete = true;
            if (header_end == std::string::npos && resp.size() > 65536) {
                err = "invalid response from phone"; close(fd); return false;
            }
        } else if (n == 0) {
            complete = true;
        } else {
            if (errno == EINTR) continue;
            if (header_end != std::string::npos &&
                (content_length < 0 || resp.size() >= header_end + 4 + (size_t)content_length)) complete = true;
            else if (errno == EAGAIN || errno == EWOULDBLOCK) { err = "timed out"; close(fd); return false; }
            else { err = strerror(errno); close(fd); return false; }
        }
    }
    close(fd);
    header_end = resp.find("\r\n\r\n");
    if (header_end == std::string::npos) { err = "incomplete response from phone"; return false; }
    std::string head = resp.substr(0, header_end);
    std::string first = head.substr(0, head.find("\r\n"));
    int code = 0;
    size_t sp = first.find(' ');
    if (sp != std::string::npos) code = atoi(first.c_str() + sp + 1);
    if (code <= 0) { err = "invalid HTTP response from phone"; return false; }
    body = resp.substr(header_end + 4);
    if (content_length >= 0 && body.size() > (size_t)content_length) body.resize((size_t)content_length);
    status_code = code;
    return true;
}

bool api_status(const std::string& host, int port, const std::string& token, CamStatus& out, std::string& err) {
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
    if (code == 200) { message = m.empty() ? "OK" : m; return true; }
    message = m.empty() ? ("Phone rejected the request (HTTP " + std::to_string(code) + ").") : m;
    return false;
}

std::string pcd_stripped_home(const std::string& path) {
    const char* home = getenv("HOME");
    if (!home) return path;
    std::string h = home;
    if (path == h) return "~";
    if (path.rfind(h + "/", 0) == 0) return "~" + path.substr(h.size());
    return path;
}

std::string pcd_config_dir() {
    const char* xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/pocketcam";
    const char* home = getenv("HOME");
    return std::string(home ? home : ".") + "/.config/pocketcam";
}

std::string token_cache_path() { return pcd_config_dir() + "/token"; }

std::string read_cached_token() {
    std::ifstream in(token_cache_path());
    if (!in) return "";
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string token;
    for (unsigned char c : raw) if (c > ' ') token.push_back((char)std::toupper(c));
    if (token.size() != 6) return "";
    for (unsigned char c : token) if (!std::isalnum(c)) return "";
    return token;
}

void write_cached_token(const std::string& token) {
    if (token.size() != 6) return;
    std::error_code ec;
    std::filesystem::create_directories(pcd_config_dir(), ec);
    chmod(pcd_config_dir().c_str(), 0700);
    std::string path = token_cache_path();
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    ssize_t ignored = write(fd, token.data(), token.size());
    (void)ignored;
    close(fd);
    chmod(path.c_str(), 0600);
}

std::string default_snapshot_dir() {
    const char* home = getenv("HOME");
    std::string h = home ? home : ".";
    std::string pictures = h + "/Pictures";
    std::string cfg = pcd_config_dir() + "/desktop.ini";
    GKeyFile* kf = g_key_file_new();
    std::string out;
    if (g_key_file_load_from_file(kf, cfg.c_str(), G_KEY_FILE_NONE, nullptr)) {
        char* dir = g_key_file_get_string(kf, "desktop", "snapshot_dir", nullptr);
        if (dir && *dir) out = dir;
        g_free(dir);
    }
    g_key_file_free(kf);
    if (!out.empty()) return out;
    return pictures + "/Lensport";
}


constexpr int kDiscoveryPort = 47777;
const char* kDiscoveryRequest = "POCKETCAM_DISCOVER_V1";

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
        if (line.empty() || line.find(" usb:") == std::string::npos) continue;
        size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        std::string serial = line.substr(0, sp);
        std::string rest = line.substr(sp + 1);
        size_t first = rest.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        rest = rest.substr(first);
        if (rest.rfind("device", 0) != 0 && (rest.size() <= 6 || rest[6] != ' ')) continue;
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
        if (rc == 0) { port = candidate; break; }
    }
    if (port < 0) return result;
    std::string command = "adb -s " + serial + " forward tcp:" + std::to_string(port) + " tcp:8080 >/dev/null 2>&1";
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
    targets.push_back(0xFFFFFFFFu);
    ifaddrs* ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (ifaddrs* it = ifs; it; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
            if ((it->ifa_flags & IFF_BROADCAST) && it->ifa_broadaddr && it->ifa_broadaddr->sa_family == AF_INET)
                targets.push_back(ntohl(((sockaddr_in*)it->ifa_broadaddr)->sin_addr.s_addr));
            else if ((it->ifa_flags & IFF_POINTOPOINT) && it->ifa_dstaddr && it->ifa_dstaddr->sa_family == AF_INET)
                targets.push_back(ntohl(((sockaddr_in*)it->ifa_dstaddr)->sin_addr.s_addr));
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
// JPEG decode (libjpeg) + viewer-side blur (pure CPU, RGBA)
// ---------------------------------------------------------------------------------------------

struct JpegErr { jpeg_error_mgr pub; jmp_buf jb; };
void jpeg_err_exit(j_common_ptr cinfo) {
    auto* e = reinterpret_cast<JpegErr*>(cinfo->err);
    longjmp(e->jb, 1);
}

bool decode_jpeg_rgba(const std::string& jpg, Frame& out) {
    jpeg_decompress_struct cinfo{};
    JpegErr jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_err_exit;
    if (setjmp(jerr.jb)) { jpeg_destroy_decompress(&cinfo); return false; }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, reinterpret_cast<const unsigned char*>(jpg.data()), (unsigned long)jpg.size());
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) { jpeg_destroy_decompress(&cinfo); return false; }
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    int w = (int)cinfo.output_width, h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0 || cinfo.output_components != 3) { jpeg_destroy_decompress(&cinfo); return false; }
    std::vector<uint8_t> rgb((size_t)w * (size_t)h * 3);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = rgb.data() + (size_t)cinfo.output_scanline * (size_t)w * 3;
        if (jpeg_read_scanlines(&cinfo, &row, 1) != 1) { jpeg_destroy_decompress(&cinfo); return false; }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    out.width = w;
    out.height = h;
    out.rgba.resize((size_t)w * (size_t)h * 4);
    for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; ++i) {
        out.rgba[i * 4] = rgb[i * 3];
        out.rgba[i * 4 + 1] = rgb[i * 3 + 1];
        out.rgba[i * 4 + 2] = rgb[i * 3 + 2];
        out.rgba[i * 4 + 3] = 255;
    }
    return true;
}

void blur_frame(Frame& f, int strength) {
    int w = f.width, h = f.height;
    if (w < 16 || h < 16) return;
    strength = std::clamp(strength, 0, 100);
    // Strength 0..100 maps to a 4..24 px downsample block (50 = original 14).
    const int BLOCK = std::clamp((int)std::lround(4.0 + strength * 0.20), 4, 24);
    int bw = std::max(2, w / BLOCK), bh = std::max(2, h / BLOCK);
    std::vector<unsigned int> acc((size_t)bw * bh * 3, 0);
    std::vector<unsigned int> cnt((size_t)bw * bh, 0);
    for (int y = 0; y < h; ++y) {
        int by = std::min(bh - 1, y * bh / h);
        const uint8_t* row = f.rgba.data() + (size_t)y * w * 4;
        for (int x = 0; x < w; ++x) {
            int bx = std::min(bw - 1, x * bw / w);
            size_t bi = (size_t)by * bw + bx;
            const uint8_t* p = row + (size_t)x * 4;
            acc[bi * 3] += p[0]; acc[bi * 3 + 1] += p[1]; acc[bi * 3 + 2] += p[2];
            cnt[bi]++;
        }
    }
    std::vector<uint8_t> small((size_t)bw * bh * 3, 0);
    for (size_t i = 0; i < cnt.size(); ++i) {
        if (!cnt[i]) continue;
        small[i * 3] = (uint8_t)(acc[i * 3] / cnt[i]);
        small[i * 3 + 1] = (uint8_t)(acc[i * 3 + 1] / cnt[i]);
        small[i * 3 + 2] = (uint8_t)(acc[i * 3 + 2] / cnt[i]);
    }
    float cx = w * 0.5f, cy = h * 0.44f, rx = std::max(1.0f, w * 0.37f), ry = std::max(1.0f, h * 0.45f);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = f.rgba.data() + (size_t)y * w * 4;
        float ny = ((float)y + 0.5f - cy) / ry;
        for (int x = 0; x < w; ++x) {
            float nx = ((float)x + 0.5f - cx) / rx;
            float d = sqrtf(nx * nx + ny * ny);
            if (d <= 0.70f) continue;
            float t = std::clamp((d - 0.70f) / 0.25f, 0.0f, 1.0f);
            float fx = ((float)x + 0.5f) * bw / (float)w - 0.5f;
            float fy = ((float)y + 0.5f) * bh / (float)h - 0.5f;
            int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
            float wx = fx - x0, wy = fy - y0;
            if (x0 < 0) { x0 = 0; wx = 0; }
            if (y0 < 0) { y0 = 0; wy = 0; }
            if (x0 >= bw - 1) { x0 = std::max(0, bw - 2); wx = 1; }
            if (y0 >= bh - 1) { y0 = std::max(0, bh - 2); wy = 1; }
            int x1 = std::min(x0 + 1, bw - 1), y1 = std::min(y0 + 1, bh - 1);
            const uint8_t* q00 = &small[((size_t)y0 * bw + x0) * 3];
            const uint8_t* q10 = &small[((size_t)y0 * bw + x1) * 3];
            const uint8_t* q01 = &small[((size_t)y1 * bw + x0) * 3];
            const uint8_t* q11 = &small[((size_t)y1 * bw + x1) * 3];
            uint8_t* p = row + (size_t)x * 4;
            for (int c = 0; c < 3; ++c) {
                float b = q00[c] * (1 - wx) * (1 - wy) + q10[c] * wx * (1 - wy) +
                          q01[c] * (1 - wx) * wy + q11[c] * wx * wy;
                p[c] = (uint8_t)std::clamp((float)p[c] * (1.0f - t) + b * t + 0.5f, 0.0f, 255.0f);
            }
        }
    }
}

std::string core_ini_path() { return pcd_config_dir() + "/core.ini"; }

std::string ini_get(const char* key, const std::string& fallback = "") {
    GKeyFile* kf = g_key_file_new();
    std::string out = fallback;
    if (g_key_file_load_from_file(kf, core_ini_path().c_str(), G_KEY_FILE_NONE, nullptr)) {
        char* v = g_key_file_get_string(kf, "core", key, nullptr);
        if (v) { out = v; g_free(v); }
    }
    g_key_file_free(kf);
    return out;
}

bool ini_get_bool(const char* key, bool fallback = false) {
    GKeyFile* kf = g_key_file_new();
    bool out = fallback;
    if (g_key_file_load_from_file(kf, core_ini_path().c_str(), G_KEY_FILE_NONE, nullptr)) {
        GError* err = nullptr;
        gboolean v = g_key_file_get_boolean(kf, "core", key, &err);
        if (!err) out = v;
        if (err) g_error_free(err);
    }
    g_key_file_free(kf);
    return out;
}

int ini_get_int(const char* key, int fallback = 0) {
    GKeyFile* kf = g_key_file_new();
    int out = fallback;
    if (g_key_file_load_from_file(kf, core_ini_path().c_str(), G_KEY_FILE_NONE, nullptr)) {
        GError* err = nullptr;
        int v = g_key_file_get_integer(kf, "core", key, &err);
        if (!err) out = v;
        if (err) g_error_free(err);
    }
    g_key_file_free(kf);
    return out;
}

void ini_set(const char* key, const std::string& value) {
    GKeyFile* kf = g_key_file_new();
    std::string path = core_ini_path();
    g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr);
    g_key_file_set_string(kf, "core", key, value.c_str());
    std::string dir = pcd_config_dir();
    g_mkdir_with_parents(dir.c_str(), 0700);
    g_key_file_save_to_file(kf, path.c_str(), nullptr);
    g_key_file_free(kf);
}

void ini_set_bool(const char* key, bool value) {
    GKeyFile* kf = g_key_file_new();
    std::string path = core_ini_path();
    g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr);
    g_key_file_set_boolean(kf, "core", key, value);
    std::string dir = pcd_config_dir();
    g_mkdir_with_parents(dir.c_str(), 0700);
    g_key_file_save_to_file(kf, path.c_str(), nullptr);
    g_key_file_free(kf);
}

std::string default_snapshot_dir_core() {
    std::string saved = ini_get("snapshot_dir", "");
    if (!saved.empty()) return saved;
    const char* home = getenv("HOME");
    return std::string(home ? home : ".") + "/Pictures/Lensport";
}

} // anonymous

// ============================================================================================
// Core implementation
// ============================================================================================

struct Core::Impl {
    Core* q = nullptr;
    CoreListener* listener = nullptr;
    std::function<void(std::function<void()>)> post;
    std::atomic<bool> shutting{false};
    std::atomic<bool> blur_atomic{false};
    std::atomic<int> blur_strength{50};

    int session_gen = 0;
    int session_audio_unused = 0;
    bool auto_connect_pending = false;
    long poll_failures = 0;
    long last_seq = -1;
    long last_worker_frames = 0;
    long last_worker_bytes = 0;
    long long last_bitrate_ms = 0;
    long long next_poll_ms = 0;
    long long next_vcam_check = 0;
    long long reconnect_at_ms = 0;
    long long last_frame_ms = 0;
    long long degraded_since_ms = 0;
    bool status_inflight = false;
    pid_t vcam_pid = -1;

    struct Worker;
    std::mutex worker_mutex;
    std::shared_ptr<Worker> worker;

    std::mutex frame_mutex;
    std::shared_ptr<Frame> pending_frame;
    int pending_gen = -1;
    bool frame_pending = false;

    std::thread timer;

    void dispatch(std::function<void()> fn) {
        if (shutting.load()) return;
        if (post) post(std::move(fn));
    }
    void notify_state() {
        if (listener) listener->on_core_state();
    }
    void emit_toast(const std::string& title, const std::string& button = "",
                    const std::string& action = "", const std::string& arg = "") {
        dispatch([this, title, button, action, arg]() {
            if (listener && !shutting.load()) listener->on_core_toast(title, button, action, arg);
        });
    }
    void emit_entries(const std::string& url, const std::string& token, bool set_url, bool set_token) {
        dispatch([this, url, token, set_url, set_token]() {
            if (listener && !shutting.load()) listener->on_core_entries(url, token, set_url, set_token);
        });
    }
    void emit_vcam_details() {
        dispatch([this]() {
            if (listener && !shutting.load()) listener->on_core_vcam_details();
        });
    }

    void update_vcam_meta() {
        bool exists = access(q->state_.vcam_device.c_str(), F_OK) == 0;
        bool active = q->state_.vcam_active;
        q->state_.vcam_device_ready = exists;
        std::string dev = q->state_.vcam_device;
        if (active) q->state_.vcam_subtitle = dev + " active";
        else if (!exists) q->state_.vcam_subtitle = "v4l2loopback inactive";
        else if (access(dev.c_str(), W_OK) != 0) q->state_.vcam_subtitle = dev + " not writable";
        else q->state_.vcam_subtitle = dev + " ready";
    }

    void apply_status(const CamStatus& s);
    void begin_connect(const std::string& url, const std::string& tok);
    void fail_session(const std::string& message);
    void connect_clicked(const std::string& url_text, const std::string& token_text);
    void kick_poll();
    void handle_poll_result(int gen, bool ok, CamStatus st, std::string err, double latency);
    void mark_degraded(const std::string& reason);
    void schedule_reconnect();
    void reconnect_now();
    void on_stream_error(int gen, int http_code, const std::string& message);
    void on_stream_closed(int gen);
    void queue_frame(int gen, std::shared_ptr<Frame> frame);
    void consume_frame();
    void tick(long long now);
    void stop_worker();
    void start_worker(int gen);
    void detect(bool manual);
    void on_detected(std::vector<DiscoveredCamera> results, bool manual);
    void stop_vcam(bool silent);
    void monitor_vcam();
    void save_snapshot();
};

struct Core::Impl::Worker : std::enable_shared_from_this<Core::Impl::Worker> {
    Core::Impl* core;
    int gen;
    ParsedUrl url;
    std::string token;
    std::atomic<bool> stop{false};
    std::atomic<long> frame_count{0};
    std::atomic<long> byte_count{0};
    std::mutex fd_mutex;
    int fd = -1;
    std::thread thread;

    Worker(Core::Impl* c, int g, ParsedUrl u, std::string t) : core(c), gen(g), url(std::move(u)), token(std::move(t)) {}
    void start() {
        auto self = shared_from_this();
        thread = std::thread([self]() { self->run(); });
        thread.detach();
    }
    void halt() {
        stop.store(true);
        int f = -1;
        { std::lock_guard<std::mutex> lk(fd_mutex); f = fd; }
        if (f >= 0) ::shutdown(f, SHUT_RDWR);
    }
    void run();
};

void Core::Impl::Worker::run() {
    int sock = -1;
    std::string err;
    if (!connect_tcp(url.host, url.port, 4000, sock, err)) {
        if (!stop.load()) {
            Core::Impl* c = core; int g = gen;
            c->dispatch([c, g, err]() { c->on_stream_error(g, 0, err); });
        }
        return;
    }
    set_socket_timeouts(sock, 6000);
    { std::lock_guard<std::mutex> lk(fd_mutex); fd = sock; }
    std::string req = "GET /video HTTP/1.1\r\nHost: " + url.host + ":" + std::to_string(url.port) +
                      "\r\nX-PocketCam-Token: " + token +
                      "\r\nAccept: multipart/x-mixed-replace\r\nUser-Agent: Lensport-Core/1.0\r\nConnection: close\r\n\r\n";
    if (!send_all(sock, req.data(), req.size())) {
        close(sock);
        if (!stop.load()) {
            Core::Impl* c = core; int g = gen;
            c->dispatch([c, g]() { c->on_stream_closed(g); });
        }
        return;
    }
    std::string buf;
    size_t header_end = std::string::npos;
    int status_code = 0;
    char rbuf[65536];
    while (!stop.load() && header_end == std::string::npos) {
        ssize_t n = recv(sock, rbuf, sizeof(rbuf), 0);
        if (n <= 0) {
            close(sock);
            if (!stop.load()) { Core::Impl* c = core; int g = gen; c->dispatch([c, g]() { c->on_stream_closed(g); }); }
            return;
        }
        buf.append(rbuf, (size_t)n);
        header_end = buf.find("\r\n\r\n");
        if (buf.size() > 65536 && header_end == std::string::npos) { close(sock); return; }
    }
    if (stop.load()) { close(sock); return; }
    {
        std::string first = buf.substr(0, buf.find("\r\n"));
        size_t sp = first.find(' ');
        if (sp != std::string::npos) status_code = atoi(first.c_str() + sp + 1);
    }
    if (status_code != 200) {
        std::string body = buf.substr(header_end + 4);
        set_socket_timeouts(sock, 500);
        while (body.size() < 4096) {
            ssize_t n = recv(sock, rbuf, sizeof(rbuf), 0);
            if (n <= 0) break;
            body.append(rbuf, (size_t)n);
        }
        close(sock);
        std::string msg = http_error_message(body);
        if (msg.empty()) msg = "The phone rejected the video stream (HTTP " + std::to_string(status_code) + ").";
        Core::Impl* c = core; int g = gen;
        c->dispatch([c, g, status_code, msg]() { c->on_stream_error(g, status_code, msg); });
        return;
    }
    buf.erase(0, header_end + 4);
    while (!stop.load()) {
        while (true) {
            size_t he = buf.find("\r\n\r\n");
            if (he == std::string::npos) break;
            std::string header = buf.substr(0, he);
            if (header.rfind("--frame", 0) != 0) {
                size_t p = buf.find("--frame");
                if (p != std::string::npos) { buf.erase(0, p); continue; }
                buf.erase(0, he + 4);
                continue;
            }
            long long length = -1;
            std::string low = lower(header);
            size_t cl = low.find("content-length:");
            if (cl != std::string::npos) length = strtoll(low.c_str() + cl + 15, nullptr, 10);
            size_t body_start = he + 4, body_end = 0;
            if (length > 0) {
                body_end = body_start + (size_t)length;
                if (buf.size() < body_end) break;
            } else {
                size_t eoi = buf.find("\xff\xd9", body_start);
                if (eoi == std::string::npos) break;
                body_end = eoi + 2;
            }
            std::string jpg = buf.substr(body_start, body_end - body_start);
            buf.erase(0, body_end);
            if (buf.rfind("\r\n", 0) == 0) buf.erase(0, 2);
            ++frame_count;
            byte_count += (long)jpg.size();
            auto frame = std::make_shared<Frame>();
            if (!decode_jpeg_rgba(jpg, *frame)) continue;
            if (core->blur_atomic.load()) blur_frame(*frame, core->blur_strength.load());
            core->queue_frame(gen, frame);
        }
        ssize_t n = recv(sock, rbuf, sizeof(rbuf), 0);
        if (n > 0) buf.append(rbuf, (size_t)n);
        else if (n == 0) break;
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
    }
    close(sock);
    if (!stop.load()) {
        Core::Impl* c = core; int g = gen;
        c->dispatch([c, g]() { c->on_stream_closed(g); });
    }
}

void Core::Impl::queue_frame(int gen, std::shared_ptr<Frame> frame) {
    bool should_post = false;
    {
        std::lock_guard<std::mutex> lk(frame_mutex);
        if (gen != session_gen || shutting.load()) return;
        pending_frame = frame;
        pending_gen = gen;
        if (!frame_pending) { frame_pending = true; should_post = true; }
    }
    if (should_post) dispatch([this]() { consume_frame(); });
}

void Core::Impl::consume_frame() {
    std::shared_ptr<Frame> frame;
    int gen = -1;
    {
        std::lock_guard<std::mutex> lk(frame_mutex);
        frame = pending_frame;
        pending_frame.reset();
        gen = pending_gen;
        frame_pending = false;
    }
    if (!frame || gen != session_gen || !q->state_.active) return;
    if (q->state_.mirror) {
        int w = frame->width, h = frame->height;
        uint8_t* row = frame->rgba.data();
        for (int y = 0; y < h; ++y, row += (size_t)w * 4) {
            for (int x = 0; x < w / 2; ++x) {
                uint8_t* a = row + (size_t)x * 4;
                uint8_t* b = row + (size_t)(w - 1 - x) * 4;
                for (int c = 0; c < 4; ++c) std::swap(a[c], b[c]);
            }
        }
    }
    static uint64_t seq = 0;
    frame->seq = ++seq;
    if (!q->state_.has_frame) {
        q->state_.has_frame = true;
        last_frame_ms = now_ms();
        if (q->state_.state == ConnState::Connecting) {
            q->state_.state = ConnState::Streaming;
            q->state_.degraded_reason.clear();
            if (auto_connect_pending) {
                auto_connect_pending = false;
                emit_toast("Connected to " + q->endpoint());
            }
            notify_state();
        } else if (q->state_.state == ConnState::Degraded) {
            q->state_.state = ConnState::Streaming;
            q->state_.degraded_reason.clear();
            reconnect_at_ms = 0;
            notify_state();
        }
    } else {
        last_frame_ms = now_ms();
        if (q->state_.state == ConnState::Degraded) {
            q->state_.state = ConnState::Streaming;
            q->state_.degraded_reason.clear();
            reconnect_at_ms = 0;
            notify_state();
        }
    }
    if (listener) listener->on_core_frame(frame);
}

void Core::Impl::start_worker(int gen) {
    auto w = std::make_shared<Worker>(this, gen, parse_base_url(q->state_.base_url), q->state_.token);
    { std::lock_guard<std::mutex> lk(worker_mutex); worker = w; }
    w->start();
}

void Core::Impl::stop_worker() {
    std::shared_ptr<Worker> w;
    { std::lock_guard<std::mutex> lk(worker_mutex); w = worker; worker.reset(); }
    if (w) w->halt();
    {
        std::lock_guard<std::mutex> lk(frame_mutex);
        pending_frame.reset();
        frame_pending = false;
        pending_gen = -1;
    }
}

void Core::Impl::apply_status(const CamStatus& s) {
    q->state_.status = s;
    q->state_.camera_ready = s.cameraReady;
    std::shared_ptr<Worker> w;
    { std::lock_guard<std::mutex> lk(worker_mutex); w = worker; }
    long local = w ? w->frame_count.load() : 0;
    long delta_seq = last_seq >= 0 ? s.frameSeq - last_seq : 0;
    long delta_local = local - last_worker_frames;
    if (last_seq >= 0 && delta_local >= 0 && delta_seq > delta_local)
        q->state_.dropped_frames += std::max(0L, delta_seq - delta_local);
    last_seq = s.frameSeq;
    last_worker_frames = local;
    q->state_.worker_frames = local;
    long long now = now_ms();
    if (w && last_bitrate_ms > 0 && now > last_bitrate_ms) {
        long bytes = w->byte_count.load();
        long delta = bytes - last_worker_bytes;
        double dt = (double)(now - last_bitrate_ms) / 1000.0;
        if (delta >= 0 && dt > 0.2) q->state_.bitrate_bps = (double)delta * 8.0 / dt;
        last_worker_bytes = bytes;
    }
    last_bitrate_ms = now;
    notify_state();
}

void Core::Impl::connect_clicked(const std::string& url_text, const std::string& token_text) {
    ParsedUrl pu = parse_base_url(url_text);
    std::string norm, err;
    if (!pu.ok) { q->state_.page_status = pu.error; notify_state(); emit_toast(pu.error); return; }
    if (!normalize_token(token_text, norm, err)) { q->state_.page_status = err; notify_state(); emit_toast(err); return; }
    emit_entries(pu.base, norm, true, true);
    q->state_.transport_hint.clear();
    begin_connect(pu.base, norm);
}

void Core::Impl::begin_connect(const std::string& url, const std::string& tok) {
    stop_vcam(true);
    stop_worker();
    ++session_gen;
    q->state_.base_url = url;
    q->state_.token = tok;
    q->state_.active = true;
    q->state_.camera_ready = false;
    q->state_.status = CamStatus();
    q->state_.page_status.clear();
    q->state_.error_message.clear();
    q->state_.degraded_reason.clear();
    q->state_.latency_ms = -1;
    q->state_.dropped_frames = 0;
    q->state_.bitrate_bps = 0;
    q->state_.worker_frames = 0;
    q->state_.has_frame = false;
    q->state_.state = ConnState::Connecting;
    poll_failures = 0;
    status_inflight = false;
    last_seq = -1;
    last_worker_frames = 0;
    last_worker_bytes = 0;
    last_bitrate_ms = 0;
    last_frame_ms = 0;
    reconnect_at_ms = 0;
    next_poll_ms = 0;
    next_vcam_check = 0;
    notify_state();
    int gen = session_gen;
    ParsedUrl pu = parse_base_url(url);
    std::thread([this, gen, pu, tok]() {
        CamStatus st;
        std::string err;
        long long t0 = now_ms();
        bool ok = pu.ok && api_status(pu.host, pu.port, tok, st, err);
        double lat = (double)(now_ms() - t0);
        dispatch([this, gen, ok, st, err, lat]() {
            if (gen != session_gen || !q->state_.active) return;
            if (!ok) { fail_session(err); return; }
            q->state_.latency_ms = lat;
            write_cached_token(q->state_.token);
            apply_status(st);
            start_worker(gen);
            next_poll_ms = now_ms() + 1000;
        });
    }).detach();
}

void Core::Impl::fail_session(const std::string& message) {
    q->state_.active = false;
    ++session_gen;
    stop_worker();
    stop_vcam(true);
    q->state_.state = ConnState::Error;
    q->state_.error_message = message;
    q->state_.page_status = message;
    notify_state();
    emit_toast(message);
}

void Core::Impl::kick_poll() {
    if (!q->state_.active || status_inflight || q->state_.base_url.empty()) return;
    status_inflight = true;
    int gen = session_gen;
    std::string url = q->state_.base_url, tok = q->state_.token;
    std::thread([this, gen, url, tok]() {
        ParsedUrl pu = parse_base_url(url);
        CamStatus st;
        std::string err;
        long long t0 = now_ms();
        bool ok = pu.ok && api_status(pu.host, pu.port, tok, st, err);
        double lat = (double)(now_ms() - t0);
        dispatch([this, gen, ok, st, err, lat]() { handle_poll_result(gen, ok, st, err, lat); });
    }).detach();
}

void Core::Impl::handle_poll_result(int gen, bool ok, CamStatus st, std::string err, double latency) {
    status_inflight = false;
    if (gen != session_gen || !q->state_.active) return;
    if (ok) {
        poll_failures = 0;
        q->state_.latency_ms = latency;
        apply_status(st);
    } else {
        ++poll_failures;
        if (poll_failures >= 3 && q->state_.state == ConnState::Streaming)
            mark_degraded("Stream unstable — phone status timed out");
    }
}

void Core::Impl::mark_degraded(const std::string& reason) {
    q->state_.degraded_reason = reason;
    if (q->state_.state == ConnState::Streaming || q->state_.state == ConnState::Connecting) {
        q->state_.state = ConnState::Degraded;
        degraded_since_ms = now_ms();
        notify_state();
    } else if (q->state_.state == ConnState::Degraded) {
        notify_state();
    }
    schedule_reconnect();
}

void Core::Impl::schedule_reconnect() {
    if (reconnect_at_ms != 0 || !q->state_.active || shutting.load()) return;
    reconnect_at_ms = now_ms() + 1500;
}

void Core::Impl::reconnect_now() {
    if (q->state_.base_url.empty() || q->state_.token.empty()) return;
    reconnect_at_ms = 0;
    begin_connect(q->state_.base_url, q->state_.token);
}

void Core::Impl::on_stream_error(int gen, int http_code, const std::string& message) {
    if (gen != session_gen || !q->state_.active) return;
    if (http_code == 401) {
        fail_session(message.empty() ? "The pairing code was rejected. Check the code shown on the phone." : message);
    } else {
        mark_degraded(message.empty() ? "Stream connection failed" : message);
    }
}

void Core::Impl::on_stream_closed(int gen) {
    if (gen != session_gen || !q->state_.active) return;
    mark_degraded("Stream unstable — connection closed");
}

void Core::Impl::tick(long long now) {
    if (shutting.load() || !q->state_.active) return;
    if (now >= next_poll_ms) {
        next_poll_ms = now + 1000;
        kick_poll();
    }
    if (q->state_.state == ConnState::Streaming && q->state_.has_frame && last_frame_ms > 0) {
        double gap = (double)(now - last_frame_ms) / 1000.0;
        if (gap > 3.0) {
            char b[96];
            snprintf(b, sizeof(b), "Stream unstable — frames delayed %.1fs", gap);
            mark_degraded(b);
        }
    }
    if (reconnect_at_ms != 0 && now >= reconnect_at_ms) {
        reconnect_at_ms = 0;
        if (q->state_.state == ConnState::Degraded) reconnect_now();
    }
    if (q->state_.vcam_active && now >= next_vcam_check) {
        next_vcam_check = now + 1200;
        monitor_vcam();
    }
}

void Core::Impl::detect(bool manual) {
    if (q->state_.active || q->state_.discovering) return;
    q->state_.discovering = true;
    q->state_.page_status = "Searching for Lensport over USB, Wi-Fi and wired LAN…";
    notify_state();
    std::thread([this, manual]() {
        auto results = discover_devices(1200);
        dispatch([this, results, manual]() { on_detected(results, manual); });
    }).detach();
}

void Core::Impl::on_detected(std::vector<DiscoveredCamera> results, bool manual) {
    q->state_.discovering = false;
    if (results.empty()) {
        q->state_.page_status = "No Lensport found. Start streaming on the phone, then check USB or the same network.";
        notify_state();
        if (manual) emit_toast(q->state_.page_status);
        return;
    }
    const DiscoveredCamera cam = results.front();
    q->state_.transport_hint = cam.transport;
    emit_entries(cam.url, "", true, false);
    std::string tok = read_cached_token();
    if (!tok.empty()) emit_entries("", tok, false, true);
    q->state_.page_status = "Found " + cam.name + " over " + cam.transport + " · " + cam.url;
    if (!tok.empty()) {
        ParsedUrl pu = parse_base_url(cam.url);
        std::string norm, err;
        if (normalize_token(tok, norm, err) && pu.ok) { begin_connect(pu.base, norm); return; }
    }
    notify_state();
}

void Core::Impl::stop_vcam(bool silent) {
    bool was = q->state_.vcam_active;
    q->state_.vcam_active = false;
    if (vcam_pid > 0) {
        kill(vcam_pid, SIGTERM);
        int status = 0;
        for (int i = 0; i < 10; ++i) {
            if (waitpid(vcam_pid, &status, WNOHANG) == vcam_pid) break;
            usleep(20000);
        }
        vcam_pid = -1;
    }
    update_vcam_meta();
    if (was && !silent) {
        notify_state();
        emit_toast("Virtual camera stopped");
    }
}

void Core::Impl::monitor_vcam() {
    if (!q->state_.vcam_active || vcam_pid <= 0) return;
    int status = 0;
    if (waitpid(vcam_pid, &status, WNOHANG) == vcam_pid) {
        q->state_.vcam_active = false;
        vcam_pid = -1;
        update_vcam_meta();
        notify_state();
        emit_toast("Virtual camera stopped (ffmpeg exited)");
    }
}

void Core::Impl::save_snapshot() {
    if (!(q->state_.state == ConnState::Streaming || q->state_.state == ConnState::Degraded)) {
        emit_toast("Connect to the phone first");
        return;
    }
    if (q->state_.saving_snapshot) return;
    q->state_.saving_snapshot = true;
    notify_state();
    int gen = session_gen;
    std::string url = q->state_.base_url, tok = q->state_.token, dir = q->state_.snapshot_dir;
    std::thread([this, gen, url, tok, dir]() {
        bool ok = false;
        std::string saved_path, message;
        ParsedUrl pu = parse_base_url(url);
        if (pu.ok) {
            std::string body, err;
            int code = 0;
            if (!http_request(pu.host, pu.port, "GET", "/snapshot", tok, 10000, body, code, err)) {
                message = err;
            } else if (code != 200) {
                std::string m = http_error_message(body);
                message = m.empty() ? ("Snapshot failed (HTTP " + std::to_string(code) + ").") : m;
            } else {
                std::error_code ec;
                std::filesystem::create_directories(dir, ec);
                time_t t = time(nullptr);
                tm lt{};
                localtime_r(&t, &lt);
                char name[96];
                strftime(name, sizeof(name), "snapshot_%Y-%m-%d_%H-%M-%S.jpg", &lt);
                saved_path = dir + "/" + name;
                std::ofstream f(saved_path, std::ios::binary);
                if (f) { f.write(body.data(), (std::streamsize)body.size()); ok = f.good(); }
                if (!ok) message = "Could not write snapshot to " + saved_path;
            }
        } else {
            message = pu.error;
        }
        dispatch([this, gen, ok, saved_path, message, dir]() {
            q->state_.saving_snapshot = false;
            if (gen != session_gen) { notify_state(); return; }
            notify_state();
            if (ok) emit_toast("Snapshot saved to " + q->stripped_home(saved_path), "Open Folder", "open_folder", dir);
            else emit_toast("Snapshot failed: " + message);
        });
    }).detach();
}

// ============================================================================================
// Core public API
// ============================================================================================

Core::Core() : impl_(new Impl()) {
    impl_->q = this;
    state_.snapshot_dir = default_snapshot_dir_core();
    state_.blur_enabled = ini_get_bool("blur", false);
    impl_->blur_atomic.store(state_.blur_enabled);
    state_.blur_strength = std::clamp(ini_get_int("blur_strength", 50), 0, 100);
    impl_->blur_strength.store(state_.blur_strength);
    state_.mirror = ini_get_bool("mirror", false);
    state_.preferred_ui = preferred_ui();
    state_.vcam_device = "/dev/video10";
    impl_->update_vcam_meta();
    impl_->timer = std::thread([this]() {
        while (!impl_->shutting.load()) {
            for (int i = 0; i < 5 && !impl_->shutting.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            if (impl_->shutting.load()) break;
            long long now = now_ms();
            impl_->dispatch([this, now]() { impl_->tick(now); });
        }
    });
}

Core::~Core() {
    shutdown();
    if (impl_->timer.joinable()) impl_->timer.join();
}

void Core::set_listener(CoreListener* listener) { impl_->listener = listener; }

void Core::set_dispatcher(std::function<void(std::function<void()>)> post_to_ui) {
    impl_->post = std::move(post_to_ui);
}

void Core::shutdown() {
    if (impl_->shutting.exchange(true)) return;
    impl_->stop_vcam(true);
    ++impl_->session_gen;
    impl_->stop_worker();
    state_.active = false;
}

void Core::start(const std::string& initial_url, const std::string& initial_token,
                 bool auto_connect, bool usb) {
    std::string tok = initial_token;
    if (tok.empty()) tok = read_cached_token();
    if (tok.empty()) tok = state_.token;
    state_.token = tok;
    ParsedUrl pu;
    if (!initial_url.empty()) {
        pu = parse_base_url(initial_url);
        if (!pu.ok) { state_.page_status = pu.error; impl_->notify_state(); return; }
        state_.base_url = pu.base;
        impl_->emit_entries(pu.base, tok, true, !tok.empty());
        if (!tok.empty() && (auto_connect || true)) {
            impl_->auto_connect_pending = true;
            impl_->begin_connect(pu.base, tok);
        }
        return;
    }
    if (usb) {
        impl_->detect(true);
        return;
    }
    impl_->detect(false);
}

void Core::connect(const std::string& url_text, const std::string& token_text) {
    impl_->connect_clicked(url_text, token_text);
}

void Core::disconnect() {
    bool was_active = state_.active;
    state_.active = false;
    ++impl_->session_gen;
    impl_->stop_worker();
    impl_->stop_vcam(true);
    state_.status = CamStatus();
    state_.camera_ready = false;
    state_.latency_ms = -1;
    state_.dropped_frames = 0;
    state_.bitrate_bps = 0;
    state_.worker_frames = 0;
    state_.has_frame = false;
    state_.degraded_reason.clear();
    state_.error_message.clear();
    state_.state = ConnState::Disconnected;
    impl_->last_seq = -1;
    impl_->last_worker_frames = 0;
    impl_->last_worker_bytes = 0;
    impl_->reconnect_at_ms = 0;
    impl_->notify_state();
    if (was_active) impl_->emit_toast("Disconnected");
}

void Core::reconnect() { impl_->reconnect_now(); }

void Core::detect(bool manual) { impl_->detect(manual); }

void Core::send_control(const std::string& action, const std::string& value) {
    if (!state_.active || state_.base_url.empty() || state_.token.empty()) return;
    int gen = impl_->session_gen;
    std::string url = state_.base_url, tok = state_.token;
    std::thread([this, gen, url, tok, action, value]() {
        ParsedUrl pu = parse_base_url(url);
        std::string msg;
        bool ok = pu.ok && api_control(pu.host, pu.port, tok, action, value, msg);
        impl_->dispatch([this, gen, ok, msg]() {
            if (gen != impl_->session_gen || !state_.active) return;
            if (!ok) impl_->emit_toast(msg);
            impl_->kick_poll();
        });
    }).detach();
}

void Core::set_quality_index(int index) {
    static const char* keys[4] = {"low", "medium", "high", "ultra"};
    if (index >= 0 && index < 4) send_control("quality", keys[index]);
}
void Core::set_fps_value(int fps) { send_control("fps", std::to_string(fps)); }
void Core::set_torch(bool on) { send_control("torch", on ? "on" : "off"); }
void Core::set_face_auto(bool on) { send_control("face", on ? "on" : "off"); }
void Core::trigger_focus() { send_control("focus", "trigger"); }
void Core::set_lighting_index(int index) {
    if (index >= 0 && (size_t)index < state_.status.lightingModes.size())
        send_control("lighting", state_.status.lightingModes[(size_t)index]);
}
void Core::set_rotation(int degrees) { send_control("rotate", std::to_string(degrees)); }
void Core::set_camera(const std::string& key) { send_control("camera", key); }
void Core::switch_camera() { send_control("camera", "switch"); }
void Core::set_brightness_normalized(double normalized) {
    char b[32];
    snprintf(b, sizeof(b), "%.3f", std::clamp(normalized, -1.0, 1.0));
    send_control("brightness", b);
}
void Core::set_zoom_normalized(double normalized) {
    char b[32];
    snprintf(b, sizeof(b), "%.3f", std::clamp(normalized, 0.0, 1.0));
    send_control("zoom", b);
}

void Core::set_blur(bool on) {
    state_.blur_enabled = on;
    impl_->blur_atomic.store(on);
    ini_set_bool("blur", on);
    impl_->notify_state();
}

void Core::set_blur_strength(int percent) {
    state_.blur_strength = std::clamp(percent, 0, 100);
    impl_->blur_strength.store(state_.blur_strength);
    ini_set("blur_strength", std::to_string(state_.blur_strength));
    impl_->notify_state();
}

void Core::set_mirror(bool on) {
    state_.mirror = on;
    ini_set_bool("mirror", on);
    impl_->notify_state();
    if (state_.vcam_active) {
        // Restart ffmpeg so the virtual camera picks up the hflip filter.
        impl_->stop_vcam(true);
        set_virtual_camera(true);
    }
}

void Core::set_snapshot_dir(const std::string& dir) {
    state_.snapshot_dir = dir;
    ini_set("snapshot_dir", dir);
    impl_->notify_state();
}

void Core::save_snapshot() { impl_->save_snapshot(); }

void Core::set_virtual_camera(bool on) {
    if (on) {
        bool stream = state_.state == ConnState::Streaming || state_.state == ConnState::Degraded;
        if (!stream) { impl_->emit_toast("Connect to the phone first"); impl_->notify_state(); return; }
        if (access(state_.vcam_device.c_str(), F_OK) != 0) {
            impl_->emit_toast("Virtual camera unavailable — v4l2loopback module not loaded");
            impl_->emit_vcam_details();
            impl_->notify_state();
            return;
        }
        if (access(state_.vcam_device.c_str(), W_OK) != 0) {
            impl_->emit_toast(state_.vcam_device + " is not writable — run: sudo chmod a+rw " + state_.vcam_device);
            impl_->notify_state();
            return;
        }
        std::string url = diag_url();
        if (url.empty()) return;
        pid_t pid = fork();
        if (pid == 0) {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > 2) close(devnull);
            }
            execlp("ffmpeg", "ffmpeg", "-hide_banner", "-loglevel", "error",
                   "-fflags", "nobuffer", "-flags", "low_delay",
                   "-i", url.c_str(), "-vf", state_.mirror ? "hflip,format=yuv420p" : "format=yuv420p",
                   "-f", "v4l2", "-pix_fmt", "yuv420p", state_.vcam_device.c_str(), (char*)nullptr);
            _exit(127);
        }
        if (pid < 0) { impl_->emit_toast("Could not start virtual camera"); impl_->notify_state(); return; }
        impl_->vcam_pid = pid;
        state_.vcam_active = true;
        impl_->next_vcam_check = now_ms() + 1200;
        impl_->update_vcam_meta();
        impl_->notify_state();
        impl_->emit_toast("Virtual camera active on " + state_.vcam_device);
    } else {
        impl_->stop_vcam(false);
        impl_->notify_state();
    }
}

std::string Core::diag_url() const {
    if (state_.base_url.empty() || state_.token.empty()) return "";
    return state_.base_url + "/video?token=" + url_encode(state_.token);
}

std::string Core::endpoint() const {
    if (state_.base_url.empty()) return "";
    size_t p = state_.base_url.find("://");
    return p == std::string::npos ? state_.base_url : state_.base_url.substr(p + 3);
}

std::string Core::transport_name() const {
    if (!state_.transport_hint.empty()) return state_.transport_hint;
    if (state_.base_url.empty()) return "—";
    std::string ep = endpoint();
    return (ep.rfind("127.0.0.1", 0) == 0 || ep.rfind("localhost", 0) == 0) ? "USB (adb forward)" : "Wi-Fi / wired LAN";
}

bool Core::vcam_device_exists() const { return access(state_.vcam_device.c_str(), F_OK) == 0; }

std::string Core::config_directory() { return pcd_config_dir(); }

std::string Core::preferred_ui() {
    std::string v = ini_get("preferred_ui", "gtk");
    if (v == "qt" || v == "x11" || v == "legacy") return v == "legacy" ? "x11" : v;
    return "gtk";
}

void Core::set_preferred_ui(const std::string& ui) {
    if (ui == "qt") ini_set("preferred_ui", "qt");
    else if (ui == "x11" || ui == "legacy") ini_set("preferred_ui", "x11");
    else ini_set("preferred_ui", "gtk");
}

std::string Core::stripped_home(const std::string& path) const { return pcd_stripped_home(path); }

} // namespace pocketcam
