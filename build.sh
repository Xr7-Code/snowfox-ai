#!/usr/bin/env bash
# ============================================================
#  snowfox-ai — build.sh
#  Builds the binary and, when run as root, installs the few
#  development packages that are needed on common distributions.
# ============================================================
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SRC_DIR"

have_ncurses() {
    pkg-config --exists ncursesw 2>/dev/null
}

have_curl() {
    pkg-config --exists libcurl 2>/dev/null
}

need_deps() {
    ! have_ncurses || ! have_curl
}

install_deps() {
    if command -v apt-get >/dev/null 2>&1; then
        apt-get update -qq
        # Visible install — no hidden failures.
        if ! apt-get install -y build-essential pkg-config libcurl4-openssl-dev libncurses-dev; then
            echo "Falling back to legacy package names..." >&2
            apt-get install -y build-essential pkg-config libcurl4-openssl-dev libncursesw5-dev
        fi
    elif command -v dnf >/dev/null 2>&1; then
        dnf install -y gcc make pkgconf-pkg-config ncurses-devel libcurl-devel
    elif command -v yum >/dev/null 2>&1; then
        yum install -y gcc make pkgconfig ncurses-devel libcurl-devel
    elif command -v pacman >/dev/null 2>&1; then
        pacman -Sy --needed --noconfirm gcc make pkgconf ncurses curl
    elif command -v zypper >/dev/null 2>&1; then
        zypper --non-interactive install gcc make pkg-config ncurses-devel \
            libcurl-devel
    else
        echo "Unknown package manager — install ncursesw + libcurl development files manually." >&2
        return 1
    fi
}

# ── 1. Dependencies ─────────────────────────────────────────
if need_deps; then
    if [[ $EUID -eq 0 ]]; then
        if [[ -t 0 && "${SNOWFOX_ASSUME_YES:-0}" != "1" ]]; then
            # build.sh must stay standalone (no utils.sh), so prompt directly.
            reply=""
            read -rp "Install build dependencies (build-essential, libcurl, ncurses)? [y/N] " reply
            case "$reply" in
                [Yy]*) ;;
                *) echo "Aborted by user. Install the dev packages manually, then re-run." >&2; exit 1 ;;
            esac
        fi
        echo "Installing build dependencies…"
        install_deps
    else
        echo "Missing ncursesw and/or libcurl development files."
        echo "Re-run as root to install them automatically, or install:"
        echo "  Debian/Ubuntu : build-essential pkg-config libncurses-dev libcurl4-openssl-dev"
        echo "  Fedora        : gcc make pkgconf-pkg-config ncurses-devel libcurl-devel"
        echo "  Arch          : gcc make pkgconf ncurses curl"
        exit 1
    fi
fi

if ! command -v gcc >/dev/null 2>&1; then
    echo "ERROR: gcc is required." >&2
    exit 1
fi

# ── 2. Build ────────────────────────────────────────────────
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
make clean 2>/dev/null || true
make -j"$JOBS"

if [[ ! -x "$SRC_DIR/snowfox-ai" ]]; then
    echo "ERROR: build did not produce $SRC_DIR/snowfox-ai" >&2
    exit 1
fi

echo
echo "Build complete: $SRC_DIR/snowfox-ai"
echo "Run it with:    $SRC_DIR/snowfox-ai"
