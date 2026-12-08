#!/usr/bin/env bash
set -euo pipefail

if [[ $(uname -s) != Darwin || $# -gt 1 ]]; then
    echo 'Usage (macOS): bash scripts/macos/build-and-test.sh [build-directory]' >&2
    exit 1
fi

repo=$(cd "$(dirname -- "$0")/../.." && pwd -P)
build=${1:-$repo/build/macos-qt}
mkdir -p "$build"
build=$(cd "$build" && pwd -P)

brew_prefix=$(brew --prefix)
mlt_prefix=$(brew --prefix mlt)
ffmpeg_prefix=$(brew --prefix ffmpeg)
qtbase_prefix=$(brew --prefix qtbase)
qml_prefix=$(brew --prefix qtdeclarative)
ffmpeg="$ffmpeg_prefix/bin/ffmpeg"
melt="$mlt_prefix/bin/melt"
export PATH="$brew_prefix/bin:$PATH"
export PKG_CONFIG_LIBDIR="$brew_prefix/lib/pkgconfig:$brew_prefix/share/pkgconfig"
export PKG_CONFIG_PATH="$mlt_prefix/lib/pkgconfig:$ffmpeg_prefix/lib/pkgconfig"
export MLT_REPOSITORY="$mlt_prefix/lib/mlt"
export MLT_DATA="$mlt_prefix/share/mlt"
export MLT_PROFILES_PATH="$MLT_DATA/profiles"
export SDL_AUDIODRIVER=dummy SDL_AUDIO_DRIVER=dummy
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_FORCE_STDERR_LOGGING=1

test -x "$ffmpeg"
test -x "$melt"
test -d "$MLT_REPOSITORY"
test -d "$MLT_PROFILES_PATH"
printf 'macOS %s (%s)\n' "$(sw_vers -productVersion)" "$(uname -m)"
brew list --versions qtbase qtdeclarative mlt ffmpeg sdl2-compat sdl3
for dependency in glib-2.0 gio-2.0 json-glib-1.0 pangocairo mlt-framework-7 \
                  libavformat libavcodec libavutil libavfilter libswresample libswscale sdl2; do
    version=$(pkg-config --modversion "$dependency")
    printf '%s %s\n' "$dependency" "$version"
done

check_services() {
    local type=$1 services service
    shift
    services=$("$melt" -query "$type" 2>&1) || { printf '%s\n' "$services" >&2; return 1; }
    for service in "$@"; do
        if ! awk -v service="$service" '$1 == "-" && $2 == service { found = 1 } END { exit !found }' <<< "$services"; then
            printf 'MLT is missing %s from %s.\n%s\n' "$service" "$type" "$services" >&2
            return 1
        fi
    done
}

check_services consumers avformat sdl2_audio
check_services producers avformat pixbuf color hold timewarp
check_services transitions affine mix
encoders=$("$ffmpeg" -hide_banner -encoders)
for encoder in mpeg4 libx264 libx265 aac pcm_s24le; do
    if ! awk -v encoder="$encoder" '$2 == encoder { found = 1 } END { exit !found }' <<< "$encoders"; then
        printf 'Homebrew FFmpeg is missing the %s encoder.\n' "$encoder" >&2
        exit 1
    fi
done

cmake -S "$repo" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DER_BUILD_QT=ON -DER_BUILD_GTK=OFF -DER_WINDOWS_RELEASE=OFF -DBUILD_TESTING=ON \
    "-DCMAKE_C_COMPILER=$(xcrun --find clang)" "-DCMAKE_CXX_COMPILER=$(xcrun --find clang++)" \
    "-DCMAKE_PREFIX_PATH=$brew_prefix;$qtbase_prefix;$qml_prefix" \
    "-DQT_ADDITIONAL_PACKAGES_PREFIX_PATH=$qml_prefix;$brew_prefix" "-DFFMPEG_PROGRAM=$ffmpeg"
cmake --build "$build"
ctest --test-dir "$build" --tests-regex '^editroom_qt_integration$' --no-tests=error --output-on-failure
ctest --test-dir "$build" --exclude-regex '^editroom_qt_integration$' --no-tests=error --output-on-failure

app="$build/editroom_qt.app/Contents/MacOS/editroom_qt"
if [[ ! -x $app ]]; then
    app="$build/editroom_qt"
else
    plutil -lint "$build/editroom_qt.app/Contents/Info.plist"
fi
test -x "$app"
fixture=$(mktemp -d "$build/cocoa-smoke.XXXXXX")
trap 'rm -rf -- "$fixture"' EXIT
"$ffmpeg" -v error -f lavfi -i 'testsrc2=s=160x90:r=30:d=0.5' \
    -f lavfi -i 'sine=440:d=0.5' -c:v mpeg4 -c:a aac "$fixture/试片.mp4"
"$app" --format-check "$fixture/output" "$fixture/试片.mp4"
QT_QPA_PLATFORM=cocoa "$app" --smoke-test "$fixture/output/formats.room"
