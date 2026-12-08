"""CONSTRUCTED Codable fixtures; these are NOT exports from the Swift GUI.

The optional reference is compiled from baseline Swift stored declarations and
decoders. No Swift result is claimed unless that executable actually succeeds.
Path cases test offline drive/share fallback, not a mounted disk or SMB server.
"""
import argparse
import json
import os
import pathlib
import subprocess
import tempfile


def uid(n):
    return f"00000000-0000-4000-8000-{n:012d}"


def fixture(rich):
    color = dict(r=0.16, g=0.16, b=0.2, a=1)
    text = dict(string="中文 title", fontName="Helvetica", bold=True,
                size=110, color=dict(r=1, g=1, b=1, a=1), x=0.5, y=0.5)
    clip = dict(id=uid(3), trackID=uid(1), kind="solid", start=0,
                duration=4, sourceStart=0, speed=1, fadeIn=0.25, fadeOut=0.5,
                gainDB=0, color=color, text=text)
    project = dict(width=1920, height=1080, fps=30, settingsLocked=False,
                   videoTracks=[dict(id=uid(1), kind="video")],
                   audioTracks=[dict(id=uid(2), kind="audio")], clips=[clip], assets=[])
    if rich:
        project.update(hdr=True, settingsLocked=True, exportName="交付",
                       exportDir="/offline/export", inPoint=0.5, outPoint=3.5,
                       markers=[dict(id=uid(4), time=1.25, name="切点", tint="purple")],
                       magicHistory=[dict(text="保留提示", tab="edit", date=12345.25)],
                       captions=dict(hidden=False, style=dict(size=56, y=0.75)),
                       captionFixes=[uid(5), [dict(start=0.25, text="修正", merged=True)]],
                       folders=[dict(id=uid(6), path="/editroom-offline/media", bookmark="AQID")],
                       hiddenMedia=["/editroom-offline/media/hidden.mov"])
        project["audioTracks"][0].update(gainDB=-3, solo=True, locked=True,
                                          duckUnder=uid(2), duckDB=-18)
        clip.update(fadeInCurve="easeIn", fadeOutCurve="smooth",
                    grade=dict(exposure=0.5, saturation=12),
                    transform=dict(scale=1.5, x=0.1, y=-0.1,
                                   zoom=dict(mode="inOut", p1=0, p2=1, p3=3, p4=4, smooth=True)),
                    mask=dict(on=True, x=0.5, y=0.5, width=0.6, height=0.6,
                              rotation=5, feather=2, corners=15, keepOutside=False, shadow=20))
        project["assets"] = [dict(id=uid(5), path="/editroom-offline/media/素材.mov",
                                  name="素材.mov", kind="video", duration=8, width=1920,
                                  height=1080, fps=30, hasAudio=True,
                                  playablePath="/editroom-offline/playable.mov", bookmark="AQID")]
    return dict(version=1, project=project)


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def run(program, source, output):
    subprocess.run([str(program), str(source), str(output)], check=True, timeout=45)
    return read(output)


def subset(expected, actual, location="document"):
    """Check every provided field; serializers may materialize default fields."""
    if isinstance(expected, dict):
        assert isinstance(actual, dict), location
        for key, value in expected.items():
            assert key in actual, f"{location}.{key}: missing"
            subset(value, actual[key], location + "." + key)
    elif isinstance(expected, list):
        assert len(expected) == len(actual), location
        for i, value in enumerate(expected):
            subset(value, actual[i], f"{location}[{i}]")
    elif isinstance(expected, (int, float)) and not isinstance(expected, bool):
        assert abs(expected - actual) < 1e-9, (location, expected, actual)
    else:
        assert expected == actual, (location, expected, actual)


def interop(args, directory):
    for rich, suffix in ((False, "cutplay"), (True, "room")):
        original = fixture(rich)
        source = directory / ("constructed." + suffix)
        output = directory / ("qt." + suffix)
        write(source, original)
        saved = run(args.runner, source, output)
        subset(original, saved)
        assert saved["project"]["videoTracks"][0]["duckDB"] == -12
        reopened = run(args.runner, output, directory / ("reopened." + suffix))
        subset(saved, reopened)
        if args.swift_reference:
            # Swift -> Qt -> Swift: compare fully decoded/defaulted Swift fields.
            swift_source = directory / ("swift." + suffix)
            baseline = run(args.swift_reference, source, swift_source)
            qt_from_swift = directory / ("qt-from-swift." + suffix)
            run(args.runner, swift_source, qt_from_swift)
            final = run(args.swift_reference, qt_from_swift, directory / ("final." + suffix))
            subset(baseline, final)
            # Independently decode the direct Qt save with Foundation Codable.
            decoded = run(args.swift_reference, output, directory / ("swift-from-qt." + suffix))
            subset(baseline, decoded)
        print(f"PASS constructed .{suffix}: all supplied fields, defaults, Qt save/reopen"
              + (", Swift -> Qt -> Swift and Qt -> Swift" if args.swift_reference else " (Swift not run)"))


def relocation(args, directory):
    document = fixture(False)
    media = directory / "素材.bin"
    media.write_bytes(b"path-resolution-only; not a media decode fixture")
    paths = {"drive": "Z:/editroom-offline/素材.bin",
             "unc": "//editroom-offline.invalid/share/素材.bin",
             "relative": "素材.bin", "optional": "missing.bin"}
    original_path = paths[args.case]
    asset = dict(id=uid(5), path=original_path, name="素材.bin", kind="image",
                 duration=0, width=160, height=90, fps=0, hasAudio=False)
    if args.case in ("drive", "unc"):
        asset["relativePath"] = "素材.bin"
    document["project"]["assets"] = [asset]
    source = directory / "moved.room"
    output = directory / "saved.cutplay"
    write(source, document)
    saved = run(args.runner, source, output)
    result = saved["project"]["assets"][0]
    if args.case == "optional":
        assert result["path"] == original_path
        assert not any(key in result for key in ("bookmark", "playablePath"))
        assert "hdr" not in saved["project"]
    else:
        assert os.path.normcase(os.path.normpath(result["path"])) == os.path.normcase(str(media)), result
        assert result["relativePath"] == "素材.bin", result
    reopened = run(args.runner, output, directory / "again.room")
    subset(saved, reopened)
    # A missing target remains offline, instead of silently pointing elsewhere.
    media.unlink()
    write(source, document)
    offline = run(args.runner, source, output)["project"]["assets"][0]
    assert offline["path"] == original_path, offline
    print(f"PASS relocation {args.case}: present/missing fallback + save/reopen")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=pathlib.Path, required=True)
    parser.add_argument("--case", choices=("interop", "drive", "unc", "relative", "optional"), required=True)
    parser.add_argument("--swift-reference", type=pathlib.Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="editroom-project-") as temporary:
        directory = pathlib.Path(temporary).resolve()
        (interop if args.case == "interop" else relocation)(args, directory)


if __name__ == "__main__":
    main()
