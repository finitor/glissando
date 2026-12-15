#!/usr/bin/env bash
# Packs a built plugin into the zip a Solo user unpacks into their plugin
# folder: glissando/ with the library, its licences and a short README.
#
#   solo-plugin/make-bundle.sh BUILD_DIR PLATFORM [OUT_DIR]
#
# PLATFORM names the zip, e.g. linux-x86_64, macos-arm64, macos-x86_64,
# windows-x86_64. OUT_DIR defaults to BUILD_DIR/dist. Writes
# glissando-solo-plugin-<version>-<PLATFORM>.zip and its .sha256 there.
set -euo pipefail

BUILD=${1:?usage: make-bundle.sh BUILD_DIR PLATFORM [OUT_DIR]}
PLATFORM=${2:?usage: make-bundle.sh BUILD_DIR PLATFORM [OUT_DIR]}
OUT=${3:-$BUILD/dist}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)

VERSION=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$BUILD/CMakeCache.txt")
[ -n "$VERSION" ] || { echo "no project version in $BUILD/CMakeCache.txt" >&2; exit 1; }
LIB=
for f in "$BUILD"/libglissando_protocol.{so,dylib,dll}; do [ -f "$f" ] && { LIB=$f; break; }; done
[ -n "$LIB" ] || { echo "no libglissando_protocol in $BUILD" >&2; exit 1; }

NAME=glissando-solo-plugin-$VERSION-$PLATFORM
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
DIR=$STAGE/glissando
mkdir -p "$DIR" "$OUT"
cp "$LIB" "$DIR/"
BIN=$DIR/$(basename "$LIB")

# Debug symbols out: a fraction of the size.
case "$BIN" in
    *.dll) "${MINGW_STRIP:-x86_64-w64-mingw32-strip}" --strip-unneeded "$BIN" ;;
    *)     if [ "$(uname)" = Darwin ]; then strip -x "$BIN"; else strip --strip-unneeded "$BIN"; fi ;;
esac
# macOS runs only signed code on Apple Silicon: an ad hoc signature, as Solo's own bundles have.
if [ "$(uname)" = Darwin ] && [[ "$PLATFORM" == macos-* ]]; then
    codesign --force --sign - "$BIN"
fi

cp "$ROOT/app/COPYING" "$DIR/LICENSE-LGPL-2.1.txt"
cp "$ROOT/LICENSE" "$DIR/LICENSE-MIT.txt"
{
    echo "Glissando plugin for Solo $VERSION: notices"
    echo
    echo "The plugin as a whole is licensed under the GNU LGPL 2.1 (LICENSE-LGPL-2.1.txt)."
    echo "Its source: https://github.com/finitor/glissando/tree/solo-plugin-v$VERSION"
    echo
    echo "The Glissando modem (modem/) is under the MIT licence (LICENSE-MIT.txt)."
    echo
    echo "Parts of the chat layer (FrameCodec, HeardStationList, MessageStore and"
    echo "TextMessagingProtocol in app/src/text_messaging/) come from FreeDV's text"
    echo "messaging, under this notice:"
    echo
    sed -n '/^\/\/ Authors:/,/^\/\/====/p' "$ROOT/app/src/text_messaging/FrameCodec.h" |
        sed -e '$d' -e 's|^// \{0,1\}||'
    echo
    echo "SQLite (https://www.sqlite.org/), built in, is in the public domain."
} > "$DIR/NOTICE.txt"

cat > "$DIR/README.txt" <<EOF
Glissando plugin for Solo $VERSION ($PLATFORM)

Glissando's weak-signal keyboard chat, sung as melodic chirps, as a protocol
plugin for the Solo HF modem runtime. It chats with the Glissando app.
It needs Solo with plugin ABI v1; it is not a standalone program.

Install: put this glissando folder in Solo's plugin folder, then restart Solo.
  macOS:   ~/Library/Application Support/solo/plugins/
  Linux:   ~/.local/share/solo/plugins/   (or \$XDG_DATA_HOME/solo/plugins/)
  Windows: %LOCALAPPDATA%\\solo\\plugins\\
Solo then lists Glissando under Settings > Plugins and in the Chat tab.

More: https://github.com/finitor/glissando
Licences: NOTICE.txt, LICENSE-LGPL-2.1.txt, LICENSE-MIT.txt
EOF

ZIP=$(cd "$OUT" && pwd)/$NAME.zip
rm -f "$ZIP"
(cd "$STAGE" && zip -qr -X "$ZIP" glissando)
(cd "$OUT" && { command -v sha256sum >/dev/null && sha256sum "$NAME.zip" || shasum -a 256 "$NAME.zip"; } > "$NAME.zip.sha256")
echo "$OUT/$NAME.zip"
