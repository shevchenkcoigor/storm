#!/usr/bin/env python3
"""Fail when a sanitizer build compiles a translation unit without its sanitizer (issue #1154).

cmake/sanitizers.cmake adds its flags with add_compile_options, which reaches only the targets
created after it: a target created earlier is silently compiled without them and the tests stay
green. This reads what the configured build will really run, so a configure is enough.

    scripts/ci/check_sanitizer_flags.py <build dir>

Exit: 0 = every unit is instrumented, 1 = some are not, 2 = nothing to judge.
Stdlib only, no syntax newer than Python 3.9.
"""
import json
import os
import re
import shlex
import sys

# The repository this copy of the script belongs to; build directories must lie under it.
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
# USE_SANITIZER names that are not the -fsanitize= value they compile with.
FLAG_VALUES = {"memorywithorigins": "memory"}


def required_sanitizers(cache):
    """The -fsanitize= values the CMakeCache.txt text asks for; empty when it asks for none."""
    match = re.search(r"^USE_SANITIZER:[A-Z]+=(.*)$", cache, re.MULTILINE)
    value = match.group(1).strip().lower() if match else ""
    # ";" too: add_sanitizer_support also takes a CMake list.
    # "off" is what option() caches when no sanitizer was asked for.
    return {FLAG_VALUES.get(name, name) for name in re.split("[,;]", value) if name not in ("", "off")}


def uninstrumented(commands, required):
    """The source files of compile_commands.json entries lacking any of `required`."""
    missing = []
    for entry in commands:
        enabled = set()
        # Clang applies these left to right: a later -fno-sanitize= turns a sanitizer off again.
        for argument in shlex.split(entry["command"]):
            flag, _, values = argument.partition("=")
            if flag == "-fsanitize":
                enabled.update(values.split(","))
            elif flag == "-fno-sanitize":
                enabled.difference_update(values.split(","))
                if "all" in values.split(","):
                    enabled.clear()
        if not required <= enabled:
            missing.append(entry["file"])
    return missing


def confined(path):
    """`path` resolved, refused outside this repository (Sonar S8707).

    Call it inside the open() it guards: the taint analysis recognises that shape.
    """
    resolved = os.path.realpath(path)
    if not resolved.startswith(REPO_ROOT + os.sep):
        raise ValueError("%s is outside the repository (%s)" % (path, REPO_ROOT))
    return resolved


def cannot_check(build, reason):
    print("cannot check %s: %s" % (build, reason))
    print("configure a sanitizer preset first, e.g. cmake --preset ninja-tsan")
    return 2


def main(argv):
    if len(argv) != 2:
        print("usage: check_sanitizer_flags.py <build dir>")
        return 2
    build = argv[1]
    try:
        with open(confined(os.path.join(build, "CMakeCache.txt"))) as cache:
            required = required_sanitizers(cache.read())
        with open(confined(os.path.join(build, "compile_commands.json"))) as database:
            commands = json.load(database)
        missing = uninstrumented(commands, required)
    except (OSError, ValueError, KeyError, TypeError) as error:
        return cannot_check(build, "%s: %s" % (type(error).__name__, error))
    if not required:
        return cannot_check(build, "no USE_SANITIZER")
    if not commands:
        return cannot_check(build, "no translation units")
    if missing:
        print("%d of %d translation units lack -fsanitize=%s:"
              % (len(missing), len(commands), ",".join(sorted(required))))
        print("\n".join("  " + source for source in sorted(missing)))
        return 1
    print("all %d translation units have -fsanitize=%s" % (len(commands), ",".join(sorted(required))))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
