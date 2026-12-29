"""PySide6 desktop viewer and remote control for Lensport.

Video arrives on a plain worker thread (MJPEG over HTTP), controls and status
use short background API calls, and every widget update happens on the Qt main thread.
"""

from __future__ import annotations

import os
import select
import socket
import threading
import time
import urllib.parse
from datetime import datetime
from itertools import count
from typing import Any, Callable

from PySide6.QtCore import QPointF, QRectF, QSettings, QSize, QStandardPaths, Qt, QThread, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QFontDatabase, QImage, QKeySequence, QPainter, QPolygonF, QShortcut
from PySide6.QtWidgets import (
    QApplication,
    QButtonGroup,
    QFileDialog,
    QFrame,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QSlider,
    QStatusBar,
    QVBoxLayout,
    QWidget,
)

from pocketcam_client import (
    PocketCamError,
    USER_AGENT,
    MultipartJpegParser,
    discover_cameras,
    get_status,
    load_cached_token,
    normalize_base_url,
    normalize_token,
    run_usb_forward,
    save_cached_token,
    send_control,
    take_snapshot,
    usb_base_url,
)

# Palette (dark, teal accent; mirrors the Android app's seed color)
BG = "#0E0E10"
SURFACE = "#0F0F11"
SURFACE_ALT = "#19191C"
SURFACE_HIGH = "#232327"
BORDER = "#2C2C30"
TEXT = "#EDEDED"
MUTED = "#8A8A90"
BODY_MUTED = "#B4B4B9"
ACCENT = "#5FD4C4"
ON_ACCENT = "#06231F"
DANGER = "#F47C7C"
VIDEO_BG = QColor("#050506")

APP_QSS = f"""
QWidget {{ color: {TEXT}; font-size: 10pt; }}
QWidget#root, QWidget#sidebarContent {{ background: {SURFACE}; }}
QMainWindow {{ background: {BG}; }}
QFrame#topBar {{ background: {SURFACE}; border-bottom: 1px solid #26262A; }}
QLabel#brand {{ font-size: 16pt; font-weight: 700; color: {TEXT}; }}
QLabel#brandSub {{ font-size: 9pt; color: {MUTED}; padding-top: 5px; }}
QLineEdit {{
    background: {SURFACE_ALT}; border: 1px solid {BORDER}; border-radius: 9px;
    padding: 8px 10px; color: {TEXT}; selection-background-color: #2E6E64; min-height: 20px;
}}
QLineEdit:focus {{ border: 1px solid {ACCENT}; }}
QLineEdit:disabled {{ color: #7E918B; background: #111917; border-color: #1F2B28; }}
QLineEdit#tokenEdit {{ font-family: "DejaVu Sans Mono", "Liberation Mono", monospace; letter-spacing: 2px; }}
QPushButton {{ border-radius: 9px; padding: 9px 14px; font-weight: 600; border: 1px solid transparent; background: transparent; color: {TEXT}; }}
QPushButton#primary {{ background: {TEXT}; color: {BG}; padding: 9px 20px; }}
QPushButton#primary:hover {{ background: #FFFFFF; }}
QPushButton#primary:pressed {{ background: #D6D6D9; }}
QPushButton#primary:disabled {{ background: {SURFACE_ALT}; color: {MUTED}; }}
QPushButton#secondary {{ border: 1px solid {BORDER}; background: {SURFACE_ALT}; color: #D7E4E0; padding: 9px 14px; }}
QPushButton#secondary:hover {{ background: {SURFACE_HIGH}; border-color: #3A3A3F; }}
QPushButton#secondary:pressed {{ background: {SURFACE_HIGH}; }}
QPushButton#secondary:disabled {{ background: {BG}; color: #5D5D63; border-color: #1F1F22; }}
QPushButton#choice {{
    background: {SURFACE_ALT}; border: 1px solid {BORDER}; color: #B9C9C4;
    border-radius: 8px; padding: 8px 10px; font-weight: 600;
}}
QPushButton#choice:hover {{ background: {SURFACE_HIGH}; }}
QPushButton#choice:checked {{ background: {SURFACE_HIGH}; color: {TEXT}; border-color: {BORDER}; border-bottom: 2px solid {ACCENT}; }}
QPushButton#choice:disabled {{ background: {BG}; color: #5D5D63; border-color: #1F1F22; }}
QPushButton#choice:checked:disabled {{ background: {SURFACE_ALT}; color: #8A8A90; border-color: #1F1F22; }}
QPushButton#toggle {{
    background: {SURFACE_ALT}; border: 1px solid {BORDER}; color: #B9C9C4;
    border-radius: 17px; padding: 6px 18px; min-width: 58px; font-weight: 700;
}}
QPushButton#toggle:hover {{ background: {SURFACE_HIGH}; }}
QPushButton#toggle:checked {{ background: {SURFACE_HIGH}; color: {TEXT}; border-color: {BORDER}; border-bottom: 2px solid {ACCENT}; }}
QPushButton#toggle:disabled {{ background: {BG}; color: #5D5D63; border-color: #1F1F22; }}
QPushButton#toggle:checked:disabled {{ background: {SURFACE_ALT}; color: #8A8A90; border-color: #1F1F22; }}
QFrame#sidebar {{ background: {SURFACE}; border-left: 1px solid #26262A; }}
QScrollArea {{ background: transparent; border: none; }}
QLabel#sectionTitle {{ font-size: 14pt; font-weight: 700; }}
QLabel#fieldGroupLabel {{ color: {MUTED}; font-size: 9pt; font-weight: 600; }}
QLabel#fieldHint {{ color: #83968F; font-size: 8.5pt; }}
QLabel#statePill {{ border-radius: 0px; padding: 4px 0px; font-size: 9pt; font-weight: 600; background: transparent; color: {MUTED}; }}
QLabel#statePill[state="live"] {{ background: transparent; color: {TEXT}; }}
QLabel#statePill[state="busy"] {{ background: transparent; color: {BODY_MUTED}; }}
QLabel#statePill[state="error"] {{ background: transparent; color: {DANGER}; }}
QLabel#stateDetail {{ color: {MUTED}; font-size: 9pt; }}
QFrame#statTile {{ background: transparent; border: none; border-top: 1px solid #26262A; border-radius: 0px; }}
QLabel#statValue {{ font-size: 12.5pt; font-weight: 600; color: {TEXT}; font-family: "Hack", "DejaVu Sans Mono", monospace; }}
QLabel#statLabel {{ font-size: 8pt; color: {MUTED}; }}
QLabel#zoomValue {{ color: {TEXT}; font-weight: 700; }}
QFrame#divider {{ background: #1F2B28; max-height: 1px; border: none; }}
QSlider::groove:horizontal {{ height: 6px; background: #263733; border-radius: 3px; }}
QSlider::sub-page:horizontal {{ background: {ACCENT}; border-radius: 3px; }}
QSlider::handle:horizontal {{ background: {TEXT}; border: 2px solid {ACCENT}; width: 16px; height: 16px; margin: -7px 0; border-radius: 10px; }}
QSlider::handle:horizontal:disabled {{ background: #52635E; border-color: #3B4C47; }}
QSlider::sub-page:horizontal:disabled {{ background: #33443F; }}
QStatusBar {{ background: {BG}; color: {MUTED}; border-top: 1px solid #1F2B28; }}
QStatusBar::item {{ border: none; }}
QToolTip {{ background: #18211F; color: {TEXT}; border: 1px solid {BORDER}; padding: 6px; }}
"""


