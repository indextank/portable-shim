#!/usr/bin/env python3
r"""Find (and extract) files inside an Electron `app.asar` by content.

A packaged Electron application is a single `resources/app.asar` blob: an 8-byte
size pickle, a JSON header listing every file with a byte offset, then the file
contents. `strings` on the blob is useless and extracting 300+ MB to grep it is
slow, so this walks the header once, maps byte offsets back to the owning file
name, and only then extracts the files that matter.

Usage:
    # which files contain a string (repeatable, plain bytes - case sensitive)
    python asar-grep.py <app.asar> <out-dir> "app-update.yml" "setFeedURL"

    # prints "<relative path>\t['matched patterns']" and also writes each match
    # to <out-dir>\<path with / replaced by __> for further reading

Notes:
  * offsets in the header are JSON strings in some builds ("offset":"123"), so
    they are parsed as text, not numbers;
  * entries flagged "unpacked": true live in `app.asar.unpacked`, not in the
    blob, and are skipped;
  * a match is attributed to the file whose [offset, offset+size) range
    contains it, so a string in an inter-file gap is reported to nobody.

This is a read-only diagnostic helper used to answer questions like "which file
implements the update check" or "where is the update pill rendered".
"""

import bisect
import json
import mmap
import os
import struct
import sys


def read_header(asar):
    with open(asar, "rb") as f:
        head = f.read(16)
        # a=4, header picket size, header buffer size, JSON length
        _a, header_size, _c, json_len = struct.unpack("<IIII", head)
        raw = f.read(json_len)
    return json.loads(raw.decode("utf-8", "replace")), 8 + header_size


def collect_entries(header, base):
    entries = []

    def walk(node, prefix):
        for name, value in node.get("files", {}).items():
            path = prefix + "/" + name if prefix else name
            if "files" in value:
                walk(value, path)
                continue
            if value.get("unpacked"):
                continue
            offset = str(value.get("offset", ""))
            size = str(value.get("size", ""))
            if offset.isdigit() and size.isdigit():
                entries.append((base + int(offset), int(size), path))

    walk(header, "")
    entries.sort()
    return entries


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2

    asar = argv[1]
    outdir = argv[2]
    patterns = [p.encode() for p in argv[3:]]
    if not patterns:
        print("no patterns given")
        return 2

    header, base = read_header(asar)
    entries = collect_entries(header, base)
    starts = [e[0] for e in entries]

    def owner(offset):
        i = bisect.bisect_right(starts, offset) - 1
        if i < 0:
            return None
        start, size, path = entries[i]
        return path if offset < start + size else None

    found = {}
    with open(asar, "rb") as f:
        blob = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            for pattern in patterns:
                pos = 0
                while True:
                    pos = blob.find(pattern, pos)
                    if pos < 0:
                        break
                    path = owner(pos)
                    if path:
                        found.setdefault(path, set()).add(pattern.decode("utf-8", "replace"))
                    pos += 1
        finally:
            blob.close()

    for path in sorted(found):
        print("%s\t%s" % (path, sorted(found[path])))

    os.makedirs(outdir, exist_ok=True)
    index = {p: (s, z) for s, z, p in entries}
    for path in found:
        start, size = index[path]
        with open(asar, "rb") as f:
            f.seek(start)
            data = f.read(size)
        with open(os.path.join(outdir, path.replace("/", "__")), "wb") as g:
            g.write(data)

    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
