#!/usr/bin/env python3
"""Tensor value type and std.tensor M1 storage/access tests."""
from harness import *  # noqa: F401,F403

import os
import subprocess
import tempfile


def _run_file(directory, name, source):
    path = os.path.join(directory, name)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(source)
    return subprocess.run(
        [os.path.abspath(BIN), path],
        cwd=directory,
        capture_output=True,
        text=True,
        timeout=20,
    )


def _find_plugin(stem):
    directory = os.path.dirname(os.path.abspath(BIN))
    for name in (
        f"lib{stem}.dll",
        f"{stem}.dll",
        f"{stem}.so",
        f"lib{stem}.so",
        f"lib{stem}.dylib",
    ):
        candidate = os.path.join(directory, name)
        if os.path.exists(candidate):
            return candidate
    return None


def run_cases():
    run_ski("tensor.ski")
    check(
        "tensor in-place methods require a writable receiver",
        "import std;\n"
        "import std.tensor;\n"
        "std.tensor.from_list([1, 2]).add_in_place("
        "std.tensor.from_list([1, 1]));\n",
        stderr="in-place method requires a writable variable, field or index",
    )
    check(
        "removed tensor _assign method names do not resolve",
        "import std;\n"
        "import std.tensor;\n"
        "let t = std.tensor.from_list([1, 2]);\n"
        "t.add_assign(std.tensor.from_list([1, 1]));\n",
        stderr="cannot index tensor",
    )
    run_ski("linalg.ski")
    check(
        "non-degenerate matrix view cannot be stored as Vector",
        "import std;\n"
        "import std.linalg;\n"
        "import {Matrix, Vector} from std.linalg;\n"
        "let product = Matrix.new(std.tensor.from_list([[1.0, 2.0], [3.0, 4.0]]));\n"
        "let bad: Vector = product;\n",
        stderr="matrix must have shape [1, n] or [n, 1] to convert to Vector",
    )
    run_ski("nn.ski")
    run_ski_path(
        os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "..", "..", "examples", "llm", "llm_test.ski"),
        "llm example test")
    run_ski("ml_conformance.ski")

    plugin = _find_plugin("ski_tensor_plugin")
    if plugin:
        os.environ["SKI_TEST_TENSOR_PLUGIN"] = plugin
        os.environ["SKI_TENSOR_PLUGIN_PATH"] = os.path.dirname(plugin)
        run_ski("tensor_plugin.ski")

    openblas = _find_plugin("ski_openblas_plugin")
    if openblas:
        os.environ["SKI_TEST_OPENBLAS_PLUGIN"] = openblas
        run_ski("openblas_plugin.ski")

    check(
        "tensor type annotation",
        "import std;\n"
        "import std.tensor;\n"
        "let t: tensor = std.tensor.zeros([2], std.tensor.DType.I32);\n"
        "std.console.write_line(str(std.tensor.to_list(t)));\n",
        stdout="[0, 0]",
    )
    check(
        "tensor annotation rejects non-tensor",
        "import std;\n"
        "import std.tensor;\n"
        "let t: tensor = 1;\n",
        stderr="type error: expected tensor, got int",
    )
    check(
        "tensor dtype argument is statically checked",
        "import std;\n"
        "import std.tensor;\n"
        "std.tensor.zeros([1], 1);\n",
        stderr="expected DType, got int",
    )
    check(
        "nn activation argument is statically checked",
        "import std;\n"
        "import std.nn;\n"
        "std.nn.activation_tensor(\n"
        "  std.tensor.from_list([1.0]), \"relu\");\n",
        stderr="expected std.nn.Activation, got string",
    )
    check(
        "nn reduction argument is statically checked",
        "import std;\n"
        "import std.nn;\n"
        "std.nn.cross_entropy_tensor(\n"
        "  std.tensor.zeros([1, 2]),\n"
        "  std.tensor.zeros([1], std.tensor.DType.I32),\n"
        "  0.0, -1, \"sum\");\n",
        stderr="expected std.nn.Reduction, got string",
    )
    check(
        "nn padding mode argument is statically checked",
        "import std;\n"
        "import std.nn;\n"
        "std.nn.pad2d(\n"
        "  std.tensor.zeros([1, 1, 2, 2]), 1, 1, 1, 1, \"reflect\");\n",
        stderr="expected std.nn.PaddingMode, got string",
    )
    check(
        "tensor errors expose structured kinds",
        "import std;\n"
        "import std.tensor;\n"
        "let r = std.result.capture(func() {\n"
        "  std.tensor.set(std.tensor.zeros([1]), 2, 1);\n"
        "});\n"
        "std.console.write_line(std.error.kind(std.result.error(r)));\n",
        stdout="tensor.index",
    )
    check(
        "tensor print shape metadata",
        "import std;\n"
        "import std.tensor;\n"
        "std.console.write_line(str(std.tensor.from_list([[1, 2], [3, 4]], "
        "std.tensor.DType.I64)));\n",
        stdout="<tensor: i64, shape=[2, 2]>",
    )
    simd_source = (
        "import std;\n"
        "import std.tensor;\n"
        "let a = std.tensor.full([1025], 1.25);\n"
        "let b = std.tensor.full([1025], 2.25);\n"
        "let c = std.tensor.add(a, b);\n"
        "std.console.write_line(str(std.tensor.sum(c)));\n"
        "std.console.write_line(str(std.tensor.mean(c)));\n"
        "std.console.write_line(str(std.tensor.min(c)));\n"
        "std.console.write_line(str(std.tensor.max(c)));\n"
        "let af = std.tensor.full([1023], 1.25, std.tensor.DType.F32);\n"
        "let bf = std.tensor.full([1023], 2.25, std.tensor.DType.F32);\n"
        "std.console.write_line(str(std.tensor.sum(std.tensor.add(af, bf))));\n"
        "let x = std.tensor.from_list([1, 2, 3, 4, 5, 6, 7, 8, 9], std.tensor.DType.F32);\n"
        "let y = std.tensor.full([9], 2, std.tensor.DType.F32);\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.sub(x, y))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.mul(x, y))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.div(x, y))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.neg(x))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.scale(x, 0.5))));\n"
        "let xd = std.tensor.from_list([1, 2, 3, 4, 5], std.tensor.DType.F64);\n"
        "let yd = std.tensor.full([5], 2, std.tensor.DType.F64);\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.sub(xd, yd))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.mul(xd, yd))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.div(xd, yd))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.neg(xd))));\n"
        "std.console.write_line(str(std.tensor.to_list(std.tensor.scale(xd, 0.5))));\n"
        "let ma = std.tensor.full([33, 17], 1.25);\n"
        "let mb = std.tensor.full([17, 9], 2.0);\n"
        "std.console.write_line(str(std.tensor.sum(std.tensor.matmul(ma, mb))));\n"
        "let maf = std.tensor.full([17, 13], 1.25, std.tensor.DType.F32);\n"
        "let mbf = std.tensor.full([13, 7], 2.0, std.tensor.DType.F32);\n"
        "std.console.write_line(str(std.tensor.sum(std.tensor.matmul(maf, mbf))));\n"
    )
    simd_expected = [
        "3587.5",
        "3.5",
        "3580.5",
        "[-1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0]",
        "[2.0, 4.0, 6.0, 8.0, 10.0, 12.0, 14.0, 16.0, 18.0]",
        "[0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0, 4.5]",
        "[-1.0, -2.0, -3.0, -4.0, -5.0, -6.0, -7.0, -8.0, -9.0]",
        "[0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0, 4.5]",
        "[-1.0, 0.0, 1.0, 2.0, 3.0]",
        "[2.0, 4.0, 6.0, 8.0, 10.0]",
        "[0.5, 1.0, 1.5, 2.0, 2.5]",
        "[-1.0, -2.0, -3.0, -4.0, -5.0]",
        "[0.5, 1.0, 1.5, 2.0, 2.5]",
        "12622.5",
        "3867.5",
    ]
    check(
        "tensor scalar kernels",
        simd_source,
        stdout_all=simd_expected,
        env=dict(os.environ, SKI_SIMD_LEVEL="scalar"),
    )
    check(
        "tensor AVX2 kernels match scalar",
        simd_source,
        stdout_all=simd_expected,
        env=dict(os.environ, SKI_SIMD_LEVEL="avx2"),
    )
    check(
        "tensor crosses a thread message payload",
        "import std;\n"
        "import std.tensor;\n"
        "func worker(ctx) {\n"
        "  return std.tensor.to_list(ctx.payload[\"t\"]);\n"
        "}\n"
        "let t = std.tensor.from_list([1, 2, 3]);\n"
        "let th = std.thread.spawn_function(worker, "
        "std.thread.Message.from({\"t\": t}));\n"
        "std.console.write_line(str(th.join()[\"value\"]));\n",
        stdout="[1.0, 2.0, 3.0]",
    )
    check(
        "tensor empty is falsy",
        "import std;\n"
        "import std.tensor;\n"
        "std.console.write_line(str(bool(std.tensor.zeros([0, 2]))));\n"
        "std.console.write_line(str(bool(std.tensor.zeros([1, 2]))));\n",
        stdout_all=["false", "true"],
    )

    with tempfile.TemporaryDirectory() as directory:
        encoded = _run_file(
            directory,
            "tensor_encode.ski",
            "import std;\n"
            "import std.tensor;\n"
            "let captured = std.tensor.from_list([[1, 2], [3, 4]], std.tensor.DType.I32);\n"
            "func worker(msg) {\n"
            "  return {\"shape\": std.tensor.shape(captured), "
            "\"values\": std.tensor.to_list(captured)};\n"
            "}\n"
            "std.fs.write_bytes(\"tensor_payload.bin\", "
            "std.entry.encode(worker));\n",
        )
        assert encoded.returncode == 0, (
            "tensor entry encode failed: "
            f"{encoded.stdout!r} {encoded.stderr!r}"
        )
        decoded = _run_file(
            directory,
            "tensor_decode.ski",
            "import std;\n"
            "let blob = std.fs.read_bytes(\"tensor_payload.bin\");\n"
            "let t = std.thread.spawn_entry(blob, "
            "std.thread.Message.from({}));\n"
            "let v = t.join()[\"value\"];\n"
            "std.console.write_line(str(v[\"shape\"]));\n"
            "std.console.write_line(str(v[\"values\"]));\n",
        )
        assert decoded.returncode == 0, (
            "tensor entry decode failed: "
            f"{decoded.stdout!r} {decoded.stderr!r}"
        )
        assert "[2, 2]" in decoded.stdout, decoded.stdout
        assert "[1, 2, 3, 4]" in decoded.stdout, decoded.stdout
