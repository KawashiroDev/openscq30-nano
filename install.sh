#!/usr/bin/env bash
# install.sh — build OpenSCQ30 for iPod nano 7G (NanoApps) and install it.
#
#   1. runs the host tests (the P40i protocol and the Soundcore conversation)
#   2. gets NanoApps at the commit this port is made against
#   3. unless that NanoApps already has it, adds the Bluetooth serial API (sdk/hb_bt.h) with
#      integration/nanoapps-hb_bt.patch: the change proposed to NanoApps upstream
#   4. copies app/openscq30 and proto/ to NanoApps/apps/openscq30
#   5. builds the app and the resident; unless --build-only, installs both (the iPod restarts)
#
# usage: ./install.sh [--build-only] [--app-only] [--yes] [--nanoapps DIR] [--restore-stock]
#   --app-only: skip the resident (already installed, e.g. after restarting the iPod by hand)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
NANOAPPS_REPO="https://github.com/nfzerox/NanoApps.git"
NANOAPPS_COMMIT="40e92c82b8c5cce11e6c1db3032e673aac139990"
PATCH="$HERE/integration/nanoapps-hb_bt.patch"

WORK="$HERE/.nanoapps"
BUILD_ONLY=0
ASSUME_YES=0
RESTORE=0
APP_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --build-only) BUILD_ONLY=1 ;;
        --app-only) APP_ONLY=1 ;;
        --yes|-y) ASSUME_YES=1 ;;
        --nanoapps) shift; WORK="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")" ;;
        --restore-stock) RESTORE=1 ;;
        -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

say()  { printf '\n==> %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf '\nerror: %s\n' "$*" >&2; exit 1; }

for tool in git make python3 arm-none-eabi-gcc cc; do
    command -v "$tool" >/dev/null 2>&1 || die "$tool is required (arm-none-eabi-gcc: the 'gcc-arm-none-eabi' package)"
done

checkout() {
    local dir="$1"
    if [ ! -e "$dir" ]; then
        say "Cloning NanoApps into $dir"
        git clone --quiet "$NANOAPPS_REPO" "$dir"
        git -C "$dir" checkout --quiet "$NANOAPPS_COMMIT"
    fi
    [ -d "$dir/.git" ] || die "$dir exists but is not a git checkout of NanoApps"
    local head; head="$(git -C "$dir" rev-parse HEAD)"
    [ "$head" = "$NANOAPPS_COMMIT" ] || die "$dir is at ${head:0:12}; this port is made for NanoApps ${NANOAPPS_COMMIT:0:12}.
       git -C $dir checkout $NANOAPPS_COMMIT   (or use --nanoapps with a new directory)"
}

confirm() {
    [ "$ASSUME_YES" = 1 ] && return 0
    printf '\n%s\nContinue? [y/N] ' "$1"
    read -r ans
    case "$ans" in y|Y|yes|YES) return 0 ;; *) echo "Cancelled. Nothing was written to the iPod."; exit 1 ;; esac
}

if [ "$RESTORE" = 1 ]; then
    STOCK="${WORK}-stock"
    say "Preparing an unpatched NanoApps checkout in $STOCK"
    checkout "$STOCK"
    git -C "$STOCK" apply --reverse --check "$PATCH" >/dev/null 2>&1 && die "$STOCK is patched; use a clean directory"
    confirm "This puts NanoApps' own resident back on the connected iPod and restarts it.
OpenSCQ30 will then say 'Resident needed'; delete Apps/OpenSCQ30.nanoapp from the iPod to remove it."
    (cd "$STOCK" && ./start install --resident-only)
    say "Done."
    exit 0
fi

say "Host tests"
make -s -C "$HERE" test

checkout "$WORK"
say "Adding OpenSCQ30 to $WORK"
# Earlier versions of this port patched the resident with their own module: undo that first.
if [ -d "$WORK/openscq30_proto" ] || grep -q hb_scq_poll "$WORK/system/silver_resident/silver_resident.c" 2>/dev/null; then
    [ "$WORK" = "$HERE/.nanoapps" ] || die "$WORK carries an older OpenSCQ30 patch; use a fresh directory"
    git -C "$WORK" checkout --quiet -- sdk/hb_shared.h system/silver_resident/Makefile system/silver_resident/silver_resident.c
    rm -rf "$WORK/openscq30_proto"
    note "removed the older OpenSCQ30 resident patch"
fi
if git -C "$WORK" ls-files --error-unmatch sdk/hb_bt.h >/dev/null 2>&1; then
    note "NanoApps already has the Bluetooth serial API"
