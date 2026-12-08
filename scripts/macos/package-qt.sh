#!/usr/bin/env bash
set -euo pipefail

if [[ $(uname -s) != Darwin ]]; then
    echo 'The Qt app bundle can only be packaged on macOS.' >&2
    exit 1
fi

repo=$(cd "$(dirname -- "$0")/../.." && pwd -P)

exec python3 - "$repo" "$@" <<'PY'
import argparse
from collections import deque
import filecmp
from functools import lru_cache
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile


PINNED_MLT = "7.42.0"
MLT_MODULES = ("core", "avformat", "gdk", "plus", "sdl2", "xml")
SYSTEM_PREFIXES = ("/usr/lib/", "/System/Library/")
MACHO_MAGICS = {
    b"\xfe\xed\xfa\xce", b"\xce\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca", b"\xca\xfe\xba\xbf", b"\xbf\xba\xfe\xca",
}
LOAD_COMMANDS = {
    "LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB", "LC_LOAD_UPWARD_DYLIB",
    "LC_LAZY_LOAD_DYLIB", "LC_ID_DYLIB", "LC_RPATH",
}


def command(*args, capture=False, env=None):
    result = subprocess.run([str(x) for x in args], check=True, text=True,
                            stdout=subprocess.PIPE if capture else None, env=env)
    return result.stdout if capture else ""


def required_file(path):
    path = path.resolve()
    if not path.is_file():
        raise ValueError(f"Missing required file: {path}")
    return path


def inside(path, directory):
    return path == directory or directory in path.parents


def is_macho(path):
    with path.open("rb") as binary:
        return binary.read(4) in MACHO_MAGICS


def linked_paths(path):
    loads, rpaths, identities = {}, {}, {}
    kind = ""
    for line in command("/usr/bin/otool", "-arch", "all", "-l", path, capture=True).splitlines():
        line = line.strip()
        if line.startswith("cmd "):
            kind = line[4:]
        if kind not in LOAD_COMMANDS:
            continue
        match = re.fullmatch(r"(?:name|path) (.+) \(offset \d+\)", line)
        if match:
            list_for_kind = rpaths if kind == "LC_RPATH" else identities if kind == "LC_ID_DYLIB" else loads
            list_for_kind[match[1]] = None
    if len(identities) > 1:
        raise ValueError(f"Architecture slices disagree on the install name: {path}")
    return loads, rpaths, next(iter(identities), None)


def same_binary(first, second):
    def uuids(path):
        return set(re.findall(r"(?m)^\s*uuid ([\da-fA-F-]+)$",
                              command("/usr/bin/otool", "-arch", "all", "-l", path, capture=True)))

    # macdeployqt can change install names on a library it copied already.
    # LC_UUID survives those changes, unlike byte comparisons.
    uuid = uuids(first)
    return uuid == uuids(second) if uuid else filecmp.cmp(first, second, shallow=False)


@lru_cache(maxsize=None)
def source_links(path):
    return linked_paths(path)


def install_argument(path, executable, value):
    if value.startswith("@loader_path/"):
        return path.parent / value.removeprefix("@loader_path/")
    if value.startswith("@executable_path/"):
        return executable.parent / value.removeprefix("@executable_path/")
    return Path(value) if value.startswith("/") else None


def expand_path(path, executable, rpaths, value):
    if value.startswith("@rpath/"):
        tail = value.removeprefix("@rpath/")
        return [prefix / tail for prefix in rpaths]
    candidate = install_argument(path, executable, value)
    return [candidate] if candidate is not None else []


def runpaths(path, executable, values):
    return [result for value in values
            if (result := install_argument(path, executable, value)) is not None]


def check_source_dependencies(roots, executable, trusted):
    main_paths = runpaths(executable, executable, source_links(executable)[1])
    pending = list(roots)
    seen = set()
    while pending:
        path = pending.pop().resolve()
        if path in seen:
            continue
        seen.add(path)
        loads, rpaths, _ = source_links(path)
        search = runpaths(path, executable, rpaths) + main_paths
        for value in loads:
            if value.startswith(SYSTEM_PREFIXES):
                continue
            resolved = next((item.resolve() for item in expand_path(path, executable, search, value)
                             if item.is_file()), None)
            if resolved is None:
                continue
            if not any(inside(resolved, prefix) for prefix in trusted):
                raise ValueError(f"{path} references an external library outside the given prefixes: {resolved}")
            pending.append(resolved)


