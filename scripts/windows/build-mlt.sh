#!/usr/bin/env bash
set -euo pipefail

if [[ ${MSYSTEM:-} != UCRT64 || $# -ne 1 ]]; then
    echo 'Usage (MSYS2 UCRT64): build-mlt.sh <media-build>' >&2
    exit 1
fi

readonly version=7.42.0
readonly checksum=af769f988d13fba24404d280d4c435289772a25586468cf8cdc6f47a01e25ff7
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
work=$(realpath -m "$1")
prefix="$work/prefix"
source="$work/sources/mlt-$version"
archive="$work/downloads/mlt-$version.tar.gz"
fixes=("$repo/patches/mlt-$version-sdl2-audio-frame-ownership.patch"
       "$repo/patches/mlt-$version-native-preview-scaling.patch")
mkdir -p "$work/downloads" "$work/sources" "$work/config" "$prefix"

if ! printf '%s *%s\n' "$checksum" "$archive" | sha256sum --check --status; then
    curl --fail --silent --show-error --location --retry 3 --retry-all-errors \
        --connect-timeout 20 --max-time 180 \
        --output "$archive.part" "https://codeload.github.com/mltframework/mlt/tar.gz/refs/tags/v$version"
    printf '%s *%s\n' "$checksum" "$archive.part" | sha256sum --check
    mv -- "$archive.part" "$archive"
fi
if [[ ! -d $source ]]; then
    temporary=$(mktemp -d "$work/unpack-mlt.XXXXXX")
    tar -xf "$archive" -C "$temporary"
    printf '%s\n' "$checksum" > "$temporary/mlt-$version/.editroom-source-sha256"
    mv -T -- "$temporary/mlt-$version" "$source"
    rmdir -- "$temporary"
fi
grep -Fxq "$checksum" "$source/.editroom-source-sha256"
for fix in "${fixes[@]}"; do
    if patch --directory="$source" --strip=1 --batch --forward --dry-run < "$fix" >/dev/null 2>&1; then
        patch --directory="$source" --strip=1 --batch --forward < "$fix"
    else
        # A repeated build is allowed only if the exact patch is already present.
        patch --directory="$source" --strip=1 --batch --reverse --dry-run < "$fix" >/dev/null
    fi
    cp -- "$fix" "$work/config/"
done
(cd "$repo" && sha256sum "${fixes[@]/$repo\//}") > "$work/config/mlt-patches-sha256.txt"

native_prefix=$(cygpath -am "$prefix")
export PKG_CONFIG_PATH="$native_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export PATH="$prefix/bin:$PATH"
export SOURCE_DATE_EPOCH=1791043200
# Only the six modules that Editroom deploys. In particular, no GPL FFTW
# filters, Qt module, Rubberband, or other optional GPL plug-ins are built.
cmake -S "$source" -B "$work/mlt-build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$native_prefix" \
    -DCMAKE_PREFIX_PATH="$native_prefix;$(cygpath -am "$MSYSTEM_PREFIX")" \
    -DCMAKE_INSTALL_LIBDIR=lib -DWINDOWS_DEPLOY=OFF -DRELOCATABLE=ON \
    -DBUILD_TESTING=OFF -DBUILD_TESTS_WITH_QT6=OFF -DCLANG_FORMAT=OFF -DGPL=OFF -DGPL3=OFF \
    -DCMAKE_DISABLE_FIND_PACKAGE_FFTW3=ON \
    -DMOD_AVFORMAT=ON -DMOD_GDK=ON -DMOD_PLUS=ON -DMOD_SDL2=ON -DMOD_XML=ON \
    -DMOD_DECKLINK=OFF -DMOD_FREI0R=OFF -DMOD_JACKRACK=OFF -DMOD_KDENLIVE=OFF \
    -DMOD_MOVIT=OFF -DMOD_OLDFILM=OFF -DMOD_PLACEBO=OFF -DMOD_RTAUDIO=OFF \
    -DMOD_RNNOISE=OFF -DMOD_SOX=OFF -DMOD_VORBIS=OFF
cmake --build "$work/mlt-build" --parallel "${EDITROOM_BUILD_JOBS:-4}"
cmake --install "$work/mlt-build"
cp "$work/mlt-build/CMakeCache.txt" "$work/config/mlt-buildconf.txt"
for module in core avformat gdk plus sdl2 xml; do
    test -f "$prefix/lib/mlt/libmlt$module.dll"
done
sha256sum "$prefix/lib/mlt/libmltsdl2.dll" > "$work/config/mlt-sdl2-sha256.txt"
