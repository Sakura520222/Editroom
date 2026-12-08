"""Compile Codable storage/decoders extracted from the unchanged Swift baseline.

No media, UI, graphics or editing algorithms are substituted. The generated Swift
program runs Foundation JSONDecoder/JSONEncoder, including UUID-keyed dictionaries.
Requires Python 3 and Swift (macOS CI); C++ compatibility tests run without Swift.
"""
import argparse
import pathlib
import re
import subprocess
import sys


def block(text, start):
    opening = text.index("{", start)
    depth = 1
    cursor = opening + 1
    # Baseline declarations have no braces in string literals. Discard comments
    # first so examples in comments cannot change declaration boundaries.
    while depth:
        depth += (text[cursor] == "{") - (text[cursor] == "}")
        cursor += 1
    return text[start:cursor]


def stored_type(source, name):
    match = re.search(r"^\s*(?:struct|enum) " + name + r"\b", source, re.M)
    if not match:
        raise ValueError("Missing baseline type: " + name)
    original = block(source, match.start())
    header, body = original.split("{", 1)
    lines = body.rsplit("}", 1)[0].splitlines()
    kept = []
    cursor = 0
    while cursor < len(lines):
        line = lines[cursor]
        stripped = line.strip()
        if not stripped:
            cursor += 1
            continue
        chunk = [line]
        depth = line.count("{") - line.count("}")
        while depth > 0:
            cursor += 1
            chunk.append(lines[cursor])
            depth += lines[cursor].count("{") - lines[cursor].count("}")
        if stripped.startswith(("enum ", "struct ")):
            nested_name = stripped.split()[1].rstrip(":")
            kept.append(stored_type("\n".join(chunk).strip(), nested_name))
        elif stripped.startswith("case "):
            kept.append(line)
        elif stripped.startswith(("var ", "let ", "static let ")) and "{" not in line:
            kept.append(line)
        elif stripped.startswith("init("):
            kept.extend(chunk)
        cursor += 1
    # Identifiable and CaseIterable do not influence Codable; computed id fields
    # are deliberately not extracted. Hashable/Equatable validate nested types.
    header = re.sub(r"Identifiable,\s*|,\s*Identifiable", "", header)
    return header + "{\n" + "\n".join(kept) + "\n}\n"


def generate(root):
    def read(path):
        text = (root / path).read_text(encoding="utf-8")
        return re.sub(r"//[^\n]*", "", text)

    project = read("Editroom/Model/Project.swift")
    result = ["import Foundation\n"]
    for name in ("RGBA", "TrackKind", "Track", "ClipKind", "TextStyle", "TextOutline",
                 "TextShadow", "FadeCurve", "TransitionKind", "Transition", "ReverseSource",
                 "ClipMask", "HueSaturation", "LevelsAdjust", "VoiceIsolation", "ChromaKey",
                 "ClipTransform", "MediaKind", "MediaAsset", "Clip", "Marker", "Project"):
        result.append(stored_type(project, name))
    for path, names in (
        ("Editroom/Model/ZoomMove.swift", ("ZoomMove", "AxisMove")),
        ("Editroom/Model/SpeedRamp.swift", ("SpeedRamp",)),
        ("Editroom/Model/ColorGrade.swift", ("ColorGrade", "WheelPoint")),
        ("Editroom/Model/Captions.swift", ("CaptionTrack", "CaptionStyle", "CaptionFix")),
        ("Editroom/Model/MediaFolders.swift", ("MediaFolder",)),
        ("Editroom/Model/EditorModel.swift", ("SavedDocument",)),
    ):
        source = read(path)
        result.extend(stored_type(source, name) for name in names)
        if "ColorGrade.swift" in path:
            start = source.index("    init(from decoder:")
            result.append("extension ColorGrade {\n" + block(source, start) + "\n}\n")
    history = read("Editroom/Magic/MagicHistory.swift")
    result.append("enum MagicHistory {\n" + stored_type(history, "Entry") + "}\n")
    result.append(r'''
let args = CommandLine.arguments
guard args.count == 3 else { fatalError("usage: reference input output") }
let document = try JSONDecoder().decode(SavedDocument.self, from: Data(contentsOf: URL(fileURLWithPath: args[1])))
guard document.version == 1 else { fatalError("unsupported version") }
let encoder = JSONEncoder()
encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
try encoder.encode(document).write(to: URL(fileURLWithPath: args[2]))
print("Swift baseline Codable decoded and encoded: \(args[1])")
''')
    return "\n".join(result)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, required=True)
    parser.add_argument("--runner", type=pathlib.Path, required=True)
    parser.add_argument("--swiftc", required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    source = args.work / "main.swift"
    source.write_text(generate(args.root), encoding="utf-8")
    executable = args.work / "swift-project-reference"
    command = [args.swiftc, str(source), "-o", str(executable)]
    if sys.platform == "darwin":
        # Direct Xcode toolchain paths do not always discover the selected SDK.
        sdk = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
        command.extend(["-sdk", sdk])
    subprocess.run(command, check=True)
    subprocess.run([sys.executable, str(args.root / "tests/project_compatibility.py"),
                    "--runner", str(args.runner), "--case", "interop",
                    "--swift-reference", str(executable)], check=True)


if __name__ == "__main__":
    main()
