#!/usr/bin/env bash
# install.sh — build OpenSCQ30 for iPod nano 7G (NanoApps) and install it.
#
#   1. runs the host tests (framing, every model against OpenSCQ30's own tests, the conversation)
#   2. gets NanoApps at the release this port is made against (1.1.5: it has the Bluetooth serial
#      API, sdk/hb_bt.h, that the app needs on the iPod as well)
#   3. copies app/openscq30 and proto/ to NanoApps/apps/openscq30
#   4. builds the app; unless --build-only, installs it on the connected iPod
#
# usage: ./install.sh [--build-only] [--yes] [--nanoapps DIR]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
NANOAPPS_REPO="https://github.com/nfzerox/NanoApps.git"
NANOAPPS_COMMIT="e81e15083f7df77bf5779026d08d4b351f7cf5f1"     # NanoApps 1.1.5

WORK="$HERE/.nanoapps"
BUILD_ONLY=0
ASSUME_YES=0
while [ $# -gt 0 ]; do
    case "$1" in
        --build-only) BUILD_ONLY=1 ;;
        --yes|-y) ASSUME_YES=1 ;;
        --nanoapps) shift; WORK="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")" ;;
        -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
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
    fi
    [ -d "$dir/.git" ] || die "$dir exists but is not a git checkout of NanoApps"
    local head; head="$(git -C "$dir" rev-parse HEAD)"
    [ "$head" = "$NANOAPPS_COMMIT" ] && return 0
    if [ "$dir" != "$HERE/.nanoapps" ]; then
        die "$dir is at ${head:0:12}; this port is made for NanoApps ${NANOAPPS_COMMIT:0:12} (1.1.5).
       git -C $dir checkout $NANOAPPS_COMMIT   (or use --nanoapps with a new directory)"
    fi
    # Our own checkout from an earlier version of this port, which patched NanoApps before the
    # Bluetooth serial API was merged: put it back to stock, then move to the release.
    say "Updating $dir to NanoApps 1.1.5"
    rm -rf "$dir/apps/openscq30" "$dir/openscq30_proto"
    git -C "$dir" fetch --quiet origin
    # the patch's new files are in the release now: remove our untracked copies so checkout can proceed
    comm -12 <(git -C "$dir" ls-files --others --exclude-standard | sort) \
             <(git -C "$dir" ls-tree -r --name-only "$NANOAPPS_COMMIT" | sort) |
        while IFS= read -r f; do rm -f "$dir/$f"; done
    git -C "$dir" checkout --quiet -- .
    git -C "$dir" checkout --quiet "$NANOAPPS_COMMIT"
}

confirm() {
    [ "$ASSUME_YES" = 1 ] && return 0
    printf '\n%s\nContinue? [y/N] ' "$1"
    read -r ans
    case "$ans" in y|Y|yes|YES) return 0 ;; *) echo "Cancelled. Nothing was written to the iPod."; exit 1 ;; esac
}

say "Host tests"
make -s -C "$HERE" test

checkout "$WORK"
git -C "$WORK" ls-files --error-unmatch sdk/hb_bt.h >/dev/null 2>&1 || die "$WORK has no sdk/hb_bt.h (NanoApps older than 1.1.5?)"
say "Adding OpenSCQ30 to $WORK"
rm -rf "$WORK/apps/openscq30"
mkdir -p "$WORK/apps/openscq30/proto"
cp "$HERE"/app/openscq30/* "$WORK/apps/openscq30/"
cp "$HERE"/proto/*.[ch] "$WORK/apps/openscq30/proto/"

say "Building the app (NanoApps installs its own build dependencies on first run)"
(cd "$WORK" && ./start build openscq30)
APP="$WORK/apps/openscq30/build/openscq30.hbapp"
[ -f "$APP" ] || die "the app did not build"
note "app $(wc -c < "$APP" | tr -d ' ') bytes  $APP"

if [ "$BUILD_ONLY" = 1 ]; then
    say "Build finished. Nothing was written to the iPod."
    exit 0
fi

confirm "This installs the OpenSCQ30 app on the connected iPod nano 7G (NanoApps 1.1.5 or later must
already be installed on it: the app uses its Bluetooth serial support). Keep the iPod connected until
it says Done."

say "Installing the app"
ok=0
for attempt in 1 2 3; do
    if (cd "$WORK" && ./start install openscq30); then ok=1; break; fi
    note "attempt $attempt failed; waiting..."
    sleep 6
done
[ "$ok" = 1 ] || die "the app did not install (see above)."

say "Done."
note "Unplug the iPod, connect your Soundcore headphones in Settings > Bluetooth, then open OpenSCQ30"
note "and choose your model. It is remembered for those headphones."