def pick_font() -> QFont:
    families = set(QFontDatabase.families())
    for name in ("Inter", "Noto Sans", "Cantarell", "Ubuntu", "DejaVu Sans"):
        if name in families:
            return QFont(name, 10)
    font = QFont()
    font.setPointSize(10)
    return font


def draw_camera_glyph(painter: QPainter, center: QPointF, size: float, color: QColor) -> None:
    """Small filled camera mark (body + lens wedge) centred on `center`."""
    painter.save()
    painter.setPen(Qt.PenStyle.NoPen)
    painter.setBrush(color)
    body_w = size * 0.60
    body_h = size * 0.44
    body = QRectF(center.x() - size * 0.42, center.y() - body_h / 2.0, body_w, body_h)
    painter.drawRoundedRect(body, size * 0.10, size * 0.10)
    wedge = QPolygonF(
        [
            QPointF(center.x() + size * 0.17, center.y() - size * 0.02),
            QPointF(center.x() + size * 0.44, center.y() - size * 0.25),
            QPointF(center.x() + size * 0.44, center.y() + size * 0.25),
            QPointF(center.x() + size * 0.17, center.y() + size * 0.02),
        ]
    )
    painter.drawPolygon(wedge)
    painter.restore()


class BrandMark(QWidget):
    def __init__(self, parent: QWidget | None = None):
        super().__init__(parent)
        self.setFixedSize(34, 34)

    def paintEvent(self, event) -> None:  # noqa: N802 (Qt naming)
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing, True)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(QColor(ACCENT))
        painter.drawRoundedRect(QRectF(0, 0, 34, 34), 10, 10)
        draw_camera_glyph(painter, QPointF(17, 17), 25.0, QColor(ON_ACCENT))
        painter.end()


def wrap_lines(text: str, metrics, max_width: float, max_lines: int) -> list[str]:
    """Greedy word wrap with hard breaks for long tokens and an ellipsis on overflow."""
    lines: list[str] = []
    for paragraph in (text or "").splitlines() or [""]:
        words = paragraph.split()
        if not words:
            lines.append("")
            continue
        current = ""
        for word in words:
            pieces = [word]
            if metrics.horizontalAdvance(word) > max_width:
                pieces = []
                chunk = ""
                for char in word:
                    if chunk and metrics.horizontalAdvance(chunk + char) > max_width:
                        pieces.append(chunk)
                        chunk = char
                    else:
                        chunk += char
                if chunk:
                    pieces.append(chunk)
            for piece in pieces:
                candidate = f"{current} {piece}".strip()
                if current and metrics.horizontalAdvance(candidate) > max_width:
                    lines.append(current)
                    current = piece
                elif not current and metrics.horizontalAdvance(piece) > max_width:
                    lines.append(piece)
                else:
                    current = candidate
        if current:
            lines.append(current)
    if len(lines) > max_lines:
        lines = lines[:max_lines]
        last = lines[-1]
        while last and metrics.horizontalAdvance(last + "…") > max_width:
            last = last[:-1]
        lines[-1] = last + "…"
    return lines


class VideoView(QWidget):
    """Letterboxed MJPEG canvas with empty / connecting / error placeholders."""

    def __init__(self, parent: QWidget | None = None):
        super().__init__(parent)
        self.setMinimumSize(480, 300)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self.setAttribute(Qt.WidgetAttribute.WA_OpaquePaintEvent, True)
        self._image: QImage | None = None
        self._title = ""
        self._body = ""
        self._error = False
        self.set_message(
            "No camera connected",
            "Enter the phone's address and pairing code, then press Connect. "
            "You can also tunnel over a USB cable with “Via USB”.",
        )

    def set_frame(self, image: QImage) -> None:
        self._image = image
        self._title = ""
        self._body = ""
        self._error = False
        self.update()

    def set_message(self, title: str, body: str, *, error: bool = False) -> None:
        self._image = None
        self._title = title
        self._body = body
        self._error = error
        self.update()

    def paintEvent(self, event) -> None:  # noqa: N802
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing, True)
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, True)
        rect = self.rect()
        painter.fillRect(rect, VIDEO_BG)

        if self._image is not None and not self._image.isNull():
            image_w = self._image.width()
            image_h = self._image.height()
            if image_w > 0 and image_h > 0:
                scale = min(rect.width() / image_w, rect.height() / image_h)
                target_w = max(1.0, image_w * scale)
                target_h = max(1.0, image_h * scale)
                target = QRectF(
                    (rect.width() - target_w) / 2.0,
                    (rect.height() - target_h) / 2.0,
                    target_w,
                    target_h,
                )
                painter.drawImage(target, self._image)
            self._paint_live_badge(painter)
            painter.end()
            return

        self._paint_placeholder(painter, rect)
        painter.end()

    def _paint_live_badge(self, painter: QPainter) -> None:
        badge = QRectF(18, 18, 76, 28)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(QColor(5, 9, 8, 185))
        painter.drawRoundedRect(badge, 14, 14)
        painter.setBrush(QColor("#FF5A5F"))
        painter.drawEllipse(QPointF(34, 32), 4.5, 4.5)
        font = QFont(self.font())
        font.setPointSizeF(8.5)
        font.setBold(True)
        painter.setFont(font)
        painter.setPen(QColor("#F2F7F5"))
        painter.drawText(QPointF(44, 36), "LIVE")

    def _paint_placeholder(self, painter: QPainter, rect) -> None:
        cx = rect.width() / 2.0
        cy = rect.height() / 2.0
        icon_center = QPointF(cx, cy - 68.0)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(QColor("#2A1A1B") if self._error else QColor("#1C1C1F"))
        painter.drawEllipse(icon_center, 36.0, 36.0)
        draw_camera_glyph(
            painter,
            icon_center,
            38.0,
            QColor(DANGER if self._error else ACCENT),
        )

        max_text_width = max(160.0, min(rect.width() - 96.0, 560.0))
        title_font = QFont(self.font())
        title_font.setPointSizeF(14.0)
        title_font.setBold(True)
        painter.setFont(title_font)
        title_metrics = painter.fontMetrics()
        title = title_metrics.elidedText(self._title, Qt.TextElideMode.ElideRight, int(max_text_width))
        painter.setPen(QColor(DANGER if self._error else TEXT))
        title_y = cy - 12.0
        painter.drawText(QPointF(cx - title_metrics.horizontalAdvance(title) / 2.0, title_y), title)

        body_font = QFont(self.font())
        body_font.setPointSizeF(10.0)
        painter.setFont(body_font)
        body_metrics = painter.fontMetrics()
        lines = wrap_lines(self._body, body_metrics, max_text_width, max_lines=4)
        painter.setPen(QColor(BODY_MUTED))
        line_height = body_metrics.lineSpacing()
        baseline = title_y + 24.0 + body_metrics.ascent()
        for line in lines:
            painter.drawText(QPointF(cx - body_metrics.horizontalAdvance(line) / 2.0, baseline), line)
            baseline += line_height


