#!/usr/bin/env python3
"""Rebuilds the hashed word table inside NetplayNameFilter.cpp.

    python3 make_name_filter.py <path to the readable master list> [path to NetplayNameFilter.cpp]

The readable master list is kept outside the repository on purpose (the
repository and the program hold only hashes, never the words). Its format,
one entry per line, lower-case letters a-z only, "#" starts a comment:

    A <word>    blocked anywhere in a name
    B <word>    blocked only as a whole word (the whole name, or a piece set
                off by a capital letter or a digit); list plurals separately
    X <word>    exception: an ordinary word that would otherwise be blocked,
                compared with the name as typed, as a whole word

To add a word: add a line to the master list, run this tool, then run
Tests/run_name_filter_tests.sh with NAME_FILTER_MASTER_LIST set to the
master list. Nothing readable from the list is printed or written.

The hashing here must stay in step with NetplayNameFilter.cpp (Hash,
SoundAlike and the run-length form); the tests catch a mismatch, because
they feed every listed word to the compiled check.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BEGIN = "// BEGIN GENERATED TABLE (Tools/make_name_filter.py)"
END = "// END GENERATED TABLE"
KINDS = {"A": 0, "B": 1, "X": 2}
MAX_RUNS = 16  # one bit per letter group in the 16-bit "doubled" mask


def fnv(text):
    """64-bit FNV-1a over a fixed prefix and the text (same as Hash in the .cpp)."""
    h = 0xCBF29CE484222325
    for byte in b"np-name/1:" + text.encode("ascii"):
        h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def sound_alike(word):
    """ph reads as f, ck as k. (The final z for s is only undone in names.)"""
    return word.replace("ph", "f").replace("ck", "k")


def runs(word):
    """Squeezes repeated letters: returns the letters once each and a mask of the doubled ones."""
    letters, mask = "", 0
    i = 0
    while i < len(word):
        j = i
        while j < len(word) and word[j] == word[i]:
            j += 1
        if j - i > 2:
            raise ValueError("a listed word has a letter three times in a row")
        if j - i == 2:
            mask |= 1 << len(letters)
        letters += word[i]
        i = j
    if len(letters) > MAX_RUNS:
        raise ValueError("a listed word is too long (more than %d letter groups)" % MAX_RUNS)
    return letters, mask


def read_list(path):
    entries = set()
    counts = {"A": 0, "B": 0, "X": 0}
    with open(path, "r", encoding="ascii") as f:
        for number, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            m = re.match(r"^([ABX])\s+([a-z]+)$", line)
            if not m:
                # The line itself is not echoed: it may hold a word from the list
                raise ValueError("line %d: expected 'A word', 'B word' or 'X word' in lower-case letters" % number)
            marker, word = m.group(1), m.group(2)
            if len(word) < 3:
                raise ValueError("line %d: words need at least 3 letters" % number)
            counts[marker] += 1
            if marker == "X":
                entries.add((fnv(word), 0, KINDS[marker]))
                continue
            for form in {word, sound_alike(word)}:
                letters, mask = runs(form)
                entries.add((fnv(letters), mask, KINDS[marker]))
    return sorted(entries), counts


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    target = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "..", "NetplayNameFilter.cpp")
    try:
        entries, counts = read_list(sys.argv[1])
    except ValueError as e:
        sys.exit("make_name_filter: " + str(e))
    lines = [BEGIN,
             "// %d words blocked anywhere, %d blocked as a whole word, %d exceptions." % (counts["A"], counts["B"], counts["X"]),
             "const Entry g_Table[] = {"]
    lines += ["    {0x%016XULL, 0x%04X, %d}," % e for e in entries]
    lines += ["};", END]
    with open(target, "r", encoding="utf-8", newline="") as f:
        source = f.read()
    start, end = source.find(BEGIN), source.find(END)
    if start < 0 or end < start:
        sys.exit("make_name_filter: the table markers are missing in " + target)
    newline = "\r\n" if "\r\n" in source else "\n"
    source = source[:start] + newline.join(lines) + source[end + len(END):]
    with open(target, "w", encoding="utf-8", newline="") as f:
        f.write(source)
    print("%s: %d table entries (%d anywhere, %d whole word, %d exceptions)" %
          (os.path.basename(target), len(entries), counts["A"], counts["B"], counts["X"]))


if __name__ == "__main__":
    main()
