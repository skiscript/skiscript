#!/usr/bin/env python3
"""Core language: literals, operators, control flow, switch.

Numeric literal and operator cases live in
tests/ski/language_core_numbers.ski.  Iteration cases live in
tests/ski/language_core_iteration.ski.  Logical, bitwise, bool, and
ternary cases live in tests/ski/language_core_operators.ski.  Switch
cases live in tests/ski/language_core_switch.ski.  Pattern matching cases
live in tests/ski/language_core_match.ski.  Increment, compound assignment,
const propagation, and slice cases live in
tests/ski/language_core_updates.ski.  Default-parameter and closure cases
live in tests/ski/language_core_defaults.ski.  Lambda, pipe, placeholder,
string-append, and protocol cases live in tests/ski/language_core_functions.ski
and tests/ski/language_core_traits.ski.  Ref / weak / `?.` cases live in
tests/ski/language_core_refs.ski.  Control-flow header forms live in
tests/ski/language_core_headers.ski.
"""
import os

from harness import *  # noqa: F401,F403


OFF_ENV = dict(os.environ, SKI_TYPECHECK="off")


def run_cases():
    run_ski("language_core_numbers.ski")
    run_ski("language_core_iteration.ski")
    run_ski("language_core_operators.ski")
    run_ski("language_core_switch.ski")
    run_ski("language_core_match.ski")
    run_ski("language_core_indexing.ski")
    run_ski("language_core_updates.ski")
    run_ski("language_core_defaults.ski")
    run_ski("language_core_functions.ski")
    run_ski("generic_functions.ski")
    run_ski("generic_structs.ski")
    run_ski("generic_enums.ski")
    run_ski("generic_protocols.ski")
    run_ski("std_ops.ski")
    run_ski("generic_meta.ski")
    run_ski("generic_serde.ski")
    run_ski("iterator_methods.ski")
    run_ski("container_methods.ski")
    run_ski("traits.ski")
    run_ski("language_core_traits.ski")
    run_ski("language_core_refs.ski")
    check("native in-place container methods",
          "let xs = [3, 1, 2];\n"
          "xs.reverse_in_place();\n"
          "std.console.write_line(str(xs));\n"
          "xs.append_in_place(4);\n"
          "std.console.write_line(str(xs));\n"
          "let d = {\"a\": 1, \"b\": 2};\n"
          "d.delete_in_place(\"a\");\n"
          "std.console.write_line(str(d));\n"
          "struct Holder { items: list[int]; }\n"
          "let h = Holder { items: [1, 2, 3] };\n"
          "h.items.reverse_in_place();\n"
          "std.console.write_line(str(h.items));\n"
          "let m = {\"k\": [3, 1, 2]};\n"
          "m[\"k\"].reverse_in_place();\n"
          "std.console.write_line(str(m[\"k\"]));\n",
          stdout_all=["[2, 1, 3]", "[2, 1, 3, 4]", "{b: 2}",
                      "[3, 2, 1]", "[2, 1, 3]"])
    check("in-place container methods keep COW",
          "let xs = [1, 2, 3];\n"
          "let ys = xs;\n"
          "xs.reverse_in_place();\n"
          "std.console.write_line(str(xs));\n"
          "std.console.write_line(str(ys));\n"
          "let zs = [1];\n"
          "let zs_alias = zs;\n"
          "zs.append_in_place(2);\n"
          "std.console.write_line(str(zs));\n"
          "std.console.write_line(str(zs_alias));\n",
          stdout_all=["[3, 2, 1]", "[1, 2, 3]", "[1, 2]", "[1]"])
    check("dict delete_in_place keeps COW",
          "let d = {\"a\": 1, \"b\": 2};\n"
          "let e = d;\n"
          "d.delete_in_place(\"a\");\n"
          "std.console.write_line(str(d));\n"
          "std.console.write_line(str(e));\n"
          "d.delete_in_place(\"missing\");\n"
          "std.console.write_line(str(d));\n",
          stdout_all=["{b: 2}", "{a: 1, b: 2}", "{b: 2}"])
    check("sort and unique in place",
          "let xs = [3, 1, 2];\n"
          "xs.sort_in_place();\n"
          "std.console.write_line(str(xs));\n"
          "let ys = [1, 1, 2, 3, 3];\n"
          "ys.unique_in_place();\n"
          "std.console.write_line(str(ys));\n"
          "let zs = [3, 1, 2];\n"
          "let zs_alias = zs;\n"
          "zs.sort_in_place();\n"
          "std.console.write_line(str(zs));\n"
          "std.console.write_line(str(zs_alias));\n"
          "let ds = [1, 3, 2];\n"
          "ds.sort_in_place(func(a, b) { return b - a; });\n"
          "std.console.write_line(str(ds));\n"
          "let ks = [[\"x\", 1], [\"x\", 2], [\"y\", 3]];\n"
          "ks.unique_in_place(func(p) { return p[0]; });\n"
          "std.console.write_line(str(ks));\n",
          stdout_all=["[1, 2, 3]", "[1, 2, 3]", "[1, 2, 3]",
                      "[3, 1, 2]", "[3, 2, 1]",
                      "[[x, 1], [y, 3]]"])
    check("insert, remove_at and merge in place",
          "let xs = [1, 3];\n"
          "xs.insert_in_place(1, 2);\n"
          "std.console.write_line(str(xs));\n"
          "xs.remove_at_in_place(0);\n"
          "std.console.write_line(str(xs));\n"
          "let d = {\"a\": 1};\n"
          "d.merge_in_place({\"b\": 2});\n"
          "std.console.write_line(str(d));\n",
          stdout_all=["[1, 2, 3]", "[2, 3]", "{a: 1, b: 2}"])
    check("in-place methods require a writable receiver",
          "[1, 2].reverse_in_place();\n",
          stderr="in-place method requires a writable variable, field or index")
    check("ref index keeps its element type",
          "func takes_string(x: string) {}\n"
          "let r = ref([1, 2]);\n"
          "takes_string(r[0]);\n",
          stderr="expected string, got int")
    check("ref builtin methods keep their result type",
          "func takes_string(x: string) {}\n"
          "let s = ref(\"hi\");\n"
          "takes_string(s.length());\n",
          stderr="expected string, got int")
    check("ref container method result type",
          "func takes_string(x: string) {}\n"
          "let r = ref([1, 2]);\n"
          "let ys = r.append(3);\n"
          "takes_string(ys[0]);\n",
          stderr="expected string, got int")
    check("inplace list helpers",
          "let r = ref([1, 2, 3]);\n"
          "std.inplace.swap_list(r, 0, 1);\n"
          "std.console.write_line(str(r.*));\n"
          "std.inplace.set_list(r, 2, 9);\n"
          "std.console.write_line(str(r.*));\n"
          "std.inplace.extend_list(r, [4]);\n"
          "std.console.write_line(str(r.*));\n"
          "std.inplace.clear_list(r);\n"
          "std.console.write_line(str(r.*));\n"
          "let d = ref({\"a\": 1});\n"
          "std.inplace.set_dict(d, \"b\", 2);\n"
          "std.console.write_line(str(d.*[\"b\"]));\n"
          "std.inplace.clear_dict(d);\n"
          "std.console.write_line(str(d.*));\n",
          stdout_all=["[2, 1, 3]", "[2, 1, 9]", "[2, 1, 9, 4]", "[]", "2", "{}"])
    check("inplace helpers return the updated target",
          "let r = ref([1, 2]);\n"
          "std.console.write_line(str(std.inplace.swap_list(r, 0, 1)));\n"
          "std.console.write_line(str(std.inplace.clear_list(r)));\n"
          "let d = ref({\"a\": 1});\n"
          "std.console.write_line(str(std.inplace.set_dict(d, \"b\", 2)[\"b\"]));\n",
          stdout_all=["[2, 1]", "[]", "2"])
    check("in-place methods return the updated receiver",
          "let xs = [1, 2];\n"
          "std.console.write_line(str(xs.append_in_place(3)));\n"
          "std.console.write_line(str(xs.sort_in_place()));\n"
          "let ys = [1, 2];\n"
          "std.console.write_line(str(ys.insert_in_place(1, 9)));\n"
          "std.console.write_line(str(ys.remove_at_in_place(0)));\n"
          "let ds = {\"a\": 1};\n"
          "std.console.write_line(str(ds.delete_in_place(\"a\")));\n"
          "let b = std.bytes.from_string(\"ab\");\n"
          "std.console.write_line(str(std.bytes.length(b.extend_in_place(\"c\"))));\n",
          stdout_all=["[1, 2, 3]", "[1, 2, 3]", "[1, 9, 2]", "[9, 2]", "{}", "3"])
    check(
        "read-only self cannot call &self methods",
        "struct C { n: int; }\n"
        "impl C {\n"
        "  func inc(&self) { self.n = self.n + 1; }\n"
        "  func bad(self) { self.inc(); }\n"
        "}\n"
        "C { n: 0 }.bad();\n",
        stderr="cannot call &self method inc from read-only self",
    )
    check("&self methods cannot be used as values",
          "struct C { n: int; func bump(&self) { self.n = self.n + 1; } }\n"
          "let c = C { n: 0 };\n"
          "let f = c.bump;\n",
          stderr="&self method bump cannot be used as a value")
    check("inout proto rejects a plain self implementation",
          "proto InoutP { func poke(&self); }\n"
          "struct Plain { func poke(self): int { return 42; } }\n"
          "func use(x: InoutP): int { return x.poke(); }\n"
          "use(Plain {});\n",
          stderr="expected InoutP, got Plain")
    check("destination slot: single decorated &self call",
          "func once(fn) { return func(...args) { return fn(...args); }; }\n"
          "struct D { n: int; @once func bump(&self) { self.n = self.n + 1; } }\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n"
          "std.console.write_line(d.n);\n",
          stdout="1",
          env=dict(os.environ, SKI_VM="0"))
    check("destination slot: repeated decorated body call is rejected",
          "func twice(fn) { return func(...args) { fn(...args); return fn(...args); }; }\n"
          "struct D { n: int; @twice func bump(&self) { self.n = self.n + 1; } }\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n",
          stderr="called its body more than once",
          env=dict(os.environ, SKI_VM="0"))
    check("destination slot: uncalled decorated body leaves receiver",
          "func never(fn) { return func(...args) { return null; }; }\n"
          "struct D { n: int; @never func bump(&self) { self.n = self.n + 100; } }\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n"
          "std.console.write_line(d.n);\n",
          stdout="0",
          env=dict(os.environ, SKI_VM="0"))
    check("decorated &self methods write back",
          "func once(fn) { return func(...args) { return fn(...args); }; }\n"
          "func never(fn) { return func(...args) { return null; }; }\n"
          "struct D {\n"
          "  n: int;\n"
          "  @once func bump(&self) { self.n = self.n + 1; }\n"
          "  @never func never_bump(&self) { self.n = self.n + 100; }\n"
          "}\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n"
          "std.console.write_line(d.n);\n"
          "d.never_bump();\n"
          "std.console.write_line(d.n);\n",
          stdout_all=["1", "1"])
    check("decorated &self body called twice is rejected",
          "func twice(fn) { return func(...args) { fn(...args); return fn(...args); }; }\n"
          "struct D { n: int; @twice func bump(&self) { self.n = self.n + 1; } }\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n",
          stderr="called its body more than once")
    check("delayed decorated &self body is rejected",
          "let saved = null;\n"
          "func defer_call(fn) {\n"
          "  saved = fn;\n"
          "  return func(...args) { return null; };\n"
          "}\n"
          "struct D { n: int; @defer_call func bump(&self) { self.n = self.n + 1; } }\n"
          "let d = D { n: 0 };\n"
          "d.bump();\n"
          "saved(d);\n",
          stderr="after its decorator returned")
    check("&self methods cannot be generators",
          "struct G { func gen(&self) { yield 1; } }\n",
          stderr="&self methods cannot be generators")
    run_ski("language_core_headers.ski")
    check(
        "numeric golden output",
        "1.5*2\n"
        "0.1 + 0.2\n",
        stdout_all=["= 3.0", "= 0.30000000000000004"],
    )
    check(
        "iteration golden output",
        "for x in [1, 2] { std.console.write_line(x); }\n",
        stdout="1\n2\n",
    )
    check(
        "in is a contextual keyword",
        "let in = 7;\n"
        "std.console.write_line(in);\n"
        "for in in [1, 2] { std.console.write_line(in); }\n",
        stdout="7\n1\n2\n",
    )
    check(
        "export is a contextual keyword",
        "let export = 7;\n"
        "std.console.write_line(export);\n",
        stdout="7\n",
    )
    check(
        "Printable protocol customizes user-facing formatting",
        "import std;\n"
        "struct FmtPoint {\n"
        "  x: int;\n"
        "  func display(self): string { return \"P<\" + str(self.x) + \">\"; }\n"
        "}\n"
        "struct FmtPlain { x: int; }\n"
        "std.console.write_line(str(FmtPoint { x: 1 }));\n"
        "std.console.write_line(FmtPoint { x: 2 });\n"
        "print(FmtPoint { x: 3 });\n"
        "println(\"\");\n"
        "std.console.write_line(str(FmtPlain { x: 4 }));\n"
        "std.console.write_line(str([FmtPoint { x: 5 }]));\n",
        stdout_all=["P<1>", "P<2>", "P<3>", "FmtPlain { x: 4 }",
                    "[FmtPoint { x: 5 }]"],
    )
    check(
        "package, import, module, and include are contextual identifiers",
        "let import = 7;\n"
        "let package = 8;\n"
        "let module = 9;\n"
        "let include = 10;\n"
        "std.console.write_line(import + package + module + include);\n",
        stdout="34\n",
    )
    check(
        "operators golden output",
        "1 && 2\n"
        "0 ? 2 : 3\n",
        stdout_all=["= true", "= 3"],
    )
    check(
        "switch golden output",
        "switch (2) { case 1 => std.console.write_line(\"one\"); "
        "case 2, 3 => std.console.write_line(\"two or three\"); }\n",
        stdout="two or three",
    )
    check(
        "match golden output",
        "std.console.write_line(match (2) { case 2 => \"two\"; default => \"other\"; });\n",
        stdout="two",
    )
    check(
        "updates golden output",
        "let x = 1;\n"
        "x += 2;\n"
        "x\n",
        stdout="= 3",
    )
    check(
        "defaults golden output",
        "func f(a, b = a + 1) { return b; }\n"
        "std.console.write_line(f(10));\n",
        stdout="11",
    )
    check(
        "functions golden output",
        "func f(x) -> x * 2;\n"
        "std.console.write_line(f(21));\n",
        stdout="42",
    )
    check(
        "protocols golden output",
        "proto G { func d(self) { return \"g\"; } }\n"
        "struct S { x: int; }\n"
        "std.console.write_line(S { x: 1 }.d());\n",
        stdout="g",
    )
    check(
        "protocol is ordinary identifier",
        "let protocol = 7;\nstd.console.write_line(protocol);\n",
        stdout="7",
    )
    check(
        "headers golden output",
        "let x = true;\n"
        "if x { std.console.write_line(\"yes\"); }\n",
        stdout="yes",
    )

    check("addition", "1+2\n", stdout="= 3")
    check("pipe mode has no REPL prompt", "1+2\n", stdout="= 3")
    assert "> " not in run("1+2\n").stdout
    check("ans and underscore reference last result",
          "1 + 2\nans * 4\n_\n_ + 1\n",
          stdout_all=["= 3", "= 12", "= 12", "= 13"])
    check("macro header syntax error recovers in REPL",
          "macro x(x, y:block) {\n1 + 2\n",
          stdout="= 3",
          stderr="syntax error: unexpected ','")
    check("macro declaration after syntax error works in REPL",
          "macro x(x, y:block) {\n"
          "macro twice(x: expr) { #x * 2; }\n"
          "twice!(21)\n",
          stdout="= 42",
          stderr="syntax error: unexpected ','")
    check("bare block expression does not poison following statements",
          "1;\ndo { 7; }\nprintln(\"after\");\n",
          stdout_all=["= 1", "after"])
    check("expr is an ordinary identifier",
          "let expr = 7;\nstd.console.write(str(expr));\n",
          stdout="7")
    check("expr block syntax is invalid",
          "let expr = 7;\nexpr { 1; }\n",
          stderr="syntax error")
    check("hex integer literal out of range", "0x8000000000000000\n",
          stderr="hexadecimal integer literal out of range")
    check("invalid binary digit", "0b102\n",
          stderr="invalid binary integer literal")
    check("invalid octal digit", "0o8\n",
          stderr="invalid octal integer literal")
    check("empty hex literal", "0x\n",
          stderr="invalid hexadecimal integer literal")
    check("hex literal trailing underscore", "0xF_\n",
          stderr="invalid hexadecimal integer literal")
    check("hex literal underscore after prefix", "0x_FF\n",
          stderr="invalid hexadecimal integer literal")
    check("consecutive integer underscores", "1__0\n",
          stderr="invalid numeric literal")


    check("for in without let infers element type",
          "for x in [1, 2] { let y: string = x; }\n",
          stderr="type error: expected string, got int")
    check("for in without let requires block",
          "let xs = [1, 2];\nfor x in xs std.console.write_line(x);\n",
          stderr="syntax error")
    check("for in without let struct literal requires parens",
          "struct P { x: int = 1; }\n"
          'for p in P { x: 1 } { std.console.write_line(p.x); }\n',
          stderr="syntax error")
    check("mutually recursive plain struct fields require ref",
          "struct A { b: B? = null; }\n"
          "struct B { a: A? = null; }\n",
          stderr="mutually recursive fields require ref B? or weak B?")
    check("for in without let two vars require pair or dict",
          "for k, v in [1, 2] { std.console.write_line(k); }\n",
          stderr="two-variable for-in over list[int] requires pair/tuple elements")
    check("for in without let rejects three variables over dict",
          'for a, b, c in ({"a": 1}) { std.console.write_line(a); }\n',
          stderr="tuple pattern expects 3 element(s), got 2")
    check("if condition composite literal needs parens",
          'let d = {"a": 1};\n'
          'if d == {"a": 1} { std.console.write_line("yes"); }\n',
          stderr="syntax error")
    check("std.iter.for_each requires callable",
          "import std;\nstd.iter.for_each([1], 42)\n",
          stderr="std.iter.for_each expects a callable")
    check("std.iter.for_each arity",
          "import std;\nstd.iter.for_each([1])\n",
          stderr="std.iter.for_each expects 2 arguments", env=OFF_ENV)
    check("std.iter.for_each rejects three callback parameters",
          "import std;\n"
          "std.iter.for_each([1], func(a, b, c) { std.console.write(a); })\n",
          stderr="callback must accept 1 or 2 parameters")
    check("std.iter.for_each propagates callback errors",
          "import std;\n"
          "std.iter.for_each([1, 2], func(x) { missing_symbol; })\n",
          stderr="symbol not found missing_symbol")
    check("for_each is not a global builtin",
          "for_each([1], func(x) { })\n",
          stderr="symbol not found for_each")
    check("parenthesized header allows C-style brace lines",
          "func f() {\n"
          "  if (true)\n"
          "  {\n"
          '    std.console.write_line("yes");\n'
          "  }\n"
          "}\n"
          "f();\n",
          stdout="yes")
    check("header without parentheses requires compact brace",
          "func f() {\n"
          "  if true\n"
          "  {\n"
          "  }\n"
          "}\n"
          "f();\n",
          stderr="opening brace must be on the same line as its header")
    check("else allows brace and body on following lines",
          "func f() {\n"
          "  if (false) {\n"
          "  }\n"
          "  else {\n"
          '    std.console.write("y");\n'
          "  }\n"
          "}\n"
          "f();\n",
          stdout="y")
    check("top-level else starts on the next line",
          "if (false) {\n"
          "}\n"
          "else {\n"
          '  std.console.write("z");\n'
          "}\n",
          stdout="z")
    check("top-level else if starts on the next line",
          "if (false) {\n"
          "}\n"
          "else if (true) {\n"
          '  std.console.write("q");\n'
          "}\n"
          "else {\n"
          '  std.console.write("r");\n'
          "}\n",
          stdout="q")
    check("block expression value",
          "let v = do { 1; 2; };\nv\n",
          stdout="= 2")
    check("block expression declaration and empty",
          "let a = do { let x = 5; };\n"
          "let b = do { };\n"
          "std.console.write(\"a=\" + str(a));\n"
          "std.console.write(\"b=\" + str(b));\n",
          stdout_all=["a=null", "b=null"])
    check("block expression in expression context",
          "let v = 1 + do { 3; };\nv\n",
          stdout="= 4")
    check("block expression return",
          "func f() {\n"
          "  let v = do { return 5; };\n"
          "  return v + 1;\n"
          "}\n"
          "f()\n",
          stdout="= 5",
          stderr="return inside a block expression exits the enclosing function")
    check("do while body return does not warn",
          "func f() {\n"
          "  do { return 5; } while (0);\n"
          "  return 1;\n"
          "}\n"
          "f()\n",
          stdout="= 5",
          not_stderr="return inside a block expression")
    check("lambda brace block return does not warn",
          "func f() {\n"
          "  let g = (x) -> {\n"
          "    return x + 1;\n"
          "  };\n"
          "  return g(2);\n"
          "}\n"
          "f()\n",
          stdout="= 3",
          not_stderr="return inside a block expression")
    check("lambda expr body return warns",
          "func f() {\n"
          "  let g = (x) -> do {\n"
          "    return x + 1;\n"
          "  };\n"
          "  return g(2);\n"
          "}\n"
          "f()\n",
          stdout="= 3",
          stderr="return inside a block expression exits the enclosing function")
    check("lambda return inside block expression does not warn",
          "func f() {\n"
          "  let v = do {\n"
          "    let g = (x) -> { return x + 1; };\n"
          "    g(1);\n"
          "  };\n"
          "  return v;\n"
          "}\n"
          "f()\n",
          stdout="= 2",
          not_stderr="return inside a block expression")
    check("block expression inside lambda body warns",
          "func f() {\n"
          "  let g = () -> {\n"
          "    let v = do { return 5; };\n"
          "    v;\n"
          "  };\n"
          "  return g();\n"
          "}\n"
          "f()\n",
          stdout="= 5",
          stderr="return inside a block expression exits the enclosing function")
    check("nested func return inside block expression does not warn",
          "func f() {\n"
          "  let v = do {\n"
          "    let g = func() { return 5; };\n"
          "    g();\n"
          "  };\n"
          "  return v;\n"
          "}\n"
          "f()\n",
          stdout="= 5",
          not_stderr="return inside a block expression")
    check("block expression break continue",
          "let i = 0;\n"
          "let total = 0;\n"
          "while (i < 5) {\n"
          "  let v = do {\n"
          "    i = i + 1;\n"
          "    if (i == 2) { continue; }\n"
          "    if (i == 4) { break; }\n"
          "    i * 10;\n"
          "  };\n"
          "  total = total + v;\n"
          "}\n"
          "std.console.write(total);\n"
          "std.console.write(i);\n",
          stdout_all=["40", "4"])
    check("block expression then while",
          "let v = do { 7; };\n"
          "let i = 0;\n"
          "while (i < 2) { i = i + 1; }\n"
          "std.console.write(v);\n"
          "std.console.write(i);\n",
          stdout_all=["7", "2"])
    check("block expression followed by while statement",
          "do { std.console.write(\"body\"); };\n"
          "while (false) { std.console.write(\"loop\"); }\n",
          stdout="body")
    check("bare do block is a value expression",
          "do { 7; };\n",
          stdout="= 7")
    fd, path = tempfile.mkstemp(suffix=".ski")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write('do { std.console.write("body"); }\nprintln("after");\n')
        proc = run_file(path)
        assert proc.returncode != 0, proc.stdout + proc.stderr
        assert "syntax error" in proc.stderr, proc.stderr
    finally:
        os.unlink(path)
    check("block expression statement requires semicolon",
          "func test(): int {\n"
          "  let x = 0;\n"
          "  do { x = x + 1; };\n"
          "  x = x + 10;\n"
          "  return x;\n"
          "}\n"
          "std.console.write(str(test()));\n",
          stdout="11")
    check("block expression as last statement requires semicolon",
          "func test() {\n"
          "  do { std.console.write(\"body\"); };\n"
          "}\n"
          "test();\n"
          "std.console.write(\"after\");\n",
          stdout_all=["body", "after"])
    check("block expression with on error requires semicolon",
          "func test() {\n"
          "  do { std.error.fail!(\"bad\"); } on error(e) { std.error.recover!(7); };\n"
          "  std.console.write(\"after\");\n"
          "}\n"
          "test();\n",
          stdout_all=["after"])
    fd, path = tempfile.mkstemp(suffix=".ski")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(
                'func f() { do { std.error.fail!("bad"); } '
                'on error(e) { std.error.recover!(7); } }\n'
                'f()\nprintln("after");\n'
            )
        proc = run_file(path)
        assert proc.returncode != 0, proc.stdout + proc.stderr
        assert "syntax error" in proc.stderr, proc.stderr
    finally:
        os.unlink(path)
    check("do while allows while on the next line in scripts",
          'do {\n  std.console.write("x");\n}\nwhile (false);\n',
          stdout="x")
    check("declaration body allows brace on the next line",
          "func f()\n"
          "{\n"
          "  return 7;\n"
          "}\n"
          "std.console.write_line(str(f()));\n",
          stdout="7")
    check("struct body allows brace on the next line",
          "func f() {\n"
          "  struct P\n"
          "  {\n"
          "    x: int = 1;\n"
          "  }\n"
          "}\n"
          "f();\n")
    check("switch allows C-style brace lines",
          "func f() {\n"
          "  switch (1)\n"
          "  {\n"
          '    case 1 => std.console.write("x");\n'
          "  }\n"
          "}\n"
          "f();\n",
          stdout="x")
    check("for in body brace must share header line",
          "func f() {\n"
          "  for x in [1, 2]\n"
          "  {\n"
          "    std.console.write(x);\n"
          "  }\n"
          "}\n"
          "f();\n",
          stderr="opening brace must be on the same line as its header")
    check("increment const binding",
          "const x = 1;\nx++;\n",
          stderr="cannot assign to constant x")
    check("const propagation can be disabled",
          "func f() {\n"
          "  const A = 2;\n"
          "  const B = A * 3 + 1;\n"
          "  return B;\n"
          "}\nstd.console.write_line(f());\n",
          stdout="7",
          env=dict(os.environ, SKI_VM="1", SKI_NO_CONST_PROP="1"))
    check("increment string", 'let s = "a";\ns++;\n',
          stderr="cannot increment string")
    check("decrement bool", "let b = true;\nb--;\n",
          stderr="cannot decrement bool")
    check("increment literal", "1++\n",
          stderr="cannot increment this expression")
    check("increment missing dict key",
          'let d = {};\nd["x"]++;\n', stderr="key not found")
    check("increment integer overflow",
          "let x = 9223372036854775807;\nx++;\n",
          stderr="integer overflow")
    check("compound typed variable type error",
          "let x: int = 1;\nx += \"bad\";\n",
          stderr="cannot add int and string")
    check("compound const error",
          "const x = 1;\nx += 1;\n",
          stderr="cannot assign to constant x")
    check("slice step zero",
          "std.console.write_line([1, 2, 3][::0]);\n",
          stderr="slice step cannot be zero")
    check("slice bound must be integer",
          "std.console.write_line([1, 2, 3][1.0:]);\n",
          stderr="slice start must be an integer")
    check("slice unsupported type",
          "std.console.write_line(1[0:1]);\n",
          stderr="slice expects list, string, or bytes")
    check("string slice assignment is rejected at runtime",
          "let s: string = \"abc\";\n"
          "s[0:1] = \"x\";\n",
          stderr="string slice is not assignable",
          env=OFF_ENV)
    check("bool print", "std.console.write_line(true)\nstd.console.write_line(false)\n",
          stdout_all=["true", "false"])


    check("switch case scope",
          "switch (1) { case 1 => let y = 2; }\ny\n",
          stderr="symbol not found y")
    check("switch float selector",
          'switch (1.0) { case 1 => std.console.write_line("bad"); }\n',
          stderr="switch does not support float")
    check("switch float case",
          'switch (1) { case 1.0 => std.console.write_line("bad"); }\n',
          stderr="switch does not support float case value")
    check("switch list case",
          'switch (1) { case [1] => std.console.write_line("bad"); }\n',
          stderr="switch does not support list case value")
    check("switch builtin case",
          'switch (1) { case std.math.sqrt => std.console.write_line("bad"); }\n',
          stderr="switch does not support builtin case value")
    check("switch type name is not pattern",
          'switch (1) { case int => std.console.write_line("bad"); }\n',
          stderr="switch does not support builtin case value")
    check("switch case condition rejected",
          'switch (true) { case 1 < 2 => std.console.write_line("bad"); }\n',
          stderr="logical or comparison expressions are not allowed in case values")
    check("switch list selector",
          'switch ([1]) { default => std.console.write_line("bad"); }\n',
          stderr="switch does not support list")

    check("match binding scope",
          'match (1) { case x => 0; }\nx\n', stderr="symbol not found x")
    check("match binding is read-only",
          'match (1) { case x => { x = 2; } }\n',
          stderr="cannot assign to constant x")
    check("match duplicate binding",
          'match ({"a": 1, "b": 2}) { case {a: x, b: x} => 1; default => 0; }\n',
          stderr="pattern binds x more than once")
    check("match no arm matched",
          'match (9) { case 1 => "one"; }\n',
          stderr="match: no arm matched")
    check("match empty body",
          'match (1) {}\n', stderr="match requires at least one arm")
    check("match default must be last",
          'match (1) { default => "d"; case 1 => "one"; }\n',
          stderr="default must be the last match arm")


    check("protocol default conflict",
          'proto A { func m(self) { return 1; } }\n'
          'proto B { func m(self) { return 2; } }\n'
          'struct S { }\n',
          stderr="conflicts with another proto default")
    check("protocol default conflict resolved by concrete override",
          'struct S { }\n'
          'impl S { func m(self) { return 3; } }\n'
          'proto A { func m(self) { return 1; } }\n'
          'proto B { func m(self) { return 2; } }\n'
          'std.console.write_line(S {}.m());\n',
          stdout="3")
    check("protocol default conflict resolved by inline method",
          'struct S { func m(self) { return 3; } }\n'
          'proto A { func m(self) { return 1; } }\n'
          'proto B { func m(self) { return 2; } }\n'
          'std.console.write_line(S {}.m());\n',
          stdout="3")
    check("protocol missing method still rejected",
          'proto T { func m(self); }\n'
          'struct S { }\n'
          'func use(x: T) { return x.m(); }\n'
          'use(S {});\n',
          stderr="expected T, got S")
    check("protocol return type mismatch rejected",
          'proto R { func m(self) -> int; }\n'
          'struct S { }\n'
          'impl S { func m(self): string { return "x"; } }\n'
          'func use(x: R) { return x.m(); }\n'
          'use(S {});\n',
          stderr="expected R, got S")
    check("default parameter forward reference",
          'func f(a = b + 1, b = 2) { return a; }\nf();\n',
          stderr="parameter b is used before it is initialized")
    check("default parameter self reference",
          'func f(a = a + 1) { return a; }\nf();\n',
          stderr="parameter a is used before it is initialized")
    check("default parameter order",
          'func f(a, b = 1, c) { return c; }\n',
          stderr="without default cannot follow")
    check("default parameter type mismatch",
          'func f(x: int = "a") { return x; }\nf();\n',
          stderr="type error: expected int, got string")
    check("default parameter too few",
          'func f(a, b = a + 1) { return b; }\nf();\n',
          stderr="expects at least 1 argument(s)")
    check("default parameter too many",
          'func f(a, b = 1) { return b; }\nf(1, 2, 3);\n',
          stderr="expects at most 2 argument(s)")
    check("default parameter self default rejected",
          'struct S {}\nimpl S { func m(self = S {}, x = 1) -> x; }\n',
          stderr="method self cannot have a default value")
    check("default parameter protocol rejected",
          'proto T { func m(self, x: int = 1); }\n',
          stderr="proto method m cannot have default parameter values")

    check("trait keyword removed",
          'trait T { func m(self); }\n',
          stderr="syntax error")
    check("impl Protocol for Type removed",
          'proto D { func d(self); }\n'
          'struct S { }\n'
          'impl D for S { func d(self) { return 1; } }\n',
          stderr="syntax error")
    check("protocol with shorthand removed",
          'proto D { func d(self) { return 1; } }\n'
          'struct S with D { }\n',
          stderr="syntax error")
    check("export protocol removed",
          'export proto D { func d(self); }\n',
          stderr="syntax error")
    check("std.meta.traits removed",
          'import std;\n'
          'import std.meta;\n'
          'std.console.write_line(str(std.dict.has(std.meta, "traits")));\n',
          stdout="0")
    check("with remains ordinary identifier",
          'let with = 7;\n'
          'struct S { with: int; }\n'
          'let s = S { with: 9 };\n'
          'std.console.write_line(with + s.with);\n',
          stdout="16")

    check("export expression function",
          'package p { export func twice(x) -> x * 2; }\n'
          'std.console.write_line(p.twice(21));\n',
          stdout="42")


    check("pipe apply operator removed",
          'func h(x) { return y -> x + y; }\n'
          'std.console.write_line(4 |>> h(3));\n',
          stderr="syntax error")
    check("pipe with invalid macro right side does not crash",
          'import std;\n'
          'func work() { return 42; }\n'
          'let t = launch work();\n'
          'std.console.write_line(str(t |> wait!));\n',
          stderr="macro wait expects 1 expression argument")
    check("pipe with launch right side does not crash",
          'import std;\n'
          'func work(x) { return x + 1; }\n'
          'std.console.write_line(str(41 |> launch work));\n',
          stderr="launch expects a call expression")
    check("parenthesized lambda parameter must be a name",
          "let f = (1) -> 2;\n",
          stderr="lambda parameter must be a name")
    check("numbered placeholder rejects gaps",
          'func f(a, b) { return a; }\n'
          'let g = f($2);\n',
          stderr="placeholder indices must be contiguous")
    check("numbered placeholder rejects mixed forms",
          'func f(a, b) { return a; }\n'
          'let g = f($, $1);\n',
          stderr="cannot mix bare $ and numbered")
    check("numbered placeholder rejects zero",
          'func f(a) { return a; }\n'
          'let g = f($0);\n',
          stderr="invalid placeholder $0")
    check("numbered placeholder rejects multi-digit form",
          'func f(a) { return a; }\n'
          'let g = f($10);\n',
          stderr="invalid placeholder $10")
    check("numbered placeholder rejects braced form",
          'func f(a) { return a; }\n'
          'let g = f(${1});\n',
          stderr="invalid placeholder ${1}")
    check("string append keeps error message",
          "import std;\n"
          "let s = \"a\";\n"
          "s = s + 1;\n",
          stderr="cannot add string and int")

    check("struct constructor",
          "struct Point { x: float; y: float; }\n"
          "impl Point {\n"
          "  func new(x, y) { return Point { x: x, y: y }; }\n"
          "}\n"
          "let p = Point.new(3.0, 4.0);\n"
          "std.console.write_line(str(p.x) + \" \" + str(p.y));\n",
          stdout="3.0 4.0")

    check("inline struct constructor",
          "struct Point {\n"
          "  x: float;\n"
          "  func new(x) { return Point { x: x }; }\n"
          "}\n"
          "std.console.write_line(str(Point.new(1.5).x));\n",
          stdout="1.5")

    check("constructor validation",
          "struct Point { x: float; }\n"
          "impl Point {\n"
          "  func new(x) {\n"
          "    if (x < 0.0) { std.error.fail!(\"x must be >= 0\"); }\n"
          "    return Point { x: x };\n"
          "  }\n"
          "}\n"
          "Point.new(-1.0);\n",
          stderr="x must be >= 0")

    check("constructor is not an instance method",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "let p = Point.new(1.0);\n"
          "p.new(2.0);\n",
          stderr="not found in Point")

    check("constructor with defaults is not an instance method",
          "struct Point { x: float; }\n"
          "impl Point { func new(x: float = 1.0) { return Point { x: x }; } }\n"
          "let p = Point.new();\n"
          "p.new();\n",
          stderr="not found in Point")

    check("constructor return type is implicit",
          "struct Point { x: float; }\n"
          "impl Point { func new(x): Point { return Point { x: x }; } }\n",
          stderr="constructor return type is implicit")

    check("constructor requires a struct type",
          "enum Color { Red; }\n"
          "impl Color { func new() { return Color.Red; } }\n",
          stderr="constructor requires a struct type")

    check("constructor cannot have decorators",
          "func dec(fn) { return fn; }\n"
          "struct Point { x: float; }\n"
          "impl Point { @dec func new(x) { return Point { x: x }; } }\n",
          stderr="constructor new cannot have decorators")

    check("constructor implicitly wraps to ref",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "let a: ref Point = Point.new(1.0);\n"
          "let b = a;\n"
          "b.x = 9.0;\n"
          "std.console.write_line(str(a.x));\n",
          stdout="9.0")

    check("struct literal implicitly wraps to ref",
          "struct Point { x: float; }\n"
          "let a: ref Point = Point { x: 1.0 };\n"
          "let b = a;\n"
          "b.x = 4.0;\n"
          "std.console.write_line(str(a.x));\n",
          stdout="4.0")

    check("struct value implicitly wraps to ref",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "let s = Point.new(1.0);\n"
          "let a: ref Point = s;\n"
          "let b = a;\n"
          "b.x = 4.0;\n"
          "std.console.write_line(str(a.x));\n"
          "std.console.write_line(str(s.x));\n",
          stdout_all=["4.0", "1.0"])

    check("ref read into an explicit value unwraps",
          "struct Point { x: float; }\n"
          "let r = ref(Point { x: 1.0 });\n"
          "let s: Point = r;\n"
          "s.x = 5.0;\n"
          "std.console.write_line(str(r.x));\n",
          stdout="1.0")

    check("ref read into an explicit value at runtime unwraps",
          "struct Point { x: float; }\n"
          "let r = ref(Point { x: 1.0 });\n"
          "let s: Point = r;\n"
          "s.x = 5.0;\n"
          "std.console.write_line(str(r.x));\n",
          stdout="1.0",
          env=OFF_ENV)

    check("ref read into a nullable value unwraps",
          "struct Point { x: float; }\n"
          "let r = ref(Point { x: 1.0 });\n"
          "let s: Point? = r;\n"
          "std.console.write_line(s == null ? \"null\" : str(s.x));\n",
          stdout="1.0")

    check("container literal unwraps ref elements",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let xs: list[Point] = [r];\n"
          "std.console.write_line(str(xs[0].x));\n"
          "let d: dict[string, Point] = {\"a\": r};\n"
          "std.console.write_line(str(d[\"a\"].x));\n",
          stdout_all=["1", "1"])

    check("container of refs keeps handles",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let xs: list[ref Point] = [r];\n"
          "std.console.write_line(std.type.kind_of(xs[0]));\n",
          stdout="userdata")

    check("whole containers do not unwrap refs",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let ys: list[ref Point] = [r];\n"
          "let zs: list[Point] = ys;\n",
          stderr="type error: expected list[Point], got list[ref Point]")

    check("index assignment unwraps refs by element type",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let xs: list[Point] = [Point { x: 0 }];\n"
          "xs[0] = r;\n"
          "std.console.write_line(std.type.kind_of(xs[0]));\n"
          "std.console.write_line(str(xs[0].x));\n",
          stdout_all=["struct", "1"])

    check("ref read into a nullable scalar unwraps",
          "let r = ref(1);\n"
          "let s = ref(\"x\");\n"
          "let i: int? = r;\n"
          "let t: string? = s;\n"
          "std.console.write_line(str(i) + t);\n",
          stdout="1x")

    check("explicit ref read copies the target",
          "struct Point { x: float; }\n"
          "let r = ref(Point { x: 1.0 });\n"
          "let s: Point = r.*;\n"
          "s.x = 5.0;\n"
          "std.console.write_line(str(r.x));\n",
          stdout="1.0")

    check("struct value implicitly wraps for a ref parameter",
          "struct Point { x: float; }\n"
          "func bump(r: ref Point): float {\n"
          "  r.x = r.x + 1.0;\n"
          "  return r.x;\n"
          "}\n"
          "let s = Point { x: 1.0 };\n"
          "std.console.write_line(str(bump(s)));\n"
          "std.console.write_line(str(s.x));\n",
          stdout_all=["2.0", "1.0"])

    check("as validates container elements",
          "let raw: any = [1, 2];\n"
          "let xs = raw as list[int];\n"
          "std.console.write_line(str(xs));\n",
          stdout="[1, 2]")

    check("as rejects mismatched container elements",
          "let raw: any = [1, \"a\"];\n"
          "let xs = raw as list[int];\n",
          stderr="cast target expects int, got string")

    check("as validates nested container elements",
          "let raw: any = [[1], [2]];\n"
          "let xs = raw as list[list[int]];\n"
          "std.console.write_line(str(xs));\n",
          stdout="[[1], [2]]")

    check("as validates dict values",
          "let raw: any = {\"a\": 1, \"b\": \"x\"};\n"
          "let d = raw as dict[string, int];\n",
          stderr="cast target expects int, got string")

    check("ref indexes as its target value in a dict",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let d: dict[ref Point, int] = {};\n"
          "d[r] = 1;\n"
          "std.console.write_line(str(d[Point { x: 1 }]));\n",
          stdout="1")

    check("ref dict keys keep the inserted snapshot",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let d = {};\n"
          "d[r] = 1;\n"
          "r.x = 2;\n"
          "std.console.write_line(str(d.has(Point { x: 2 })));\n",
          stdout="0")

    check("weak is not a dict key",
          "struct Point { x: int; }\n"
          "let r = ref(Point { x: 1 });\n"
          "let w: weak Point = r;\n"
          "let d: dict[weak Point, int] = {};\n",
          stderr="dict key type weak Point is not hashable")

    check("ref read into an enum unwraps",
          "enum Color { Red; Blue; }\n"
          "let r = ref(Color.Red);\n"
          "let c: Color = r;\n"
          "std.console.write_line(str(c));\n",
          stdout="Red")

    check("ref read into an enum at runtime unwraps",
          "enum Color { Red; Blue; }\n"
          "let r = ref(Color.Red);\n"
          "let c: Color = r;\n"
          "std.console.write_line(str(c));\n",
          stdout="Red",
          env=OFF_ENV)

    check("ref reassignment wraps a fresh constructor",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "let a = ref Point { x: 1.0 };\n"
          "a = Point.new(2.0);\n"
          "let b = a;\n"
          "b.x = 9.0;\n"
          "std.console.write_line(str(a.x));\n",
          stdout="9.0")

    check("ref field store wraps a fresh constructor",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "struct Holder { p: ref Point; }\n"
          "let h = Holder { p: Point.new(1.0) };\n"
          "h.p = Point.new(2.0);\n"
          "std.console.write_line(str(h.p.x));\n",
          stdout="2.0")

    check("ref parameter wraps a fresh constructor",
          "struct Point { x: float; }\n"
          "impl Point { func new(x) { return Point { x: x }; } }\n"
          "func bump(p: ref Point) { p.x = 9.0; }\n"
          "bump(Point.new(1.0));\n"
          "std.console.write_line(\"ok\");\n",
          stdout="ok")

    check("explicit ref conversion copies a struct value",
          "struct Point { x: float; }\n"
          "let s = Point { x: 4.0 };\n"
          "let a = ref(s);\n"
          "a.x = 5.0;\n"
          "std.console.write_line(str(s.x) + \" \" + str(a.x));\n",
          stdout="4.0 5.0")

    check("as ref T asserts an existing ref",
          "struct Point { x: float; }\n"
          "let a: any = ref Point { x: 1.0 };\n"
          "let r = a as ref Point;\n"
          "r.x = 7.0;\n"
          "std.console.write_line(str(r.x));\n",
          stdout="7.0")
    check("as ref T does not wrap a struct value",
          "struct Point { x: float; }\n"
          "let s = Point { x: 1.0 };\n"
          "let a = s as ref Point;\n",
          stderr="expected ref Point, got Point")

    check("P5.2 as is an identifier outside cast, alias and pattern slots",
          "import std;\n"
          "struct Box { as: int; }\n"
          "let as = 7;\n"
          "let b = Box { as: as };\n"
          "std.console.write_line(str(b.as));\n"
          "std.console.write_line(str(1 as float));\n"
          "std.console.write_line(str(as));\n",
          stdout="7\n1\n7")

    check("P5.2 as can be a user macro name",
          "macro as(x: expr) { #x + 100; }\n"
          "std.console.write_line(str(as!(1)));\n",
          stdout="101")

    check("P5.2 as remains the import alias separator",
          "import std.io as io;\n"
          "import {write_line as p} from std.console;\n"
          'p("alias-ok");\n',
          stdout="alias-ok")

    check("P5.2 as remains the pattern binding separator",
          'match ({"a": 1}) { case {a} as whole => '
          'std.console.write_line(str(whole["a"] + a)); }\n'
          "match (5) { case is int as n => std.console.write_line(str(n + 1)); }\n",
          stdout="2\n6")

    check("P5.3 ref is an identifier outside ref slots",
          "import std;\n"
          "let ref = 7;\n"
          "struct Box { ref: int; }\n"
          "let b = Box { ref: ref };\n"
          "std.console.write_line(str(ref));\n"
          "std.console.write_line(str(b.ref));\n",
          stdout="7\n7")

    check("P5.3 ref conversion, literal and type prefix still work",
          "struct Point { x: float; }\n"
          "let s = Point { x: 1.0 };\n"
          "let a = ref(s);\n"
          "a.x = 7.0;\n"
          "let b = ref Point { x: 2.0 };\n"
          "let c: ref Point = a;\n"
          "std.console.write_line(str(a.x + b.x + c.x));\n",
          stdout="16.0")

    check("P5.3 ref can be a user macro name",
          "macro ref(x: expr) { #x + 100; }\n"
          "std.console.write_line(str(ref!(1)));\n",
          stdout="101")

    check("ref rejects a ref handle",
          "struct Point { x: float; }\n"
          "let a = ref Point { x: 1.0 };\n"
          "let b = ref(a);\n",
          stderr="ref expects a non-ref, non-null value, got ref Point")

    check("ref rejects null",
          "let b = ref(null);\n",
          stderr="ref expects a non-ref, non-null value, got null")

    check("P5.4 weak is an identifier outside type slots",
          "import std;\n"
          "let weak = 7;\n"
          "struct Box { weak: int; }\n"
          "let b = Box { weak: weak };\n"
          "std.console.write_line(str(weak));\n"
          "std.console.write_line(str(b.weak));\n"
          "std.console.write_line(str(weak as float));\n",
          stdout="7\n7\n7")

    check("P5.4 weak type prefix still works",
          "import std;\n"
          "struct Node { value: int; }\n"
          "let n = ref Node { value: 1 };\n"
          "let w: weak Node = n;\n"
          "std.console.write_line(str(std.ref.upgrade(w) != null));\n",
          stdout="true")

    check("P5.4 weak can be a user macro name",
          "macro weak(x: expr) { #x + 100; }\n"
          "std.console.write_line(str(weak!(1)));\n",
          stdout="101")

    check("P5.5 is is an identifier outside type-test slots",
          "import std;\n"
          "let is = 7;\n"
          "struct Box { is: int; }\n"
          "let b = Box { is: is };\n"
          "std.console.write_line(str(is));\n"
          "std.console.write_line(str(b.is));\n"
          "std.console.write_line(str(is is int));\n"
          "func f(is: int) { return is + 1; }\n"
          "std.console.write_line(str(f(2)));\n"
          "std.console.write_line(str(is as float));\n",
          stdout="7\n7\ntrue\n3\n7")

    check("P5.5 is operator and type pattern still work",
          "import std;\n"
          "match (5) { case is int as n => std.console.write_line(str(n + 1)); }\n"
          "std.console.write_line(str(5 is int));\n",
          stdout="6\ntrue")

    check("P5.5 is can be a user macro name",
          "macro is(x: expr) { #x + 100; }\n"
          "std.console.write_line(str(is!(1)));\n",
          stdout="101")

    check("weak accepts a ref handle",
          "import std;\n"
          "struct Node { value: int; }\n"
          "let n = ref Node { value: 1 };\n"
          "let w: weak Node = n;\n"
          "std.console.write_line(str(std.ref.upgrade(w) != null));\n",
          stdout="true")

    check("container elements do not implicitly wrap",
          "struct Point { x: float; }\n"
          "let points: list[ref Point] = [Point { x: 1.0 }];\n",
          stderr="expected ref Point, got Point")