elif git -C "$WORK" apply --reverse --check "$PATCH" >/dev/null 2>&1; then
    note "Bluetooth serial API patch already applied"
elif git -C "$WORK" apply --check "$PATCH" 2>/dev/null; then
    git -C "$WORK" apply "$PATCH"
    note "applied integration/nanoapps-hb_bt.patch (the Bluetooth serial API)"
elif [ "$WORK" = "$HERE/.nanoapps" ]; then
    # our own checkout, patched by an older version of the patch: back to stock, then apply again
    for f in $(sed -n 's#^+++ b/##p' "$PATCH"); do
        if git -C "$WORK" ls-files --error-unmatch "$f" >/dev/null 2>&1; then git -C "$WORK" checkout --quiet -- "$f"
        else rm -f "$WORK/$f"; fi
    done
    git -C "$WORK" apply --check "$PATCH" 2>/dev/null || die "integration/nanoapps-hb_bt.patch does not apply to $WORK; delete it and run again"
    git -C "$WORK" apply "$PATCH"
    note "updated the Bluetooth serial API patch"
else
    die "integration/nanoapps-hb_bt.patch does not apply to $WORK (files edited by hand, or another
       resident patch such as n7airpods'). Use a clean checkout: --nanoapps <new directory>"
fi
rm -rf "$WORK/apps/openscq30"
mkdir -p "$WORK/apps/openscq30/proto"
cp "$HERE"/app/openscq30/* "$WORK/apps/openscq30/"
cp "$HERE"/proto/*.[ch] "$WORK/apps/openscq30/proto/"

say "Building the app (NanoApps installs its own build dependencies on first run)"
(cd "$WORK" && ./start build openscq30)
say "Building the resident"
make -s -C "$WORK/system/silver_resident"

APP="$WORK/apps/openscq30/build/openscq30.hbapp"
RES="$WORK/system/silver_resident/build/silver_resident.hbapp"
[ -f "$APP" ] || die "the app did not build"
[ -f "$RES" ] || die "the resident did not build"
note "app      $(wc -c < "$APP" | tr -d ' ') bytes  $APP"
note "resident $(wc -c < "$RES" | tr -d ' ') bytes  $RES"

if [ "$BUILD_ONLY" = 1 ]; then
    say "Build finished. Nothing was written to the iPod."
    exit 0
fi

confirm "This writes to the connected iPod nano 7G (firmware 1.1.2 with NanoApps): it replaces NanoApps'
resident with the patched one, installs the OpenSCQ30 app, and restarts the iPod. NanoApps keeps a
backup of what it replaces in $WORK/build/install-backups. Keep the iPod connected until it says Done."

if [ "$APP_ONLY" = 0 ]; then
    say "Installing the patched resident (the iPod restarts)"
    if ! (cd "$WORK" && ./start install --resident-only); then
        RES_ON_DISK=""
        note "checking whether the resident reached the iPod (waiting for it to be mounted again)..."
        for _ in $(seq 1 15); do       # the desktop remounts the iPod a few seconds after NanoApps gives up
            for m in /mnt/nanoapps-ipod /media/"$USER"/* /run/media/"$USER"/* /Volumes/*; do
                [ -f "$m/Library/resident.hbapp" ] && cmp -s "$m/Library/resident.hbapp" "$WORK/build/firmware/Library/resident.hbapp" && RES_ON_DISK="$m"
            done
            [ -n "$RES_ON_DISK" ] && break
            sleep 2
        done
        if [ -n "$RES_ON_DISK" ]; then
            die "the patched resident is on the iPod ($RES_ON_DISK/Library/resident.hbapp) but NanoApps could not
       restart it automatically. Eject and unplug the iPod, restart it by hand (hold Sleep/Wake + Home
       until the Apple logo), plug it back in, then run:  ./install.sh --app-only"
        fi
        die "installing the resident failed (see above). Nothing else was changed."
    fi
    sleep 8
fi

say "Installing the app"
ok=0
for attempt in 1 2 3 4 5 6; do
    if (cd "$WORK" && ./start install openscq30); then ok=1; break; fi
    note "attempt $attempt failed (the iPod may still be restarting); waiting..."
    sleep 6
done
[ "$ok" = 1 ] || die "the app did not install. The resident is already updated; run ./install.sh again."

say "Done."
note "Unplug the iPod, connect your P40i in Settings > Bluetooth, then open OpenSCQ30."
