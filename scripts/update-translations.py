#!/usr/bin/env python3
"""用已审阅的中文词汇表补全 lupdate 生成的 Qt 翻译目录。"""

import argparse
import collections
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
TOKENS = re.compile(r"%L?\d+|%n|\*\.[a-zA-Z0-9]+")
ENGLISH_PLURALS = {
    "Imported %n media file(s)": ("Imported %n media file", "Imported %n media files"),
    "%n timeline clip(s) will also be removed.": (
        "%n timeline clip will also be removed.", "%n timeline clips will also be removed."),
}


def main():
    # Windows CI may use CP1252 even though catalogs and diagnostic text are UTF-8.
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="仅检查目录，不写入")
    args = parser.parse_args()
    vocabulary = {}
    for line in (ROOT / "qt/i18n/zh_CN.tsv").read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        source, translated = line.split("\t", 1)
        if source in vocabulary:
            raise ValueError(f"重复源文案：{source}")
        vocabulary[source] = translated
    count = 0
    for language in ("zh_CN", "en_US"):
        path = ROOT / f"qt/i18n/editroom_{language}.ts"
        tree = ET.parse(path)
        for message in tree.findall(".//message"):
            source = message.findtext("source")
            expected = source if language == "en_US" else vocabulary[source]
            translation = message.find("translation")
            if translation is None:
                translation = ET.SubElement(message, "translation")
            plural = message.get("numerus") == "yes"
            forms = 2 if plural and language == "en_US" else 1
            expected_forms = ENGLISH_PLURALS[source] if plural and language == "en_US" else (expected,) * forms
            if args.check:
                values = translation.findall("numerusform") if plural else [translation]
                assert len(values) == forms and not translation.get("type"), source
                for value, expected_form in zip(values, expected_forms):
                    assert value.text == expected_form, (language, source)
                    assert collections.Counter(TOKENS.findall(value.text)) == collections.Counter(TOKENS.findall(source)), source
            else:
                translation.clear()
                if plural:
                    for expected_form in expected_forms:
                        ET.SubElement(translation, "numerusform").text = expected_form
                else:
                    translation.text = expected
            count += 1
        if not args.check:
            ET.indent(tree, space="    ")
            body = ET.tostring(tree.getroot(), encoding="unicode", short_empty_elements=False)
            path.write_text('<?xml version="1.0" encoding="utf-8"?>\n<!DOCTYPE TS>\n' + body + "\n", encoding="utf-8")
    print(f"翻译目录检查通过：{count} 条；占位符、文件过滤器及复数形式完整。")


if __name__ == "__main__":
    main()
