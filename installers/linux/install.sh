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
ldd_status=0
ldd_out=$(LC_ALL=C ldd ./high-frequency-view 2>&1) || ldd_status=$?
linker_err=$(printf '%s\n' "$ldd_out" | grep -E "version .* not found|error while loading|not a dynamic executable" || true)
if [ -z "$linker_err" ] && [ "$ldd_status" -ne 0 ]; then
  linker_err=$(printf '%s\n' "$ldd_out" | grep -v '^[[:space:]]' || true)
  [ -n "$linker_err" ] || linker_err="$ldd_out"
fi
missing=$(printf '%s\n' "$ldd_out" | grep "=> not found" || true)
if [ -n "$linker_err" ]; then
  echo "Cannot run high-frequency-view on this system (dynamic linker error):" >&2
  printf '%s\n' "$linker_err" >&2
fi
if [ -n "$missing" ]; then
  echo "Missing libraries (install GTK 3, libXcomposite and libXdamage with your package manager):" >&2
  printf '%s\n' "$missing" >&2
fi
if [ -n "$linker_err" ] || [ -n "$missing" ]; then
  exit 1
fi
mkdir -p "$BIN" "$APPS"
install -m 755 high-frequency-view "$BIN/"
sed "s|^Exec=high-frequency-view|Exec=\"$BIN/high-frequency-view\"|" high-frequency-view.desktop > "$APPS/high-frequency-view.desktop"
echo "Installed. Start \"High frequency view\" from the applications menu, or run $BIN/high-frequency-view"
