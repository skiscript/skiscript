#!/usr/bin/env python3
"""Golden/smoke tests for the Ski interpreter."""

import base64
import hashlib
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unicodedata
import urllib.error
import urllib.request


BIN = sys.argv[1] if len(sys.argv) > 1 else "./ski"
FFI_SHIM = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] else None
DEFAULT_TIMEOUT = float(os.environ.get("SKI_TEST_TIMEOUT", "5"))
SKI_CASES_DIR = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "ski")
EXAMPLES_DIR = os.path.abspath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "examples"))
EXTRAS_DIR = os.path.abspath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "extras"))
_FRAMEWORK_PATH = os.environ.get("SKI_PACKAGE_PATH", "")
_MODULE_PATH = EXTRAS_DIR + os.pathsep + EXAMPLES_DIR
if _FRAMEWORK_PATH:
    os.environ["SKI_PACKAGE_PATH"] = _MODULE_PATH + os.pathsep + _FRAMEWORK_PATH
else:
    os.environ["SKI_PACKAGE_PATH"] = _MODULE_PATH
SKI_FILE_TIMEOUT = float(
    os.environ.get("SKI_FILE_TEST_TIMEOUT", "300"))


def _find_native_module():
    if not BIN:
        return None
    directory = os.path.dirname(os.path.abspath(BIN))
    for name in ("libski_native_module.so",
                 "libski_native_module.dylib",
                 "ski_native_module.dll"):
        candidate = os.path.join(directory, name)
        if os.path.exists(candidate):
            return candidate
    return None


NATIVE_MODULE = _find_native_module()


def ski_string(value):
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


_STD_REFERENCE = re.compile(r"(?<![A-Za-z0-9_.])std\.")
_STD_IMPORT = re.compile(r"\bimport\s+std\s*;")
_LRU_REFERENCE = re.compile(r"(?<![A-Za-z0-9_.])lru\.")
_LRU_IMPORT = re.compile(r"\bimport\s+lru\.lru\b")


def with_std_prelude(source):
    """Add redundant imports for std.* / lru.* used by short test snippets.

    `std` is now a language-level default root binding, so the `std` import is
    harmless rather than required.  `lru` now lives in `extras`, so the
    harness keeps injecting that import.  Pass std_prelude=False to test
    snippets without harness-supplied imports.
    """
    prelude = ""
    if _STD_REFERENCE.search(source) and not _STD_IMPORT.search(source):
        prelude += "import std;\n"
    if _LRU_REFERENCE.search(source) and not _LRU_IMPORT.search(source):
        prelude += "import lru.lru as lru;\n"
    return prelude + source


def run(source, timeout=None, env=None, std_prelude=True):
    if std_prelude:
        source = with_std_prelude(source)
    if timeout is None:
        timeout = DEFAULT_TIMEOUT
    try:
        proc = subprocess.run(
            [BIN],
            input=source.encode("utf-8"),
            capture_output=True,
            timeout=timeout,
            env=env,
        )
        proc.stdout = proc.stdout.decode("utf-8", errors="replace")
        proc.stderr = proc.stderr.decode("utf-8", errors="replace")
        # The Windows CRT translates "\n" to "\r\n" on text-mode pipes.
        # Goldens are written with LF, so normalize here.
        proc.stdout = proc.stdout.replace("\r\n", "\n")
        proc.stderr = proc.stderr.replace("\r\n", "\n")
        return proc
    except subprocess.TimeoutExpired as exc:
        raise AssertionError(f"interpreter timed out for input {source!r}") from exc


def run_file(path, timeout=None):
    if timeout is None:
        timeout = DEFAULT_TIMEOUT
    return subprocess.run(
        [BIN, path],
        text=True,
        encoding="utf-8",
        capture_output=True,
        timeout=timeout,
    )


