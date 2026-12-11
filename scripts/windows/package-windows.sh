#!/usr/bin/env bash
set -euo pipefail

if [[ ${MSYSTEM:-} != UCRT64 || $# -lt 4 || $# -gt 6 ]]; then
    echo 'Usage (MSYS2 UCRT64): package-windows.sh <application-build> <media-build> <output-dir> <label> [gtk|qt] [--package-only]' >&2
    exit 1
fi

app=$(realpath "$1")
media=$(realpath "$2")
mkdir -p "$3"
out=$(realpath "$3")
label=$4
frontend=${5:-qt}
validation=${6:-}
[[ -z $validation || $validation == --package-only ]] || { echo 'Unknown packaging option' >&2; exit 1; }
[[ $label =~ ^[a-zA-Z0-9][a-zA-Z0-9.-]*$ ]] || { echo 'Invalid package label' >&2; exit 1; }
[[ $frontend == gtk || $frontend == qt ]] || { echo 'Frontend must be gtk or qt' >&2; exit 1; }
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
# actions/checkout uses Git for Windows, while this script runs under MSYS2.
# Their core.autocrlf settings can differ: MSYS2 Git may report every CRLF file
# checked out by Git for Windows as modified. Ask the checkout Git to validate
# cleanliness so line-ending filters match the index/worktree representation.
checkout_git=''
mapfile -t windows_gits < <(where.exe git.exe 2>/dev/null | tr -d '\r' || true)
for windows_git in "${windows_gits[@]}"; do
    lower_windows_git=$(printf '%s' "$windows_git" | tr '\\' '/' | tr '[:upper:]' '[:lower:]')
    if [[ $lower_windows_git == *'/program files/git/'* ]]; then
        candidate=$(cygpath -am "$windows_git")
        checkout_git=$candidate
        break
    fi
done
# setup-msys2's default minimal PATH omits Git for Windows. The hosted runner
# still has the checkout executable under Program Files, as its checkout log
# records, so check that installation before falling back to the shell Git.
if [[ -z $checkout_git ]]; then
    program_files=${ProgramFiles:-${PROGRAMFILES:-C:/Program Files}}
    candidate="$(cygpath -am "$program_files")/Git/bin/git.exe"
    if [[ -x $candidate ]]; then
        checkout_git=$candidate
    fi
fi
if [[ -z $checkout_git ]]; then
    checkout_git=$(command -v git)
fi
if [[ -n $("$checkout_git" -C "$repo" status --porcelain --untracked-files=normal) ]]; then
    echo 'Commit the application and packaging changes before creating a release archive.' >&2
    exit 1
fi
prefix="$media/prefix"
system32="$(cygpath -u "$SYSTEMROOT")/System32"
runtime_archive="Editroom-$label-windows-x64.zip"
source_archive="Editroom-$label-media-sources.zip"
if [[ $frontend == qt ]]; then
    runtime_archive="Editroom-$label-windows-qt-x64.zip"
    source_archive="Editroom-$label-qt-sources.zip"
fi

for file in "$out/$runtime_archive" "$out/$source_archive" "$out/SHA256SUMS.txt"; do
    if [[ -e $file ]]; then
        echo "Output already exists: $file" >&2
        exit 1
    fi
done

# Verify the same layout a user gets when extracting to a path with spaces and Unicode.
stage=$(mktemp -d "$out/Editroom 验证.XXXXXX")
bundle="$stage/Editroom"
sources="$stage/Media-sources"
mkdir -p "$bundle/bin" "$bundle/lib/mlt" "$bundle/share/mlt" "$bundle/licenses" "$sources"

declare -a queue owners
declare -A installed
queue=()
owners=()

download_source() {
    local url=$1 target=$2 partial delay status
    partial=$(mktemp "$target.part.XXXXXX") || return
    # Native curl can lose Unicode in --output. Bash opens (and truncates) a
    # private file on each attempt so a retry cannot append to a partial archive.
    for delay in 0 1 2 4; do
        if ((delay)); then
            sleep "$delay"
        fi
        if curl --fail --silent --show-error --location --connect-timeout 20 --max-time 180 -- "$url" > "$partial"; then
            mv -- "$partial" "$target"
            return
        else
            status=$?
        fi
    done
    rm -f -- "$partial"
    printf 'Could not download source archive: %s\n' "$target" >&2
    return "$status"
}

copy_binary() {
    local source=$1 target=$2
    cp -- "$source" "$target"
    queue+=("$target")
    if [[ $source == "$MSYSTEM_PREFIX"/* ]]; then
        owners+=("$source")
    fi
}

stage_qt() {
    local qtpaths="$MSYSTEM_PREFIX/bin/qtpaths6.exe"
    local plugins qml staged relative original
    plugins=$(cygpath -u "$("$qtpaths" --query QT_INSTALL_PLUGINS | tr -d '\r')")
    qml=$(cygpath -u "$("$qtpaths" --query QT_INSTALL_QML | tr -d '\r')")
    PATH="$prefix/bin:$PATH" windeployqt6 --qtpaths "$(cygpath -am "$qtpaths")" --release \
        --no-patchqt --no-translations --no-system-dxc-compiler --no-system-d3d-compiler \
        --no-opengl-sw --no-ffmpeg --no-compiler-runtime --no-third-party-libraries \
        --skip-plugin-types qmltooling \
        --qmldir "$(cygpath -am "$repo/qt/qml")" "$(cygpath -am "$bundle/bin/editroom_qt.exe")"

    # Check the deployed files against their owning packages before resolving their imports.
    while IFS= read -r -d '' staged; do
        relative=${staged#"$bundle/bin/"}
        case "$relative" in
            qml/*) original="$qml/${relative#qml/}" ;;
            */*) original="$plugins/$relative" ;;
            *) original="$MSYSTEM_PREFIX/bin/$relative" ;;
        esac
        if ! sha256sum -- "$original" "$staged" |
            awk 'NR == 1 { expected = $1 } NR == 2 && $1 == expected { identical = 1 } END { exit !identical }'; then
            echo "Cannot match deployed Qt file to the original: $relative" >&2
            exit 1
        fi
        owners+=("$original")
        if [[ ${relative,,} == *.dll ]]; then
            queue+=("$staged")
            if [[ $relative != */* ]]; then
                installed[${relative,,}]=1
            fi
        fi
    done < <(find "$bundle/bin" -type f \( -iname '*.dll' -o -name qmldir \) -print0)
    test -f "$bundle/bin/platforms/qwindows.dll"
    test -f "$bundle/bin/qml/QtQuick/qmldir"
    printf '[Paths]\nPrefix=.\nPlugins=.\nQmlImports=qml\n' > "$bundle/bin/qt.conf"
    mkdir -p "$bundle/bin/translations"
    cp "$app/translations/"editroom_{zh_CN,en_US}.qm "$bundle/bin/translations/"
    local translations
    translations=$(cygpath -u "$("$qtpaths" --query QT_INSTALL_TRANSLATIONS | tr -d '\r')")
    for catalog in qtbase_zh_CN qtdeclarative_zh_CN; do
        cp "$translations/$catalog.qm" "$bundle/bin/translations/"
        owners+=("$translations/$catalog.qm")
    done
}

test_runners=(editroom_smoke editroom_export_formats editroom_fade_test editroom_clip_time_test
              editroom_scrub_proxy_test editroom_scrub_audio_test editroom_audio_waveform_test editroom_audio_duck_test
              editroom_audio_waveform_cache_test editroom_loudness_test editroom_export_loudness_test
              editroom_source_frames_test)
test_runners+=(editroom_mlt_preview_test)
if [[ $frontend == qt ]]; then
    copy_binary "$app/editroom_qt.exe" "$bundle/bin/editroom_qt.exe"
    copy_binary "$app/editroom_cli.exe" "$bundle/bin/editroom_cli.exe"
    copy_binary "$app/Editroom.exe" "$bundle/Editroom.exe"
    stage_qt
    install -D "$app/share/editroom/yolox_nano.onnx" "$bundle/share/editroom/yolox_nano.onnx"
    test_runners+=(editroom_qt_tests editroom_qt_scrubbing_test editroom_qt_media_edit_test
                   editroom_qt_source_preview_test editroom_qt_audio_scrub_test
                   editroom_qt_mcp_export_test editroom_qt_mcp_images_test editroom_qt_mcp_timeline_test
                   editroom_qt_mcp_project_test editroom_qt_mcp_edits_test
                   editroom_qt_mcp_effects_test editroom_qt_media_analysis_test
                   editroom_qt_mcp_analysis_test editroom_qt_mcp_auto_edit_test editroom_qt_scene_search_test
                   editroom_qt_agent_connect_test)
    if [[ $validation != --package-only ]]; then
        mkdir -p "$stage/fixtures"
        cp "$repo/tests/fixtures/analysis/"{nasa-astronaut.jpg,README.md} "$stage/fixtures/"
    fi
else
    copy_binary "$app/editroom.exe" "$bundle/bin/editroom.exe"
fi
if [[ $validation != --package-only ]]; then
    for runner in "${test_runners[@]}"; do
        copy_binary "$app/$runner.exe" "$bundle/bin/$runner.exe"
    done
fi
copy_binary "$prefix/bin/ffmpeg.exe" "$bundle/bin/ffmpeg.exe"
for module in core avformat gdk plus sdl2 xml; do
    copy_binary "$prefix/lib/mlt/libmlt$module.dll" "$bundle/lib/mlt/libmlt$module.dll"
done
cp -R "$prefix/share/mlt/." "$bundle/share/mlt/"

pixbuf_path=lib/gdk-pixbuf-2.0/2.10.0
mkdir -p "$bundle/$pixbuf_path/loaders"
# The MSYS2 Windows cache uses paths relative to the package root.
# Leave the separately licensed GPL ICNS plug-in out of the LGPL distribution.
awk 'BEGIN { RS=""; ORS="\n\n" } $0 !~ /"GPL"/ { print }' \
    "$MSYSTEM_PREFIX/$pixbuf_path/loaders.cache" > "$bundle/$pixbuf_path/loaders.cache"
for loader in "$MSYSTEM_PREFIX/$pixbuf_path/loaders/"*.dll; do
    name=${loader##*/}
    if grep -Fq "\\\\$name\"" "$bundle/$pixbuf_path/loaders.cache"; then
        copy_binary "$loader" "$bundle/$pixbuf_path/loaders/$name"
    fi
done
test -f "$bundle/$pixbuf_path/loaders/libpixbufloader-png.dll"
test -f "$bundle/$pixbuf_path/loaders/pixbufloader_svg.dll"

if [[ $frontend == gtk ]]; then
    mkdir -p "$bundle/share/glib-2.0/schemas" "$bundle/share/icons"
    for schema in "$MSYSTEM_PREFIX/share/glib-2.0/schemas/"org.gtk.gtk4.*.gschema.xml; do
        cp "$schema" "$bundle/share/glib-2.0/schemas/"
        owners+=("$schema")
    done
    (cd "$bundle" && glib-compile-schemas --strict share/glib-2.0/schemas)
    for theme in Adwaita AdwaitaLegacy hicolor; do
        theme_dir="$MSYSTEM_PREFIX/share/icons/$theme"
        cp -R "$theme_dir" "$bundle/share/icons/"
        owners+=("$theme_dir/index.theme")
    done
    mkdir -p "$bundle/share/mime"
    cp "$MSYSTEM_PREFIX/share/mime/mime.cache" "$bundle/share/mime/"
    owners+=("$MSYSTEM_PREFIX/share/mime/packages/freedesktop.org.xml")
fi

# SDL2-compat loads SDL3 dynamically. GLib also launches these helpers outside
# the DLL import graph. Seed the traversal with all of them.
copy_binary "$MSYSTEM_PREFIX/bin/SDL3.dll" "$bundle/bin/SDL3.dll"
for helper in gspawn-win64-helper.exe gspawn-win64-helper-console.exe \
              gspawn-win32-helper.exe gspawn-win32-helper-console.exe; do
    if [[ -f "$MSYSTEM_PREFIX/bin/$helper" ]]; then
        copy_binary "$MSYSTEM_PREFIX/bin/$helper" "$bundle/bin/$helper"
    fi
done
test -f "$bundle/bin/gspawn-win64-helper.exe" || test -f "$bundle/bin/gspawn-win32-helper.exe"

# Traverse imports from both A/V plug-ins and GTK's dynamically loaded image loaders.
for ((i = 0; i < ${#queue[@]}; i++)); do
    # MinGW objdump expects a path in the active Windows code page. Bundle-relative
    # import paths also work when the workspace or output path uses Unicode.
    imports=$(cd "$bundle" && objdump -p "${queue[$i]#"$bundle/"}" | awk '/DLL Name:/ { print $NF }')
    while IFS= read -r dll; do
        [[ -n $dll ]] || continue
        lower=${dll,,}
        case "$lower" in
            api-ms-win-*|ext-ms-win-*) continue ;;
            libjbig*.dll|libx264*.dll|libx265*.dll|msys-2.0.dll)
                echo "Disallowed GPL codec or MSYS runtime import: $dll (${queue[$i]})" >&2; exit 1 ;;
            nvcuda.dll|nvencodeapi.dll|nvencodeapi64.dll|nvcuvid.dll|amfrt.dll|amfrt32.dll|amfrt64.dll)
                echo "Unexpected GPU driver import: $dll (${queue[$i]})" >&2; exit 1 ;;
        esac
        if [[ ${installed[$lower]:-} ]]; then
            continue
        fi
        installed[$lower]=1
        if [[ -f $prefix/bin/$dll ]]; then
            copy_binary "$prefix/bin/$dll" "$bundle/bin/$dll"
        elif [[ -f $MSYSTEM_PREFIX/bin/$dll ]]; then
            case "$lower" in
                av*.dll|swresample*.dll|swscale*.dll|libmlt*.dll|libkvazaar*.dll|libtiff*.dll|libjbig*.dll|libx264*.dll|libx265*.dll|msys-2.0.dll)
                    echo "Unexpected media or MSYS runtime import: $dll (${queue[$i]})" >&2; exit 1 ;;
            esac
            copy_binary "$MSYSTEM_PREFIX/bin/$dll" "$bundle/bin/$dll"
        elif [[ ! -f $system32/$dll ]]; then
            echo "Missing DLL $dll required by ${queue[$i]}" >&2
            exit 1
        fi
    done <<< "$imports"
done

cp "$repo/LICENSE" "$bundle/LICENSE.txt"
cp "$repo/docs/windows-licenses.md" "$bundle/licenses/README.md"
cp "$repo/docs/windows-release-notes.md" "$bundle/RELEASE-NOTES.md"
git -C "$repo" rev-parse HEAD > "$bundle/BUILD-REVISION.txt"
if [[ $frontend == qt ]]; then
    cp "$repo/Vendor/libfacedetection/LICENSE" "$bundle/licenses/libfacedetection-BSD-3-Clause.txt"
    cp "$repo/Vendor/libfacedetection/README.editroom.md" "$bundle/licenses/libfacedetection-SOURCE.md"
    cp "$repo/Vendor/yolox/LICENSE" "$bundle/licenses/YOLOX-Apache-2.0.txt"
    cp "$repo/Vendor/yolox/README.editroom.md" "$bundle/licenses/YOLOX-SOURCE.md"
    cp "$repo/Vendor/yolox/CPPWinRT-MIT.txt" "$bundle/licenses/CPPWinRT-MIT.txt"
    cp "$repo/Vendor/tomlplusplus/LICENSE" "$bundle/licenses/tomlplusplus-MIT.txt"
    mkdir -p "$sources/Vendor"
    cp -R "$repo/Vendor/libfacedetection" "$sources/Vendor/"
    cp "$repo/scripts/windows/portable-qt-readme.txt" "$bundle/README.txt"
    cp "$repo/scripts/windows/Editroom.ico" "$bundle/"
    cp "$repo/scripts/windows/editroom-shortcut.ps1" "$bundle/"
    cp "$repo/scripts/windows/editroom-open-with.ps1" "$bundle/"
else
    cp "$repo/scripts/windows/portable-readme.txt" "$bundle/README.txt"
fi
cp "$media/config/ffmpeg-license.txt" "$bundle/licenses/ffmpeg-runtime.txt"
cp "$media"/sources/ffmpeg-*/COPYING.LGPLv2.1 "$bundle/licenses/FFmpeg-LGPLv2.1.txt"
cp "$media"/sources/mlt-*/COPYING "$bundle/licenses/MLT-COPYING.txt"
cp "$media/config/mlt-7.42.0-sdl2-audio-frame-ownership.patch" "$bundle/licenses/"
cp "$media/config/mlt-7.42.0-native-preview-scaling.patch" "$bundle/licenses/"
printf '%s\n' 'MLT 7.42.0 includes the Editroom local frame-ownership and native-preview-scaling patches.' \
    'The consumer clears its local frame pointer after transferring ownership to the video queue.' \
    'This prevents a second frame release on stop after the video thread has drained that queue.' \
    'Progressive images avoid the legacy deinterlacer YUV422 round trip; swscale shrinks native planes before RGB conversion.' \
    'The corresponding source archive contains the original source, patch and build scripts.' \
    > "$bundle/licenses/MLT-LOCAL-CHANGES.txt"
cp "$media"/sources/kvazaar-*/LICENSE "$bundle/licenses/Kvazaar-LICENSE.txt"
cp "$media"/sources/tiff-*/LICENSE.md "$bundle/licenses/libtiff-LICENSE.md"
if grep -Eq '[[:space:]]hevc_(nvenc|amf)[[:space:]]' "$media/config/ffmpeg-encoders.txt"; then
    cp "$media"/config/{AMF-LICENSE,NVCodec-Headers-NOTICES,hardware-encoder-sources,amf-headers-sha256}.txt \
        "$bundle/licenses/"
fi

pacman -Qqo -- "${owners[@]}" | sort -u > "$sources/msys2-runtime-package-names.txt"
mapfile -t packages < "$sources/msys2-runtime-package-names.txt"
package_versions=$(pacman -Q -- "${packages[@]}")
declare -a descriptions=()
while read -r package version; do
    descriptions+=("/var/lib/pacman/local/$package-$version/desc")
done <<< "$package_versions"
awk '
    BEGIN { print "package\tversion\tlicenses\tmatching build recipe and patches" }
    FNR == 1 { package = version = base = licenses = "" }
    /^%NAME%$/ { getline package }
    /^%VERSION%$/ { getline version }
    /^%BASE%$/ { getline base }
    /^%LICENSE%$/ { while (getline && length) licenses = licenses (licenses ? " " : "") $0 }
    ENDFILE {
        if (!(package && version && base && licenses)) {
            printf "Incomplete MSYS2 metadata in %s\n", FILENAME > "/dev/stderr"
            exit 1
        }
        revision = version
        sub(/^[^:]*:/, "", revision)
        printf "%s\t%s\t%s\thttps://mirror.msys2.org/mingw/sources/%s-%s.src.tar.zst\n", package, version, licenses, base, revision
    }
' "${descriptions[@]}" > "$bundle/licenses/msys2-runtime-packages.tsv"
license_files=$(pacman -Qlq -- "${packages[@]}")
while IFS= read -r license; do
    if [[ -f $license && $license == "$MSYSTEM_PREFIX/share/licenses/"* ]]; then
        rel=${license#"$MSYSTEM_PREFIX/share/licenses/"}
        install -D -m 644 "$license" "$bundle/licenses/msys2/$rel"
    fi
done <<< "$license_files"
cp "$bundle/licenses/msys2-runtime-packages.tsv" "$sources/"
cp "$repo/docs/windows-licenses.md" "$sources/README.md"
cp "$bundle/BUILD-REVISION.txt" "$sources/"

if [[ $frontend == qt ]]; then
    for component in qt6-base qt6-declarative; do
        test -s "$bundle/licenses/msys2/$component/LGPL-3.0-only.txt"
        test -s "$bundle/licenses/msys2/$component/GPL-3.0-only.txt"
    done
    qt_sources="$sources/Qt-sources"
    mkdir -p "$qt_sources"
    # Qt scans the source tree recursively: never unpack upstream QML tests there.
    qt_notice_work=$(mktemp -d "$(cygpath -u "$TEMP")/editroom-qt-notices.XXXXXX")
    trap 'rm -rf -- "$qt_notice_work"' EXIT
    qt_notice_dirs=()
    qt_packages=0
    while IFS=$'\t' read -r package version licenses url; do
        [[ $package == mingw-w64-ucrt-x86_64-qt6-* ]] || continue
        filename=${url##*/}
        archive="$qt_sources/$filename"
        cached="$media/downloads/$filename"
        if [[ -f $cached ]]; then
            cp -- "$cached" "$archive"
        else
            download_source "$url" "$archive"
        fi
        # Open these files through Bash. Windows tar can lose Unicode in filename arguments.
        listing=$("$system32/tar.exe" -tf - < "$archive" | tr -d '\r')
        srcinfo=$(awk '/\/[.]SRCINFO$/ { print; exit }' <<< "$listing")
        upstream=$(awk '/-everywhere-src-[^/]*[.]tar[.]xz$/ { print; exit }' <<< "$listing")
        test -n "$srcinfo"
        test -n "$upstream"
        expected=$("$system32/tar.exe" -xOf - "$srcinfo" < "$archive" |
            awk '$1 == "sha256sums" && $2 == "=" && !checksum { checksum = $3 } END { print checksum }')
        [[ $expected =~ ^[a-f0-9]{64}$ ]]
        actual=$("$system32/tar.exe" -xOf - "$upstream" < "$archive" | sha256sum)
        if [[ ${actual%% *} != "$expected" ]]; then
            echo "Qt upstream source checksum mismatch: $filename" >&2
            exit 1
        fi
        "$system32/tar.exe" -xOf - "$upstream" < "$archive" > "$qt_notice_work/upstream.tar.xz"
        (cd "$qt_notice_work" && "$system32/tar.exe" -xf - < upstream.tar.xz)
        directory=${upstream##*/}
        qt_notice_dirs+=("$(cygpath -am "$qt_notice_work/${directory%.tar.xz}")")
        if [[ $package == *-qt6-translations ]]; then
            mkdir -p "$bundle/licenses/qt-translations"
            cp "$qt_notice_work/${directory%.tar.xz}/licenseRule.json" \
                "$qt_notice_work/${directory%.tar.xz}/translations/README" "$bundle/licenses/qt-translations/"
        fi
        ((qt_packages += 1))
    done < "$bundle/licenses/msys2-runtime-packages.tsv"
    test "$qt_packages" -ge 2
    (cd "$qt_sources" && sha256sum ./*.src.tar.zst > SHA256SUMS.txt)
    "$MSYSTEM_PREFIX/share/qt6/bin/qtattributionsscanner.exe" --output-format json \
        -o "$(cygpath -am "$qt_notice_work/attributions.json")" "${qt_notice_dirs[@]}"
    python "$repo/scripts/windows/qt-license-notices.py" "$qt_notice_work/attributions.json" \
        "$bundle/licenses/qt-third-party" "${qt_notice_dirs[@]}"
fi
# Carry corresponding sources, not only links, for the remaining runtime packages.
# Package-level license metadata can include unused tools; retain it verbatim.
msys_sources="$sources/MSYS2-sources"
mkdir -p "$msys_sources"
while IFS=$'\t' read -r package version licenses url; do
    [[ $package == mingw-w64-* && $package != mingw-w64-ucrt-x86_64-qt6-* ]] || continue
    filename=${url##*/}
    archive="$msys_sources/$filename"
    [[ -f $archive ]] && continue
    cached="$media/downloads/$filename"
    if [[ ! -f $cached ]]; then
        download_source "$url" "$cached"
    fi
    cp -- "$cached" "$archive"
    "$system32/tar.exe" -tf - < "$archive" > /dev/null
done < "$bundle/licenses/msys2-runtime-packages.tsv"
(cd "$msys_sources" && sha256sum ./*.src.tar.zst > SHA256SUMS.txt)
cp "$media/config/"*.txt "$sources/"
mkdir -p "$sources/scripts/windows"
cp "$repo/scripts/windows/"{build-media-deps.sh,build-mlt.sh,build-tiff.sh,package-windows.sh,qt-license-notices.py,verify-release-artifacts.py,amf-headers-sha256.txt} "$sources/scripts/windows/"
mkdir -p "$sources/patches"
cp "$media/config/"*.patch "$sources/patches/"
(cd "$sources" && sha256sum --check mlt-patches-sha256.txt)
while read -r checksum archive; do
    test -n "$checksum"
    # MSYS2 coreutils marks binary-mode hashes with an asterisk before the name.
    cp "$media/downloads/${archive#\*}" "$sources/"
done < "$media/config/source-sha256.txt"
(cd "$sources" && sha256sum -c source-sha256.txt)
git -C "$repo" archive --format=zip --output="$(cygpath -am "$sources/Editroom-source.zip")" HEAD
(cd "$sources" && sha256sum Editroom-source.zip > application-source-sha256.txt)

# Run tests after copying the executable, MLT modules and DLLs into their final layout.
# A native Windows PATH ensures the result works on a computer without MSYS2.
if [[ $validation != --package-only ]]; then
    powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass \
            -File "$(cygpath -aw "$repo/scripts/windows/verify-portable.ps1")" \
        -Bundle "$(cygpath -aw "$bundle")" -Frontend "$frontend"
    for runner in "${test_runners[@]}"; do
        rm -- "$bundle/bin/$runner.exe"
    done
fi
"$prefix/bin/ffmpeg.exe" -hide_banner -muxers > "$sources/ffmpeg-muxers.txt" 2>&1
(cd "$bundle" && find . -type f ! -name FILE-SHA256SUMS.txt -print0 | sort -z | \
    xargs -0 sha256sum > FILE-SHA256SUMS.txt)

(
    cd "$stage"
    # Relative names avoid the Unicode directory argument and keep the ZIP output
    # seekable. The updater expects the end record at EOF, without stream padding.
    "$system32/tar.exe" --format=zip -cf "$runtime_archive" Editroom
    "$system32/tar.exe" --format=zip -cf "$source_archive" Media-sources
    sha256sum "$runtime_archive" "$source_archive" > SHA256SUMS.txt
)
mv -t "$out" -- "$stage/$runtime_archive" "$stage/$source_archive" "$stage/SHA256SUMS.txt"
printf 'Portable build and corresponding media sources are in %s\n' "$out"
