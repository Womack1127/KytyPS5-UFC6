#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of forkread.py: the made-up logs in testdata against their expected output, then lines cut, wrapped and damaged."""
import importlib.util
import os
import random
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("forkread", os.path.join(HERE, "forkread.py"))
forkread = importlib.util.module_from_spec(spec)
sys.dont_write_bytecode = True
spec.loader.exec_module(forkread)


def run(*args, data=None):
    done = subprocess.run([sys.executable, "-I", os.path.join(HERE, "forkread.py"), *args], input=data, capture_output=True)
    assert not done.stderr, done.stderr.decode()
    return done.returncode, done.stdout.decode("utf-8").replace("\r\n", "\n")


def only(text):
    found = [line for _, _, line, _ in forkread.find(text)]
    assert len(found) == 1, text
    return found[0]


for name in ("paste", "old-build"):
    code, out = run(os.path.join(HERE, "testdata", name + ".txt"))
    want = open(os.path.join(HERE, "testdata", name + ".expected.txt"), encoding="utf-8").read()
    assert code == 0 and out == want, f"{name}: the output is not {name}.expected.txt"

text = open(os.path.join(HERE, "testdata", "paste.txt"), encoding="utf-8").read()
line = next(x for x in text.splitlines() if x.startswith("fork-runs: ") and x.endswith("| end"))
whole = only(line)
# Read once more by hand, without the reader's own functions.
number = lambda name: int(re.search(rf" {name}=(\d+)", line).group(1))
assert whole["draws"] == number("draws") == number("gpu-thread") + number("workers-kept")
assert whole["ends"]["dispatch"] == tuple(int(x) for x in re.search(r" dispatch=(\d+)/(\d+)", line).groups())

# With the word that KYTY_FORK_TAIL_FIX=0 puts in front of the end: the same numbers.
assert only(line[:-len("| end")] + "| tail-fix=0 | end") == whole

# Cut anywhere: never read as a whole line, never wrong numbers.
for at in range(len("fork-runs: s="), len(line)):
    got = only(line[:at])
    assert got is None or got == whole, at
# Wrapped at any place, with and without the space, quoted or not: the same numbers.
for at in range(len("fork-runs: s="), len(line)):
    for left, right in ((line[:at], line[at:]), (line[:at].rstrip(), line[at:].lstrip())):
        for quote in ("", "> "):
            got = only(left + "\n" + quote + right)
            # (Two words of a reason stick together when the space between them is lost.)
            assert got and {**got, "why": 0} == {**whole, "why": 0} and list(got["why"].values()) == list(whole["why"].values()), at
# One digit changed in a number the checks cover: noticed.
head = line.index("draws="), line.index(" thrown-away")
rest = line.index("| runs("), line.index("| not-forked")
missed = tried = 0
for at in [i for a, b in (head, rest) for i in range(a, b) if line[i].isdigit() and re.search(r"[=/]\d*$", line[:i])]:
    changed = line[:at] + str((int(line[at]) + 1) % 10) + line[at + 1:]
    tried += 1
    missed += only(changed) is not None
assert tried > 60 and missed == 0, (tried, missed)
# More draws in runs than were done (critic-u4 Q7: the line said 133.7 % and was believed), and a separator in a number.
def damaged(**new):
    text = line
    for name, value in new.items():
        text = re.sub(rf" {name.replace('_', '-')}=\d+", f" {name.replace('_', '-')}={value}", text, count=1)
    return next(forkread.find(text))[2:]
assert damaged() == (whole, None)
less = whole["draws"] - 1000
assert damaged(draws=less, gpu_thread=less - whole["workers-kept"]) == (None, "the numbers do not add up")
assert damaged(could_fork=whole["long-enough"] + 1) == (None, "the numbers do not add up")
assert damaged(draws=f"{whole['draws'] // 1000},{whole['draws'] % 1000:03}")[1].startswith("not as the engine wrote it")
# The same text as Windows tools save it.
for encoding in ("utf-16", "utf-8-sig"):
    assert run("-", data=text.replace("\n", "\r\n").encode(encoding))[1] == run("-", data=text.encode())[1], encoding
# Nothing in it, and rubbish.
assert run("-", data=b"")[0] == 1
rng = random.Random(1)
for _ in range(300):
    mixed = list(text)
    for _ in range(40):
        mixed[rng.randrange(len(mixed))] = rng.choice("0= |/:\n\0x9")
    for _ in forkread.find("".join(mixed)):
        pass
# --min-draws leaves the interval with 2441 draws a frame out.
assert "All 2 intervals" in run(os.path.join(HERE, "testdata", "paste.txt"), "--min-draws", "3000")[1]
print("test_forkread: ok")
