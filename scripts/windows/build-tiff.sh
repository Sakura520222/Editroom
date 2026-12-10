#!/usr/bin/env bash
set -euo pipefail

if [[ ${MSYSTEM:-} != UCRT64 || $# -ne 1 ]]; then
    echo 'Usage (MSYS2 UCRT64): build-tiff.sh <media-build>' >&2
    exit 1
fi

# MSYS2's GdkPixbuf imports libtiff, whose system build imports GPL JBIG-KIT.
# Keep the same libtiff ABI but omit that optional codec in our portable build.
readonly version=4.7.2
readonly checksum=672bd7d10aee4606171afb864f3570b83340f6a33e2c186dc0512f7145ffdf6a
work=$(realpath -m "$1")
prefix="$work/prefix"
source="$work/sources/tiff-$version"
archive="$work/downloads/tiff-$version.tar.gz"
mkdir -p "$work/downloads" "$work/sources" "$work/config" "$prefix"
if ! printf '%s *%s\n' "$checksum" "$archive" | sha256sum --check --status; then
    if ! curl --fail --silent --show-error --location --retry 1 --retry-all-errors \
        --connect-timeout 20 --max-time 60 --output "$archive.part" \
        "https://download.osgeo.org/libtiff/tiff-$version.tar.gz"; then
        # The matching MSYS2 source package carries the identical upstream tar.
        recipe="$work/downloads/mingw-w64-libtiff-$version-2.src.tar.zst"
        curl --fail --silent --show-error --location --retry 3 --retry-all-errors \
            --connect-timeout 20 --max-time 180 --output "$recipe.part" \
            "https://mirror.msys2.org/mingw/sources/${recipe##*/}"
        mv -- "$recipe.part" "$recipe"
        member=$(tar -tf "$recipe" | awk '/\/tiff-[^/]*[.]tar[.]gz$/ { print; exit }')
        test -n "$member"
        tar -xOf "$recipe" "$member" > "$archive.part"
    fi
    printf '%s *%s\n' "$checksum" "$archive.part" | sha256sum --check
    mv -- "$archive.part" "$archive"
fi
if [[ ! -d $source ]]; then
    temporary=$(mktemp -d "$work/unpack-tiff.XXXXXX")
    tar -xf "$archive" -C "$temporary"
    printf '%s\n' "$checksum" > "$temporary/tiff-$version/.editroom-source-sha256"
    mv -T -- "$temporary/tiff-$version" "$source"
    rmdir -- "$temporary"
fi
grep -Fxq "$checksum" "$source/.editroom-source-sha256"
native_prefix=$(cygpath -am "$prefix")
export PATH="$prefix/bin:$PATH"
export PKG_CONFIG_PATH="$native_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export SOURCE_DATE_EPOCH=1791043200
(
    mkdir -p "$work/tiff-build"
    cd "$work/tiff-build"
    "$source/configure" --prefix="$native_prefix" --disable-static --enable-shared \
        --disable-cxx --disable-jbig --enable-lerc --enable-libdeflate --enable-webp \
        --disable-tools --disable-tests --disable-contrib --disable-docs
    make -j "${EDITROOM_BUILD_JOBS:-4}"
    make install
    cp config.log "$work/config/tiff-config.log"
    cp config.status "$work/config/tiff-buildconf.txt"
)
test -f "$prefix/bin/libtiff-6.dll"
(cd "$prefix/bin" && objdump -p ./libtiff-6.dll | awk '/DLL Name:/ { print $NF }') \
    > "$work/config/tiff-pe-imports.txt"
if grep -qi jbig "$work/config/tiff-pe-imports.txt"; then
    echo 'The release libtiff must not import JBIG-KIT.' >&2
    exit 1
fi
printf '%s *tiff-%s.tar.gz\n' "$checksum" "$version" > "$work/config/tiff-source-sha256.txt"
