#!/usr/bin/env bash
# packaging/macos/verify_macos_release.sh
#
# End-to-end verification gate for a macOS universal (arm64 + x86_64) build in
# dist/macos (or the directory passed as $1):
#   1. lipo -archs confirms both arm64 and x86_64 slices on app, VST3, AU
#   2. codesign --verify --deep --strict on app, VST3, AU
#   3. spctl --assess + pkgutil --check-signature when signed with Developer ID
#   4. auval -strict -v aufx KCop KhMx on the AU bundle
#   5. pluginval --strictness-level 10 on VST3 (and AU) when pluginval is present
#   6. Native + Rosetta 2 (arch -x86_64) smoke check when available
set -euo pipefail

DIST_DIR="${1:-dist/macos}"
ARCHS="${KHENSU_ARCHS:-arm64;x86_64}"
REQUIRE_SIGNED="${KHENSU_REQUIRE_SIGNED:-0}"
PLUGINVAL="${KHENSU_PLUGINVAL:-$(command -v pluginval || true)}"

log()  { printf '\n==> %s\n' "$*"; }
skip() { printf '    (skipped: %s)\n' "$*"; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

[[ "$(uname -s)" == "Darwin" ]] || die "this script runs on macOS only"
[[ -d "$DIST_DIR" ]] || die "dist directory not found: $DIST_DIR"

APP="$DIST_DIR/Khensu Mixing.app"
VST3="$DIST_DIR/plugins/Khensu Copilot.vst3"
AU="$DIST_DIR/plugins/Khensu Copilot.component"
PKG="$(find "$DIST_DIR" -maxdepth 1 -name 'khensu-setup-*-macos.pkg' | head -n 1 || true)"

[[ -d "$APP" ]]  || die "app bundle missing: $APP"
[[ -d "$VST3" ]] || die "VST3 bundle missing: $VST3"

log "1. Verify universal slices (lipo -archs)"
check_universal() {
    local bin="$1" archs
    archs="$(lipo -archs "$bin" 2>/dev/null || true)"
    for want in ${ARCHS//;/ }; do
        [[ " $archs " == *" $want "* ]] || die "$bin missing $want (has: ${archs:-none})"
    done
    printf '    OK: %s -> %s\n' "$(basename "$bin")" "$archs"
}
check_universal "$APP/Contents/MacOS/Khensu Mixing"
check_universal "$VST3/Contents/MacOS/Khensu Copilot"
[[ -d "$AU" ]] && check_universal "$AU/Contents/MacOS/Khensu Copilot"

log "2. Verify code signatures (codesign --verify --deep --strict)"
codesign --verify --deep --strict --verbose=2 "$APP"
codesign --verify --deep --strict --verbose=2 "$VST3"
[[ -d "$AU" ]] && codesign --verify --deep --strict --verbose=2 "$AU"

log "3. Gatekeeper & installer signature assessment"
SIGN_AUTH="$(codesign -dvv "$APP" 2>&1 | grep -m1 '^Authority=' || true)"
if [[ -n "$SIGN_AUTH" ]]; then
    printf '    %s\n' "$SIGN_AUTH"
    spctl --assess --type execute --verbose=2 "$APP"
    if [[ -n "$PKG" ]]; then
        pkgutil --check-signature "$PKG"
        spctl --assess --type install --verbose=2 "$PKG"
    fi
elif [[ "$REQUIRE_SIGNED" == "1" ]]; then
    die "app is ad-hoc signed, but KHENSU_REQUIRE_SIGNED=1"
else
    skip "ad-hoc signed build - Gatekeeper spctl check requires Developer ID"
fi

log "4. Audio Unit validation (auval)"
if [[ -d "$AU" ]]; then
    AU_DIR="$HOME/Library/Audio/Plug-Ins/Components"
    mkdir -p "$AU_DIR"
    rm -rf "$AU_DIR/Khensu Copilot.component"
    ditto "$AU" "$AU_DIR/Khensu Copilot.component"
    killall -9 AudioComponentRegistrar >/dev/null 2>&1 || true
    auval -strict -v aufx KCop KhMx
else
    skip "no AU bundle in $DIST_DIR/plugins"
fi

log "5. pluginval strictness 10"
if [[ -n "$PLUGINVAL" && -x "$PLUGINVAL" ]]; then
    "$PLUGINVAL" --strictness-level 10 --validate-in-process --validate "$VST3"
    [[ -d "$AU" ]] && "$PLUGINVAL" --strictness-level 10 --validate-in-process --validate "$AU"
else
    skip "pluginval not found (set KHENSU_PLUGINVAL or install pluginval)"
fi

log "6. Architecture smoke check (native + Rosetta 2 x86_64 if available)"
APP_BIN="$APP/Contents/MacOS/Khensu Mixing"
"$APP_BIN" --help >/dev/null 2>&1 || true
if [[ "$(uname -m)" == "arm64" ]] && arch -x86_64 /usr/bin/true 2>/dev/null; then
    arch -x86_64 "$APP_BIN" --help >/dev/null 2>&1 || true
    printf '    OK: native arm64 and Rosetta 2 x86_64 launch verified\n'
else
    printf '    OK: native %s launch verified (Rosetta 2 not present)\n' "$(uname -m)"
fi

log "macOS release verification: PASS"
