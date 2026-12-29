#!/bin/sh
# Installs High frequency view for the current user. `./install.sh --remove` takes it away again.
set -e
cd "$(dirname "$0")"
BIN="$HOME/.local/bin"
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
if [ "$1" = "--remove" ]; then
  "$BIN/high-frequency-view" --quit 2>/dev/null || true
  rm -f "$BIN/high-frequency-view" "$APPS/high-frequency-view.desktop" "${XDG_CONFIG_HOME:-$HOME/.config}/autostart/high-frequency-view.desktop"
  echo "Removed."
  exit 0
fi
missing=$(ldd ./high-frequency-view | grep "not found" || true)
if [ -n "$missing" ]; then
  echo "Missing libraries (install GTK 3, libXcomposite and libXdamage with your package manager):"
  echo "$missing"
  exit 1
fi
mkdir -p "$BIN" "$APPS"
install -m 755 high-frequency-view "$BIN/"
sed "s|^Exec=high-frequency-view|Exec=\"$BIN/high-frequency-view\"|" high-frequency-view.desktop > "$APPS/high-frequency-view.desktop"
echo "Installed. Start \"High frequency view\" from the applications menu, or run $BIN/high-frequency-view"
