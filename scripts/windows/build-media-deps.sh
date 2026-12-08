#!/usr/bin/env bash
set -euo pipefail

if [[ ${MSYSTEM:-} != UCRT64 ]]; then
    echo 'Run this script in the MSYS2 UCRT64 shell.' >&2
    exit 1
fi

readonly ffmpeg_version=9.1
readonly ffmpeg_sha256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
readonly mlt_version=7.42.0
readonly mlt_sha256=af769f988d13fba24404d280d4c435289772a25586468cf8cdc6f47a01e25ff7
readonly kvazaar_version=2.3.2
readonly kvazaar_sha256=ddd0038696631ca5368d8e40efee36d2bbb805854b9b1dda8b12ea9b397ea951
readonly nvcodec_version=n13.0.19.0
readonly nvcodec_sha256=86d15d1a7c0ac73a0eafdfc57bebfeba7da8264595bf531cf4d8db1c22940116
readonly amf_version=1.5.2
readonly amf_commit=eadd00804d5f7e5cd8c85d540073198312870776
readonly amf_url="https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/AMF/$amf_commit"

script_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
work=$(realpath -m "${1:-build/windows-deps}")
prefix="$work/prefix"
prefix_native=$(cygpath -am "$prefix")
sources="$work/sources"
nvcodec_name="nv-codec-headers-$nvcodec_version"
amf_name="AMF-v$amf_version-headers"
amf_manifest="$work/config/amf-headers-sha256.txt"
mkdir -p "$work/downloads" "$work/config" "$sources" "$prefix"

download() {
    local url=$1 name=$2 expected=$3
    if ! (cd "$work/downloads"; sha256sum -c <<<"$expected *$name") 2>/dev/null; then
        mkdir -p -- "$work/downloads/$(dirname -- "$name")"
        curl --fail --silent --show-error --location --retry 3 --retry-all-errors \
            --connect-timeout 20 --max-time 180 \
            --output "$work/downloads/$name.part" "$url"
        (cd "$work/downloads"; sha256sum -c <<<"$expected *$name.part")
        mv "$work/downloads/$name.part" "$work/downloads/$name"
    fi
}

download "https://ffmpeg.org/releases/ffmpeg-$ffmpeg_version.tar.xz" \
    "ffmpeg-$ffmpeg_version.tar.xz" "$ffmpeg_sha256"
download "https://codeload.github.com/mltframework/mlt/tar.gz/refs/tags/v$mlt_version" \
    "mlt-$mlt_version.tar.gz" "$mlt_sha256"
download "https://codeload.github.com/ultravideo/kvazaar/tar.gz/refs/tags/v$kvazaar_version" \
    "kvazaar-$kvazaar_version.tar.gz" "$kvazaar_sha256"
download "https://codeload.github.com/FFmpeg/nv-codec-headers/tar.gz/$nvcodec_version" \
    "$nvcodec_name.tar.gz" "$nvcodec_sha256"

