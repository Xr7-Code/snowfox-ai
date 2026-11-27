#!/usr/bin/env bash
# ============================================================
#  snowfox-ai — build.sh
#  Installs dependencies (if root) and builds the binary.
# ============================================================
set -e

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SRC_DIR"

# ── 1. Dependencies (only when running as root) ─────────────
if [[ $EUID -eq 0 ]]; then
    MISSING=""
    for pkg in build-essential libncursesw5-dev libcurl4-openssl-dev; do
        dpkg -s "$pkg" &>/dev/null || MISSING="$MISSING $pkg"
    done
    if [[ -n "$MISSING" ]]; then
        echo "Installing:$MISSING"
        apt-get update -qq
        apt-get install -y $MISSING
    fi
else
    echo "Not running as root — skipping dependency installation."
    echo "If the build fails, install: build-essential libncursesw5-dev libcurl4-openssl-dev"
fi

# ── 2. Build ────────────────────────────────────────────────
make clean 2>/dev/null || true
make

if [[ ! -x "$SRC_DIR/snowfox-ai" ]]; then
    echo "ERROR: build did not produce $SRC_DIR/snowfox-ai" >&2
    exit 1
fi

echo "Build complete: $SRC_DIR/snowfox-ai"
