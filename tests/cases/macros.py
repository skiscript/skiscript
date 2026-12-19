#!/usr/bin/env python3
"""Tests for built-in AST macros."""

import os
import subprocess
import tempfile

from harness import BIN, check, run, run_file, run_ski


def run_cases():
    run_ski("macros_assert.ski")
    run_ski("macros_capture.ski")
    run_ski("macros_iter.ski")

    proc = run(
        "import std;\n"
        'func boom() { std.error.fail!("must not run"); }\n'
        'std.log.set_level("error");\n'
        'std.log.log!(info, "hidden", {"x": boom()});\n'
        'std.console.write_line("guard-ok");\n'
    )
    assert proc.returncode == 0, proc.stderr
    assert proc.stdout.splitlines() == ["guard-ok"], proc.stdout

    proc = run(
        "import std;\n"
        'std.log.set_level("trace");\n'
        'std.log.log!(info, "visible", {"x": 3});\n'
    )
    assert proc.returncode == 0, proc.stderr
    assert " INFO  visible x=3" in proc.stderr, proc.stderr

    proc = run(
        "import std;\n"
        'std.log.set_level("error");\n'
        'std.log.log!(error, "bad", {"x": 1});\n'
        'let v = std.log.log!(info, "guarded");\n'
        'std.console.write_line(str(v));\n'
    )
    assert proc.returncode == 0, proc.stderr
    assert " ERROR bad x=1" in proc.stderr, proc.stderr
    assert proc.stdout.splitlines() == ["null"], proc.stdout

    proc = run(
        "import std;\n"
        'let lg = std.log.new({"output": std.log.Output.Stdout, "level": "trace", '
        '"name": "macro"});\n'
        'std.log.log_to!(lg, debug, "to logger", {"k": 1});\n'
    )
    assert proc.returncode == 0, proc.stderr
    assert "DEBUG macro: to logger k=1" in proc.stdout, proc.stdout

    proc = run(
        "import std;\n"
        'let lg = std.log.new({"output": std.log.Output.Stdout, "level": "trace"});\n'
        'func get_logger() {\n'
        '  std.console.write_line("get");\n'
        '  return lg;\n'
        '}\n'
        'std.log.log_to!(get_logger(), debug, "once");\n'
    )
    assert proc.returncode == 0, proc.stderr
    assert sum(line == "get" for line in proc.stdout.splitlines()) == 1, \
        proc.stdout

    check(
        "macro unary not preserved",
        'import std;\nstd.console.write_line(str(!(1 == 2)));\n',
        stdout="true",
    )
    check(
        "unknown macro",
        "import std;\nfoo!(1);\n",
        stderr="is not a known built-in or user-defined macro",
    )
    for alias in ("trace", "debug", "info", "warn", "error", "log", "log_to"):
        check(
            f"logging macro alias {alias}! is not a default binding",
            f'import std;\n{alias}!("x");\n',
            stderr="is not a known built-in or user-defined macro",
        )
    check(
        "iter! is not a default binding",
        'import std;\niter!([1, 2, 3]);\n',
        stderr="is not a known built-in or user-defined macro",
    )
    check(
        "macro wrong arity",
        'import std;\nstd.log.log!();\n',
        stderr="macro expects more expression arguments",
    )
    check(
        "macro mixed invocation rejects block",
        'import std;\nstd.log.log!(info, "x") { std.console.write_line(1); };\n',
        stderr="does not accept a block",
    )
    check(
        "log macro level must be an identifier",
        'import std;\nstd.log.log!("info", "x");\n',
        stderr="ident fragment expects a plain identifier",
    )
    check(
        "log macro rejects unknown level at expansion",
        'import std;\nstd.log.log!(verbose, "x");\n',
        stderr="unknown macro ident value: verbose",
    )
    check(
        "log_to macro rejects unknown level at expansion",
        'import std;\n'
        'let lg = std.log.new({});\n'
        'std.log.log_to!(lg, verbose, "x");\n',
        stderr="unknown macro ident value: verbose",
    )
    check(
        "removed level macro path",
        'import std;\nstd.log.info!("x");\n',
        stderr="macro std.log.info is not a known",
    )

    check(
        "canonical log macro path",
        'import std;\n'
        'std.log.set_level("error");\n'
        'std.log.log!(error, "bad");\n'
        'std.console.write_line("log-ok");\n',
        stdout="log-ok",
        stderr=" ERROR bad",
    )
    check(
        "canonical log_to macro path",
        'import std;\n'
        'let lg = std.log.new({"output": std.log.Output.Stdout, "level": "trace", '
        '"name": "macro"});\n'
        'std.log.log_to!(lg, debug, "canonical", {"k": 2});\n',
        stdout="DEBUG macro: canonical k=2",
    )
    check(
        "canonical capture and control macros",
        'import std;\n'
        'let r = std.result.capture! { std.error.fail!("bad"); };\n'
        'std.console.write_line(str(std.result.is_err(r)));\n',
        stdout="true",
    )
    check(
        "zero-argument and single-name macro shorthand",
        'import std;\n'
        'let r = capture! { fail!; };\n'
        'std.console.write_line(str(std.result.is_err(r)));\n'
        'let msg = "boom";\n'
        'let s = capture! { fail! msg; };\n'
        'std.console.write_line(str(std.result.is_err(s)));\n',
        stdout_all=["true", "true"],
    )
    check(
        "recover macro shorthand and canonical path",
        'import std;\n'
        'func boom(): int { std.error.fail!("x"); }\n'
        'let seven = 7;\n'
        'let a = boom() on error(e) { recover! seven; };\n'
        'let b = boom() on error(e) { std.error.recover!(7); };\n'
        'std.console.write_line(str(a));\n'
        'std.console.write_line(str(b));\n',
        stdout_all=["7", "7"],
    )
    check(
        "wait macro shorthand and canonical path",
        'func f(): int { return 42; }\n'
        'let t = launch f();\n'
        'let u = launch f();\n'
        'std.console.write_line(str(wait!(t)));\n'
        'std.console.write_line(str(wait! u));\n'
        'let v = launch f();\n'
        'std.console.write_line(str(std.task.wait!(v)));\n',
        stdout_all=["42", "42", "42"],
    )
    check(
        "await! is a macro callee, not the contextual keyword",
        'await!(1);\n',
        stderr="macro await is not a known built-in or user-defined macro",
    )
    check(
        "control macro rejects block",
        'import std;\nfail! { std.console.write_line(1); };\n',
        stderr="does not accept a block",
    )
    check(
        "control macro rejects extra arguments",
        'import std;\nstd.error.fail!(1, 2);\n',
        stderr="expects 0 or 1 arguments",
    )
    check(
        "wait macro requires one argument",
        'import std;\nwait!();\n',
        stderr="expects 1 expression argument",
    )

    # User-defined macros (P4 v1).
    check(
        "user macro expr fragment",
        'macro twice(x: expr) { return #x * 2; }\n'
        'func test(): int { return twice!(1 + 2); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="6",
    )
    check(
        "user macro preserves generic type arguments in expr fragment",
        'func identity[T any](x: T): T { return x; }\n'
        'macro keep(x: expr) { #x; }\n'
        'func test(): int {\n'
        '  let g = keep!(identity[int]);\n'
        '  return g(7);\n'
        '}\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro ident and block fragments",
        'macro set_name(name: ident, value: expr, body: block) {\n'
        '  let #name = #value;\n'
        '  #body\n'
        '  return #name;\n'
        '}\n'
        'func test(): int {\n'
        '  let outer = 100;\n'
        '  return set_name!(v, 1 + 2) { std.console.write_line(str(outer)); };\n'
        '}\n'
        'std.console.write_line(str(test()));\n',
        stdout="100\n3",
    )
    check(
        "user macro ident paste with literal suffix",
        'macro make(a: ident) {\n'
        '  let #a ## _count = 7;\n'
        '  return #a ## _count;\n'
        '}\n'
        'func test(): int { return make!(user); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro ident paste with ident fragment",
        'macro make(a: ident, b: ident) {\n'
        '  let #a ## #b = 9;\n'
        '  return #a ## #b;\n'
        '}\n'
        'func test(): int { return make!(user, count); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="9",
    )
    check(
        "user macro stringify ident fragment",
        'macro label(n: ident) {\n'
        '  println(#(n));\n'
        '}\n'
        'label!(user_count);\n',
        stdout="user_count",
    )
    check(
        "user macro stringify rejects expr fragment",
        'macro label(x: expr) { println(#(x)); }\n'
        'func test() { label!(1); }\n'
        'test();\n',
        stderr="macro stringify requires an ident fragment",
    )
    check(
        "user macro constrained ident accepts listed values",
        'macro emit_level(level: ident[fast, safe], msg: expr) {\n'
        '  println(#(level) + ": " + #msg);\n'
        '}\n'
        'emit_level!(fast, "hi");\n',
        stdout="fast: hi",
    )
    check(
        "user macro constrained ident rejects unlisted values",
        'macro emit_level(level: ident[fast, safe], msg: expr) {\n'
        '  println(#(level) + ": " + #msg);\n'
        '}\n'
        'emit_level!(slow, "hi");\n',
        stderr="unknown macro ident value: slow",
    )
    check(
        "user macro constrained ident also guards paste",
        'let safe_mode = 4;\n'
        'macro mode(n: ident[fast, safe]) { return #n ## _mode; }\n'
        'func test(): int { return mode!(safe); }\n'
        'println(str(test()));\n',
        stdout="4",
    )
    check(
        "user macro expr lvalue constraint accepts lvalue",
        'macro setv(x: expr[lvalue], v: expr) { #x = #v; }\n'
        'func test(): int { let a = 1; setv!(a, 7); return a; }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro expr lvalue constraint rejects expression",
        'macro setv(x: expr[lvalue], v: expr) { #x = #v; }\n'
        'func test(): int { setv!(1 + 2, 7); return 1; }\n',
        stderr="expr argument must be an lvalue",
    )
    check(
        "user macro expr const constraint accepts literal expression",
        'macro twice_const(x: expr[const]) { return #x * 2; }\n'
        'func test(): int { return twice_const!(1 + 2); }\n'
        'println(str(test()));\n',
        stdout="6",
    )
    check(
        "user macro expr const constraint accepts unary expression",
        'macro twice_const(x: expr[const]) { return #x * 2; }\n'
        'func test(): int { return twice_const!(-1 + 2); }\n'
        'println(str(test()));\n',
        stdout="2",
    )
    check(
        "user macro expr const constraint rejects variable",
        'macro twice_const(x: expr[const]) { return #x * 2; }\n'
        'func test(): int { let n = 2; return twice_const!(n); }\n',
        stderr="expr argument must be constant",
    )
    check(
        "user macro expr literal constraint accepts boolean literal",
        'macro keep_literal(x: expr[literal]) { return #x; }\n'
        'func test(): bool { return keep_literal!(true); }\n'
        'println(str(test()));\n',
        stdout="true",
    )
    check(
        "user macro expr literal constraint accepts literal",
        'macro keep_literal(x: expr[literal]) { return #x; }\n'
        'func test(): int { return keep_literal!(42); }\n'
        'println(str(test()));\n',
        stdout="42",
    )
    check(
        "user macro expr literal constraint rejects expression",
        'macro keep_literal(x: expr[literal]) { return #x; }\n'
        'func test(): int { return keep_literal!(1 + 2); }\n',
        stderr="expr argument must be a literal",
    )
    check(
        "user macro type constraint accepts listed names",
        'macro zero(T: type[int, float]) { let v: #T = 0; return v; }\n'
        'func test(): int { return zero!(int); }\n'
        'println(str(test()));\n',
        stdout="0",
    )
    check(
        "user macro type constraint rejects unlisted names",
        'macro zero(T: type[int, float]) { let v: #T = 0; return v; }\n'
        'func test(): int { return zero!(bool); }\n',
        stderr="macro type constraint failed: bool",
    )
    check(
        "user macro type constraint canonicalizes builtin names",
        'macro val(T: type[str]) { let v: #T = "ok"; return v; }\n'
        'func test(): string { return val!(string); }\n'
        'println(test());\n',
        stdout="ok",
    )
    check(
        "user macro type constraint accepts union",
        'macro take(T: type[int | string]) { 1; }\n'
        'func test(): int { return take!(int) + take!(type(string)); }\n'
        'println(str(test()));\n',
        stdout="2",
    )
    check(
        "user macro type constraint accepts intersection",
        'proto A { func a(self); }\n'
        'proto B { func b(self); }\n'
        'struct Both { func a(self) { } func b(self) { } }\n'
        'macro both(T: type[A & B]) { 1; }\n'
        'func test(): int { return both!(type(Both)); }\n'
        'println(str(test()));\n',
        stdout="1",
    )
    check(
        "user macro type constraint accepts generic instance",
        'macro listish(T: type[list]) { 1; }\n'
        'func test(): int { return listish!(type(list[int])); }\n'
        'println(str(test()));\n',
        stdout="1",
    )
    check(
        "user macro type constraint rejects union non-member",
        'macro take(T: type[int | string]) { 1; }\n'
        'func test(): int { return take!(bool); }\n',
        stderr="macro type constraint failed: bool",
    )
    check(
        "user macro type fragment accepts intersection",
        'macro idtype(T: type) { let x: #T = 1; return x; }\n'
        'func test(): int { return idtype!(type(int & int)); }\n'
        'println(str(test()));\n',
        stdout="1",
    )
    check(
        "user macro expr constraint rejects unknown value",
        'macro bad(x: expr[fast]) { return 1; }\n',
        stderr="unknown macro expr constraint: fast",
    )
    check(
        "user macro constraint rejects duplicates",
        'macro bad(n: ident[fast, fast]) { println(#(n)); }\n',
        stderr="duplicate macro constraint value: fast",
    )
    check(
        "user macro constraint rejects block fragment",
        'macro bad(b: block[fast]) { #b }\n',
        stderr="only expr, ident and type parameters support constraints",
    )
    check(
        "user macro ident paste in type position",
        'struct user_code { value: int; }\n'
        'macro check(n: ident, v: expr) { return #v is #n ## _code; }\n'
        'func test(): bool { return check!(user, 11); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="false",
    )
    check(
        "user macro ident paste rejects expr left operand",
        'macro bad(a: expr) {\n'
        '  let #a ## _count = 1;\n'
        '  return 0;\n'
        '}\n'
        'func test(): int { return bad!(1); }\n',
        stderr="identifier paste requires an ident fragment",
    )
    check(
        "user macro ident paste rejects expr right operand",
        'macro bad(a: ident, b: expr) {\n'
        '  let #a ## #b = 1;\n'
        '  return 0;\n'
        '}\n'
        'func test(): int { return bad!(x, 1); }\n',
        stderr="identifier paste requires an ident fragment",
    )
    check(
        "user macro expr list fragment",
        'func add3(a: int, b: int, c: int): int { return a + b + c; }\n'
        'macro call_all(f: expr, args: expr...) { return #f(#args...); }\n'
        'func test(): int { return call_all!(add3, 1, 2, 3); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="6",
    )
    check(
        "user macro literal multi-argument call",
        'func add2(a: int, b: int): int { return a + b; }\n'
        'macro call2(a: expr, b: expr) { return add2(#a, #b); }\n'
        'func test(): int { return call2!(20, 22); }\n'
        'println(str(test()));\n',
        stdout="42",
    )
    check(
        "user macro three literal arguments",
        'func add3(a: int, b: int, c: int): int { return a + b + c; }\n'
        'macro call3(a: expr, b: expr, c: expr) {\n'
        '  return add3(#a, #b, #c);\n'
        '}\n'
        'func test(): int { return call3!(10, 20, 30); }\n'
        'println(str(test()));\n',
        stdout="60",
    )
    check(
        "user macro nested multi-argument call",
        'macro pair(a: expr, b: expr) {\n'
        '  println(str(#a));\n'
        '  println(str(#b));\n'
        '}\n'
        'macro outer(a: expr, b: expr) { pair!(#a, #b); }\n'
        'func test(): int { outer!("left", "right"); return 0; }\n'
        'test();\n',
        stdout="left\nright",
    )
    check(
        "user macro generates route registration",
        'import std;\n'
        'import web.route;\n'
        'macro get(app: expr, path: expr, h: expr) { #app.get(#path, #h); }\n'
        'let app = route.new();\n'
        'get!(app, "/x", func(req) { return {"status": 200, "body": "ok"}; });\n'
        'println(app.dispatch({"method": "GET", "path": "/x"})["body"]);\n',
        stdout="ok",
    )
    check(
        "user macro nested call",
        'macro inc(x: expr) { #x + 1; }\n'
        'macro twice(x: expr) { inc!(#x) * 2; }\n'
        'func test(): int { return twice!(5); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="12",
    )
    check(
        "user macro hygiene",
        'macro wrap(value: expr, body: block) {\n'
        '  let tmp = #value;\n'
        '  #body\n'
        '  return tmp;\n'
        '}\n'
        'func test(): int {\n'
        '  let tmp = 100;\n'
        '  return wrap!(2) { std.console.write_line(str(tmp)); };\n'
        '}\n'
        'std.console.write_line(str(test()));\n',
        stdout="100\n2",
    )
    check(
        "user macro block positional argument",
        'macro with_value(value: expr, body: block) { #body }\n'
        'func test(): int {\n'
        '  let value = "outer";\n'
        '  return with_value!(42) {\n'
        '    println(str(value));\n'
        '    println(str(#1));\n'
        '    return #1;\n'
        '  };\n'
        '}\n'
        'println(str(test()));\n',
        stdout="outer\n42\n42",
    )
    check(
        "user macro block positional argument above nine",
        'macro many(a1: expr, a2: expr, a3: expr, a4: expr, a5: expr,\n'
        '           a6: expr, a7: expr, a8: expr, a9: expr, a10: expr,\n'
        '           a11: expr, body: block) { #body }\n'
        'func test(): int {\n'
        '  return many!(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11) {\n'
        '    println(str(#11));\n'
        '    return #2;\n'
        '  };\n'
        '}\n'
        'println(str(test()));\n',
        stdout="11\n2",
    )
    check(
        "user macro block positional argument with expr list",
        'func add4(a: int, b: int, c: int, d: int): int {\n'
        '  return a + b + c + d;\n'
        '}\n'
        'macro call_all(f: expr, args: expr..., body: block) { #body }\n'
        'func test(): int {\n'
        '  return call_all!(add4, 1, 2, 3, 4) {\n'
        '    return #2 + #3 + #4 + #5;\n'
        '  };\n'
        '}\n'
        'println(str(test()));\n',
        stdout="10",
    )
    check(
        "user macro block positional ident and type arguments",
        'macro set_name(name: ident, value: expr, body: block) { #body }\n'
        'macro make(T: type, v: expr, body: block) { #body }\n'
        'func test(): int {\n'
        '  let named = 0;\n'
        '  let typed = 0;\n'
        '  set_name!(answer, 42) {\n'
        '    let #1 = #2;\n'
        '    named = #1;\n'
        '  };\n'
        '  make!(int, 7) {\n'
        '    let x: #1 = #2;\n'
        '    typed = x;\n'
        '  };\n'
        '  return named + typed;\n'
        '}\n'
        'println(str(test()));\n',
        stdout="49",
    )
    check(
        "user macro nested blocks bind positional arguments to nearest call",
        'macro outer(value: expr, body: block) { #body }\n'
        'macro inner(value: expr, body: block) { #body }\n'
        'func test(): int {\n'
        '  return outer!(10) {\n'
        '    return inner!(#1 + 5) {\n'
        '      return #1;\n'
        '    };\n'
        '  };\n'
        '}\n'
        'println(str(test()));\n',
        stdout="15",
    )
    check(
        "user macro block positional zero is rejected",
        'macro m(v: expr, body: block) { #body }\n'
        'func test(): int { return m!(1) { return #0; }; }\n'
        'test();\n',
        stderr="invalid macro argument placeholder #0",
    )
    check(
        "user macro block positional out of range is rejected",
        'macro m(v: expr, body: block) { #body }\n'
        'func test(): int { return m!(1) { return #2; }; }\n'
        'test();\n',
        stderr="macro argument placeholder #2 is out of range",
    )
    check(
        "user macro block named placeholder is rejected",
        'macro m(v: expr, body: block) { #body }\n'
        'func test(): int { return m!(1) { return #v; }; }\n'
        'test();\n',
        stderr="named macro placeholder #v is not valid in a macro block",
    )
    check(
        "user macro template cannot use positional placeholder",
        'macro m(v: expr) { return #1; }\n'
        'func test(): int { return m!(1); }\n'
        'test();\n',
        stderr="macro argument placeholder #1 is only valid in a macro block",
    )
    check(
        "positional macro placeholder outside block is rejected",
        'println(str(#1));\n',
        stderr="macro argument placeholder #1 is only valid in a macro block",
    )
    check(
        "user macro uses ordinary bare path distinct from canonical builtin path",
        'import std;\n'
        'macro info(x: expr) { return #x + 100; }\n'
        'func bare(): int { return info!(1); }\n'
        'func canonical(): int {\n'
        '  std.log.set_level("trace");\n'
        '  std.log.log!(info, "canonical");\n'
        '  return 7;\n'
        '}\n'
        'std.console.write_line(str(bare()));\n'
        'std.console.write_line(str(canonical()));\n',
        stdout="101\n7",
        stderr=" INFO  canonical",
    )
    check(
        "user error macro uses ordinary bare path distinct from canonical builtin path",
        'import std;\n'
        'macro error(x: expr) { #x + 100; }\n'
        'func bare(): int { return error!(1); }\n'
        'func canonical(): int {\n'
        '  std.log.set_level("trace");\n'
        '  std.log.log!(error, "canonical");\n'
        '  return 7;\n'
        '}\n'
        'std.console.write_line(str(bare()));\n'
        'std.console.write_line(str(canonical()));\n',
        stdout="101\n7",
        stderr=" ERROR canonical",
    )
    check(
        "P5.1 on/error are identifiers outside a handler",
        'import std;\n'
        'struct Box { on: int; error: int; }\n'
        'let on = 1;\n'
        'let error = 2;\n'
        'let b = Box { on: on, error: error };\n'
        'func f() { std.error.fail!("x"); }\n'
        'std.console.write_line(str(b.on + b.error));\n'
        'std.console.write_line(str(f() on error(e) { std.error.recover!(on + error); }));\n',
        stdout="3\n3",
    )
    check(
        "P5.1 error stays in the type namespace",
        'import std;\n'
        'let e: error = 1;\n',
        stderr="type error: expected error, got int",
    )
    check(
        "user macro must be declared before use",
        'func test(): int { return later!(1); }\n'
        'macro later(x: expr) { return #x; }\n',
        stderr="is not a known built-in or user-defined macro",
    )
    check(
        "duplicate user macro",
        'macro m(x: expr) { return #x; }\n'
        'macro m(x: expr) { return #x; }\n',
        stderr="duplicate macro definition",
    )
    check(
        "unknown user macro placeholder",
        'macro m(x: expr) { return #y; }\n',
        stderr="unknown macro placeholder",
    )
    check(
        "user macro type fragment annotation",
        'macro make(T: type, v: expr) { let x: #T = #v; return x; }\n'
        'func test(): int { return make!(int, 7); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro type fragment cast",
        'macro cast_it(T: type, v: expr) { let x = #v as #T; return x; }\n'
        'func test(): int { return cast_it!(int, 7); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro type fragment is proto",
        'proto Drawable { func draw(self); }\n'
        'struct D { func draw(self) { } }\n'
        'macro is_p(P: type, v: expr) { return #v is #P; }\n'
        'func test(): bool { let d = D { }; return is_p!(Drawable, d); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="true",
    )
    check(
        "user macro type fragment nullable",
        "macro nullable(T: type, v: expr) { let x: #T? = #v; return x == null; }\n"
        "func test(): bool { return nullable!(int, 7); }\n"
        "std.console.write_line(str(test()));\n",
        stdout="false",
    )
    check(
        "user macro type fragment ref and weak",
        "macro wrappers(T: type) {\n"
        "  let r: ref #T? = null;\n"
        "  let w: weak #T? = null;\n"
        "  return 1;\n"
        "}\n"
        "func test(): int { return wrappers!(int); }\n"
        "std.console.write_line(str(test()));\n",
        stdout="1",
    )
    check(
        "user macro type fragment function parameter and return",
        "macro mkfn(T: type) {\n"
        "  let f = func(x: #T): #T { return x; };\n"
        "  return f(7);\n"
        "}\n"
        "func test(): int { return mkfn!(int); }\n"
        "std.console.write_line(str(test()));\n",
        stdout="7",
    )
    check(
        "user macro type fragment explicit generic type",
        'macro make(T: type, v: expr) { let x = #v as #T; return x; }\n'
        'func test(): list[int] { return make!(type(list[int]), [1, 2, 3]); }\n'
        'std.console.write_line(str(test()[1]));\n',
        stdout="2",
    )
    check(
        "user macro type fragment explicit function type",
        'macro make(T: type, v: expr) { let x = #v as #T; return x; }\n'
        'func test(): (int) -> int {\n'
        '  return make!(type((int) -> int), func(x: int): int -> x * 2);\n'
        '}\n'
        'std.console.write_line(str(test()(5)));\n',
        stdout="10",
    )
    check(
        "user macro type fragment explicit nested type",
        'macro inner(T: type) { let x = 1 as #T; return x; }\n'
        'macro outer(T: type) { return inner!(type(#T)); }\n'
        'func test(): int { return outer!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="1",
    )
    check(
        "user macro type fragment must be a type name",
        'macro bad(T: type) { return 1; }\n'
        'func test(): int { return bad!(1 + 2); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="type fragment expects a type name",
    )
    check(
        "user macro type fragment cannot be a value",
        'macro bad(T: type) { let x = #T; return 1; }\n'
        'func test(): int { return bad!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="type fragment cannot be used as a value or name",
    )
    check(
        "user macro expr fragment cannot be a type",
        'macro bad(T: expr, v: expr) { let x: #T = #v; return x; }\n'
        'func test(): int { return bad!(int, 7); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro fragment cannot be used here",
    )
    check(
        "user macro type argument requires a type fragment",
        'macro bad(v: expr) { return #v; }\n'
        'func test(): int { return bad!(type(int)); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="type argument requires a type fragment",
    )
    check(
        "user macro type argument rejects expression syntax",
        'macro bad(T: type) { let x = 1 as #T; return x; }\n'
        'func test(): int { return bad!(type(1 + 2)); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="syntax error",
    )
    check(
        "builtin macro rejects type argument",
        'std.log.log!(info, type(int));\n'
        'std.console.write_line("ok");\n',
        stderr="type argument requires a type fragment",
    )
    check(
        "user macro type fragment rejects variadic",
        'macro bad(T: type...) { return 1; }\n'
        'func test(): int { return bad!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="only expr parameters support '...'",
    )
    check(
        "user macro type fragment can fill generic annotations",
        'struct Box[T any] { value: T; }\n'
        'macro make(P: type, v: expr) {\n'
        '  let x: Box[#P] = Box[#P] { value: #v };\n'
        '  return x.value;\n'
        '}\n'
        'func test(): int { return make!(int, 7); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro cannot generate declarations",
        'macro bad() { func f() { return 1; } return f(); }\n'
        'func test(): int { return bad!(); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro template cannot generate declarations",
    )
    check(
        "user macro cannot generate struct declarations",
        'macro bad() { struct S { x: int; } return 1; }\n'
        'func test(): int { return bad!(); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro template cannot generate declarations",
    )
    check(
        "user macro cannot generate impl declarations",
        'proto P { func f(self); }\n'
        'macro bad() { impl P { } return 1; }\n'
        'func test(): int { return bad!(); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro template cannot generate declarations",
    )
    check(
        "user macro cannot generate generic declarations",
        'macro bad() { func f[T any]() { return 1; } return 1; }\n'
        'func test(): int { return bad!(); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro template cannot generate generic syntax",
    )
    check(
        "user macro can generate literal generic calls",
        'func id[T any](x: T) { return x; }\n'
        'macro call(v: expr) { return id[int](#v); }\n'
        'func test(): int { return call!(7); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate generic function values",
        'func id[T any](x: T) { return x; }\n'
        'macro get() { let g = id[int]; return g(7); }\n'
        'func test(): int { return get!(); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate generic calls with type fragments",
        'func id[T any](x: T) { return x; }\n'
        'macro call(T: type, v: expr) { return id[#T](#v); }\n'
        'func test(): int { return call!(int, 7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate generic function values with type fragments",
        'func id[T any](x: T) { return x; }\n'
        'macro get(T: type) { let g = id[#T]; return g(7); }\n'
        'func test(): int { return get!(int); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro literal generic call checks constraint",
        'func pick[T int | string](x: T): T { return x; }\n'
        'macro bad(v: expr) { return pick[float](#v); }\n'
        'func test(): float { return bad!(1.5); }\n',
        stderr="type error: type argument float does not satisfy generic constraint for pick",
    )
    check(
        "user macro type-fragment generic call checks constraint",
        'func pick[T int | string](x: T): T { return x; }\n'
        'macro bad(T: type, v: expr) { return pick[#T](#v); }\n'
        'func test(): float { return bad!(float, 1.5); }\n',
        stderr="type error: type argument float does not satisfy generic constraint for pick",
    )
    check(
        "user macro generic function value checks constraint",
        'func pick[T int | string](x: T): T { return x; }\n'
        'macro bad(v: expr) { let g = pick[float]; return g(#v); }\n'
        'func test(): float { return bad!(1.5); }\n',
        stderr="type error: type argument float does not satisfy generic constraint for pick",
    )
    check(
        "user macro can generate literal generic struct literals",
        'struct Box[T any] { value: T; }\n'
        'macro make(v: expr) { let b = Box[int] { value: #v }; return b.value; }\n'
        'func test(): int { return make!(7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate nested literal generic struct literals",
        'struct Box[T any] { value: T; }\n'
        'macro make(v: expr) {\n'
        '  let b = Box[list[int]] { value: [#v] };\n'
        '  return b.value[0];\n'
        '}\n'
        'func test(): int { return make!(7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate plain struct literals",
        'struct Point { x: int; }\n'
        'macro make(v: expr) { let p = Point { x: #v }; return p.x; }\n'
        'func test(): int { return make!(7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate literal generic enum literals",
        'enum Option[T any] { None; Some { value: T; } }\n'
        'macro make(v: expr) {\n'
        '  let o = Option[int].Some { value: #v };\n'
        '  return o.value;\n'
        '}\n'
        'func test(): int { return make!(7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate fieldless literal generic enum literals",
        'enum Option[T any] { None; Some { value: T; } }\n'
        'macro none() { let o = Option[int].None; return 1; }\n'
        'func test(): int { return none!(); }\n'
        'println(str(test()));\n',
        stdout="1",
    )
    check(
        "user macro can generate generic struct literals with type fragments",
        'struct Box[T any] { value: T; }\n'
        'macro make(T: type, v: expr) {\n'
        '  let b = Box[#T] { value: #v };\n'
        '  return b.value;\n'
        '}\n'
        'func test(): int { return make!(int, 7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can generate generic enum literals with type fragments",
        'enum Option[T any] { None; Some { value: T; } }\n'
        'macro make(T: type, v: expr) {\n'
        '  let o = Option[#T].Some { value: #v };\n'
        '  return o.value;\n'
        '}\n'
        'func test(): int { return make!(int, 7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro can nest type fragments in literal generic arguments",
        'struct Box[T any] { value: T; }\n'
        'macro make(T: type, v: expr) {\n'
        '  let b = Box[list[#T]] { value: [#v] };\n'
        '  return b.value[0];\n'
        '}\n'
        'func test(): int { return make!(int, 7); }\n'
        'println(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro expr fragment cannot fill generic arguments",
        'struct Box[T any] { value: T; }\n'
        'macro bad(T: expr) { let b = Box[#T] { value: 1 }; return 1; }\n'
        'func test(): int { return bad!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="macro fragment cannot be used here",
    )
    check(
        "user macro unknown placeholder in generic argument is rejected",
        'struct Box[T any] { value: T; }\n'
        'macro bad(T: type) { let b = Box[#Z] { value: 1 }; return 1; }\n'
        'func test(): int { return bad!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="unknown macro placeholder",
    )
    check(
        "user macro type fragment cannot reach introspection",
        'macro bad(T: type) { let k = std.type.kind_of(#T); return 1; }\n'
        'func test(): int { return bad!(int); }\n'
        'std.console.write_line(str(test()));\n',
        stderr="type fragment cannot be used as a value or name",
    )
    check(
        "user macro allows anonymous function expressions",
        'macro mk() { let f = func(x) { return x; }; return f(7); }\n'
        'func test(): int { return mk!(); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="7",
    )
    check(
        "user macro block fragment must be last",
        'macro m(b: block, x: expr) { #b return #x; }\n',
        stderr="block fragment must be the last parameter",
    )
    check(
        "user macro expr list must be last",
        'macro m(xs: expr..., y: expr) { return #y; }\n',
        stderr="expr... fragment must be the last parameter",
    )
    check(
        "recursive user macro",
        'macro bad(x: expr) { return bad!(#x); }\n'
        'std.console.write_line(str(bad!(1)));\n',
        stderr="recursive user macro calls are not allowed",
    )
    check(
        "mutually recursive user macros",
        'macro a(x: expr) { return b!(#x); }\n'
        'macro b(x: expr) { return a!(#x); }\n'
        'std.console.write_line(str(a!(1)));\n',
        stderr="recursive user macro calls are not allowed",
    )
    check(
        "recursive user macro inside struct literal field",
        'struct Box[T any] { value: T; }\n'
        'macro bad() { let b = Box[int] { value: bad!() }; return 1; }\n'
        'func test(): int { return bad!(); }\n'
        'println(str(test()));\n',
        stderr="recursive user macro calls are not allowed",
    )
    check(
        "user macro wrong arity",
        'macro one(x: expr) { return #x; }\n'
        'std.console.write_line(str(one!(1, 2)));\n',
        stderr="macro expects a different number of arguments",
    )
    check(
        "user macro missing block",
        'macro with_block(b: block) { #b }\n'
        'with_block!();\n',
        stderr="macro expects a block argument",
    )
    check(
        "user macro zero arguments",
        'macro forty_two() { 42; }\n'
        'std.console.write_line(str(forty_two!()));\n'
        'std.console.write_line(str(forty_two!));\n',
        stdout="42\n42",
    )
    check(
        "user macro shorthand single name",
        'macro plus_one(x: expr) { #x + 1; }\n'
        'let x = 5;\n'
        'std.console.write_line(str(plus_one! x));\n',
        stdout="6",
    )

    # G5 core constraints: no text expansion, no compile-time execution, no
    # first-class macro values.  Hygiene, declaration-before-use, recursion,
    # generics boundaries and type introspection are covered above.
    check(
        "G5 macro call text is not textually expanded",
        'macro twice(x: expr) { return #x * 2; }\n'
        'let s = "twice!(21)";\n'
        '// twice!(99)\n'
        'let twice = 7;\n'
        'std.console.write_line(s);\n'
        'std.console.write_line(str(twice));\n',
        stdout="twice!(21)\n7",
    )
    check(
        "G5 unused macro is neither executed nor typechecked",
        'macro side() {\n'
        '  let x: int = "not checked before expansion";\n'
        '  std.console.write_line("TEMPLATE RAN");\n'
        '  return x;\n'
        '}\n'
        'std.console.write_line("DONE");\n',
        stdout="DONE",
    )
    check(
        "G5 macro is not a first-class value",
        'macro twice(x: expr) { return #x * 2; }\n'
        'let f = twice;\n'
        'std.console.write_line(str(f(2)));\n',
        stderr="symbol not found twice",
    )
    check(
        "user macro cannot generate enum declarations",
        'macro bad() { enum E { A; } return 1; }\n'
        'func test(): int { return bad!(); }\n',
        stderr="macro template cannot generate declarations",
    )
    check(
        "user macro cannot generate proto declarations",
        'macro bad() { proto P { func f(self); } return 1; }\n'
        'func test(): int { return bad!(); }\n',
        stderr="macro template cannot generate declarations",
    )
    check(
        "user macro type fragment cannot reach type_name",
        'macro bad(T: type) { let k = std.type.name(#T); return 1; }\n'
        'func test(): int { return bad!(int); }\n',
        stderr="type fragment cannot be used as a value or name",
    )
    check(
        "user macro expr list cannot be used as a value",
        'macro bad(xs: expr...) { return #xs; }\n',
        stderr="expr... fragment must be used in an argument list",
    )
    check(
        "user macro block fragment cannot be used as an expression",
        'macro bad(b: block) { let x = #b; return 1; }\n',
        stderr="unexpected macro block fragment",
    )

    check(
        "macro trailing block statement needs no semicolon",
        'macro m(v: expr, body: block) { #body }\n'
        'func test(): int {\n'
        '  let x = 0;\n'
        '  m!(1) { x = x + 1; }\n'
        '  x = x + 10;\n'
        '  return x;\n'
        '}\n'
        'println(str(test()));\n',
        stdout="11",
    )
    check(
        "macro trailing block as last statement needs no semicolon",
        'macro m(v: expr, body: block) { #body }\n'
        'func test() {\n'
        '  m!(1) { println("body"); }\n'
        '}\n'
        'test();\n'
        'println("after");\n',
        stdout="body\nafter",
    )
    check(
        "macro trailing block continues expression",
        'macro m(v: expr, body: block) { #body #v; }\n'
        'func test(): int {\n'
        '  let x = m!(2) { let z = 0; } + 3;\n'
        '  return x;\n'
        '}\n'
        'println(str(test()));\n',
        stdout="5",
    )
    check(
        "macro trailing block with on error requires semicolon",
        'macro m(v: expr, body: block) { #body }\n'
        'func test() {\n'
        '  m!(1) { println("body"); } on error(e) { std.error.recover!(0); };\n'
        '  println("after");\n'
        '}\n'
        'test();\n',
        stdout="body\nafter",
    )

    # Cross-package user macros (P4.3).
    with tempfile.TemporaryDirectory() as tmp:
        def write(rel, text):
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(text)
            return path

        def run_main(source):
            return run_file(write("main.ski", source))

        write("util.ski",
              'import std;\nstd.console.write_line("UTIL RAN");\n'
              'package util {\n'
              '  export func twice() { return 7; }\n'
              '  export macro twice(x: expr) { #x * 2; }\n'
              '  macro scale(x: expr) { #x * 3; }\n'
              '  export macro triple(x: expr) { scale!(#x); }\n'
              '  export macro wrap2(value: expr, body: block) {\n'
              '    let tmp = #value;\n'
              '    #body\n'
              '    return tmp;\n'
              '  }\n'
              '  export postfix macro inc() { (#recv) + 1; }\n'
              '}\n')

        proc = run_main(
            'import std;\nimport {twice, twice! as t} from util;\n'
            'func test(): int { return t!(21) + twice(); }\n'
            'std.console.write_line(str(test()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["UTIL RAN", "49"], proc.stdout

        proc = run_main(
            'import std;\nimport {triple!} from util;\n'
            'func test(): int { return triple!(7); }\n'
            'std.console.write_line(str(test()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["21"], proc.stdout

        proc = run_main(
            'import std;\nimport {inc!} from util;\n'
            'std.console.write_line(str(4 inc!()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["5"], proc.stdout

        proc = run_main(
            'import std;\nimport {wrap2!} from util;\n'
            'func test(): int {\n'
            '  let tmp = 100;\n'
            '  return wrap2!(1 + 2) { tmp = 999; };\n'
            '}\n'
            'std.console.write_line(str(test()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["3"], proc.stdout

        write("types.ski",
              'package types {\n'
              '  export struct P { x: int; }\n'
              '  proto D { func d(self); }\n'
              '  impl P {\n'
              '    func d(self) { return self.x; }\n'
              '  }\n'
              '  export func make() { return P { x: 7 }; }\n'
              '  export macro typed() { let x: P = types.make(); return x.x; }\n'
              '}\n')
        write("typed_main.ski",
              'import std;\nimport types;\n'
              'import types as lib;\n'
              'import {typed!} from types;\n'
              'struct P { y: string; }\n'
              'macro is_p(P: type, v: expr) { return #v is #P; }\n'
              'func test(): bool { return is_p!(lib.D, lib.make()); }\n'
              'func test_typed(): int { return typed!(); }\n'
              'std.console.write_line(str(test()));\n'
              'std.console.write_line(str(test_typed()));\n')
        proc = run_file(os.path.join(tmp, "typed_main.ski"))
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["true", "7"], proc.stdout

        write("helpers.ski",
              'package helpers {\n'
              '  export macro scale(x: expr) { #x * 3; }\n'
              '}\n')
        write("chain.ski",
              'package chain {\n'
              '  import {scale!} from helpers;\n'
              '  export macro six(x: expr) { scale!(#x) * 2; }\n'
              '}\n')
        proc = run_main(
            'import std;\nimport {six!} from chain;\n'
            'func test(): int { return six!(7); }\n'
            'std.console.write_line(str(test()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["42"], proc.stdout

        proc = run_main('import std;\nimport {missing!} from util;\nstd.console.write_line(1);\n')
        assert proc.returncode != 0, proc.stdout
        assert "macro not exported by package: missing" in proc.stderr, \
            proc.stderr

        write("a.ski",
              'package a {\n'
              '  import {bm!} from b;\n'
              '  export macro am(x: expr) { bm!(#x); }\n'
              '}\n')
        write("b.ski",
              'package b {\n'
              '  import {am!} from a;\n'
              '  export macro bm(x: expr) { am!(#x); }\n'
              '}\n')
        proc = run_main('import std;\nimport {am!} from a;\nstd.console.write_line(1);\n')
        assert proc.returncode != 0, proc.stdout
        assert "cyclic macro import" in proc.stderr, proc.stderr

        write("a2.ski",
              'package a2 {\n'
              '  export macro am(x: expr) { #x; }\n'
              '  import {bm!} from b2;\n'
              '}\n')
        write("b2.ski",
              'package b2 {\n'
              '  import {am!} from a2;\n'
              '  export macro bm(x: expr) { am!(#x); }\n'
              '}\n')
        proc = run_main('import std;\nimport {am!} from a2;\nstd.console.write_line(1);\n')
        assert proc.returncode != 0, proc.stdout
        assert "cyclic macro import" in proc.stderr, proc.stderr

        proc = run_main(
            'import std;\nimport {twice!} from util;\n'
            'macro twice(x: expr) { #x * 3; }\n'
            'func test(): int { return twice!(7); }\n'
            'std.console.write_line(str(test()));\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["21"], proc.stdout

        proc = run_main(
            'import std;\nimport {twice!, twice! as twice} from util;\nstd.console.write_line(1);\n')
        assert proc.returncode != 0, proc.stdout
        assert "duplicate import alias" in proc.stderr, proc.stderr

        write("shadow.ski",
              'package shadow {\n'
              '  export macro info(x: expr) { #x + 1; }\n'
              '}\n')
        proc = run_main(
            'import std;\n'
            'std.log.set_level("error");\n'
            'import {info!} from shadow;\n'
            'std.console.write_line(str(info!(1)));\n'
            'std.log.log!(info, "bad");\n')
        assert proc.returncode == 0, proc.stderr
        assert proc.stdout.splitlines() == ["2"], proc.stdout
        assert proc.stderr == "", proc.stderr

        main_path = write(
            "lint_main.ski",
            'import {twice!} from util;\n'
            'func test(): int { return twice!(21); }\n')
        proc = subprocess.run(
            [BIN, "lint", main_path],
            capture_output=True, text=True, encoding="utf-8", timeout=30)
        assert proc.returncode == 0, proc.stderr
        assert "UTIL RAN" not in proc.stdout + proc.stderr, proc.stderr

    check(
        "postfix macro receiver and named arguments",
        'import std;\n'
        'postfix macro add(x: expr) { (#recv) + #x; }\n'
        'std.console.write_line(str(4 add!(3)));\n',
        stdout="7",
    )
    check(
        "postfix macro receiver is separate from numbered arguments",
        'import std;\n'
        'postfix macro with_block(x: expr, body: block) { #body }\n'
        'let r = 4 with_block!(3) { #1 + 0; };\n'
        'std.console.write_line(str(r));\n',
        stdout="3",
    )
    check(
        "postfix macro chaining",
        'import std;\n'
        'postfix macro inc() { (#recv) + 1; }\n'
        'std.console.write_line(str(1 inc!() inc!() inc!()));\n',
        stdout="4",
    )
    check(
        "postfix macro binds at primary precedence",
        'import std;\n'
        'postfix macro neg() { -(#recv); }\n'
        'std.console.write_line(str(1 + 2 neg!()));\n',
        stdout="-1",
    )
    check(
        "postfix macro receiver evaluates once per fragment use",
        'import std;\n'
        'func tick(): int {\n'
        '  std.console.write_line("tick");\n'
        '  return 2;\n'
        '}\n'
        'postfix macro once() { (#recv) + 0; }\n'
        'postfix macro twice() { (#recv) + (#recv); }\n'
        'std.console.write_line(str(tick() once!()));\n'
        'std.console.write_line(str(tick() twice!()));\n',
        stdout="tick\n2\ntick\ntick\n4",
    )
    check(
        "export postfix macro declaration",
        'import std;\n'
        'export postfix macro twice() { (#recv) + (#recv); }\n'
        'std.console.write_line(str(4 twice!()));\n',
        stdout="8",
    )
    check(
        "prefix macro used as postfix is diagnosed",
        'import std;\n'
        'macro plain(x: expr) { #x + 1; }\n'
        'std.console.write_line(str(1 plain!()));\n',
        stderr="macro plain is not a postfix macro",
    )
    check(
        "postfix macro used as prefix is diagnosed",
        'import std;\n'
        'postfix macro recv_only() { (#recv); }\n'
        'recv_only!();\n',
        stderr="postfix macro recv_only requires a receiver",
    )
    check(
        "reserved recv parameter is diagnosed",
        'import std;\n'
        'postfix macro bad(recv: expr) { #recv; }\n',
        stderr="macro parameter 'recv' is reserved for postfix receivers",
    )

    check(
        "try macro returns plain success value",
        'import std;\n'
        'let r = try! { 5; } catch!(e) { recover!(7); };\n'
        'std.console.write_line(str(r));\n',
        stdout="5",
        not_stderr="result",
    )
    check(
        "try catch captures fail macro",
        'import std;\n'
        'let r = try! { std.error.fail!("boom"); } '
        'catch!(e) {\n'
        '  std.console.write_line("caught:" + str(e));\n'
        '  recover!(7);\n'
        '};\n'
        'std.console.write_line(str(r));\n',
        stdout_all=["caught:boom", "7"],
    )
    check(
        "try catch captures result.err",
        'import std;\n'
        'let r = try! { std.result.err("bad"); } '
        'catch!(e) {\n'
        '  std.console.write_line("caught:" + str(e));\n'
        '  recover!(7);\n'
        '};\n'
        'std.console.write_line(str(r));\n',
        stdout_all=["caught:bad", "7"],
    )
    check(
        "try catch captures runtime error",
        'import std;\n'
        'func boom(): int { std.error.fail!(123); return 1; }\n'
        'let r = try! { boom(); } '
        'catch!(e) {\n'
        '  std.console.write_line("caught:" + str(e));\n'
        '  recover!(7);\n'
        '};\n'
        'std.console.write_line(str(r));\n',
        stdout_all=["caught:123", "7"],
    )
    check(
        "try catch canonical macro paths",
        'import std;\n'
        'let r = std.error.try! {\n'
        '  std.error.fail!("boom");\n'
        '} std.error.catch!(e) {\n'
        '  std.console.write_line("caught:" + str(e));\n'
        '  recover!(7);\n'
        '};\n'
        'std.console.write_line(str(r));\n',
        stdout_all=["caught:boom", "7"],
    )
    check(
        "builtin alias used as postfix is diagnosed",
        'import std;\n'
        'std.console.write_line(str(1 fail!()));\n',
        stderr="macro std.error.fail does not accept a postfix receiver",
    )
    check(
        "canonical catch macro requires a receiver",
        'import std;\n'
        'std.error.catch!(e) { recover!(1); };\n',
        stderr="postfix macro std.error.catch requires a receiver",
    )
    check(
        "user macro repetition in statement list",
        'macro emit(xs: expr...) {\n'
        '  #each(x, xs) { std.console.write_line(str(#x)); };\n'
        '}\n'
        'emit!(1, 2, 3);\n',
        stdout_all=["1", "2", "3"],
    )
    check(
        "user macro repetition in argument list",
        'func add3(a: int, b: int, c: int): int { return a + b + c; }\n'
        'macro sum3(xs: expr...) { return add3(#each(x, xs) { #x; }); }\n'
        'func test(): int { return sum3!(1, 2, 3); }\n'
        'std.console.write_line(str(test()));\n',
        stdout="6",
    )
    check(
        "user macro nested repetition",
        'macro pairs(xs: expr...) {\n'
        '  #each(x, xs) {\n'
        '    #each(y, xs) { std.console.write(str(#x) + str(#y)); };\n'
        '  };\n'
        '}\n'
        'pairs!(1, 2);\n',
        stdout="11122122",
    )
    check(
        "user macro repetition shadows a fragment",
        'macro pick(x: expr, xs: expr...) {\n'
        '  #each(x, xs) { std.console.write(str(#x)); };\n'
        '}\n'
        'pick!(99, 7, 8);\n',
        stdout="78",
    )
    check(
        "user macro repetition over an empty fragment",
        'macro emit(xs: expr...) {\n'
        '  #each(x, xs) { std.console.write("never"); };\n'
        '  std.console.write("done");\n'
        '}\n'
        'emit!();\n',
        stdout="done",
    )
    check(
        "user macro repetition requires an expr... fragment",
        'macro bad(x: expr) { #each(y, x) { #y; }; }\n',
        stderr="macro repetition expects an expr... fragment",
    )
    check(
        "user macro repetition outside a template",
        '#each(x, xs) { 1; }\n',
        stderr="macro repetition is only valid inside a macro template",
    )
    check(
        "user postfix macro shorthand",
        'postfix macro wrap(x: expr) { [#recv, #x]; }\n'
        'postfix macro zero() { #recv + 1; }\n'
        'std.console.write_line(str(1 wrap!(2)));\n'
        'let n = 9;\n'
        'std.console.write_line(str(1 wrap! n));\n'
        'std.console.write_line(str(5 zero!()));\n'
        'std.console.write_line(str(5 zero!));\n',
        stdout_all=["[1, 2]", "[1, 9]", "6", "6"],
    )
