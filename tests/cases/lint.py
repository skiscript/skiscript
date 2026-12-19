#!/usr/bin/env python3
"""CLI tests for `ski lint`."""

import json
import os
import subprocess
import tempfile

import harness
from harness import *  # noqa: F401,F403


def run_lint(source, *extra, env=None):
    with tempfile.NamedTemporaryFile(
        "w", suffix=".ski", encoding="utf-8", newline="\n", delete=False
    ) as handle:
        handle.write(source)
        path = handle.name
    try:
        proc = subprocess.run(
            [harness.BIN, "lint", *extra, path],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=harness.DEFAULT_TIMEOUT,
            env=env,
        )
    finally:
        os.unlink(path)
    proc.stdout = proc.stdout.replace("\r\n", "\n")
    proc.stderr = proc.stderr.replace("\r\n", "\n")
    return proc


def run_cases():
    clean = run_lint(
        "import std;\nlet x: int = 1;\n"
        'std.console.write_line("SHOULD_NOT_PRINT");\n',
        "--typecheck=strict",
    )
    assert clean.returncode == 0, (
        f"lint clean: unexpected exit {clean.returncode}\n"
        f"stdout:\n{clean.stdout}\nstderr:\n{clean.stderr}"
    )
    assert clean.stdout == "", "lint must not print script stdout"
    assert clean.stderr == "", "lint clean should be silent"

    type_error = run_lint(
        'let xs: list[int] = [1, "a"];\n', "--typecheck=strict"
    )
    assert type_error.returncode == 1, (
        f"lint type error: expected exit 1, got {type_error.returncode}"
    )
    assert "type error" in type_error.stderr, type_error.stderr
    assert type_error.stdout == "", "lint text mode must not write stdout"

    json_result = run_lint(
        'let xs: list[int] = [1, "a"];\n',
        "--typecheck=strict",
        "--format=json",
    )
    assert json_result.returncode == 1, json_result.stderr
    assert json_result.stderr == "", "lint JSON mode must not write stderr"
    payload = json.loads(json_result.stdout)
    assert len(payload["diagnostics"]) == 1, payload
    item = payload["diagnostics"][0]
    assert item["severity"] == "error", item
    assert item["code"] == "TYP0001", item
    assert item["line"] == 1, item
    assert item["category"] == "type error", item

    warn_env = dict(os.environ, SKI_TYPECHECK="warn")
    warning_source = (
        "let raw: any = [1];\n"
        "let xs: list[int] = raw;\n"
    )
    warning = run_lint(warning_source, env=warn_env)
    assert warning.returncode == 0, warning.stderr
    assert "type warning" in warning.stderr, warning.stderr
    assert warning.stdout == "", "lint must not execute warned scripts"

    warning_json = run_lint(warning_source, "--format=json", env=warn_env)
    assert warning_json.returncode == 0, warning_json.stderr
    warning_payload = json.loads(warning_json.stdout)
    assert len(warning_payload["diagnostics"]) == 1, warning_payload
    assert warning_payload["diagnostics"][0]["severity"] == "warning"

    block_return_source = (
        "func f() {\n"
        "  let v = do { return 5; };\n"
        "  return v;\n"
        "}\n"
        "f();\n"
    )
    block_return = run_lint(block_return_source)
    assert block_return.returncode == 0, block_return.stderr
    assert "return inside a block expression" in block_return.stderr, block_return.stderr
    assert block_return.stdout == "", "lint must not execute warned scripts"

    block_return_json = run_lint(block_return_source, "--format=json")
    assert block_return_json.returncode == 0, block_return_json.stderr
    block_return_payload = json.loads(block_return_json.stdout)
    assert len(block_return_payload["diagnostics"]) == 1, block_return_payload
    block_return_item = block_return_payload["diagnostics"][0]
    assert block_return_item["severity"] == "warning", block_return_item
    assert block_return_item["category"] == "warning", block_return_item
    assert "return inside a block expression" in block_return_item["message"], (
        block_return_item
    )

    lambda_return_source = (
        "func f() {\n"
        "  let g = (x) -> { return x + 1; };\n"
        "  return g(1);\n"
        "}\n"
        "f();\n"
    )
    lambda_return = run_lint(lambda_return_source)
    assert lambda_return.returncode == 0, lambda_return.stderr
    assert "return inside a block expression" not in lambda_return.stderr, (
        lambda_return.stderr
    )

    syntax_error = run_lint("let = ;\n", "--typecheck=strict")
    assert syntax_error.returncode == 1, syntax_error.stderr
    assert "syntax error" in syntax_error.stderr, syntax_error.stderr

    multiple = run_lint(
        'let xs: list[int] = [1, "x"];\n'
        'let ys: list[int] = [1, "y"];\n',
        "--typecheck=strict",
    )
    assert multiple.returncode == 1, multiple.stderr
    assert multiple.stderr.count("type error") == 2, multiple.stderr

    if harness.NATIVE_MODULE:
        plugin_load = run_lint(
            "package p {\n"
            "  import std;\n"
            "  std.native.load(" + ski_string(harness.NATIVE_MODULE) +
            ");\n"
            "}\n"
        )
        assert plugin_load.returncode == 1, plugin_load.stderr
        assert "check-only mode" in plugin_load.stderr, plugin_load.stderr

    ffi_open = run_lint(
        "package p {\n"
        "  import std;\n"
        '  std.ffi.open("/definitely/not/a/library.so");\n'
        "}\n"
    )
    assert ffi_open.returncode == 1, ffi_open.stderr
    assert "check-only mode" in ffi_open.stderr, ffi_open.stderr

    # External imports are resolved against ski.mod without downloading or
    # evaluating the module.
    with tempfile.TemporaryDirectory() as project:
        main = os.path.join(project, "main.ski")
        with open(main, "w", encoding="utf-8", newline="\n") as handle:
            handle.write('import "example.test/util/json";\n')
        with open(os.path.join(project, "ski.mod"), "w",
                  encoding="utf-8", newline="\n") as handle:
            handle.write("module example.test/lint\n")
        env = os.environ.copy()
        env["SKIMODCACHE"] = os.path.join(project, "empty-cache")
        missing = subprocess.run(
            [harness.BIN, "lint", main],
            cwd=project,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=harness.DEFAULT_TIMEOUT,
        )
        assert missing.returncode == 1, missing.stderr
        assert "external module not required" in missing.stderr, missing.stderr

        with open(os.path.join(project, "ski.mod"), "w",
                  encoding="utf-8", newline="\n") as handle:
            handle.write(
                "module example.test/lint\n"
                "require example.test/util v1.0.0\n"
            )
        resolved = subprocess.run(
            [harness.BIN, "lint", main],
            cwd=project,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=harness.DEFAULT_TIMEOUT,
        )
        assert resolved.returncode == 0, resolved.stderr

    macro_locations = run_lint(
        "macro bad(T: type) { let x: #T = 1; return x; }\n"
        "func test(): int { return bad!(1 + 2); }\n",
        "--typecheck=strict",
        "--format=json",
    )
    assert macro_locations.returncode == 1, macro_locations.stderr
    payload = json.loads(macro_locations.stdout)
    error = next(
        item for item in payload["diagnostics"]
        if item["message"] == "type fragment expects a type name"
    )
    assert error["line"] == 2, error
    assert len(error["related"]) == 1, error
    assert error["related"][0]["line"] == 1, error
    assert "macro bad defined here" in error["related"][0]["message"], error

    definition_location = run_lint(
        "macro bad(T: type) { let x = #T; return 1; }\n",
        "--typecheck=strict",
        "--format=json",
    )
    assert definition_location.returncode == 1, definition_location.stderr
    payload = json.loads(definition_location.stdout)
    error = next(
        item for item in payload["diagnostics"]
        if "type fragment cannot be used as a value" in item["message"]
    )
    assert error["line"] == 1, error
    assert error["related"] == [], error

    unused = run_lint(
        "macro wrap(T: type) { return 1; }\n",
        "--typecheck=strict",
        "--format=json",
    )
    assert unused.returncode == 0, unused.stderr
    payload = json.loads(unused.stdout)
    warnings = [
        item for item in payload["diagnostics"]
        if "unused macro fragment" in item["message"]
    ]
    assert len(warnings) == 1, payload
    assert "T" in warnings[0]["message"], warnings[0]
    assert warnings[0]["line"] == 1, warnings[0]
    assert warnings[0]["severity"] == "warning", warnings[0]

    mixed_usage = run_lint(
        "macro wrap(T: type, v: expr) { let x: #T = 1; return x; }\n",
        "--typecheck=strict",
        "--format=json",
    )
    assert mixed_usage.returncode == 0, mixed_usage.stderr
    payload = json.loads(mixed_usage.stdout)
    warnings = [
        item for item in payload["diagnostics"]
        if "unused macro fragment" in item["message"]
    ]
    assert len(warnings) == 1, payload
    assert "v" in warnings[0]["message"], warnings[0]

    illegal_positions = [
        (
            "macro bad(T: type) { let x = #T; return 1; }\n",
            "type fragment cannot be used as a value or name",
        ),
        (
            "macro bad(T: expr) { let x: #T = 1; return x; }\n",
            "macro fragment cannot be used here",
        ),
        (
            "struct Box[T any] { value: T; }\n"
            "macro bad(P: expr) { let x: Box[#P] = 1; return 1; }\n",
            "macro fragment cannot be used here",
        ),
    ]
    for source, expected in illegal_positions:
        result = run_lint(source, "--typecheck=strict", "--format=json")
        assert result.returncode == 1, result.stderr
        payload = json.loads(result.stdout)
        assert any(
            expected in item["message"] for item in payload["diagnostics"]
        ), payload

    type_generic_usage = run_lint(
        "struct Box[T any] { value: T; }\n"
        "macro make(P: type, v: expr) {\n"
        "  let x: Box[#P] = Box[#P] { value: #v };\n"
        "  return x.value;\n"
        "}\n",
        "--typecheck=strict",
        "--format=json",
    )
    assert type_generic_usage.returncode == 0, type_generic_usage.stderr
    payload = json.loads(type_generic_usage.stdout)
    assert not any(
        "unused macro fragment" in item["message"]
        for item in payload["diagnostics"]
    ), payload

    forward_reference = run_lint(
        "func takes_string(v: string) {}\n"
        "func caller() { takes_string(callee()); }\n"
        "func callee(): int { return 1; }\n",
        "--typecheck=strict",
    )
    assert forward_reference.returncode == 1, forward_reference.stderr
    assert "expected string, got int" in forward_reference.stderr, (
        forward_reference.stderr
    )

    mutual_recursion = run_lint(
        "func takes_string(v: string) {}\n"
        "func a(n: int): int { return n > 0 ? b(n - 1) : 0; }\n"
        "func b(n: int): int { return n > 0 ? a(n - 1) : 1; }\n"
        "func caller() { takes_string(a(1)); }\n",
        "--typecheck=strict",
    )
    assert mutual_recursion.returncode == 1, mutual_recursion.stderr
    assert "expected string, got int" in mutual_recursion.stderr, (
        mutual_recursion.stderr
    )

    inline_operator = run_lint(
        "struct V {\n"
        "  v: int;\n"
        "  func op_pow(self, e: int): int { return 1; }\n"
        "}\n"
        "func f(v: V) { let y = v ** 2; }\n",
        "--typecheck=strict",
    )
    assert inline_operator.returncode == 0, inline_operator.stderr

    forward_let = run_lint(
        "func takes_string(v: string) {}\n"
        "func caller() { takes_string(g); }\n"
        "let g: int = 1;\n",
        "--typecheck=strict",
    )
    assert forward_let.returncode == 1, forward_let.stderr
    assert "expected string, got int" in forward_let.stderr, (
        forward_let.stderr
    )
