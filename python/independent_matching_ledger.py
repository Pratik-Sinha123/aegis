#!/usr/bin/env python3
"""Independent matching reference model and reconciler (AEGIS Milestone 2).

Deliberately simple dict-based reimplementation of the SPEC v1.2 §5 matching
rules that shares NO code with the C++ engine. It replays the op log emitted
by aegis_matching_property_tests and verifies, operation by operation:

  1. every P line's expected event stream (SR/SA/F/RC, in the canonical order
     SR*, SA?, F*, RC?) exactly matches what the engine actually emitted —
     the model re-derives every match decision independently;
  2. the four-term identity holds after every operation for the aggressor and
     every touched resting order:
        submitted == filled + cancelled + stp_cancelled + remaining
  3. reason subtotals sum to cancelled (STP excluded) for every touched order;
  4. fill fee arithmetic (integer floor division, tick-lot notional);
  5. X lines are genuine rejections (duplicate order id);
  6. the engine's final state file agrees on EVERY order's lifecycle buckets,
     every live level's aggregate and order count, and cumulative fees.

This is the Phase-12-bug defence: a PnL or lifecycle bug in the C++ engine
must surface here as a hard mismatch, never as silently different numbers.

Usage:
  python3 independent_matching_ledger.py <op_log> <final_state>
"""

import sys

BUY, SELL = 0, 1
GTC, IOC, FOK = 0, 1, 2
ALLOW, CANCEL_AGGRESSOR, CANCEL_RESTING, CANCEL_BOTH = 0, 1, 2, 3
NO_LIQUIDITY, EXPIRED = 2, 4  # CancelReason indices (types.hpp order)
MIN_PRICE, MIN_QTY = 1, 1
BIG = 10 ** 18


def fee_units(price, lots, bps):
    if bps <= 0 or price <= 0 or lots <= 0:
        return 0
    return price * lots * bps // 10000


