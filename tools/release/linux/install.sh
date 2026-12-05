#!/bin/sh
# Puts Optum Audit in your app launcher, for you only (no sudo): the program in ~/.local/bin, its icon
# and its launcher entry in ~/.local/share. Run it from the folder you unpacked.
#   ./install.sh            install, or update to this version
#   ./install.sh --remove   take it out again (your choices and reports stay: "Forget everything" in the app empties them)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bin="$HOME/.local/bin"
data="${XDG_DATA_HOME:-$HOME/.local/share}"
icon="$data/icons/hicolor/256x256/apps/optum-audit.png"
entry="$data/applications/optum-audit.desktop"

if [ "${1:-}" = "--remove" ]; then
  rm -f "$bin/optum-audit" "$icon" "$entry"
  echo "Optum Audit is out of your launcher. Your data is still in $data/optum-audit."
  exit 0
fi

mkdir -p "$bin" "$(dirname "$icon")" "$(dirname "$entry")"
cp "$here/optum-audit" "$bin/optum-audit.new" && chmod 755 "$bin/optum-audit.new" && mv -f "$bin/optum-audit.new" "$bin/optum-audit"
cp "$here/optum-audit.png" "$icon"
cat > "$entry" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Optum Audit
Comment=Find the software you pay for, choose what counts, and get your report
Exec="$bin/optum-audit"
Icon=optum-audit
Terminal=false
Categories=Office;Finance;
StartupWMClass=optum-audit
DESKTOP
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$data/applications" >/dev/null 2>&1 || true
echo "Optum Audit is in your app launcher (search for \"Optum\"). To take it out: ./install.sh --remove"
