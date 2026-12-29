#!/usr/bin/env python3
"""Lensport for Linux: desktop viewer + remote control + headless CLI.

Examples:
  ./pocketcam.py                                  # open the GUI
  ./pocketcam.py --url 192.168.1.42:8080 --token ABC123
  ./pocketcam.py --usb --token ABC123 --status    # use a USB cable via adb forward
  ./pocketcam.py --url 192.168.1.42:8080 --token ABC123 --snapshot shot.jpg
  ./pocketcam.py --url 192.168.1.42:8080 --token ABC123 --control torch=on
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import urllib.parse

from pocketcam_client import (
    PocketCamError,
    discover_cameras,
    get_status,
    load_cached_token,
    normalize_base_url,
    normalize_token,
    run_usb_forward,
    send_control,
    take_snapshot,
    usb_base_url,
)

VERSION = "1.0"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="pocketcam",
        description="Use an Android phone as a camera on Linux over Wi-Fi, wired LAN, or USB.",
    )
    parser.add_argument("--url", help="Phone address, e.g. 192.168.1.42:8080")
    parser.add_argument("--token", help="Pairing code shown in the Lensport app (or POCKETCAM_TOKEN)")
    parser.add_argument(
        "--usb",
        action="store_true",
        help="Use a USB cable: run 'adb forward' and talk to the phone at 127.0.0.1",
    )
    parser.add_argument("--connect", action="store_true", help="GUI: connect immediately after opening")
    parser.add_argument(
        "--virtual-camera",
        nargs="?",
        const="/dev/video10",
        default=None,
        metavar="DEVICE",
        help="Expose the stream as a real camera device (default /dev/video10) using "
        "v4l2loopback + ffmpeg, so Google Meet/Zoom/OBS list it as a camera. "
        "Run this in its own terminal; Ctrl+C stops it.",
    )
    parser.add_argument("--version", action="version", version=f"Lensport Linux {VERSION}")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--discover", action="store_true",
                      help="Find Lensport phones on USB, Wi-Fi and wired LAN, print JSON and exit")
    mode.add_argument("--status", action="store_true", help="Print the phone's JSON status and exit")
    mode.add_argument("--snapshot", metavar="FILE", help="Save one full-resolution JPEG and exit")
    mode.add_argument(
        "--control",
        metavar="ACTION[=VALUE]",
        action="append",
        help="Send a control action and exit (repeatable): torch=on, camera=front, "
        "quality=high, zoom=0.5, retry",
    )
    return parser


def _resolve_target(args: argparse.Namespace, need_token: bool) -> tuple[str, str]:
    """Returns (base_url, token) for headless modes, running USB forwarding when asked."""
    raw_token = args.token or os.environ.get("POCKETCAM_TOKEN", "") or load_cached_token()
    token = normalize_token(raw_token) if need_token else ""
    if args.usb:
        port, _message = run_usb_forward()
        base_url = usb_base_url(port)
    elif args.url:
        base_url = normalize_base_url(args.url)
    else:
        raise PocketCamError("Add --url <phone-address> or --usb.")
    return base_url, token


def run_virtual_camera(args: argparse.Namespace) -> int:
    """Feeds the phone's MJPEG stream into a v4l2loopback device via ffmpeg."""
    device = args.virtual_camera
    if not shutil.which("ffmpeg"):
        raise PocketCamError("ffmpeg is required for --virtual-camera but was not found in PATH.")
    if not os.path.exists(device):
        number = "".join(ch for ch in os.path.basename(device) if ch.isdigit()) or "10"
        raise PocketCamError(
            f"{device} does not exist yet. Load the v4l2loopback module once (admin password needed):\n"
            f'  sudo modprobe v4l2loopback exclusive_caps=1 card_label="Lensport" video_nr={number}\n'
            f"Then run the same command again."
        )
    if not os.access(device, os.W_OK):
        raise PocketCamError(
            f"{device} is not writable by your user. Give access with:\n"
            f"  sudo chmod a+rw {device}\n"
            f"(or add yourself to the video group and log in again)."
        )
    base_url, token = _resolve_target(args, need_token=True)
    stream_url = f"{base_url}/video?token={urllib.parse.quote(token)}"
    print(f"Exposing Lensport as {device}. In Meet/Zoom/OBS choose the 'Lensport' camera.")
    print("Keep this terminal open; press Ctrl+C to stop the virtual camera.")
    command = [
        "ffmpeg",
        "-hide_banner",
        "-loglevel",
        "warning",
        "-fflags",
        "nobuffer",
        "-flags",
        "low_delay",
        "-i",
        stream_url,
        "-vf",
        "format=yuv420p",
        "-f",
        "v4l2",
        "-pix_fmt",
        "yuv420p",
        device,
    ]
    try:
        code = subprocess.call(command)
    except KeyboardInterrupt:
        return 130
    if code != 0:
        raise PocketCamError(
            f"ffmpeg exited with code {code}. Check that {device} is a v4l2loopback output device "
            "and that no other program is writing to it."
        )
    return 0


def run_headless(args: argparse.Namespace) -> int:
    control_actions: list[str] = args.control or []
    if args.virtual_camera:
        return run_virtual_camera(args)
    if args.discover:
        cameras = discover_cameras(1.2)
        print(json.dumps([camera.to_dict() for camera in cameras], indent=2))
        if not cameras:
            print(
                "No Lensport found. Start streaming on the phone and connect it by USB or the same network.",
                file=sys.stderr,
            )
            return 1
        return 0
    if args.status:
        base_url, token = _resolve_target(args, need_token=True)
        status = get_status(base_url, token)
        print(json.dumps(status, indent=2, sort_keys=True))
        return 0

    if args.snapshot:
        base_url, token = _resolve_target(args, need_token=True)
        saved = take_snapshot(base_url, token, args.snapshot)
        print(f"Snapshot saved to {saved}")
        return 0

    if control_actions:
        base_url, token = _resolve_target(args, need_token=True)
        for item in control_actions:
            action, sep, value = item.partition("=")
            action = action.strip()
            if not action:
                raise PocketCamError("Empty --control action.")
            reply = send_control(base_url, token, action, value if sep else None)
            message = reply.get("message") or json.dumps(reply)
            print(message)
        return 0

    return -1


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    headless = bool(args.discover or args.status or args.snapshot or args.control or args.virtual_camera)
    try:
        if headless:
            return run_headless(args)
        token = args.token or os.environ.get("POCKETCAM_TOKEN", "")
        try:
            from pocketcam_ui import run_gui
        except ImportError as exc:
            raise PocketCamError(
                "The desktop UI needs PySide6. Install it with: python3 -m pip install PySide6 "
                f"({exc}). Headless --status/--snapshot/--control work without PySide6."
            ) from None
        return run_gui(
            initial_url=args.url or "",
            initial_token=token,
            auto_connect=args.connect,
            usb=args.usb,
        )
    except PocketCamError as exc:
        print(f"pocketcam: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
