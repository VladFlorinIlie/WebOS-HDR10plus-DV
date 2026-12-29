#!/usr/bin/env bash
# package.sh -- Packages both the CLI/SSH tarball and the Homebrew Channel .ipk
# from the cross-compiled out/libgsthdr10plusdv.so.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
DIST="$HERE/dist"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

SO="$HERE/out/libgsthdr10plusdv.so"
if [ ! -s "$SO" ]; then
  echo "ERROR: $SO missing — run ./build.sh first" >&2
  exit 1
fi

VERSION="${VERSION:-$(node -e 'console.log(require(process.argv[1]).version)' "$HERE/app/appinfo.json")}"
TAG="${TAG:-v${VERSION}}"
mkdir -p "$DIST"
rm -f "$DIST/"*.tar.gz "$DIST/"*.ipk "$DIST/SHA256SUMS.txt" \
      "$DIST/apps.json" "$DIST/repo.json" "$DIST/"*.manifest.json

# 1. CLI / SSH tarball
CLI_DIR="$STAGE/hdr10plus-dv"
mkdir -p "$CLI_DIR"
cp "$SO" "$CLI_DIR/libgsthdr10plusdv.so"
cp "$HERE/cli/init_hdr10plusdv.sh" "$HERE/cli/install.sh" "$HERE/cli/uninstall.sh" "$HERE/cli/report-tv.sh" "$CLI_DIR/"
chmod +x "$CLI_DIR/"*.sh
tar -C "$STAGE" -czf "$DIST/hdr10plus-dv-cli-${VERSION}.tar.gz" hdr10plus-dv
echo "Created: $DIST/hdr10plus-dv-cli-${VERSION}.tar.gz"

# 2. Homebrew Channel .ipk
APP_STAGE="$STAGE/app"
SVC_STAGE="$STAGE/service"
mkdir -p "$APP_STAGE/payload" "$SVC_STAGE"
cp "$HERE/app/appinfo.json" "$HERE/app/index.html" "$HERE/app/style.css" "$HERE/app/app.js" "$HERE/app/icon.png" "$APP_STAGE/"
cp "$SO" "$APP_STAGE/payload/libgsthdr10plusdv.so"
cp "$HERE/cli/init_hdr10plusdv.sh" "$APP_STAGE/payload/init_hdr10plusdv.sh"
chmod +x "$APP_STAGE/payload/init_hdr10plusdv.sh"
cp "$HERE/app/service/"* "$SVC_STAGE/"

ARES_PKG=""
if command -v ares-package >/dev/null 2>&1; then
  ARES_PKG="ares-package"
elif [ -x /home/antigravity/dts_restore_plus/packaging/webos-cli/node_modules/.bin/ares-package ]; then
  ARES_PKG="/home/antigravity/dts_restore_plus/packaging/webos-cli/node_modules/.bin/ares-package"
fi

if [ -n "$ARES_PKG" ]; then
  "$ARES_PKG" --no-minify -o "$DIST" "$APP_STAGE" "$SVC_STAGE"
else
  npx --yes -p @webos-tools/cli ares-package --no-minify -o "$DIST" "$APP_STAGE" "$SVC_STAGE"
fi

IPK="$DIST/io.github.hdr10plusdv_${VERSION}_all.ipk"
cp -f "$IPK" "$DIST/hdr10plus-dv.ipk"

# 3. Glasshouse / Homebrew Channel catalog (apps.json, repo.json, manifest.json)
REPO_SLUG="${REPO_SLUG:-${GITHUB_REPOSITORY:-}}"
if [ -z "$REPO_SLUG" ] && command -v git >/dev/null 2>&1; then
  ORIGIN_URL="$(git -C "$HERE" remote get-url origin 2>/dev/null || true)"
  REPO_SLUG="$(echo "$ORIGIN_URL" | sed -nE 's#^(https?://github\.com/|git@github\.com:)([^/]+/[^/.]+)(\.git)?$#\2#p')"
fi

if [ -n "$REPO_SLUG" ]; then
  GEN_ARGS=(--repo "$REPO_SLUG" --ipk "$IPK" --tag "$TAG" --out-dir "$DIST")
  if [ -n "${PAGES_DIR:-}" ]; then
    GEN_ARGS+=(--pages-dir "$PAGES_DIR")
  fi
  node "$HERE/packaging/homebrew/generate-catalog.js" "${GEN_ARGS[@]}"
else
  echo "Note: REPO_SLUG / GITHUB_REPOSITORY not set and no GitHub origin remote; skipping apps.json generation."
fi

ls -lh "$DIST/"
(cd "$DIST" && sha256sum "io.github.hdr10plusdv_${VERSION}_all.ipk" "hdr10plus-dv.ipk" "hdr10plus-dv-cli-${VERSION}.tar.gz" > SHA256SUMS.txt)
cat "$DIST/SHA256SUMS.txt"
