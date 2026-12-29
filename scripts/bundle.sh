#!/bin/bash
# Lay the app out as it is installed, in dist/harbour-iroise (and dist/harbour-iroise.tar.gz):
#   bin/harbour-iroise                  the one executable (browser/apps/launcher)
#   share/harbour-iroise/lib            the interface's libraries, found by the executable's rpath
#   share/harbour-iroise/lib/engine     the engine (libiroiseengine.so), the libraries of its build it needs,
#                                        which find each other by $ORIGIN, and ICU's data file. Kept apart, so
#                                        the interface's Qt never picks up the engine's own libcrypto, freetype
#                                        and the like.
#   share/harbour-iroise/share/Lagom    the engine's resources, and ours in iroise/ (autoconsent.js)
#   share/harbour-iroise/qml            the interface, with the search engines it ships
#   share/harbour-iroise/translations
# Run scripts/build.sh, scripts/build-browser.sh and scripts/build-sqlcipher.sh first.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/upstream/Build/release"
UI="$ROOT/build/browser"
OUT="$ROOT/dist/harbour-iroise"
SHARE="$OUT/share/harbour-iroise"
ENGINE="$SHARE/lib/engine"

rm -rf "$OUT"
mkdir -p "$OUT/bin" "$ENGINE" "$SHARE/share" "$SHARE/qml/shared" "$SHARE/translations"

# The engine, what it loads from our own build, and gcc 14's C++ runtime, newer than the phone's (libcpptrace
# needs CXXABI_1.3.15). Only engine processes load these: the app's executable loads either the engine or the
# interface (browser/apps/launcher), and the interface uses the phone's own runtime with Qt.
cp -L "$BUILD/lib/libiroiseengine.so" "$ENGINE/"
# NB: Compared by real path: the build directory is reached through symlinks (CI's checkout dir has changed name, and
#     the CMake cache keeps the old one), so the paths ldd prints need not start with $BUILD.
BUILD_REAL="$(realpath "$BUILD")"
# NB: The engine loads the bundled FFmpeg (libavcodec and libswresample) at run time, with dlopen, since Ladybird
#     2026.49: ldd does not list them, so they and what they link go in by name.
FFMPEG_LIBS=("$BUILD"/vcpkg_installed/*/lib/libavcodec-ladybird.so.[0-9]* "$BUILD"/vcpkg_installed/*/lib/libswresample-ladybird.so.[0-9]*)
for lib in "${FFMPEG_LIBS[@]}"; do
    # NB: First: a pattern that matched nothing stays as it is written, which the test below would pass over.
    [ -e "$lib" ] || { echo "bundle.sh: the bundled FFmpeg is missing: $lib" >&2; exit 1; }
done
{ ldd "$BUILD/lib/libiroiseengine.so"; for lib in "${FFMPEG_LIBS[@]}"; do ldd "$lib"; done; } | awk '/=>/ {print $3}' | sort -u |
    while read -r lib; do
        case "$(realpath "$lib")" in
            "$BUILD_REAL"/* | */libstdc++.so* | */libgcc_s.so*) cp -L "$lib" "$ENGINE/" ;;
        esac
    done
for lib in "${FFMPEG_LIBS[@]}"; do
    if [[ "$lib" =~ \.so\.[0-9]+$ ]]; then cp -L "$lib" "$ENGINE/"; fi
done
cp -a "$BUILD/share/Lagom" "$SHARE/share/"
# ICU's data is a file of its own since Ladybird 3227c20e, which every engine process maps as its libraries load and
# ends without. It is looked for beside the library that maps it and in ../share/Lagom/icu from there, which is not
# where our resources are (two directories up): it goes beside the library.
if [ -d "$SHARE/share/Lagom/icu" ]; then
    mv "$SHARE"/share/Lagom/icu/icudt*.dat "$ENGINE/"
    rmdir "$SHARE/share/Lagom/icu"
fi
# The cookie-consent answerer the engine runs in pages (scripts/fetch-autoconsent.sh).
"$ROOT/scripts/fetch-autoconsent.sh"
mkdir -p "$SHARE/share/Lagom/iroise"
cp "$ROOT/build/autoconsent/autoconsent.js" "$SHARE/share/Lagom/iroise/"
strip --strip-unneeded "$ENGINE"/*.so* 2>/dev/null || true
for f in "$ENGINE"/*.so*; do patchelf --set-rpath '$ORIGIN' "$f"; done

# The interface.
cp "$UI/launcher/harbour-iroise" "$OUT/bin/"
strip --strip-unneeded "$OUT/bin/harbour-iroise"
# The Jolla Store wants this rpath (DT_RPATH) on the executable of an app with private libraries.
patchelf --force-rpath --set-rpath '$ORIGIN/../share/harbour-iroise/lib' "$OUT/bin/harbour-iroise"
cp -a "$UI"/lib/libiroisebrowser.so.1* "$SHARE/lib/"
strip --strip-unneeded "$SHARE"/lib/libiroisebrowser.so.1.*.*
cp "$ROOT/build/sqlcipher/libsqlcipher.so.0" "$SHARE/lib/"
cp -a "$ROOT"/browser/apps/browser/qml/. "$SHARE/qml/"
cp "$ROOT"/browser/apps/shared/*.qml "$SHARE/qml/shared/"
cp -a "$ROOT/browser/data/searchEngines" "$SHARE/qml/"
cp "$UI"/lib/*.qm "$SHARE/translations/"

tar -C "$ROOT/dist" -czf "$ROOT/dist/harbour-iroise.tar.gz" harbour-iroise
du -sh "$OUT" "$ROOT/dist/harbour-iroise.tar.gz"
