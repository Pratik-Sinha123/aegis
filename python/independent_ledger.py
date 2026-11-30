#!/usr/bin/env python3
"""Independent lifecycle reference model and reconciler (AEGIS Milestone 1).

Deliberately simple dict-based accounting that shares NO code with the C++
engine. It replays the op log emitted by aegis_property_tests and verifies:

  1. the four-term identity after every single logged operation:
       submitted == filled + cancelled + stp_cancelled + remaining
  2. reason subtotals sum to cancelled (STP excluded), after every operation;
  3. the C++ engine's final state file agrees on EVERY order's lifecycle
     buckets and reason subtotals, and on every live level's aggregate and
     order count.

Usage:
  python3 independent_ledger.py <op_log> <final_state>
"""

import sys


def replay(ops_path):
    lives = {}
    levels = {0: {}, 1: {}}  # side -> price -> list of ids (FIFO order)
    ops_checked = 0
    with open(ops_path, encoding="utf-8") as fh:
        for ln, raw in enumerate(fh, 1):
            p = raw.rstrip("\n").split("\t")
            tag = p[0]
            if tag == "S":
                oid, owner, side, price, qty = (
                    int(p[1]), int(p[2]), int(p[3]), int(p[5]), int(p[6]))
                if oid in lives:
                    raise AssertionError(
                        f"line {ln}: duplicate submit of order {oid}")
                lives[oid] = {
                    "owner": owner, "side": side, "price": price,
                    "sub": qty, "filled": 0, "canc": 0, "stp": 0, "rem": qty,
                    "reasons": [0] * 6,
                }
                levels[side].setdefault(price, []).append(oid)
                focus = oid
            elif tag == "C":
                oid, reason, q = int(p[1]), int(p[2]), int(p[3])
                r = lives[oid]
                if r["rem"] != q:
                    raise AssertionError(
                        f"line {ln}: cancel qty {q} != remaining {r['rem']} "
                        f"for order {oid}")
                r["canc"] += q
                r["reasons"][reason] += q
                r["rem"] = 0
                levels[r["side"]][r["price"]].remove(oid)
                focus = oid
            elif tag == "R":
                oid, kind, q = int(p[1]), int(p[2]), int(p[3])
                r = lives[oid]
                if not 0 < q <= r["rem"]:
                    raise AssertionError(
                        f"line {ln}: invalid qty {q} (rem {r['rem']}) "
                        f"order {oid}")
                if kind == 0:
                    r["filled"] += q
                else:
                    r["stp"] += q
                r["rem"] -= q
                if r["rem"] == 0:
                    levels[r["side"]][r["price"]].remove(oid)
                focus = oid
            else:
                raise AssertionError(f"line {ln}: unknown op tag {tag!r}")

            r = lives[focus]
            if r["sub"] != r["filled"] + r["canc"] + r["stp"] + r["rem"]:
                raise AssertionError(
                    f"line {ln}: four-term identity violated for {focus}")
            if sum(r["reasons"]) != r["canc"]:
                raise AssertionError(
                    f"line {ln}: reason subtotals != cancelled for {focus}")
            ops_checked += 1
    return lives, levels, ops_checked


def compare(final_path, lives, levels):
    cpp_orders = {}
    cpp_levels = {}
    with open(final_path, encoding="utf-8") as fh:
        for raw in fh:
            p = raw.rstrip("\n").split("\t")
            if p[0] == "O":
                cpp_orders[int(p[1])] = (
                    int(p[2]), int(p[3]), int(p[4]), int(p[5]), int(p[6]),
                    [int(x) for x in p[7:13]])
            elif p[0] == "L":
                cpp_levels[(int(p[1]), int(p[2]))] = (int(p[3]), int(p[4]))

    my_levels = {}
    for side in (0, 1):
        for price, ids in levels[side].items():
            if ids:
                my_levels[(side, price)] = (
                    sum(lives[i]["rem"] for i in ids), len(ids))

    problems = []
    if set(cpp_orders) != set(lives):
        only_cpp = sorted(set(cpp_orders) - set(lives))[:5]
        only_ref = sorted(set(lives) - set(cpp_orders))[:5]
        problems.append(
            f"order id sets differ: cpp-only={only_cpp} ref-only={only_ref}")
    for oid in sorted(set(cpp_orders) & set(lives)):
        r = lives[oid]
        mine = (r["sub"], r["filled"], r["canc"], r["stp"], r["rem"],
                r["reasons"])
        if cpp_orders[oid] != mine:
            problems.append(
                f"order {oid}: cpp {cpp_orders[oid]} != ref {mine}")
    if cpp_levels != my_levels:
        problems.append("level tables differ")
    return problems, len(cpp_orders), len(cpp_levels)


def main(ops_path, final_path):
    lives, levels, ops_checked = replay(ops_path)
    problems, n_orders, n_levels = compare(final_path, lives, levels)
    print(f"independent ledger: {ops_checked} ops replayed, "
          f"{len(lives)} orders, {n_levels} live levels")
    if problems:
        for p in problems[:10]:
            print("MISMATCH:", p)
        return 1
    print("independent ledger: RECONCILED - C++ engine and Python reference "
          "agree on every order lifecycle and every level")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: independent_ledger.py <op_log> <final_state>",
              file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))
