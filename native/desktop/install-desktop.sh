#!/bin/sh
# Installs Lensport launchers and the shared app icon for the current user.
set -e
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
DEST="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
ICON_DEST="${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor"
mkdir -p "$DEST"
for f in com.pocketcam.PocketCam.KDE.desktop com.pocketcam.PocketCam.GTK.desktop com.pocketcam.PocketCam.X11.desktop; do
    sed "s#Exec=.*pocketcam#Exec=$ROOT/pocketcam#" "$HERE/$f" > "$DEST/$f"
done
if [ -d "$ROOT/linux/icons/hicolor" ]; then
    cp -r "$ROOT/linux/icons/hicolor/." "$ICON_DEST/"
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f -t "$ICON_DEST" >/dev/null 2>&1 || true
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$DEST" >/dev/null 2>&1 || true
fi
echo "Installed Lensport (KDE/Qt), (GNOME/GTK), (Low RAM / X11) + icon in $DEST"
