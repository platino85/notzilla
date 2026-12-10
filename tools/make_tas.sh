#!/bin/sh
# make_tas.sh - regenerate src/trust_anchors.c from a PEM CA bundle
# usage: tools/make_tas.sh [/etc/ssl/certs/ca-certificates.crt]
# Builds BearSSL's brssl natively from vendor/bearssl (host compiler).
set -e
BUNDLE=${1:-/etc/ssl/certs/ca-certificates.crt}
TMP=$(mktemp -d)
cp -r vendor/bearssl/src vendor/bearssl/inc vendor/bearssl/tools "$TMP/"
( cd "$TMP" && cc -O2 -Iinc -Isrc -o brssl tools/*.c $(find src -name '*.c') )
{
  sed -n '1,/^#include "trust_anchors.h"/p' src/trust_anchors.c
  "$TMP/brssl" ta "$BUNDLE"
  printf '\nconst br_x509_trust_anchor *sb_trust_anchors(size_t *num)\n{\n    *num = TAs_NUM;\n    return TAs;\n}\n'
} > "$TMP/ta.c"
mv "$TMP/ta.c" src/trust_anchors.c
rm -rf "$TMP"
echo "src/trust_anchors.c regenerated"