def safe_bundle_files(bundle):
    for path in sorted(bundle.rglob("*")):
        if path.is_symlink():
            target = path.resolve(strict=True)
            if not inside(target, bundle):
                raise ValueError(f"Bundle contains a symlink outside the app: {path}")
        elif path.is_file():
            yield path


def locate_framework(value):
    parts = Path(value).parts
    for i, part in enumerate(parts):
        if part.endswith(".framework"):
            return Path(*parts[i:])
    return None


def mlt_paths(prefix, development):
    spec = required_file(prefix / "lib/pkgconfig/mlt-framework-7.pc")
    version = re.search(r"(?m)^Version:\s*(\S+)\s*$", spec.read_text())
    if not version or (not development and version[1] != PINNED_MLT):
        raise ValueError(f"Package deployment requires the pinned MLT {PINNED_MLT} prefix.")
    library = required_file(prefix / "lib/libmlt-7.dylib")
    if not development:
        strings = command("/usr/bin/strings", "-a", library, capture=True).splitlines()
        if not {"/PlugIns/mlt", "/Resources/mlt"}.issubset(strings):
            raise ValueError("MLT was not built with RELOCATABLE=ON. Use a pinned build, "
                             "or --development for local Homebrew QA.")
    data = prefix / "share/mlt"
    if not (data / "profiles").is_dir():
        raise ValueError(f"MLT profiles are missing: {data}")
    modules = {}
    for name in MLT_MODULES + (("rubberband",) if development else ()):
        candidates = [prefix / "lib/mlt" / f"libmlt{name}.{suffix}" for suffix in ("so", "dylib")]
        module = next((candidate for candidate in candidates if candidate.is_file()), None)
        if module is None and (name != "rubberband"):
            raise ValueError(f"Required MLT module is missing: {candidates[0]}")
        if module is not None:
            modules[module.name] = module.resolve()
    return library, modules, data


def install_pixbuf(prefix, contents, origins):
    if not prefix:
        return
    root = prefix / "lib/gdk-pixbuf-2.0"
    loaders = sorted(path for path in root.glob("*/loaders/libpixbufloader-*") if path.is_file())
    if not loaders:
        return
    query = required_file(prefix / "bin/gdk-pixbuf-query-loaders")
    known = {path.name: path.resolve() for path in loaders}
    if len(known) != len(loaders):
        raise ValueError(f"Ambiguous installed GdkPixbuf loaders in {prefix}")
    core = required_file(prefix / "lib/libgdk_pixbuf-2.0.dylib")
    imports = command("/usr/bin/nm", "-u", core, capture=True)
    relocatable = bool(re.search(r"(?m)(?:^|\s)_+NSGetExecutablePath\s*$", imports))
    loader_dir = "PlugIns/pixbuf" if relocatable else "@executable_path/../PlugIns/pixbuf"
    destination = contents / "PlugIns/pixbuf"
    destination.mkdir(parents=True)
    for name, source in known.items():
        origins[destination / name] = source
        shutil.copy2(source, destination / name)

    raw = command(query, *loaders, capture=True)
    wrote = set()
    cache = []
    for line in raw.splitlines():
        if line.startswith("#"):
            continue
        if line.startswith('"/'):
            name = line.strip('"').rsplit("/", 1)[-1]
            if name not in known:
                raise ValueError(f"Unexpected GdkPixbuf loader entry: {line}")
            line = f'"{loader_dir}/{name}"'
            wrote.add(name)
        cache.append(line)
    if wrote != set(known):
        raise ValueError("gdk-pixbuf-query-loaders did not register every bundled loader.")
    resource = contents / "Resources/pixbuf"
    resource.mkdir(parents=True)
    (resource / "loaders.cache").write_text("\n".join(cache) + "\n")


