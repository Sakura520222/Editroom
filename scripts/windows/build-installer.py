#!/usr/bin/env python3
"""Build a per-user NSIS installer from the exact Editroom portable payload."""
import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile


def nsis_path(path):
    return str(path).replace('/', '\\').replace('$', '$$')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--portable', type=Path, required=True)
    parser.add_argument('--sources', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--makensis', type=Path, required=True)
    parser.add_argument('--nsis-license', type=Path, required=True)
    parser.add_argument('--nsis-source', type=Path, required=True)
    args = parser.parse_args()
    portable, sources, work = args.portable.resolve(), args.sources.resolve(), args.work.resolve()
    match = re.fullmatch(r'Editroom-v(\d+\.\d+\.\d+)-windows-qt-x64\.zip', portable.name)
    if not match:
        parser.error('expected a versioned Windows Qt release ZIP')
    version = match[1]
    setup = portable.with_name(portable.stem + '-setup.exe')
    if setup.exists():
        parser.error(f'installer already exists: {setup}')
    work.mkdir(parents=True)
    with ZipFile(portable) as archive:
        entries = [(PurePosixPath(entry.filename), entry.is_dir()) for entry in archive.infolist()]
        if not entries or any(not p.parts or p.parts[0] != 'Editroom' or '..' in p.parts or '\\' in str(p)
                              for p, _ in entries):
            raise ValueError('Unexpected path in portable payload')
        if len(entries) != len({str(p).casefold() for p, _ in entries}):
            raise ValueError('Duplicate path in portable payload')
        files = [p.relative_to('Editroom') for p, directory in entries if not directory]
        folders = {p.relative_to('Editroom') for p, directory in entries
                   if directory and p != PurePosixPath('Editroom')}
        archive.extractall(work / 'payload')
    files = sorted([*files, PurePosixPath('licenses/NSIS-COPYING.txt')])
    if PurePosixPath('bin/editroom_qt.exe') not in files or PurePosixPath('Editroom.ico') not in files:
        raise ValueError('Portable payload lacks the Qt executable or branded icon')
    folders.update(p for f in files for p in f.parents if p != PurePosixPath('.'))
    remove = [f'Delete "$INSTDIR\\{nsis_path(path)}"' for path in files]
    remove += [f'RMDir "$INSTDIR\\{nsis_path(path)}"' for path in sorted(folders, key=lambda p: (-len(p.parts), str(p)))]
    (work / 'remove-payload.nsh').write_text('\n'.join(remove) + '\n', encoding='utf-8-sig')
    targets = "\n".join(
        f'StrCpy $BlockedPath "$INSTDIR\\{nsis_path(path)}"\n'
        f'Push {attributes}\nCall CheckTarget\nStrCmp $BlockedPath "" +2\nReturn'
        for paths, attributes in ((sorted(folders), 16), ([*files, PurePosixPath('Uninstall.exe')], 0))
        for path in paths
    )
    (work / 'check-payload.nsh').write_text(targets + '\n', encoding='utf-8-sig')
    shutil.copyfile(Path(__file__).with_name('Editroom.nsi'), work / 'Editroom.nsi')
    shutil.copyfile(args.nsis_license, work / 'NSIS-COPYING.txt')
    env = os.environ.copy()
    if not env.get('NSISDIR'):
        candidate = args.makensis.resolve().parent.parent / 'share/nsis'
        if candidate.is_dir():
            env['NSISDIR'] = str(candidate)
    subprocess.run([str(args.makensis.resolve()), f'/DVERSION={version}', f'/DSETUP_OUTPUT={setup}',
                    '/V3', 'Editroom.nsi'], cwd=work, env=env, check=True)
    part = 'Media-sources/Installer/'
    additions = {name: (work / name).read_bytes() for name in
                 ('Editroom.nsi', 'check-payload.nsh', 'remove-payload.nsh', 'NSIS-COPYING.txt')}
    additions[args.nsis_source.name] = args.nsis_source.read_bytes()
    with ZipFile(sources) as archive:
        if any(name.startswith(part) for name in archive.namelist()):
            raise ValueError('Source ZIP already contains installer material')
    with ZipFile(sources, 'a', compression=ZIP_DEFLATED) as archive:
        for name, data in additions.items():
            archive.writestr(part + name, data, compress_type=ZIP_STORED if name == args.nsis_source.name else ZIP_DEFLATED)
        archive.writestr(part + 'SHA256SUMS.txt', ''.join(f'{hashlib.sha256(data).hexdigest()}  {name}\n'
                                                        for name, data in additions.items()))
    with sources.with_name('SHA256SUMS.txt').open('w', encoding='ascii', newline='\n') as manifest:
        for file in (portable, setup, sources):
            with file.open('rb') as stream:
                manifest.write(f"{hashlib.file_digest(stream, 'sha256').hexdigest()} *{file.name}\n")


if __name__ == '__main__':
    main()
