#!/usr/bin/env python3
"""Regression test for Stage 5 reporting regexes (scripts/stage5-m2-final.sh)."""
import collections
import re
import sys

BIO_RE = re.compile(
    r"\[M2_BIO_INODE\].*\bseq=(\d+).*\bino=(\d+).*\bwb_blkcg=(\d+)\s+bio_blkcg=(\d+)"
)
THROTL_RE = re.compile(r"\[M2_THROTL\].*\bseq=(\d+).*\btg_cg=(\d+)")

SAMPLE_LOG = "\n".join([
    "[M2_BIO_INODE] bio=0xffff8e1ab81b7700 seq=3 prev_seq=0 bdev=7:2 sector=17954 size=245760 idev=7:2 ino=14 wb_blkcg=37196 bio_blkcg=37196 flags=0x1c",
    "[M2_BIO_INODE] bio=0xffff8e1ab81b7800 seq=4 prev_seq=99 bdev=7:2 sector=18000 size=4096 idev=7:2 ino=13 wb_blkcg=37176 bio_blkcg=37176 flags=0x1c",
    "[M2_THROTL] outcome=1 dev=7:2 bio=0xffff8e1ab81b7700 seq=3 tg=0xffff8e191d3e7000 tg_cg=37196 sector=17954 size=245760 entry=100 exit=500 dur=0.400ms flags=0x17",
    "[M2_THROTL] outcome=1 dev=7:2 bio=0xffff8e1ab81b7700 seq=3 tg=0xffff8e1aceb07000 tg_cg=37118 sector=17954 size=245760 entry=500 exit=510 dur=0.010ms flags=0x17",
    "[M2_THROTL] outcome=1 dev=7:2 bio=0xffff8e1ab81b7700 seq=3 tg=0xffff8e19fa50e400 tg_cg=1 sector=17954 size=245760 entry=510 exit=515 dur=0.005ms flags=0x17",
    "[M2_THROTL] outcome=1 dev=7:2 bio=0xffff8e1ab81b7800 seq=99 tg=0xffff8e19fa50e400 tg_cg=99999 sector=18000 size=4096 entry=600 exit=610 dur=0.010ms flags=0x17",
])


def parse_tg_counts(text: str, ino_b: int):
    bio_seqs_b = set()
    wb_bio_counts = collections.Counter()
    for line in text.splitlines():
        m = BIO_RE.match(line)
        if m and int(m.group(2)) == ino_b:
            bio_seqs_b.add(int(m.group(1)))
            wb_bio_counts[(int(m.group(3)), int(m.group(4)))] += 1

    tg_counts = collections.Counter()
    for line in text.splitlines():
        m = THROTL_RE.match(line)
        if m and int(m.group(1)) in bio_seqs_b:
            tg_counts[int(m.group(2))] += 1

    return bio_seqs_b, dict(wb_bio_counts), dict(tg_counts)


def main() -> int:
    seqs, wb, tg = parse_tg_counts(SAMPLE_LOG, 14)
    assert seqs == {3}, f"expected {{3}}, got {seqs} (must not match prev_seq=0)"
    assert wb == {(37196, 37196): 1}, f"unexpected wb counts: {wb}"
    assert tg == {37196: 1, 37118: 1, 1: 1}, f"unexpected hierarchical tg counts: {tg}"
    print("Stage 5 parser regression test PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
