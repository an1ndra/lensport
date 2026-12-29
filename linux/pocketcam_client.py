"""Standard-library network client for Lensport's phone API.

The Linux UI and the command-line modes both use this module, so URL handling,
token headers, error messages, and MJPEG parsing live in one place.
"""

from __future__ import annotations

import fcntl
import http.client
import json
import os
import socket
import struct
import time
import subprocess
import urllib.error
import urllib.parse
import urllib.request
from typing import Any

DEFAULT_PORT = 8080
USER_AGENT = "Lensport-Linux/1.0"
DISCOVERY_PORT = 47777
DISCOVERY_REQUEST = b"POCKETCAM_DISCOVER_V1"


class PocketCamError(Exception):
    """A failure with a short message that is safe to show to the user."""

    def __init__(self, message: str, status: int | None = None):
        super().__init__(message)
        self.status = status


def normalize_base_url(raw: str) -> str:
    """Accepts `192.168.1.5`, `192.168.1.5:8080`, or a full http URL and returns a base URL."""
    text = (raw or "").strip()
    if not text:
        raise PocketCamError("Enter the phone address shown in the Lensport app.")
    if "://" not in text:
        text = "http://" + text
    try:
        parsed = urllib.parse.urlsplit(text)
        port = parsed.port or DEFAULT_PORT
    except ValueError as exc:
        raise PocketCamError(f"That phone address is not valid: {exc}") from None
    if parsed.scheme != "http":
        raise PocketCamError("The phone address must start with http:// (Lensport does not use HTTPS).")
    if not parsed.hostname:
        raise PocketCamError("Enter a phone address such as 192.168.1.42:8080.")
    host = parsed.hostname
    if ":" in host and not host.startswith("["):
        host = f"[{host}]"
    return f"http://{host}:{port}"


def normalize_token(raw: str) -> str:
    """Pairing codes are six letters/digits; allow users to type them grouped or lowercase."""
    token = "".join((raw or "").split()).upper()
    if not token:
        raise PocketCamError("Enter the pairing code shown in the Lensport app.")
    if not token.isascii() or not token.isalnum():
        raise PocketCamError("The pairing code should contain only letters and numbers.")
    if len(token) != 6:
        raise PocketCamError("The pairing code is six letters and numbers long.")
    return token


def _error_from_body(body: bytes) -> str | None:
    try:
        parsed = json.loads(body.decode("utf-8", "replace"))
    except (ValueError, UnicodeError):
        return None
    if isinstance(parsed, dict):
        message = parsed.get("message") or parsed.get("error")
        if isinstance(message, str) and message.strip():
            return message.strip()
    return None


def _network_error(base_url: str, exc: BaseException) -> PocketCamError:
    reason = getattr(exc, "reason", exc)
    if isinstance(reason, ConnectionRefusedError):
        detail = "connection refused"
    elif isinstance(reason, (socket.timeout, TimeoutError)):
        detail = "timed out"
    elif isinstance(reason, socket.gaierror):
        detail = "unknown host"
    else:
        detail = str(reason) or reason.__class__.__name__
    return PocketCamError(
        f"Could not reach the phone at {base_url} ({detail}). Check that streaming is on, "
        "the address is right, and both devices are on the same Wi-Fi or wired network, "
        "or that USB forwarding is active."
    )


def api_request(
    base_url: str,
    token: str,
    path: str,
    *,
    method: str = "GET",
    params: dict[str, str] | None = None,
    timeout: float = 5.0,
) -> tuple[int, bytes, dict[str, str]]:
    """Makes an authenticated API call and returns (status, body, headers)."""
    url = f"{normalize_base_url(base_url)}{path}"
    if params:
        url = f"{url}?{urllib.parse.urlencode(params)}"
    headers = {
        "X-PocketCam-Token": normalize_token(token),
        "Accept": "application/json",
        "User-Agent": USER_AGENT,
    }
    request = urllib.request.Request(url, method=method, headers=headers)
    if method in ("POST", "PUT", "PATCH"):
        request.data = b""
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.status, response.read(), {k.lower(): v for k, v in response.headers.items()}
    except urllib.error.HTTPError as exc:
        body = exc.read()
        message = _error_from_body(body)
        if exc.code == 401:
            message = message or "The pairing code was rejected. Check the code shown on the phone."
        elif exc.code == 503:
            message = message or "The phone has no camera frames yet. Wait a moment and try again."
        elif not message:
            message = f"The phone returned HTTP {exc.code}."
        raise PocketCamError(message, status=exc.code) from None
    except (urllib.error.URLError, http.client.HTTPException, TimeoutError, OSError) as exc:
        raise _network_error(normalize_base_url(base_url), exc) from None


