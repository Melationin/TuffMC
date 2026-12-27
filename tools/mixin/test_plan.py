"""End-to-end tests. Use a tiny compilation database and the real Clang scanner."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parent
SCANNER, RESOURCE = sys.argv[1:3]
del sys.argv[1:3]

SOURCE = """\
namespace demo {
using ID = int;
void hit(int);
void hit(double);
bool test();
struct Block {
  void run(ID x) {
    int start = 1;
    hit(x);
    hit(2);
    int stop = 2;
    hit(3);
    hit(1.0);
    auto nested = [] { hit(3); };
    struct Local { static void run() { hit(2); } };
    if (test()) hit(4.0);
  }
  void run() const {}
  int read() const {
    auto f = [] { return 42; };
    if (test()) return f();
    return 0;
  }
};
void free_fn() { hit(1); }
}
"""
WRAP = """\
TUFF_WRAP_OPERATION(id("each"), method("run(int)"), at(invoke("demo::hit(int)")),
                    count(exactly(3)))
static void each(demo::Block&, const int&, auto&& next) { next(); }
"""
INJECT = """\
TUFF_INJECT(id("enter"), method("run(int)"), at(head()))
static void enter(demo::Block&, const int&) {}
"""
EXCLUSIVE = """\
TUFF_REDIRECT(id("exclusive"), method("run(int)"), at(invoke("demo::hit(int)")),
              count(exactly(3)))
static void exclusive() {}
"""


class Planner(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.src = self.root / "one.cpp"
        self.src.write_text(SOURCE, encoding="utf-8")
        obj = "CMakeFiles/test.dir/one.cpp.o"
        row = dict(file=str(self.src), output=obj, directory=str(self.root),
                   command=f"/usr/bin/c++ -std=c++20 -o {obj} -c {self.src}")
        (self.root / "compile_commands.json").write_text(json.dumps([row]))
        self.mod("a", WRAP)

    def mod(self, name, hooks, order="", owner='TUFF_MIXIN("demo::Block")'):
        base = self.root / name
        base.mkdir(exist_ok=True)
        (base / "mod.toml").write_text(f"""[mod]
id="{name}"
version="1"
mixin_api=1
targets=["test"]
mixins=["mod.hpp"]
[order]
{order}
""")
        (base / "mod.hpp").write_text(f"""#include <tuff/mixin.hpp>
namespace demo {{ struct Block; }}
namespace mod_{name} {{
struct {owner} Handler {{
{hooks}
}};
}}
""")

    def invoke(self, *mods, error=None, sources=("one.cpp",)):
        original = self.src.read_bytes()
        args = [sys.executable, "-B", TOOL / "plan.py", "--root", self.root,
                "--target", "test", "--build", self.root,
                "--scanner", SCANNER, "--resource-dir", RESOURCE]
        for source in sources:
            args.extend(["--source", source])
        for m in mods or ("a",):
            args.extend(["--mod", self.root / m])
        run = subprocess.run(args, capture_output=True, text=True)
        self.assertEqual(original, self.src.read_bytes())
        self.assertTrue(run.stdout, run.stderr)
        report = json.loads(run.stdout)
        self.assertEqual(run.returncode, int(bool(error)), report)
        self.assertEqual(report["ok"], not error, report)
        if error:
            self.assertIn(error, report["error"])
            self.assertNotIn("sites", report)
        else:
            self.assertEqual(report["sources"]["one.cpp"], hashlib.sha256(original).hexdigest())
        return run.stdout

    def test_chain_and_order(self):
        observe = """
TUFF_INJECT(id("after"), method("run(int)"), at(after(invoke("demo::hit(int)"))),
            count(exactly(3)))
