#!/usr/bin/env python3
"""Check all fills against raw data, then reconcile minute bars with independent ISS data."""
import argparse
import csv
import hashlib
import heapq
import json
import sys
from collections import Counter
from decimal import Decimal
from itertools import zip_longest
from pathlib import Path

from prepare_reference_day import MANIFEST, open_url, verify


def check(ok, message):
    if not ok:
        raise ValueError(message)


def cents(value):
    scaled = Decimal(value) * 100
    check(scaled == scaled.to_integral_value(), f"off-cent price {value}")
    return int(scaled)


def rub(kopecks):
    return format(Decimal(kopecks) / 100, ".2f")


def fetch_table(url, table):
    with open_url(url) as response:
        payload = json.load(response, parse_float=Decimal)[table]
    return [dict(zip(payload["columns"], row)) for row in payload["data"]]


def fingerprint(bars):
    h = hashlib.sha256()
    for minute, bar in sorted(bars.items()):
        h.update((",".join(map(str, [minute, *bar])) + "\n").encode())
    return h.hexdigest()


def read_iss(info):
    minutes = {}
    start = 0
    while True:
        rows = fetch_table(info["candles_url"] + f"&start={start}", "candles")
        if not rows:
            break
        for row in rows:
            minute = row["begin"][11:16].replace(":", "")
            check(minute not in minutes, f"duplicate ISS bar {minute}")
            # ISS presents value as binary float; round its textual representation to a kopeck.
            amount = int((Decimal(row["value"]) * 100).to_integral_value())
            prices = [cents(row[k]) for k in ("open", "high", "low", "close")]
            minutes[minute] = prices + [int(row["volume"]), amount]
        start += len(rows)
    daily = fetch_table(info["daily_url"], "history")
    check(len(daily) == 1, "expected one TQBR daily record")
    row = daily[0]
    check(row["BOARDID"] == "TQBR" and row["SECID"] == "SBER" and
          row["TRADEDATE"] == "2014-09-01", "wrong ISS daily record")
    daily_summary = {k: rub(cents(row[k.upper()])) for k in ("open", "high", "low", "close")}
    daily_summary.update(count=int(row["NUMTRADES"]), volume=int(row["VOLUME"]),
                         value_rub=rub(cents(row["VALUE"])))
    return minutes, daily_summary


class ReferenceBook:
    """Independent Python model of the documented single-instrument replay policy."""

    def __init__(self):
        self.orders = {}
        self.volumes = {"B": {}, "S": {}}
        self.prices = {"B": [], "S": []}

    def apply(self, row):
        side, order, action = row["BUYSELL"], row["ORDERNO"], row["ACTION"]
        volume, price = int(row["VOLUME"]), cents(row["PRICE"])
        if action == "1":
            check(order not in self.orders and volume > 0, f"invalid input add {row['NO']}")
            self.orders[order] = (side, price, volume)
            delta, applied, outcome = volume, volume, "pass"
        else:
            order_side, order_price, remaining = self.orders[order]
            check((side, price) == (order_side, order_price), f"order identity changed {row['NO']}")
            applied = remaining if action == "0" else min(volume, remaining)
            outcome = "pass" if applied == volume else "repair"
            delta = -applied
            if remaining == applied:
                del self.orders[order]
            else:
                self.orders[order] = (side, price, remaining - applied)
        if price:
            levels = self.volumes[side]
            before = levels.get(price, 0)
            after = before + delta
            check(after >= 0, f"negative level after {row['NO']}")
            if before == 0:
                heapq.heappush(self.prices[side], -price if side == "B" else price)
            if after == 0:
                del levels[price]
            else:
                levels[price] = after
        return outcome, applied

    def top(self, side):
        prices, levels = self.prices[side], self.volumes[side]
        while prices:
            price = abs(prices[0])
            if price in levels:
                return str(price), str(levels[price])
            heapq.heappop(prices)
        return "", ""


