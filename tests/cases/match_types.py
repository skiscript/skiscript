#!/usr/bin/env python3
"""Pattern matching, enums, structs, char and byte.

Sorting cases live in tests/ski/match_types_sorting.ski.  Char and byte
cases live in tests/ski/match_types_char_byte.ski.  Enum/struct decode cases
live in tests/ski/match_types_decode.ski.
"""
import os
import tempfile

from harness import *  # noqa: F401,F403


def run_cases():
    run_ski("match_types_sorting.ski")
    run_ski("match_types_char_byte.ski")
    run_ski("match_types_decode.ski")
    check(
        "list sort golden output",
        "import std;\n"
        "std.console.write_line(std.list.sort([3, 1, 2]));\n",
        stdout="[1, 2, 3]",
    )
    check(
        "char golden output",
        "let c = 'a';\n"
        "std.console.write_line(c);\n"
        "std.console.write_line(std.type.kind_of(c));\n",
        stdout_all=["a", "char"],
    )
    check(
        "decode golden output",
        "import std;\n"
        "struct D { x: int; }\n"
        "let d = std.struct.decode({\"x\": 1}, \"D\");\n"
        "std.console.write_line(d.x);\n",
        stdout="1",
    )


    check("match as whole value",
          'match ({"a": 1}) { case {a} as whole => '
          'std.console.write_line(whole["a"] + a); }\n',
          stdout="2")
    check("match as struct",
          'struct P { x: int; }\n'
          'let p = P { x: 1 };\n'
          'match (p) { case P {x} as whole => std.console.write_line(whole.x + x); }\n',
          stdout="2")
    check("match value pattern const",
          'const IDLE = "idle";\n'
          'match (IDLE) { case == IDLE => std.console.write_line("idle"); '
          'default => std.console.write_line("no"); }\n',
          stdout="idle")
    check("match value pattern literal",
          'match (1) { case == 1 => std.console.write_line("one"); default => std.console.write_line("no"); }\n',
          stdout="one")
    check("match value pattern enum",
          'enum E { A; B; }\n'
          'match (E.A) { case == E.A => std.console.write_line("a"); default => std.console.write_line("no"); }\n',
          stdout="a")
    check("match value pattern rejects comparison",
          'match (1) { case < 1 => std.console.write_line("bad"); default => std.console.write_line("no"); }\n',
          stderr="only == is allowed in a value pattern")
    check("match multi scrutinee",
          'match (1, 2) { case [a, b] => std.console.write_line(a + b); default => std.console.write_line(0); }\n',
          stdout="3")
    check("match multi scrutinee literal",
          'match (1, 2) { case [1, 2] => std.console.write_line("pair"); '
          'default => std.console.write_line("no"); }\n',
          stdout="pair")
    check("match multi scrutinee enum",
          'enum S { Idle; }\n'
          'enum E { Msg { text: string; }; }\n'
          'match (S.Idle, E.Msg { text: "hi" }) {\n'
          '  case [S.Idle, E.Msg {text}] => std.console.write_line(text);\n'
          '  default => std.console.write_line("no");\n'
          '}\n',
          stdout="hi")
    check("match multi scrutinee needs list pattern",
          'match (1, 2) { case 1 => std.console.write_line("bad"); default => std.console.write_line("no"); }\n',
          stdout="no")

    check("enum no payload",
          'enum E { A; B; }\nstd.console.write_line(E.A);\nstd.console.write_line(E.A == E.A);\n'
          'std.console.write_line(E.A == E.B);\n',
          stdout_all=["E.A", "true", "false"])
    check("enum payload",
          'enum E { A { n: int; s: string; }; B; }\n'
          'let e = E.A { n: 1, s: "x" };\n'
          'std.console.write_line(e.n);\nstd.console.write_line(e.s);\nstd.console.write_line(e);\n',
          stdout_all=["1", "x", "E.A { n: 1, s: x }"])
    check("enum type info",
          'enum E { A; }\nstd.console.write_line(std.type.kind_of(E.A));\nstd.console.write_line(std.type.name(E.A));\n'
          'std.console.write_line(std.type.package_name(E.A));\n',
          stdout_all=["enum", "E", "main"])
    check("enum type annotation",
          'enum E { A { n: int; }; }\nlet e: E = E.A { n: 1 };\nstd.console.write_line(e.n);\n',
          stdout="1")
    check("enum variant pattern",
          'enum E { A { n: int; }; B; }\n'
          'std.console.write_line(match (E.A { n: 2 }) { '
          'case E.A {n} if n > 1 => "big"; case E.A {n} => "small"; '
          'case E.B => "b"; });\n',
          stdout="big")
    check("enum variant pattern rest",
          'enum E { A { n: int; s: string; }; }\n'
          'std.console.write_line(match (E.A { n: 1, s: "x" }) { '
          'case E.A {n, ...rest} => rest; });\n',
          stdout="{s: x}")
    check("enum field wrong variant",
          'enum E { A { n: int; }; B; }\nstd.console.write_line(E.B.n);\n',
          stderr="field n not found in E.B")
    check("enum unknown variant",
          'enum E { A; }\nE.B\n', stderr="unknown enum variant E.B")
    check("enum unknown field in construction",
          'enum E { A { n: int; }; }\nE.A { m: 1 }\n',
          stderr="unknown field m in E.A")
    check("enum missing field",
          'enum E { A { n: int; }; }\nE.A {}\n',
          stderr="field n of E.A is required")
    check("enum field type mismatch",
          'enum E { A { n: int; }; }\nE.A { n: "x" }\n',
          stderr="type error: expected int, got string")
    check("enum variant repeated",
          'enum E { A; A; }\n', stderr="enum variant repeated A")
    check("enum empty payload rejected",
          'enum E { A {}; }\n', stderr="empty payload")
    check("enum json",
          'import std;\nenum E { A { n: int; }; B; }\n'
          'std.console.write_line(std.json.stringify(E.A { n: 1 }));\n'
          'std.console.write_line(std.json.stringify(E.B));\n',
          stdout_all=[
              '{"$enum":"E.A","payload":{"n":1}}',
              '{"$enum":"E.B","payload":{}}',
          ])
    check("struct json",
          'import std;\nstruct P { x: int; y: string; }\n'
          'std.console.write_line(std.json.stringify(P { x: 1, y: "a" }));\n',
          stdout='{"x":1,"y":"a"}')
    check("recursive struct json",
          'import std;\nstruct Node { value: int; next: Node?; }\n'
          'std.console.write_line(std.json.stringify(Node { value: 1, next: null }));\n',
          stdout='{"value":1,"next":null}')
    check("enum nested in match",
          'enum E { A { n: int; }; }\n'
          'std.console.write_line(match (E.A { n: 3 }) { '
          'case E.A {n} => match (n) { case 3 => "three"; default => "no"; }; '
          'default => "no"; });\n',
          stdout="three")
    check("enum self reference",
          'enum Expr { Add { l: Expr; r: Expr; }; Num { n: int; }; }\n'
          'let e = Expr.Add { l: Expr.Num { n: 1 }, r: Expr.Num { n: 2 } };\n'
          'std.console.write_line(match (e) { case Expr.Add {l, r} => "add"; '
          'default => "other"; });\n',
          stdout="add")
    check("struct self reference",
          'struct Node { value: int; next: Node?; }\n'
          'let n = Node { value: 1, next: null };\n'
          'let m = Node { value: 2, next: n };\n'
          'std.console.write_line(m.value);\nstd.console.write_line(m.next.value);\nstd.console.write_line(m.next.next);\n',
          stdout_all=["2", "1", "null"])
    check("struct nullable type mismatch",
          'struct Node { next: Node?; }\nNode { next: 1 }\n',
          stderr="type error: expected Node?, got int")
    check("nullable int",
          'let x: int? = null;\nlet y: int? = 3;\nlet z: int?;\n'
          'std.console.write_line(x);\nstd.console.write_line(y);\nstd.console.write_line(z);\n',
          stdout_all=["null", "3", "null"])
    check("nullable type mismatch",
          'let x: int? = "s";\n', stderr="type error: expected int?, got string")
    check("struct cycle rejected",
          'struct Node { value: int; next: Node?; }\n'
          'let a = Node { value: 1, next: null };\n'
          'let b = Node { value: 2, next: null };\n'
          'a.next = b;\nb.next = a;\n',
          stderr="recursive value would create a cycle")
    check("struct indirect cycle rejected",
          'struct Node { value: int; kids: list; }\n'
          'let a = Node { value: 1, kids: [] };\n'
          'let b = Node { value: 2, kids: [] };\n'
          'a.kids = [b];\nb.kids = [a];\n',
          stderr="recursive value would create a cycle")
    check("struct dag sharing allowed",
          'struct Node { value: int; next: Node?; }\n'
          'let c = Node { value: 3, next: null };\n'
          'let a = Node { value: 1, next: c };\n'
          'let b = Node { value: 2, next: c };\n'
          'std.console.write_line(a.next.value);\nstd.console.write_line(b.next.value);\n',
          stdout_all=["3", "3"])
    check("struct self assignment rejected",
          'struct Node { value: int; next: Node?; }\n'
          'let a = Node { value: 1, next: null };\n'
          'a.next = a;\n',
          stderr="recursive value would create a cycle")

    check("destructure dict shorthand",
          'let {a, b} = {"a": 1, "b": 2};\nstd.console.write_line(a);\nstd.console.write_line(b);\n',
          stdout_all=["1", "2"])
    check("destructure dict alias",
          'let {a: x} = {"a": 9};\nstd.console.write_line(x);\n', stdout="9")
    check("destructure dict string key",
          'let {"a-b": x} = {"a-b": 7};\nstd.console.write_line(x);\n', stdout="7")
    check("destructure dict rest",
          'let {a, ...rest} = {"a": 1, "b": 2, "c": 3};\nstd.console.write_line(rest);\n',
          stdout="{b: 2, c: 3}")
    check("destructure list",
          'let [a, b] = [1, 2];\nstd.console.write_line(a + b);\n', stdout="3")
    check("destructure list rest",
          'let [h, ...t] = [1, 2, 3];\nstd.console.write_line(h);\nstd.console.write_line(t);\n',
          stdout_all=["1", "[2, 3]"])
    check("destructure nested",
          'let {user: {name}} = {"user": {"name": "alice"}};\nstd.console.write_line(name);\n',
          stdout="alice")
    check("destructure struct",
          'struct P { x: int; y: int; }\n'
          'let pt = P { x: 1, y: 2 };\n'
          'let P {x, y} = pt;\nstd.console.write_line(x + y);\n',
          stdout="3")
    check("destructure missing key",
          'let {missing} = {};\n',
          stderr="destructuring pattern did not match dict")
    check("destructure list length mismatch",
          'let [a, b] = [1];\n',
          stderr="destructuring pattern did not match list")
    check("destructure repeated symbol",
          'let a = 1;\nlet {a} = {"a": 2};\n', stderr="symbol repeated a")
    check("destructure const read-only",
          'const {a} = {"a": 1};\na = 2;\n',
          stderr="cannot assign to constant a")
    check("destructure let writable",
          'let {a} = {"a": 1};\na = 2;\nstd.console.write_line(a);\n', stdout="2")
    check("destructure keeps whole via rest",
          'let d = {"a": 1, "b": 2};\nlet {a} = d;\nstd.console.write_line(d["b"]);\n',
          stdout="2")

    check("fsm embedded import",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(0, func(state, ev) { return state + ev; });\n'
          'let ctx = m.start();\n'
          'std.console.write_line(ctx.state);\n'
          'ctx = m.step(ctx, 2);\n'
          'std.console.write_line(ctx.state);\n'
          'ctx = m.run(ctx, [1, 2, 3]);\n'
          'std.console.write_line(ctx.state);\n'
          'std.console.write_line(fsm.history(ctx));\n',
          stdout_all=["0", "2", "8", "[0, 2, 3, 5, 8]"])
    check("fsm undo redo",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(0, func(state, ev) { return state + ev; });\n'
          'let ctx = m.run(m.start(), [1, 2, 3]);\n'
          'ctx = fsm.undo(ctx);\n'
          'std.console.write_line(ctx.state);\n'
          'std.console.write_line(fsm.snapshot(ctx)["redo"]);\n'
          'ctx = fsm.redo(ctx);\n'
          'std.console.write_line(ctx.state);\n',
          stdout_all=["3", "[3]", "6"])
    check("fsm large run",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(0, func(state, ev) { return state + 1; });\n'
          'let ctx = m.run(m.start(), std.utils.range(20000));\n'
          'std.console.write_line(ctx.state);\n'
          'std.console.write_line((fsm.history(ctx)).length());\n',
          stdout_all=["20000", "20001"])
    check("fsm branch clears redo",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(0, func(state, ev) { return state + ev; });\n'
          'let ctx = m.run(m.start(), [1, 2, 3]);\n'
          'ctx = fsm.undo(ctx);\n'
          'ctx = m.step(ctx, 10);\n'
          'std.console.write_line(ctx.state);\n'
          'std.console.write_line(fsm.snapshot(ctx)["redo"]);\n'
          'std.console.write_line(fsm.history(ctx));\n',
          stdout_all=["13", "[]", "[0, 1, 3, 13]"])
    check("fsm alias import",
          'import fsm.fsm as f;\n'
          'let m = f.define(7, func(ctx, ev) { return ctx; });\n'
          'std.console.write_line(m.initial());\n',
          stdout="7")
    check("fsm invalid step",
          'import fsm.fsm as fsm;\nfsm.define(0, 1);\n',
          stderr="uncaught fail: step must be callable")
    check("fsm private helper hidden",
          'import fsm.fsm as fsm;\nstd.console.write_line(fsm._internal());\n',
          stderr="key not found")
    check("fsm package-private field hidden",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(7, func(ctx, ev) { return ctx; });\n'
          'let ctx = m.start();\n'
          'std.console.write_line(ctx._history);\n',
          stderr="private member _history")
    check("fsm coexists with std",
          'import std;\nimport fsm.fsm as fsm;\n'
          'std.console.write_line(std.regex.match("a+", "a"));\n'
          'std.console.write_line(fsm.define(5, func(ctx, ev) { return ctx; }).initial());\n',
          stdout_all=["true", "5"])
    check("std.enum.decode rejects non-enum",
          'import std;\nstd.enum.decode({"a": 1});\n',
          stderr="std.enum.decode expects an enum object")
    check("std.enum.tag errors",
          'import std;\nenum E { A; }\nstd.enum.tag(1);\n',
          stderr="std.enum.tag expects an enum value")
    check("std.enum.tag unknown variant",
          'import std;\nenum E { A; }\nstd.enum.tag("E", "Nope");\n',
          stderr="unknown enum variant E.Nope")

    with tempfile.TemporaryDirectory() as tmp:
        def write(rel, text):
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            return path

        write("aa.ski",
              "package aa { export enum E { A { n: int; }; } }\n")
        main = write(
            "main.ski",
            "import std;\n"
            "import aa;\n"
            "enum E { A { n: int; }; }\n"
            'let v = {"$enum": "E.A", "payload": {"n": 1}};\n'
            'std.console.write_line(std.enum.tag(std.enum.decode(v, "main.E")));\n'
            'std.console.write_line(std.enum.tag(std.enum.decode(v, "aa.E")));\n')
        proc = run_file(main)
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == [
            "main.E.A",
            "aa.E.A",
        ], proc.stdout

    check("std.struct.decode missing field",
          'import std;\nstruct P { x: int; }\n'
          'std.struct.decode({}, "P");\n',
          stderr="missing field x in P")
    check("std.struct.decode unknown field",
          'import std;\nstruct P { x: int; }\n'
          'std.struct.decode({"x": 1, "y": 2}, "P");\n',
          stderr="unknown field y in P")
    check("std.struct.decode type mismatch",
          'import std;\nstruct P { x: int; }\n'
          'std.struct.decode({"x": "s"}, "P");\n',
          stderr="P.x expects int, got string")
    check("std.struct.decode unknown option",
          'import std;\nstruct C { x: int = 1; }\n'
          'std.struct.decode({}, "C", {"default": true});\n',
          stderr="unknown option default")
    check("std.enum.decode type hint mismatch",
          'import std;\nenum E { A { n: int; }; }\n'
          'enum F { A { n: int; }; }\n'
          'std.enum.decode({"$enum": "F.A", "payload": {"n": 1}}, "E");\n',
          stderr="does not match expected main.E")
    check("std.enum.decode unknown type hint",
          'import std;\nenum E { A { n: int; }; }\n'
          'std.enum.decode({"$enum": "E.A", "payload": {"n": 1}}, "Nope");\n',
          stderr="unknown or ambiguous enum type Nope")
    check("fsm snapshot restore",
          'import fsm.fsm as fsm;\n'
          'let m = fsm.define(0, func(s, e) { return s + e; });\n'
          'let ctx = m.run(m.start(), [1, 2, 3]);\n'
          'let ctx2 = fsm.restore(fsm.snapshot(ctx));\n'
          'std.console.write_line(ctx2.state);\nstd.console.write_line(fsm.history(ctx2));\n',
          stdout_all=["6", "[0, 1, 3, 6]"])
    check("fsm on_transition trace",
          "import std;\nimport fsm.fsm as fsm;\n"
          "let trail = [];\n"
          "let m = fsm.define(0, func(s, e) { return s + e; },\n"
          "  func(from, ev, to) { "
          "trail = std.list.append(trail, [from, ev, to]); });\n"
          "let ctx = m.run(m.start(), [1, 2]);\n"
          "std.console.write_line(ctx.state);\nstd.console.write_line(trail);\n",
          stdout_all=["3", "[[0, 1, 1], [1, 2, 3]]"])
    check("fsm on_transition must be callable",
          "import fsm.fsm as fsm;\n"
          "fsm.define(0, func(s, e) { return s; }, 1);\n",
          stderr="on_transition must be callable")
    check("fsm enum step type check",
          "import std;\nimport fsm.fsm as fsm;\n"
          "enum S { A; B; }\n"
          "let m = fsm.define(S.A, func(s, e) { return \"x\"; });\n"
          "m.step(m.start(), 1);\n",
          stderr="step must return S, got string string")
    check("fsm struct step type check",
          "import std;\nimport fsm.fsm as fsm;\n"
          "struct P { x: int; }\n"
          "struct Q { y: int; }\n"
          "let m = fsm.define(P { x: 1 }, func(s, e) { return Q { y: 2 }; });\n"
          "m.step(m.start(), 1);\n",
          stderr="step must return P, got struct Q")
    check("fsm json snapshot",
          'import std;\nimport fsm.fsm as fsm;\n'
          'enum S { Idle; Count { n: int; }; Done; }\n'
          'let m = fsm.define(S.Idle, func(state, ev) {\n'
          '  return match ([state, ev]) {\n'
          '    case [S.Idle, "inc"] => S.Count { n: 1 };\n'
          '    case [S.Count {n}, "inc"] => S.Count { n: n + 1 };\n'
          '    case [S.Count {n}, "done"] => S.Done;\n'
          '    default => state;\n'
          '  };\n'
          '});\n'
          'let ctx = m.run(m.start(), ["inc", "inc", "done"]);\n'
          'let json = std.json.stringify(fsm.snapshot(ctx));\n'
          'let ctx2 = fsm.restore(std.json.parse(json));\n'
          'std.console.write_line(ctx2.state);\nstd.console.write_line(fsm.history(ctx2));\n',
          stdout_all=["S.Done", "[S.Idle, S.Count { n: 1 }, S.Count { n: 2 }, S.Done]"])
    check("fsm struct snapshot with decoder",
          'import std;\nimport fsm.fsm as fsm;\n'
          'struct S { n: int; }\n'
          'let m = fsm.define(S { n: 0 }, func(state, ev) {\n'
          '  return S { n: state.n + ev };\n'
          '});\n'
          'let ctx = m.run(m.start(), [1, 2, 3]);\n'
          'let json = std.json.stringify(fsm.snapshot(ctx));\n'
          'let ctx2 = fsm.restore(std.json.parse(json), '
          'func(v) { return std.struct.decode(v, "S"); });\n'
          'std.console.write_line(ctx2.state.n);\nstd.console.write_line(fsm.history(ctx2));\n',
          stdout_all=["6", "[S { n: 0 }, S { n: 1 }, S { n: 3 }, S { n: 6 }]"])
    check("list sort mixed types rejected",
          'import std;\nstd.list.sort([1, "a"]);\n',
          stderr="std.list.sort expects all numbers, strings, chars, or bytes")
    check("list sort comparator must return int",
          'import std;\nstd.list.sort([1, 2], '
          'func(a, b) { return "x"; });\n',
          stderr="std.list.sort comparator must return int, got string")
    check("char invalid empty",
          "''\n", stderr="empty character literal")
    check("char invalid multi",
          "'ab'\n", stderr="exactly one character")
    check("char invalid surrogate",
          r"'\u{D800}'" + "\n", stderr="not a Unicode scalar value")
    check("char invalid range",
          r"'\u{110000}'" + "\n", stderr="not a Unicode scalar value")
    check("char conversion error",
          "char(\"ab\")\n", stderr="char() expects exactly one UTF-8 character")
    check("byte range error",
          "byte(256)\n", stderr="byte() value out of range")
    check("byte negative range error",
          "byte(-1)\n", stderr="byte() value out of range")
    check("char to byte out of range",
          "byte('你')\n", stderr="byte() value out of range")
    check("char needs byte() for byte target",
          "let b: byte = 'A';\n", stderr="expected byte, got char")
    check("float needs int() for int target",
          "let i: int = 1.5;\n", stderr="type error: expected int, got float")
    check("int needs char() for char target",
          "let c: char = 65;\n", stderr="type error: expected char, got int")
    check("char explicit negative range error",
          "char(-1)\n", stderr="char() codepoint out of range")
    check("char explicit high range error",
          "char(1114112)\n", stderr="char() codepoint out of range")
    check("byte shift count range",
          "byte(1) << 8\n", stderr="shift count 8 out of range")
    check("byte literal high range error",
          "let b: byte = 256;\n",
          stderr="byte literal 256 out of range")
    check("byte literal negative range error",
          "let b: byte = -1;\n",
          stderr="byte literal -1 out of range")
    check("byte rejects non-literal int",
          "let x = 5;\n"
          "let b: byte = x;\n",
          stderr="expected byte, got int")
    check("byte parameter literal out of range",
          "func f(x: byte) { return int(x); }\n"
          "f(256);\n",
          stderr="byte literal 256 out of range")
    check("byte runtime int conversion out of range",
          "let x = 300;\n"
          "let b: byte = x;\n",
          env=dict(os.environ, SKI_TYPECHECK="off"),
          stderr="byte value 300 out of range")
    check("char from bytes error",
          'std.bytes.to_char(std.bytes.from_string("ab"))\n',
          stderr="char_from_bytes expects exactly one UTF-8 character")
    check("dict large lookup and order",
          "import std;\nlet d = {};\n"
          "for (let i in std.utils.range(200)) { d[i] = i * 2; }\n"
          "std.console.write_line((d).length());\nstd.console.write_line(d[100]);\nstd.console.write_line(std.dict.keys(d)[0]);\n"
          "std.console.write_line(std.dict.keys(d)[199]);\n",
          stdout_all=["200", "200", "0", "199"])
    check("dict scalar keys",
          "import std;\n"
          "let d = {1: 'i', true: 'b', 's': 's', 'a': 'c', "
          "byte(65): 'y', std.bytes.from_hex(\"00\"): 'x', null: 'n'};\n"
          "std.console.write_line(d[1]); std.console.write_line(d[true]); std.console.write_line(d['s']); std.console.write_line(d['a']);\n"
          "std.console.write_line(d[byte(65)]); std.console.write_line(d[std.bytes.from_hex(\"00\")]); std.console.write_line(d[null]);\n",
          stdout_all=["i", "b", "s", "c", "y", "x", "n"])
    check("dict float key",
          "let d = {1.5: 1, 1: 2, 2.5: 3};\n"
          "std.console.write_line(d[1.5]);\nstd.console.write_line(d[1.0]);\nstd.console.write_line(d[2.5]);\n"
          "std.console.write_line((d).length());\n",
          stdout_all=["1", "2", "3", "3"])
    check("dict list key rejected",
          "{[1]: 1}\n",
          stderr="dict key must be int, float (not NaN), bool, string, char, byte, bytes, null, an immutable tuple of these, or a hashable struct/enum, got list")
    check("dict struct key",
          "struct P { x: int; }\n"
          "let d = {P { x: 1 }: 'a'};\n"
          "std.console.write_line(d[P { x: 1 }]);\n",
          stdout_all=["a"])
    check("dict nested struct key",
          "struct Inner { id: int; }\n"
          "struct Outer { inner: Inner; tag: string; }\n"
          'let k = Outer { inner: Inner { id: 1 }, tag: "x" };\n'
          "let d = {k: true};\n"
          'std.console.write_line(d[Outer { inner: Inner { id: 1 }, tag: "x" }]);\n',
          stdout_all=["true"])
    check("dict struct key snapshot after mutation",
          "import std;\n"
          "struct Key { id: int; }\n"
          "let k = Key { id: 1 };\n"
          "let d = {k: 42};\n"
          "k.id = 2;\n"
          "std.console.write_line(d[Key { id: 1 }]);\n"
          "std.console.write_line(std.dict.has(d, k));\n",
          stdout_all=["42", "0"])
    check("dict struct with mutable field rejected",
          "struct P { xs: list[int]; }\n"
          "{P { xs: [1] }: 1}\n",
          stderr="dict key must be int, float (not NaN), bool, string, char, byte, bytes, null, an immutable tuple of these, or a hashable struct/enum")
    check("dict enum key",
          "enum E { A; B { id: int; } }\n"
          "let d = {E.A: 'a', E.B { id: 1 }: 'b'};\n"
          "std.console.write_line(d[E.A]);\n"
          "std.console.write_line(d[E.B { id: 1 }]);\n",
          stdout_all=["a", "b"])
    check("dict enum mutable payload rejected",
          "enum E { A { xs: list[int]; } }\n"
          "{E.A { xs: [1] }: 1}\n",
          stderr="dict key must be int, float (not NaN), bool, string, char, byte, bytes, null, an immutable tuple of these, or a hashable struct/enum")
    check("dict tuple keys",
          "let d = {(1, 'a'): 10, (2, 'b'): 20};\n"
          "std.console.write_line(d[(1, 'a')]);\n"
          "d[(3, 'c')] = 30;\n"
          "std.console.write_line(d[(3, 'c')]);\n"
          "std.console.write_line((d).length());\n",
          stdout_all=["10", "30", "3"])
    check("dict nested tuple keys",
          "let d = {((1, 2), 'x'): true};\n"
          "std.console.write_line(d[((1, 2), 'x')]);\n",
          stdout_all=["true"])
    check("dict large tuple keys",
          "let d = {};\n"
          "let i = 0;\n"
          "while (i < 40) { d[(i, i + 1)] = i; i = i + 1; }\n"
          "std.console.write_line(d[(20, 21)]);\n"
          "std.console.write_line((d).length());\n"
          "std.console.write_line(d[(39, 40)]);\n",
          stdout_all=["20", "40", "39"])
    check("dict tuple mutable element rejected",
          "{(1, [2]): 1}\n",
          stderr="dict key must be int, float (not NaN), bool, string, char, byte, bytes, null, an immutable tuple of these, or a hashable struct/enum")
    check("dict tuple float element",
          "let d = {(1, 2.0): 1, (3, 4.5): 2};\n"
          "std.console.write_line(d[(1, 2)]);\nstd.console.write_line(d[(3.0, 4.5)]);\n"
          "std.console.write_line((d).length());\n",
          stdout_all=["1", "2", "2"])
    check("tuple index assignment rejected",
          "let t = (1, 2);\nt[0] = 9;\n",
          stderr="cannot modify an immutable tuple")
    check("tuple concatenation remains hashable",
          "let a = (1, 2);\nlet b = (3, 4);\nlet c = a + b;\n"
          "std.console.write_line({c: true}[(1, 2, 3, 4)]);\n"
          "let xs = [1, 2];\nlet ys = [3, 4];\nlet zs = xs + ys;\n"
          "zs[0] = 9;\nstd.console.write_line(zs);\n"
          "let mixed = [0] + (1, 2);\nstd.console.write_line(mixed);\nstd.console.write_line(a);\n",
          stdout_all=["true", "[9, 2, 3, 4]", "[0, 1, 2]", "(1, 2)"])

    check("match type pattern",
          'std.console.write_line(match (5) { case is int => "int"; '
          'case is string => "string"; default => "other"; });\n'
          'std.console.write_line(match ("x") { case is int => "int"; '
          'case is string => "string"; default => "other"; });\n',
          stdout_all=["int", "string"])
    check("match type pattern as",
          'std.console.write_line(match (5) { case is int as n => n + 1; '
          'default => 0; });\n',
          stdout="6")
    check("match type pattern struct",
          'struct P { x: int; }\n'
          'let p = P { x: 3 };\n'
          'std.console.write_line(match (p) { case is P as value => value.x; '
          'case is int => -1; default => 0; });\n',
          stdout="3")
    check("match enum exhaustive",
          'enum E { A; B; }\n'
          'let e = E.B;\n'
          'std.console.write_line(match (e) { case E.A => 1; case E.B => 2; });\n',
          stdout="2")
    check("match enum exhaustive type",
          'enum E { A; B; }\n'
          'let e = E.A;\n'
          'std.console.write_line(match (e) { case is E => 9; });\n',
          stdout="9")
    check("match enum missing variant",
          'enum E { A; B; }\n'
          'let e = E.A;\n'
          'match (e) { case E.A => 1; }\n',
          stderr="match is not exhaustive: missing E.B")
    check("match enum guarded arm not exhaustive",
          'enum E { A; B; }\n'
          'let e = E.A;\n'
          'match (e) { case E.A if true => 1; }\n',
          stderr="match is not exhaustive: missing E.A, E.B")

    check("match or pattern",
          'std.console.write_line(match (2) { case 1 | 2 | 3 => "small"; default => "other"; });\n'
          'std.console.write_line(match ("b") { case "a" | "b" => "ab"; default => "x"; });\n',
          stdout_all=["small", "ab"])
    check("match range pattern",
          'std.console.write_line(match (3) { case 1..5 => "low"; case 6..9 => "high"; '
          'default => "other"; });\n'
          'std.console.write_line(match (7) { case 1..5 => "low"; case 6..9 => "high"; '
          'default => "other"; });\n',
          stdout_all=["low", "high"])
    check("match enum or exhaustive",
          'enum E { A; B; C; }\n'
          'let e = E.B;\n'
          'std.console.write_line(match (e) { case E.A | E.B | E.C => "all"; });\n',
          stdout="all")
    check("match enum or missing variant",
          'enum E { A; B; C; }\n'
          'let e = E.A;\n'
          'match (e) { case E.A | E.B => 1; }\n',
          stderr="match is not exhaustive: missing E.C")
    check("function parameter destructuring",
          'func sum([a, b]) { return a + b; }\n'
          'func pair({x, y}) { return x * y; }\n'
          'struct P { x: int; y: int; }\n'
          'func point(P {x, y}) { return x + y; }\n'
          'func rest([h, ...t]) { return str(h) + ":" + str((t).length()); }\n'
          'std.console.write_line(sum([2, 3]));\n'
          'std.console.write_line(pair({"x": 3, "y": 4}));\n'
          'std.console.write_line(point(P { x: 5, y: 6 }));\n'
          'std.console.write_line(rest([9, 8, 7]));\n',
          stdout_all=["5", "12", "11", "9:2"])
    check("function parameter destructuring mismatch",
          'func f([a, b]) { return a + b; }\n'
          'f([1]);\n',
          stderr="function parameter does not match its pattern")
    check("function parameter destructuring uses compiled pattern",
          'func sum([a, b]) { return a + b; }\n'
          'func pair({x, y}) { return x * y; }\n'
          'func rest([h, ...t]) { return str(h) + ":" + str((t).length()); }\n'
          'std.console.write_line(sum([2, 3]));\n'
          'std.console.write_line(pair({"x": 3, "y": 4}));\n'
          'std.console.write_line(rest([9, 8, 7]));\n',
          stdout_all=["5", "12", "9:2"],
          env=dict(os.environ, SKI_VM="1", SKI_VM_DEBUG="1"),
          not_stderr="fallback parameter pattern")

    check("function parameter patterns bind in vm frames",
          'import std;\n'
          'struct P { x: int; y: int; }\n'
          'func nested([[a, b], {x, y}]) { return a + b + x + y; }\n'
          'func rest([h, ...t]) { return h * (t).length(); }\n'
          'func point(P {x, y}) { return x * y; }\n'
          'func rec([n, acc]) {\n'
          '  if (n <= 0) { return acc; }\n'
          '  return rec([n - 1, acc + n]);\n'
          '}\n'
          'func aspat([a as whole]) { return (whole).length() + a[0]; }\n'
          'std.console.write_line(str(nested([[1, 2], {"x": 3, "y": 4}])));\n'
          'std.console.write_line(str(rest([5, 1, 2])));\n'
          'std.console.write_line(str(point(P { x: 3, y: 4 })));\n'
          'std.console.write_line(str(rec([4, 0])));\n'
          'std.console.write_line(str(aspat([[7]])));\n',
          stdout_all=["10", "10", "12", "10", "8"],
          env=dict(os.environ, SKI_VM="1", SKI_VM_STATS="1"),
          stderr="calls=")

    check("match or pattern binding rollback",
          'std.console.write_line(match ([1, 2]) { case [a] | [a, b] => a + b; '
          'default => 0; });\n'
          'std.console.write_line(match ({"x": 1}) { case {x: a, y: b} | {x: a} => a; '
          'default => 0; });\n',
          stdout_all=["3", "1"])
