#!/usr/bin/env bash
# Build Lensport Linux release packages: .deb, .rpm and .AppImage.
# Usage: packaging/build_linux.sh [version]
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION="${1:-0.1.0}"
DIST="$ROOT/dist"
WORK="$ROOT/.packaging-work"
STAGE="$WORK/root"
APPDIR="$WORK/Lensport.AppDir"

echo "==> Building native binaries"
make -C "$ROOT/native" -j"$(nproc)"

rm -rf "$WORK"
mkdir -p "$STAGE/usr/bin" "$STAGE/usr/lib/lensport" "$STAGE/usr/share/applications" \
         "$STAGE/usr/share/icons/hicolor" "$DIST"

# Installed launcher (finds binaries in ../lib/lensport)
install -m 755 "$ROOT/pocketcam" "$STAGE/usr/bin/lensport"

# Binaries + core library
for b in pocketcam-gtk pocketcam-kde pocketcam-native libpocketcam-core.so; do
    install -m 755 "$ROOT/native/$b" "$STAGE/usr/lib/lensport/$b"
done

# Desktop entry + icons (installed under the Lensport icon name)
install -m 644 "$ROOT/packaging/lensport.desktop" "$STAGE/usr/share/applications/lensport.desktop"
mkdir -p "$STAGE/usr/share/icons/hicolor/scalable/apps"
install -m 644 "$ROOT/assets/icon/pocketcam.svg" "$STAGE/usr/share/icons/hicolor/scalable/apps/lensport.svg"
for sz in 16 24 32 48 64 128 256 512; do
    d="$STAGE/usr/share/icons/hicolor/${sz}x${sz}/apps"
    mkdir -p "$d"
    install -m 644 "$ROOT/linux/icons/hicolor/${sz}x${sz}/apps/pocketcam.png" "$d/lensport.png"
done

echo "==> Building .deb and .rpm with nfpm"
NFPM="$WORK/nfpm"
if [ ! -x "$NFPM" ]; then
    curl -fsSL -o "$WORK/nfpm.tar.gz" \
      "https://github.com/goreleaser/nfpm/releases/download/v2.49.2/nfpm_2.49.2_Linux_x86_64.tar.gz"
    tar -C "$WORK" -xzf "$WORK/nfpm.tar.gz" nfpm
    chmod +x "$NFPM"
fi

cat > "$WORK/nfpm.yaml" <<EOF
name: lensport
arch: amd64
platform: linux
version: "${VERSION}"
section: video
priority: optional
maintainer: "Anindra <anindrakarmakar+git@proton.me>"
description: "Use your Android phone as a wireless or USB webcam for your computer"
vendor: Lensport
homepage: "https://github.com/an1ndra/lensport"
license: "GPL-3.0 + No-AI-Training Addendum"
contents:
  - src: ${STAGE}/usr/bin/lensport
    dst: /usr/bin/lensport
    file_info:
      mode: 0755
  - src: ${STAGE}/usr/lib/lensport
    dst: /usr/lib/lensport
  - src: ${STAGE}/usr/share/applications/lensport.desktop
    dst: /usr/share/applications/lensport.desktop
  - src: ${STAGE}/usr/share/icons/hicolor
    dst: /usr/share/icons/hicolor
EOF

"$NFPM" package --config "$WORK/nfpm.yaml" --packager deb \
    --target "$DIST/lensport_${VERSION}_amd64.deb"
"$NFPM" package --config "$WORK/nfpm.yaml" --packager rpm \
    --target "$DIST/lensport-${VERSION}-1.x86_64.rpm"

echo "==> Building AppImage"
cp -a "$STAGE/." "$APPDIR/"
mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
install -m 644 "$ROOT/linux/icons/hicolor/256x256/apps/pocketcam.png" "$APPDIR/lensport.png"
install -m 644 "$ROOT/packaging/lensport.desktop" "$APPDIR/lensport.desktop"
cat > "$APPDIR/AppRun" <<'EOF'
#!/bin/sh
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export LD_LIBRARY_PATH="$HERE/usr/lib/lensport:${LD_LIBRARY_PATH:-}"
exec "$HERE/usr/bin/lensport" "$@"
EOF
chmod +x "$APPDIR/AppRun"

APPIMAGETOOL="$WORK/squashfs-root/AppRun"
if [ ! -x "$APPIMAGETOOL" ]; then
    curl -fsSL -o "$WORK/appimagetool.AppImage" \
      "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
    chmod +x "$WORK/appimagetool.AppImage"
    (cd "$WORK" && ./appimagetool.AppImage --appimage-extract >/dev/null)
fi
ARCH=x86_64 "$APPIMAGETOOL" "$APPDIR" "$DIST/Lensport-${VERSION}-x86_64.AppImage"

ls -lh "$DIST"