def audit(raw_path, report_dir, manifest, refresh_iss):
    session, iss = manifest["session"], manifest["iss"]
    verify(raw_path, session["csv_sha256"])
    trades, bars = {}, {}
    actions, outcomes = Counter(), Counter()
    quality = json.loads((report_dir / "quality_report.json").read_text())
    model = ReferenceBook()
    with raw_path.open(newline="") as raw_file, (report_dir / "events.csv").open(newline="") as out, \
            (report_dir / "best_quotes.csv").open(newline="") as quote_file:
        source, events, quotes = map(csv.DictReader, (raw_file, out, quote_file))
        for line, (raw, event, quote) in enumerate(zip_longest(source, events, quotes), start=2):
            check(raw is not None and event is not None and quote is not None,
                  f"row count mismatch at {line}")
            check(str(line) == event["line"] and raw["NO"] == event["no"] and
                  raw["ACTION"] == event["action"] and raw["SECCODE"] == event["seccode"],
                  f"event identity mismatch at {line}")
            outcome, applied = model.apply(raw)
            check(outcome == event["outcome"] and applied == int(event["applied_volume"]),
                  f"wrong outcome or applied volume at {line}")
            actual_quote = tuple(quote[k] for k in ("bid_ticks", "bid_volume", "ask_ticks", "ask_volume"))
            check(quote["line"] == event["line"] and quote["no"] == raw["NO"] and
                  quote["seccode"] == raw["SECCODE"] and
                  actual_quote == model.top("B") + model.top("S"), f"quote differs at {line}")
            actions[raw["ACTION"]] += 1
            outcomes[event["outcome"]] += 1
            if raw["ACTION"] != "2":
                continue
            px, volume = cents(raw["TRADEPRICE"]), int(raw["VOLUME"])
            side, key, minute = raw["BUYSELL"], raw["TRADENO"], raw["TIME"].zfill(9)[:4]
            check(event["trade_no"] == key and int(event["trade_price_ticks"]) == px and
                  int(event["volume"]) == volume and event["order_no"] == raw["ORDERNO"] and
                  event["side"] == side, f"trade leg mismatch for raw record {raw['NO']}")
            if key in trades:
                first_price, first_volume, first_minute, first_side = trades[key]
                check(first_side in ("B","S") and first_side != side and
                      (first_price, first_volume, first_minute) == (px, volume, minute),
                      f"conflicting or extra trade leg for {key}")
                trades[key] = (px, volume, minute, "both")
                continue
            trades[key] = (px, volume, minute, side)
            bar = bars.setdefault(minute, [px, px, px, px, 0, 0])  # OHLC, shares, kopecks
            bar[1], bar[2], bar[3] = max(bar[1], px), min(bar[2], px), px
            bar[4] += volume
            bar[5] += px * volume
    check(all(leg[-1] == "both" for leg in trades.values()), "trade leg missing")
    check(actions == {"0":session["cancels"], "1":session["adds"], "2":session["fills"]},
          "unexpected action counts")
    check(quality["parsed"] == session["records"] == sum(actions.values()) and
          quality["parse_errors"] == 0, "source coverage mismatch")
    stats = quality["instruments"][session["seccode"]]
    check(all(outcomes[k] == stats[k] for k in ("pass","repair","reject","quarantine")),
          "report outcome counts differ from the exported event stream")
    if refresh_iss:
        remote, daily = read_iss(iss)
        check(remote == bars, "MOEX ISS minute candles differ from raw trade reconstruction")
        check(daily == iss["daily"], "daily ISS record has changed; audit its scope")
    digest = fingerprint(bars)
    check(len(bars) == iss["minute_bar_count"] and digest == iss["minute_bar_sha256"],
          "minute candles do not match the pinned independent ISS reference")
    keys = sorted(bars)
    book = validate_opening_quotes(report_dir / "best_quotes.csv")
    volume = sum(b[4] for b in bars.values())
    amount = sum(b[5] for b in bars.values())
    return {"raw_events":sum(actions.values()), "fill_legs":actions["2"],
            "unique_trades":len(trades), "volume_shares":volume, "value_rub":rub(amount),
            "open":rub(bars[keys[0]][0]), "high":rub(max(b[1] for b in bars.values())),
            "low":rub(min(b[2] for b in bars.values())), "close":rub(bars[keys[-1]][3]),
            "iss_minutes_matched":len(bars), "minute_bar_sha256":digest,
            "daily_iss_minus_orderlog":{"unique_trades":iss["daily"]["count"] - len(trades),
                                        "shares":iss["daily"]["volume"] - volume,
                                        "value_rub":rub(cents(iss["daily"]["value_rub"]) - amount)},
            "opening_quotes_checked_by_hand":book, "quotes_checked":sum(actions.values()),
            "outcomes":dict(outcomes)}


def validate_opening_quotes(path):
    # Hand-derived from the first eight SBER records. All are new limit orders.
    expected = [(2,"","",7418,1500), (3,"","",7418,1500),
                (33,7316,500,7418,1500), (57,7316,500,7418,1500),
                (83,7316,500,7418,1500), (84,7316,500,7418,1500),
                (85,7316,500,7400,50), (86,7316,500,7360,40)]
    keys = ("no","bid_ticks","bid_volume","ask_ticks","ask_volume")
    with path.open(newline="") as stream:
        rows = csv.DictReader(stream)
        for want in expected:
            row = next(rows, None)
            check(row is not None and [row[k] for k in keys] == [str(v) for v in want],
                  f"unexpected opening quote after record {want[0]}")
    return len(expected)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raw", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--refresh-iss", action="store_true", help="compare all minute bars to the live ISS archive")
    args = parser.parse_args()
    result = audit(args.raw, args.report, json.loads(MANIFEST.read_text()), args.refresh_iss)
    print(json.dumps(result, indent=2, sort_keys=True))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, csv.Error) as exc:
        sys.exit(str(exc))
