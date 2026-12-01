#!/usr/bin/env python3
"""Mutation pilot (#936): apply mutants one at a time, rebuild, run the tests.

Temporary, for the pilot branch only. Usage: mutate.py --check | --shard I/N
A surviving mutant is a result, not a failure: the exit code is non-zero only
when the fragments no longer apply or the unmutated baseline is not green.
"""

import json
import pathlib
import re
import subprocess
import sys
import time

TREE = pathlib.Path(__file__).resolve().parents[2]
TARGET = TREE / "src/orm/statements/update_grammar.cppm"
OUT = TREE / "mutation-out"
LOGS = OUT / "logs"

IF_PK = "if (!Base::is_pk_member(Base::all_members_[Is])) {"
FIELD_SEP = """if (!first) {
                                buf.append(", ");"""
FIELD_FIRST = """"=?");
                            first = false;"""
SETTABLE = "return std::meta::is_nonstatic_data_member(Member) && !Base::is_pk_member(Member) &&"
UNLISTED = (
    "return is_auto_update_field(member) && !Base::is_pk_member(member) "
    "&& ((member != Members) && ...);"
)
EXPLICIT_SEP = """if (!first) {
                            result.append(", ");
                        }
                        Names::"""
EXPLICIT_FIRST = """"=?");
                        first = false;"""
TAIL_SEP = """if (!first) {
                        result.append(", ");
                    }
                    append_one_assignment"""
TAIL_FIRST = """append_one_assignment(result, member);
                    first = false;"""

# (id, description, old fragment, new fragment)
MUTANTS = [
    ("M01", "full SET: PK test inverted", IF_PK, IF_PK.replace("!Base", "Base")),
    ("M02", "full SET: PK columns not skipped", IF_PK, "if (true) {"),
    ("M03", "full SET: separator condition inverted", FIELD_SEP, FIELD_SEP.replace("!first", "first")),
    ("M04", "full SET: separator dropped", FIELD_SEP, FIELD_SEP.replace('buf.append(", ");', "")),
    ("M05", "full SET: first never cleared", FIELD_FIRST, FIELD_FIRST.replace("first = false;", "")),
    ("M06", "full SET: column echoed after =?", "<Is, false>", "<Is, true>"),
    ("M07", "full SET buffer: terminator +1 dropped",
     "field_assignments_size() + 1>", "field_assignments_size()>"),
    ("M08", "settable: data-member check dropped", SETTABLE,
     SETTABLE.replace("std::meta::is_nonstatic_data_member(Member) && ", "")),
    ("M09", "settable: PK gate dropped", SETTABLE,
     SETTABLE.replace(" && !Base::is_pk_member(Member)", "")),
    ("M10", "settable: relation gate dropped",
     "!meta::is_relation_field(Member);", "true;"),
    ("M11", "auto_update tail: =? dropped", 'buf.append("=?");\n        }', "}"),
    ("M12", "auto_update tail: column name dropped",
     "meta::append_column_name(buf, member); // #422", "// #422"),
    ("M13", "unlisted: auto_update test dropped", UNLISTED,
     UNLISTED.replace("is_auto_update_field(member) && ", "")),
    ("M14", "unlisted: PK gate dropped", UNLISTED,
     UNLISTED.replace(" && !Base::is_pk_member(member)", "")),
    ("M15", "unlisted: != becomes ==", UNLISTED, UNLISTED.replace("member != Members", "member == Members")),
    ("M16", "unlisted: fold && becomes ||", UNLISTED,
     UNLISTED.replace("(member != Members) && ...", "(member != Members) || ...")),
    ("M17", "conditional SET: separator condition inverted",
     EXPLICIT_SEP, EXPLICIT_SEP.replace("!first", "first")),
    ("M18", "conditional SET: separator dropped",
     EXPLICIT_SEP, EXPLICIT_SEP.replace('result.append(", ");', "")),
    ("M19", "conditional SET: first never cleared",
     EXPLICIT_FIRST, EXPLICIT_FIRST.replace("first = false;", "")),
    ("M20", "auto_update tail: condition inverted",
     "if (is_unlisted_auto_update<Members...>(member)) {",
     "if (!is_unlisted_auto_update<Members...>(member)) {"),
    ("M21", "auto_update tail: separator dropped",
     TAIL_SEP, TAIL_SEP.replace('result.append(", ");', "")),
    ("M22", "auto_update tail: first never cleared",
     TAIL_FIRST, TAIL_FIRST.replace("first = false;", "")),
    ("M23", "conditional SET buffer: terminator +1 dropped",
     "conditional_set_clause_size<Members...>() + 1>", "conditional_set_clause_size<Members...>()>"),
    ("M24", "SQL size: UPDATE not counted", "size += UPDATE; // ", "// "),
    ("M25", "SQL size: SET list not counted", "size += field_assignments_.len;", ""),
    ("M26", "SQL size: key clause not counted",
     "size += pk_where_clause_size(Base::primary_key_members_);", ""),
    ("M27", "SQL size: LARGE_BUFFER reserve dropped", " + utilities::sql_len::LARGE_BUFFER;", ";"),
    ("M28", "SQL: WHERE becomes AND", 'result.append(" WHERE ");', 'result.append(" AND ");'),
    ("M29", "SQL: key clause dropped",
     "append_pk_where_clause(result, Base::primary_key_members_);", ""),
]