class BundleClosure:
    def __init__(self, bundle, main, original, origins, directories, trusted, sdl3):
        self.bundle, self.main, self.original = bundle, main, original
        self.origins = origins
        self.frameworks = bundle / "Contents/Frameworks"
        self.directories = directories
        self.trusted = trusted
        self.sdl3 = sdl3
        self.pending = deque()
        self.seen = set()
        self.external = {}
        self.arches = set(command("/usr/bin/lipo", "-archs", main, capture=True).split())
        self.main_runpaths = linked_paths(main)[1]
        self.source_runpaths = runpaths(original, original, source_links(original)[1])
        if not self.arches.intersection({"arm64", "x86_64"}) or not self.arches <= {"arm64", "x86_64"}:
            raise ValueError("The .app must include an arm64 or x86_64 executable.")

    def bundle_runpaths(self, path, values):
        relative = ("@loader_path/", "@executable_path/")
        expanded = runpaths(path, self.main, (value for value in values if value.startswith(relative)))
        if path != self.main:
            expanded += runpaths(self.main, self.main,
                                 (value for value in self.main_runpaths if value.startswith(relative)))
        return [p for p in expanded if inside(p.resolve(), self.bundle)]

    def copy_library(self, source):
        source = required_file(source)
        if source in self.external:
            return self.external[source]
        if not any(inside(source, prefix) for prefix in self.trusted):
            raise ValueError(f"Dependency is outside the given prefixes: {source}")
        framework = locate_framework(str(source))
        if framework:
            existing = self.frameworks / framework
            if not existing.is_file():
                raise ValueError(f"macdeployqt did not close framework dependency: {source}")
            return existing.resolve(strict=True)

        _, _, identity = source_links(source)
        name = Path(identity or source.name).name
        target = self.frameworks / name
        if os.path.lexists(target):
            existing = target.resolve(strict=True)
            if not inside(existing, self.frameworks):
                raise ValueError(f"Bundle library aliases an external file: {target}")
            known = self.origins.get(existing)
            if known != source and not same_binary(existing, source):
                raise ValueError(f"Two distinct libraries would occupy {target}: {known} and {source}")
        else:
            shutil.copy2(source, target)
        target = target.resolve(strict=True)
        self.external[source] = target
        self.origins[target] = source
        self.pending.append(target)
        return target

    def resolve(self, path, rpaths, value):
        for candidate in expand_path(path, self.main, self.bundle_runpaths(path, rpaths), value):
            if candidate.is_file() and inside(candidate.resolve(), self.bundle):
                return candidate.resolve(), True
        origin = self.origins.get(path, path)
        upstream_runpaths = runpaths(origin, self.original, source_links(origin)[1])
        for candidate in expand_path(origin, self.original, upstream_runpaths + self.source_runpaths, value):
            if candidate.is_file():
                return self.copy_library(candidate), False
        if value.startswith("@rpath/"):
            tail = value.removeprefix("@rpath/")
            bundled = self.frameworks / tail
            if bundled.is_file() and inside(bundled.resolve(), self.bundle):
                return bundled.resolve(), False
            for directory in self.directories:
                candidate = directory / tail
                if candidate.is_file():
                    return self.copy_library(candidate), False
        raise ValueError(f"{path.relative_to(self.bundle)} has an unresolved dependency: {value}")

    def process(self, path):
        arches = set(command("/usr/bin/lipo", "-archs", path, capture=True).split())
        if not self.arches <= arches:
            absent = ", ".join(sorted(self.arches - arches))
            raise ValueError(f"{path} is missing architecture(s): {absent}")
        loads, rpaths, identity = linked_paths(path)
        changes = []
        for name in loads:
            if name.startswith(SYSTEM_PREFIXES):
                continue
            target, relocated = self.resolve(path, rpaths, name)
            if not relocated or name.startswith("/"):
                changes += ["-change", name, "@loader_path/" + os.path.relpath(target, path.parent)]
        for value in rpaths:
            target = install_argument(path, self.main, value)
            if value.startswith("/") or not target or not inside(target.resolve(), self.bundle):
                changes += ["-delete_rpath", value]
        if identity and inside(path, self.frameworks):
            deployed_id = "@rpath/" + path.relative_to(self.frameworks).as_posix()
            if identity != deployed_id and (path.parent == self.frameworks or identity.startswith("/")):
                changes += ["-id", deployed_id]
        if changes:
            path.chmod(path.stat().st_mode | 0o200)
            command("/usr/bin/install_name_tool", *changes, path)
        if re.match(r"^libSDL2[-.]", path.name):
            source = self.origins.get(path, path)
            if "libSDL3.dylib" in command("/usr/bin/strings", "-a", source, capture=True).splitlines():
                if not self.sdl3:
                    raise ValueError("SDL2-compat needs libSDL3.dylib. Install SDL3 or supply --sdl3.")
                target = self.copy_library(self.sdl3)
                alias = path.parent / "libSDL3.dylib"
                if not os.path.lexists(alias):
                    alias.symlink_to(os.path.relpath(target, alias.parent))
                elif alias.resolve() != target:
                    raise ValueError(f"SDL2-compat's loader resolves a different SDL3: {alias}")

    def finish(self):
        self.pending.extend(path for path in safe_bundle_files(self.bundle) if is_macho(path))
        while self.pending:
            path = self.pending.popleft()
            if path not in self.seen:
                self.process(path)
                self.seen.add(path)
        binaries = sorted(path for path in safe_bundle_files(self.bundle) if is_macho(path))
        for path in binaries:
            loads, rpaths, identity = linked_paths(path)
            if identity and not identity.startswith(("@rpath/", "@loader_path/", "@executable_path/")):
                raise ValueError(f"External install name remains in {path}: {identity}")
            for value in rpaths:
                target = install_argument(path, self.main, value)
                if value.startswith("/") or not target or not inside(target.resolve(), self.bundle):
                    raise ValueError(f"External run path remains in {path}: {value}")
            search = self.bundle_runpaths(path, rpaths)
            for name in loads:
                if name.startswith(SYSTEM_PREFIXES):
                    continue
                if name.startswith("/") or not any(
                        file.is_file() and inside(file.resolve(), self.bundle)
                        for file in expand_path(path, self.main, search, name)):
                    raise ValueError(f"Bundled dependency cannot resolve: {path}: {name}")
        return binaries