# Fetch only the exact public AMF headers and notices. The full SDK snapshot
# includes unrelated binaries, samples and other redistributable packages.
tr -d '\r' < "$script_dir/amf-headers-sha256.txt" > "$amf_manifest"
while read -r checksum entry; do
    relative=${entry#\*}
    download "$amf_url/$relative" "$amf_name/$relative" "$checksum"
done < "$amf_manifest"

unpack() {
    local name=$1 archive=$2 checksum=$3 temporary
    if [[ -d $sources/$name ]]; then
        grep -Fxq "$checksum" "$sources/$name/.editroom-source-sha256"
        return
    fi
    temporary=$(mktemp -d "$work/unpack.XXXXXX")
    tar -xf "$work/downloads/$archive" -C "$temporary"
    printf '%s\n' "$checksum" > "$temporary/$name/.editroom-source-sha256"
    mv -T -- "$temporary/$name" "$sources/$name"
    rmdir -- "$temporary"
}

unpack "ffmpeg-$ffmpeg_version" "ffmpeg-$ffmpeg_version.tar.xz" "$ffmpeg_sha256"
unpack "mlt-$mlt_version" "mlt-$mlt_version.tar.gz" "$mlt_sha256"
unpack "kvazaar-$kvazaar_version" "kvazaar-$kvazaar_version.tar.gz" "$kvazaar_sha256"
unpack "$nvcodec_name" "$nvcodec_name.tar.gz" "$nvcodec_sha256"

jobs=${EDITROOM_BUILD_JOBS:-$(nproc)}
export SOURCE_DATE_EPOCH=1791043200
export PKG_CONFIG_PATH="$prefix_native/lib/pkgconfig"
export PATH="$prefix/bin:$PATH"

(
    cd "$work/downloads"
    # Archive just the checked inputs using fixed ownership, mode and timestamp.
    awk -v dir="$amf_name" '{ print dir "/" substr($2, 2) }' "$amf_manifest" |
        tar -cf - --format=ustar --owner=0 --group=0 --numeric-owner --mode=0644 \
            --mtime="@$SOURCE_DATE_EPOCH" -T - |
        gzip -n > "$amf_name.tar.gz.part"
    mv -- "$amf_name.tar.gz.part" "$amf_name.tar.gz"
    sha256sum "ffmpeg-$ffmpeg_version.tar.xz" "mlt-$mlt_version.tar.gz" "kvazaar-$kvazaar_version.tar.gz" \
        "$nvcodec_name.tar.gz" "$amf_name.tar.gz"
) >"$work/config/source-sha256.txt"

make -C "$sources/$nvcodec_name" install PREFIX="$prefix"
amf_headers=()
while read -r _ entry; do
    case "$entry" in
        \*amf/public/include/*)
            header=${entry#\*amf/public/include/}
            install -D -m 0644 "$work/downloads/$amf_name/amf/public/include/$header" "$prefix/include/AMF/$header"
            amf_headers+=("$header")
            ;;
    esac
done < "$amf_manifest"
expected_headers=$(printf '%s\n' "${amf_headers[@]}" | sort)
installed_headers=$(find "$prefix/include/AMF" ! -type d -printf '%P\n' | sort)
if [[ $installed_headers != "$expected_headers" ]]; then
    echo "Unexpected files in the managed AMF include directory: $prefix/include/AMF" >&2
    exit 1
fi
cp -- "$work/downloads/$amf_name/LICENSE.txt" "$work/config/AMF-LICENSE.txt"
{
    cat "$sources/$nvcodec_name/README"
    for header in "$sources/$nvcodec_name/include/ffnvcodec/"*.h; do
        printf '\n%s\n\n' "${header##*/}"
        awk '1; /^ *\*\// { exit }' "$header"
    done
} > "$work/config/NVCodec-Headers-NOTICES.txt"
{
    printf 'FFmpeg NVENC headers %s\n%s\nSHA-256 %s\n\n' "$nvcodec_version" \
        "https://codeload.github.com/FFmpeg/nv-codec-headers/tar.gz/$nvcodec_version" "$nvcodec_sha256"
    printf 'AMD AMF headers %s\n%s\nCommit %s\nHashes: amf-headers-sha256.txt\n\n' \
        "$amf_version" "$amf_url" "$amf_commit"
    printf '%s\n' 'NVENC and AMF use optional runtime libraries supplied by the graphics drivers.' \
        'The package does not provide those runtime libraries.'
} > "$work/config/hardware-encoder-sources.txt"

cmake -S "$sources/kvazaar-$kvazaar_version" -B "$work/kvazaar-build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix_native" \
    -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TESTS=OFF -DBUILD_KVAZAAR_BINARY=OFF -DUSE_CRYPTO=OFF
cmake --build "$work/kvazaar-build" --parallel "$jobs"
cmake --install "$work/kvazaar-build"
cp "$work/kvazaar-build/CMakeCache.txt" "$work/config/kvazaar-buildconf.txt"

