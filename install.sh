#!/usr/bin/env bash

set -e

# Configuration
REPO="arnauda-gh/Alwide"
INSTALL_DIR="$HOME/.local/bin"
CONFIG_DIR="$HOME/.config/alwide"
TMP_DIR=$(mktemp -d)

echo "🚀 Installing Alwide..."

# Check dependencies
if ! command -v curl &> /dev/null; then
    echo "❌ Error: curl is not installed."
    exit 1
fi

if ! command -v tar &> /dev/null; then
    echo "❌ Error: tar is not installed."
    exit 1
fi

if ! command -v unzip &> /dev/null; then
    echo "❌ Error: unzip is not installed."
    exit 1
fi

# Checksum tool for release verification (sha256sum on Linux, shasum on macOS/BSD)
if command -v sha256sum &> /dev/null; then
    SHA256_CMD="sha256sum"
elif command -v shasum &> /dev/null; then
    SHA256_CMD="shasum -a 256"
else
    echo "❌ Error: no sha256 tool found (need 'sha256sum' or 'shasum')."
    exit 1
fi

# Detect architecture
ARCH=$(uname -m)
case "$ARCH" in
    x86_64)
        BINARY_PATTERN="linux-x86_64.tar.gz"
        ;;
    aarch64|arm64)
        BINARY_PATTERN="linux-arm64.tar.gz"
        ;;
    *)
        echo "❌ Error: Unsupported architecture: $ARCH"
        exit 1
        ;;
esac

echo "🔍 Detected architecture: $ARCH"

# Get latest release info
echo "🔍 Fetching latest release information..."
RELEASE_INFO=$(curl -s "https://api.github.com/repos/$REPO/releases/latest")

# Check if we got a valid response
if echo "$RELEASE_INFO" | grep -q "message.*Not Found"; then
    echo "❌ Error: No release found. Please create a release (tag starting with 'v') on GitHub first."
    exit 1
fi

BINARY_URL=$(echo "$RELEASE_INFO" | grep "browser_download_url" | grep "$BINARY_PATTERN" | head -n 1 | cut -d '"' -f 4)
ASSETS_URL=$(echo "$RELEASE_INFO" | grep "browser_download_url" | grep "alwide-assets.zip" | head -n 1 | cut -d '"' -f 4)
CHECKSUMS_URL=$(echo "$RELEASE_INFO" | grep "browser_download_url" | grep "SHA256SUMS" | head -n 1 | cut -d '"' -f 4)

if [ -z "$BINARY_URL" ] || [ -z "$ASSETS_URL" ] || [ -z "$CHECKSUMS_URL" ]; then
    echo "❌ Error: Could not find release assets. A complete release needs the binary, the assets bundle and SHA256SUMS — please check the release on GitHub."
    exit 1
fi

# Verify a downloaded file against its SHA256SUMS entry; refuse on mismatch or
# missing entry — never install unverified assets (CO-15).
verify_asset() {
    local file="$1" name expected actual
    name=$(basename "$file")
    expected=$(awk -v n="$name" '$2 == n { print $1 }' "$TMP_DIR/SHA256SUMS")
    if [ -z "$expected" ]; then
        echo "❌ Error: SHA256SUMS has no entry for $name — refusing to install unverified assets."
        exit 1
    fi
    actual=$($SHA256_CMD "$file" | awk '{ print $1 }')
    if [ "$actual" != "$expected" ]; then
        echo "❌ Error: checksum mismatch for $name."
        echo "   expected: $expected"
        echo "   actual:   $actual"
        exit 1
    fi
    echo "   ✓ $name checksum OK"
}

# Create directories
mkdir -p "$INSTALL_DIR"
mkdir -p "$CONFIG_DIR"

# Download checksums + assets under their release names (so the verification
# entries match the downloaded files)
BINARY_NAME=$(basename "$BINARY_URL")
ASSETS_NAME=$(basename "$ASSETS_URL")

echo "📥 Downloading release artifacts..."
curl -fsSL "$CHECKSUMS_URL" -o "$TMP_DIR/SHA256SUMS"
curl -L "$BINARY_URL" -o "$TMP_DIR/$BINARY_NAME"
curl -L "$ASSETS_URL" -o "$TMP_DIR/$ASSETS_NAME"

# Verify downloads BEFORE installing anything
verify_asset "$TMP_DIR/$BINARY_NAME"
verify_asset "$TMP_DIR/$ASSETS_NAME"

# Install binary
echo "📥 Installing binary..."
tar -xzf "$TMP_DIR/$BINARY_NAME" -C "$TMP_DIR"
mv "$TMP_DIR/al" "$INSTALL_DIR/al"
chmod +x "$INSTALL_DIR/al"

# Install assets
echo "📥 Installing assets..."
unzip -o "$TMP_DIR/$ASSETS_NAME" -d "$TMP_DIR"
cp -r "$TMP_DIR/assets/"* "$CONFIG_DIR/"

# Cleanup
rm -rf "$TMP_DIR"

echo "✅ Alwide installed successfully!"
echo "📍 Binary: $INSTALL_DIR/al"
echo "📍 Config & Assets: $CONFIG_DIR"
echo ""

# Check if INSTALL_DIR is in PATH
case ":$PATH:" in
    *":$INSTALL_DIR:"*)
        echo "You can now run 'al' to start the editor."
        ;;
    *)
        echo "⚠️  $INSTALL_DIR is not in your PATH."
        echo "You can add it by running:"
        if [ -n "$SHELL" ] && [ "${SHELL##*/}" = "zsh" ]; then
            echo "    echo 'export PATH=\"\$PATH:\$HOME/.local/bin\"' >> ~/.zshrc"
            echo "    source ~/.zshrc"
        else
            echo "    echo 'export PATH=\"\$PATH:\$HOME/.local/bin\"' >> ~/.bashrc"
            echo "    source ~/.bashrc"
        fi
        echo ""
        echo "Then, you can run 'al' to start the editor."
        ;;
esac
