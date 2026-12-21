#!/usr/bin/env python3
"""Self-test for affected_tests.py: the parsers over ninja and Catch2 output, and
the selection over a small hand-built graph.

Each selection case states a test the selection must include and one it must
leave out, so a selection that returns everything fails as surely as one that
returns nothing.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import affected_tests as at  # noqa: E402

ROOT = Path("/repo")
BUILD = ROOT / "build"
failures: list[str] = []


def check(condition: bool, what: str) -> None:
    if not condition:
        failures.append(what)


def n(rel: str) -> str:
    return at.norm(rel, ROOT)


# --- parsers -----------------------------------------------------------------

deps_text = """tests/CMakeFiles/t.dir/a.cpp.obj: #deps 2, deps mtime 1 (VALID)
    /repo/include/morph/ui/mount.hpp
    /repo/tests/support.hpp

CMakeFiles/morph.dir/src/ui/mount_2.cpp.obj: #deps 1, deps mtime 1 (VALID)
    /repo/include/morph/ui/table_views.hpp
"""
deps = at.parse_deps(deps_text, BUILD)
check(deps.get(at.norm("tests/CMakeFiles/t.dir/a.cpp.obj", BUILD)) == {n("include/morph/ui/mount.hpp"), n("tests/support.hpp")},
      "parse_deps: an object's indented lines are its dependencies")
check(len(deps) == 2, "parse_deps: a blank line ends one object's list")

listing = """noise before
<?xml version="1.0" encoding="UTF-8"?>
<MatchingTests>
  <TestCase><Name>first case</Name><SourceInfo><File>/repo/tests/a.cpp</File><Line>3</Line></SourceInfo></TestCase>
  <TestCase><Name>second &amp; case</Name><SourceInfo><File>/repo/tests/b.cpp</File><Line>9</Line></SourceInfo></TestCase>