def _parse_json(body: bytes, what: str) -> dict[str, Any]:
    try:
        parsed = json.loads(body.decode("utf-8", "replace"))
    except (ValueError, UnicodeError):
        raise PocketCamError(f"The phone answered, but its {what} was not valid JSON. Is this a Lensport server?") from None
    if not isinstance(parsed, dict):
        raise PocketCamError(f"The phone answered, but its {what} had an unexpected shape.")
    return parsed


def get_status(base_url: str, token: str, timeout: float = 3.0) -> dict[str, Any]:
    """Fetches `/status` as a dictionary."""
    _, body, _ = api_request(base_url, token, "/status", timeout=timeout)
    return _parse_json(body, "status")


def send_control(
    base_url: str,
    token: str,
    action: str,
    value: str | None = None,
    timeout: float = 5.0,
) -> dict[str, Any]:
    """Sends one control action, raising PocketCamError if the phone rejects it."""
    params: dict[str, str] = {"action": action}
    if value is not None:
        params["value"] = str(value)
    _, body, _ = api_request(base_url, token, "/control", method="POST", params=params, timeout=timeout)
    return _parse_json(body, "control reply")


def take_snapshot(base_url: str, token: str, destination: str, timeout: float = 10.0) -> str:
    """Downloads one full-resolution JPEG from `/snapshot` and writes it to `destination`."""
    _, body, headers = api_request(base_url, token, "/snapshot", timeout=timeout)
    content_type = headers.get("content-type", "").lower()
    if not content_type.startswith("image/jpeg"):
        raise PocketCamError("The phone did not return a JPEG snapshot. Check for a pending camera error and try again.")
    if not body:
        raise PocketCamError("The phone returned an empty snapshot.")
    try:
        with open(destination, "wb") as handle:
            handle.write(body)
    except OSError as exc:
        raise PocketCamError(f"Could not save the snapshot to {destination}: {exc}") from None
    return destination


def find_free_local_port(preferred: int = DEFAULT_PORT, attempts: int = 20) -> int:
    """Finds a loopback port on this computer for an adb forward listener."""
    for port in range(preferred, preferred + attempts):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            try:
                probe.bind(("127.0.0.1", port))
            except OSError:
                continue
            return port
    raise PocketCamError(f"No free local port was found between {preferred} and {preferred + attempts - 1} for USB forwarding.")


def usb_base_url(local_port: int) -> str:
    return f"http://127.0.0.1:{local_port}"


_ADB_MISSING = (
    "adb was not found. Install Android platform-tools to use USB, "
    "or connect over Wi-Fi or a wired LAN instead."
)