def executable_in(bundle):
    contents = bundle / "Contents"
    with (contents / "Info.plist").open("rb") as plist:
        name = plistlib.load(plist)["CFBundleExecutable"]
    if not isinstance(name, str) or not name or Path(name).name != name or name in {".", ".."}:
        raise ValueError("Info.plist does not name a bundle executable.")
    binary = required_file(contents / "MacOS" / name)
    if not inside(binary, contents) or not is_macho(binary) or not os.access(binary, os.X_OK):
        raise ValueError(f"Invalid app bundle executable: {binary}")
    return binary


def ad_hoc_signature(bundle, binaries):
    for binary in sorted(binaries, key=lambda path: len(path.parts), reverse=True):
        command("/usr/bin/codesign", "--force", "--sign", "-", binary)
    frameworks = set(directory for binary in binaries for directory in binary.parents
                     if inside(directory, bundle) and directory.suffix == ".framework")
    for framework in sorted(frameworks, key=lambda path: len(path.parts), reverse=True):
        command("/usr/bin/codesign", "--force", "--sign", "-", framework)
    command("/usr/bin/codesign", "--force", "--sign", "-", bundle)
    command("/usr/bin/codesign", "--verify", "--deep", "--strict", bundle)


def main():
    repo = Path(sys.argv[1]).resolve()
    parser = argparse.ArgumentParser(prog="package-qt.sh")
    parser.add_argument("--development", action="store_true", help="allow Homebrew MLT for local QA")
    parser.add_argument("--macdeployqt", type=Path)
    parser.add_argument("--brew-prefix", type=Path)
    parser.add_argument("--library-dir", type=Path, action="append", default=[])
    parser.add_argument("--sdl3", type=Path)
    parser.add_argument("--pixbuf-prefix", type=Path)
    parser.add_argument("--qml-import", type=Path, action="append", default=[])
    parser.add_argument("source", type=Path, metavar="BUILT.app")
    parser.add_argument("destination", type=Path, metavar="OUTPUT.app")
    parser.add_argument("mlt", type=Path, metavar="MLT_PREFIX")
    args = parser.parse_args(sys.argv[2:])

    source = args.source.resolve(strict=True)
    destination = args.destination.parent.resolve(strict=True) / args.destination.name
    if source.suffix != ".app" or destination.suffix != ".app" or inside(destination, source):
        raise ValueError("Choose a built .app and a new .app destination outside that bundle.")
    if os.path.lexists(destination):
        raise ValueError(f"Output already exists: {destination}")
    original = executable_in(source)
    brew = args.brew_prefix
    if brew is None and shutil.which("brew"):
        brew = Path(command("brew", "--prefix", capture=True).strip())
    qt = args.macdeployqt
    if qt is None and brew is not None:
        for name in ("bin/macdeployqt", "libexec/macdeployqt"):
            candidate = brew / "opt/qtbase" / name
            if candidate.is_file():
                qt = candidate
                break
    if qt is None:
        qt = shutil.which("macdeployqt")
    if not qt:
        raise ValueError("Set --macdeployqt to the deployment tool from the build's Qt prefix.")
    qt = required_file(Path(qt))
    mlt = args.mlt.resolve(strict=True)
    core, modules, media_data = mlt_paths(mlt, args.development)
    dirs = [directory.resolve(strict=True) for directory in args.library_dir]
    prefixes = [qt.parent.parent.resolve(), mlt, *dirs]
    if brew:
        brew = brew.resolve(strict=True)
        prefixes.append(brew)
        dirs.append(brew / "lib")
    pixbuf = args.pixbuf_prefix or (brew / "opt/gdk-pixbuf" if brew else None)
    sdl3 = args.sdl3 or (brew / "opt/sdl3/lib/libSDL3.dylib" if brew else None)
    if args.sdl3:
        required_file(args.sdl3)
    if args.pixbuf_prefix and not args.pixbuf_prefix.is_dir():
        raise ValueError(f"Invalid GdkPixbuf prefix: {args.pixbuf_prefix}")
    sdl3 = sdl3.resolve(strict=True) if sdl3 and sdl3.is_file() else None
    if sdl3 and args.sdl3:
        prefixes.append(sdl3.parent)
    if pixbuf and pixbuf.is_dir():
        prefixes.append(pixbuf.resolve())
    dirs += [qt.parent.parent / "lib", mlt / "lib"]
    qml_imports = [path.resolve(strict=True) for path in args.qml_import]
    if brew:
        for path in (brew / "share/qt/qml", brew / "lib/qt/qml", brew / "qml"):
            if (path / "QtQuick").is_dir() and path not in qml_imports:
                qml_imports.append(path)
    check_source_dependencies([original, core, *modules.values()], original, [source, *prefixes])
    deploy_env = {key: value for key, value in os.environ.items()
                  if not key.startswith("DYLD_") and key not in {
                      "QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH",
                  }}

    with tempfile.TemporaryDirectory(prefix=".editroom-package-", dir=destination.parent) as staging:
        bundle = Path(staging) / destination.name
        command("/usr/bin/ditto", source, bundle)
        command(qt, bundle, f"-qmldir={repo / 'qt/qml'}", "-no-codesign", "-no-strip",
                *(f"-libpath={directory}" for directory in dirs),
                *(f"-qmlimport={path}" for path in qml_imports), env=deploy_env)
        app = executable_in(bundle)
        contents = bundle / "Contents"
        if not (contents / "PlugIns/platforms/libqcocoa.dylib").is_file():
            raise ValueError("The Cocoa Qt platform plugin was not deployed.")
        if not (contents / "PlugIns/imageformats/libqjpeg.dylib").is_file():
            raise ValueError("The JPEG Qt image plugin was not deployed.")
        directory = contents / "PlugIns/mlt"
        directory.mkdir(parents=True)
        data = contents / "Resources/mlt"
        shutil.copytree(media_data, data)
        origins = {app: original}
        for name, media in modules.items():
            target = directory / name
            shutil.copy2(media, target)
            origins[target] = media
        install_pixbuf(pixbuf, contents, origins)
        closure = BundleClosure(bundle, app, original, origins, dirs, prefixes, sdl3)
        closure.frameworks.mkdir(exist_ok=True)
        bundled_core = closure.copy_library(core)
        binaries = closure.finish()
        frameworks = contents / "Frameworks"
        mlt_libraries = [path for path in binaries if inside(path, frameworks)
                         and re.fullmatch(r"libmlt-7(?:\.[\d.]+)?\.dylib", path.name)]
        if mlt_libraries != [bundled_core]:
            raise ValueError("More than one MLT runtime was staged. Build and package against the same prefix.")
        # Darwin arm64 validates code signatures even for local executables.
        # An ad-hoc signature supports local execution without a signing identity.
        ad_hoc_signature(bundle, binaries)
        if os.path.lexists(destination):
            raise ValueError(f"Output appeared during staging: {destination}")
        bundle.rename(destination)
    kind = "Homebrew development" if args.development else "pinned MLT"
    print(f"Checked Mach-O dependencies for the {kind} bundle: {destination} ({len(binaries)} files)")
    print("Locally ad-hoc signed. Developer ID signing, notarization, and distribution licensing are separate.")


try:
    main()
except (KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
    sys.exit(f"package-qt.sh: {error}")
PY