static void after(demo::Block&, const int&) {}
"""
        self.mod("a", WRAP + observe, 'requires=["z"]')
        self.mod("z", WRAP + observe)
        forward = self.invoke("a", "z")
        self.assertEqual(forward, self.invoke("z", "a"))
        report = json.loads(forward)
        self.assertEqual(len(report["sites"]), 3)
        for site in report["sites"]:
            self.assertEqual([e["id"] for e in site["chain"]["wrap"]], ["z#each", "a#each"])
            self.assertEqual([e["id"] for e in site["chain"]["after"]], ["a#after", "z#after"])

    def test_conflicts(self):
        self.mod("b", EXCLUSIVE)
        conflict = self.invoke("b", "a", error="MX301")
        for detail in ("a#each", "b#exclusive", "a/mod.hpp:", "b/mod.hpp:", "one.cpp:"):
            self.assertIn(detail, conflict)
        self.mod("b", 'TUFF_OVERWRITE(id("all"), method("run(int)")) static void all() {}')
        self.invoke("b", "a", error="overlapping ranges")
        self.mod("a", INJECT)
        self.invoke("b", "a", error="MX301")

    def test_manifest(self):
        self.mod("a", INJECT, 'requires=["other"]')
        self.invoke(error="missing dependencies")
        self.mod("other", WRAP, 'after=["a"]')
        self.invoke("other", "a", error="dependency cycle")
        self.invoke("a", "a", error="duplicate mod")
        self.mod("a", INJECT)
        manifest = self.root / "a/mod.toml"
        manifest.write_text(manifest.read_text().replace("mod.hpp", "../one.cpp"))
        self.invoke(error="external file")

    def test_selectors(self):
        self.mod("a", WRAP.replace("demo::hit(int)", "demo::hit"))
        self.invoke(error="ambiguous callee")
        self.mod("a", WRAP.replace("run(int)", "Nested::run(int)"))
        self.invoke(error="unqualified member")
        self.mod("a", WRAP.replace("run(int)", "run(double)"))
        self.invoke(error="MX101")
        self.mod("a", WRAP.replace("3)", "4)"))
        self.invoke(error="MX102")
        self.mod("a", WRAP.replace("const int&", "int"))
        self.invoke(error="expected void")
        self.mod("a", WRAP.replace("run(int)", "run(ID)"))
        self.invoke()

    def test_slice_ordinal_and_bytes(self):
        self.src.write_bytes(("// 世界\n" + SOURCE).replace("\n", "\r\n").encode())
        sliced = WRAP.replace("count(exactly(3))", """
            slice(from(local_decl("start","int")), to(local_decl("stop","int"))),
            ordinal(1), raw_count(exactly(2))""")
        self.mod("a", sliced)
        site = json.loads(self.invoke())["sites"][0]["site"]
        self.assertEqual(self.src.read_bytes()[site["begin"]:site["end"]], b"hit(2);")
        self.mod("a", sliced.replace("raw_count(exactly(2))", "raw_count(exactly(3))"))
        self.invoke(error="MX102")
        self.mod("a", WRAP.replace("count(exactly(3))", "ordinal(0)"))
        self.invoke(error="raw_count")

    def test_returns_and_file(self):
        self.mod("a", """
TUFF_MODIFY_RETURN_VALUE(id("ret"), method("read() const"), at(return_value()), count(exactly(2)))
static int ret(const demo::Block&, int prior) { return prior; }
""")
        self.mod("b", """
TUFF_INJECT(id("free"), method("demo::free_fn()"), at(head()))
static void start() {}
""", owner='TUFF_FILE("one.cpp")')
        report = json.loads(self.invoke("a", "b"))
        self.assertEqual(report["matches"]["a#ret"]["selected"], 2)
        self.assertEqual(report["matches"]["b#free"]["selected"], 1)

    def test_metadata_and_handlers(self):
        for bad, error in [
            (INJECT.replace("head()", "unknown()"), "MX201"),
            (INJECT.replace("head()", "head(1)"), "invalid anchor"),
            (INJECT.replace("method(", "mystery("), "unsupported metadata"),
            (INJECT.replace("method(", 'id("bad"), method('), "duplicate id"),
            (INJECT + WRAP.replace('"each"', '"enter"'), "duplicate injection"),
            (INJECT.replace("static void", "void"), "public static"),
            (WRAP.replace("next();", "next(); next();"), "next()"),
            (WRAP.replace("next();", "if (true) next();"), "next()"),
            (WRAP.replace("next();", "return; next();"), "straight-line"),
            (WRAP.replace("next();", "auto stored = next; next();"), "next()"),
        ]:
            with self.subTest(error=error):
                self.mod("a", bad)
                self.invoke(error=error)

    def test_record_collision(self):
        self.mod("b", INJECT)
        header = self.root / "b/mod.hpp"
        header.write_text(header.read_text().replace("mod_b", "mod_a"))
        conflict = self.invoke("a", "b", error="duplicate record")
        self.assertIn("a#each", conflict)
        self.assertIn("b#enter", conflict)

    def test_discarded_and_inactive(self):
        self.src.write_text(SOURCE.replace("hit(3);", """hit(3);
#if 0
    hit(0);
#endif
    if constexpr (false) { hit(2); }
    """, 1))
        self.invoke()
        self.mod("a", "#if 0\n" + WRAP + "\n#endif\n" + INJECT)
        self.assertEqual(list(json.loads(self.invoke())["matches"]), ["a#enter"])

    def test_multiple_sources(self):
        extra = self.root / "two.cpp"
        extra.write_bytes(self.src.read_bytes())
        db = self.root / "compile_commands.json"
        original = db.read_text()
        db.write_text(json.dumps(json.loads(original) + json.loads(original.replace("one.cpp", "two.cpp"))))
        self.invoke(error="2 definitions", sources=("two.cpp", "one.cpp"))
        self.mod("a", """
TUFF_INJECT(id("free"), method("demo::free_fn()"), at(head()))
static void start() {}
""", owner='TUFF_FILE("two.cpp")')
        report = json.loads(self.invoke(sources=("two.cpp", "one.cpp")))
        self.assertEqual(report["sites"][0]["file"], "two.cpp")

    def test_unrewritable_sites(self):
        self.mod("a", WRAP.replace("hit(int)", "hit(double)").replace("exactly(3)", "exactly(2)"))
        self.invoke(error="not a complete statement")
        self.mod("a", WRAP)
        for replacement in ("HIT(2);", "hit(ARG);"):
            self.src.write_text("#define HIT hit\n#define ARG 2\n" + SOURCE.replace("hit(2);", replacement))
            self.invoke(error="macro or invalid")


if __name__ == "__main__":
    unittest.main(verbosity=2)
