#!/usr/bin/env python3
"""Tests for scripts/group_test_sources.py (#1031).

The script writes one group TU that #includes several test .cpp files of one directory, so
each hand-written test TU stops paying its own ~2.5 s fixed cost. Two rules keep that safe:

- the textual #includes a member has BEFORE its first `import` are hoisted to the top of the
  group TU, because a textual include of a libc++ header placed after an earlier member's
  `import storm;` is a hard error ("redefinition of concept __zip_is_common");
- a member with a #define, #undef or conditional before its first `import` cannot be grouped
  (the split halves `#define STORM_SPLIT_TYPES`, the yaml slices `STORM_UNIFIED_CASES_FILE`):
  it must stay its own TU, so the script fails closed and names it. CMake filters such files at
  configure time; this check is what catches a file that gained the marker on a warm tree.

The pure functions are tested with a fake `is_file`; the command line gets a throwaway
directory inside the repository, because members are confined to it (S8707) and the output to the
working directory. Stdlib unittest only, no syntax newer than Python 3.9.

    python3 scripts/ci/tests/test_group_test_sources.py
"""
import contextlib
import os
import pathlib
import re
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
SCRIPTS = REPO_ROOT / "scripts"
SCRIPT = SCRIPTS / "group_test_sources.py"
TESTS = REPO_ROOT / "tests"
CRUD = TESTS / "crud"
QUERY = TESTS / "query"
CMAKE_TEXT = (TESTS / "CMakeLists.txt").read_text(encoding="utf-8")

sys.path.insert(0, str(SCRIPTS))
sys.path.insert(0, str(SCRIPTS / "lib"))
import group_test_sources as gts  # noqa: E402  (the module under test; imported after sys.path)
import testing  # noqa: E402


def no_files(_path):
    """is_file predicate for a fake repository that has no quoted header beside any member."""
    return False


def cmake_match(pattern):
    """The first group of `pattern` in tests/CMakeLists.txt, read live so it cannot drift."""
    found = re.search(pattern, CMAKE_TEXT, re.DOTALL)
    if found is None:
        raise AssertionError("tests/CMakeLists.txt no longer matches %r" % pattern)
    return found.group(1)


GROUPED_DIRS = cmake_match(r"set\(STORM_TEST_GROUPED_DIRS ([^)]*)\)").split()
UNGROUPED = re.findall(r'^\s*"\$\{CMAKE_CURRENT_SOURCE_DIR\}/([^"]+)"',
                       cmake_match(r"set\(STORM_TEST_UNGROUPED\n(.*?\.cpp\")\)"), re.MULTILINE)
SPLIT_MARKER = re.compile(cmake_match(r'REGEX "([^"]*STORM_SPLIT_TYPES[^"]*)"'), re.MULTILINE)


def is_split_half(text):
    """The rule tests/CMakeLists.txt uses to keep a split half out of a group."""
    return SPLIT_MARKER.search(text) is not None


def grouped_members(directory):
    """The .cpp files of one grouped directory that tests/CMakeLists.txt puts into groups."""
    excluded = {TESTS / name for name in UNGROUPED}
    return sorted(str(p) for p in (TESTS / directory).glob("*.cpp")
                  if p not in excluded and not is_split_half(p.read_text(encoding="utf-8")))


