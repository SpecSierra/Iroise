#!/bin/bash
# Build the SQLCipher the password vault opens (browser/apps/browser/settings/credentialstore.cpp), into
# build/sqlcipher/libsqlcipher.so.0. The phone's own needs ICU, which a Jolla Store app may not link; this one
# needs only libcrypto.so.3. scripts/bundle.sh ships it in share/harbour-iroise/lib.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION=4.6.1
SRC="$ROOT/build/sqlcipher-$VERSION"
OUT="$ROOT/build/sqlcipher"
SHA256=d8f9afcbc2f4b55e316ca4ada4425daf3d0b4aab25f45e11a802ae422b9f53a3
TARBALL="$ROOT/build/sqlcipher-$VERSION.tar.gz"

# The source is pinned by its SHA-256, and unpacked afresh from the checked tarball: it guards the password vault.
mkdir -p "$ROOT/build"
if [ ! -s "$TARBALL" ]; then
    curl -fsSL "https://github.com/sqlcipher/sqlcipher/archive/refs/tags/v$VERSION.tar.gz" -o "$TARBALL.part"
    mv "$TARBALL.part" "$TARBALL"
fi
# NB: A bad download is not kept, or every later build would fail on it.
echo "$SHA256  $TARBALL" | sha256sum -c --quiet || { rm -f "$TARBALL"; exit 1; }
rm -rf "$SRC"
tar -C "$ROOT/build" -xzf "$TARBALL"
cd "$SRC"
[ -f Makefile ] || ./configure --enable-tempstore=yes --disable-tcl --disable-static --disable-static-shell \
    CFLAGS="-O2 -fPIC -DSQLITE_HAS_CODEC -DSQLITE_TEMP_STORE=2 -DSQLCIPHER_CRYPTO_OPENSSL" LDFLAGS="-lcrypto"
make -j"$(nproc)" libsqlcipher.la
mkdir -p "$OUT"
cp -L .libs/libsqlcipher.so.0 "$OUT/"
strip --strip-unneeded "$OUT/libsqlcipher.so.0"
readelf -d "$OUT/libsqlcipher.so.0" | grep NEEDED
