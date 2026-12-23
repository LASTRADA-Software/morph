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
tests/CMakeFiles/t.dir/a.cpp.obj: CXX_COMPILER__t_unscanned_Release
target/morph_ui_tests.exe: CXX_EXECUTABLE_LINKER__morph_ui_tests_Release
tests/CMakeFiles/morph_ui_tests.dir/test_ui.cpp.obj: CXX_COMPILER__morph_ui_tests_unscanned_Release
target/morph_example.exe: CXX_EXECUTABLE_LINKER__morph_example_Release
examples/CMakeFiles/morph_example.dir/main.cpp.obj: CXX_COMPILER__morph_example_unscanned_Release"""
check(at.test_executables(targets, BUILD) == [(at.norm("tests/morph_core_tests.exe", BUILD), "morph_core_tests"),
                                              (at.norm("tests/client/morph_client_tests", BUILD), "morph_client_tests"),
                                              (at.norm("target/morph_ui_tests.exe", BUILD), "morph_ui_tests")],
      f"test_executables: every executable defined under tests/, wherever it is written, and nothing else: "
      f"{at.test_executables(targets, BUILD)}")

ctest_tests = [
    {"name": "a case", "command": ["/repo/build/tests/morph_core_tests.exe", "a case"]},
    {"name": "link_is_refused", "command": ["C:/Program Files/CMake/bin/cmake.exe", "--build", "/repo/build",
                                            "--target", "morph_must_not_link", "--config", "Release"]},
    {"name": "also_refused", "command": ["cmake", "--build", "/repo/build", "--target=morph_must_not_compile"]},
    {"name": "script_check", "command": ["cmake", "-DEXE=/repo/build/tests/probe.exe", "-P", "check.cmake"]},
]
check(at.built_by_tests(ctest_tests) == {"morph_must_not_link", "morph_must_not_compile"},
      f"built_by_tests: the target a case builds itself, and no other: {at.built_by_tests(ctest_tests)}")
for name, target in (("morph_qt_tests_NOT_BUILT", "morph_qt_tests"), ("morph_qt_tests_NOT_BUILT-b12d07c", "morph_qt_tests")):
    m = at.NOT_BUILT.match(name)
    check(m is not None and m.group("target") == target, f"NOT_BUILT: {name} names {target}")

H_ALL = {n(h) for h in ("include/morph/ui/backend.hpp", "include/morph/tui/backend.hpp", "include/morph/core/backend.hpp",
                        ".cache/cpm/dep/src/backend.hpp", "include/morph/forms/engine/form_session.hpp",
                        "include/morph/ui/service.hpp", "include/morph/ui/chat/service.hpp", "src/tui/widget.hpp",
                        "src/qt_quick/widget.hpp")}
root = at.norm(ROOT)
for source, want in (("src/ui/backend.cpp", {"include/morph/ui/backend.hpp"}),
                     ("src/ui/service.cpp", {"include/morph/ui/service.hpp"}),
                     ("src/forms/form_session.cpp", {"include/morph/forms/engine/form_session.hpp"}),
                     ("src/tui/widget.cpp", {"src/tui/widget.hpp"})):
    got = at.headers_named(H_ALL, root, n(source))
    check(got == {n(h) for h in want}, f"headers_named: {source} implements {sorted(want)} only, not another module's: {got}")

check(at.classify_unread("tests/CMakeLists.txt") == "build-system", "classify: a CMakeLists is build-system")
check(at.classify_unread("docs/spec/ui/document.md") == "no-test", "classify: a doc reads no test")
check(at.classify_unread("src/qt_quick/table.cpp") == "unbuilt", "classify: a library source no binary reads is unbuilt")

# --- selection ---------------------------------------------------------------
# Library: table_views.cpp is called by mount_2.cpp; nothing else reaches it.
# Tests: t_views includes table_views.hpp; t_mount includes mount.hpp only;
# t_other includes neither; t_conf is defined in a header that a.cpp includes.
# include/morph/tui/table_views.hpp is another module's type of the same name, read
# by t_tui only. src/ui/helper.hpp is a private header implemented by helper.cpp and
# read by mount_2.cpp and other.cpp, which only use it.

obj = lambda rel: at.norm(f"obj/{rel}.obj", BUILD)  # noqa: E731
H_VIEWS, H_MOUNT, H_OTHER, H_CONF = (n("include/morph/ui/table_views.hpp"), n("include/morph/ui/mount.hpp"),
                                     n("include/morph/ui/other.hpp"), n("include/morph/ui/testing/conf.hpp"))
H_TUI_VIEWS, H_HELPER = n("include/morph/tui/table_views.hpp"), n("src/ui/helper.hpp")
graph = {
    obj("src/ui/table_views.cpp"): {H_VIEWS},
    obj("src/ui/mount_2.cpp"): {H_MOUNT, H_VIEWS, H_HELPER},
    obj("src/ui/other.cpp"): {H_OTHER, H_HELPER},
    obj("src/ui/helper.cpp"): {H_HELPER},
    obj("tests/views.cpp"): {H_VIEWS},
    obj("tests/mount.cpp"): {H_MOUNT, H_CONF},
    obj("tests/other.cpp"): {H_OTHER},
    obj("tests/tui.cpp"): {H_TUI_VIEWS},
}
binary = at.TestBinary(target="t", path=at.norm("t.exe", BUILD), built=True,
                       ctest_names={"t_views", "t_mount", "t_other", "t_conf", "t_tui"})
sources = ["src/ui/table_views.cpp", "src/ui/mount_2.cpp", "src/ui/other.cpp", "src/ui/helper.cpp", "tests/views.cpp",
           "tests/mount.cpp", "tests/other.cpp", "tests/tui.cpp"]
binary.objects = {n(s): obj(s) for s in sources}
binary.inputs = set(binary.objects) | set(binary.objects.values()) | {H_VIEWS, H_MOUNT, H_OTHER, H_CONF, H_TUI_VIEWS,
                                                                     H_HELPER}
binary.cases = [("t_views", n("tests/views.cpp")), ("t_mount", n("tests/mount.cpp")),
                ("t_other", n("tests/other.cpp")), ("t_conf", H_CONF), ("t_tui", n("tests/tui.cpp"))]


def selected(*files: str) -> set[str]:
    sel = at.select(ROOT, {"t": binary}, graph, list(files), {})
    return sel.cases.get("t", set()) | ({c for c in binary.ctest_names} if "t" in sel.whole else set())


got = selected("src/ui/table_views.cpp")
check({"t_views", "t_mount", "t_conf"} <= got, f"a library source reaches the tests of a header whose source calls it: {got}")
check("t_other" not in got, f"a library source leaves out a test that cannot reach it: {got}")
check("t_tui" not in got, f"a library source does not implement another module's header of its name: {got}")

got = selected("src/ui/helper.cpp")
check({"t_mount", "t_other"} <= got, f"a private header's own source reaches the users of that header: {got}")
check("t_tui" not in got and "t_views" not in got, f"a private header's own source reaches nothing else: {got}")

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