class _StreamAuthError(Exception):
    pass


class _StreamFatalError(Exception):
    pass


def _json_message(body: bytes) -> str | None:
    import json

    try:
        parsed = json.loads(body.decode("utf-8", "replace"))
    except (ValueError, UnicodeError):
        return None
    if isinstance(parsed, dict):
        message = parsed.get("message")
        if isinstance(message, str) and message.strip():
            return message.strip()
    return None


class StreamWorker(QThread):
    """Keeps /video connected, emitting decoded QImages; reconnects until stopped."""

    frameReady = Signal(QImage)
    stateChanged = Signal(bool, str)
    fatalError = Signal(str)

    def __init__(self, base_url: str, token: str, parent=None):
        super().__init__(parent)
        self._base_url = base_url
        self._token = token
        self._stop_event = threading.Event()
        self._sock_lock = threading.Lock()
        self._sock: socket.socket | None = None

    def stop(self) -> None:
        self._stop_event.set()
        with self._sock_lock:
            sock = self._sock
        if sock is not None:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass

    def run(self) -> None:  # noqa: D401
        while not self._stop_event.is_set():
            try:
                self._run_once()
            except _StreamAuthError as exc:
                if not self._stop_event.is_set():
                    self.fatalError.emit(str(exc))
                return
            except _StreamFatalError as exc:
                if not self._stop_event.is_set():
                    self.fatalError.emit(str(exc))
                return
            except Exception as exc:  # network errors are retried until the user disconnects
                if self._stop_event.is_set():
                    return
                self.stateChanged.emit(False, f"Stream interrupted. Reconnecting… ({exc})")
            else:
                if self._stop_event.is_set():
                    return
                self.stateChanged.emit(False, "Stream ended. Reconnecting…")
            if self._stop_event.wait(1.5):
                return

    def _run_once(self) -> None:
        parsed = urllib.parse.urlsplit(self._base_url)
        host = parsed.hostname or "127.0.0.1"
        port = parsed.port or 80
        sock = socket.create_connection((host, port), timeout=5.0)
        with self._sock_lock:
            self._sock = sock
        try:
            if self._stop_event.is_set():
                return
            request = (
                "GET /video HTTP/1.1\r\n"
                f"Host: {parsed.netloc}\r\n"
                f"X-PocketCam-Token: {self._token}\r\n"
                f"User-Agent: {USER_AGENT}\r\n"
                "Accept: multipart/x-mixed-replace\r\n"
                "Connection: close\r\n"
                "\r\n"
            )
            sock.sendall(request.encode("latin-1"))

            buffer = bytearray()
            while b"\r\n\r\n" not in buffer:
                chunk = sock.recv(4096)
                if not chunk:
                    raise ConnectionError("The phone closed the connection before sending video.")
                buffer.extend(chunk)
                if len(buffer) > 65536:
                    raise ConnectionError("Unexpected response from the phone.")

            raw_head, rest = bytes(buffer).split(b"\r\n\r\n", 1)
            status_line = raw_head.split(b"\r\n", 1)[0].decode("latin-1", "replace")
            parts = status_line.split(" ", 2)
            if len(parts) < 2 or not parts[1].isdigit():
                raise ConnectionError("The phone did not answer like an HTTP server.")
            status = int(parts[1])

            if status == 401:
                sock.settimeout(1.0)
                try:
                    rest += sock.recv(4096)
                except OSError:
                    pass
                message = _json_message(rest) or "The pairing code was rejected. Check the code shown in the phone app."
                raise _StreamAuthError(message)
            if status in (400, 404):
                raise _StreamFatalError(
                    f"This address does not look like a Lensport server (it answered HTTP {status} for /video). "
                    "Check the phone address and port."
                )
            if status != 200:
                raise ConnectionError(f"The phone answered HTTP {status} for the video stream.")

            self.stateChanged.emit(True, "Connected")
            sock.settimeout(0.25)
            parser = MultipartJpegParser()
            parser.feed(rest)

            while not self._stop_event.is_set():
                for jpeg in parser.take_frames():
                    image = QImage.fromData(jpeg, "JPG")
                    if not image.isNull():
                        self.frameReady.emit(image)
                try:
                    readable, _, _ = select.select([sock], [], [], 0.25)
                except (OSError, ValueError):
                    if self._stop_event.is_set():
                        return
                    raise ConnectionError("The stream socket closed.") from None
                if not readable:
                    continue
                chunk = sock.recv(262144)
                if not chunk:
                    raise ConnectionError("The phone closed the video stream.")
                parser.feed(chunk)
        finally:
            with self._sock_lock:
                if self._sock is sock:
                    self._sock = None
            try:
                sock.close()
            except OSError:
                pass


def _divider() -> QFrame:
    line = QFrame()
    line.setObjectName("divider")
    line.setFixedHeight(1)
    return line


def _stat_tile(caption: str) -> tuple[QFrame, QLabel]:
    tile = QFrame()
    tile.setObjectName("statTile")
    layout = QVBoxLayout(tile)
    layout.setContentsMargins(10, 8, 10, 8)
    layout.setSpacing(1)
    value = QLabel("—")
    value.setObjectName("statValue")
    label = QLabel(caption)
    label.setObjectName("statLabel")
    layout.addWidget(value)
    layout.addWidget(label)
    return tile, value


