#!/usr/bin/env bash
set -e

# Install dependencies if missing (requires root)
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
fi

# Build
make clean 2>/dev/null || true
make

echo "Build complete: $(pwd)/snowfox-ai"
