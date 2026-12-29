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

echo "==> Building .deb and .rpm with fpm"
if ! command -v fpm >/dev/null 2>&1; then
    if sudo -n true 2>/dev/null; then
        sudo gem install --no-document fpm
    else
        gem install --user-install --no-document fpm
        export PATH="$(ruby -e 'puts Gem.user_dir')/bin:$PATH"
    fi
fi

COMMON_ARGS=(
    -s dir -C "$STAGE"
    -n lensport -v "$VERSION"
    --description "Use your Android phone as a wireless or USB webcam for your computer"
    --url "https://github.com/an1ndra/lensport"
    --vendor "Lensport"
    --license "GPL-3.0 + No-AI-Training Addendum"
    --category "video"
    --maintainer "Anindra <anindrakarmakar+git@proton.me>"
    --deb-no-default-config-files
    --rpm-summary "Phone webcam for your computer"
)

fpm "${COMMON_ARGS[@]}" -t deb --architecture amd64 -p "$DIST/lensport_${VERSION}_amd64.deb" .
fpm "${COMMON_ARGS[@]}" -t rpm --architecture x86_64 --rpm-os linux -p "$DIST/lensport-${VERSION}-1.x86_64.rpm" .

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

APPIMAGETOOL="$WORK/appimagetool"
if [ ! -x "$APPIMAGETOOL" ]; then
    curl -fsSL -o "$WORK/appimagetool.AppImage" \
      "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
    chmod +x "$WORK/appimagetool.AppImage"
    (cd "$WORK" && ./appimagetool.AppImage --appimage-extract >/dev/null)
    mv "$WORK/squashfs-root/AppRun" "$APPIMAGETOOL"
    chmod +x "$APPIMAGETOOL"
fi
ARCH=x86_64 "$APPIMAGETOOL" "$APPDIR" "$DIST/Lensport-${VERSION}-x86_64.AppImage"

ls -lh "$DIST"