class HoistTest(unittest.TestCase):
    def hoist(self, text, is_file=no_files, member="/src/tests/crud/a.cpp"):
        return gts.hoisted_includes(member, text, is_file)

    def test_hoists_pre_import_includes_only(self):
        text = "#include <gtest/gtest.h>\n#include <meta>\n\nimport storm;\n#include <sqlite3.h>\n"
        self.assertEqual(self.hoist(text), ["#include <gtest/gtest.h>", "#include <meta>"])

    def test_stops_at_first_import_model_header_after_it_is_not_hoisted(self):
        text = 'import storm;\n#include "../../shared/models/person.h"\n'
        self.assertEqual(self.hoist(text), [])

    def test_export_import_stops_hoisting(self):
        text = "#include <a.h>\nexport import storm;\n#include <b.h>\n"
        self.assertEqual(self.hoist(text), ["#include <a.h>"])

    def test_header_unit_import_stops_hoisting(self):
        text = "#include <a.h>\nimport <vector>;\n#include <b.h>\n"
        self.assertEqual(self.hoist(text), ["#include <a.h>"])

    def test_identifier_starting_with_import_does_not_stop_hoisting(self):
        text = "#include <a.h>\nimporter_count = 3;\n#include <b.h>\nimport std;\n"
        self.assertEqual(self.hoist(text), ["#include <a.h>", "#include <b.h>"])

    def test_pragma_stops_hoisting(self):
        text = "#include <a.h>\n#pragma once\n#include <b.h>\n"
        self.assertEqual(self.hoist(text), ["#include <a.h>"])

    def test_define_after_pragma_but_before_import_is_still_rejected(self):
        for directive in ("#define X 1", "#undef X", "#ifdef X"):
            with self.subTest(directive=directive), self.assertRaises(ValueError):
                self.hoist("#pragma once\n%s\nimport storm;\n" % directive)

    def test_split_marker_is_rejected_even_after_an_import(self):
        for marker in ("#define STORM_SPLIT_TYPES X", "  #  define\tSTORM_SPLIT_TYPES"):
            with self.subTest(marker=marker):
                with self.assertRaises(ValueError) as caught:
                    self.hoist("import storm;\n%s\n#include \"body.h\"\n" % marker)
                self.assertIn("STORM_SPLIT_TYPES", str(caught.exception))
                self.assertIn("/src/tests/crud/a.cpp", str(caught.exception))

    def test_split_marker_is_seen_past_a_comment_opener_inside_a_string(self):
        text = 'import storm;\nauto s = "/*";\n#define STORM_SPLIT_TYPES X\n'
        with self.assertRaises(ValueError):
            self.hoist(text)

    def test_longer_macro_name_after_import_is_not_the_split_marker(self):
        self.assertEqual(self.hoist("import storm;\n#define STORM_SPLIT_TYPES_COUNT 2\n"), [])

    def test_define_before_include_is_rejected_and_names_the_member(self):
        text = "#include <gtest/gtest.h>\n#define STORM_SPLIT_TYPES X\n#include <sqlite3.h>\n"
        with self.assertRaises(ValueError) as caught:
            self.hoist(text, member="/src/tests/crud/test_crud_pg.cpp")
        message = str(caught.exception)
        self.assertIn("/src/tests/crud/test_crud_pg.cpp", message)
        self.assertIn("its own TU", message)
        self.assertIn("re-run cmake", message)

    def test_undef_before_import_is_rejected(self):
        with self.assertRaises(ValueError):
            self.hoist("#undef X\nimport storm;\n")

    def test_conditional_before_import_is_rejected(self):
        with self.assertRaises(ValueError):
            self.hoist("#include <a.h>\n#ifdef STORM_UNIFIED_CASES_FILE\nimport storm;\n#endif\n")

    def test_define_after_first_import_is_not_a_rejection(self):
        self.assertEqual(self.hoist("import storm;\n#define LATER 1\n"), [])

    def test_duplicate_includes_are_hoisted_once(self):
        text = "#include <a.h>\n#  include <a.h>\n#include <meta>\n"
        self.assertEqual(self.hoist(text), ["#include <a.h>", "#include <meta>"])

    def test_include_inside_line_comment_is_ignored(self):
        text = "// #include <nope.h>\n#include <yes.h>\n"
        self.assertEqual(self.hoist(text), ["#include <yes.h>"])

    def test_include_inside_block_comment_is_ignored(self):
        text = "/*\n#include <nope.h>\n*/\n#include <yes.h>\n"
        self.assertEqual(self.hoist(text), ["#include <yes.h>"])

    def test_block_comment_opening_mid_line_hides_following_lines_only_until_it_closes(self):
        text = "int x; /* start\n#include <no.h>\nend */ #include <yes.h>\n"
        self.assertEqual(self.hoist(text), ["#include <yes.h>"])

    def test_import_inside_block_comment_does_not_stop_hoisting(self):
        text = "/*\nimport storm;\n*/\n#include <yes.h>\nimport std;\n#include <no.h>\n"
        self.assertEqual(self.hoist(text), ["#include <yes.h>"])

    def test_quoted_include_beside_member_becomes_absolute(self):
        beside = "/src/tests/crud/local.h"
        text = '#include "local.h"\nimport std;\n'
        self.assertEqual(self.hoist(text, is_file=lambda p: str(p) == beside),
                         ['#include "/src/tests/crud/local.h"'])

    def test_quoted_include_found_only_on_include_path_is_kept_as_written(self):
        text = '#include "test_db_helpers.h"\nimport std;\n'
        self.assertEqual(self.hoist(text), ['#include "test_db_helpers.h"'])

    def test_trailing_comment_is_dropped_from_the_hoisted_line(self):
        text = "#include <gtest/gtest.h>   // gtest\n"
        self.assertEqual(self.hoist(text), ["#include <gtest/gtest.h>"])