def _pick_adb_serial(adb: str, timeout: float) -> str | None:
    """Chooses `-s <serial>` when the target is unambiguous.

    Prefers the single USB-attached device over any emulators, so `--usb` keeps working
    when an emulator is also running. Returns None when adb itself should decide
    (no devices, or several physical phones -> adb prints its usual error).
    """
    env_serial = os.environ.get("ANDROID_SERIAL", "").strip()
    if env_serial:
        return env_serial
    try:
        completed = subprocess.run(
            [adb, "devices", "-l"],
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except FileNotFoundError:
        raise PocketCamError(_ADB_MISSING) from None
    except (subprocess.TimeoutExpired, OSError) as exc:
        raise PocketCamError(f"Could not run adb for USB forwarding: {exc}") from None
    if completed.returncode != 0:
        return None
    devices: list[tuple[str, str]] = []
    for line in completed.stdout.splitlines()[1:]:
        parts = line.split()
        if len(parts) >= 2 and parts[1] == "device":
            devices.append((parts[0], line))
    usb_devices = [serial for serial, line in devices if " usb:" in f" {line}"]
    if len(usb_devices) == 1:
        return usb_devices[0]
    if not usb_devices and len(devices) == 1:
        return devices[0][0]
    return None


def run_usb_forward(local_port: int | None = None, adb: str = "adb", timeout: float = 8.0) -> tuple[int, str]:
    """Runs `adb forward tcp:<free> tcp:8080` for a USB-connected phone.

    Returns (local_port, success_message). Raises PocketCamError with an actionable
    message for the usual adb failures (no device, unauthorized, multiple phones).
    """
    port = local_port or find_free_local_port()
    serial = _pick_adb_serial(adb, timeout)
    command = [adb] + (["-s", serial] if serial else []) + [
        "forward",
        f"tcp:{port}",
        f"tcp:{DEFAULT_PORT}",
    ]
    try:
        completed = subprocess.run(
            command,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except FileNotFoundError:
        raise PocketCamError(_ADB_MISSING) from None
    except (subprocess.TimeoutExpired, OSError) as exc:
        raise PocketCamError(f"Could not run adb for USB forwarding: {exc}") from None

    output = " ".join((completed.stdout + " " + completed.stderr).split())
    if completed.returncode != 0:
        lowered = output.lower()
        if "no devices/emulators found" in lowered or "device not found" in lowered or "no devices found" in lowered:
            message = (
                "No USB phone found by adb. Connect the cable, enable USB debugging, "
                "unlock the phone and accept the USB debugging prompt."
            )
        elif "unauthorized" in lowered:
            message = (
                "This computer is not authorized for USB debugging. Unlock the phone and "
                "accept the USB debugging prompt, then try again."
            )
        elif "offline" in lowered:
            message = (
                "The phone is offline in adb. Unlock it, reconnect the USB cable, and accept "
                "the USB debugging prompt."
            )
        elif "more than one device" in lowered:
            message = (
                "More than one physical phone is connected. Set the ANDROID_SERIAL environment "
                "variable to the phone's serial (see 'adb devices'), or use Wi-Fi/wired LAN instead."
            )
        elif "address already in use" in lowered or "cannot bind" in lowered:
            message = f"Local port {port} could not be bound for USB forwarding. Try again."
        else:
            message = f"adb forward failed: {output or f'exit code {completed.returncode}'}"
        raise PocketCamError(message)
    return port, f"USB forwarding is active on 127.0.0.1:{port}. Enter the pairing code from the phone, then connect."


class DiscoveredCamera:
    """One phone found on USB, Wi-Fi or a wired LAN."""

    def __init__(self, url: str, transport: str, name: str = "Lensport"):
        self.url = url
        self.transport = transport
        self.name = name

    def to_dict(self) -> dict[str, str]:
        return {"url": self.url, "transport": self.transport, "name": self.name}

    def __repr__(self) -> str:
        return f"DiscoveredCamera(url={self.url!r}, transport={self.transport!r}, name={self.name!r})"


def _broadcast_targets() -> list[str]:
    """Limited broadcast plus each IPv4 interface's broadcast/destination address."""
    targets = {"255.255.255.255"}
    try:
        interfaces = [name for _, name in socket.if_nameindex() if name != "lo"]
    except OSError:
        interfaces = []
    for name in interfaces:
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            request = struct.pack("256s", name.encode("utf-8", "replace")[:15])
            for request_code in (0x8919, 0x8917):  # SIOCGIFBRDADDR, SIOCGIFDSTADDR
                try:
                    address = socket.inet_ntoa(fcntl.ioctl(probe.fileno(), request_code, request)[20:24])
                except OSError:
                    continue
                if address and address != "0.0.0.0":
                    targets.add(address)
        finally:
            probe.close()
    return sorted(targets)


def discover_lan(timeout: float = 1.2) -> list[DiscoveredCamera]:
    """Broadcasts the Lensport discovery probe on all local IPv4 networks and gathers replies."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    found: dict[tuple[str, int], DiscoveredCamera] = {}
    try:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("", 0))
        for target in _broadcast_targets():
            try:
                sock.sendto(DISCOVERY_REQUEST, (target, DISCOVERY_PORT))
            except OSError:
                continue
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            sock.settimeout(min(0.25, remaining))
            try:
                payload, (address, _) = sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                reply = json.loads(payload.decode("utf-8", "replace"))
            except (ValueError, UnicodeError):
                continue
            if not isinstance(reply, dict) or reply.get("app") != "Lensport":
                continue
            try:
                port = int(reply.get("port", DEFAULT_PORT))
            except (TypeError, ValueError):
                port = DEFAULT_PORT
            if not (1 <= port <= 65535):
                continue
            name = str(reply.get("name") or "Lensport").strip() or "Lensport"
            found[(address, port)] = DiscoveredCamera(f"http://{address}:{port}", "Wi-Fi / wired LAN", name)
    except OSError:
        pass
    finally:
        sock.close()
    return list(found.values())


def discover_usb() -> list[DiscoveredCamera]:
    """Returns the USB-tethered phone if adb can forward a local port to it."""
    try:
        port, _ = run_usb_forward()
    except PocketCamError:
        return []
    return [DiscoveredCamera(usb_base_url(port), "USB", "Lensport USB")]


def discover_cameras(timeout: float = 1.2) -> list[DiscoveredCamera]:
    """Finds phones over USB first, then Wi-Fi / wired LAN broadcasts."""
    results: list[DiscoveredCamera] = []
    results.extend(discover_usb())
    results.extend(discover_lan(timeout))
    seen: set[str] = set()
    unique: list[DiscoveredCamera] = []
    for camera in results:
        if camera.url in seen:
            continue
        seen.add(camera.url)
        unique.append(camera)
    return unique


def config_dir() -> str:
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "pocketcam")


def _token_cache_path() -> str:
    return os.path.join(config_dir(), "token")


def load_cached_token() -> str:
    """Last successfully used pairing code, stored locally with mode 600."""
    try:
        with open(_token_cache_path(), "r", encoding="utf-8") as handle:
            token = handle.read().strip().upper()
    except OSError:
        return ""
    if len(token) == 6 and token.isascii() and token.isalnum():
        return token
    return ""


def save_cached_token(token: str) -> None:
    """Remembers a working pairing code for auto-connect on future runs (best effort)."""
    token = (token or "").strip().upper()
    if not token:
        return
    try:
        os.makedirs(config_dir(), mode=0o700, exist_ok=True)
        path = _token_cache_path()
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        try:
            os.write(fd, token.encode("ascii", "ignore"))
        finally:
            os.close(fd)
        os.chmod(path, 0o600)
    except OSError:
        pass


class MultipartJpegParser:
    """Incremental parser for the phone's `multipart/x-mixed-replace; boundary=frame` stream."""

    PREFIX = b"--frame"
    MAX_BUFFER = 32 * 1024 * 1024

    def __init__(self) -> None:
        self._buffer = bytearray()

    def feed(self, data: bytes) -> None:
        self._buffer.extend(data)
        if len(self._buffer) > self.MAX_BUFFER:
            # The stream is corrupt or not Lensport MJPEG; drop what we have rather than grow forever.
            self._buffer.clear()

    def take_frames(self) -> list[bytes]:
        frames: list[bytes] = []
        buf = self._buffer
        while True:
            header_end = buf.find(b"\r\n\r\n")
            if header_end == -1:
                break
            header = bytes(buf[:header_end])
            if not header.startswith(self.PREFIX):
                prefix_at = buf.find(self.PREFIX)
                if prefix_at > 0:
                    del buf[:prefix_at]
                    continue
                # Not a part boundary; discard through the separator and resync on the next --frame.
                next_prefix = buf.find(self.PREFIX, header_end + 4)
                if next_prefix == -1:
                    del buf[:header_end + 4]
                    break
                del buf[:next_prefix]
                continue

            length: int | None = None
            for line in header.split(b"\r\n"):
                name, sep, value = line.partition(b":")
                if sep and name.strip().lower() == b"content-length":
                    try:
                        parsed_length = int(value.strip())
                        if parsed_length > 0:
                            length = parsed_length
                    except ValueError:
                        length = None
                    break

            body_start = header_end + 4
            if length is not None:
                body_end = body_start + length
                if len(buf) < body_end:
                    break
                frames.append(bytes(buf[body_start:body_end]))
                del buf[:body_end]
            else:
                # Fallback for servers that omit Content-Length: read to the JPEG EOI marker.
                jpeg_end = buf.find(b"\xff\xd9", body_start)
                if jpeg_end == -1:
                    break
                frames.append(bytes(buf[body_start:jpeg_end + 2]))
                del buf[:jpeg_end + 2]

            # The next part normally starts with CRLF + "--frame"; drop the separator now.
            if buf.startswith(b"\r\n"):
                del buf[:2]
        return frames
