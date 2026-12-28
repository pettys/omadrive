#!/usr/bin/env python3
"""Rewrites src/i18n/en.json from the qsTr()/tr() calls in src/.

Every translated literal becomes a key mapping to itself; a call that passes a
count (three arguments) gets its English "one" and "other" forms. The catalog
tests check the result, so run this after adding or changing a string.
"""
import json
import pathlib
import re

SRC = pathlib.Path(__file__).resolve().parent.parent / "src"
CALL = re.compile(r"\b(qsTr|tr)\s*\(\s*(\"(?:[^\"\\]|\\.)*\"|'(?:[^'\\]|\\.)*')((?:\s*\"(?:[^\"\\]|\\.)*\")*)")


def unescape(text):
    return text.encode("utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")


def counted(code, start):
    depth = commas = 0
    for ch in code[start:start + 400]:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            if depth == 0:
                break
            depth -= 1
        elif ch == "," and depth == 0:
            commas += 1
    return commas >= 2


found = {}
for path in sorted([*SRC.glob("*.qml"), *SRC.glob("*.cpp"), *SRC.glob("*.h")]):
    if path.stem == "translator":  # the shared Translator only names strings in its comments
        continue
    code = path.read_text()
    for m in CALL.finditer(code):
        text = unescape(m.group(2)[1:-1])
        for extra in re.findall(r"\"((?:[^\"\\]|\\.)*)\"", m.group(3) or ""):
            text += unescape(extra)
        found[text] = found.get(text, False) or counted(code, m.end())

catalog = {}
for text in sorted(found):
    if found[text]:
        one = (text.replace("%Ln files and folders", "%Ln file or folder").replace("%Ln files", "%Ln file")
                   .replace("%Ln local files", "%Ln local file").replace("%Ln matches", "%Ln match")
                   .replace("%Ln accounts", "%Ln account").replace("%Ln conflicts", "%Ln conflict")
                   .replace("%Ln photos", "%Ln photo"))
        catalog[text] = {"one": one, "other": text}
    else:
        catalog[text] = text
(SRC / "i18n" / "en.json").write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + "\n")
print(f"{len(catalog)} strings")
