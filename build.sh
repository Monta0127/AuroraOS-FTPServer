#!/bin/sh
# Builds FTPServer.bin, the app for AuroraOS, and publishes it for the console's
# self-update.
#
#   ./build.sh                 uses ../AuroraOS (a clone of TeamAuroraOS/AuroraOS)
#   AURORA_ROOT=/path ./build.sh
#   UPDATE_URL=http://192.168.1.20:8000 ./build.sh     (default: this Mac's LAN address, port 8000)
#
#   ./build.sh --release 1.0.0 the build to publish: release/FTPServer.bin, with no update key and
#                              no update server in it (aShop and GitHub releases do the updating)
#
# Needs devkitARM (arm-none-eabi-gcc on PATH) and Python 3.8+.
#
# After building, the app is copied to dist/ with a signed manifest. Run
# tools/serve.sh once and leave it running: the console (on the same Wi-Fi)
# then picks up every new build by itself when FTP Server starts.
# The very first copy still goes onto the SD card by hand:
#   SD:/Aurora/Apps/C/FTPServer.bin
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
AURORA="${AURORA_ROOT:-$HERE/../AuroraOS}"

RELEASE=""
if [ "$1" = "--release" ]; then
  RELEASE=1
  VERSION="$2"
  if [ -z "$VERSION" ]; then echo "usage: ./build.sh --release VERSION   (for example 1.0.0)"; exit 1; fi
  shift 2
fi

if [ ! -f "$AURORA/sdk/aurcc.py" ]; then
  echo "AuroraOS SDK not found at $AURORA"
  echo "git clone https://github.com/TeamAuroraOS/AuroraOS \"$HERE/../AuroraOS\"  (or set AURORA_ROOT)"
  exit 1
fi
if ! command -v arm-none-eabi-gcc >/dev/null 2>&1; then
  # devkitPro's default install; the installer does not put it on PATH
  if [ -x /opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc ]; then
    export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
    export PATH="$DEVKITARM/bin:$PATH"
  else
    echo "arm-none-eabi-gcc not found on PATH. Install devkitARM: https://devkitpro.org/wiki/Getting_Started"
    echo "(then: export DEVKITPRO=/opt/devkitpro; export PATH=\$DEVKITPRO/devkitARM/bin:\$PATH)"
    exit 1
  fi
fi

cd "$HERE"

if [ -n "$RELEASE" ]; then
  # What is published has nothing of this machine in it: no signing key, no update server.
  BUILD_ID="$VERSION"
  UPDATE_URL=""
  UPDATE_KEY_TEXT=""
else
  # The signing key: made once, baked into every build, used by publish.py. Keep it:
  # a build signed with another key is refused by the apps already on the console.
  KEY_FILE="$HERE/tools/update.key"
  if [ ! -f "$KEY_FILE" ]; then
    python3 -c 'import secrets; print(secrets.token_hex(32))' > "$KEY_FILE"
    chmod 600 "$KEY_FILE"
    echo "Made the update signing key: $KEY_FILE (keep it; builds signed with another key are refused)"
  fi
  UPDATE_KEY_TEXT="$(cat "$KEY_FILE")"
  BUILD_ID="$(date +%Y%m%d%H%M%S)"
  if [ -z "$UPDATE_URL" ]; then
    HOST_IP="$(python3 -c "import socket;s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);s.connect(('192.0.2.1',9));print(s.getsockname()[0])" 2>/dev/null || true)"
    UPDATE_URL="http://${HOST_IP:-127.0.0.1}:8000"
  fi
fi

cat > src/build_info.h <<INFO
/* Written by build.sh for every build; do not edit (and never commit: it holds the update key). */
#define BUILD_ID "$BUILD_ID"
#define DEFAULT_UPDATE_URL "$UPDATE_URL"
#define UPDATE_KEY "$UPDATE_KEY_TEXT"
INFO

python3 "$AURORA/sdk/aurcc.py" build src -I "$AURORA/include" -o FTPServer.bin "$@"
if [ -n "$RELEASE" ]; then
  mkdir -p release
  mv FTPServer.bin release/FTPServer.bin
  echo
  echo "Release build $VERSION: $HERE/release/FTPServer.bin"
  echo "Upload that file to aShop and attach it to the GitHub release (see PUBLISHING.md)."
else
  python3 tools/publish.py FTPServer.bin FTPServer "$BUILD_ID"
  echo
  echo "Built $HERE/FTPServer.bin  (build $BUILD_ID)"
  echo "Update server address baked in: $UPDATE_URL   (start it with tools/serve.sh)"
  echo "First time: copy FTPServer.bin to SD:/Aurora/Apps/C/FTPServer.bin. After that the console updates itself."
fi