class PocketCamWindow(QMainWindow):
    _api_done = Signal(int, object)
    _api_failed = Signal(int, str)

    def __init__(
        self,
        initial_url: str = "",
        initial_token: str = "",
        auto_connect: bool = False,
        usb: bool = False,
    ):
        super().__init__()
        self.setWindowTitle("Lensport — Linux viewer")
        self.setMinimumSize(940, 640)

        self.settings = QSettings("Lensport", "LensportLinux")
        self.base_url = ""
        self.token = ""
        self._session_gen = 0
        self._api_seq = count(1)
        self._api_requests: dict[int, tuple[int | None, Callable | None, Callable | None]] = {}
        self._worker: StreamWorker | None = None
        self._active = False
        self._ready = False
        self._stream_ok = False
        self._status: dict[str, Any] = {}
        self._poll_inflight = False
        self._status_failures = 0
        self._updating_zoom = False
        self._discovery_inflight = False
        self._discovery_had_result = False
        self._auto_discover_enabled = not bool(initial_url) and not usb
        self._cached_token_saved_for_gen = -1

        self._zoom_timer = QTimer(self)
        self._zoom_timer.setSingleShot(True)
        self._zoom_timer.setInterval(140)
        self._zoom_timer.timeout.connect(self._commit_zoom)

        self._poll_timer = QTimer(self)
        self._poll_timer.setInterval(1000)
        self._poll_timer.timeout.connect(self._poll_status)

        self._discover_timer = QTimer(self)
        self._discover_timer.setInterval(6000)
        self._discover_timer.timeout.connect(lambda: self._auto_discover(False))

        self._api_done.connect(self._handle_api_done)
        self._api_failed.connect(self._handle_api_failed)

        self._build_ui()

        geometry = self.settings.value("geometry")
        if geometry is not None:
            self.restoreGeometry(geometry)
        else:
            self.resize(1140, 760)

        last_url = self.settings.value("last_url", "")
        self.url_edit.setText(str(initial_url or last_url or ""))
        if initial_token:
            self.token_edit.setText(initial_token)
        else:
            cached_token = load_cached_token()
            if cached_token:
                self.token_edit.setText(cached_token)

        self._reset_session_ui(show_placeholder=True)
        self.statusBar().showMessage(
            "Enter the phone address and pairing code, or press Detect to find a phone on USB, Wi-Fi or wired LAN."
        )

        self._auto_connect = auto_connect
        self._discover_timer.start()
        if usb:
            QTimer.singleShot(0, self._on_usb_clicked)
        elif auto_connect:
            QTimer.singleShot(0, self._on_connect_clicked)
        elif self._auto_discover_enabled:
            QTimer.singleShot(0, lambda: self._auto_discover(False))

    # ------------------------------------------------------------------ UI construction

    def _build_ui(self) -> None:
        root = QWidget()
        root.setObjectName("root")
        root.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        self.setCentralWidget(root)
        root_layout = QVBoxLayout(root)
        root_layout.setContentsMargins(0, 0, 0, 0)
        root_layout.setSpacing(0)

        root_layout.addWidget(self._build_top_bar())

        body = QWidget()
        body_layout = QHBoxLayout(body)
        body_layout.setContentsMargins(0, 0, 0, 0)
        body_layout.setSpacing(0)
        self.video = VideoView()
        body_layout.addWidget(self.video, 1)
        body_layout.addWidget(self._build_sidebar())
        root_layout.addWidget(body, 1)

        status = QStatusBar()
        status.setSizeGripEnabled(False)
        self.setStatusBar(status)

        shortcuts = (
            ("F11", self._toggle_fullscreen),
            ("Esc", self._leave_fullscreen),
            ("Ctrl+S", self._on_snapshot_clicked),
        )
        for sequence, handler in shortcuts:
            shortcut = QShortcut(QKeySequence(sequence), self)
            shortcut.activated.connect(handler)

    def _build_top_bar(self) -> QFrame:
        bar = QFrame()
        bar.setObjectName("topBar")
        layout = QHBoxLayout(bar)
        layout.setContentsMargins(20, 12, 20, 12)
        layout.setSpacing(10)

        layout.addWidget(BrandMark())
        brand = QLabel("Lensport")
        brand.setObjectName("brand")
        layout.addWidget(brand)
        sub = QLabel("Linux viewer")
        sub.setObjectName("brandSub")
        layout.addWidget(sub)
        layout.addStretch(1)

        self.url_edit = QLineEdit()
        self.url_edit.setObjectName("urlEdit")
        self.url_edit.setPlaceholderText("Phone address, e.g. 192.168.1.42:8080")
        self.url_edit.setAccessibleName("Phone address")
        self.url_edit.setMinimumWidth(250)
        self.url_edit.setClearButtonEnabled(True)
        self.url_edit.returnPressed.connect(self._on_connect_clicked)
        layout.addWidget(self.url_edit, 1)

        self.token_edit = QLineEdit()
        self.token_edit.setObjectName("tokenEdit")
        self.token_edit.setPlaceholderText("Pairing code")
        self.token_edit.setAccessibleName("Pairing code")
        self.token_edit.setAccessibleDescription("Six-character code shown on the phone")
        self.token_edit.setMinimumWidth(138)
        self.token_edit.setMaximumWidth(176)
        self.token_edit.setMaxLength(16)
        self.token_edit.returnPressed.connect(self._on_connect_clicked)
        layout.addWidget(self.token_edit)

        self.usb_btn = QPushButton("Detect")
        self.usb_btn.setObjectName("secondary")
        self.usb_btn.setToolTip(
            "Find a Lensport on a USB cable (via adb), Wi-Fi or wired LAN. "
            "A cached pairing code connects automatically."
        )
        self.usb_btn.clicked.connect(self._on_usb_clicked)
        layout.addWidget(self.usb_btn)

        self.connect_btn = QPushButton("Connect")
        self.connect_btn.setObjectName("primary")
        self.connect_btn.clicked.connect(self._on_connect_clicked)
        layout.addWidget(self.connect_btn)
        return bar

    def _build_sidebar(self) -> QFrame:
        sidebar = QFrame()
        sidebar.setObjectName("sidebar")
        sidebar.setFixedWidth(342)
        outer = QVBoxLayout(sidebar)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QFrame.Shape.NoFrame)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        content = QWidget()
        content.setObjectName("sidebarContent")
        layout = QVBoxLayout(content)
        layout.setContentsMargins(20, 18, 20, 18)
        layout.setSpacing(14)

        header = QHBoxLayout()
        header.setSpacing(8)
        title = QLabel("Camera controls")
        title.setObjectName("sectionTitle")
        header.addWidget(title)
        header.addStretch(1)
        self.state_pill = QLabel("Not connected")
        self.state_pill.setObjectName("statePill")
        self.state_pill.setProperty("state", "idle")
        header.addWidget(self.state_pill)
        layout.addLayout(header)

        self.state_detail = QLabel("Connect to a phone to see live controls.")
        self.state_detail.setObjectName("stateDetail")
        self.state_detail.setWordWrap(True)
        layout.addWidget(self.state_detail)

        stats = QHBoxLayout()
        stats.setSpacing(8)
        tile, self.stat_clients = _stat_tile("Viewers")
        stats.addWidget(tile, 1)
        tile, self.stat_fps = _stat_tile("Frame rate")
        stats.addWidget(tile, 1)
        tile, self.stat_resolution = _stat_tile("Resolution")
        stats.addWidget(tile, 1)
        layout.addLayout(stats)
        layout.addWidget(_divider())

        lens_label = QLabel("Lens")
        lens_label.setObjectName("fieldGroupLabel")
        layout.addWidget(lens_label)
        self.lens_layout = QHBoxLayout()
        self.lens_layout.setSpacing(8)
        self.lens_group = QButtonGroup(self)
        self.lens_group.setExclusive(True)
        self.lens_buttons: dict[str, QPushButton] = {}
        self._lens_keys: list[str] = []
        layout.addLayout(self.lens_layout)

        torch_row = QHBoxLayout()
        torch_row.setSpacing(10)
        torch_text = QVBoxLayout()
        torch_text.setSpacing(1)
        torch_label = QLabel("Torch")
        torch_label.setObjectName("fieldGroupLabel")
        self.torch_hint = QLabel("Not available on this lens")
        self.torch_hint.setObjectName("fieldHint")
        torch_text.addWidget(torch_label)
        torch_text.addWidget(self.torch_hint)
        torch_row.addLayout(torch_text)
        torch_row.addStretch(1)
        self.torch_btn = QPushButton("Off")
        self.torch_btn.setObjectName("toggle")
        self.torch_btn.setCheckable(True)
        self.torch_btn.clicked.connect(self._on_torch_clicked)
        torch_row.addWidget(self.torch_btn)
        layout.addLayout(torch_row)

        quality_label = QLabel("Stream quality")
        quality_label.setObjectName("fieldGroupLabel")
        layout.addWidget(quality_label)
        quality_row = QHBoxLayout()
        quality_row.setSpacing(8)
        self.quality_group = QButtonGroup(self)
        self.quality_group.setExclusive(True)
        self.quality_buttons: dict[str, QPushButton] = {}
        for key, caption in (("low", "480p"), ("medium", "720p"), ("high", "1080p"), ("ultra", "4K")):
            button = QPushButton(caption)
            button.setObjectName("choice")
            button.setCheckable(True)
            self.quality_group.addButton(button)
            self.quality_buttons[key] = button
            button.clicked.connect(lambda checked=False, k=key: self._on_quality_clicked(k))
            quality_row.addWidget(button, 1)
        layout.addLayout(quality_row)

        fps_label = QLabel("Frame rate limit")
        fps_label.setObjectName("fieldGroupLabel")
        layout.addWidget(fps_label)
        fps_row = QHBoxLayout()
        fps_row.setSpacing(8)
        self.fps_group = QButtonGroup(self)
        self.fps_group.setExclusive(True)
        self.fps_buttons: dict[int, QPushButton] = {}
        for limit in (15, 20, 30):
            button = QPushButton(f"{limit} fps")
            button.setObjectName("choice")
            button.setCheckable(True)
            button.setToolTip(
                "Caps phone capture and stream rate. Lower is cooler and uses less battery."
            )
            self.fps_group.addButton(button)
            self.fps_buttons[limit] = button
            button.clicked.connect(lambda checked=False, n=limit: self._on_fps_clicked(n))
            fps_row.addWidget(button, 1)
        layout.addLayout(fps_row)

        rotation_label = QLabel("Rotation")
        rotation_label.setObjectName("fieldGroupLabel")
        layout.addWidget(rotation_label)
        rotation_row = QHBoxLayout()
        rotation_row.setSpacing(8)
        self.rotation_group = QButtonGroup(self)
        self.rotation_group.setExclusive(True)
        self.rotation_buttons: dict[int, QPushButton] = {}
        for degrees in (0, 90, 180, 270):
            button = QPushButton(f"{degrees}°")
            button.setObjectName("choice")
            button.setCheckable(True)
            button.setToolTip("Rotate the phone image clockwise")
            self.rotation_group.addButton(button)
            self.rotation_buttons[degrees] = button
            button.clicked.connect(lambda checked=False, d=degrees: self._on_rotation_clicked(d))
            rotation_row.addWidget(button, 1)
        layout.addLayout(rotation_row)

        zoom_row = QHBoxLayout()
        zoom_row.setSpacing(8)
        zoom_label = QLabel("Zoom")
        zoom_label.setObjectName("fieldGroupLabel")
        zoom_row.addWidget(zoom_label)
        zoom_row.addStretch(1)
        self.zoom_value = QLabel("1.0×")
        self.zoom_value.setObjectName("zoomValue")
        zoom_row.addWidget(self.zoom_value)
        layout.addLayout(zoom_row)

        self.zoom_slider = QSlider(Qt.Orientation.Horizontal)
        self.zoom_slider.setRange(0, 1000)
        self.zoom_slider.setSingleStep(10)
        self.zoom_slider.setPageStep(100)
        self.zoom_slider.setAccessibleName("Zoom")
        self.zoom_slider.valueChanged.connect(self._on_zoom_changed)
        layout.addWidget(self.zoom_slider)

        layout.addStretch(1)
        layout.addWidget(_divider())

        self.snapshot_btn = QPushButton("Save snapshot")
        self.snapshot_btn.setObjectName("secondary")
        self.snapshot_btn.setToolTip("Save a full-resolution JPEG from the phone (Ctrl+S)")
        self.snapshot_btn.clicked.connect(self._on_snapshot_clicked)
        layout.addWidget(self.snapshot_btn)

        note = QLabel(
            "Controls travel to the phone over your local network or USB. "
            "F11 toggles full screen."
        )
        note.setObjectName("fieldHint")
        note.setWordWrap(True)
        layout.addWidget(note)

        scroll.setWidget(content)
        outer.addWidget(scroll)
        return sidebar

    # ------------------------------------------------------------------ state helpers

    def _set_state(self, text: str, tone: str, detail: str) -> None:
        self.state_pill.setText(text)
        if self.state_pill.property("state") != tone:
            self.state_pill.setProperty("state", tone)
            self.state_pill.style().unpolish(self.state_pill)
            self.state_pill.style().polish(self.state_pill)
            self.state_pill.update()
        self.state_detail.setText(detail)

    def _set_session_fields_enabled(self, enabled: bool) -> None:
        self.url_edit.setEnabled(enabled)
        self.token_edit.setEnabled(enabled)
        self.usb_btn.setEnabled(enabled)

    def _reset_stats(self) -> None:
        self.stat_clients.setText("—")
        self.stat_fps.setText("—")
        self.stat_resolution.setText("—")

    def _update_stats(self, status: dict[str, Any]) -> None:
        clients = status.get("clients")
        self.stat_clients.setText(str(int(clients)) if isinstance(clients, (int, float)) else "—")
        fps = status.get("fps")
        if isinstance(fps, (int, float)) and float(fps) > 0.05:
            self.stat_fps.setText(f"{float(fps):.0f} fps")
        else:
            self.stat_fps.setText("—")
        width = status.get("width")
        height = status.get("height")
        if isinstance(width, (int, float)) and isinstance(height, (int, float)) and width > 0 and height > 0:
            self.stat_resolution.setText(f"{int(width)}×{int(height)}")
        else:
            self.stat_resolution.setText("—")

    def _reset_session_ui(self, show_placeholder: bool = False) -> None:
        self._set_session_fields_enabled(True)
        self.connect_btn.setText("Connect")
        self._sync_lens_buttons([])
        self._set_controls_enabled(False)
        self._reset_stats()
        self._set_state("Not connected", "idle", "Connect to a phone to see live controls.")
        if show_placeholder:
            self.video.set_message(
                "No camera connected",
                "Enter the phone's address and pairing code, then press Connect. "
                "You can also tunnel over a USB cable with “Via USB”.",
            )

    def _set_checked(self, group: QButtonGroup, buttons: list[tuple[QPushButton, bool]]) -> None:
        group.setExclusive(False)
        for button, checked in buttons:
            button.setChecked(checked)
        group.setExclusive(True)

    @staticmethod
    def _camera_label(key: str) -> str:
        if key == "back":
            return "Back"
        if key == "front":
            return "Front"
        head, _, tail = key.rpartition("_")
        if head in ("back", "front") and tail.isdigit():
            return f"{'Back' if head == 'back' else 'Front'} {tail}"
        return key.replace("_", " ").title()

    def _sync_lens_buttons(self, cameras: list[Any] | None) -> None:
        """Rebuilds the lens buttons from /status cameras (supports back, back_2, front...)."""
        specs: list[tuple[str, str]] = []
        for camera in cameras or []:
            if isinstance(camera, dict):
                key = camera.get("key")
                if not isinstance(key, str) or not key:
                    continue
                details: list[str] = []
                if camera.get("id") is not None:
                    details.append(f"camera {camera.get('id')}")
                focal = camera.get("focalLengthMm")
                if isinstance(focal, (int, float)) and focal > 0:
                    details.append(f"{float(focal):.2f} mm")
                tooltip = self._camera_label(key) + (f" ({', '.join(details)})" if details else "")
                specs.append((key, tooltip))
            elif isinstance(camera, str):
                specs.append((camera, self._camera_label(camera)))
        keys = [key for key, _ in specs]
        if keys == self._lens_keys:
            for key, tooltip in specs:
                self.lens_buttons[key].setToolTip(tooltip)
            return
        for button in self.lens_buttons.values():
            self.lens_group.removeButton(button)
            self.lens_layout.removeWidget(button)
            button.deleteLater()
        self.lens_buttons.clear()
        self._lens_keys = keys
        self.lens_group.setExclusive(False)
        for key, tooltip in specs:
            button = QPushButton(self._camera_label(key))
            button.setObjectName("choice")
            button.setCheckable(True)
            button.setToolTip(tooltip)
            self.lens_group.addButton(button)
            self.lens_buttons[key] = button
            button.clicked.connect(lambda checked=False, k=key: self._on_camera_clicked(k))
            self.lens_layout.addWidget(button, 1)
        self.lens_group.setExclusive(True)

    def _set_controls_enabled(self, ready: bool) -> None:
        status = self._status if ready else {}
        for button in self.lens_buttons.values():
            button.setEnabled(bool(ready))
        self.torch_btn.setEnabled(bool(ready and status.get("torchAvailable")))
        for button in self.quality_buttons.values():
            button.setEnabled(bool(ready))
        for button in self.fps_buttons.values():
            button.setEnabled(bool(ready))
        for button in self.rotation_buttons.values():
            button.setEnabled(bool(ready))
        try:
            max_zoom = float(status.get("maxZoom") or 1.0)
        except (TypeError, ValueError):
            max_zoom = 1.0
        self.zoom_slider.setEnabled(bool(ready and max_zoom > 1.001))
        self.snapshot_btn.setEnabled(bool(ready))

    def _update_controls(self, status: dict[str, Any], ready: bool) -> None:
        cameras = status.get("cameras")
        if not isinstance(cameras, list) or not cameras:
            facings = status.get("availableFacings") or []
            cameras = [{"key": facing} for facing in facings] or (
                [{"key": status.get("facing")}] if status.get("facing") else []
            )
        self._sync_lens_buttons(cameras)
        active_key = status.get("cameraKey") or status.get("activeCamera") or status.get("facing")
        self._set_checked(
            self.lens_group,
            [(button, key == active_key) for key, button in self.lens_buttons.items()],
        )
        torch_on = bool(status.get("torch"))
        self.torch_btn.setChecked(torch_on)
        self.torch_btn.setText("On" if torch_on else "Off")
        torch_available = bool(status.get("torchAvailable"))
        self.torch_hint.setVisible(not torch_available)

        quality = status.get("quality") or "medium"
        self._set_checked(
            self.quality_group,
            [(button, key == quality) for key, button in self.quality_buttons.items()],
        )
        try:
            fps_limit = int(status.get("fpsLimit") or 20)
        except (TypeError, ValueError):
            fps_limit = 20
        self._set_checked(
            self.fps_group,
            [(button, limit == fps_limit) for limit, button in self.fps_buttons.items()],
        )
        try:
            rotation = int(status.get("rotation") or 0)
        except (TypeError, ValueError):
            rotation = 0
        self._set_checked(
            self.rotation_group,
            [(button, degrees == rotation) for degrees, button in self.rotation_buttons.items()],
        )

        try:
            max_zoom = float(status.get("maxZoom") or 1.0)
            zoom = max(0.0, min(1.0, float(status.get("zoom") or 0.0)))
            ratio = float(status.get("zoomRatio") or (1.0 + (max_zoom - 1.0) * zoom))
        except (TypeError, ValueError):
            max_zoom, zoom, ratio = 1.0, 0.0, 1.0
        if not self.zoom_slider.isSliderDown() and not self._zoom_timer.isActive():
            self._updating_zoom = True
            self.zoom_slider.setValue(int(round(zoom * 1000)))
            self._updating_zoom = False
            self.zoom_value.setText(f"{ratio:.1f}×")
        self._set_controls_enabled(ready)

    def _apply_status_to_ui(self) -> None:
        if not self._active:
            return
        status = self._status
        error = status.get("error")
        ready = bool(status.get("cameraReady")) and not error
        self._ready = ready
        self._update_stats(status)
        self._update_controls(status, ready)

        if error:
            self._set_state("Camera error", "error", str(error))
            self.video.set_message(
                "Camera unavailable",
                f"{error}\nUse Retry in the Lensport app on the phone, or change the lens below.",
                error=True,
            )
        elif not ready:
            self._set_state("Starting…", "busy", "The phone is opening the camera.")
            self.video.set_message("Starting camera…", "Waiting for the first frames from the phone.")
        elif self._stream_ok:
            self._set_state("Live", "live", "Streaming from the phone camera.")
        else:
            self._set_state("Connecting…", "busy", "Waiting for the video stream from the phone.")

    # ------------------------------------------------------------------ session lifecycle

    def _on_connect_clicked(self) -> None:
        if self._active:
            self._end_session("Disconnected.")
            self._auto_discover_enabled = False
            return
        try:
            base_url = normalize_base_url(self.url_edit.text())
            token = normalize_token(self.token_edit.text())
        except PocketCamError as exc:
            self._show_field_error(str(exc))
            return
        self.base_url = base_url
        self.token = token
        self.url_edit.setText(base_url)
        self.token_edit.setText(token)
        self.settings.setValue("last_url", base_url)
        self._start_session()

    def _show_field_error(self, message: str) -> None:
        self.statusBar().showMessage(message, 7000)
        if "pairing code" in message.lower():
            self.token_edit.setFocus()
            self.token_edit.selectAll()
        elif "address" in message.lower():
            self.url_edit.setFocus()
            self.url_edit.selectAll()

    def _start_session(self) -> None:
        self._session_gen += 1
        self._active = True
        self._ready = False
        self._stream_ok = False
        self._status = {}
        self._poll_inflight = False
        self._status_failures = 0
        self._set_session_fields_enabled(False)
        self.connect_btn.setText("Disconnect")
        self._set_controls_enabled(False)
        self._reset_stats()
        self._zoom_timer.stop()
        self._set_state("Connecting…", "busy", f"Waiting for {self.base_url}.")
        self.video.set_message(
            "Connecting to camera…",
            f"Looking for Lensport at {self.base_url}.",
        )

        worker = StreamWorker(self.base_url, self.token)
        worker.frameReady.connect(self._on_frame)
        worker.stateChanged.connect(self._on_stream_state)
        worker.fatalError.connect(self._on_stream_fatal)
        self._worker = worker
        worker.start()
        self._poll_timer.start()
        self._poll_status()

    def _end_session(self, message: str | None = None) -> None:
        self._session_gen += 1
        self._active = False
        self._ready = False
        self._stream_ok = False
        self._status = {}
        self._poll_inflight = False
        self._status_failures = 0
        self._poll_timer.stop()
        self._zoom_timer.stop()
        self._discover_timer.stop()
        worker = self._worker
        self._worker = None
        if worker is not None:
            worker.stop()
            worker.wait(2000)
        self._reset_session_ui(show_placeholder=True)
        if message:
            self.statusBar().showMessage(message, 5000)

    def _worker_is_current(self) -> bool:
        return self._active and self._worker is not None and self.sender() is self._worker

    def _on_stream_state(self, connected: bool, message: str) -> None:
        if not self._worker_is_current():
            return
        self._stream_ok = bool(connected)
        if connected:
            self._status_failures = 0
            if self._status:
                self._apply_status_to_ui()
            return
        error = self._status.get("error") if self._status else None
        if error:
            return  # the status panel already explains the camera error
        ready = bool(self._status.get("cameraReady"))
        if ready:
            self._ready = False
            self._set_controls_enabled(False)
            self._set_state("Reconnecting…", "busy", "The video stream stopped. Reconnecting automatically…")
            self.video.set_message(
                "Reconnecting to video…",
                "The stream stopped unexpectedly. Retrying automatically while the phone is reachable.",
            )
        elif not self._status:
            self._set_state("Connecting…", "busy", "Waiting for the phone to answer…")

    def _on_stream_fatal(self, message: str) -> None:
        if not self._worker_is_current():
            return
        token_problem = "pairing code" in message.lower()
        self._auto_discover_enabled = False
        self._end_session()
        self._set_state("Not connected", "error", message)
        self.video.set_message("Pairing code rejected" if token_problem else "Cannot open video", message, error=True)
        self.statusBar().showMessage(message, 9000)
        if token_problem:
            self.token_edit.setFocus()
            self.token_edit.selectAll()
        else:
            self.url_edit.setFocus()
            self.url_edit.selectAll()

    def _on_frame(self, image: QImage) -> None:
        if not self._worker_is_current():
            return
        self._stream_ok = True
        if self._cached_token_saved_for_gen != self._session_gen:
            save_cached_token(self.token)
            self._cached_token_saved_for_gen = self._session_gen
        self._last_frame_at = time.monotonic()
        self.video.set_frame(image)
        if self._ready and self.state_pill.text() != "Live":
            self._set_state("Live", "live", "Streaming from the phone camera.")

    # ------------------------------------------------------------------ API calls

    def _run_api(
        self,
        gen: int | None,
        function: Callable,
        args: tuple = (),
        kwargs: dict[str, Any] | None = None,
        on_ok: Callable | None = None,
        on_err: Callable | None = None,
    ) -> None:
        request_id = next(self._api_seq)
        self._api_requests[request_id] = (gen, on_ok, on_err)
        kwargs = kwargs or {}

        def work() -> None:
            try:
                result = function(*args, **kwargs)
            except PocketCamError as exc:
                self._api_failed.emit(request_id, str(exc))
            except Exception as exc:  # defensive: never leave a callback hanging
                self._api_failed.emit(request_id, f"Unexpected error: {exc}")
            else:
                self._api_done.emit(request_id, result)

        threading.Thread(target=work, daemon=True, name="Lensport-API").start()

    def _handle_api_done(self, request_id: int, result: object) -> None:
        entry = self._api_requests.pop(request_id, None)
        if entry is None:
            return
        gen, on_ok, _ = entry
        if gen is not None and (gen != self._session_gen or not self._active):
            return
        if on_ok is not None:
            on_ok(result)

    def _handle_api_failed(self, request_id: int, message: str) -> None:
        entry = self._api_requests.pop(request_id, None)
        if entry is None:
            return
        gen, _, on_err = entry
        if gen is not None and (gen != self._session_gen or not self._active):
            return
        if on_err is not None:
            on_err(message)
        else:
            self.statusBar().showMessage(message, 7000)

    def _poll_status(self) -> None:
        if not self._active or self._poll_inflight:
            return
        self._poll_inflight = True
        gen = self._session_gen

        def ok(status: dict) -> None:
            self._poll_inflight = False
            if gen != self._session_gen or not self._active:
                return
            self._status_failures = 0
            self._status = status
            self._apply_status_to_ui()

        def err(message: str) -> None:
            self._poll_inflight = False
            if gen != self._session_gen or not self._active:
                return
            self._status_failures += 1
            if self._status_failures < 2:
                return
            self._ready = False
            self._set_controls_enabled(False)
            self._set_state("Unreachable", "error", message)
            if not self._stream_ok:
                self.video.set_message("Can't reach the phone", message, error=True)

        self._run_api(gen, get_status, (self.base_url, self.token), {"timeout": 2.5}, ok, err)

    def _poll_after_action(self) -> None:
        if self._active:
            self._poll_status()

    def _send_control(self, action: str, value: str | None = None) -> None:
        if not self._active:
            return
        gen = self._session_gen

        def ok(result: object) -> None:
            message = result.get("message") if isinstance(result, dict) else ""
            if message:
                self.statusBar().showMessage(str(message), 2500)
            QTimer.singleShot(350, self._poll_after_action)

        def err(message: str) -> None:
            self.statusBar().showMessage(message, 7000)
            QTimer.singleShot(100, self._poll_after_action)

        self._run_api(gen, send_control, (self.base_url, self.token, action, value), {"timeout": 4.0}, ok, err)

    # ------------------------------------------------------------------ control handlers

    def _on_camera_clicked(self, key: str) -> None:
        if not self._active or not self._ready:
            return
        active_key = self._status.get("cameraKey") or self._status.get("activeCamera") or self._status.get("facing")
        if key == active_key:
            return
        self._send_control("camera", key)

    def _on_torch_clicked(self, checked: bool) -> None:
        if not self._active or not self._ready:
            return
        self.torch_btn.setText("On" if checked else "Off")
        self._send_control("torch", "on" if checked else "off")

    def _on_quality_clicked(self, key: str) -> None:
        if not self._active or not self._ready:
            return
        if key == self._status.get("quality"):
            return
        self._send_control("quality", key)

    def _on_fps_clicked(self, limit: int) -> None:
        if not self._active or not self._ready:
            return
        try:
            current = int(self._status.get("fpsLimit") or 20)
        except (TypeError, ValueError):
            current = 20
        if limit == current:
            return
        self._send_control("fps", str(limit))

    def _on_rotation_clicked(self, degrees: int) -> None:
        if not self._active or not self._ready:
            return
        try:
            current = int(self._status.get("rotation") or 0)
        except (TypeError, ValueError):
            current = 0
        if degrees == current:
            return
        self._send_control("rotate", str(degrees))

    def _on_zoom_changed(self, value: int) -> None:
        if self._updating_zoom:
            return
        try:
            max_zoom = float(self._status.get("maxZoom") or 1.0)
        except (TypeError, ValueError):
            max_zoom = 1.0
        normalized = max(0.0, min(1.0, value / 1000.0))
        self.zoom_value.setText(f"{1.0 + (max_zoom - 1.0) * normalized:.1f}×")
        if self._active and self._ready and self.zoom_slider.isEnabled():
            self._zoom_timer.start()

    def _commit_zoom(self) -> None:
        if not self._active or not self._ready:
            return
        normalized = max(0.0, min(1.0, self.zoom_slider.value() / 1000.0))
        self._send_control("zoom", f"{normalized:.3f}")

    def _on_snapshot_clicked(self) -> None:
        if not self._active or not self._ready:
            return
        pictures = QStandardPaths.writableLocation(QStandardPaths.StandardLocation.PicturesLocation)
        if not pictures:
            pictures = os.path.expanduser("~")
        default_name = os.path.join(pictures, f"pocketcam-{datetime.now():%Y%m%d-%H%M%S}.jpg")
        path, _ = QFileDialog.getSaveFileName(self, "Save snapshot", default_name, "JPEG image (*.jpg *.jpeg)")
        if not path:
            return
        if not os.path.splitext(path)[1]:
            path += ".jpg"
        gen = self._session_gen
        self.snapshot_btn.setEnabled(False)
        self.statusBar().showMessage("Saving snapshot…")

        def ok(saved: object) -> None:
            self.statusBar().showMessage(f"Snapshot saved to {saved}", 6000)
            if self._active and self._ready:
                self.snapshot_btn.setEnabled(True)

        def err(message: str) -> None:
            self.statusBar().showMessage(message, 8000)
            QMessageBox.warning(self, "Snapshot", message)
            if self._active and self._ready:
                self.snapshot_btn.setEnabled(True)

        self._run_api(gen, take_snapshot, (self.base_url, self.token, path), {"timeout": 10.0}, ok, err)

    def _on_usb_clicked(self) -> None:
        """The Detect button: search USB, Wi-Fi and wired LAN, then connect if we have a token."""
        if self._active:
            return
        self._auto_discover_enabled = True
        self._discovery_had_result = False
        self._start_discovery(manual=True)

    def _auto_discover(self, manual: bool = False) -> None:
        if not manual:
            if (not self._auto_discover_enabled or self._active or self._discovery_inflight
                    or self._discovery_had_result):
                return
        self._start_discovery(manual=manual)

    def _start_discovery(self, manual: bool) -> None:
        if self._active or self._discovery_inflight:
            return
        self._discovery_inflight = True
        if manual:
            self.usb_btn.setEnabled(False)
            self.statusBar().showMessage("Looking for a Lensport on USB, Wi-Fi or wired LAN…")

        def ok(results: object) -> None:
            self._discovery_inflight = False
            if manual:
                self.usb_btn.setEnabled(not self._active)
            if self._active:
                return
            cameras = results if isinstance(results, list) else []
            if not cameras:
                if manual:
                    self.statusBar().showMessage(
                        "No Lensport found. Start streaming on the phone and connect it by USB "
                        "or the same Wi-Fi / wired network.",
                        9000,
                    )
                return
            chosen = cameras[0]
            self._discovery_had_result = True
            self.url_edit.setText(chosen.url)
            self.settings.setValue("last_url", chosen.url)
            if not self.token_edit.text().strip():
                cached = load_cached_token()
                if cached:
                    self.token_edit.setText(cached)
            self.statusBar().showMessage(
                f"Found {chosen.name} via {chosen.transport} at {chosen.url}",
                6000,
            )
            if self.token_edit.text().strip():
                self._on_connect_clicked()
            else:
                self.token_edit.setFocus()

        def err(message: str) -> None:
            self._discovery_inflight = False
            if manual:
                self.usb_btn.setEnabled(not self._active)
                self.statusBar().showMessage(message, 8000)

        self._run_api(None, discover_cameras, (), {"timeout": 1.2}, ok, err)

    # ------------------------------------------------------------------ window events

    def _toggle_fullscreen(self) -> None:
        if self.isFullScreen():
            self.showNormal()
        else:
            self.showFullScreen()

    def _leave_fullscreen(self) -> None:
        if self.isFullScreen():
            self.showNormal()

    def closeEvent(self, event) -> None:  # noqa: N802
        self._poll_timer.stop()
        self._zoom_timer.stop()
        worker = self._worker
        self._worker = None
        self._active = False
        if worker is not None:
            worker.stop()
            worker.wait(2000)
        self.settings.setValue("geometry", self.saveGeometry())
        self.settings.setValue("last_url", self.url_edit.text().strip())
        super().closeEvent(event)


def run_gui(initial_url: str, initial_token: str, auto_connect: bool, usb: bool) -> int:
    app = QApplication.instance() or QApplication([])
    app.setApplicationName("Lensport")
    app.setOrganizationName("Lensport")
    app.setStyle("Fusion")
    app.setFont(pick_font())
    app.setStyleSheet(APP_QSS)
    window = PocketCamWindow(
        initial_url=initial_url,
        initial_token=initial_token,
        auto_connect=auto_connect,
        usb=usb,
    )
    window.show()
    return app.exec()
