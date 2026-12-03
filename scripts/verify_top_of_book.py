#!/usr/bin/env python3
"""Compare an olv replay with the fixed MOEX equities Type B sample (2024-10-01)."""
import argparse
import csv
import io
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile
from collections import Counter, defaultdict
from contextlib import contextmanager
from decimal import Decimal
from itertools import groupby
from pathlib import Path

from prepare_reference_day import verify

REFERENCE = Path(__file__).resolve().parents[1] / 'docs/data/verified-top-of-book.json'
SCALE = 100_000_000
SIDES = (('B', 'bid'), ('S', 'ask'))


def time_ns(hhmmss_us):
    seconds = (int(hhmmss_us[:2]) * 60 + int(hhmmss_us[2:4])) * 60 + int(hhmmss_us[4:6])
    return seconds * 1_000_000_000 + int(hhmmss_us[6:]) * 1000


@contextmanager
def sample(archive, spec):
    verify(archive, spec['sha256'])
    with zipfile.ZipFile(archive) as source, source.open(spec['member']) as raw:
        with io.TextIOWrapper(raw, encoding='utf-16', newline='') as decoded:
            yield decoded


def read_reference(type_b, spec, end):
    updates = defaultdict(list)
    trades = Counter()
    with sample(type_b, spec) as decoded:
        for row in csv.DictReader(decoded):
            at = time_ns(row['TIME'])
            if at >= end:
                break
            key = (at, row['SECCODE'], row['BUYSELL'])
            level = (int(Decimal(row['PRICE']) * SCALE), int(row['VOLUME']))
            if row['TRADENO']:
                trades[key + (row['TRADENO'],) + level] += 1
            else:
                updates[key].append(level)
    return updates, trades


def check_trades(directory, trades, end):
    checked = 0
    with (directory / 'events.csv').open(newline='') as stream:
        for row in csv.DictReader(stream):
            at = int(row['time_ns'])
            if at >= end:
                break
            if not row['trade_no']:
                continue
            key = (at, row['seccode'], row['side'], row['trade_no'],
                   int(row['trade_price_ticks']), int(row['volume']))
            if trades[key] == 0:
                raise ValueError(f'Trade absent from Type B: {key}')
            trades[key] -= 1
            checked += 1
    if any(trades.values()):
        raise ValueError('Missing Type B trades in the replay')
    return checked


def check_quotes(directory, updates, end):
    result = {'quote_update_rows': sum(map(len, updates.values())),
              'symbols_with_published_quotes': len({symbol for _, symbol, _ in updates}),
              'event_rows_in_window': 0, 'instrument_microsecond_snapshots': 0}
    published = {}
    with (directory / 'best_quotes.csv').open(newline='') as stream:
        for at, batch in groupby(csv.DictReader(stream), lambda row: int(row['time_ns'])):
            if at >= end:
                break
            states = defaultdict(list)
            for row in batch:
                result['event_rows_in_window'] += 1
                for side, prefix in SIDES:
                    level = (int(row[prefix + '_ticks'] or 0), int(row[prefix + '_volume'] or 0))
                    states[row['seccode'], side].append(level)
            for (symbol, side), history in states.items():
                observed = iter(history)
                key = (at, symbol, side)
                # Type B has no sequence number. Check published quotes in order,
                # allowing intermediate event-level book states in the Type A replay.
                for level in updates.pop(key, ()):
                    if level not in observed:
                        raise ValueError(f'Missing or out-of-order quote at {key}: {level}')
                    published[symbol, side] = level
                expected = published.get((symbol, side), (0, 0))
                if history[-1] != expected:
                    raise ValueError(f'Final quote at {key}: replay {history[-1]}, MOEX {expected}')
            result['instrument_microsecond_snapshots'] += len(states) // 2
    if updates:
        raise ValueError(f'No replay event at a Type B update: {next(iter(updates))}')
    return result


def check(olv, type_a, type_b):
    spec = json.loads(REFERENCE.read_text())
    end = time_ns(spec['end_exclusive_hhmmss_us'])
    updates, trades = read_reference(type_b, spec['type_b'], end)
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        orders, report = root / 'orders.csv', root / 'report'
        with sample(type_a, spec['type_a']) as decoded, orders.open('w', encoding='utf-8', newline='') as out:
            shutil.copyfileobj(decoded, out)
        subprocess.run([olv, orders, '--step', '0.00000001', '--out', report],
                       check=True, stdout=subprocess.DEVNULL)
        quality = json.loads((report / 'quality_report.json').read_text())
        if quality['parse_errors']:
            raise ValueError('Type A replay contains rejected input lines')
        result = check_quotes(report, updates, end)
        result['type_a_rows_replayed'] = quality['parsed']
        result['trade_side_rows'] = check_trades(report, trades, end)
    if result != spec['verified']:
        raise ValueError(f'Coverage changed: expected {spec["verified"]}, observed {result}')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('olv', type=Path)
    parser.add_argument('type_a', type=Path)
    parser.add_argument('type_b', type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(check(args.olv.resolve(), args.type_a, args.type_b), indent=2))
    except (ValueError, KeyError, OSError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
