#!/usr/bin/env bash
# ============================================================
#  snowfox-ai — install.sh (for SnowFox stash & standalone)
# ============================================================
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN_DIR="${SNOWFOX_BIN_DIR:-/usr/local/bin}"
REAL_USER="${SNOWFOX_REAL_USER:-${SUDO_USER:-$(id -un)}}"
REAL_HOME="${SNOWFOX_REAL_HOME:-$(getent passwd "$REAL_USER" 2>/dev/null | cut -d: -f6)}"

# 1. Projekt über bestehende build.sh bauen
chmod +x "$SRC_DIR/build.sh"
"$SRC_DIR/build.sh"

# 2. Binary nach /usr/local/bin installieren -> schaltet `snowfox ai` frei
mkdir -p "$BIN_DIR"
install -m 0755 "$SRC_DIR/snowfox-ai" "$BIN_DIR/snowfox-ai"
echo "Installed binary: $BIN_DIR/snowfox-ai"

# 3. Standard-Konfiguration beim User anlegen (überschreibt keine bestehende!)
#    Conf-Dateien können API-Keys enthalten: strikte Rechte (600) erzwingen.
if [[ -n "$REAL_HOME" && -d "$REAL_HOME" ]]; then
    CONF_DIR="$REAL_HOME/.config/snowfox"
    CONF_FILE="$CONF_DIR/ai.conf"

    mkdir -p "$CONF_DIR"
    if [[ ! -f "$CONF_FILE" ]]; then
        (
            umask 077
            cat > "$CONF_FILE" <<'EOF'
# SnowFox AI configuration
# backend: ollama | gemini
backend = gemini
model = gemini-2.0-flash
# api_key via GEMINI_API_KEY env var (recommended)
# api_key =
EOF
        )
        echo "Created default config: $CONF_FILE (permissions 600)"
    fi
    # Auch bestehende Configs härten (z. B. von älteren Installationen)
    chmod 600 "$CONF_FILE" 2>/dev/null || true
    chown -R "$REAL_USER":"$REAL_USER" "$CONF_DIR" 2>/dev/null || true
fi
