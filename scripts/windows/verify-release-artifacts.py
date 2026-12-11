"""Check final runtime/source ZIP hashes, CRCs, manifests and source coverage."""
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import sys
import zipfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(stream):
    value = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b''):
        value.update(chunk)
    return value.hexdigest()


def checked(archive, prefix, manifest):
    count = 0
    for line in archive.read(prefix + manifest).decode('utf-8').splitlines():
        match = re.fullmatch(r'([a-f0-9]{64}) [ *](.+)', line)
        require(match, f'Invalid manifest entry: {manifest}: {line}')
        name = match[2].removeprefix('./')
        require(not PurePosixPath(name).is_absolute() and '..' not in PurePosixPath(name).parts,
                f'Invalid manifest path: {name}')
        with archive.open(prefix + name) as stream:
            require(digest(stream) == match[1], f'SHA-256 mismatch: {name}')
        count += 1
    return count


def verify(directory):
    archives = []
    for line in (directory / 'SHA256SUMS.txt').read_text().splitlines():
        expected, filename = line.split(maxsplit=1)
        filename = filename.removeprefix('*')
        require(Path(filename).name == filename, 'Archive manifest must use leaf names')
        path = directory / filename
        with path.open('rb') as stream:
            require(digest(stream) == expected, f'ZIP SHA-256 mismatch: {path}')
        archives.append(path)
    require(len(archives) == 2, 'Pass a frontend directory with one runtime and one source ZIP')
    runtime = next(path for path in archives if 'windows-' in path.name)
    source = next(path for path in archives if path != runtime)
    with zipfile.ZipFile(runtime) as application, zipfile.ZipFile(source) as sources:
        require(application.testzip() is None and sources.testzip() is None, 'ZIP CRC mismatch')
        names = [name for name in application.namelist() if not name.endswith('/')]
        require(len(names) == len(set(name.lower() for name in names)), 'Duplicate runtime file')
        forbidden = [name for name in names if re.search(
            r'(?i)(?:libjbig|libx264|libx265|msys-2\.0|editroom_.*test\.exe|editroom_smoke\.exe)', name)]
        require(not forbidden, f'Forbidden runtime files: {forbidden}')
        count = checked(application, 'Editroom/', 'FILE-SHA256SUMS.txt')
        require(count == len(names) - 1, 'Incomplete runtime file manifest')
        revision = application.read('Editroom/BUILD-REVISION.txt').decode().strip()
        require(sources.read('Media-sources/BUILD-REVISION.txt').decode().strip() == revision,
                'Runtime/source revisions differ')
        require(b'mp4' in sources.read('Media-sources/ffmpeg-muxers.txt'), 'MP4 muxer missing from inventory')
        manifests = ['source-sha256.txt', 'application-source-sha256.txt',
                     'mlt-patches-sha256.txt', 'MSYS2-sources/SHA256SUMS.txt']
        if 'windows-qt-' in runtime.name:
            manifests.append('Qt-sources/SHA256SUMS.txt')
            launchers = ('Editroom.exe', 'Editroom.ico', 'bin/editroom_cli.exe') if 'Editroom/Editroom.exe' in names else ('Editroom.cmd',)
            for name in (*launchers, 'editroom-shortcut.ps1', 'bin/platforms/qwindows.dll',
                         'bin/qml/QtQuick/qmldir', 'bin/translations/editroom_zh_CN.qm',
                         'licenses/qt-translations/licenseRule.json',
                         'licenses/qt-third-party/inventory.json'):
                require('Editroom/' + name in names, f'Missing Qt file: {name}')
        checks = {}
        for manifest in manifests:
            prefix, _, filename = manifest.rpartition('/')
            checks[manifest] = checked(sources, 'Media-sources/' + (prefix + '/' if prefix else ''), filename)
        packages = application.read('Editroom/licenses/msys2-runtime-packages.tsv').decode().splitlines()[1:]
        for package in packages:
            name, version, license, url = package.split('\t')
            parent = 'Qt-sources' if '-qt6-' in name else 'MSYS2-sources'
            require(f'Media-sources/{parent}/{url.rsplit("/", 1)[1]}' in sources.namelist(),
                    f'Missing corresponding source: {name} {version}')
        require('--disable-jbig' in sources.read('Media-sources/tiff-buildconf.txt').decode(), 'JBIG not disabled')
        require(b'jbig' not in sources.read('Media-sources/tiff-pe-imports.txt').lower(), 'JBIG import present')
        require('Lesser General Public' in sources.read('Media-sources/ffmpeg-license.txt').decode(),
                'FFmpeg is not an LGPL build')
        return dict(frontend=directory.name, revision=revision, runtime=str(runtime), sources=str(source),
                    runtimeFiles=count, runtimePackages=len(packages), sourceManifests=checks,
                    zipCrc='passed', forbiddenRuntime='none')


if __name__ == '__main__':
    if len(sys.argv) < 2:
        raise SystemExit('Usage: verify-release-artifacts.py <qt-output-directory> [gtk-output-directory]')
    print(json.dumps([verify(Path(directory)) for directory in sys.argv[1:]], ensure_ascii=False, indent=2))
