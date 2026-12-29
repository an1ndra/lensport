#!/usr/bin/env python3
"""Upload an APK to VirusTotal, wait for the analysis and write a text report.

Usage:
    VIRUSTOTAL_API_KEY=... python3 tools/virustotal_scan.py path/to/app.apk [report.txt]

Uses only the Python standard library. The API key is read from the environment
and is never written to the report.
"""
import json
import os
import sys
import time
import urllib.error
import urllib.request
import uuid

API = "https://www.virustotal.com/api/v3"


def build_multipart(path):
    boundary = "----LensportVT" + uuid.uuid4().hex
    filename = os.path.basename(path)
    with open(path, "rb") as f:
        data = f.read()
    body = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="file"; filename="{filename}"\r\n'
        f"Content-Type: application/vnd.android.package-archive\r\n\r\n"
    ).encode() + data + f"\r\n--{boundary}--\r\n".encode()
    return body, f"multipart/form-data; boundary={boundary}"


def request(url, key, data=None, headers=None):
    h = {"x-apikey": key}
    if headers:
        h.update(headers)
    req = urllib.request.Request(url, data=data, headers=h, method="POST" if data else "GET")
    try:
        with urllib.request.urlopen(req, timeout=120) as resp:
            return json.load(resp)
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", "replace")[:500]
        raise SystemExit(f"VirusTotal API error {exc.code}: {detail}")


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: virustotal_scan.py <apk> [report.txt]")
    apk = sys.argv[1]
    report_path = sys.argv[2] if len(sys.argv) > 2 else None
    key = os.environ.get("VIRUSTOTAL_API_KEY", "").strip()
    if not key:
        raise SystemExit("VIRUSTOTAL_API_KEY is not set")
    if not os.path.isfile(apk):
        raise SystemExit(f"file not found: {apk}")

    body, content_type = build_multipart(apk)
    uploaded = request(f"{API}/files", key, data=body, headers={"Content-Type": content_type})
    analysis_id = uploaded["data"]["id"]
    print(f"Uploaded {os.path.basename(apk)} (analysis {analysis_id})")

    analysis = None
    for attempt in range(80):
        analysis = request(f"{API}/analyses/{analysis_id}", key)
        status = analysis["data"]["attributes"].get("status", "")
        if status == "completed":
            break
        time.sleep(15)
    else:
        raise SystemExit("VirusTotal analysis timed out")

    attrs = analysis["data"]["attributes"]
    stats = attrs.get("stats", {})
    sha256 = attrs.get("sha256", "")
    link = f"https://www.virustotal.com/gui/file/{sha256}" if sha256 else ""
    lines = [
        f"File: {os.path.basename(apk)}",
        f"SHA-256: {sha256}",
        f"Report: {link}",
        f"Stats: {json.dumps(stats, sort_keys=True)}",
        "",
    ]
    for engine, result in sorted(attrs.get("results", {}).items()):
        if isinstance(result, dict) and result.get("category") not in ("undetected", "harmless", "type-unsupported"):
            lines.append(f"- {engine}: {result.get('category')} / {result.get('result')}")
    report = "\n".join(lines) + "\n"
    print(report)
    if report_path:
        with open(report_path, "w") as f:
            f.write(report)
    malicious = int(stats.get("malicious", 0)) + int(stats.get("suspicious", 0))
    if malicious:
        print(f"WARNING: {malicious} engines flagged this APK", file=sys.stderr)


if __name__ == "__main__":
    main()
