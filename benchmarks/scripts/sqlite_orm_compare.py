#!/usr/bin/env python3
"""raw / Storm / sqlite_orm table over interleaved Google Benchmark rounds (issue #966).

Input: one gbench JSON per round and side (`--benchmark_report_aggregates_only=true`, so each
file holds `median` and `cv` aggregate rows): N raw files (storm_anchors), N Storm files
(storm_bench) and N sqlite_orm files (storm_sqlite_orm_bench), all in the same round order.

Per benchmark it prints the median raw time and three ratios, each the median over rounds of
the per-round ratio, with that ratio's round-to-round spread (cv):
    Storm % of raw       raw / Storm * 100
    sqlite_orm % of raw  raw / sqlite_orm * 100
    Storm speedup        sqlite_orm / Storm (above 1: Storm is faster)

All three come from ratio_gate.compute, so the pairing rules are the gate's: the three
binaries must register exactly the same benchmark names with the same time unit in every
round. Anything else is unusable data and fails closed:
    0  the table was printed
    2  the data cannot be compared (no or partial pairing, drifted names, mixed time units,
       unreadable or malformed JSON, a median time that is not a positive finite number).
       No partial table is ever printed.
There is no threshold: this is a comparison, not a gate.

    sqlite_orm_compare.py --raw raw_1.json raw_2.json --storm storm_1.json storm_2.json \\
        --sqlite-orm orm_1.json orm_2.json > section.md

stdout is a markdown section; the caller appends it to the job summary. Ratios cancel runner
noise only because all three binaries ran interleaved in the same job.

Stdlib only, Python 3.9+.
"""
import argparse
import collections
import math
import sys

import ratio_gate

EXIT_OK = 0
EXIT_BAD_DATA = ratio_gate.EXIT_BAD_DATA

Comparison = collections.namedtuple(
    "Comparison",
    "name unit raw_time storm_pct storm_cv orm_pct orm_cv speedup speedup_cv max_gbench_cv")


def check_medians(side, rounds):
    """Every median time of every round is a finite positive number; raises GateError.

    A zero or non-finite time would turn a ratio into 0, inf or nan (or divide by zero)
    instead of failing, and this table divides in both directions.
    """
    for index, data in enumerate(rounds, start=1):
        for name, time in sorted(ratio_gate.load_aggregate(data, "median").items()):
            if not math.isfinite(time) or time <= 0:
                raise ratio_gate.GateError("%s round %d: median time of %s is %r, not a "
                                           "positive finite number" % (side, index, name, time))


def compare(raw_rounds, storm_rounds, orm_rounds):
    """Comparison rows sorted by name, from per-round parsed gbench JSON; raises GateError."""
    if len(orm_rounds) != len(raw_rounds):
        raise ratio_gate.GateError("need the same number of raw and sqlite_orm rounds: raw=%d "
                                   "sqlite_orm=%d" % (len(raw_rounds), len(orm_rounds)))
    for side, rounds in (("raw", raw_rounds), ("Storm", storm_rounds),
                         ("sqlite_orm", orm_rounds)):
        check_medians(side, rounds)
    # Both pairings against raw must match raw's names exactly, so all three sets are equal.
    storm = ratio_gate.compute(raw_rounds, storm_rounds)
    orm = ratio_gate.compute(raw_rounds, orm_rounds)
    # The "raw" side of this pairing is sqlite_orm: pct_of_raw = sqlite_orm / Storm * 100.
    speedup = ratio_gate.compute(orm_rounds, storm_rounds)

    rows = []
    for s, o, x in zip(storm, orm, speedup):
        rows.append(Comparison(
            name=s.name, unit=s.unit, raw_time=s.raw_time,
            storm_pct=s.pct_of_raw, storm_cv=s.ratio_cv,
            orm_pct=o.pct_of_raw, orm_cv=o.ratio_cv,
            speedup=x.pct_of_raw / 100.0, speedup_cv=x.ratio_cv,
            max_gbench_cv=max(s.max_gbench_cv, o.max_gbench_cv)))
    return rows


def percent(value):
    """A cv as a percentage; a single round has no spread and prints as a dash."""
    return "-" if math.isnan(value) else "%.1f%%" % (value * 100.0)


def format_table(rows, rounds):
    unit = rows[0].unit if rows else "ns"
    lines = [
        "| benchmark | raw_%s (median-of-%d) | Storm %% of raw | sqlite_orm %% of raw | "
        "Storm speedup vs sqlite_orm | ratio cv (Storm / sqlite_orm / speedup) | "
        "gbench cv (max) |" % (unit, rounds),
        "|---|---:|---:|---:|---:|---:|---:|",
    ]
    for r in rows:
        lines.append("| `%s` | %.0f | %.1f%% | %.1f%% | %.2fx | %s / %s / %s | %s |" % (
            r.name, r.raw_time, r.storm_pct, r.orm_pct, r.speedup, percent(r.storm_cv),
            percent(r.orm_cv), percent(r.speedup_cv), percent(r.max_gbench_cv)))
    return "\n".join(lines)


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--raw", nargs="+", required=True, metavar="JSON",
                        help="storm_anchors gbench JSON, one per round")
    parser.add_argument("--storm", nargs="+", required=True, metavar="JSON",
                        help="storm_bench gbench JSON, one per round, same order as --raw")
    parser.add_argument("--sqlite-orm", nargs="+", required=True, metavar="JSON",
                        help="storm_sqlite_orm_bench gbench JSON, one per round, same order")
    parser.add_argument("--title", default="raw / Storm / sqlite_orm",
                        help="heading of the markdown section printed on stdout")
    return parser


def run(args):
    rows = compare([ratio_gate.load_json(p) for p in args.raw],
                   [ratio_gate.load_json(p) for p in args.storm],
                   [ratio_gate.load_json(p) for p in args.sqlite_orm])
    print("## %s\n\nBoth libraries driven through their normal API: sqlite_orm prepares its "
          "statement again on every call, Storm reuses one from its Connection-level cache; see "
          "benchmarks/README.md for the known differences in work. %d interleaved rounds (raw, Storm, sqlite_orm, repeated). A ratio is the "
          "median of its per-round values; speedup above 1 means Storm is faster.\n\n%s"
          % (args.title, len(args.raw), format_table(rows, rounds=len(args.raw))))
    return EXIT_OK


def main(argv=None):
    try:
        return run(build_parser().parse_args(argv))
    except ratio_gate.GateError as error:
        sys.stderr.write("ERROR: %s\n" % error)
        return EXIT_BAD_DATA
    except (KeyError, TypeError, ZeroDivisionError, OSError) as error:
        # JSON of the wrong shape: unusable data, same verdict as the gate's.
        sys.stderr.write("ERROR: unusable input (%s: %s)\n" % (type(error).__name__, error))
        return EXIT_BAD_DATA


if __name__ == "__main__":
    sys.exit(main())
