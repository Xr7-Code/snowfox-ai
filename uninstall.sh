#!/usr/bin/env bash
# ============================================================
#  snowfox-ai — uninstall.sh
# ============================================================
set -euo pipefail

BIN_DIR="${SNOWFOX_BIN_DIR:-/usr/local/bin}"
REAL_USER="${SNOWFOX_REAL_USER:-${SUDO_USER:-$(id -un)}}"
REAL_HOME="${SNOWFOX_REAL_HOME:-$(getent passwd "$REAL_USER" 2>/dev/null | cut -d: -f6)}"

# 1. Binary entfernen (macht stash zwar auch als Fallback, sauberer ist es hier direkt)
if [[ -f "$BIN_DIR/snowfox-ai" ]]; then
    rm -f "$BIN_DIR/snowfox-ai"
    echo "Removed $BIN_DIR/snowfox-ai"
fi

# 2. User-Konfiguration bewusst behalten (API-Keys/Settings nicht versehentlich löschen)
if [[ -n "$REAL_HOME" && -f "$REAL_HOME/.config/snowfox/ai.conf" ]]; then
    echo "Note: User config at $REAL_HOME/.config/snowfox/ai.conf was kept."
fi