class GroupTextTest(unittest.TestCase):
    def test_hoisted_block_then_one_include_per_member_in_order(self):
        members = [
            ("/src/tests/crud/a.cpp", "#include <gtest/gtest.h>\nimport storm;\n"),
            ("/src/tests/crud/b.cpp", "#include <gtest/gtest.h>\n#include <meta>\nimport std;\n"),
        ]
        lines = gts.group_text(members, no_files).splitlines()
        self.assertEqual(lines.count("#include <gtest/gtest.h>"), 1)
        hoisted_end = lines.index("#include <meta>")
        member_a = lines.index('#include "/src/tests/crud/a.cpp"')
        member_b = lines.index('#include "/src/tests/crud/b.cpp"')
        self.assertLess(hoisted_end, member_a)
        self.assertLess(member_a, member_b)
        self.assertEqual(lines[-1], '#include "/src/tests/crud/b.cpp"')

    def test_member_bodies_are_not_copied_into_the_group(self):
        members = [("/src/tests/crud/a.cpp", "import storm;\nTEST(A, B) {}\n")]
        self.assertNotIn("TEST(A, B)", gts.group_text(members, no_files))

    def test_no_members_is_an_error(self):
        with self.assertRaises(ValueError):
            gts.group_text([], no_files)

    def test_quote_in_member_path_is_an_error(self):
        with self.assertRaises(ValueError):
            gts.group_text([('/src/a"b.cpp', "")], no_files)

    def test_relative_member_path_is_an_error_at_this_level(self):
        with self.assertRaises(ValueError):
            gts.group_text([("a.cpp", "")], no_files)

    def test_exact_text_keeps_first_seen_include_order_across_members(self):
        # The whole text, not a property of it: ninja's restat relies on equal inputs giving equal
        # bytes, and an order taken from a set would differ between two runs of the script.
        members = [("/src/tests/crud/b.cpp", "#include <z.h>\n#include <a.h>\nimport std;\n"),
                   ("/src/tests/crud/a.cpp", "#include <m.h>\n#include <z.h>\nimport std;\n")]
        self.assertEqual(gts.group_text(members, no_files),
                         gts.HEADER
                         + "\n#include <z.h>\n#include <a.h>\n#include <m.h>\n"
                         + '\n#include "/src/tests/crud/b.cpp"\n#include "/src/tests/crud/a.cpp"\n')


class ConfinedPathTest(unittest.TestCase):
    """confined_path keeps argv-supplied paths inside their root (S8707)."""

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        base = pathlib.Path(scratch.name).resolve()
        self.root = base / "root"
        self.root.mkdir()
        self.outside = base / "elsewhere"
        self.outside.mkdir()

    def assert_rejected(self, path):
        with self.assertRaises(ValueError) as caught:
            gts.confined_path(path, str(self.root))
        self.assertIn(str(path), str(caught.exception))
        self.assertIn(str(self.root), str(caught.exception))

    def test_a_path_inside_the_root_is_accepted_even_before_it_exists(self):
        inside = self.root / "nested" / "g.cpp"
        self.assertEqual(gts.confined_path(inside, str(self.root)), str(inside))

    def test_a_root_reached_through_a_symlink_is_accepted(self):
        link = self.outside / "root_link"
        link.symlink_to(self.root)
        self.assertEqual(gts.confined_path(link / "g.cpp", str(link)), str(self.root / "g.cpp"))

    def test_an_outside_path_is_rejected(self):
        self.assert_rejected(self.outside / "g.cpp")

    def test_a_sibling_directory_sharing_the_root_prefix_is_rejected(self):
        self.assert_rejected(pathlib.Path(str(self.root) + "_evil") / "g.cpp")

    def test_a_dotdot_escape_is_rejected(self):
        self.assert_rejected(self.root / ".." / "elsewhere" / "g.cpp")

    def test_a_symlink_inside_the_root_pointing_outside_is_rejected(self):
        link = self.root / "link.cpp"
        link.symlink_to(self.outside / "g.cpp")
        self.assert_rejected(link)


