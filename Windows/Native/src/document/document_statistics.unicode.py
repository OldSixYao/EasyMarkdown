"""Regenerate the Unicode 17.0.0 table from the released UCD text files."""

import hashlib
from pathlib import Path
import sys


VERSION = "17.0.0"
FILES = {
    "GraphemeBreakProperty.txt": "d6b51d1d2ae5c33b451b7ed994b48f1f4dc62b2272a5831e7fd418514a6bae89",
    "DerivedCoreProperties.txt": "24c7fed1195c482faaefd5c1e7eb821c5ee1fb6de07ecdbaa64b56a99da22c08",
    "emoji-data.txt": "2cb2bb9455cda83e8481541ecf5b6dfda66a3bb89efa3fa7c5297eccf607b72b",
    "PropList.txt": "130dcddcaadaf071008bdfce1e7743e04fdfbc910886f017d9f9ac931d8c64dd",
}
GCB = ("Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend",
       "SpacingMark", "L", "V", "T", "LV", "LVT")
INDIC = ("None", "Consonant", "Extend", "Linker")


def records(directory, filename):
    data = (directory / filename).read_bytes()
    if hashlib.sha256(data).hexdigest() != FILES[filename]:
        raise ValueError(f"Expected the published Unicode {VERSION} file {filename}")
    for raw in data.decode("utf-8").splitlines():
        line = raw.partition("#")[0].strip()
        if line:
            codepoints, *properties = (field.strip() for field in line.split(";"))
            start, _, end = codepoints.partition("..")
            yield int(start, 16), int(end or start, 16), properties


def generate(directory):
    properties = bytearray(0x110000)
    for start, end, (kind,) in records(directory, "GraphemeBreakProperty.txt"):
        if kind not in ("LV", "LVT"):  # The two Hangul syllable classes alternate arithmetically.
            properties[start:end + 1] = bytes([GCB.index(kind)]) * (end - start + 1)
    inputs = [("DerivedCoreProperties.txt", "InCB"), ("emoji-data.txt", "Extended_Pictographic"),
              ("PropList.txt", "White_Space")]
    for filename, key in inputs:
        for start, end, values in records(directory, filename):
            if values[0] != key:
                continue
            bits = INDIC.index(values[1]) << 4 if key == "InCB" else 0x40 if key == "Extended_Pictographic" else 0x80
            for codepoint in range(start, end + 1):
                properties[codepoint] |= bits

    print(f"// Generated from Unicode {VERSION} UCD by document_statistics.unicode.py.")
    print("// Copyright (c) Unicode, Inc. See document_statistics.unicode-license.txt.")
    print("constexpr PropertyRange unicode_properties[]{")
    start = 0
    row = []
    for end in range(1, len(properties) + 1):
        bits = properties[start]
        if end < len(properties) and properties[end] == bits:
            continue
        if bits and end > 0x80:
            row.append(f"{{0x{max(start, 0x80):04X}, 0x{end - 1:04X}, 0x{bits:02X}}},")
        if len(row) == 2:
            print("    " + " ".join(row))
            row.clear()
        start = end
    if row:
        print("    " + " ".join(row))
    print("};")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(__file__).name} UCD_FLAT_DIRECTORY > document_statistics.unicode.inc")
    generate(Path(sys.argv[1]))