</MatchingTests>"""
cases = at.parse_catch_listing(listing)
check(cases == [("first case", "/repo/tests/a.cpp"), ("second & case", "/repo/tests/b.cpp")],
      f"parse_catch_listing: names and files, entities decoded, leading noise skipped: {cases}")
check(at.parse_catch_listing("not xml") == [], "parse_catch_listing: no listing gives no cases")

check(at.implemented_stems("src/ui/mount_2.cpp") == ["mount_2", "mount"], "implemented_stems: a numbered split names its header")
check(at.implemented_stems("src/ui/table_views.cpp") == ["table_views"], "implemented_stems: a plain source names its own header")

paired = at.pair_objects([n("src/a/x.cpp"), n("src/b/x.cpp")],
                         [at.norm("CMakeFiles/morph.dir/src/b/x.cpp.obj", BUILD)])
check(paired == {n("src/b/x.cpp"): at.norm("CMakeFiles/morph.dir/src/b/x.cpp.obj", BUILD)},
      f"pair_objects: two sources of one name pair by the longer shared path: {paired}")

targets = """tests/morph_core_tests.exe: CXX_EXECUTABLE_LINKER__morph_core_tests_Release
tests/client/morph_client_tests: CXX_EXECUTABLE_LINKER__morph_client_tests_Debug
morph.lib: CXX_STATIC_LIBRARY_LINKER__morph_Release
examples/x/app.exe: CXX_EXECUTABLE_LINKER__app_Release
tests/CMakeFiles/t.dir/a.cpp.obj: CXX_COMPILER__t_unscanned_Release"""
check(at.test_executables(targets, BUILD) == [(at.norm("tests/morph_core_tests.exe", BUILD), "morph_core_tests"),
                                              (at.norm("tests/client/morph_client_tests", BUILD), "morph_client_tests")],
      "test_executables: every linked executable under tests/, and nothing else")

check(at.classify_unread("tests/CMakeLists.txt") == "build-system", "classify: a CMakeLists is build-system")
check(at.classify_unread("docs/spec/ui/document.md") == "no-test", "classify: a doc reads no test")
check(at.classify_unread("src/qt_quick/table.cpp") == "unbuilt", "classify: a library source no binary reads is unbuilt")

# --- selection ---------------------------------------------------------------
# Library: table_views.cpp is called by mount_2.cpp; nothing else reaches it.
# Tests: t_views includes table_views.hpp; t_mount includes mount.hpp only;
# t_other includes neither; t_conf is defined in a header that a.cpp includes.

obj = lambda rel: at.norm(f"obj/{rel}.obj", BUILD)  # noqa: E731
H_VIEWS, H_MOUNT, H_OTHER, H_CONF = (n("include/morph/ui/table_views.hpp"), n("include/morph/ui/mount.hpp"),
                                     n("include/morph/ui/other.hpp"), n("include/morph/ui/testing/conf.hpp"))
graph = {
    obj("src/ui/table_views.cpp"): {H_VIEWS},
    obj("src/ui/mount_2.cpp"): {H_MOUNT, H_VIEWS},
    obj("src/ui/other.cpp"): {H_OTHER},
    obj("tests/views.cpp"): {H_VIEWS},
    obj("tests/mount.cpp"): {H_MOUNT, H_CONF},
    obj("tests/other.cpp"): {H_OTHER},
}
binary = at.TestBinary(target="t", path=at.norm("t.exe", BUILD), built=True,
                       ctest_names={"t_views", "t_mount", "t_other", "t_conf"})
sources = ["src/ui/table_views.cpp", "src/ui/mount_2.cpp", "src/ui/other.cpp", "tests/views.cpp", "tests/mount.cpp",
           "tests/other.cpp"]
binary.objects = {n(s): obj(s) for s in sources}
binary.inputs = set(binary.objects) | set(binary.objects.values()) | {H_VIEWS, H_MOUNT, H_OTHER, H_CONF}
binary.cases = [("t_views", n("tests/views.cpp")), ("t_mount", n("tests/mount.cpp")),
                ("t_other", n("tests/other.cpp")), ("t_conf", H_CONF)]


def selected(*files: str) -> set[str]:
    sel = at.select(ROOT, {"t": binary}, graph, list(files), {})
    return sel.cases.get("t", set()) | ({c for c in binary.ctest_names} if "t" in sel.whole else set())


got = selected("src/ui/table_views.cpp")
check({"t_views", "t_mount", "t_conf"} <= got, f"a library source reaches the tests of a header whose source calls it: {got}")
check("t_other" not in got, f"a library source leaves out a test that cannot reach it: {got}")

got = selected("include/morph/ui/other.hpp")
check(got == {"t_other"}, f"a header selects its includers only: {got}")

got = selected("tests/views.cpp")
check(got == {"t_views"}, f"a test source selects its own cases only: {got}")

got = selected("include/morph/ui/testing/conf.hpp")
check(got == {"t_mount", "t_conf"}, f"a header that defines cases selects them and its includers: {got}")

unread: dict[str, list[str]] = {}
at.select(ROOT, {"t": binary}, graph, ["src/qt_quick/table.cpp", "CMakeLists.txt"], unread)
check(unread == {"unbuilt": ["src/qt_quick/table.cpp"], "build-system": ["CMakeLists.txt"]},
      f"files no binary reads are reported by kind, not dropped: {unread}")

never = at.TestBinary(target="u", path=at.norm("u.exe", BUILD), built=False)
never.inputs = {n("tests/u.cpp")}
sel = at.select(ROOT, {"t": binary, "u": never}, graph, ["include/morph/ui/other.hpp"], {})
check(sel.unbuilt_binaries == {"u"} and sel.cases.get("t") == {"t_other"},
      f"a binary never built counts as reading a changed library header: {sel.unbuilt_binaries}, {sel.cases}")
sel = at.select(ROOT, {"t": binary, "u": never}, graph, ["tests/views.cpp"], {})
check(not sel.unbuilt_binaries, f"a binary never built is not named for another binary's test source: {sel.unbuilt_binaries}")
if failures:
    print("affected_tests self-test FAILED:")
    for failure in failures:
        print("  - " + failure)
    sys.exit(1)
print("affected_tests self-test passed.")