(
    mkdir -p "$work/ffmpeg-build"
    cd "$work/ffmpeg-build"
    "$sources/ffmpeg-$ffmpeg_version/configure" \
        --prefix="$prefix_native" --target-os=mingw32 --arch=x86_64 \
        --enable-shared --disable-static --disable-debug --disable-doc \
        --disable-gpl --disable-version3 --disable-nonfree --disable-autodetect \
        --enable-mediafoundation --enable-d3d11va --enable-dxva2 \
        --enable-ffnvcodec --enable-nvenc --enable-amf \
        --enable-encoder=hevc_nvenc,hevc_amf \
        --disable-encoder=h264_nvenc,h264_amf,av1_nvenc,av1_amf \
        --disable-decoder=av1_amf,h264_amf,hevc_amf,vp9_amf \
        --disable-filter=amf_capture,frc_amf,sr_amf,vpp_amf,vqe_amf \
        --extra-cflags=-I../prefix/include \
        --enable-libdav1d --enable-libopus --enable-libvorbis --enable-libvpx \
        --enable-libass --enable-libfreetype --enable-libfribidi --enable-libharfbuzz \
        --enable-libzimg --enable-zlib --enable-libkvazaar
    make -j "$jobs"
    make install
    cp ffbuild/config.log "$work/config/ffmpeg-config.log"
    "$prefix/bin/ffmpeg.exe" -buildconf >"$work/config/ffmpeg-buildconf.txt" 2>&1
    "$prefix/bin/ffmpeg.exe" -L >"$work/config/ffmpeg-license.txt" 2>&1
    # Match within one line: the -L output wraps the license name across lines.
    grep -q 'Lesser General Public' "$work/config/ffmpeg-license.txt"
    "$prefix/bin/ffmpeg.exe" -hide_banner -encoders >"$work/config/ffmpeg-encoders.txt" 2>&1
    for encoder in h264_mf libkvazaar aac hevc_nvenc hevc_amf; do
        grep -Eq "[[:space:]]${encoder}[[:space:]]" "$work/config/ffmpeg-encoders.txt"
    done
    (
        cd "$prefix/bin"
        for binary in ffmpeg.exe av*.dll sw*.dll; do
            printf '%s\n' "$binary"
            objdump -p "./$binary" | awk '/DLL Name:/ { print $NF }'
        done
    ) > "$work/config/ffmpeg-pe-imports.txt"
    if grep -Eix '(nvcuda|nvencodeapi(64)?|nvcuvid|amfrt(32|64)?)\.dll' "$work/config/ffmpeg-pe-imports.txt"; then
        echo 'FFmpeg imports a GPU driver DLL at load time.' >&2
        exit 1
    fi
)

# MLT's FFTW filters use GPL code even though the remainder of the Plus module is LGPL.
cmake -S "$sources/mlt-$mlt_version" -B "$work/mlt-build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix_native" \
    -DCMAKE_PREFIX_PATH="$prefix_native;$(cygpath -am "$MSYSTEM_PREFIX")" \
    -DCMAKE_INSTALL_LIBDIR=lib -DWINDOWS_DEPLOY=OFF -DRELOCATABLE=ON \
    -DBUILD_TESTING=OFF -DCLANG_FORMAT=OFF -DGPL=OFF -DGPL3=OFF \
    -DCMAKE_DISABLE_FIND_PACKAGE_FFTW3=ON \
    -DMOD_DECKLINK=OFF -DMOD_FREI0R=OFF -DMOD_JACKRACK=OFF -DMOD_MOVIT=OFF \
    -DMOD_PLACEBO=OFF -DMOD_RTAUDIO=OFF -DMOD_RNNOISE=OFF -DMOD_SOX=OFF
cmake --build "$work/mlt-build" --parallel "$jobs"
cmake --install "$work/mlt-build"
cp "$work/mlt-build/CMakeCache.txt" "$work/config/mlt-buildconf.txt"

for module in core avformat gdk plus sdl2 xml; do
    test -f "$prefix/lib/mlt/libmlt$module.dll"
done
pacman -Q >"$work/config/msys2-packages.txt"