class Ref:
    def __init__(self, policy, maker_bps, taker_bps):
        self.policy = policy
        self.maker_bps = maker_bps
        self.taker_bps = taker_bps
        self.orders = {}  # id -> dict; kept forever (venue-style no reuse)
        self.levels = {BUY: {}, SELL: {}}  # side -> price -> [ids] FIFO
        self.maker_fee = 0
        self.taker_fee = 0
        self.problems = []

    # -- book helpers -------------------------------------------------------
    def best_price(self, side):
        prices = [p for p, ids in self.levels[side].items() if ids]
        if not prices:
            return None
        return max(prices) if side == BUY else min(prices)

    def best_first_prices(self, side):
        prices = sorted((p for p, ids in self.levels[side].items() if ids),
                        reverse=(side == BUY))
        return prices

    def crossable(self, opp_side, price, limit):
        return price <= limit if opp_side == SELL else price >= limit

    def crossable_qty(self, opp_side, limit):
        total = 0
        for p in self.best_first_prices(opp_side):
            if not self.crossable(opp_side, p, limit):
                continue
            for rid in self.levels[opp_side][p]:
                total += self.orders[rid]["rem"]
        return total

    def add_to_level(self, oid):
        o = self.orders[oid]
        self.levels[o["side"]].setdefault(o["price"], []).append(oid)

    def remove_from_level(self, oid):
        o = self.orders[oid]
        lst = self.levels[o["side"]].get(o["price"])
        if lst and oid in lst:
            lst.remove(oid)
        if lst is not None and not lst:
            del self.levels[o["side"]][o["price"]]

    def identity_ok(self, oid):
        o = self.orders[oid]
        if o["sub"] != o["filled"] + o["canc"] + o["stp"] + o["rem"]:
            return False
        return sum(o["reasons"]) == o["canc"]

    # -- operations ---------------------------------------------------------
    def cancel(self, oid, reason, qty):
        o = self.orders[oid]
        if o["rem"] != qty:
            raise AssertionError(
                f"cancel qty {qty} != remaining {o['rem']} for {oid}")
        o["canc"] += qty
        o["reasons"][reason] += qty
        o["rem"] = 0
        self.remove_from_level(oid)
        if not self.identity_ok(oid):
            raise AssertionError(f"identity violated on cancel of {oid}")

    def place(self, oid, owner, side, otype, tif, price, qty):
        """Returns the canonical list of expected event lines, or None if the
        model rejects the order (the log must then contain an X line)."""
        if oid in self.orders:
            return None  # duplicate id (history retained)
        if qty < MIN_QTY:
            return None
        if otype == 0 and price < MIN_PRICE:  # limit below minimum
            return None

        self.orders[oid] = {
            "owner": owner, "side": side, "price": price if otype == 0 else 0,
            "sub": qty, "filled": 0, "canc": 0, "stp": 0, "rem": qty,
            "reasons": [0] * 6,
        }
        self.add_to_level(oid)

        is_market = otype == 1
        limit = price
        if is_market:
            limit = BIG if side == BUY else 0
        opp = SELL if side == BUY else BUY
        rem = qty
        sr, sa, fills, rc = [], 0, [], None

        if tif == FOK and self.policy != ALLOW:
            victims = []
            for p in self.best_first_prices(opp):
                if not self.crossable(opp, p, limit):
                    continue
                for rid in list(self.levels[opp][p]):
                    if self.orders[rid]["owner"] == owner:
                        victims.append(rid)
            if victims:
                if self.policy in (CANCEL_AGGRESSOR, CANCEL_BOTH):
                    sa = rem
                    self.orders[oid]["stp"] += rem
                    self.orders[oid]["rem"] = 0
                    self.remove_from_level(oid)
                if self.policy in (CANCEL_RESTING, CANCEL_BOTH):
                    for rid in victims:
                        v = self.orders[rid]
                        v["stp"] += v["rem"]
                        sr.append((rid, v["rem"]))
                        v["rem"] = 0
                        self.remove_from_level(rid)
                if sa:
                    return self.canonical(oid, sr, sa, fills, rc)

        if tif == FOK:
            if self.crossable_qty(opp, limit) < qty:
                rc = (EXPIRED, rem)
                self.cancel(oid, EXPIRED, rem)
                return self.canonical(oid, sr, sa, fills, rc)

        while rem > 0:
            best = self.best_price(opp)
            if best is None:
                break
            if not is_market:
                if side == BUY and price < best:
                    break
                if side == SELL and price > best:
                    break
            head_id = self.levels[opp][best][0]
            head = self.orders[head_id]
            if self.policy != ALLOW and head["owner"] == owner:
                if self.policy in (CANCEL_RESTING, CANCEL_BOTH):
                    sr.append((head_id, head["rem"]))
                    head["stp"] += head["rem"]
                    head["rem"] = 0
                    self.remove_from_level(head_id)
                if self.policy in (CANCEL_AGGRESSOR, CANCEL_BOTH):
                    sa += rem
                    self.orders[oid]["stp"] += rem
                    self.orders[oid]["rem"] = 0
                    self.remove_from_level(oid)
                    rem = 0
                    break
                continue
            q = min(rem, head["rem"])
            mf = fee_units(best, q, self.maker_bps)
            tf = fee_units(best, q, self.taker_bps)
            self.maker_fee += mf
            self.taker_fee += tf
            fills.append((oid, head_id, best, q, mf, tf))
            head["filled"] += q
            head["rem"] -= q
            if head["rem"] == 0:
                self.remove_from_level(head_id)
            self.orders[oid]["filled"] += q
            self.orders[oid]["rem"] -= q
            if self.orders[oid]["rem"] == 0:
                # A fully filled aggressor is terminal and must leave its
                # own level too, or later ops see a zero-quantity "victim".
                self.remove_from_level(oid)
            rem -= q

        if rem > 0:
            if is_market:
                rc = (NO_LIQUIDITY, rem)
                self.cancel(oid, NO_LIQUIDITY, rem)
            elif tif != GTC:
                rc = (EXPIRED, rem)
                self.cancel(oid, EXPIRED, rem)

        for rid in {oid, *(r for r, _ in sr), *(f[1] for f in fills)}:
            if not self.identity_ok(rid):
                raise AssertionError(f"identity violated for {rid} after place")
        return self.canonical(oid, sr, sa, fills, rc)

    def canonical(self, oid, sr, sa, fills, rc):
        out = [f"SR\t{rid}\t{lots}" for rid, lots in sr]
        if sa:
            out.append(f"SA\t{oid}\t{sa}")
        out += [f"F\t{a}\t{r}\t{px}\t{q}\t{mf}\t{tf}"
                for a, r, px, q, mf, tf in fills]
        if rc is not None:
            out.append(f"RC\t{oid}\t{rc[0]}\t{rc[1]}")
        return out


