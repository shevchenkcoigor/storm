#!/usr/bin/env python3
"""What RETURNING costs a single-row INSERT, from interleaved storm_anchors rounds (issue #966).

Input: one gbench JSON per round (`--benchmark_report_aggregates_only=true`), each written by
ONE storm_anchors run that executed both of:
    Storm/INSERT/insert/N:1       INSERT ... RETURNING id, the id read from the row
    Raw/INSERT/insert_rowid/N:1   the same INSERT without RETURNING, the id read with
                                  sqlite3_last_insert_rowid()
Both come from the same process in the same round, so their ratio cancels runner noise.

Per round it prints both median times and the ratio RETURNING / rowid, then the median of
the per-round ratios (above 1: RETURNING is slower).

Fails closed, never printing a partial table:
    0  the table was printed
    2  the data cannot be compared: a round missing either benchmark, mixed time units, a
       median time that is not a positive finite number, unreadable or malformed JSON.
There is no threshold: this is a measurement, not a gate.

    returning_cost.py --rounds returning_1.json returning_2.json > section.md

Stdlib only, Python 3.9+.
"""
import argparse
import collections
import math
import statistics
import sys

import ratio_gate

EXIT_OK = 0
EXIT_BAD_DATA = ratio_gate.EXIT_BAD_DATA
RETURNING = "Storm/INSERT/insert/N:1"
ROWID = "Raw/INSERT/insert_rowid/N:1"

Round = collections.namedtuple("Round", "returning_time rowid_time ratio")


def positive_time(medians, name, index):
    if name not in medians:
        raise ratio_gate.GateError("round %d: no median for %s" % (index, name))
    time = medians[name]
    if not math.isfinite(time) or time <= 0:
        raise ratio_gate.GateError("round %d: median time of %s is %r, not a positive finite "
                                   "number" % (index, name, time))
    return time


def compute(rounds):
    """(per-round Rounds, median ratio, time unit) from parsed gbench JSON; raises GateError."""
    if not rounds:
        raise ratio_gate.GateError("no rounds given")
    units = set()
    result = []
    for index, data in enumerate(rounds, start=1):
        units |= ratio_gate.time_units(data)
        medians = ratio_gate.load_aggregate(data, "median")
        returning = positive_time(medians, RETURNING, index)
        rowid = positive_time(medians, ROWID, index)
        result.append(Round(returning, rowid, returning / rowid))
    if len(units) != 1:
        raise ratio_gate.GateError("time_unit mismatch or non-uniform across rounds: %s"
                                   % sorted(units))
    return result, statistics.median(r.ratio for r in result), next(iter(units))


def format_table(rounds, median_ratio, unit):
    lines = ["| round | `%s` (%s) | `%s` (%s) | RETURNING / rowid |" % (RETURNING, unit, ROWID, unit),
             "|---:|---:|---:|---:|"]
    for index, r in enumerate(rounds, start=1):
        lines.append("| %d | %.0f | %.0f | %.3fx |" % (index, r.returning_time, r.rowid_time, r.ratio))
    lines.append("| median | | | **%.3fx** |" % median_ratio)
    return "\n".join(lines)


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--rounds", nargs="+", required=True, metavar="JSON",
                        help="storm_anchors gbench JSON holding both benchmarks, one per round")
    parser.add_argument("--title", default="RETURNING cost, single-row INSERT",
                        help="heading of the markdown section printed on stdout")
    return parser


def run(args):
    rounds, median_ratio, unit = compute([ratio_gate.load_json(p) for p in args.rounds])
    print("## %s\n\nRaw SQLite only: the same single-row INSERT with `RETURNING id` and without "
          "it (id from `sqlite3_last_insert_rowid()`), run back to back in each of %d rounds. "
          "The ratio is per round; the last row is their median.\n\n%s"
          % (args.title, len(rounds), format_table(rounds, median_ratio, unit)))
    return EXIT_OK


def main(argv=None):
    try:
        return run(build_parser().parse_args(argv))
    except ratio_gate.GateError as error:
        sys.stderr.write("ERROR: %s\n" % error)
        return EXIT_BAD_DATA
    except (KeyError, TypeError, OSError) as error:
        # JSON of the wrong shape: unusable data.
        sys.stderr.write("ERROR: unusable input (%s: %s)\n" % (type(error).__name__, error))
        return EXIT_BAD_DATA


if __name__ == "__main__":
    sys.exit(main())