class WriteIfChangedTest(unittest.TestCase):
    def setUp(self):
        # The output is confined to the working directory; here one outside the repository, as a
        # build directory may be.
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.tmp = pathlib.Path(stack.enter_context(tempfile.TemporaryDirectory())).resolve()
        stack.callback(os.chdir, os.getcwd())
        os.chdir(self.tmp)

    def test_writes_new_file_and_reports_true(self):
        target = self.tmp / "g.cpp"
        self.assertTrue(gts.write_if_changed(target, "one\n"))
        self.assertEqual(target.read_text(), "one\n")

    def test_identical_bytes_leave_the_file_and_its_mtime_alone(self):
        target = self.tmp / "g.cpp"
        target.write_text("same\n")
        os.utime(target, (1_000_000, 1_000_000))
        self.assertFalse(gts.write_if_changed(target, "same\n"))
        self.assertEqual(target.stat().st_mtime, 1_000_000)

    def test_changed_bytes_are_rewritten_and_reported(self):
        target = self.tmp / "g.cpp"
        target.write_text("old\n")
        self.assertTrue(gts.write_if_changed(target, "new\n"))
        self.assertEqual(target.read_text(), "new\n")

    def test_target_outside_the_working_directory_is_rejected_and_untouched(self):
        victim = self.tmp / "victim.cpp"
        victim.write_text("keep\n")
        build = self.tmp / "build"
        build.mkdir()
        os.chdir(build)
        for target in (victim, build / ".." / "victim.cpp", self.tmp / "new" / "g.cpp"):
            with self.subTest(target=target), self.assertRaises(ValueError):
                gts.write_if_changed(target, "overwritten\n")
        self.assertEqual(victim.read_text(), "keep\n")
        self.assertFalse((self.tmp / "new").exists())


class CommandLineTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.tmp = stack.enter_context(testing.scratch_dir_in_repo("group_test_sources_"))
        self.elsewhere = pathlib.Path(stack.enter_context(tempfile.TemporaryDirectory())).resolve()

    def run_script(self, *args, cwd=None):
        """Run the script from the directory its output is confined to, as CMake does."""
        return testing.run([sys.executable, SCRIPT, *args], cwd=cwd or self.tmp)

    def test_build_directory_outside_the_repository_is_supported(self):
        member = self.tmp / "a.cpp"
        member.write_text("import std;\n")
        out = self.elsewhere / "test_groups" / "group.cpp"
        done = self.run_script(out, member, cwd=self.elsewhere)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn('#include "%s"' % member, out.read_text())

    def test_member_outside_the_repository_exits_1_names_it_and_writes_nothing(self):
        member = self.elsewhere / "a.cpp"
        member.write_text("import std;\n")
        out = self.tmp / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 1)
        self.assertIn("%s: outside %s" % (member, REPO_ROOT), done.stderr)
        self.assertFalse(out.exists())

    def test_output_outside_the_working_directory_exits_1_and_writes_nothing(self):
        member = self.tmp / "a.cpp"
        member.write_text("import std;\n")
        out = self.elsewhere / "nested" / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 1)
        self.assertIn("%s: outside %s" % (out, self.tmp), done.stderr)
        self.assertFalse(out.parent.exists())

    def test_writes_group_file_for_members_given_on_the_command_line(self):
        member = self.tmp / "a.cpp"
        member.write_text("#include <gtest/gtest.h>\nimport std;\nTEST(A, B) {}\n")
        out = self.tmp / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("#include <gtest/gtest.h>", out.read_text())
        self.assertIn('#include "%s"' % member, out.read_text())

    def test_no_members_is_a_usage_error_exit_2_and_writes_nothing(self):
        out = self.tmp / "group.cpp"
        done = self.run_script(out)
        self.assertEqual(done.returncode, 2)
        self.assertFalse(out.exists())

    def test_missing_member_exits_1_names_it_and_leaves_existing_output_untouched(self):
        out = self.tmp / "group.cpp"
        out.write_text("previous group\n")
        missing = self.tmp / "gone.cpp"
        done = self.run_script(out, missing)
        self.assertEqual(done.returncode, 1)
        self.assertIn("gone.cpp", done.stderr)
        self.assertEqual(out.read_text(), "previous group\n")

    def test_non_utf8_member_exits_1_names_it_and_leaves_existing_output_untouched(self):
        out = self.tmp / "group.cpp"
        out.write_text("previous group\n")
        member = self.tmp / "latin.cpp"
        member.write_bytes(b"// caf\xe9\nimport std;\n")
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 1)
        self.assertIn("latin.cpp", done.stderr)
        self.assertIn("UTF-8", done.stderr)
        self.assertEqual(out.read_text(), "previous group\n")

    def test_member_with_define_before_import_exits_1_and_names_the_file(self):
        member = self.tmp / "test_x_pg.cpp"
        member.write_text("#define STORM_SPLIT_TYPES X\n#include \"body.h\"\n")
        out = self.tmp / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 1)
        self.assertIn("test_x_pg.cpp", done.stderr)
        self.assertIn("its own TU", done.stderr)
        self.assertFalse(out.exists())

    def test_output_equal_to_a_member_is_rejected_and_the_member_is_kept(self):
        member = self.tmp / "a.cpp"
        member.write_text("import std;\n")
        done = self.run_script(member, member)
        self.assertEqual(done.returncode, 1)
        self.assertEqual(member.read_text(), "import std;\n")

    def test_output_parent_directory_is_created(self):
        member = self.tmp / "a.cpp"
        member.write_text("import std;\n")
        out = self.tmp / "nested" / "deeper" / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertTrue(out.is_file())

    def test_relative_member_path_is_made_absolute(self):
        (self.tmp / "a.cpp").write_text("import std;\n")
        out = self.tmp / "group.cpp"
        done = self.run_script(out, "a.cpp")
        self.assertEqual(done.returncode, 0, done.stderr)
        text = out.read_text()
        self.assertIn('#include "%s"' % (self.tmp / "a.cpp"), text)
        self.assertNotIn('#include "a.cpp"', text)

    def test_every_cmake_exclusion_is_an_existing_file_of_a_grouped_directory(self):
        self.assertTrue(UNGROUPED)
        for name in UNGROUPED:
            with self.subTest(file=name):
                self.assertTrue((TESTS / name).is_file())
                self.assertIn(name.split("/")[0], GROUPED_DIRS)

    def test_real_members_of_every_grouped_directory_group_into_one_file(self):
        self.assertEqual(sorted(GROUPED_DIRS), ["crud", "db", "errors", "query", "schema"])
        for directory in GROUPED_DIRS:
            with self.subTest(directory=directory):
                members = grouped_members(directory)
                self.assertTrue(members, "no members found")
                out = self.tmp / "group.cpp"
                done = self.run_script(out, *members)
                self.assertEqual(done.returncode, 0, done.stderr)
                text = out.read_text()
                for member in members:
                    self.assertIn('#include "%s"' % member, text)
                self.assertEqual(text.count("#include <gtest/gtest.h>"), 1)

    def test_real_crud_split_half_is_rejected(self):
        half = next(p for p in sorted(CRUD.glob("*.cpp")) if is_split_half(p.read_text()))
        out = self.tmp / "group.cpp"
        done = self.run_script(out, half)
        self.assertEqual(done.returncode, 1)
        self.assertIn(half.name, done.stderr)

    def test_real_query_member_hoists_plf_hive_above_the_first_member_include(self):
        member = QUERY / "test_aggregateable_concept.cpp"
        self.assertIn("#include <plf_hive/plf_hive.h>", member.read_text())
        out = self.tmp / "group.cpp"
        done = self.run_script(out, member)
        self.assertEqual(done.returncode, 0, done.stderr)
        lines = out.read_text().splitlines()
        self.assertLess(lines.index("#include <plf_hive/plf_hive.h>"),
                        lines.index('#include "%s"' % member))


if __name__ == "__main__":
    unittest.main()