def replay(path):
    with open(path, encoding="utf-8") as fh:
        lines = [ln.rstrip("\n") for ln in fh]
    if not lines or not lines[0].startswith("H\t"):
        raise AssertionError("op log must begin with the H header line")
    _, policy, maker, taker = lines[0].split("\t")
    ref = Ref(int(policy), int(maker), int(taker))

    ops = 0
    i = 1
    while i < len(lines):
        p = lines[i].split("\t")
        tag = p[0]
        i += 1
        if tag == "P":
            oid, owner, side, otype, tif = map(int, p[1:6])
            price, qty = int(p[6]), int(p[7])
            expected = ref.place(oid, owner, side, otype, tif, price, qty)
            if expected is None:
                raise AssertionError(
                    f"line {i}: model rejects order {oid} but log has P")
            for ev in expected:
                if i >= len(lines) or lines[i] != ev:
                    got = lines[i] if i < len(lines) else "<EOF>"
                    raise AssertionError(
                        f"line {i}: event mismatch\n  expected: {ev}\n  got:      {got}")
                i += 1
            if i < len(lines) and lines[i].split("\t")[0] in ("SR", "SA", "F", "RC"):
                raise AssertionError(
                    f"line {i}: unexpected extra engine event: {lines[i]}")
        elif tag == "X":
            oid = int(p[1])
            if oid not in ref.orders:
                raise AssertionError(
                    f"line {i}: engine rejected order {oid} the model accepts")
        elif tag == "C":
            oid, reason, qty = int(p[1]), int(p[2]), int(p[3])
            if oid not in ref.orders or ref.orders[oid]["rem"] == 0:
                raise AssertionError(f"line {i}: cancel of unknown/terminal {oid}")
            ref.cancel(oid, reason, qty)
        else:
            raise AssertionError(f"line {i}: unknown op tag {tag!r}")
        ops += 1
    return ref, ops


def compare(final_path, ref):
    cpp_orders, cpp_levels, cpp_fees = {}, {}, None
    with open(final_path, encoding="utf-8") as fh:
        for raw in fh:
            p = raw.rstrip("\n").split("\t")
            if p[0] == "O":
                cpp_orders[int(p[1])] = (
                    int(p[2]), int(p[3]), int(p[4]), int(p[5]), int(p[6]),
                    [int(x) for x in p[7:13]])
            elif p[0] == "L":
                cpp_levels[(int(p[1]), int(p[2]))] = (int(p[3]), int(p[4]))
            elif p[0] == "F":
                cpp_fees = (int(p[1]), int(p[2]))

    problems = []
    if set(cpp_orders) != set(ref.orders):
        only_cpp = sorted(set(cpp_orders) - set(ref.orders))[:5]
        only_ref = sorted(set(ref.orders) - set(cpp_orders))[:5]
        problems.append(
            f"order id sets differ: cpp-only={only_cpp} ref-only={only_ref}")
    for oid in sorted(set(cpp_orders) & set(ref.orders)):
        r = ref.orders[oid]
        mine = (r["sub"], r["filled"], r["canc"], r["stp"], r["rem"],
                r["reasons"])
        if cpp_orders[oid] != mine:
            problems.append(f"order {oid}: cpp {cpp_orders[oid]} != ref {mine}")

    my_levels = {}
    for side in (BUY, SELL):
        for price, ids in ref.levels[side].items():
            if ids:
                my_levels[(side, price)] = (
                    sum(ref.orders[o]["rem"] for o in ids), len(ids))
    if cpp_levels != my_levels:
        problems.append("level tables differ")

    if cpp_fees is None:
        problems.append("final state missing fee line")
    elif cpp_fees != (ref.maker_fee, ref.taker_fee):
        problems.append(
            f"fee totals differ: cpp {cpp_fees} != "
            f"ref {(ref.maker_fee, ref.taker_fee)}")
    return problems, len(cpp_orders), len(cpp_levels)


def main(ops_path, final_path):
    ref, ops = replay(ops_path)
    problems, n_orders, n_levels = compare(final_path, ref)
    print(f"independent matching ledger: {ops} ops replayed, "
          f"{len(ref.orders)} orders, {n_levels} live levels, "
          f"fees(m/t)={ref.maker_fee}/{ref.taker_fee}")
    if problems:
        for p in problems[:10]:
            print("MISMATCH:", p)
        return 1
    print("independent matching ledger: RECONCILED — C++ engine and Python "
          "reference agree on every match decision, order lifecycle, level "
          "and fee")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: independent_matching_ledger.py <op_log> <final_state>",
              file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))