def run(cmd, log, timeout):
    """Run cmd with output in log; return the exit code, or None on timeout."""
    with log.open("w") as out:
        try:
            return subprocess.run(
                cmd, cwd=TREE, stdout=out, stderr=subprocess.STDOUT,
                timeout=timeout, check=False,
            ).returncode
        except subprocess.TimeoutExpired:
            return None


def grep(log, needles, limit=5):
    lines = log.read_text(errors="replace").splitlines()
    return [ln[:240] for ln in lines if any(n in ln for n in needles)][:limit]


def build_failure(log):
    """killed_static when a test's static_assert caught the mutant, else compile_error."""
    errors = grep(log, ["error:"], 1000)
    by_test = any("/tests/" in ln and "static assert" in ln for ln in errors)
    return "killed_static" if by_test else "compile_error"


def skip_count(log):
    found = re.search(r"\[  SKIPPED \] (\d+) tests?, listed below", log.read_text(errors="replace"))
    return int(found.group(1)) if found else 0


def evaluate(name):
    build_log = LOGS / f"{name}.build.log"
    test_log = LOGS / f"{name}.test.log"
    start = time.monotonic()
    code = run(["cmake", "--build", "--preset", "ninja-debug", "--target", "storm_tests"],
               build_log, 3600)
    built = time.monotonic()
    result = {"build_s": round(built - start)}
    if code != 0:
        result["status"] = "build_timeout" if code is None else build_failure(build_log)
        result["detail"] = grep(build_log, ["error:", "static assertion", "static_assert"])
        return result
    code = run([str(TREE / "build/debug/tests/storm_tests")], test_log, 600)
    result["test_s"] = round(time.monotonic() - built)
    result["status"] = "survived" if code == 0 else "killed"
    result["exit"] = code
    result["detail"] = grep(test_log, ["[  FAILED  ]"])
    result["skipped"] = skip_count(test_log)
    return result


def parse_shard(argv):
    """Return (index, count) from ["--shard", "I/N"]; exit on anything else."""
    if len(argv) == 2 and argv[0] == "--shard":
        index, _, count = argv[1].partition("/")
        if index.isdigit() and count.isdigit() and int(index) < int(count):
            return int(index), int(count)
    sys.exit("usage: mutate.py --check | --shard I/N  (0 <= I < N)")


def main():
    original = TARGET.read_text()
    bad = [m[0] for m in MUTANTS if original.count(m[2]) != 1 or m[2] == m[3]]
    if bad:
        sys.exit(f"fragments not unique or no-op: {bad}")
    if sys.argv[1:] == ["--check"]:
        print(f"{len(MUTANTS)} mutants apply cleanly")
        return
    index, count = parse_shard(sys.argv[1:])
    LOGS.mkdir(parents=True, exist_ok=True)
    report = OUT / f"results-{index}.json"
    baseline = evaluate("baseline")
    print("baseline", baseline, flush=True)
    results = {"baseline": baseline}
    results.update({m[0]: {"status": "not_run", "desc": m[1]} for m in MUTANTS[index::count]})
    report.write_text(json.dumps(results, indent=1))
    if baseline["status"] != "survived":
        sys.exit("baseline is not green; results would be meaningless")
    # One PG test is skipped by design; many skips mean PostgreSQL is unreachable.
    if baseline["skipped"] > 1:
        sys.exit(f"baseline skipped {baseline['skipped']} tests; is PostgreSQL up?")
    try:
        for name, desc, old, new in MUTANTS[index::count]:
            TARGET.write_text(original.replace(old, new))
            results[name] = dict(evaluate(name), desc=desc)
            report.write_text(json.dumps(results, indent=1))
            row = results[name]
            print(name, row["status"], row["build_s"], row.get("test_s"), desc,
                  row["detail"], flush=True)
    finally:
        TARGET.write_text(original)


if __name__ == "__main__":
    main()
