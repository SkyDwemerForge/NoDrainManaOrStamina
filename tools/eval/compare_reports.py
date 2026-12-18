"""Compares two RemoveDrainsLLM --eval reports variant by variant.

usage: python tools/eval/compare_reports.py BASE.json NEW.json [--exact | --identical]

Items are paired by (original text, variant key) and compared on status, text, reason and
candidate. By default (the SC-004 check of specs/002-validator-feedback-retry) only a variant
that was accepted or unchanged in BASE must stay the same; a variant rejected in BASE may change
(that is what retries are for). Printed:
  * differences: changed variants that were accepted or unchanged in BASE;
  * "FR-006 combinations": combination variants (key with '+') whose text changed while a
    smaller combination of the same text (any subset key) changed status or text. A retry or
    the second path may give such a smaller set a new rewrite that the combination then builds
    on (spec FR-006). They are allowed, but go to the manual review;
  * the variants that went from rejected to accepted, and any other change of a BASE-rejected
    variant (for information).

--exact     every change is a difference, with no exception (reproducing a baseline).
--identical like --exact, and also compares attempts, path and previous (FR-007: the same run
            twice must give the same report).

Exit code 0 when there is no difference (FR-006 combinations excepted in the default mode) and
every item is paired, 1 otherwise, 2 on bad input. Python standard library only.
"""

import argparse
import json
import sys
from collections import defaultdict

BASE_FIELDS = ("status", "text", "reason", "candidate")
STRICT_FIELDS = BASE_FIELDS + ("attempts", "path", "previous")


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            report = json.load(f)
    except (OSError, ValueError) as ex:
        sys.exit(f"cannot read {path}: {ex}")
    if "items" not in report:
        sys.exit(f"{path} is not an --eval report (no 'items')")
    items = defaultdict(list)
    for item in report["items"]:
        items[(item.get("original", ""), item.get("variant", ""))].append(item)
    return report, items


def parts(key):
    return frozenset(key.split("+"))


def short(text, limit=110):
    if text is None:
        return "-"
    text = str(text)
    return text if len(text) <= limit else text[: limit - 3] + "..."


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("base")
    ap.add_argument("new")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--exact", action="store_true", help="every change is a difference")
    mode.add_argument("--identical", action="store_true", help="--exact plus attempts, path and previous")
    args = ap.parse_args()
    strict = args.exact or args.identical

    _, base = load(args.base)
    _, new = load(args.new)
    fields = STRICT_FIELDS if args.identical else BASE_FIELDS

    only_base = sorted(set(base) - set(new))
    only_new = sorted(set(new) - set(base))
    for original, key in only_base:
        print(f"only in base: {key}: {short(original)}")
    for original, key in only_new:
        print(f"only in new:  {key}: {short(original)}")

    # Differences per (original, key).
    diffs = {}
    for pair in sorted(set(base) & set(new)):
        a_list, b_list = base[pair], new[pair]
        found = []
        if len(a_list) != len(b_list):
            found.append(("count", len(a_list), len(b_list)))
        for a, b in zip(a_list, b_list):
            for field in fields:
                if a.get(field) != b.get(field):
                    found.append((field, a.get(field), b.get(field)))
        if found:
            diffs[pair] = found

    def changed_status_or_text(pair):
        return any(f in ("status", "text", "count") for f, _, _ in diffs.get(pair, []))

    keys_by_text = defaultdict(set)
    for original, key in set(base) | set(new):
        keys_by_text[original].add(key)

    fr006, other, rejected_changes = [], [], []
    for pair, found in diffs.items():
        original, key = pair
        if strict:
            other.append(pair)
            continue
        if base[pair][0].get("status") == "rejected":
            rejected_changes.append(pair)
            continue
        smaller_changed = "+" in key and any(
            parts(k) < parts(key) and changed_status_or_text((original, k)) for k in keys_by_text[original]
        )
        (fr006 if smaller_changed else other).append(pair)

    common = sorted(set(base) & set(new))
    flips = [p for p in common if base[p][0].get("status") == "rejected" and new[p][0].get("status") == "accepted"]

    print(f"\n== differences ({len(other)}) ==")
    for pair in sorted(other):
        original, key = pair
        print(f"* {key}: {short(original)}")
        for field, a, b in diffs[pair]:
            print(f"    {field}: {short(a)}\n    {' ' * len(field)}  -> {short(b)}")

    if not strict:
        print(f"\n== FR-006 combinations ({len(fr006)}): review by hand ==")
        for pair in sorted(fr006):
            original, key = pair
            print(f"* {key}: {short(original)}")
            print(f"    base: {short(base[pair][0].get('text') or base[pair][0].get('reason'))}")
            print(f"    new:  {short(new[pair][0].get('text') or new[pair][0].get('reason'))}")

    print(f"\n== rejected -> accepted ({len(flips)}) ==")
    for original, key in flips:
        print(f"* {key}: {short(new[(original, key)][0].get('text'))}")

    ok = not other and not only_base and not only_new
    print(
        f"\nsummary: {len(other)} differences, {len(fr006)} FR-006 combinations, {len(flips)} rejected -> accepted, "
        f"{len(rejected_changes) - len(flips)} other changes of rejected variants, "
        f"{len(only_base) + len(only_new)} unpaired"
    )
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