def run_ski_path(path, label=None, timeout=None):
    """Run a self-checking test file from an explicit path."""
    label = label or path
    if timeout is None:
        timeout = SKI_FILE_TIMEOUT
    try:
        proc = subprocess.run(
            [BIN, path],
            stdin=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            capture_output=True,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        raise AssertionError(
            f"{label}: timed out after {timeout:g}s") from exc
    stdout = proc.stdout.replace("\r\n", "\n")
    stderr = proc.stderr.replace("\r\n", "\n")
    if proc.returncode != 0 or "ok: " not in stdout:
        raise AssertionError(
            f"{label}: exit {proc.returncode}, missing 'ok:' marker\n"
            f"stdout:\n{stdout}\nstderr:\n{stderr}")


def run_ski(name, timeout=None):
    """Run one self-checking test file from tests/ski/.

    The file must end with ts_finish(), which prints "ok: ..." on success.
    Requiring that marker catches a file that exits early without running any
    cases.  The outer Python process still owns timeouts and crash isolation,
    so a hang or interpreter crash is reported against the file.
    """
    return run_ski_path(os.path.join(SKI_CASES_DIR, name), name, timeout)


TEST_SKIP = {
    item.strip()
    for item in os.environ.get("SKI_TEST_SKIP", "").split(",")
    if item.strip()
}
TEST_SKIP_PREFIXES = tuple(
    item.strip()
    for item in os.environ.get("SKI_TEST_SKIP_PREFIX", "").split(",")
    if item.strip()
)
TEST_SKIP_SOURCE = os.environ.get("SKI_TEST_SKIP_SOURCE", "")


def check(name, source, *, stdout=None, stdout_all=None, stderr=None,
          not_stdout=None, not_stderr=None, code=0, env=None,
          std_prelude=True):
    if name in TEST_SKIP:
        return
    if TEST_SKIP_PREFIXES and name.startswith(TEST_SKIP_PREFIXES):
        return
    if TEST_SKIP_SOURCE and TEST_SKIP_SOURCE in source:
        return
    proc = run(source, env=env, std_prelude=std_prelude)
    combined = proc.stdout + proc.stderr
    assert "Segmentation fault" not in combined, f"{name}: crashed"
    assert proc.returncode == code, (
        f"{name}: expected exit {code}, got {proc.returncode}\n"
        f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
    )
    if stdout is not None:
        assert stdout in proc.stdout, (
            f"{name}: expected stdout to contain {stdout!r}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    if stdout_all is not None:
        for expected in stdout_all:
            assert expected in proc.stdout, (
                f"{name}: expected stdout to contain {expected!r}\n"
                f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
            )
    if stderr is not None:
        assert stderr in proc.stderr, (
            f"{name}: expected stderr to contain {stderr!r}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    if not_stderr is not None:
        assert not_stderr not in proc.stderr, (
            f"{name}: expected stderr not to contain {not_stderr!r}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    if not_stdout is not None:
        assert not_stdout not in proc.stdout, (
            f"{name}: expected stdout not to contain {not_stdout!r}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )


def ws_recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise AssertionError("websocket: unexpected EOF")
        data += chunk
    return data


def ws_read_frame(sock):
    first, second = ws_recv_exact(sock, 2)
    opcode = first & 0x0f
    masked = bool(second & 0x80)
    length = second & 0x7f
    if length == 126:
        length = int.from_bytes(ws_recv_exact(sock, 2), "big")
    elif length == 127:
        length = int.from_bytes(ws_recv_exact(sock, 8), "big")
    mask = ws_recv_exact(sock, 4) if masked else b""
    payload = ws_recv_exact(sock, length) if length else b""
    if masked:
        payload = bytes(
            byte ^ mask[i % 4] for i, byte in enumerate(payload))
    return opcode, payload


def ws_write_frame(sock, opcode, payload, masked):
    header = bytes([0x80 | opcode])
    length = len(payload)
    mask_bit = 0x80 if masked else 0
    if length <= 125:
        header += bytes([mask_bit | length])
    elif length <= 65535:
        header += bytes([mask_bit | 126]) + length.to_bytes(2, "big")
    else:
        header += bytes([mask_bit | 127]) + length.to_bytes(8, "big")
    if masked:
        mask = b"\x11\x22\x33\x44"
        header += mask
        payload = bytes(
            byte ^ mask[i % 4] for i, byte in enumerate(payload))
    sock.sendall(header + payload)


def ws_accept_key(key):
    guid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
    digest = hashlib.sha1((key + guid).encode()).digest()
    return base64.b64encode(digest).decode()


def check_interactive_continuation():
    """Verify REPL continuation prompts for multi-line empty braces."""
    if sys.platform == "win32":
        return
    try:
        import pty
        import select
    except ImportError:
        return

    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [BIN],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        close_fds=True,
    )
    os.close(slave)

    try:
        def read_available(timeout=1.0):
            data = b""
            deadline = time.time() + timeout
            while time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.05)
                if ready:
                    try:
                        chunk = os.read(master, 4096)
                    except OSError:
                        break
                    if not chunk:
                        break
                    data += chunk
                    deadline = time.time() + 0.15
                elif data:
                    break
            return data.decode("utf-8", "replace")

        assert ">" in read_available()

        os.write(master, b"if (1) {\n")
        assert ".." in read_available(), "missing empty-block continuation prompt"
        os.write(master, b"}\n")
        read_available()

        os.write(master, b"let d = {\n")
        assert ".." in read_available(), "missing empty-dict continuation prompt"
        os.write(master, b"// comment\n")
        assert ".." in read_available(), "missing comment continuation prompt"
        os.write(master, b"};\n")
        read_available()
        os.write(master, b"d\n")
        assert "= {}" in read_available(), "multi-line empty dict failed"

        os.write(master, b"1 + 2\n")
        assert "= 3" in read_available(), "REPL result failed"
        os.write(master, b"ans + 1\n")
        assert "= 4" in read_available(), "REPL ans failed"

        os.write(master, b":quit\n")
        proc.wait(timeout=2)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=2)
        os.close(master)


def check_encoding_two_byte_tables():
    """Round-trip every two-byte GBK/GB18030 table position."""
    for encoding in ("gbk", "gb18030"):
        lines = ["import std;"]
        expected = []
        for lead in range(0x81, 0xFF):
            for trail in list(range(0x40, 0x7F)) + list(range(0x80, 0xFF)):
                data = bytes((lead, trail))
                try:
                    data.decode(encoding)
                except UnicodeDecodeError:
                    continue
                hex_data = data.hex()
                lines.append(
                    f'std.bytes.hex(std.encoding.encode('
                    f'std.encoding.decode(std.bytes.from_hex("{hex_data}"), '
                    f'"{encoding}"), "{encoding}"))'
                )
                expected.append("= " + hex_data)
        proc = run("\n".join(lines) + "\n", timeout=max(30.0, DEFAULT_TIMEOUT))
        assert proc.returncode == 0, proc.stderr
        actual = [line.strip() for line in proc.stdout.splitlines()
                  if line.strip()]
        assert actual == expected, f"{encoding} table round-trip mismatch"


def check_unicode_normalization_samples():
    """Compare std.unicode against Python's Unicode 16 normalization."""
    rng = random.Random(2026)
    assigned = [
        cp for cp in range(0x110000)
        if not (0xD800 <= cp <= 0xDFFF)
        and unicodedata.category(chr(cp)) != "Cn"
    ]
    samples = [chr(cp) for cp in rng.sample(assigned, 40)]
    marks = list(range(0x300, 0x370))
    for _ in range(20):
        base = rng.choice((0x41, 0x61, 0x65, 0x4E2D, 0x1100))
        samples.append(chr(base) + chr(rng.choice(marks)))
    for _ in range(10):
        lead = rng.randint(0x1100, 0x1112)
        vowel = rng.randint(0x1161, 0x1175)
        tail = rng.choice((0, rng.randint(0x11A8, 0x11C2)))
        samples.append(chr(lead) + chr(vowel) + (chr(tail) if tail else ""))

    forms = ("nfc", "nfd", "nfkc", "nfkd")
    lines = ["import std;"]
    expected = []
    for index, sample in enumerate(samples):
        hex_data = sample.encode("utf-8").hex()
        lines.append(
            f'let sample{index} = std.encoding.decode('
            f'std.bytes.from_hex("{hex_data}"), "utf-8");'
        )
        variants = {"nfc": "Nfc", "nfd": "Nfd",
                    "nfkc": "Nfkc", "nfkd": "Nfkd"}
        for form in forms:
            lines.append(
                f'std.bytes.hex(std.encoding.encode('
                f'std.unicode.normalize(sample{index}, '
                f'std.unicode.NormalizationForm.{variants[form]}), "utf-8"))'
            )
            expected.append(
                "= " + unicodedata.normalize(
                    form.upper(), sample).encode("utf-8").hex()
            )

    proc = run("\n".join(lines) + "\n", timeout=max(30.0, DEFAULT_TIMEOUT))
    assert proc.returncode == 0, proc.stderr
    actual = [line.strip() for line in proc.stdout.splitlines()
              if line.strip()]
    assert actual == expected, "unicode normalization mismatch"


def check_extended_stdlib():
    reuse_platform = (
        sys.platform.startswith("linux") or
        sys.platform.startswith("freebsd") or
        sys.platform.startswith("dragonfly")
    )
    check(
        "std regex basics",
        "import std;\n"
        'std.regex.match("a+", "aaa")\n'
        'std.regex.match("abc", "ABC", "i")\n'
        'let m = std.regex.search("(a+)(b)", "xxaaabyy");\n'
        'std.console.write(m["text"]);\n'
        'std.console.write(m["start"]);\n'
        'std.console.write(m["groups"][1]);\n'
        'std.console.write(std.regex.replace("(a+)", "xxaaabyy", "[$1]"));\n'
        'std.console.write(std.regex.split(",", "a,b,c"));\n'
        '(std.regex.find_all("[0-9]+", "a1b22c333")).length()\n',
        stdout_all=["= true", "= true", "aaab", "2", "b",
                    "xx[aaa]byy", "[a, b, c]", "= 3"],
    )
    check(
        "std regex unicode mode",
        "import std;\n"
        'std.regex.match(".", "你", "u")\n'
        'std.regex.match("...", "你", "u")\n'
        'std.regex.match("...", "你")\n'
        'std.regex.match("\\\\p{L}+", "中文", "u")\n'
        'std.regex.match("\\\\x{4f60}", "你", "u")\n'
        'std.regex.match("\\\\w+", "中文", "u")\n'
        'std.regex.match("\\\\d+", "１２３", "u")\n'
        'std.regex.match("é", "É", "iu")\n'
        'std.regex.match("a|ab", "ab")\n'
        '(std.regex.find_all(".", "a你b", "u")).length()\n'
        '(std.regex.find_all(".", "a你b")).length()\n'
        '(std.regex.find_all("", "ab")).length()\n'
        'let u = std.regex.search("(\\\\p{L}+)", "123中文456", "u");\n'
        'std.console.write(u["text"]);\n'
        'std.console.write(u["start"]);\n'
        'std.console.write(u["end"]);\n'
        'std.console.write(u["groups"][0]);\n'
        'std.console.write(std.regex.replace("(\\\\p{Han}+)", "a你b", "[$1]", "u"));\n'
        'std.console.write(std.regex.split("\\\\s+", "a　b", "u"));\n'
        'let xs = std.regex.find_all("你", "a你b你c", "u");\n'
        'xs[1]["start"]\n'
        'xs[1]["end"]\n'
        'let b = std.regex.search("你", "a你b");\n'
        'b["start"]\n'
        'b["end"]\n',
        stdout_all=["= true", "= false", "= true", "= true", "= true",
                    "= true", "= true", "= true", "= true", "= 3", "= 5",
                    "= 3", "中文", "= 3", "= 5", "中文", "a[你]b",
                    "[a, b]", "= 3", "= 4", "= 1", "= 4"],
    )
    check(
        "std regex invalid pattern",
        'import std;\nstd.regex.match("(", "x")\n',
        stderr="invalid pattern",
    )
    check(
        "std regex invalid flag",
        'import std;\nstd.regex.match("a", "a", "z")\n',
        stderr="unknown regex flag 'z'",
    )

    check(
        "std time basics",
        "import std;\n"
        'std.time.format(0, "%Y-%m-%d %H:%M:%S", true)\n'
        'std.time.parse("1970-01-01 00:00:00", '
        '"%Y-%m-%d %H:%M:%S", true)\n'
        'std.time.now() > 0\n'
        'std.time.monotonic_ms() >= 0\n'
        'std.console.write(std.time.sleep(0))\n',
        stdout_all=["= 1970-01-01 00:00:00", "= 0", "= true", "= true",
                    "null"],
    )
    check(
        "std time invalid parse",
        'import std;\nstd.time.parse("not-a-time")\n',
        stderr="does not match format",
    )

    check(
        "std random basics",
        "import std;\n"
        "std.random.seed(123);\n"
        'std.random.int(5, 5)\n'
        'let f = std.random.float();\n'
        'std.console.write(f >= 0.0 && f < 1.0);\n'
        '(std.random.bytes(8)).length()\n'
        'std.random.choice([7])\n'
        '(std.random.shuffle([1, 2, 3])).length()\n'
        '(std.random.uuid()).length()\n',
        stdout_all=["= 5", "true", "= 8", "= 7", "= 3", "= 36"],
    )
    check(
        "std random invalid range",
        "import std;\nstd.random.int(2, 1)\n",
        stderr="minimum must not exceed maximum",
    )

    check(
        "std encoding base64 and url",
        "import std;\n"
        'std.encoding.base64_encode(std.bytes.from_string("hello"))\n'
        'std.bytes.to_string(std.encoding.base64_decode("aGVsbG8="))\n'
        'std.encoding.url_encode("a b/中")\n'
        'std.encoding.url_decode("a%20b%2F%E4%B8%AD")\n',
        stdout_all=["= aGVsbG8=", "= hello", "= a%20b%2F%E4%B8%AD",
                    "= a b/中"],
    )
    check(
        "std encoding invalid base64",
        'import std;\nstd.encoding.base64_decode("!")\n',
        stderr="invalid base64",
    )

    check(
        "std env basics",
        "import std;\n"
        'std.env.set("SKI_TEST_ENV", "abc");\n'
        'std.env.get("SKI_TEST_ENV")\n'
        'std.env.has("SKI_TEST_ENV")\n'
        'std.env.set("SKI_TEST_ENV", "changed");\n'
        'std.env.get("SKI_TEST_ENV")\n'
        'std.env.unset("SKI_TEST_ENV");\n'
        'std.env.has("SKI_TEST_ENV")\n'
        'std.env.get("SKI_TEST_ENV", "fallback")\n',
        stdout_all=["= abc", "= true", "= changed", "= false",
                    "= fallback"],
    )
    with tempfile.TemporaryDirectory() as env_tmp:
        # macOS temp dirs live under /var, a symlink to /private/var; the
        # interpreter reports canonical cwds, so compare canonical paths.
        env_tmp = os.path.realpath(env_tmp)
        env_worker = os.path.join(env_tmp, "env_worker.ski")
        with open(env_worker, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func main(ctx) {\n"
                "    let before = std.env.get(\"SKI_THREAD_ENV\");\n"
                "    std.env.set(\"SKI_THREAD_ENV\", \"child\");\n"
                "    return {\"before\": before == null ? \"null\" : "
                "before, \"after\": "
                "std.env.get(\"SKI_THREAD_ENV\")};\n"
                "}\n"
            )
        check(
            "std env thread isolation",
            "import std;\n"
            'std.env.set("SKI_THREAD_ENV", "parent");\n'
            'let msg = std.thread.Message.from({"x": 1});\n'
            f'let t = std.thread.spawn_script({ski_string(env_worker)}, msg);\n'
            'let r = t.join();\n'
            'std.console.write("child_before=" + r["value"]["before"]);\n'
            'std.console.write("|child_after=" + r["value"]["after"]);\n'
            'std.console.write("|parent=" + std.env.get("SKI_THREAD_ENV"));\n',
            stdout_all=["child_before=parent", "child_after=child",
                        "parent=parent"],
        )

        cwd_parent = os.path.join(env_tmp, "cwd_parent")
        cwd_child = os.path.join(env_tmp, "cwd_child")
        os.makedirs(cwd_parent)
        os.makedirs(cwd_child)
        with open(os.path.join(cwd_child, "marker.txt"), "w",
                  encoding="utf-8") as handle:
            handle.write("child-data")
        cwd_worker = os.path.join(env_tmp, "cwd_worker.ski")
        with open(cwd_worker, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func main(ctx) {\n"
                "    std.fs.chdir(ctx.payload[\"dir\"]);\n"
                "    return {\"cwd\": std.fs.cwd(), "
                "\"exists\": std.fs.exists(\"marker.txt\"), "
                "\"text\": std.fs.read_text(\"marker.txt\", "
                "{\"encoding\": \"utf-8\"})};\n"
                "}\n"
            )
        check(
            "std fs chdir thread isolation",
            "import std;\n"
            f"std.fs.chdir({ski_string(cwd_parent)});\n"
            "let before = std.fs.cwd();\n"
            f'let msg = std.thread.Message.from({{"dir": '
            f"{ski_string(cwd_child)}}});\n"
            f'let t = std.thread.spawn_script({ski_string(cwd_worker)}, msg);\n'
            'let r = t.join();\n'
            'std.console.write("child_text=" + r["value"]["text"]);\n'
            'std.console.write("|child_exists=" + str(r["value"]["exists"]));\n'
            'std.console.write("|parent_same=" + str(std.fs.cwd() == before));\n',
            stdout_all=["child_text=child-data", "child_exists=true",
                        "parent_same=true"],
        )

        spawn_child = os.path.join(env_tmp, "spawn_child.ski")
        with open(spawn_child, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "std.console.write_line(\"env=\" + (std.env.get(\"SKI_SPAWN_ENV\") "
                "== null ? \"null\" : "
                "std.env.get(\"SKI_SPAWN_ENV\")));\n"
                "let cwd = std.string.replace(std.fs.cwd(), \"\\\\\", \"/\");\n"
                "let want = std.string.replace("
                "str(std.env.get(\"SKI_SPAWN_CWD\")), \"\\\\\", \"/\");\n"
                "std.console.write_line(\"cwd_ok=\" + str(cwd == want));\n"
            )
        check(
            "std process spawn thread env and cwd",
            "import std;\n"
            'std.env.set("SKI_SPAWN_ENV", "from-thread");\n'
            f"std.env.set(\"SKI_SPAWN_CWD\", "
            f"{ski_string(cwd_child)});\n"
            f"std.fs.chdir({ski_string(cwd_child)});\n"
            f'let p = std.process.spawn_command('
            f"{ski_string(os.path.abspath(BIN))}, "
            f'{{"args": [{ski_string(spawn_child)}]}});\n'
            f'let line0: any = std.io.read_line(p["stdout"]);\n'
            f'let line1: any = std.io.read_line(p["stdout"]);\n'
            "std.console.write(std.bytes.to_string(line0));\n"
            "std.console.write(std.bytes.to_string(line1));\n"
            "std.process.wait(p);\n",
            stdout_all=["env=from-thread", "cwd_ok=true"],
        )

    check(
        "std crypto sha256",
        "import std;\n"
        'std.crypto.sha256("abc")\n'
        'std.crypto.sha256("")\n'
        'std.crypto.hmac_sha256("key", '
        '"The quick brown fox jumps over the lazy dog")\n',
        stdout_all=[
            "= ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "= e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "= f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        ],
    )

    with tempfile.TemporaryDirectory() as tmp:
        base = tmp.replace("\\", "\\\\").replace('"', '\\"')
        host_sep = "\\" if sys.platform == "win32" else "/"
        host_join = f"{tmp}{host_sep}a{host_sep}b{host_sep}x.txt"
        check(
            "std fs directory and path helpers",
            "import std;\n"
            "import std.path;\n"
            f'std.fs.mkdir("{base}/a/b", {{"recursive": true}});\n'
            f'std.fs.write_text("{base}/a/b/x.txt", "hi");\n'
            f'std.console.write(std.fs.listdir("{base}/a/b", {{}}));\n'
            f'std.console.write(std.enum.tag(std.fs.stat("{base}/a/b/x.txt", {{}})["kind"]));\n'
            f'std.console.write(std.fs.stat("{base}/a/b/x.txt", {{}})["size"]);\n'
            f'std.console.write(path.join(["{base}", "a", "b", "x.txt"], '
            f'{{"style": path.HOST}}));\n'
            f'std.console.write(path.basename("{base}/a/b/x.txt", '
            f'{{"style": path.HOST}}));\n'
            f'std.console.write(path.dirname("{base}/a/b/x.txt", '
            f'{{"style": path.HOST}}));\n'
            f'std.console.write(path.extname("{base}/a/b/x.txt", '
            f'{{"style": path.HOST}}));\n'
            f'std.console.write(path.normalize("{base}/a/../a/b/./x.txt", '
            f'{{"style": path.HOST}}));\n'
            f'std.fs.rename("{base}/a/b/x.txt", "{base}/a/b/y.txt", {{}});\n'
            f'std.console.write(std.fs.exists("{base}/a/b/y.txt"));\n'
            f'std.fs.remove("{base}/a/b/y.txt", {{}});\n'
            f'std.fs.exists("{base}/a/b/y.txt")\n',
            stdout_all=["[x.txt]", "std.fs.FileKind.File", "2",
                        host_join, "x.txt",
                        f"{tmp}{host_sep}a{host_sep}b",
                        ".txt", host_join, "true", "= false"],
        )

    if sys.platform != "win32":
        check(
            "std process run",
            "import std;\n"
            'let r = std.process.run_command("printf hello");\n'
            'std.console.write(r["status"]);\n'
            'std.console.write(std.bytes.to_string(r["stdout"]));\n'
            'let r2 = std.process.run_command("cat", {"stdin": "abc"});\n'
            'std.console.write(std.bytes.to_string(r2["stdout"]));\n'
            'let r3 = std.process.run_command("pwd", {"cwd": "/tmp"});\n'
            'std.console.write(std.bytes.to_string(r3["stdout"]));\n'
            'let r4 = std.process.run_command("printf %s \\"$FOO\\"", '
            '{"env": {"FOO": "bar"}});\n'
            'std.console.write(std.bytes.to_string(r4["stdout"]));\n'
            'let r5 = std.process.run_command("echo out; echo err >&2; exit 3");\n'
            'std.console.write(r5["status"]);\n'
            'std.console.write(std.bytes.to_string(r5["stdout"]));\n'
            'std.console.write(std.bytes.to_string(r5["stderr"]));\n',
            stdout_all=["0", "hello", "abc", "/tmp", "bar", "3", "out",
                        "err"],
        )
        check(
            "std process spawn stdout",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/echo", {"args": ["spawn"]});\n'
            'std.console.write(std.process.pid(p) > 0);\n'
            'let out: any = std.io.read(p["stdout"], 4096);\n'
            'std.console.write(std.bytes.to_string(out));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=["true", "spawn", "0"],
        )
        check(
            "std process spawn stdin",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/cat");\n'
            'std.io.write_text(p["stdin"], "abc");\n'
            'std.io.close(p["stdin"]);\n'
            'let out: any = std.io.read(p["stdout"], 4096);\n'
            'std.console.write(std.bytes.to_string(out));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=["abc", "0"],
        )
        check(
            "std process spawn stderr",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/sh", '
            '{"args": ["-c", "echo out; echo err >&2; exit 3"]});\n'
            'let out: any = std.io.read(p["stdout"], 4096);\n'
            'let err: any = std.io.read(p["stderr"], 4096);\n'
            'std.console.write(std.bytes.to_string(out));\n'
            'std.console.write(std.bytes.to_string(err));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=["out", "err", "3"],
        )
        check(
            "std process spawn async",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/echo", {"args": ["async"]});\n'
            'let data: any = await std.io.read_async(p["stdout"], 4096);\n'
            'std.console.write(std.bytes.to_string(data));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=["async", "0"],
        )
        check(
            "std process spawn async write",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/cat");\n'
            'std.console.write(await std.io.write_text_async(p["stdin"], "abc"));\n'
            'std.io.close(p["stdin"]);\n'
            'let data: any = await std.io.read_async(p["stdout"], 4096);\n'
            'std.console.write(std.bytes.to_string(data));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=["3", "abc", "0"],
        )
        check(
            "std process command names",
            "import std;\n"
            'let rc = std.process.run_command("/bin/echo hi");\n'
            'std.console.write(rc["status"]); std.console.write(":");\n'
            'std.console.write(std.bytes.to_string(rc["stdout"]));\n'
            'let p = std.process.spawn_command("/bin/echo", '
            '{"args": ["cmd"]});\n'
            'std.console.write(std.process.pid(p) > 0); std.console.write("|");\n'
            'let out: any = std.io.read(p["stdout"], 4096);\n'
            'std.console.write(std.bytes.to_string(out));\n'
            'std.console.write(std.process.wait(p));\n',
            stdout="0:hi\ntrue|cmd\n0",
        )
        true_bin = shutil.which("true") or "/bin/true"
        check(
            "std process spawn repeated close",
            "import std;\n"
            "for (let i = 0; i < 5; i++) {\n"
            f'  let p = std.process.spawn_command({ski_string(true_bin)});\n'
            "  std.process.wait(p);\n"
            "  std.process.close(p);\n"
            "}\n"
            "1\n",
            stdout="= 1",
        )
        check(
            "std process spawn kill",
            "import std;\n"
            'let p = std.process.spawn_command("/bin/sleep", {"args": ["5"]});\n'
            'std.process.kill(p);\n'
            'std.console.write(std.process.wait(p) > 0);\n',
            stdout="true",
        )
        check(
            "std io standard streams",
            "import std;\n"
            'std.io.write_text(std.io.stdout, "hello\\n");\n'
            'std.io.flush(std.io.stdout);\n',
            stdout="hello",
        )

    check(
        "std process encoded entry",
        "import std;\n"
        "func worker(ctx) {\n"
        '  return {"v": ctx.payload["n"] + 1};\n'
        "}\n"
        "let blob = std.entry.encode(worker);\n"
        "let r = std.process.run_entry(blob, "
        'std.thread.Message.from({"n": 4}));\n'
        'std.console.write(r["ok"]); std.console.write(":"); std.console.write(r["value"]["v"]); std.console.write("|");\n'
        "let p = std.process.spawn_entry(blob, "
        'std.thread.Message.from({"n": 7}));\n'
        "std.console.write(std.process.pid(p) > 0); std.console.write(\"|\");\n"
        "let r2 = std.process.result(p, 10000);\n"
        'std.console.write(r2["value"]["v"]); std.console.write("|");\n'
        "func bad(ctx) { missing_function(); }\n"
        "let bad_blob = std.entry.encode(bad);\n"
        "let r3 = std.process.run_entry(bad_blob, "
        "std.thread.Message.from({}));\n"
        'std.console.write(r3["ok"]); std.console.write("|");\n',
        stdout="true:5|true|8|false|",
    )

    check(
        "std process entry",
        "import std;\n"
        "func entry(ctx) {\n"
        '  return {"v": ctx.payload["n"] * 2};\n'
        "}\n"
        "let blob = std.entry.encode(entry);\n"
        "let r = std.process.run_entry(blob, "
        'std.thread.Message.from({"n": 21}));\n'
        'std.console.write(r["ok"]); std.console.write(":"); std.console.write(r["value"]["v"]); std.console.write("|");\n'
        "let p = std.process.spawn_entry(blob, "
        'std.thread.Message.from({"n": 5}));\n'
        "let r2 = std.process.result(p, 10000);\n"
        'std.console.write(r2["value"]["v"]); std.console.write("|");\n',
        stdout="true:42|10|",
    )

    check(
        "std entry requires one parameter",
        "import std;\n"
        "func bad() { return 1; }\n"
        "std.entry.encode(bad);\n",
        stderr="entry must be a non-generator function with one parameter",
    )

    check(
        "std function names",
        "import std;\n"
        "func entry(ctx) {\n"
        '  return {"v": ctx.payload["n"] * 2};\n'
        "}\n"
        "let r = std.process.run_function(entry, "
        'std.thread.Message.from({"n": 21}));\n'
        'std.console.write(r["value"]["v"]); std.console.write("|");\n'
        "let p = std.process.spawn_function(entry, "
        'std.thread.Message.from({"n": 5}));\n'
        "let r2 = std.process.result(p, 10000);\n"
        'std.console.write(r2["value"]["v"]); std.console.write("|");\n',
        stdout="42|10|",
    )

    with tempfile.TemporaryDirectory() as worker_tmp:
        worker_script = os.path.join(worker_tmp, "worker.ski")
        with open(worker_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "std.io.write_all(std.io.stdout, std.bytes.from_string("
                "\"{\\\"ready\\\":true,\\\"version\\\":1}\\n\"));\n"
                "std.io.flush(std.io.stdout);\n"
                "while (true) {\n"
                "  let line: any = std.io.read_line(std.io.stdin);\n"
                "  if (line == null) { break; }\n"
                "  let request = std.json.parse(std.bytes.to_string(line));\n"
                "  let result = request[\"params\"][0] + "
                "request[\"params\"][1];\n"
                "  let response = {\"id\": request[\"id\"], "
                "\"ok\": true, \"result\": result};\n"
                "  std.io.write_all(std.io.stdout, std.bytes.from_string("
                "std.json.stringify(response) + \"\\n\"));\n"
                "  std.io.flush(std.io.stdout);\n"
                "}\n"
            )
        worker_path = worker_script.replace("\\", "\\\\")
        binary_path = os.path.abspath(BIN).replace("\\", "\\\\")
        check(
            "json lines worker over pipes",
            "import std;\n"
            f'let p = std.process.spawn_command("{binary_path}", '
            f'{{"args": ["{worker_path}"]}});\n'
            'let ready: any = std.io.read_line(p["stdout"]);\n'
            'std.console.write(std.bytes.to_string(ready));\n'
            'std.io.write_all(p["stdin"], std.bytes.from_string('
            '"{\\"id\\":1,\\"params\\":[2,3]}\\n"));\n'
            'std.io.flush(p["stdin"]);\n'
            'let line: any = std.io.read_line(p["stdout"]);\n'
            'std.console.write(std.bytes.to_string(line));\n'
            'std.io.close(p["stdin"]);\n'
            'std.console.write(std.process.wait(p));\n',
            stdout_all=['{"ready":true,"version":1}',
                        '{"id":1,"ok":true,"result":5}', "0"],
        )
        check(
            "std.worker pool call and map",
            "import std;\n"
            f'let pool = std.worker.pool(2, "{worker_path}");\n'
            'let one = std.worker.call(pool, "add", [2, 3]);\n'
            'std.console.write(std.result.unwrap(one));\n'
            'std.console.write(std.worker.map(pool, "add", '
            '[[1, 2], [3, 4], [5, 6]]));\n'
            'std.worker.shutdown(pool);\n',
            stdout_all=["5", "[3, 7, 11]"],
        )
        check(
            "std.worker method interface and rpc protos",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{worker_path}");\n'
            'std.console.write(std.result.unwrap(pool.call("add", [2, 3])));\n'
            'let job = pool.submit("add", [4, 5]);\n'
            'std.console.write(str(pool is RpcClient));\n'
            'std.console.write(str(job is RpcJob));\n'
            'std.console.write(std.result.unwrap(job.wait(5000)));\n'
            'std.console.write(std.meta.protocols(pool)[0]);\n'
            'std.console.write(std.meta.protocols(job)[0]);\n'
            'pool.shutdown();\n',
            stdout_all=["5", "true", "true", "9",
                        "std.traits.RpcClient", "std.traits.RpcJob"],
        )
        rpc_worker_script = os.path.join(worker_tmp, "rpc_worker.ski")
        with open(rpc_worker_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "import std.rpc;\n"
                "rpc.serve(func(method, params) {\n"
                "  if (method == \"add\") {\n"
                "    return params[0] + params[1];\n"
                "  }\n"
                "  std.error.fail!(\"unknown method \" + method);\n"
                "});\n"
            )
        rpc_worker_path = rpc_worker_script.replace("\\", "\\\\")
        check(
            "std.rpc serve worker loop",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{rpc_worker_path}");\n'
            'std.console.write(std.result.unwrap(pool.call("add", [2, 3])));\n'
            'std.console.write(str(std.result.is_err(pool.call("nope", []))));\n'
            'pool.shutdown();\n',
            stdout_all=["5", "true"],
        )
        rpc_hybrid_script = os.path.join(worker_tmp, "rpc_hybrid_worker.ski")
        with open(rpc_hybrid_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "import std.rpc;\n"
                "rpc.serve(func(method, params, body) {\n"
                "  if (method == \"echo\") {\n"
                "    return {\"value\": params[0], \"body\": body};\n"
                "  }\n"
                "  std.error.fail!(\"unknown method \" + method);\n"
                "}, {\"protocol\": std.ipc.Protocol.Hybrid});\n"
            )
        rpc_hybrid_path = rpc_hybrid_script.replace("\\", "\\\\")
        check(
            "std.rpc hybrid serve",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{rpc_hybrid_path}", '
            '{"protocol": std.ipc.Protocol.Hybrid});\n'
            'let reply = std.result.unwrap(pool.call_bytes('
            '"echo", ["ok"], std.bytes.from_string("payload")));\n'
            'std.console.write(reply["value"]);\n'
            'std.console.write(std.bytes.to_string(reply["body"]));\n'
            'pool.shutdown();\n',
            stdout_all=["ok", "payload"],
        )
        rpc_object_script = os.path.join(worker_tmp, "rpc_server_object.ski")
        with open(rpc_object_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "import std.rpc;\n"
                "let server = rpc.server(func(method, params) {\n"
                "  if (method == \"mul\") {\n"
                "    return params[0] * params[1];\n"
                "  }\n"
                "  std.error.fail!(\"unknown method \" + method);\n"
                "});\n"
                "server.serve();\n"
            )
        rpc_object_path = rpc_object_script.replace("\\", "\\\\")
        check(
            "std.rpc server object",
            "import std;\n"
            "import std.rpc;\n"
            "let local = rpc.server(func(method, params) { return 0; });\n"
            "std.console.write(str(local is RpcServer));\n"
            f'let pool = std.worker.pool(1, "{rpc_object_path}");\n'
            'std.console.write(std.result.unwrap(pool.call("mul", [6, 7])));\n'
            'pool.shutdown();\n',
            stdout_all=["true", "42"],
        )
        rpc_in_file = os.path.join(worker_tmp, "rpc_in.jsonl")
        rpc_out_file = os.path.join(worker_tmp, "rpc_out.jsonl")
        rpc_in_path = rpc_in_file.replace("\\", "\\\\")
        rpc_out_path = rpc_out_file.replace("\\", "\\\\")
        check(
            "std.rpc file transport and stats",
            "import std;\n"
            "import std.rpc;\n"
            f'std.fs.write_text("{rpc_in_path}", '
            '"{\\"id\\":1,\\"method\\":\\"add\\",\\"params\\":[2,3]}\\n'
            '{\\"id\\":2,\\"method\\":\\"nope\\",\\"params\\":[]}\\n", {"encoding": "utf-8"});\n'
            f'let input = std.fs.open("{rpc_in_path}", std.fs.OpenMode.Read);\n'
            f'let output = std.fs.open("{rpc_out_path}", std.fs.OpenMode.WriteUpdate);\n'
            "let server = rpc.server(func(method, params) {\n"
            '  if (method == "add") { return params[0] + params[1]; }\n'
            '  std.error.fail!("unknown method " + method);\n'
            '}, {"input": input, "output": output, "ready": false});\n'
            "let n = server.serve();\n"
            "std.io.flush(output);\n"
            "std.io.close(input);\n"
            "std.io.close(output);\n"
            f'let text = std.fs.read_text("{rpc_out_path}", '
            '{"encoding": "utf-8"});\n'
            'std.console.write("n=" + str(n));\n'
            'std.console.write("result=" + str(std.string.contains(text, '
            '"\\"result\\":5")));\n'
            'std.console.write("error=" + str(std.string.contains(text, '
            '"\\"ok\\":false")));\n'
            'std.console.write("served=" + str(server.stats()["served"]));\n'
            'std.console.write("errors=" + str(server.stats()["errors"]));\n'
            'std.console.write("protocol=" + server.stats()["protocol"]);\n',
            stdout_all=["n=2", "result=1", "error=1", "served=2",
                        "errors=1", "protocol=jsonl"],
        )
        check(
            "std.rpc connection client",
            "import std;\n"
            "import std.rpc;\n"
            f'let conn = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            'std.console.write("rpc=" + str(conn is RpcClient));\n'
            'std.console.write("pid=" + str(conn.pid() > 0));\n'
            'std.console.write("call=" + str(std.result.unwrap('
            'conn.call("add", [2, 3]))));\n'
            'let job = conn.submit("add", [4, 5]);\n'
            'std.console.write("jobrpc=" + str(job is RpcJob));\n'
            'std.console.write("job=" + str(job.wait(5000)));\n'
            'std.console.write("done=" + str(job.done()));\n'
            'std.console.write("timeout=" + str(std.result.unwrap('
            'conn.call_timeout("add", [1, 1], 1000))));\n'
            'let reply = std.result.unwrap(conn.call_bytes('
            '"add", [5, 6], std.bytes.from_string("")));\n'
            'std.console.write("bytes=" + str(reply["value"]));\n'
            'std.console.write("calls=" + str(conn.stats()["calls"]));\n'
            'std.console.write("errors=" + str(conn.stats()["errors"]));\n'
            "conn.close();\n"
            'std.console.write("closed=" + str(conn.stats()["closed"]));\n'
            'std.console.write("after=" + str(std.result.is_err('
            'conn.call("add", [1, 2]))));\n',
            stdout_all=["rpc=true", "pid=true", "call=5", "jobrpc=true",
                        "job=ok(9)", "done=true", "timeout=2", "bytes=11",
                        "calls=4", "errors=0", "closed=true",
                        "after=true"],
        )
        check(
            "std.rpc connection error result",
            "import std;\n"
            "import std.rpc;\n"
            f'let conn = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            'let bad = conn.call("nope", []);\n'
            'std.console.write("err=" + str(std.result.is_err(bad)));\n'
            'std.console.write("kind=" + std.error.kind(std.result.error(bad)));\n'
            'std.console.write("msg=" + std.error.message(std.result.error(bad)));\n'
            'std.console.write("errors=" + str(conn.stats()["errors"]));\n'
            "conn.close();\n",
            stdout_all=["err=true", "kind=worker",
                        "msg=unknown method nope", "errors=1"],
        )
        check(
            "std.rpc connect existing pipe hybrid",
            "import std;\n"
            "import std.rpc;\n"
            f'let piped = std.process.spawn_pipe("{binary_path}", '
            f'{{"args": ["{rpc_hybrid_path}"]}});\n'
            'let conn = rpc.connect(piped["io"], '
            '{"protocol": std.ipc.Protocol.Hybrid});\n'
            'let reply = std.result.unwrap(conn.call_bytes('
            '"echo", ["ok"], std.bytes.from_string("payload")));\n'
            'std.console.write("value=" + reply["value"]);\n'
            'std.console.write("body=" + std.bytes.to_string(reply["body"]));\n'
            "conn.close();\n",
            stdout_all=["value=ok", "body=payload"],
        )
        rpc_codec_script = os.path.join(worker_tmp, "rpc_codec_worker.ski")
        with open(rpc_codec_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "import std.rpc;\n"
                "func enc(frame: dict): string {\n"
                "  return \"RPC1 \" + std.json.stringify(frame);\n"
                "}\n"
                "func dec(line: string): dict {\n"
                "  return std.json.parse(std.string.substr(line, 5));\n"
                "}\n"
                "rpc.serve(func(method, params) {\n"
                "  if (method == \"add\") {\n"
                "    return params[0] + params[1];\n"
                "  }\n"
                "  std.error.fail!(\"unknown method \" + method);\n"
                "}, {\"encode\": enc, \"decode\": dec});\n"
            )
        rpc_codec_path = rpc_codec_script.replace("\\", "\\\\")
        check(
            "std.rpc custom framing",
            "import std;\n"
            "import std.rpc;\n"
            "func enc(frame: dict): string {\n"
            '  return "RPC1 " + std.json.stringify(frame);\n'
            "}\n"
            "func dec(line: string): dict {\n"
            "  return std.json.parse(std.string.substr(line, 5));\n"
            "}\n"
            f'let conn = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_codec_path}"], "encode": enc, '
            f'"decode": dec}});\n'
            'std.console.write("call=" + str(std.result.unwrap('
            'conn.call("add", [2, 3]))));\n'
            'let bad = conn.call("nope", []);\n'
            'std.console.write("err=" + str(std.result.is_err(bad)));\n'
            'std.console.write("kind=" + std.error.kind(std.result.error(bad)));\n'
            'std.console.write("errors=" + str(conn.stats()["errors"]));\n'
            "conn.close();\n",
            stdout_all=["call=5", "err=true", "kind=worker", "errors=1"],
        )
        check(
            "std.rpc pipelined submit",
            "import std;\n"
            "import std.rpc;\n"
            f'let conn = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            'let a = conn.submit("add", [1, 2]);\n'
            'let b = conn.submit("add", [3, 4]);\n'
            'std.console.write("ids=" + str(a.id() < b.id()));\n'
            'std.console.write("b=" + str(b.wait(5000)));\n'
            'std.console.write("a_done=" + str(a.done()));\n'
            'std.console.write("a=" + str(a.wait(5000)));\n'
            'std.console.write("pending=" + str(conn.stats()["pending"]));\n'
            'std.console.write("calls=" + str(conn.stats()["calls"]));\n'
            "conn.close();\n",
            stdout_all=["ids=true", "b=ok(7)", "a_done=true", "a=ok(3)",
                        "pending=0", "calls=2"],
        )
        check(
            "std.rpc pool round robin",
            "import std;\n"
            "import std.rpc;\n"
            f'let a = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            f'let b = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            "let p = rpc.pool([a, b]);\n"
            'std.console.write("rpc=" + str(p is RpcClient));\n'
            'std.console.write("clients=" + str(p.stats()["clients"]));\n'
            'std.console.write("a=" + str(std.result.unwrap('
            'p.call("add", [1, 2]))));\n'
            'std.console.write("b=" + str(std.result.unwrap('
            'p.call_timeout("add", [10, 20], 5000))));\n'
            'std.console.write("c=" + str(std.result.unwrap('
            'p.call("add", [100, 200]))));\n'
            'let j = p.submit("add", [4, 5]);\n'
            'std.console.write("jobrpc=" + str(j is RpcJob));\n'
            'std.console.write("j=" + str(std.result.unwrap(j.wait(5000))));\n'
            'std.console.write("calls=" + str(p.stats()["calls"]));\n'
            "p.close();\n"
            'let after = p.call("add", [1, 1]);\n'
            'std.console.write("closed=" + str(p.stats()["closed"]));\n'
            'std.console.write("after=" + str(std.result.is_err(after)));\n',
            stdout_all=["rpc=true", "clients=2", "a=3", "b=30", "c=300",
                        "jobrpc=true", "j=9", "calls=4", "closed=true",
                        "after=true"],
        )
        rpc_double_script = os.path.join(worker_tmp, "rpc_double_worker.ski")
        with open(rpc_double_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "import std.rpc;\n"
                "rpc.serve(func(method, params) {\n"
                "  if (method == \"double\") {\n"
                "    return params[0] * 2;\n"
                "  }\n"
                "  std.error.fail!(\"unknown method \" + method);\n"
                "});\n"
            )
        rpc_double_path = rpc_double_script.replace("\\", "\\\\")
        check(
            "std.rpc pool map",
            "import std;\n"
            "import std.rpc;\n"
            f'let a = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_double_path}"]}});\n'
            f'let b = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_double_path}"]}});\n'
            "let p = rpc.pool([a, b]);\n"
            'let results = p.map("double", [1, 2, 3, 4]);\n'
            "let sum = 0;\n"
            "for r in results {\n"
            "  sum = sum + std.result.unwrap(r);\n"
            "}\n"
            'std.console.write("sum=" + str(sum));\n'
            'std.console.write("calls=" + str(p.stats()["calls"]));\n'
            "p.close();\n",
            stdout_all=["sum=20", "calls=4"],
        )
        check(
            "std.rpc pool with native worker pool",
            "import std;\n"
            "import std.rpc;\n"
            f'let native = std.worker.pool(2, "{rpc_worker_path}");\n'
            f'let conn = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            "let p = rpc.pool([native, conn]);\n"
            'std.console.write("a=" + str(std.result.unwrap('
            'p.call("add", [1, 2]))));\n'
            'std.console.write("b=" + str(std.result.unwrap('
            'p.call_timeout("add", [10, 20], 5000))));\n'
            'let j = p.submit("add", [4, 5]);\n'
            'std.console.write("j=" + str(std.result.unwrap(j.wait(5000))));\n'
            'std.console.write("clients=" + str(p.stats()["clients"]));\n'
            "p.close();\n",
            stdout_all=["a=3", "b=30", "j=9", "clients=2"],
        )
        check(
            "std.rpc pool circuit breaker",
            "import std;\n"
            "import std.rpc;\n"
            f'let good = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            f'let bad = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            "bad.close();\n"
            'let p = rpc.pool([good, bad], '
            '{"failure_limit": 2, "cooldown_ms": 100000});\n'
            'let r1 = p.call("add", [1, 2]);\n'
            'let r2 = p.call("add", [10, 20]);\n'
            'let r3 = p.call("add", [100, 200]);\n'
            'let r4 = p.call("add", [1000, 2000]);\n'
            'std.console.write("r1=" + str(std.result.unwrap(r1)));\n'
            'std.console.write("r2err=" + str(std.result.is_err(r2)));\n'
            'std.console.write("r3=" + str(std.result.unwrap(r3)));\n'
            'std.console.write("r4err=" + str(std.result.is_err(r4)));\n'
            'std.console.write("open=" + str(p.health()[1]["open"]));\n'
            'std.console.write("healthy=" + str(p.stats()["healthy"]));\n'
            'let r5 = p.call("add", [3, 4]);\n'
            'std.console.write("r5=" + str(std.result.unwrap(r5)));\n'
            "p.reset();\n"
            'std.console.write("reset=" + str(p.health()[1]["failures"]));\n'
            'std.console.write("healthy2=" + str(p.stats()["healthy"]));\n'
            "p.close();\n",
            stdout_all=["r1=3", "r2err=true", "r3=300", "r4err=true",
                        "open=true", "healthy=1", "r5=7", "reset=0",
                        "healthy2=2"],
        )
        check(
            "std.rpc pool circuit cooldown",
            "import std;\n"
            "import std.rpc;\n"
            f'let good = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            f'let bad = rpc.spawn("{binary_path}", '
            f'{{"args": ["{rpc_worker_path}"]}});\n'
            "bad.close();\n"
            'let p = rpc.pool([good, bad], '
            '{"failure_limit": 1, "cooldown_ms": 150});\n'
            'let r1 = p.call("add", [1, 2]);\n'
            'let r2 = p.call("add", [10, 20]);\n'
            'std.console.write("open=" + str(p.health()[1]["open"]));\n'
            "std.task.sleep(200).wait();\n"
            'std.console.write("cool=" + str(p.health()[1]["open"]));\n'
            'let r3 = p.call("add", [3, 4]);\n'
            'std.console.write("r3=" + str(std.result.unwrap(r3)));\n'
            'std.console.write("failures=" + str(p.health()[1]["failures"]));\n'
            "p.close();\n",
            stdout_all=["open=true", "cool=false", "r3=7", "failures=1"],
        )
        restart_script = os.path.join(worker_tmp, "restart.ski")
        with open(restart_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "std.io.write_all(std.io.stdout, std.bytes.from_string("
                "\"{\\\"ready\\\":true,\\\"version\\\":1}\\n\"));\n"
                "std.io.flush(std.io.stdout);\n"
                "while (true) {\n"
                "  let line: any = std.io.read_line(std.io.stdin);\n"
                "  if (line == null) { break; }\n"
                "  let request = std.json.parse(std.bytes.to_string(line));\n"
                "  let method = request[\"method\"];\n"
                "  if (method == \"die\") { break; }\n"
                "  if (method == \"slow\") { std.time.sleep(500); }\n"
                "  let result = request[\"params\"][0] + "
                "request[\"params\"][1];\n"
                "  let response = {\"id\": request[\"id\"], "
                "\"ok\": true, \"result\": result};\n"
                "  std.io.write_all(std.io.stdout, std.bytes.from_string("
                "std.json.stringify(response) + \"\\n\"));\n"
                "  std.io.flush(std.io.stdout);\n"
                "}\n"
            )
        restart_path = restart_script.replace("\\", "\\\\")
        check(
            "std.rpc connection reconnect",
            "import std;\n"
            "import std.rpc;\n"
            f'let c = rpc.spawn("{binary_path}", '
            f'{{"args": ["{restart_path}"]}});\n'
            'std.console.write("before=" + str(std.result.unwrap('
            'c.call("add", [1, 2]))));\n'
            'std.console.write("dieerr=" + str(std.result.is_err('
            'c.call("die", [1, 2]))));\n'
            "let opened = c.reconnect();\n"
            'std.console.write("opened=" + str(std.result.is_ok(opened)));\n'
            'std.console.write("after=" + str(std.result.unwrap('
            'c.call("add", [10, 20]))));\n'
            'std.console.write("rec=" + str(c.stats()["reconnects"]));\n'
            "c.close();\n",
            stdout_all=["before=3", "dieerr=true", "opened=true",
                        "after=30", "rec=1"],
        )
        check(
            "std.rpc pool auto reconnect",
            "import std;\n"
            "import std.rpc;\n"
            f'let c = rpc.spawn("{binary_path}", '
            f'{{"args": ["{restart_path}"]}});\n'
            'let p = rpc.pool([c], '
            '{"failure_limit": 1, "cooldown_ms": 100000});\n'
            'std.console.write("before=" + str(std.result.unwrap('
            'p.call("add", [1, 2]))));\n'
            'std.console.write("dieerr=" + str(std.result.is_err('
            'p.call("die", [3, 4]))));\n'
            'std.console.write("failures=" + str(p.health()[0]["failures"]));\n'
            'std.console.write("after=" + str(std.result.unwrap('
            'p.call("add", [10, 20]))));\n'
            'std.console.write("rec=" + str(p.stats()["reconnects"]));\n'
            'std.console.write("healthy=" + str(p.stats()["healthy"]));\n'
            "p.close();\n",
            stdout_all=["before=3", "dieerr=true", "failures=0",
                        "after=30", "rec=1", "healthy=1"],
        )
        check(
            "std.worker submit and wait",
            "import std;\n"
            f'let pool = std.worker.pool(2, "{worker_path}");\n'
            'let a = std.worker.submit(pool, "add", [1, 2]);\n'
            'let b = std.worker.submit(pool, "add", [3, 4]);\n'
            'let c = std.worker.submit(pool, "add", [5, 6]);\n'
            'std.console.write(std.result.unwrap(std.worker.wait(a)));\n'
            'std.console.write(std.result.unwrap(std.worker.wait(b)));\n'
            'std.console.write(std.result.unwrap(std.worker.wait(c)));\n'
            'let stats = std.worker.stats(pool);\n'
            'std.console.write(stats["workers"]);\n'
            'std.console.write(stats["available"]);\n'
            'std.worker.shutdown(pool);\n',
            stdout_all=["3", "7", "11", "2", "2"],
        )
        check(
            "std.worker crash and timeout restart",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{restart_path}");\n'
            'std.console.write(std.result.is_err('
            'std.worker.call(pool, "die", [1, 2])));\n'
            'std.console.write(std.result.unwrap('
            'std.worker.call(pool, "add", [2, 3])));\n'
            'std.console.write(std.result.is_err('
            'std.worker.call(pool, "slow", [1, 2], 100)));\n'
            'std.console.write(std.result.unwrap('
            'std.worker.call(pool, "add", [4, 5])));\n'
            'std.worker.shutdown(pool);\n',
            stdout_all=["true", "5", "true", "9"],
        )
        hybrid_script = os.path.join(worker_tmp, "hybrid_worker.ski")
        with open(hybrid_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "std.io.write_all(std.io.stdout, std.bytes.from_string("
                "\"{\\\"ready\\\":true,\\\"version\\\":1,"
                "\\\"protocol\\\":\\\"hybrid\\\"}\\n\"));\n"
                "std.io.flush(std.io.stdout);\n"
                "while (true) {\n"
                "  let line: any = std.io.read_line(std.io.stdin);\n"
                "  if (line == null) { break; }\n"
                "  let request = std.json.parse(std.bytes.to_string(line));\n"
                "  let body = std.bytes.from_string(\"\");\n"
                "  if (request[\"body_len\"] > 0) {\n"
                "    body = std.io.read_exact(std.io.stdin, "
                "request[\"body_len\"]);\n"
                "  }\n"
                "  let response = {\"id\": request[\"id\"], "
                "\"ok\": true, \"result\": request[\"params\"][0], "
                "\"body_len\": (body).length()};\n"
                "  std.io.write_all(std.io.stdout, std.bytes.from_string("
                "std.json.stringify(response) + \"\\n\"));\n"
                "  std.io.write_all(std.io.stdout, body);\n"
                "  std.io.flush(std.io.stdout);\n"
                "}\n"
            )
        hybrid_path = hybrid_script.replace("\\", "\\\\")
        check(
            "std.worker hybrid call_bytes",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{hybrid_path}", '
            '{"protocol": std.ipc.Protocol.Hybrid});\n'
            'let reply = std.result.unwrap(std.worker.call_bytes('
            'pool, "echo", [7], std.bytes.from_string("raw-body-123")));\n'
            'std.console.write(reply["value"]);\n'
            'std.console.write(std.bytes.to_string(reply["body"]));\n'
            'std.worker.shutdown(pool);\n',
            stdout_all=["7", "raw-body-123"],
        )
        check(
            "std.worker hybrid submit_bytes",
            "import std;\n"
            f'let pool = std.worker.pool(1, "{hybrid_path}", '
            '{"protocol": std.ipc.Protocol.Hybrid});\n'
            'let job = std.worker.submit_bytes('
            'pool, "echo", [9], std.bytes.from_string("two"));\n'
            'let reply = std.result.unwrap(std.worker.wait(job));\n'
            'std.console.write(reply["value"]);\n'
            'std.console.write(std.bytes.to_string(reply["body"]));\n'
            'std.worker.shutdown(pool);\n',
            stdout_all=["9", "two"],
        )
        serve_worker_script = os.path.join(
            worker_tmp, "serve_worker.ski")
        with open(serve_worker_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func handle(req) {\n"
                "  return {\"status\": 200,\n"
                "          \"headers\": {\"Content-Type\": \"text/plain\",\n"
                "                      \"X-Method\": req[\"method\"],\n"
                "                      \"X-Major\": str(req[\"http_major\"]),\n"
                "                      \"X-Keep\": str(req[\"keep_alive\"]),\n"
                "                      \"X-Remote\": str(req[\"remote_addr\"])},\n"
                "          \"body\": std.bytes.to_string(req[\"body\"])};\n"
                "}\n"
            )
        serve_worker_path = serve_worker_script.replace("\\", "\\\\")
        serve_script = os.path.join(worker_tmp, "serve_processes.ski")
        with open(serve_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{serve_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "std.console.write_line(\"server=\" + std.server.strategy_name(srv.strategy) + \":\" + "
                "srv.capabilities()[\"platform\"] + \":\" + "
                "str(srv.capabilities()[\"http1\"]));\n"
                "std.console.write_line(\"ps=\" + std.server.strategy_name(srv.strategy) + \":\" + "
                "str(srv.capabilities()[\"dispatch\"]) + \":\" + "
                "str(srv.stats()[\"workers\"]));\n"
                "std.console.write_line(srv.join(5000));\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), serve_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_processes did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            request = urllib.request.Request(
                f"http://127.0.0.1:{port_line}/echo",
                data=b"hello-body",
                method="POST",
            )
            with urllib.request.urlopen(request, timeout=10) as response:
                assert response.status == 200
                assert response.read() == b"hello-body"
                assert response.headers.get("X-Method") == "POST"
                assert response.headers.get("X-Major") == "1"
                assert response.headers.get("X-Remote") == "127.0.0.1", dict(
                    response.headers)
                assert response.headers.get("X-Keep") is not None
            out, err = server.communicate(timeout=10)
            assert server.returncode == 0, err
            assert "server=dispatch:" in out, out
            assert "ps=dispatch:true:1" in out, out
            assert ":true" in out, out
            assert out.rstrip().endswith("1"), out
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        check(
            "std.http serve_processes require fails fast",
            "import std;\n"
            'let s = std.http.listen("127.0.0.1", 0);\n'
            f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Processes, '
            f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
            f'"entry": {{"script": "{serve_worker_path}", "func": "handle"}}, '
            '"require": ["http2"]});\n'
            "srv.start();\n",
            stderr="missing capabilities: http2",
        )
        check(
            "std.http require raises structured unsupported error",
            "import std;\n"
            'let s = std.http.listen("127.0.0.1", 0);\n'
            f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Processes, '
            f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
            f'"entry": {{"script": "{serve_worker_path}", "func": "handle"}}, '
            '"require": ["http2"]});\n'
            "let n = srv.start() on error(e) {\n"
            '    std.console.write("kind=" + std.error.kind(e));\n'
            "    std.error.recover!(null);\n"
            "};\n",
            stdout="kind=http.unsupported",
        )
        check(
            "std.http ProcessServer shutdown",
            "import std;\n"
            'let s = std.http.listen("127.0.0.1", 0);\n'
            f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Processes, '
            f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
            f'"entry": {{"script": "{serve_worker_path}", "func": "handle"}}, '
            '"limits": {"max_requests": 0}});\n'
            "srv.start();\n"
            'std.console.write(srv.shutdown(2000));\n',
            stdout="0",
        )

        slow_worker_script = os.path.join(
            worker_tmp, "serve_slow_worker.ski")
        with open(slow_worker_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func handle(req) {\n"
                "  std.time.sleep(30000);\n"
                "  return {\"status\": 200, \"body\": \"slow\"};\n"
                "}\n"
            )
        slow_worker_path = slow_worker_script.replace("\\", "\\\\")
        client_result = {}

        def slow_request(port_text):
            try:
                with urllib.request.urlopen(
                        f"http://127.0.0.1:{port_text}/slow",
                        timeout=20) as response:
                    client_result["status"] = response.status
            except Exception as exc:
                client_result["error"] = repr(exc)

        shutdown_script = os.path.join(
            worker_tmp, "serve_processes_shutdown.ski")
        with open(shutdown_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{slow_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 0}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "std.task.wait(std.task.sleep(700));\n"
                "let started = std.time.monotonic_ms();\n"
                "let served = srv.shutdown(100);\n"
                "std.console.write_line(\"shutdown=\" + str(served) + \":\" + "
                "str(std.time.monotonic_ms() - started));\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), shutdown_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_processes shutdown did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            client = threading.Thread(target=slow_request, args=(port_line,))
            client.start()
            out, err = server.communicate(timeout=20)
            assert server.returncode == 0, err
            shutdown_lines = [
                line for line in out.splitlines()
                if line.startswith("shutdown=")
            ]
            assert shutdown_lines, out
            elapsed = int(shutdown_lines[0].rsplit(":", 1)[1])
            assert elapsed < 5000, shutdown_lines[0]
            client.join(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        if reuse_platform:
            workers_reuse_worker = os.path.join(
                worker_tmp, "serve_processes_reuse_worker.ski")
            with open(workers_reuse_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  return {\"status\": 200,\n"
                    "          \"headers\": {\"X-Worker\": "
                    "str(req[\"worker_id\"])},\n"
                    "          \"body\": \"ok\"};\n"
                    "}\n"
                )
            workers_reuse_path = workers_reuse_worker.replace("\\", "\\\\")
            workers_reuse_script = os.path.join(
                worker_tmp, "serve_processes_reuse.ski")
            with open(workers_reuse_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 4, "
                    f"\"entry\": {{\"script\": \"{workers_reuse_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 8, "
                    f"\"max_connections\": 1}}}});\n"
                    "std.console.write_line(srv.listener[\"port\"]);\n"
                    "std.io.flush(std.io.stdout);\n"
                    "srv.start();\n"
                    "std.console.write_line(\"info=\" + std.server.strategy_name(srv.strategy) + \":\" + "
                    "str(srv.capabilities()[\"reuse_port\"]) + \":\" + "
                    "str(srv.stats()[\"workers\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "let served = srv.join(30000);\n"
                    "std.console.write_line(\"served=\" + str(served));\n"
                    "std.console.write_line(\"served_after=\" + str(srv.served));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), workers_reuse_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                port_line = server.stdout.readline().strip()
                assert port_line.isdigit(), (
                    "serve_processes reuse_port did not report a port: "
                    f"{port_line!r} / {server.stderr.read()}"
                )
                reuse_results = []
                reuse_errors = []
                reuse_lock = threading.Lock()

                def workers_reuse_hit(index):
                    last_error = None
                    for _ in range(200):
                        try:
                            request = urllib.request.Request(
                                f"http://127.0.0.1:{port_line}/r{index}")
                            with urllib.request.urlopen(
                                    request, timeout=5) as response:
                                body = response.read()
                                worker = response.headers.get("X-Worker")
                            with reuse_lock:
                                reuse_results.append(
                                    (response.status, body, worker))
                            return
                        except Exception as exc:
                            last_error = exc
                            time.sleep(0.02)
                    with reuse_lock:
                        reuse_errors.append((index, repr(last_error)))

                reuse_threads = [
                    threading.Thread(target=workers_reuse_hit, args=(index,))
                    for index in range(8)
                ]
                for thread in reuse_threads:
                    thread.start()
                for thread in reuse_threads:
                    thread.join()
                assert not reuse_errors, reuse_errors
                assert len(reuse_results) == 8, reuse_results
                assert all(status == 200 and body == b"ok"
                           for status, body, _ in reuse_results), reuse_results
                out, err = server.communicate(timeout=30)
                assert server.returncode == 0, err
                assert "info=reuse_port:true:4" in out, out
                assert "served=8" in out, out
                assert "served_after=8" in out, out
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            workers_shutdown_script = os.path.join(
                worker_tmp, "serve_processes_reuse_shutdown.ski")
            with open(workers_shutdown_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 2, "
                    f"\"entry\": {{\"script\": \"{slow_worker_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 0}}}});\n"
                    "std.console.write_line(srv.listener[\"port\"]);\n"
                    "std.io.flush(std.io.stdout);\n"
                    "srv.start();\n"
                    "std.time.sleep(1500);\n"
                    "let started = std.time.monotonic_ms();\n"
                    "let served = srv.shutdown(100);\n"
                    "std.console.write_line(\"shutdown=\" + str(served) + \":\" + "
                    "str(std.time.monotonic_ms() - started));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), workers_shutdown_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                env=os.environ.copy(),
            )
            try:
                port_line = server.stdout.readline().strip()
                assert port_line.isdigit(), (
                    "serve_processes reuse shutdown did not report a port: "
                    f"{port_line!r} / {server.stderr.read()}"
                )
                client = threading.Thread(target=slow_request,
                                          args=(port_line,))
                client.start()
                out, err = server.communicate(timeout=30)
                assert server.returncode == 0, err
                assert "shutdown=" in out, out
                client.join(timeout=10)
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            check(
                "std.http serve_threads reuse join timeout",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Threads, '
                f'"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{workers_reuse_path}", "func": "handle"}}, '
                '"limits": {"max_requests": 0}});\n'
                "srv.start();\n"
                "srv.join(10);\n",
                stderr="ThreadServer.join timed out",
            )
            check(
                "std.http serve_threads reuse shutdown",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Threads, '
                f'"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{workers_reuse_path}", "func": "handle"}}, '
                '"limits": {"max_requests": 0}});\n'
                "srv.start();\n"
                'std.console.write(srv.shutdown(2000));\n',
                stdout="0",
            )

            workers_stop_script = os.path.join(
                worker_tmp, "serve_processes_stop.ski")
            with open(workers_stop_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 2, "
                    f"\"entry\": {{\"script\": \"{workers_reuse_path}\", "
                    f"\"func\": \"handle\"}}}});\n"
                    "std.console.write_line(srv.listener[\"port\"]);\n"
                    "std.io.flush(std.io.stdout);\n"
                    "srv.start();\n"
                    "std.console.write_line(\"ready\");\n"
                    "std.io.flush(std.io.stdout);\n"
                    "std.time.sleep(1500);\n"
                    "srv.stop();\n"
                    "std.console.write_line(\"stopping=\" + str(srv.stats()[\"stopping\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "std.console.write_line(\"served=\" + str(srv.join()));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), workers_stop_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                port_line = server.stdout.readline().strip()
                assert port_line.isdigit(), (
                    "serve_processes stop did not report a port: "
                    f"{port_line!r} / {server.stderr.read()}"
                )
                ready_line = server.stdout.readline().strip()
                assert ready_line == "ready", (
                    "serve_processes stop did not become ready: "
                    f"{ready_line!r} / {server.stderr.read()}"
                )
                stop_result = None
                for _ in range(100):
                    try:
                        with urllib.request.urlopen(
                                f"http://127.0.0.1:{port_line}/one",
                                timeout=5) as response:
                            stop_result = (response.status, response.read())
                        break
                    except Exception:
                        time.sleep(0.02)
                assert stop_result == (200, b"ok"), stop_result
                out, err = server.communicate(timeout=30)
                assert server.returncode == 0, err
                assert "stopping=true" in out, out
                served_values = [
                    int(line.split("=", 1)[1])
                    for line in out.splitlines()
                    if line.startswith("served=")
                ]
                assert served_values and served_values[-1] >= 1, out
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            workers_stream_worker = os.path.join(
                worker_tmp, "serve_processes_stream_worker.ski")
            with open(workers_stream_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  let out = \"\";\n"
                    "  let chunk = std.http.read_body(req);\n"
                    "  while (chunk != null) {\n"
                    "    out = out + std.bytes.to_string(chunk);\n"
                    "    chunk = std.http.read_body(req);\n"
                    "  }\n"
                    "  return {\"status\": 200, \"body\": \"pull=\" + out};\n"
                    "}\n"
                )
            workers_stream_path = workers_stream_worker.replace("\\", "\\\\")
            workers_stream_script = os.path.join(
                worker_tmp, "serve_processes_stream.ski")
            with open(workers_stream_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 2, "
                    f"\"entry\": {{\"script\": \"{workers_stream_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"stream_request_body\": true, "
                    f"\"limits\": {{\"max_requests\": 1}}}});\n"
                    "srv.start();\n"
                    "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                    "str(srv.capabilities()[\"stream_request_body\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "std.console.write_line(\"served=\" + str(srv.join()));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), workers_stream_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                info_line = server.stdout.readline().strip()
                assert info_line.startswith("info="), (
                    "serve_processes stream body did not report info: "
                    f"{info_line!r} / {server.stderr.read()}"
                )
                port_text, stream_flag = (
                    info_line.split("=", 1)[1].split(":"))
                assert stream_flag == "true", info_line
                client = socket.create_connection(
                    ("127.0.0.1", int(port_text)), timeout=10)
                client.sendall(
                    b"POST /stream HTTP/1.1\r\n"
                    b"Host: 127.0.0.1\r\n"
                    b"Transfer-Encoding: chunked\r\n"
                    b"Connection: close\r\n\r\n"
                    b"6\r\nhello \r\n"
                    b"8\r\nchunked \r\n"
                    b"5\r\nworld\r\n"
                    b"0\r\n\r\n")
                response = b""
                while True:
                    chunk = client.recv(4096)
                    if not chunk:
                        break
                    response += chunk
                client.close()
                assert b"pull=hello chunked world" in response, response
                out, err = server.communicate(timeout=30)
                assert server.returncode == 0, err
                assert "served=1" in out, out
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()
        else:
            check(
                "std.http serve_processes reuse_port unsupported",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Processes, '
                f'"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{serve_worker_path}", "func": "handle"}}}});\n',
                stderr="reuse_port is not supported",
            )

        workers_501_script = os.path.join(
            worker_tmp, "serve_processes_require_501.ski")
        with open(workers_501_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{serve_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"require\": [\"http2\"], \"on_unsupported\": std.server.UnsupportedPolicy.Status501, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "std.console.write_line(srv.join());\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), workers_501_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_processes 501 did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            try:
                urllib.request.urlopen(
                    f"http://127.0.0.1:{port_line}/x", timeout=10)
                raise AssertionError(
                    "expected 501 for missing process capability")
            except urllib.error.HTTPError as exc:
                assert exc.code == 501, (exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        workers_features_script = os.path.join(
            worker_tmp, "serve_processes_features.ski")
        with open(workers_features_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{serve_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 2}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "std.console.write_line(srv.join());\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), workers_features_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_processes features did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            for headers, label in (
                ({"Upgrade": "websocket", "Connection": "Upgrade"},
                 "websocket"),
                ({"Accept": "text/event-stream"}, "sse"),
            ):
                request = urllib.request.Request(
                    f"http://127.0.0.1:{port_line}/feature",
                    headers=headers)
                try:
                    urllib.request.urlopen(request, timeout=10)
                    raise AssertionError(
                        f"expected 501 for process {label}")
                except urllib.error.HTTPError as exc:
                    assert exc.code == 501, (label, exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        slow_script = os.path.join(
            worker_tmp, "slow_hybrid_worker.ski")
        with open(slow_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func handle(req) {\n"
                "  std.time.sleep(1000);\n"
                "  return {\"status\": 200,\n"
                "          \"headers\": {\"Content-Type\": \"text/plain\"},\n"
                "          \"body\": std.bytes.to_string(req[\"body\"])};\n"
                "}\n"
            )
        slow_path = slow_script.replace("\\", "\\\\")
        concurrent_script = os.path.join(
            worker_tmp, "serve_processes_concurrent.ski")
        with open(concurrent_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                "std.io.flush(std.io.stdout);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 2, "
                f"\"entry\": {{\"script\": \"{slow_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 2, "
                f"\"worker_timeout_ms\": 10000}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "std.console.write_line(srv.join());\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), concurrent_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_processes did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            concurrent_results = []

            def concurrent_hit(index):
                request = urllib.request.Request(
                    f"http://127.0.0.1:{port_line}/r{index}",
                    data=b"payload",
                    method="POST",
                )
                with urllib.request.urlopen(
                        request, timeout=10) as response:
                    concurrent_results.append(
                        (response.status, response.read()))

            threads = [
                threading.Thread(target=concurrent_hit, args=(index,))
                for index in range(2)
            ]
            started = time.monotonic()
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join()
            elapsed = time.monotonic() - started
            assert len(concurrent_results) == 2
            assert all(status == 200 and body == b"payload"
                       for status, body in concurrent_results)
            sanitized = bool(
                os.environ.get("ASAN_OPTIONS")
                or os.environ.get("TSAN_OPTIONS"))
            limit = 2.5 if sanitized else 1.6
            assert elapsed < limit, (
                "serve_processes handled requests sequentially: "
                f"{elapsed:.3f}s"
            )
            out, err = server.communicate(timeout=10)
            assert server.returncode == 0, err
            assert "2" in out
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        threads_worker = os.path.join(
            worker_tmp, "serve_threads_worker.ski")
        with open(threads_worker, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func handle(req) {\n"
                "  let body = std.bytes.to_string(req[\"body\"]);\n"
                "  return {\"status\": 200,\n"
                "          \"headers\": {\n"
                "            \"X-Has-Socket\": "
                "str(std.dict.has(req, \"socket\") != 0),\n"
                "            \"X-Remote\": str(req[\"remote_addr\"]),\n"
                "            \"X-Method\": req[\"method\"]},\n"
                "          \"body\": req[\"path\"] + \":\" + body};\n"
                "}\n"
            )
        threads_worker_path = threads_worker.replace("\\", "\\\\")
        threads_script = os.path.join(worker_tmp, "serve_threads.ski")
        with open(threads_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 2, "
                f"\"entry\": {{\"script\": \"{threads_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "srv.start();\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.console.write_line(\"server=\" + std.server.strategy_name(srv.strategy) + \":\" + "
                "srv.capabilities()[\"platform\"] + \":\" + "
                "str(srv.capabilities()[\"http1\"]));\n"
                "std.console.write_line(\"caps=\" + str(srv.capabilities()[\"http1\"]) + "
                "\":\" + str(srv.capabilities()[\"http2\"]));\n"
                "std.console.write_line(\"strategy=\" + std.server.strategy_name(srv.strategy));\n"
                "std.io.flush(std.io.stdout);\n"
                "std.console.write_line(\"served=\" + str(srv.join(5000)));\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), threads_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_threads did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            server_line = server.stdout.readline().strip()
            caps_line = server.stdout.readline().strip()
            strategy_line = server.stdout.readline().strip()
            assert server_line.startswith("server=dispatch:"), server_line
            assert server_line.endswith(":true"), server_line
            assert caps_line == "caps=true:false", caps_line
            assert strategy_line == "strategy=dispatch", strategy_line
            request = urllib.request.Request(
                f"http://127.0.0.1:{port_line}/echo",
                data=b"hello-threads",
                method="POST",
            )
            with urllib.request.urlopen(request, timeout=10) as response:
                assert response.status == 200
                assert response.read() == b"/echo:hello-threads"
                assert response.headers.get("X-Has-Socket") == "false"
                assert response.headers.get("X-Remote") == "127.0.0.1"
                assert response.headers.get("X-Method") == "POST"
            out, err = server.communicate(timeout=10)
            assert server.returncode == 0, err
            assert "served=1" in out, out
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        slow_threads_worker = os.path.join(
            worker_tmp, "serve_threads_slow.ski")
        with open(slow_threads_worker, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func handle(req) {\n"
                "  std.time.sleep(1000);\n"
                "  return {\"status\": 200, \"body\": req[\"path\"]};\n"
                "}\n"
            )
        slow_threads_path = slow_threads_worker.replace("\\", "\\\\")
        concurrent_threads_script = os.path.join(
            worker_tmp, "serve_threads_concurrent.ski")
        with open(concurrent_threads_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 2, "
                f"\"entry\": {{\"script\": \"{slow_threads_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 2}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), concurrent_threads_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_threads concurrent did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            results = []

            def threads_hit(index):
                request = urllib.request.Request(
                    f"http://127.0.0.1:{port_line}/r{index}"
                )
                with urllib.request.urlopen(
                        request, timeout=10) as response:
                    results.append((response.status, response.read()))

            threads = [
                threading.Thread(target=threads_hit, args=(index,))
                for index in range(2)
            ]
            started = time.monotonic()
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join()
            elapsed = time.monotonic() - started
            assert len(results) == 2
            assert all(status == 200 for status, _ in results)
            sanitized = bool(
                os.environ.get("ASAN_OPTIONS")
                or os.environ.get("TSAN_OPTIONS"))
            limit = 2.5 if sanitized else 1.6
            assert elapsed < limit, (
                "serve_threads handled requests sequentially: "
                f"{elapsed:.3f}s"
            )
            out, err = server.communicate(timeout=10)
            assert server.returncode == 0, err
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        timeout_threads_script = os.path.join(
            worker_tmp, "serve_threads_timeout.ski")
        with open(timeout_threads_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{slow_threads_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1, "
                f"\"worker_timeout_ms\": 50}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), timeout_threads_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "serve_threads timeout did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            try:
                urllib.request.urlopen(
                    f"http://127.0.0.1:{port_line}/slow", timeout=10)
                raise AssertionError("expected 504 for worker timeout")
            except urllib.error.HTTPError as exc:
                assert exc.code == 504, (exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        check(
            "std.http serve_threads stream body rejected",
            "import std;\n"
            'let s = std.http.listen("127.0.0.1", 0);\n'
            'let srv = std.http.server({"socket": s, "model": std.server.Model.Threads, '
            '"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
            '"entry": {"script": "missing.ski", "func": "handle"}, '
            '"stream_request_body": true});\n'
            'srv.start();\n',
            stderr="stream_request_body requires reuse_port",
        )

        check(
            "std.sys capabilities",
            "import std;\n"
            'let c = std.sys.capabilities();\n'
            'std.console.write("schema="); std.console.write(c["schema"]);\n'
            'std.console.write("platform="); std.console.write(c["platform"]);\n'
            'std.console.write("http1="); std.console.write(c["http1"]);\n'
            'std.console.write("websocket="); std.console.write(c["websocket"]);\n'
            'std.console.write("strategies="); std.console.write((c["strategies"]).length());\n',
            stdout_all=["schema=1", "platform=", "http1=true",
                        "websocket=false", "strategies="],
        )
        check(
            "std.http server capabilities dispatch",
            "import std;\n"
            'let srv = std.http.server({"model": std.server.Model.Threads, '
            '"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, '
            '"listen": {"host": "127.0.0.1", "port": 0}, '
            '"entry": {"script": "missing.ski", "func": "handle"}, '
            '"workers": 1});\n'
            'let c = srv.capabilities();\n'
            'std.console.write(std.server.strategy_name(c["strategy"]) + ":" + str(c["http2"]) + ":" + '
            'str(c["stream_request_body"]));\n',
            stdout="dispatch:false:false",
        )
        if reuse_platform:
            check(
                "std.http server capabilities reuse_port",
                "import std;\n"
                'let srv = std.http.server({"model": std.server.Model.Threads, '
                '"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, '
                '"listen": {"host": "127.0.0.1", "port": 0}, '
                '"entry": {"script": "missing.ski", "func": "handle"}, '
                '"workers": 1, "stream_request_body": true});\n'
                'let c = srv.capabilities();\n'
                'std.console.write(std.server.strategy_name(c["strategy"]) + ":" + str(c["http2"]) + ":" + '
                'str(c["stream_request_body"]));\n',
                stdout="reuse_port:true:true",
            )
        else:
            check(
                "std.http server capabilities reuse_port unsupported",
                "import std;\n"
                'let srv = std.http.server({"model": std.server.Model.Threads, '
                '"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, '
                '"listen": {"host": "127.0.0.1", "port": 0}, '
                '"entry": {"script": "missing.ski", "func": "handle"}, '
                '"workers": 1});\n',
                stderr="reuse_port is not supported",
            )
        check(
            "std.http server require fails fast",
            "import std;\n"
            'let s = std.http.listen("127.0.0.1", 0);\n'
            'let srv = std.http.server({"socket": s, "model": std.server.Model.Threads, '
            '"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
            '"entry": {"script": "missing.ski", "func": "handle"}, '
            '"require": ["http2"]});\n'
            'srv.start();\n',
            stderr="missing capabilities: http2",
        )

        require_501_script = os.path.join(
            worker_tmp, "serve_threads_require_501.ski")
        with open(require_501_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{threads_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"require\": [\"http2\"], \"on_unsupported\": std.server.UnsupportedPolicy.Status501, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), require_501_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "require 501 server did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            try:
                urllib.request.urlopen(
                    f"http://127.0.0.1:{port_line}/x", timeout=10)
                raise AssertionError("expected 501 for missing capability")
            except urllib.error.HTTPError as exc:
                assert exc.code == 501, (exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        require_warn_script = os.path.join(
            worker_tmp, "serve_threads_require_warn.ski")
        with open(require_warn_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{threads_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"require\": [\"http2\"], \"on_unsupported\": std.server.UnsupportedPolicy.Warn, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), require_warn_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "require warn server did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            request = urllib.request.Request(
                f"http://127.0.0.1:{port_line}/x")
            with urllib.request.urlopen(request, timeout=10) as response:
                assert response.status == 200
            out, err = server.communicate(timeout=10)
            assert "missing capabilities: http2" in err, err
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        feature_script = os.path.join(
            worker_tmp, "serve_threads_unsupported_features.ski")
        with open(feature_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{threads_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 2}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), feature_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "feature 501 server did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            for headers, label in (
                ({"Upgrade": "websocket", "Connection": "Upgrade"},
                 "websocket"),
                ({"Accept": "text/event-stream"}, "sse"),
            ):
                request = urllib.request.Request(
                    f"http://127.0.0.1:{port_line}/feature",
                    headers=headers)
                try:
                    urllib.request.urlopen(request, timeout=10)
                    raise AssertionError(
                        f"expected 501 for {label}")
                except urllib.error.HTTPError as exc:
                    assert exc.code == 501, (label, exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        stream_response_worker = os.path.join(
            worker_tmp, "serve_threads_stream_response_worker.ski")
        with open(stream_response_worker, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "func parts() { yield \"a\"; yield \"b\"; }\n"
                "func handle(req) {\n"
                "  return {\"status\": 200, \"body_stream\": parts()};\n"
                "}\n"
            )
        stream_response_worker_path = stream_response_worker.replace(
            "\\", "\\\\")
        stream_response_script = os.path.join(
            worker_tmp, "serve_threads_stream_response.ski")
        with open(stream_response_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import std;\n"
                "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 1, "
                f"\"entry\": {{\"script\": \"{stream_response_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                "srv.join();\n"
            )
        server = subprocess.Popen(
            [os.path.abspath(BIN), stream_response_script],
            cwd=worker_tmp,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=os.environ.copy(),
        )
        try:
            port_line = server.stdout.readline().strip()
            assert port_line.isdigit(), (
                "stream_response server did not report a port: "
                f"{port_line!r} / {server.stderr.read()}"
            )
            try:
                urllib.request.urlopen(
                    f"http://127.0.0.1:{port_line}/stream", timeout=10)
                raise AssertionError("expected 501 for dispatch stream_response")
            except urllib.error.HTTPError as exc:
                assert exc.code == 501, (exc.code, exc.read())
            server.communicate(timeout=10)
        finally:
            if server.poll() is None:
                server.kill()
                server.wait()

        if FFI_SHIM:
            crash_manifest = os.path.join(
                worker_tmp, "serve_threads_crash.ffi.json")
            with open(crash_manifest, "w", encoding="utf-8") as handle:
                handle.write(
                    '{"ffi": 1, "types": {}, "functions": '
                    '{"shim_throw": {"result": "void", "args": []}}}\n'
                )
            crash_threads_worker = os.path.join(
                worker_tmp, "serve_threads_crash_worker.ski")
            with open(crash_threads_worker, "w",
                      encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    f"let lib = std.ffi.open("
                    f"{ski_string(os.path.abspath(FFI_SHIM))}, "
                    f"{ski_string(crash_manifest)});\n"
                    "func handle(req) {\n"
                    "  if (req[\"path\"] == \"/crash\") {\n"
                    "    std.ffi.call(lib, \"shim_throw\", []);\n"
                    "  }\n"
                    "  return {\"status\": 200, \"body\": \"ok\"};\n"
                    "}\n"
                )
            crash_threads_path = crash_threads_worker.replace("\\", "\\\\")
            crash_threads_script = os.path.join(
                worker_tmp, "serve_threads_crash.ski")
            with open(crash_threads_script, "w",
                      encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                    f"\"strategy\": std.server.Strategy.Dispatch, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 1, "
                    f"\"entry\": {{\"script\": \"{crash_threads_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 2}}, "
                    f"\"options\": {{\"restart_limit\": 1}}}});\n"
                    "std.console.write_line(srv.listener[\"port\"]);\n"
                    "std.io.flush(std.io.stdout);\n"
                    "srv.start();\n"
                    "srv.join();\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), crash_threads_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                port_line = server.stdout.readline().strip()
                assert port_line.isdigit(), (
                    "serve_threads crash did not report a port: "
                    f"{port_line!r} / {server.stderr.read()}"
                )
                try:
                    urllib.request.urlopen(
                        f"http://127.0.0.1:{port_line}/crash", timeout=10)
                    raise AssertionError("expected 502 for worker crash")
                except urllib.error.HTTPError as exc:
                    assert exc.code == 502, (exc.code, exc.read())
                with urllib.request.urlopen(
                        f"http://127.0.0.1:{port_line}/ok",
                        timeout=10) as response:
                    assert response.status == 200
                    assert response.read() == b"ok"
                out, err = server.communicate(timeout=10)
                assert server.returncode == 0, err
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

        reuse_supported = reuse_platform
        if reuse_supported:
            reuse_worker = os.path.join(
                worker_tmp, "serve_threads_reuse_worker.ski")
            with open(reuse_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  return {\"status\": 200,\n"
                    "          \"headers\": {\"X-Worker\": "
                    "str(req[\"worker_id\"])},\n"
                    "          \"body\": \"ok\"};\n"
                    "}\n"
                )
            reuse_worker_path = reuse_worker.replace("\\", "\\\\")
            reuse_script = os.path.join(
                worker_tmp, "serve_threads_reuse.ski")
            with open(reuse_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 4, "
                    f"\"entry\": {{\"script\": \"{reuse_worker_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 8}}}});\n"
                    "srv.start();\n"
                    "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                    "std.server.strategy_name(srv.strategy) + \":\" + "
                    "str(srv.capabilities()[\"reuse_port\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "std.console.write_line(\"served=\" + str(srv.join(30000)));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), reuse_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                info_line = server.stdout.readline().strip()
                assert info_line.startswith("info="), (
                    "serve_threads reuse_port did not report info: "
                    f"{info_line!r} / {server.stderr.read()}"
                )
                port_text, strategy, reuse_flag = (
                    info_line.split("=", 1)[1].split(":"))
                assert strategy == "reuse_port", info_line
                assert reuse_flag == "true", info_line
                reuse_results = []

                def reuse_hit(index):
                    request = urllib.request.Request(
                        f"http://127.0.0.1:{port_text}/r{index}")
                    with urllib.request.urlopen(
                            request, timeout=10) as response:
                        reuse_results.append(
                            (response.status, response.read(),
                             response.headers.get("X-Worker")))

                reuse_threads = [
                    threading.Thread(target=reuse_hit, args=(index,))
                    for index in range(8)
                ]
                for thread in reuse_threads:
                    thread.start()
                for thread in reuse_threads:
                    thread.join()
                assert len(reuse_results) == 8, reuse_results
                assert all(status == 200 and body == b"ok"
                           for status, body, _ in reuse_results), reuse_results
                workers_seen = {item[2] for item in reuse_results}
                assert len(workers_seen) >= 2, reuse_results
                out, err = server.communicate(timeout=10)
                assert server.returncode == 0, err
                assert "served=8" in out, out
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            sse_worker = os.path.join(
                worker_tmp, "serve_threads_reuse_sse_worker.ski")
            with open(sse_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func events() {\n"
                    "  yield \"data: one\\n\\n\";\n"
                    "  yield \"data: two\\n\\n\";\n"
                    "}\n"
                    "func handle(req) {\n"
                    "  return {\"status\": 200,\n"
                    "          \"headers\": {\"Content-Type\": "
                    "\"text/event-stream\"},\n"
                    "          \"body_stream\": events()};\n"
                    "}\n"
                )
            sse_worker_path = sse_worker.replace("\\", "\\\\")
            sse_script = os.path.join(
                worker_tmp, "serve_threads_reuse_sse.ski")
            with open(sse_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 1, "
                    f"\"entry\": {{\"script\": \"{sse_worker_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 1}}}});\n"
                    "srv.start();\n"
                    "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                    "str(srv.capabilities()[\"stream_response\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "srv.join();\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), sse_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                info_line = server.stdout.readline().strip()
                assert info_line.startswith("info="), (
                    "reuse_port sse did not report info: "
                    f"{info_line!r} / {server.stderr.read()}"
                )
                assert info_line.endswith(":true"), info_line
                port_text = info_line.split("=", 1)[1].split(":")[0]
                request = urllib.request.Request(
                    f"http://127.0.0.1:{port_text}/events",
                    headers={"Accept": "text/event-stream"})
                with urllib.request.urlopen(request, timeout=10) as response:
                    assert response.status == 200
                    body = response.read()
                    assert b"data: one" in body, body
                    assert b"data: two" in body, body
                out, err = server.communicate(timeout=10)
                assert server.returncode == 0, err
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            stream_worker = os.path.join(
                worker_tmp, "serve_threads_stream_worker.ski")
            with open(stream_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  let out = \"\";\n"
                    "  let chunk = std.http.read_body(req);\n"
                    "  while (chunk != null) {\n"
                    "    out = out + std.bytes.to_string(chunk);\n"
                    "    chunk = std.http.read_body(req);\n"
                    "  }\n"
                    "  return {\"status\": 200, \"body\": \"pull=\" + out};\n"
                    "}\n"
                )
            stream_worker_path = stream_worker.replace("\\", "\\\\")
            stream_script = os.path.join(
                worker_tmp, "serve_threads_stream.ski")
            with open(stream_script, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let s = std.http.listen(\"127.0.0.1\", 0);\n"
                    f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                    f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                    f"\"workers\": 2, "
                    f"\"entry\": {{\"script\": \"{stream_worker_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"stream_request_body\": true, "
                    f"\"limits\": {{\"max_requests\": 1}}}});\n"
                    "srv.start();\n"
                    "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                    "str(srv.capabilities()[\"stream_request_body\"]));\n"
                    "std.io.flush(std.io.stdout);\n"
                    "std.console.write_line(\"served=\" + str(srv.join()));\n"
                )
            server = subprocess.Popen(
                [os.path.abspath(BIN), stream_script],
                cwd=worker_tmp,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=os.environ.copy(),
            )
            try:
                info_line = server.stdout.readline().strip()
                assert info_line.startswith("info="), (
                    "serve_threads stream body did not report info: "
                    f"{info_line!r} / {server.stderr.read()}"
                )
                port_text = info_line.split("=", 1)[1].split(":")[0]
                assert info_line.endswith(":true"), info_line
                client = socket.create_connection(
                    ("127.0.0.1", int(port_text)), timeout=10)
                client.sendall(
                    b"POST /stream HTTP/1.1\r\n"
                    b"Host: 127.0.0.1\r\n"
                    b"Transfer-Encoding: chunked\r\n"
                    b"Connection: close\r\n\r\n"
                    b"6\r\nhello \r\n"
                    b"8\r\nchunked \r\n"
                    b"5\r\nworld\r\n"
                    b"0\r\n\r\n")
                response = b""
                while True:
                    chunk = client.recv(4096)
                    if not chunk:
                        break
                    response += chunk
                client.close()
                assert b"pull=hello chunked world" in response, response
                out, err = server.communicate(timeout=10)
                assert server.returncode == 0, err
                assert "served=1" in out, out
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()

            maxconn_threads_worker = os.path.join(
                worker_tmp, "maxconn_threads_worker.ski")
            with open(maxconn_threads_worker, "w",
                      encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  std.time.sleep(300);\n"
                    '  return {"status": 200, "body": "ok"};\n'
                    "}\n"
                )
            maxconn_threads_path = maxconn_threads_worker.replace(
                "\\", "\\\\")
            maxconn_process_worker = os.path.join(
                worker_tmp, "maxconn_process_worker.ski")
            with open(maxconn_process_worker, "w",
                      encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  std.time.sleep(300);\n"
                    '  return {"status": 200, "body": "ok"};\n'
                    "}\n"
                )
            maxconn_process_path = maxconn_process_worker.replace(
                "\\", "\\\\")

            def run_connection_limit(label, mode, worker_path):
                script = os.path.join(
                    worker_tmp, f"maxconn_{mode}.ski")
                model = ("threads" if mode == "threads"
                         else "processes")
                model_literal = {
                    "threads": "std.server.Model.Threads",
                    "processes": "std.server.Model.Processes",
                }[model]
                with open(script, "w", encoding="utf-8") as handle:
                    handle.write(
                        "import std;\n"
                        'let s = std.http.listen("127.0.0.1", 0);\n'
                        "std.io.flush(std.io.stdout);\n"
                        f"let srv = std.http.server({{\"socket\": s, \"model\": {model_literal}, "
                        f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                        f"\"workers\": 2, "
                        f"\"entry\": {{\"script\": \"{worker_path}\", "
                        f"\"func\": \"handle\"}}, "
                        f"\"limits\": {{\"max_connections\": 1, "
                        f"\"max_requests\": 2}}}});\n"
                        "std.console.write_line(srv.listener[\"port\"]);\n"
                        "std.io.flush(std.io.stdout);\n"
                        "srv.start();\n"
                        'std.console.write_line("ready");\n'
                        "std.io.flush(std.io.stdout);\n"
                        'std.console.write_line("served=" + str(srv.join()));\n'
                    )
                server = subprocess.Popen(
                    [os.path.abspath(BIN), script],
                    cwd=worker_tmp,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    env=os.environ.copy(),
                )
                try:
                    port_line = server.stdout.readline().strip()
                    assert port_line.isdigit(), (
                        f"{label} did not report a port: "
                        f"{port_line!r} / {server.stderr.read()}"
                    )
                    ready_line = server.stdout.readline().strip()
                    assert ready_line == "ready", (
                        f"{label} did not become ready: "
                        f"{ready_line!r} / {server.stderr.read()}"
                    )
                    port = int(port_line)
                    results = []
                    results_lock = threading.Lock()

                    def hit(index):
                        last_error = None
                        for _ in range(200):
                            try:
                                with urllib.request.urlopen(
                                        f"http://127.0.0.1:{port}/r{index}",
                                        timeout=10) as response:
                                    status = response.status
                                    body = response.read()
                                with results_lock:
                                    results.append((status, body))
                                return
                            except Exception as exc:
                                last_error = exc
                                time.sleep(0.02)
                        with results_lock:
                            results.append((None, repr(last_error)))

                    started = time.monotonic()
                    hits = [
                        threading.Thread(target=hit, args=(index,))
                        for index in range(2)
                    ]
                    for thread in hits:
                        thread.start()
                    for thread in hits:
                        thread.join()
                    elapsed = time.monotonic() - started
                    assert len(results) == 2, results
                    assert all(status == 200 and body == b"ok"
                               for status, body in results), results
                    assert elapsed >= 0.5, (
                        f"{label} allowed concurrent connections: "
                        f"{elapsed:.3f}s"
                    )
                    out, err = server.communicate(timeout=20)
                    assert server.returncode == 0, (label, err)
                    assert "served=2" in out, (label, out)
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait()

            run_connection_limit(
                "serve_threads max_connections", "threads",
                maxconn_threads_path)
            run_connection_limit(
                "serve_processes max_connections", "workers",
                maxconn_process_path)

            ws_worker = os.path.join(
                worker_tmp, "serve_ws_worker.ski")
            with open(ws_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    "  let ws = std.websocket.accept(req);\n"
                    "  let m = std.websocket.receive(ws);\n"
                    '  std.websocket.send(ws, "echo:" + m["data"]);\n'
                    "  std.websocket.close(ws);\n"
                    '  return {"status": 101};\n'
                    "}\n"
                )
            ws_worker_path = ws_worker.replace("\\", "\\\\")

            def run_ws_case(label, source, wait_ready):
                script = os.path.join(
                    worker_tmp, "ws_" + label + ".ski")
                with open(script, "w", encoding="utf-8") as handle:
                    handle.write(source)
                server = subprocess.Popen(
                    [os.path.abspath(BIN), script],
                    cwd=worker_tmp,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    env=os.environ.copy(),
                )
                try:
                    port_line = server.stdout.readline().strip()
                    assert port_line.isdigit(), (
                        f"{label} did not report a port: "
                        f"{port_line!r} / {server.stderr.read()}"
                    )
                    if wait_ready:
                        ready_line = server.stdout.readline().strip()
                        assert ready_line == "ready", (
                            f"{label} did not become ready: "
                            f"{ready_line!r} / {server.stderr.read()}"
                        )
                    port = int(port_line)
                    client = None
                    last_error = None
                    for _ in range(200):
                        try:
                            client = socket.create_connection(
                                ("127.0.0.1", port), timeout=5)
                            break
                        except OSError as exc:
                            last_error = exc
                            time.sleep(0.02)
                    assert client is not None, (label, last_error)
                    key = base64.b64encode(b"0123456789abcdef").decode()
                    client.sendall(
                        b"GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                        b"Connection: Upgrade\r\nUpgrade: websocket\r\n"
                        b"Sec-WebSocket-Version: 13\r\n"
                        b"Sec-WebSocket-Key: " + key.encode() +
                        b"\r\n\r\n")
                    response = b""
                    while b"\r\n\r\n" not in response:
                        chunk = client.recv(4096)
                        if not chunk:
                            break
                        response += chunk
                    assert b"101 Switching Protocols" in response, response
                    assert ("Sec-WebSocket-Accept: " +
                            ws_accept_key(key)).encode() in response
                    ws_write_frame(client, 1, b"hello", True)
                    opcode, payload = ws_read_frame(client)
                    assert opcode == 1 and payload == b"echo:hello", (
                        label, opcode, payload)
                    opcode, _ = ws_read_frame(client)
                    assert opcode == 8, (label, opcode)
                    client.close()
                    out, err = server.communicate(timeout=20)
                    assert server.returncode == 0, (label, err)
                    assert "served=1" in out, (label, out)
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait()

            run_ws_case(
                "serve",
                "import std;\n"
                "func handler(req) {\n"
                "  let ws = std.websocket.accept(req);\n"
                "  let m = std.websocket.receive(ws);\n"
                '  std.websocket.send(ws, "echo:" + m["data"]);\n'
                "  std.websocket.close(ws);\n"
                '  return {"status": 101};\n'
                "}\n"
                'let srv = std.http.server({"model": std.server.Model.Fiber, '
                '"strategy": std.server.Strategy.Auto, "protocol": std.http.Protocol.Auto, '
                '"listen": {"host": "127.0.0.1", "port": 0}, '
                '"handler": handler, "limits": {"max_requests": 1}});\n'
                'std.console.write_line(srv.listener["port"]);\n'
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                'std.console.write_line("served=" + str(srv.serve()));\n',
                False)
            run_ws_case(
                "threads",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 2, "
                f"\"entry\": {{\"script\": \"{ws_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                'std.console.write_line("ready");\n'
                "std.io.flush(std.io.stdout);\n"
                'std.console.write_line("served=" + str(srv.join()));\n',
                True)
            run_ws_case(
                "workers",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                f"\"workers\": 2, "
                f"\"entry\": {{\"script\": \"{ws_worker_path}\", "
                f"\"func\": \"handle\"}}, "
                f"\"limits\": {{\"max_requests\": 1}}}});\n"
                "std.console.write_line(srv.listener[\"port\"]);\n"
                "std.io.flush(std.io.stdout);\n"
                "srv.start();\n"
                'std.console.write_line("ready");\n'
                "std.io.flush(std.io.stdout);\n"
                'std.console.write_line("served=" + str(srv.join()));\n',
                True)

            h2c_worker = os.path.join(
                worker_tmp, "serve_h2c_worker.ski")
            with open(h2c_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    '  return {"status": 200, "body": "ok:" + '
                    'req["path"]};\n'
                    "}\n"
                )
            h2c_worker_path = h2c_worker.replace("\\", "\\\\")

            def run_h2c_case(label, model):
                script = os.path.join(
                    worker_tmp, "h2c_" + label + ".ski")
                model_literal = {
                    "threads": "std.server.Model.Threads",
                    "processes": "std.server.Model.Processes",
                }[model]
                with open(script, "w", encoding="utf-8") as handle:
                    handle.write(
                        "import std;\n"
                        'let s = std.http.listen("127.0.0.1", 0);\n'
                        "std.io.flush(std.io.stdout);\n"
                        f"let srv = std.http.server({{\"socket\": s, \"model\": {model_literal}, "
                        f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                        f"\"workers\": 2, "
                        f"\"entry\": {{\"script\": \"{h2c_worker_path}\", "
                        f"\"func\": \"handle\"}}, "
                        f"\"limits\": {{\"max_requests\": 2}}}});\n"
                        "srv.start();\n"
                        "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                        "str(srv.capabilities()[\"http2\"]));\n"
                        "std.io.flush(std.io.stdout);\n"
                        "std.console.write_line(\"served=\" + str(srv.join()));\n"
                    )
                server = subprocess.Popen(
                    [os.path.abspath(BIN), script],
                    cwd=worker_tmp,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    env=os.environ.copy(),
                )
                try:
                    info_line = server.stdout.readline().strip()
                    assert info_line.startswith("info="), (
                        f"{label} did not report info: "
                        f"{info_line!r} / {server.stderr.read()}"
                    )
                    port_text, http2_flag = (
                        info_line.split("=", 1)[1].split(":"))
                    assert http2_flag == "true", info_line
                    client = run(
                        "import std;\n"
                        f'let a = std.http.get('
                        f'"http://127.0.0.1:{port_text}/h2", '
                        '{"protocol": std.http.Protocol.Http2});\n'
                        'std.console.write_line(str(a["status"]) + " " + '
                        'a["protocol"]);\n'
                        'std.console.write_line(std.bytes.to_string(a["body"]));\n'
                        f'let b = std.http.get('
                        f'"http://127.0.0.1:{port_text}/h1", '
                        '{"protocol": std.http.Protocol.Http1});\n'
                        'std.console.write_line(str(b["status"]));\n'
                        'std.console.write_line(std.bytes.to_string(b["body"]));\n',
                        timeout=20,
                    )
                    assert client.returncode == 0, client.stderr
                    assert "200 h2" in client.stdout, client.stdout
                    assert "ok:/h2" in client.stdout, client.stdout
                    assert "ok:/h1" in client.stdout, client.stdout
                    out, err = server.communicate(timeout=20)
                    assert server.returncode == 0, (label, err)
                    assert "served=2" in out, (label, out)
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait()

            run_h2c_case("threads", "threads")
            run_h2c_case("workers", "processes")

            tls_probe = run(
                'import std;\nstd.dict.has(std, "tls")\n')
            tls_enabled = "= true" in tls_probe.stdout
            if tls_enabled and shutil.which("openssl"):
                tls_cert = os.path.join(worker_tmp, "h2_cert.pem")
                tls_key = os.path.join(worker_tmp, "h2_key.pem")
                cert_proc = subprocess.run(
                    ["openssl", "req", "-x509", "-newkey", "rsa:2048",
                     "-nodes", "-keyout", tls_key, "-out", tls_cert,
                     "-days", "1", "-subj", "/CN=localhost",
                     "-addext", "subjectAltName=DNS:localhost"],
                    capture_output=True, text=True)
                assert cert_proc.returncode == 0, cert_proc.stderr
                h2_script = os.path.join(
                    worker_tmp, "serve_threads_h2_tls.ski")
                with open(h2_script, "w", encoding="utf-8") as handle:
                    handle.write(
                        "import std;\n"
                        f"let s = std.http.listen_tls(\"127.0.0.1\", 0, "
                        f"\"{tls_cert.replace(chr(92), chr(92) * 2)}\", "
                        f"\"{tls_key.replace(chr(92), chr(92) * 2)}\");\n"
                        f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Threads, "
                        f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                        f"\"workers\": 2, "
                        f"\"entry\": {{\"script\": \"{threads_worker_path}\", "
                        f"\"func\": \"handle\"}}, "
                        f"\"limits\": {{\"max_requests\": 2}}}});\n"
                        "srv.start();\n"
                        "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                        "str(srv.capabilities()[\"http2\"]));\n"
                        "std.io.flush(std.io.stdout);\n"
                        "std.console.write_line(\"served=\" + str(srv.join()));\n"
                    )
                server = subprocess.Popen(
                    [os.path.abspath(BIN), h2_script],
                    cwd=worker_tmp,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    env=os.environ.copy(),
                )
                try:
                    info_line = server.stdout.readline().strip()
                    assert info_line.startswith("info="), (
                        "serve_threads h2 did not report info: "
                        f"{info_line!r} / {server.stderr.read()}"
                    )
                    port_text = info_line.split("=", 1)[1].split(":")[0]
                    assert info_line.endswith(":true"), info_line
                    client = run(
                        "import std;\n"
                        f'let a = std.http.get('
                        f'"https://127.0.0.1:{port_text}/h2", '
                        '{"protocol": std.http.Protocol.Http2, "tls": {"verify": false}});\n'
                        'std.console.write_line(str(a["status"]) + " " + '
                        'a["protocol"]);\n'
                        'std.console.write_line(std.bytes.to_string(a["body"]));\n'
                        f'let b = std.http.get('
                        f'"https://127.0.0.1:{port_text}/h1", '
                        '{"protocol": std.http.Protocol.Http1, "tls": {"verify": false}});\n'
                        'std.console.write_line(str(b["status"]));\n'
                        'std.console.write_line(std.bytes.to_string(b["body"]));\n',
                        timeout=20,
                    )
                    assert client.returncode == 0, client.stderr
                    assert "200 h2" in client.stdout, client.stdout
                    assert "ok:/h2" in client.stdout, client.stdout
                    assert "ok:/h1" in client.stdout, client.stdout
                    out, err = server.communicate(timeout=10)
                    assert server.returncode == 0, err
                    assert "served=2" in out, out
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait()

                process_h2_script = os.path.join(
                    worker_tmp, "serve_processes_h2_tls.ski")
                with open(process_h2_script, "w",
                          encoding="utf-8") as handle:
                    handle.write(
                        "import std;\n"
                        f"let s = std.http.listen_tls(\"127.0.0.1\", 0, "
                        f"\"{tls_cert.replace(chr(92), chr(92) * 2)}\", "
                        f"\"{tls_key.replace(chr(92), chr(92) * 2)}\");\n"
                        f"let srv = std.http.server({{\"socket\": s, \"model\": std.server.Model.Processes, "
                        f"\"strategy\": std.server.Strategy.ReusePort, \"protocol\": std.http.Protocol.Auto, "
                        f"\"workers\": 2, "
                        f"\"entry\": {{\"script\": \"{workers_reuse_path}\", "
                        f"\"func\": \"handle\"}}, "
                        f"\"limits\": {{\"max_requests\": 2}}}});\n"
                        "srv.start();\n"
                        "std.console.write_line(\"info=\" + str(srv.listener[\"port\"]) + \":\" + "
                        "str(srv.capabilities()[\"http2\"]));\n"
                        "std.io.flush(std.io.stdout);\n"
                        "std.console.write_line(\"served=\" + str(srv.join()));\n"
                    )
                server = subprocess.Popen(
                    [os.path.abspath(BIN), process_h2_script],
                    cwd=worker_tmp,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    env=os.environ.copy(),
                )
                try:
                    info_line = server.stdout.readline().strip()
                    assert info_line.startswith("info="), (
                        "serve_processes h2 did not report info: "
                        f"{info_line!r} / {server.stderr.read()}"
                    )
                    port_text = info_line.split("=", 1)[1].split(":")[0]
                    assert info_line.endswith(":true"), info_line
                    client = run(
                        "import std;\n"
                        f'let a = std.http.get('
                        f'"https://127.0.0.1:{port_text}/h2", '
                        '{"protocol": std.http.Protocol.Http2, "tls": {"verify": false}});\n'
                        'std.console.write_line(str(a["status"]) + " " + '
                        'a["protocol"]);\n'
                        'std.console.write_line(std.bytes.to_string(a["body"]));\n'
                        f'let b = std.http.get('
                        f'"https://127.0.0.1:{port_text}/h1", '
                        '{"protocol": std.http.Protocol.Http1, "tls": {"verify": false}});\n'
                        'std.console.write_line(str(b["status"]));\n'
                        'std.console.write_line(std.bytes.to_string(b["body"]));\n',
                        timeout=30,
                    )
                    assert client.returncode == 0, client.stderr
                    assert "200 h2" in client.stdout, client.stdout
                    assert client.stdout.count("ok") >= 2, client.stdout
                    out, err = server.communicate(timeout=30)
                    assert server.returncode == 0, err
                    assert "served=2" in out, out
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait()
        else:
            check(
                "std.http serve_threads reuse_port unsupported",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                'let srv = std.http.server({"socket": s, "model": std.server.Model.Threads, '
                '"strategy": std.server.Strategy.ReusePort, "protocol": std.http.Protocol.Auto, "workers": 1, '
                '"entry": {"script": "missing.ski", "func": "handle"}});\n',
                stderr="reuse_port is not supported",
            )

        with tempfile.TemporaryDirectory() as deadlock_tmp:
            deadlock_worker = os.path.join(
                deadlock_tmp, "deadlock_worker.ski")
            with open(deadlock_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(payload) { return payload; }\n"
                )
            deadlock_worker_path = deadlock_worker.replace("\\", "\\\\")
            with open(os.path.join(deadlock_tmp, "deadlockpkg.ski"),
                      "w", encoding="utf-8") as handle:
                handle.write(
                    "package deadlockpkg {\n"
                    "  import std;\n"
                    f"  let pool = std.thread.pool(1, "
                    f"\"{deadlock_worker_path}\");\n"
                    '  let f = pool.submit({"v": 7});\n'
                    "  let r = f.wait();\n"
                    '  export let value = r["value"]["v"];\n'
                    "  pool.close();\n"
                    "  pool.join();\n"
                    "}\n"
                )
            deadlock_main = os.path.join(deadlock_tmp, "main.ski")
            with open(deadlock_main, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\nimport deadlockpkg;\n"
                    "std.console.write(deadlockpkg.value);\n"
                )
            proc = subprocess.run(
                [os.path.abspath(BIN), deadlock_main],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert proc.returncode == 0, (
                "pool inside imported module failed: "
                f"{proc.stdout!r} {proc.stderr!r}"
            )
            assert proc.stdout.strip() == "7", proc.stdout

            spawn_worker = os.path.join(
                deadlock_tmp, "deadlock_spawn_worker.ski")
            with open(spawn_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    '    return {"x": ctx.payload["x"] + 1};\n'
                    "}\n"
                )
            spawn_worker_path = spawn_worker.replace("\\", "\\\\")
            with open(os.path.join(deadlock_tmp, "spawnpkg.ski"),
                      "w", encoding="utf-8") as handle:
                handle.write(
                    "package spawnpkg {\n"
                    "  import std;\n"
                    f"  let t = std.thread.spawn_script(\"{spawn_worker_path}\", "
                    'std.thread.Message.from({"x": 41}));\n'
                    "  let r = t.join();\n"
                    '  export let value = r["value"]["x"];\n'
                    "}\n"
                )
            spawn_main = os.path.join(deadlock_tmp, "spawn_main.ski")
            with open(spawn_main, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\nimport spawnpkg;\n"
                    "std.console.write(spawnpkg.value);\n"
                )
            proc = subprocess.run(
                [os.path.abspath(BIN), spawn_main],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert proc.returncode == 0, (
                "spawn inside imported module failed: "
                f"{proc.stdout!r} {proc.stderr!r}"
            )
            assert proc.stdout.strip() == "42", proc.stdout

            with open(os.path.join(deadlock_tmp, "threadpkg.ski"),
                      "w", encoding="utf-8") as handle:
                handle.write(
                    "package threadpkg {\n"
                    "  let base = 10;\n"
                    "  func helper(x) { return x + base; }\n"
                    "  export let offset = 3;\n"
                    "  export func calc(x) { return helper(x) + offset; }\n"
                    "}\n"
                )
            transfer_main = os.path.join(deadlock_tmp,
                                         "thread_import_main.ski")
            with open(transfer_main, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "import threadpkg;\n"
                    "func make_worker() {\n"
                    "    func worker(ctx) {\n"
                    '        return {"v": threadpkg.calc('
                    'ctx.payload["n"])};\n'
                    "    }\n"
                    "    return worker;\n"
                    "}\n"
                    "let w = make_worker();\n"
                    "let t = std.thread.spawn_function(w, "
                    'std.thread.Message.from({"n": 4}));\n'
                    "let r = t.join();\n"
                    'std.console.write(r["value"]["v"]);\n'
                )
            proc = subprocess.run(
                [os.path.abspath(BIN), transfer_main],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert proc.returncode == 0, (
                "func with imported module failed: "
                f"{proc.stdout!r} {proc.stderr!r}"
            )
            assert proc.stdout.strip() == "17", proc.stdout

            encode_path = os.path.join(deadlock_tmp, "encode_main.ski")
            with open(encode_path, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "import threadpkg;\n"
                    "func make_worker() {\n"
                    "    func worker(ctx) {\n"
                    '        return {"v": threadpkg.calc('
                    'ctx.payload["n"])};\n'
                    "    }\n"
                    "    return worker;\n"
                    "}\n"
                    'std.fs.write_bytes("thread_payload.bin", '
                    "std.entry.encode(make_worker()));\n"
                    'std.console.write("encoded");\n'
                )
            decode_path = os.path.join(deadlock_tmp, "decode_main.ski")
            with open(decode_path, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    'let blob = std.fs.read_bytes("thread_payload.bin");\n'
                    "let t = std.thread.spawn_entry(blob, "
                    'std.thread.Message.from({"n": 4}));\n'
                    "let r = t.join();\n"
                    'std.console.write(r["value"]["v"]);\n'
                )
            enc = subprocess.run(
                [os.path.abspath(BIN), encode_path],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert enc.returncode == 0, (
                "thread encode failed: "
                f"{enc.stdout!r} {enc.stderr!r}"
            )
            os.remove(os.path.join(deadlock_tmp, "threadpkg.ski"))
            dec = subprocess.run(
                [os.path.abspath(BIN), decode_path],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert dec.returncode == 0, (
                "thread decode failed: "
                f"{dec.stdout!r} {dec.stderr!r}"
            )
            assert dec.stdout.strip() == "17", dec.stdout

            typed_encode = os.path.join(deadlock_tmp,
                                        "typed_encode_main.ski")
            with open(typed_encode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "struct Point { x: int = 1; y: int = 2; }\n"
                    "impl Point { func add(self, n) { "
                    "return self.x + n; } }\n"
                    "enum E { A { n: int; }; B; }\n"
                    "let p = Point { x: 3, y: 4 };\n"
                    "let e = E.A { n: 5 };\n"
                    "func make_worker(pv, ev) {\n"
                    "    func worker(ctx) {\n"
                    "        let q = Point {};\n"
                    "        let f = E.A { n: ev.n + 1 };\n"
                    '        return {"x": q.x, "y": q.y, "n": f.n, '
                    '"m": pv.add(ev.n)};\n'
                    "    }\n"
                    "    return worker;\n"
                    "}\n"
                    'std.fs.write_bytes("typed_payload.bin", '
                    "std.entry.encode(make_worker(p, e)));\n"
                )
            typed_decode = os.path.join(deadlock_tmp,
                                        "typed_decode_main.ski")
            with open(typed_decode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    'let blob = std.fs.read_bytes("typed_payload.bin");\n'
                    "let t = std.thread.spawn_entry(blob, "
                    'std.thread.Message.from({"n": 0}));\n'
                    "let r = t.join();\n"
                    'std.console.write(str(r["value"]["x"]) + ":" + '
                    'str(r["value"]["y"]) + ":" + '
                    'str(r["value"]["n"]) + ":" + '
                    'str(r["value"]["m"]));\n'
                )
            enc = subprocess.run(
                [os.path.abspath(BIN), typed_encode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert enc.returncode == 0, (
                "typed thread encode failed: "
                f"{enc.stdout!r} {enc.stderr!r}"
            )
            dec = subprocess.run(
                [os.path.abspath(BIN), typed_decode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert dec.returncode == 0, (
                "typed thread decode failed: "
                f"{dec.stdout!r} {dec.stderr!r}"
            )
            assert dec.stdout.strip() == "1:2:6:8", dec.stdout

            proto1_encode = os.path.join(deadlock_tmp,
                                         "proto1_encode_main.ski")
            with open(proto1_encode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "let offset = 100;\n"
                    "struct Counter { value: int; }\n"
                    "impl Counter {\n"
                    "  func add(self, n = 1) { "
                    "return self.value + n + offset; }\n"
                    "  func spread(self, ...nums: int) {\n"
                    "    let total = self.value;\n"
                    "    for (let n in nums) { total = total + n; }\n"
                    "    return total + offset;\n"
                    "  }\n"
                    "  func pair(self, {x, y}) { "
                    "return self.value + x * y + offset; }\n"
                    "}\n"
                    "func make_worker(c) {\n"
                    "  func worker(ctx) {\n"
                    "    return {\"add\": c.add(), \"add2\": c.add(5), "
                    "\"spread\": c.spread(1, 2, 3), "
                    "\"pair\": c.pair({\"x\": 2, \"y\": 3})};\n"
                    "  }\n"
                    "  return worker;\n"
                    "}\n"
                    'std.fs.write_bytes("proto1_payload.bin", '
                    "std.entry.encode(make_worker(Counter { value: 7 })));\n"
                )
            proto1_decode = os.path.join(deadlock_tmp,
                                         "proto1_decode_main.ski")
            with open(proto1_decode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    'let blob = std.fs.read_bytes("proto1_payload.bin");\n'
                    "let t = std.thread.spawn_entry(blob, "
                    "std.thread.Message.from({}));\n"
                    "let r = t.join();\n"
                    'std.console.write(str(r["value"]["add"]) + ":" + '
                    'str(r["value"]["add2"]) + ":" + '
                    'str(r["value"]["spread"]) + ":" + '
                    'str(r["value"]["pair"]));\n'
                )
            enc = subprocess.run(
                [os.path.abspath(BIN), proto1_encode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert enc.returncode == 0, (
                "proto1 thread encode failed: "
                f"{enc.stdout!r} {enc.stderr!r}"
            )
            dec = subprocess.run(
                [os.path.abspath(BIN), proto1_decode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert dec.returncode == 0, (
                "proto1 thread decode failed: "
                f"{dec.stdout!r} {dec.stderr!r}"
            )
            assert dec.stdout.strip() == "108:112:113:113", dec.stdout

            proto3_encode = os.path.join(deadlock_tmp,
                                         "proto3_encode_main.ski")
            with open(proto3_encode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "import lru.lru as lru;\n"
                    "func twice(x) { return x * 2; }\n"
                    "func make_worker(box) {\n"
                    "  func worker(ctx) {\n"
                    "    let fn = box[\"fn\"];\n"
                    "    let h = box[\"heap\"];\n"
                    "    let nested = box[\"nested\"];\n"
                    "    let items = box[\"list\"];\n"
                    "    let dqh = std.deque.to_list(box[\"deque\"])[0];\n"
                    "    let lru_n = box[\"lru\"][\"entries\"][0][1];\n"
                    "    let s = box[\"set\"];\n"
                    "    return {\n"
                    "      \"fn\": fn(5),\n"
                    "      \"top\": std.heap.peek(h),\n"
                    "      \"size\": std.heap.size(h),\n"
                    "      \"nested\": nested[0][\"v\"],\n"
                    "      \"items\": items[1] + items[2],\n"
                    "      \"deque_top\": std.heap.peek(dqh),\n"
                    "      \"lru\": fn(lru_n),\n"
                    "      \"set_size\": std.set.size(s),\n"
                    "      \"set_vals\": std.set.values(s)\n"
                    "    };\n"
                    "  }\n"
                    "  return worker;\n"
                    "}\n"
                    "let h = std.heap.from_list([3, 1, 2], "
                    "func(a, b) { return a < b; });\n"
                    "let dq = std.deque.from_list([h, 4, 5]);\n"
                    "let l = lru.new(4);\n"
                    "l.put(\"n\", 6);\n"
                    "let s = std.set.from_list([1, 2, 2, 3]);\n"
                    "let box = {\"fn\": twice, \"heap\": h, "
                    "\"nested\": [{\"v\": 9}, [1, 2]], "
                    "\"list\": [10, 20, 30], \"deque\": dq, "
                    "\"lru\": l.snapshot(), \"set\": s};\n"
                    'std.fs.write_bytes("proto3_payload.bin", '
                    "std.entry.encode(make_worker(box)));\n"
                )
            proto3_decode = os.path.join(deadlock_tmp,
                                         "proto3_decode_main.ski")
            with open(proto3_decode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "import lru.lru as lru;\n"
                    'let blob = std.fs.read_bytes("proto3_payload.bin");\n'
                    "let t = std.thread.spawn_entry(blob, "
                    "std.thread.Message.from({}));\n"
                    "let v = t.join()[\"value\"];\n"
                    'std.console.write("fn=" + str(v["fn"]) + "|top=" + '
                    'str(v["top"]) + "|size=" + str(v["size"]) + '
                    '"|nested=" + str(v["nested"]) + "|items=" + '
                    'str(v["items"]) + "|deque_top=" + '
                    'str(v["deque_top"]) + "|lru=" + str(v["lru"]) + '
                    '"|set_size=" + str(v["set_size"]) + '
                    '"|set_vals=" + str(v["set_vals"]));\n'
                )
            enc = subprocess.run(
                [os.path.abspath(BIN), proto3_encode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert enc.returncode == 0, (
                "proto3 thread encode failed: "
                f"{enc.stdout!r} {enc.stderr!r}"
            )
            dec = subprocess.run(
                [os.path.abspath(BIN), proto3_decode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert dec.returncode == 0, (
                "proto3 thread decode failed: "
                f"{dec.stdout!r} {dec.stderr!r}"
            )
            assert dec.stdout.strip() == (
                "fn=10|top=1|size=3|nested=9|items=50|"
                "deque_top=1|lru=12|set_size=3|set_vals=[1, 2, 3]"
            ), dec.stdout

            proto2_encode = os.path.join(deadlock_tmp,
                                         "proto2_encode_main.ski")
            with open(proto2_encode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func worker(ctx) {\n"
                    "  struct Local { x: int = 1; y: int; }\n"
                    "  impl Local {\n"
                    "    func sum(self, n) { "
                    "return self.x + self.y + n; }\n"
                    "  }\n"
                    "  enum Kind { A { n: int = 5; }; B; }\n"
                    "  let l = Local { y: 4 };\n"
                    "  let k = Kind.A {};\n"
                    "  return {\"sum\": l.sum(2), \"x\": l.x, "
                    "\"y\": l.y, \"n\": k.n};\n"
                    "}\n"
                    "let blob = std.entry.encode(worker);\n"
                    'std.fs.write_bytes("proto2_payload.bin", blob);\n'
                )
            proto2_decode = os.path.join(deadlock_tmp,
                                         "proto2_decode_main.ski")
            with open(proto2_decode, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    'let blob = std.fs.read_bytes("proto2_payload.bin");\n'
                    "let t = std.thread.spawn_entry(blob, "
                    "std.thread.Message.from({}));\n"
                    "let v = t.join()[\"value\"];\n"
                    'std.console.write(str(v["sum"]) + ":" + str(v["x"]) + ":" + '
                    'str(v["y"]) + ":" + str(v["n"]));\n'
                )
            enc = subprocess.run(
                [os.path.abspath(BIN), proto2_encode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert enc.returncode == 0, (
                "proto2 thread encode failed: "
                f"{enc.stdout!r} {enc.stderr!r}"
            )
            dec = subprocess.run(
                [os.path.abspath(BIN), proto2_decode],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert dec.returncode == 0, (
                "proto2 thread decode failed: "
                f"{dec.stdout!r} {dec.stderr!r}"
            )
            assert dec.stdout.strip() == "7:1:4:5", dec.stdout

            check(
                "std.thread encode nested functions and defer",
                "import std;\n"
                "func worker(ctx) {\n"
                "  func make_adder(n) {\n"
                "    return func(x) { return x + n; };\n"
                "  }\n"
                "  let x = 42;\n"
                '  defer std.console.write("deferred=" + str(x));\n'
                "  let add = make_adder(10);\n"
                '  return {"v": add(5)};\n'
                "}\n"
                "let blob = std.entry.encode(worker);\n"
                "let t = std.thread.spawn_entry(blob, "
                "std.thread.Message.from({}));\n"
                'let r = t.join()["value"];\n'
                'std.console.write("result="); std.console.write(r["v"]); std.console.write("|");\n',
                stdout_all=["deferred=42", "result=15|"],
            )

            http_worker = os.path.join(
                deadlock_tmp, "deadlock_http_worker.ski")
            with open(http_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(req) {\n"
                    '    return {"status": 200, "body": "ok"};\n'
                    "}\n"
                )
            http_worker_path = http_worker.replace("\\", "\\\\")
            with open(os.path.join(deadlock_tmp, "httpservepkg.ski"),
                      "w", encoding="utf-8") as handle:
                handle.write(
                    "package httpservepkg {\n"
                    "  import std;\n"
                    '  let s = std.http.listen("127.0.0.1", 0);\n'
                    f"  export let srv = std.http.server({{\"socket\": s, "
                    f"\"model\": std.server.Model.Threads, \"strategy\": std.server.Strategy.Dispatch, "
                    f"\"protocol\": std.http.Protocol.Auto, \"workers\": 1, "
                    f"\"entry\": {{\"script\": \"{http_worker_path}\", "
                    f"\"func\": \"handle\"}}, "
                    f"\"limits\": {{\"max_requests\": 1}}}});\n"
                    "  srv.start();\n"
                    '  export let port = srv.listener["port"];\n'
                    "}\n"
                )
            http_main = os.path.join(deadlock_tmp, "http_main.ski")
            with open(http_main, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "import httpservepkg;\n"
                    "std.console.write_line(httpservepkg.port);\n"
                    'let r = std.http.get("http://127.0.0.1:" + '
                    'str(httpservepkg.port) + "/x");\n'
                    'std.console.write_line(r["status"]);\n'
                    "std.console.write_line(httpservepkg.srv.join());\n"
                )
            proc = subprocess.run(
                [os.path.abspath(BIN), http_main],
                cwd=deadlock_tmp,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert proc.returncode == 0, (
                "serve_threads inside imported module failed: "
                f"{proc.stdout!r} {proc.stderr!r}"
            )
            http_lines = proc.stdout.splitlines()
            assert len(http_lines) >= 3, proc.stdout
            assert http_lines[0].isdigit(), proc.stdout
            assert http_lines[1] == "200", proc.stdout
            assert http_lines[2] == "1", proc.stdout

        check(
            "std.thread channel copy and close",
            "import std;\n"
            'let ends = std.thread.Channel(2);\n'
            'let parent = ends[0];\n'
            'let child = ends[1];\n'
            'let msg = std.thread.Message.from({"x": 1, "items": [1, 2]});\n'
            'std.console.write("sent="); std.console.write(parent.try_send(msg));\n'
            'let r = child.try_recv();\n'
            'std.console.write("x="); std.console.write(r["value"].payload["x"]);\n'
            'std.console.write("items="); std.console.write(r["value"].payload["items"]);\n'
            'parent.close();\n'
            'let r2 = child.try_recv();\n'
            'std.console.write("empty_ok="); std.console.write(r2["ok"]);\n'
            'std.console.write("closed="); std.console.write(r2["closed"]);\n',
            stdout_all=["sent=true", "x=1", "items=[1, 2]",
                        "empty_ok=false", "closed=true"],
        )
        check(
            "std.thread message payload isolation",
            "import std;\n"
            'let source = {"x": 1};\n'
            'let msg = std.thread.Message.from(source);\n'
            'source["x"] = 2;\n'
            'std.console.write("after_source="); std.console.write(msg.payload["x"]);\n'
            'let copy = msg.payload;\n'
            'copy["x"] = 3;\n'
            'std.console.write("after_copy="); std.console.write(msg.payload["x"]);\n',
            stdout_all=["after_source=1", "after_copy=1"],
        )
        check(
            "std.thread message copy on write",
            "import std;\n"
            'let body = std.bytes.from_string("ab");\n'
            'let items = [1, 2];\n'
            'let msg = std.thread.Message.from('
            '{"x": 1, "items": items, "body": body});\n'
            'items[0] = 9;\n'
            'body[0] = 65;\n'
            'std.console.write("items="); std.console.write(msg.payload["items"][0]);\n'
            'std.console.write("body="); std.console.write(std.bytes.to_string(msg.payload["body"]));\n'
            'let view = msg.payload;\n'
            'view["items"][0] = 7;\n'
            'std.console.write("view="); std.console.write(msg.payload["items"][0]);\n',
            stdout_all=["items=1", "body=ab", "view=1"],
        )
        check(
            "std.thread message handles",
            "import std;\n"
            'let inner = std.thread.Channel(1);\n'
            'let inner_parent = inner[0];\n'
            'let inner_child = inner[1];\n'
            'let msg = std.thread.Message.from({"x": 1}, '
            '{"reply": inner_child});\n'
            'let ch = std.thread.Channel(1);\n'
            'let parent = ch[0];\n'
            'let child = ch[1];\n'
            'parent.send(msg);\n'
            'let got = child.try_recv();\n'
            'got["value"].handles["reply"].send('
            'std.thread.Message.from({"ok": true}));\n'
            'let reply = inner_parent.try_recv();\n'
            'std.console.write("ok="); std.console.write(reply["value"].payload["ok"]);\n',
            stdout_all=["ok=true"],
        )
        check(
            "std.thread unbounded channel",
            "import std;\n"
            'let ends = std.thread.Channel.unbounded();\n'
            'let parent = ends[0];\n'
            'for (let i = 0; i < 5; i++) {\n'
            '  parent.send(std.thread.Message.from(i));\n'
            '}\n'
            'std.console.write("capacity="); std.console.write(parent.capacity);\n'
            'std.console.write("length="); std.console.write(parent.length);\n',
            stdout_all=["capacity=-1", "length=5"],
        )
        check(
            "std.thread Channel constructors and stats",
            "import std;\n"
            'let aends = std.thread.Channel.unbounded();\n'
            'let a = aends[0];\n'
            'let arecv = aends[1];\n'
            'std.console.write("cap="); std.console.write(a.capacity); std.console.write("|");\n'
            'let b = std.thread.Channel(2);\n'
            'std.console.write("b="); std.console.write(b[0].capacity); std.console.write("|");\n'
            'let c = std.thread.Channel(3);\n'
            'std.console.write("c="); std.console.write(c[0].capacity); std.console.write("|");\n'
            'a.send(std.thread.Message.from(1));\n'
            'std.console.write("len="); std.console.write(a.length); std.console.write("|");\n'
            'std.console.write("sends="); std.console.write(a.total_sends); std.console.write("|");\n'
            'std.console.write("waiters="); std.console.write(a.waiters); std.console.write("|");\n'
            'let r = arecv.try_recv();\n'
            'std.console.write("recvs="); std.console.write(arecv.total_recvs); std.console.write("|");\n'
            'let s = a.stats;\n'
            'std.console.write("stats="); std.console.write(s["capacity"]); std.console.write(":"); '
            'std.console.write(s["length"]); std.console.write("|");\n'
            'a.close();\n'
            'let empty = arecv.try_recv();\n'
            'std.console.write("closed="); std.console.write(empty["closed"]); std.console.write("|");\n'
            'let zero = std.thread.Channel(0);\n'
            'std.console.write("try0="); std.console.write(zero[0].try_send('
            'std.thread.Message.from(2))); std.console.write("|");\n',
            stdout_all=["cap=-1|", "b=2|", "c=3|", "len=1|", "sends=1|",
                        "waiters=0|", "recvs=1|", "stats=-1:0|",
                        "closed=true|", "try0=false|"],
        )
        check(
            "std.thread Channel rendezvous",
            "import std;\n"
            'let ends = std.thread.Channel(0);\n'
            'let parent = ends[0];\n'
            'let child = ends[1];\n'
            'let src = "import std;\\nfunc run(ctx) {\\n'
            '  ctx.handles[\\"ch\\"].send(std.thread.Message.from('
            'ctx.payload[\\"v\\"]));\\n'
            '  return {\\"ok\\": true};\\n}\\n";\n'
            'let t = std.thread.spawn_source(src, '
            'std.thread.Message.from({"v": 7}, {"ch": parent}), '
            '{"entry": "run"});\n'
            'let msg = child.recv(5000);\n'
            'std.console.write("got="); std.console.write(msg.payload); std.console.write("|");\n'
            'let r = t.join();\n'
            'std.console.write("ok="); std.console.write(r["ok"]); std.console.write("|");\n'
            'std.console.write("sends="); std.console.write(parent.total_sends); std.console.write("|");\n'
            'std.console.write("recvs="); std.console.write(child.total_recvs); std.console.write("|");\n',
            stdout_all=["got=7|", "ok=true|", "sends=1|", "recvs=1|"],
        )
        check(
            "std.thread Channel waiter fifo",
            "import std;\n"
            'let ends = std.thread.Channel(1);\n'
            'let parent = ends[0];\n'
            'let child = ends[1];\n'
            'let src = "import std;\\nfunc run(ctx) {\\n'
            '  ctx.handles[\\"ch\\"].send(std.thread.Message.from('
            'ctx.payload[\\"v\\"]));\\n'
            '  return {\\"ok\\": true};\\n}\\n";\n'
            'parent.send(std.thread.Message.from(0));\n'
            'let t1 = std.thread.spawn_source(src, '
            'std.thread.Message.from({"v": 1}, {"ch": parent}), '
            '{"entry": "run"});\n'
            'std.time.sleep(200);\n'
            'std.console.write("w1="); std.console.write(parent.send_waiters); std.console.write("|");\n'
            'let t2 = std.thread.spawn_source(src, '
            'std.thread.Message.from({"v": 2}, {"ch": parent}), '
            '{"entry": "run"});\n'
            'std.time.sleep(200);\n'
            'std.console.write("w2="); std.console.write(parent.send_waiters); std.console.write("|");\n'
            'let a = child.recv(); std.console.write("a="); std.console.write(a.payload); std.console.write("|");\n'
            'let b = child.recv(); std.console.write("b="); std.console.write(b.payload); std.console.write("|");\n'
            'let c = child.recv(); std.console.write("c="); std.console.write(c.payload); std.console.write("|");\n'
            'std.console.write("j1="); std.console.write(t1.join()["ok"]); std.console.write("|");\n'
            'std.console.write("j2="); std.console.write(t2.join()["ok"]); std.console.write("|");\n',
            stdout_all=["w1=1|", "w2=2|", "a=0|", "b=1|", "c=2|",
                        "j1=true|", "j2=true|"],
        )
        check(
            "std.thread Channel close wakes waiters",
            "import std;\n"
            'let ends = std.thread.Channel(1);\n'
            'let parent = ends[0];\n'
            'let child = ends[1];\n'
            'let src = "func run(ctx) {\\n'
            '  let m = ctx.handles[\\"ch\\"].recv();\\n'
            '  return {\\"is_null\\": m == null, '
            '\\"closed\\": ctx.handles[\\"ch\\"].closed};\\n}\\n";\n'
            'let t = std.thread.spawn_source(src, '
            'std.thread.Message.from({}, {"ch": child}), '
            '{"entry": "run"});\n'
            'std.time.sleep(200);\n'
            'std.console.write("waiters="); std.console.write(child.recv_waiters); std.console.write("|");\n'
            'parent.close_send();\n'
            'let r = t.join();\n'
            'std.console.write("r="); std.console.write(r); std.console.write("|");\n',
            stdout_all=["waiters=1|", "is_null: true", "closed: true"],
        )
        check(
            "std.thread Message heap payload",
            "import std;\n"
            'let h = std.heap.from_list([3, 1, 2], '
            'func(a, b) { return a < b; });\n'
            'let msg = std.thread.Message.from({"heap": h, "n": 5});\n'
            'func worker(ctx) {\n'
            '  return {"top": std.heap.peek(ctx.payload["heap"]), '
            '"n": ctx.payload["n"]};\n'
            '}\n'
            'let t = std.thread.spawn_function(worker, msg);\n'
            'let r = t.join();\n'
            'std.console.write("spawn="); std.console.write(r["value"]["top"]); std.console.write(":"); '
            'std.console.write(r["value"]["n"]); std.console.write("|");\n'
            'let blob = std.entry.encode(worker);\n'
            'let t2 = std.thread.spawn_entry(blob, msg);\n'
            'let r2 = t2.join();\n'
            'std.console.write("encoded="); std.console.write(r2["value"]["top"]); std.console.write(":"); '
            'std.console.write(r2["value"]["n"]); std.console.write("|");\n'
            'let ends = std.thread.Channel(1);\n'
            'ends[0].send(msg);\n'
            'let got = ends[1].recv();\n'
            'std.console.write("channel="); '
            'std.console.write(std.heap.peek(got.payload["heap"])); std.console.write("|");\n',
            stdout="spawn=1:5|encoded=1:5|channel=1|",
        )

        with tempfile.TemporaryDirectory() as thread_tmp:
            thread_worker = os.path.join(thread_tmp, "thread_worker.ski")
            with open(thread_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "func handle(payload) {\n"
                    "    if (payload[\"n\"] < 0) { missing_function(); }\n"
                    "    return {\"n\": payload[\"n\"] * 2};\n"
                    "}\n"
                )
            thread_worker_path = thread_worker.replace("\\", "\\\\")
            check(
                "std.thread pool submit and error",
                "import std;\n"
                f'let pool = std.thread.pool(2, "{thread_worker_path}");\n'
                'let f1 = pool.submit({"n": 21});\n'
                'let f2 = pool.submit({"n": 5});\n'
                'let r1 = f1.wait();\n'
                'let r2 = f2.wait();\n'
                'std.console.write("r1="); std.console.write(r1["ok"]); std.console.write(":"); '
                'std.console.write(r1["value"]["n"]);\n'
                'std.console.write("r2="); std.console.write(r2["ok"]); std.console.write(":"); '
                'std.console.write(r2["value"]["n"]);\n'
                'let f3 = pool.submit({"n": -1});\n'
                'let r3 = f3.wait();\n'
                'std.console.write("fail="); std.console.write(r3["ok"]);\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout_all=["r1=true:42", "r2=true:10", "fail=false"],
            )
            heap_worker = os.path.join(thread_tmp, "heap_worker.ski")
            with open(heap_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(payload) {\n"
                    '    return {"top": std.heap.peek(payload["heap"]), '
                    '"n": payload["n"]};\n'
                    "}\n"
                )
            heap_worker_path = heap_worker.replace("\\", "\\\\")
            check(
                "std.thread pool Message heap payload",
                "import std;\n"
                'let h = std.heap.from_list([3, 1, 2], '
                'func(a, b) { return a < b; });\n'
                'let msg = std.thread.Message.from({"heap": h, "n": 5});\n'
                f'let pool = std.thread.pool(1, "{heap_worker_path}");\n'
                'let f = pool.submit(msg);\n'
                'let r = f.wait();\n'
                'std.console.write("pool="); std.console.write(r["value"]["top"]); std.console.write(":"); '
                'std.console.write(r["value"]["n"]);\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout="pool=1:5",
            )
            check(
                "std.http serve_threads join timeout",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Threads, '
                f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{thread_worker_path}", "func": "handle"}}, '
                '"limits": {"max_requests": 0}});\n'
                "srv.start();\n"
                "srv.join(10);\n",
                stderr="ThreadServer.join timed out",
            )
            check(
                "std.http serve_threads stream body requires reuse_port",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Threads, '
                f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{thread_worker_path}", "func": "handle"}}, '
                '"stream_request_body": true});\n'
                "srv.start();\n",
                stderr="stream_request_body requires reuse_port",
            )
            check(
                "std.http serve_processes stream body requires reuse_port",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Processes, '
                f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{thread_worker_path}", "func": "handle"}}, '
                '"stream_request_body": true});\n'
                "srv.start();\n",
                stderr="stream_request_body requires reuse_port",
            )
            check(
                "std.http serve_threads shutdown",
                "import std;\n"
                'let s = std.http.listen("127.0.0.1", 0);\n'
                f'let srv = std.http.server({{"socket": s, "model": std.server.Model.Threads, '
                f'"strategy": std.server.Strategy.Dispatch, "protocol": std.http.Protocol.Auto, "workers": 1, '
                f'"entry": {{"script": "{thread_worker_path}", "func": "handle"}}, '
                '"limits": {"max_requests": 0}});\n'
                "srv.start();\n"
                'std.console.write(srv.shutdown(2000));\n',
                stdout="0",
            )

            message_worker = os.path.join(
                thread_tmp, "thread_message_worker.ski")
            with open(message_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "func handle(payload) {\n"
                    "    return payload;\n"
                    "}\n"
                )
            message_worker_path = message_worker.replace("\\", "\\\\")
            check(
                "std.thread message container payloads",
                "import std;\n"
                "struct P { x: int; text: string; }\n"
                "enum E { A; B { n: int; }; }\n"
                'let l = lru.new(4);\n'
                'l.put("a", 1);\n'
                'l.put("b", 2);\n'
                'let d = std.deque.from_list([1, 2, 3]);\n'
                'let s = std.set.from_list([7, 8, 9]);\n'
                'let payload = {"p": P { x: 42, text: "hi" },\n'
                '               "e": E.B { n: 5 }, "l": l.snapshot(), '
                '"d": d, "s": s};\n'
                'let msg = std.thread.Message.from(payload);\n'
                f'let pool = std.thread.pool(1, "{message_worker_path}");\n'
                'let r = pool.submit(msg.payload).wait();\n'
                'let v = r["value"];\n'
                'std.console.write("p="); std.console.write(v["p"].x); std.console.write(":"); '
                'std.console.write(v["p"].text); std.console.write("|");\n'
                'let en = match (v["e"]) { case E.B { n } => n; '
                'default => 0; };\n'
                'std.console.write("e="); std.console.write(en); std.console.write("|");\n'
                'let lv = lru.from_snapshot(v["l"]);\n'
                'std.console.write("l="); std.console.write(lv.has("a")); '
                'std.console.write(":"); '
                'std.console.write(lv.get("a")); std.console.write(":"); '
                'std.console.write(lv.size()); std.console.write("|");\n'
                'std.console.write("d="); std.console.write(std.deque.size(v["d"])); std.console.write(":"); '
                'std.console.write(std.deque.to_list(v["d"])[2]); std.console.write("|");\n'
                'std.console.write("s="); std.console.write(std.set.size(v["s"])); std.console.write(":"); '
                'std.console.write(std.set.has(v["s"], 8)); std.console.write("|");\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout="p=42:hi|e=5|l=true:1:2|d=3:3|s=3:true|",
            )
            pool_cow_worker = os.path.join(
                thread_tmp, "thread_pool_cow.ski")
            with open(pool_cow_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "func handle(payload) {\n"
                    "    payload[\"nested\"][\"items\"][0] = 99;\n"
                    "    payload[\"nested\"][\"inner\"][\"v\"] = 42;\n"
                    "    return payload;\n"
                    "}\n"
                )
            pool_cow_worker_path = pool_cow_worker.replace("\\", "\\\\")
            check(
                "std.thread pool result copy on write",
                "import std;\n"
                f'let pool = std.thread.pool(1, '
                f'"{pool_cow_worker_path}");\n'
                'let items = [1, 2];\n'
                'let payload = {"nested": {"items": items, '
                '"inner": {"v": 7}}};\n'
                'let r = pool.submit(payload).wait();\n'
                'std.console.write("child="); '
                'std.console.write(r["value"]["nested"]["items"][0]); std.console.write(":"); '
                'std.console.write(r["value"]["nested"]["inner"]["v"]);\n'
                'std.console.write("parent="); '
                'std.console.write(payload["nested"]["items"][0]); std.console.write(":"); '
                'std.console.write(payload["nested"]["inner"]["v"]);\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout_all=["child=99:42", "parent=1:7"],
            )
            stdio_worker = os.path.join(
                thread_tmp, "thread_stdio_worker.ski")
            with open(stdio_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    let id = ctx.payload[\"id\"];\n"
                    "    for (let i = 0; i < 100; i++) {\n"
                    "        std.console.write_line(\"line:\" + str(id) + \":\" + "
                    "str(i));\n"
                    "    }\n"
                    "    return {\"id\": id};\n"
                    "}\n"
                )
            stdio_worker_path = stdio_worker.replace("\\", "\\\\")
            stdio_source = (
                "import std;\n"
                "let threads = [];\n"
                "for (let i = 0; i < 4; i++) {\n"
                '    let msg = std.thread.Message.from({"id": i});\n'
                f'    let t = std.thread.spawn_script("{stdio_worker_path}", '
                f'msg);\n'
                "    threads = std.list.append(threads, t);\n"
                "}\n"
                "for (let t in threads) {\n"
                "    let r = t.join();\n"
                "}\n"
                'std.console.write_line("done");\n'
            )
            proc = run(stdio_source, timeout=60)
            assert proc.returncode == 0, (proc.stdout, proc.stderr)
            stdio_lines = [
                line for line in proc.stdout.splitlines()
                if line.startswith("line:")
            ]
            assert len(stdio_lines) == 400, (
                len(stdio_lines), proc.stdout[:2000])
            for line in stdio_lines:
                parts = line.split(":")
                assert (len(parts) == 3 and parts[0] == "line" and
                        parts[1].isdigit() and parts[2].isdigit()), line
            assert "done" in proc.stdout, proc.stdout

            spawn_worker = os.path.join(
                thread_tmp, "thread_spawn_worker.ski")
            with open(spawn_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    if (ctx.payload[\"fail\"]) { missing_function(); }\n"
                    "    let signal = ctx.handles[\"signal\"];\n"
                    "    signal.send(std.thread.Message.from("
                    "{\"x\": ctx.payload[\"x\"]}));\n"
                    "    return {\"x\": ctx.payload[\"x\"]};\n"
                    "}\n"
                )
            spawn_worker_path = spawn_worker.replace("\\", "\\\\")
            check(
                "std.thread spawn and join",
                "import std;\n"
                'let ends = std.thread.Channel(1);\n'
                f'let msg = std.thread.Message.from({{"x": 5, '
                f'"fail": false}}, {{"signal": ends[0]}});\n'
                f'let t = std.thread.spawn_script("{spawn_worker_path}", msg);\n'
                'let signal = ends[1].recv();\n'
                'let r = t.join();\n'
                'std.console.write("signal="); std.console.write(signal.payload["x"]);\n'
                'std.console.write("ok="); std.console.write(r["ok"]); std.console.write(":"); '
                'std.console.write(r["value"]["x"]);\n'
                'std.console.write("alive="); std.console.write(t.is_alive());\n',
                stdout_all=["signal=5", "ok=true:5", "alive=false"],
            )
            check(
                "std.thread spawn_source",
                "import std;\n"
                'let src = "func main(ctx) {\\n'
                '    return {\\"v\\": ctx.payload[\\"n\\"] + 1};\\n'
                '}\\n";\n'
                'let t = std.thread.spawn_source(src, '
                'std.thread.Message.from({"n": 4}));\n'
                'let r = t.join();\n'
                'std.console.write("v1=" + str(r["value"]["v"]) + "|");\n'
                'let src2 = "func run(ctx) {\\n'
                '    return {\\"v\\": ctx.payload[\\"n\\"] * 3};\\n'
                '}\\n";\n'
                'let t2 = std.thread.spawn_source(src2, '
                'std.thread.Message.from({"n": 5}), {"entry": "run"});\n'
                'let r2 = t2.join();\n'
                'std.console.write("v2=" + str(r2["value"]["v"]) + "|");\n',
                stdout_all=["v1=5|", "v2=15|"],
            )
            check(
                "std.thread proto entry",
                "import std;\n"
                "func worker(ctx) {\n"
                '    return {"v": ctx.payload["n"] + 1};\n'
                "}\n"
                "let t = std.thread.spawn_function(worker, "
                'std.thread.Message.from({"n": 4}));\n'
                "let r = t.join();\n"
                'std.console.write("v=" + str(r["value"]["v"]) + "|");\n'
                "func plain(ctx) {\n"
                '    return {"v": ctx.payload["n"]};\n'
                "}\n"
                "let t2 = std.thread.spawn_function(plain, "
                'std.thread.Message.from({"n": 7}));\n'
                "let r2 = t2.join();\n"
                'std.console.write("f=" + str(r2["value"]["v"]) + "|");\n'
                "func std_worker(ctx) {\n"
                "    let items = std.list.append([1], "
                'ctx.payload["n"]);\n'
                '    return {"v": items[1]};\n'
                "}\n"
                "let t3 = std.thread.spawn_function(std_worker, "
                'std.thread.Message.from({"n": 9}));\n'
                "let r3 = t3.join();\n"
                'std.console.write("s=" + str(r3["value"]["v"]) + "|");\n'
                "let base = 10;\n"
                'let config = {"factor": 3};\n'
                "func glob_worker(ctx) {\n"
                '    return {"v": ctx.payload["n"] + base};\n'
                "}\n"
                "func dict_worker(ctx) {\n"
                "    return {\"v\": ctx.payload[\"n\"] * "
                "config[\"factor\"]};\n"
                "}\n"
                "let t4 = std.thread.spawn_function(glob_worker, "
                'std.thread.Message.from({"n": 4}));\n'
                "let r4 = t4.join();\n"
                "let t5 = std.thread.spawn_function(dict_worker, "
                'std.thread.Message.from({"n": 4}));\n'
                "let r5 = t5.join();\n"
                'std.console.write("g=" + str(r4["value"]["v"]) + ":" + '
                'str(r5["value"]["v"]) + "|");\n'
                "let field_helper = func() { return 1; };\n"
                "func shadow_worker(ctx) {\n"
                '    return {"v": ctx.payload["field_helper"] + base};\n'
                "}\n"
                "let t6 = std.thread.spawn_function(shadow_worker, "
                'std.thread.Message.from({"field_helper": 4}));\n'
                "let r6 = t6.join();\n"
                'std.console.write("h=" + str(r6["value"]["v"]) + "|");\n',
                stdout_all=["v=5|", "f=7|", "s=9|", "g=14:12|", "h=14|"],
            )
            check(
                "std.thread captures upvalues",
                "import std;\n"
                "let base = 10;\n"
                "func make_worker(n) {\n"
                "    func worker(ctx) {\n"
                '        return {"v": ctx.payload["n"] + n};\n'
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let w = make_worker(10);\n"
                "let t = std.thread.spawn_function(w, "
                'std.thread.Message.from({"n": 4}));\n'
                "let r = t.join();\n"
                'std.console.write("c=" + str(r["value"]["v"]) + "|");\n'
                "func make_data() {\n"
                "    let data = [1, 2, 3];\n"
                "    func worker(ctx) {\n"
                "        return data;\n"
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let w2 = make_data();\n"
                "let t2 = std.thread.spawn_function(w2, "
                'std.thread.Message.from({"n": 0}));\n'
                "let r2 = t2.join();\n"
                'std.console.write("d=" + str(r2["value"][1]) + "|");\n'
                "func make_mut() {\n"
                '    let state = {"n": 1};\n'
                "    func worker(ctx) {\n"
                '        state["n"] = state["n"] + 1;\n'
                '        return {"v": state["n"]};\n'
                "    }\n"
                '    return {"run": worker, "state": state};\n'
                "}\n"
                "let p = make_mut();\n"
                "let t3 = std.thread.spawn_function(p[\"run\"], "
                'std.thread.Message.from({"n": 0}));\n'
                "let r3 = t3.join();\n"
                'std.console.write("e=" + str(r3["value"]["v"]) + ":" + '
                'str(p["state"]["n"]) + "|");\n'
                "let shadow_fn = func() { return 1; };\n"
                "func make_shadow(n) {\n"
                "    let shadow_fn = n + 1;\n"
                "    func worker(ctx) {\n"
                '        return {"v": shadow_fn + base};\n'
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let w3 = make_shadow(7);\n"
                "let t4 = std.thread.spawn_function(w3, "
                'std.thread.Message.from({"n": 0}));\n'
                "let r4 = t4.join();\n"
                'std.console.write("f=" + str(r4["value"]["v"]) + "|");\n',
                stdout_all=["c=14|", "d=2|", "e=2:1|", "f=18|"],
            )
            check(
                "std.thread transfers function values",
                "import std;\n"
                "let base = 100;\n"
                "func make_adder(n) {\n"
                "    return func(x) { return x + n + base; };\n"
                "}\n"
                "let f1 = make_adder(1);\n"
                "let f2 = make_adder(2);\n"
                "func make_worker() {\n"
                "    func worker(ctx) {\n"
                "        return {\"v\": f1(ctx.payload[\"n\"]) + "
                "f2(ctx.payload[\"n\"])};\n"
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let w = make_worker();\n"
                "let t = std.thread.spawn_function(w, "
                'std.thread.Message.from({"n": 10}));\n'
                "let r = t.join();\n"
                'std.console.write("two=" + str(r["value"]["v"]) + "|");\n'
                "func helper(x) { return x * 2; }\n"
                "func helper2(x) { return helper(x) + 1; }\n"
                "func global_worker(ctx) {\n"
                '    return {"v": helper2(ctx.payload["n"])};\n'
                "}\n"
                "let t2 = std.thread.spawn_function(global_worker, "
                'std.thread.Message.from({"n": 5}));\n'
                "let r2 = t2.join();\n"
                'std.console.write("chain=" + str(r2["value"]["v"]) + "|");\n'
                "func even(n) { if (n == 0) { return true; } "
                "return odd(n - 1); }\n"
                "func odd(n) { if (n == 0) { return false; } "
                "return even(n - 1); }\n"
                "func parity(ctx) {\n"
                '    return {"v": even(ctx.payload["n"])};\n'
                "}\n"
                "let t3 = std.thread.spawn_function(parity, "
                'std.thread.Message.from({"n": 10}));\n'
                "let r3 = t3.join();\n"
                'std.console.write("mutual=" + str(r3["value"]["v"]) + "|");\n',
                stdout_all=["two=223|", "chain=11|", "mutual=true|"],
            )
            check(
                "std.thread encode roundtrip",
                "import std;\n"
                "func helper(x) { return x * 2; }\n"
                "func make_adder(n) { return func(x) { return x + n; }; }\n"
                "let f = make_adder(5);\n"
                "func make_worker(fn) {\n"
                "    func worker(ctx) {\n"
                "        return {\"v\": fn(ctx.payload[\"n\"]) + "
                "helper(ctx.payload[\"n\"])};\n"
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let blob = std.entry.encode(make_worker(f));\n"
                "let t = std.thread.spawn_entry(blob, "
                'std.thread.Message.from({"n": 3}));\n'
                "let r = t.join();\n"
                'std.console.write("encoded=" + str(r["value"]["v"]) + "|");\n',
                stdout_all=["encoded=14|"],
            )
            check(
                "std.thread encode containers and patterns",
                "import std;\n"
                "let s = std.set.from_list([1, 2, 3]);\n"
                "let d = std.deque.from_list([4, 5]);\n"
                "let l = lru.new(2);\n"
                'l.put("a", 7);\n'
                'l.put("b", 8);\n'
                "let h = std.heap.from_list([3, 1, 2], "
                "func(a, b) { return a < b; });\n"
                "func make_worker(sv, dv, lv, hv) {\n"
                "    func worker(ctx) {\n"
                '        let n = ctx.payload["n"];\n'
                "        let m = match n { case 1 => 10; "
                "default => 20; };\n"
                '        let got = lv["entries"][0][1];\n'
                '        let popped = std.heap.pop(hv);\n'
                '        return {"s": std.set.values(sv), '
                '"d": std.deque.to_list(dv), '
                '"l": got, "m": m, '
                '"h": popped["value"], '
                '"hs": std.heap.size(popped["heap"])};\n'
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let blob = std.entry.encode("
                "make_worker(s, d, l.snapshot(), h));\n"
                "let t = std.thread.spawn_entry(blob, "
                'std.thread.Message.from({"n": 1}));\n'
                "let r = t.join();\n"
                'std.console.write("s=" + str(r["value"]["s"]) + "|d=" + '
                'str(r["value"]["d"]) + "|l=" + str(r["value"]["l"]) + '
                '"|m=" + str(r["value"]["m"]) + "|h=" + '
                'str(r["value"]["h"]) + ":" + '
                'str(r["value"]["hs"]) + "|");\n',
                stdout_all=["s=[1, 2, 3]|d=[4, 5]|l=7|m=10|h=1:2|"],
            )
            check(
                "std.thread transfer supports defaults",
                "import std;\n"
                "func with_default(x, y = 2) { return x + y; }\n"
                "func make_worker() {\n"
                "    func worker(ctx) {\n"
                '        return {"v": with_default(ctx.payload["n"])};\n'
                "    }\n"
                "    return worker;\n"
                "}\n"
                "let w = make_worker();\n"
                "let t = std.thread.spawn_function(w, "
                'std.thread.Message.from({"n": 10}));\n'
                'let r = t.join();\n'
                'std.console.write(r["value"]["v"]);\n',
                stdout="12",
            )
            check(
                "std.thread spawn_function accepts plain function",
                "import std;\n"
                "func plain(ctx) {\n"
                '    return {"v": ctx.payload["n"]};\n'
                "}\n"
                "let t = std.thread.spawn_function(plain, "
                'std.thread.Message.from({"n": 7}));\n'
                'let r = t.join();\n'
                'std.console.write(r["value"]["v"]);\n',
                stdout="7",
            )
            check(
                "std.thread spawn error join",
                "import std;\n"
                f'let msg = std.thread.Message.from({{"x": 1, '
                f'"fail": true}});\n'
                f'let t = std.thread.spawn_script("{spawn_worker_path}", msg);\n'
                'let r = t.join();\n'
                'std.console.write("ok="); std.console.write(r["ok"]);\n',
                stdout_all=["ok=false"],
            )

            check(
                "std.thread Channel endpoint pair basic",
                "import std;\n"
                'let ends = std.thread.Channel(2);\n'
                'let link = ends[0];\n'
                'let child = ends[1];\n'
                'link.send(std.thread.Message.from({"v": "p2c"}));\n'
                'std.console.write("child="); std.console.write(child.recv().payload["v"]); '
                'std.console.write("|");\n'
                'child.send(std.thread.Message.from({"v": "c2p"}));\n'
                'std.console.write("parent="); std.console.write(link.recv().payload["v"]); '
                'std.console.write("|");\n'
                'std.console.write("closed="); std.console.write(link.closed); std.console.write("|");\n'
                'link.close_send();\n'
                'std.console.write("recv_null="); std.console.write(child.recv() == null); '
                'std.console.write("|");\n'
                'link.close_recv();\n'
                'std.console.write("closed2="); std.console.write(link.closed); std.console.write("|");\n',
                stdout="child=p2c|parent=c2p|closed=false|"
                       "recv_null=true|closed2=true|",
            )
            check(
                "std.thread select endpoint",
                "import std;\n"
                'let ends = std.thread.Channel(1);\n'
                'let link = ends[0];\n'
                'let child = ends[1];\n'
                'child.send(std.thread.Message.from({"v": 7}));\n'
                'let r = std.thread.select([link], 1000);\n'
                'std.console.write("index="); std.console.write(r["index"]); std.console.write(":");\n'
                'std.console.write(r["value"].payload["v"]);\n',
                stdout="index=0:7",
            )

            channel_worker = os.path.join(
                thread_tmp, "thread_channel_worker.ski")
            with open(channel_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    let ch = ctx.handles[\"channel\"];\n"
                    "    ch.send(std.thread.Message.from(\n"
                    "        {\"reply\": ctx.payload[\"v\"] * 2}));\n"
                    "    return {\"done\": true};\n"
                    "}\n"
                )
            channel_worker_path = channel_worker.replace("\\", "\\\\")
            check(
                "std.thread spawn_script channel option",
                "import std;\n"
                f'let t = std.thread.spawn_script('
                f'"{channel_worker_path}", '
                f'std.thread.Message.from({{"v": 21}}), '
                f'{{"channel": 1}});\n'
                'let reply = t.channel.recv(1000);\n'
                'std.console.write("reply="); std.console.write(reply.payload["reply"]); '
                'std.console.write("|");\n'
                'let r = t.join();\n'
                'std.console.write("ok="); std.console.write(r["ok"]); std.console.write("|");\n',
                stdout="reply=42|ok=true|",
            )
            check(
                "std.thread message handle stale after thread exit",
                "import std;\n"
                f'let t = std.thread.spawn_script('
                f'"{channel_worker_path}", '
                f'std.thread.Message.from({{"v": 21}}), '
                f'{{"channel": 1}});\n'
                'let joined = t.join();\n'
                'let handle = std.thread.Message.from({}, '
                '{"ep": t.channel}).handles["ep"];\n'
                't = null;\n'
                'let stale = false;\n'
                'handle.send(std.thread.Message.from({"x": 1})) on error(e) {\n'
                '  stale = true;\n'
                '  std.error.recover!(null);\n'
                '};\n'
                'std.console.write("stale="); std.console.write(stale);\n',
                stdout="stale=true",
            )
            check(
                "std.thread message handle release",
                "import std;\n"
                'let base = std.thread.debug_counts();\n'
                'let ends = std.thread.Channel(1);\n'
                'let parent = ends[0];\n'
                'let child = ends[1];\n'
                'let msg = std.thread.Message.from({"x": 1}, '
                '{"ch": parent});\n'
                'child.send(msg);\n'
                'parent = null;\n'
                'child = null;\n'
                'ends = null;\n'
                'msg = null;\n'
                'let after = std.thread.debug_counts();\n'
                'std.console.write("m="); '
                'std.console.write(after["messages"] - base["messages"]); '
                'std.console.write("|");\n'
                'std.console.write("c="); '
                'std.console.write(after["channels"] - base["channels"]); '
                'std.console.write("|");\n'
                'let base2 = std.thread.debug_counts();\n'
                'let pair2 = std.thread.Channel(1);\n'
                'let parent2 = pair2[0];\n'
                'let child2 = pair2[1];\n'
                'let dmsg = std.thread.Message.from({"x": 2}, '
                '{"link": parent2});\n'
                'child2.send(dmsg);\n'
                'parent2 = null;\n'
                'child2 = null;\n'
                'pair2 = null;\n'
                'dmsg = null;\n'
                'let after2 = std.thread.debug_counts();\n'
                'std.console.write("dm="); '
                'std.console.write(after2["messages"] - base2["messages"]); '
                'std.console.write("|");\n'
                'std.console.write("dc="); '
                'std.console.write(after2["channels"] - base2["channels"]); '
                'std.console.write("|");\n'
                'std.console.write("dd="); '
                'std.console.write(after2["pairs"] - base2["pairs"]); '
                'std.console.write("|");\n'
                'std.console.write("de="); '
                'std.console.write(after2["endpoints"] - base2["endpoints"]); '
                'std.console.write("|");\n',
                stdout="m=0|c=0|dm=0|dc=0|dd=0|de=0|",
            )
            check(
                "std.thread message handle stale after endpoint drop",
                "import std;\n"
                'let ends = std.thread.Channel(1);\n'
                'let parent = ends[0];\n'
                'let child = ends[1];\n'
                'let msg = std.thread.Message.from({"x": 1}, '
                '{"ch": parent});\n'
                'child.send(msg);\n'
                'let received = parent.recv(0);\n'
                'let handle = received.handles["ch"];\n'
                'parent = null;\n'
                'child = null;\n'
                'ends = null;\n'
                'msg = null;\n'
                'received = null;\n'
                'let ok = true;\n'
                'handle.send(std.thread.Message.from({"y": 3})) on error(e) {\n'
                '  ok = false;\n'
                '  std.error.recover!(null);\n'
                '};\n'
                'std.console.write("stale="); std.console.write(!ok);\n',
                stdout="stale=true",
            )
            auto_cycle_source = (
                "import std;\n"
                'let base = std.thread.debug_counts();\n'
                'let ends = std.thread.Channel(1);\n'
                'let parent = ends[0];\n'
                'let child = ends[1];\n'
                'let msg = std.thread.Message.from({"x": 1}, '
                '{"ch": parent});\n'
                'child.send(msg);\n'
                'parent = null;\n'
                'child = null;\n'
                'ends = null;\n'
                'msg = null;\n'
            )
            for index in range(80):
                auto_cycle_source += f"let z{index} = {index};\n"
            auto_cycle_source += (
                'let after = std.thread.debug_counts();\n'
                'std.console.write("m="); '
                'std.console.write(after["messages"] - base["messages"]); '
                'std.console.write("|");\n'
                'std.console.write("c="); '
                'std.console.write(after["channels"] - base["channels"]); '
                'std.console.write("|");\n'
            )
            check(
                "std.thread automatic handle release",
                auto_cycle_source,
                stdout="m=0|c=0|",
            )

            cow_worker = os.path.join(
                thread_tmp, "thread_cow_worker.ski")
            with open(cow_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    let items = ctx.payload[\"items\"];\n"
                    "    items[0] = 99;\n"
                    "    let body = ctx.payload[\"body\"];\n"
                    "    body[0] = 90;\n"
                    "    let copy = ctx.payload;\n"
                    "    copy[\"x\"] = 42;\n"
                    "    return {\"items\": items[0], "
                    "\"body\": std.bytes.to_string(body), "
                    "\"x\": copy[\"x\"]};\n"
                    "}\n"
                )
            cow_worker_path = cow_worker.replace("\\", "\\\\")
            check(
                "std.thread message cross-thread copy on write",
                "import std;\n"
                'let body = std.bytes.from_string("ab");\n'
                'let items = [1, 2];\n'
                'let msg = std.thread.Message.from('
                '{"x": 1, "items": items, "body": body});\n'
                f'let t = std.thread.spawn_script("{cow_worker_path}", msg);\n'
                'let r = t.join();\n'
                'std.console.write("child="); std.console.write(r["value"]["items"]); std.console.write(":"); '
                'std.console.write(r["value"]["body"]); std.console.write(":"); '
                'std.console.write(r["value"]["x"]);\n'
                'let view = msg.payload;\n'
                'std.console.write("parent="); std.console.write(view["items"][0]); std.console.write(":"); '
                'std.console.write(std.bytes.to_string(view["body"])); std.console.write(":"); '
                'std.console.write(view["x"]);\n',
                stdout_all=["child=99:Zb:42", "parent=1:ab:1"],
            )
            cow_result_worker = os.path.join(
                thread_tmp, "thread_cow_result_worker.ski")
            with open(cow_result_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    let shared = {\"items\": [1, 2], "
                    "\"inner\": {\"v\": 7}};\n"
                    "    ctx.handles[\"signal\"].send("
                    "std.thread.Message.from({\"shared\": shared}));\n"
                    "    return {\"shared\": shared};\n"
                    "}\n"
                )
            cow_result_worker_path = cow_result_worker.replace("\\", "\\\\")
            check(
                "std.thread result copy on write",
                "import std;\n"
                'let ends = std.thread.Channel(1);\n'
                'let msg = std.thread.Message.from({"x": 0}, '
                '{"signal": ends[0]});\n'
                f'let t = std.thread.spawn_script("{cow_result_worker_path}", '
                f'msg);\n'
                'let signal = ends[1].recv();\n'
                'let r = t.join();\n'
                'let out = r["value"]["shared"];\n'
                'out["items"][0] = 99;\n'
                'out["inner"]["v"] = 42;\n'
                'std.console.write("result="); std.console.write(out["items"][0]); std.console.write(":"); '
                'std.console.write(out["inner"]["v"]);\n'
                'std.console.write("signal="); '
                'std.console.write(signal.payload["shared"]["items"][0]); std.console.write(":"); '
                'std.console.write(signal.payload["shared"]["inner"]["v"]);\n',
                stdout_all=["result=99:42", "signal=1:7"],
            )
            check(
                "std.thread select data and timeout",
                "import std;\n"
                'let aends = std.thread.Channel(1);\n'
                'let a = aends[0];\n'
                'let bends = std.thread.Channel(1);\n'
                'let bsend = bends[0];\n'
                'let b = bends[1];\n'
                'bsend.send(std.thread.Message.from({"v": "b"}));\n'
                'let r = std.thread.select([a, b], 1000);\n'
                'std.console.write("index="); std.console.write(r["index"]); std.console.write(":"); '
                'std.console.write(r["value"].payload["v"]);\n'
                'let empty = std.thread.Channel(1)[0];\n'
                'let t = std.thread.select([empty], 10);\n'
                'std.console.write("timeout="); std.console.write(t["timeout"]);\n'
                'empty.close();\n'
                'let c = std.thread.select([empty], 1000);\n'
                'std.console.write("closed="); std.console.write(c["closed"]); std.console.write(":"); '
                'std.console.write(c["index"]);\n',
                stdout_all=["index=1:b", "timeout=true", "closed=true:0"],
            )
            check(
                "std.thread select blocks until send",
                "import std;\n"
                'let pair = std.thread.Channel(1);\n'
                'let signal = pair[0];\n'
                'let signal_wait = pair[1];\n'
                'let empty = std.thread.Channel(1)[0];\n'
                f'let msg = std.thread.Message.from({{"x": 7, '
                f'"fail": false}}, {{"signal": signal}});\n'
                f'let t = std.thread.spawn_script("{spawn_worker_path}", msg);\n'
                'let r = std.thread.select([empty, signal_wait], 1000);\n'
                'std.console.write("index="); std.console.write(r["index"]); std.console.write(":"); '
                'std.console.write(r["value"].payload["x"]);\n'
                't.join();\n',
                stdout_all=["index=1:7"],
            )
            check(
                "std.thread try_broadcast",
                "import std;\n"
                'let x = std.thread.Channel(1);\n'
                'let y = std.thread.Channel(1);\n'
                'let sent = std.thread.try_broadcast([x[1], y[1]], '
                'std.thread.Message.from({"v": 2}));\n'
                'std.console.write("sent="); std.console.write(sent["sent"]);\n'
                'let rx = x[0].try_recv();\n'
                'let ry = y[0].try_recv();\n'
                'std.console.write("x="); std.console.write(rx["value"].payload["v"]);\n'
                'std.console.write("y="); std.console.write(ry["value"].payload["v"]);\n',
                stdout_all=["sent=[0, 1]", "x=2", "y=2"],
            )

            delay_worker = os.path.join(
                thread_tmp, "thread_delay_worker.ski")
            with open(delay_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func main(ctx) {\n"
                    "    std.time.sleep(50);\n"
                    "    ctx.handles[\"signal\"].send("
                    "std.thread.Message.from({\"x\": 9}));\n"
                    "    return {\"ok\": true};\n"
                    "}\n"
                )
            delay_worker_path = delay_worker.replace("\\", "\\\\")
            check(
                "std.thread fiber channel wait",
                "import std;\n"
                "func wait_channel(ch) {\n"
                "    let msg = ch.recv();\n"
                "    return msg.payload[\"x\"];\n"
                "}\n"
                'let ends = std.thread.Channel(1);\n'
                f'let t = std.thread.spawn_script("{delay_worker_path}", '
                f'std.thread.Message.from({{}}, {{"signal": ends[0]}}));\n'
                'let task = launch wait_channel(ends[1]);\n'
                'std.console.write("before|");\n'
                'std.io.flush(std.io.stdout);\n'
                'std.task.sleep(10).wait();\n'
                'std.console.write("after|");\n'
                'std.io.flush(std.io.stdout);\n'
                'std.console.write("value="); std.console.write(task.wait());\n'
                't.join();\n',
                stdout="before|after|value=9",
            )
            check(
                "std.thread fiber select wait",
                "import std;\n"
                "func watch(empty, signal) {\n"
                "    return std.thread.select([empty, signal], 2000);\n"
                "}\n"
                "func wait_timeout(ch) {\n"
                "    return std.thread.select([ch], 10);\n"
                "}\n"
                'let pair = std.thread.Channel(1);\n'
                'let signal = pair[0];\n'
                'let signal_send = pair[1];\n'
                'let empty = std.thread.Channel(1)[0];\n'
                'let task = launch watch(empty, signal);\n'
                'std.task.sleep(10).wait();\n'
                'signal_send.send(std.thread.Message.from({"x": 11}));\n'
                'let r = task.wait();\n'
                'std.console.write("index="); std.console.write(r["index"]); std.console.write(":");\n'
                'std.console.write(r["value"].payload["x"]);\n'
                'let timeout = wait_timeout(empty);\n'
                'std.console.write("timeout="); std.console.write(timeout["timeout"]);\n',
                stdout_all=["index=1:11", "timeout=true"],
            )

            slow_worker = os.path.join(thread_tmp, "thread_pool_slow.ski")
            with open(slow_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(payload) {\n"
                    "    std.time.sleep(200);\n"
                    "    return {\"n\": payload[\"n\"]};\n"
                    "}\n"
                )
            slow_worker_path = slow_worker.replace("\\", "\\\\")
            check(
                "std.thread pool stats and future cancel",
                "import std;\n"
                f'let pool = std.thread.pool(1, "{slow_worker_path}", '
                '{"entry": "handle", "queue": 1});\n'
                'let f = pool.submit({"n": 1});\n'
                'std.console.write("cancel="); std.console.write(f.cancel());\n'
                'std.console.write("cancel2="); std.console.write(f.cancel());\n'
                'let r = f.try_wait();\n'
                'std.console.write("canceled="); std.console.write(r["canceled"]);\n'
                'let s = pool.stats();\n'
                'std.console.write("workers="); std.console.write(s["workers"]); std.console.write(":"); '
                'std.console.write("alive="); std.console.write(s["alive"]);\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout_all=["cancel=true", "cancel2=false", "canceled=true",
                            "workers=1:alive=1"],
            )
            cancel_worker = os.path.join(
                thread_tmp, "thread_pool_cancel_worker.ski")
            with open(cancel_worker, "w", encoding="utf-8") as handle:
                handle.write(
                    "import std;\n"
                    "func handle(payload) {\n"
                    "    std.time.sleep(300);\n"
                    "    std.fs.write_text(payload[\"path\"], "
                    "str(payload[\"n\"]), {\"encoding\": \"utf-8\"});\n"
                    "    return {\"n\": payload[\"n\"]};\n"
                    "}\n"
                )
            cancel_worker_path = cancel_worker.replace("\\", "\\\\")
            cancel_paths = [
                os.path.join(thread_tmp, f"thread_cancel_{index}.txt")
                for index in range(1, 4)
            ]
            check(
                "std.thread future cancel skips queued job",
                "import std;\n"
                f'let pool = std.thread.pool(1, '
                f'"{cancel_worker_path}", '
                '{"entry": "handle", "queue": 8});\n'
                f'let f1 = pool.submit({{"n": 1, "path": '
                f"{ski_string(cancel_paths[0])}}});\n"
                f'let f2 = pool.submit({{"n": 2, "path": '
                f"{ski_string(cancel_paths[1])}}});\n"
                'std.console.write("cancel=" + str(f2.cancel()) + "|");\n'
                'let r1 = f1.wait();\n'
                'std.console.write("r1=" + str(r1["value"]["n"]) + "|");\n'
                f'let f3 = pool.submit({{"n": 3, "path": '
                f"{ski_string(cancel_paths[2])}}});\n"
                'let r3 = f3.wait();\n'
                'std.console.write("r3=" + str(r3["value"]["n"]) + "|");\n'
                f'std.console.write("p1=" + str(std.fs.exists('
                f"{ski_string(cancel_paths[0])})) + \"|\");\n"
                f'std.console.write("p2=" + str(std.fs.exists('
                f"{ski_string(cancel_paths[1])})) + \"|\");\n"
                f'std.console.write("p3=" + str(std.fs.exists('
                f"{ski_string(cancel_paths[2])})) + \"|\");\n"
                'pool.close();\n'
                'pool.join();\n',
                stdout_all=["cancel=true|", "r1=1|", "r3=3|",
                            "p1=true|", "p2=false|", "p3=true|"],
            )
            check(
                "std.thread pool submit timeout",
                "import std;\n"
                f'let pool = std.thread.pool(1, "{slow_worker_path}", '
                '{"entry": "handle", "queue": 1});\n'
                'let f1 = pool.submit({"n": 1});\n'
                'let f2 = pool.submit({"n": 2});\n'
                'let f3 = pool.submit({"n": 3}, 10);\n',
                stderr="thread.timeout",
            )
            check(
                "std.thread pool worker vm",
                "import std;\n"
                f'let pool = std.thread.pool(2, "{slow_worker_path}", '
                '{"entry": "handle", "worker_vm": true});\n'
                'let f = pool.submit({"n": 21});\n'
                'let r = f.wait();\n'
                'std.console.write("ok="); std.console.write(r["ok"]); std.console.write(":"); '
                'std.console.write(r["value"]["n"]);\n'
                'let s = pool.stats();\n'
                'std.console.write("alive="); std.console.write(s["alive"]);\n'
                'pool.close();\n'
                'pool.join();\n',
                stdout_all=["ok=true:21", "alive=2"],
            )
            check(
                "std.thread fiber future wake latency",
                "import std;\n"
                "func run(pool) {\n"
                "    let t0 = std.time.monotonic_ms();\n"
                "    for (let i = 0; i < 100; i = i + 1) {\n"
                '        let r = pool.submit({"n": i}).wait();\n'
                "    }\n"
                "    return std.time.monotonic_ms() - t0;\n"
                "}\n"
                f'let pool = std.thread.pool(1, "{thread_worker_path}");\n'
                "let elapsed = run(pool);\n"
                'std.console.write("elapsed="); std.console.write(elapsed); std.console.write("|");\n'
                'std.console.write("under="); std.console.write(elapsed < 900); std.console.write("|");\n'
                "pool.close();\n"
                "pool.join();\n",
                stdout="under=true|",
            )

            if FFI_SHIM:
                manifest = os.path.join(thread_tmp, "shim_throw.ffi.json")
                with open(manifest, "w", encoding="utf-8") as handle:
                    handle.write(
                        '{"ffi": 1, "types": {}, "functions": '
                        '{"shim_throw": {"result": "void", "args": []}}}\n'
                    )
                crash_worker = os.path.join(
                    thread_tmp, "thread_pool_crash.ski")
                with open(crash_worker, "w", encoding="utf-8") as handle:
                    handle.write(
                        "import std;\n"
                        f"let lib = std.ffi.open({ski_string(os.path.abspath(FFI_SHIM))}, "
                        f"{ski_string(manifest)});\n"
                        "func main(payload) {\n"
                        "    if (payload[\"crash\"]) {\n"
                        "        std.ffi.call(lib, \"shim_throw\", []);\n"
                        "    }\n"
                        "    return {\"n\": payload[\"n\"] * 2};\n"
                        "}\n"
                    )
                crash_worker_path = crash_worker.replace("\\", "\\\\")
                check(
                    "std.thread pool worker crash restart",
                    "import std;\n"
                    f'let pool = std.thread.pool(1, "{crash_worker_path}", '
                    '{"entry": "main", "restart_limit": 1});\n'
                    'let r1 = pool.submit({"n": 3, "crash": false}).wait();\n'
                    'let r2 = pool.submit({"n": 4, "crash": true}).wait();\n'
                    'let r3 = pool.submit({"n": 5, "crash": false}).wait();\n'
                    'std.console.write("r1="); std.console.write(r1["ok"]); std.console.write(":"); '
                    'std.console.write(r1["value"]["n"]);\n'
                    'std.console.write("r2="); std.console.write(r2["ok"]); std.console.write(":"); '
                    'std.console.write(std.error.kind(r2["error"]));\n'
                    'std.console.write("r3="); std.console.write(r3["ok"]); std.console.write(":"); '
                    'std.console.write(r3["value"]["n"]);\n'
                    'let s = pool.stats();\n'
                    'std.console.write("alive="); std.console.write(s["alive"]); std.console.write(":"); '
                    'std.console.write("dead="); std.console.write(s["dead"]); std.console.write(":"); '
                    'std.console.write("restarts="); std.console.write(s["restarts"]); std.console.write(":"); '
                    'std.console.write("ready="); std.console.write(s["ready"]);\n'
                    'pool.close();\n'
                    'pool.join();\n',
                    stdout_all=["r1=true:6", "r2=false:thread.worker_crashed",
                                "r3=true:10",
                                "alive=1:dead=0:restarts=1:ready=1"],
                )
                check(
                    "std.thread pool worker crash no restart",
                    "import std;\n"
                    f'let pool = std.thread.pool(1, "{crash_worker_path}", '
                    '{"entry": "main", "restart_limit": 0});\n'
                    'let r = pool.submit({"n": 4, "crash": true}).wait();\n'
                    'std.console.write("r="); std.console.write(r["ok"]); std.console.write(":"); '
                    'std.console.write(std.error.kind(r["error"]));\n'
                    'let f = pool.submit({"n": 5, "crash": false});\n',
                    stdout="r=false:thread.worker_crashed",
                    stderr="thread.pool_failed",
                )

    probe = run('import std;\nstd.compress.gzip(std.bytes.from_string("x"))\n')
    if "zlib support is disabled" not in probe.stderr:
        check(
            "std compress roundtrips",
            "import std;\n"
            'let b = std.bytes.from_string("hello hello hello");\n'
            'std.console.write(std.bytes.hex(std.bytes.slice(std.compress.gzip(b), 0, 2)));\n'
            'std.console.write(std.bytes.to_string(std.compress.gunzip('
            'std.compress.gzip(b))));\n'
            'std.console.write(std.bytes.to_string(std.compress.unzlib('
            'std.compress.zlib(b))));\n'
            'std.console.write(std.bytes.to_string(std.compress.inflate('
            'std.compress.deflate(b))));\n',
            stdout_all=["1f8b", "hello hello hello", "hello hello hello",
                        "hello hello hello"],
        )


def check_source_encoding():
    """Verify BOM handling and --encoding for source files."""
    script = 'import std;\nstd.console.write("你好");\n'
    cases = [
        ("utf8", script.encode("utf-8"), ()),
        ("utf8 bom", b"\xef\xbb\xbf" + script.encode("utf-8"), ()),
        ("utf16le bom", b"\xff\xfe" + script.encode("utf-16le"), ()),
        ("utf16be bom", b"\xfe\xff" + script.encode("utf-16be"), ()),
        ("utf32le bom", b"\xff\xfe\x00\x00" + script.encode("utf-32le"), ()),
        ("utf32be bom", b"\x00\x00\xfe\xff" + script.encode("utf-32be"), ()),
        ("gbk explicit", script.encode("gbk"), ("--encoding", "gbk")),
        ("utf16le explicit", script.encode("utf-16le"),
         ("--encoding", "utf-16le")),
        ("utf16 explicit with bom",
         b"\xff\xfe" + script.encode("utf-16le"),
         ("--encoding", "utf-16")),
    ]
    for name, data, args in cases:
        with tempfile.NamedTemporaryFile(delete=False) as handle:
            handle.write(data)
            path = handle.name
        try:
            proc = subprocess.run(
                [BIN, *args, path],
                text=True,
                encoding="utf-8",
                capture_output=True,
                timeout=10,
            )
        finally:
            os.unlink(path)
        assert proc.returncode == 0, (name, proc.stderr)
        assert "你好" in proc.stdout, (name, proc.stdout, proc.stderr)

    with tempfile.NamedTemporaryFile(delete=False) as handle:
        handle.write(b'\xef\xbb\xbf' + script.encode("gbk"))
        path = handle.name
    try:
        proc = subprocess.run(
            [BIN, "--encoding", "gbk", path],
            text=True,
            encoding="utf-8",
            capture_output=True,
            timeout=10,
        )
    finally:
        os.unlink(path)
    assert proc.returncode == 2, proc.returncode
    assert "BOM" in proc.stderr and "gbk" in proc.stderr, proc.stderr

    with tempfile.NamedTemporaryFile(delete=False) as handle:
        handle.write(b"let a\x80b = 1;\n")
        path = handle.name
    try:
        proc = subprocess.run(
            [BIN, path],
            text=True,
            encoding="utf-8",
            errors="replace",
            capture_output=True,
            timeout=10,
        )
    finally:
        os.unlink(path)
    assert proc.returncode == 1, proc.returncode
    assert "invalid UTF-8 byte" in proc.stderr, proc.stderr
    assert "--encoding" in proc.stderr, proc.stderr

    with tempfile.TemporaryDirectory() as tmp:
        app = os.path.join(tmp, "app")
        os.makedirs(app)
        with open(os.path.join(app, "pkg.ski"), "wb") as handle:
            handle.write('package pkg { export let value = "包"; }\n'
                         .encode("gbk"))
        main_path = os.path.join(app, "main.ski")
        with open(main_path, "wb") as handle:
            handle.write('import std;\nimport pkg;\nstd.console.write(pkg.value);\n'
                         .encode("gbk"))
        proc = subprocess.run(
            [BIN, "--encoding", "gbk", main_path],
            text=True,
            encoding="utf-8",
            capture_output=True,
            timeout=10,
        )
        assert proc.returncode == 0, proc.stderr
        assert "包" in proc.stdout, (proc.stdout, proc.stderr)

__all__ = [
    "BIN",
    "FFI_SHIM",
    "NATIVE_MODULE",
    "ski_string",
    "run",
    "run_file",
    "run_ski",
    "run_ski_path",
    "check",
    "ws_recv_exact",
    "ws_read_frame",
    "ws_write_frame",
    "ws_accept_key",
    "check_interactive_continuation",
    "check_encoding_two_byte_tables",
    "check_unicode_normalization_samples",
    "check_extended_stdlib",
    "check_source_encoding",
    "base64",
    "hashlib",
    "os",
    "random",
    "signal",
    "subprocess",
    "sys",
    "tempfile",
    "time",
    "unicodedata",
]
