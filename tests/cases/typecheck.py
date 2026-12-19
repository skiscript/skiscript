#!/usr/bin/env python3
"""Static container generics: list[int], dict[K,V], set[T], deque[T], heap[T]."""

import os
import tempfile

from harness import *  # noqa: F401,F403


WARN_ENV = dict(os.environ, SKI_TYPECHECK="warn")
LOOSE_ENV = dict(os.environ, SKI_TYPECHECK="loose")
STRICT_ENV = dict(os.environ, SKI_TYPECHECK="strict")
OFF_ENV = dict(os.environ, SKI_TYPECHECK="off")


def run_cases():
    check("generic list initialization and insert",
          "let xs: list[int] = [1, 2];\n"
          "xs[0] = 3;\n"
          "xs += [4];\n"
          "std.console.write_line(xs);\n",
          stdout_all=["[3, 2, 4]"])

    check("generic list literal element error",
          'let xs: list[int] = [1, "a"];\n',
          stderr="type error: expected int, got string")

    check("generic list index insert error",
          'let xs: list[int] = [1];\n'
          'xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("scalar store rejects impossible conversion",
          'let x: int = "0";\n',
          stderr="type error: expected int, got string")

    check("scalar assignment rejects impossible conversion",
          "let x: int = 1;\n"
          'x = "0";\n',
          stderr="type error: expected int, got string")

    check("generic list append error",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          'xs = std.list.append(xs, "a");\n',
          stderr="type error: expected int, got string")

    check("generic list concat error",
          'let xs: list[int] = [1];\n'
          'xs = xs + ["a"];\n',
          stderr="type error: expected int, got string")

    check("compound assignment widens untyped target",
          "let x = 1;\n"
          "x += 2.5;\n"
          "std.console.write_line(x);\n",
          stdout_all=["3.5"])

    check("compound list accepts tuple",
          "let xs: list[int] = [1];\n"
          "xs += (2, 3);\n"
          "std.console.write_line(xs);\n",
          stdout_all=["[1, 2, 3]"])

    check("compound int rejects float result",
          "let x: int = 1;\n"
          "x += 2.5;\n",
          stderr="type error: expected int, got float")

    check("real vector does not implicitly mix with complex vector",
          "import std;\n"
          "import std.linalg;\n"
          "import {Vector, ComplexVector} from std.linalg;\n"
          "let rv = linalg.vector([1.0, 2.0]);\n"
          "let cv = linalg.complex_vector([1.0, 2.0], [3.0, 4.0]);\n"
          "let mixed = rv + cv;\n",
          stderr="type error: expected Vector, got ComplexVector")

    check("real matrix does not implicitly mix with complex matrix",
          "import std;\n"
          "import std.linalg;\n"
          "import {Matrix, ComplexMatrix} from std.linalg;\n"
          "let rm = Matrix.new([[1.0]]);\n"
          "let cm = ComplexMatrix.new(Matrix.new([[1.0]]));\n"
          "let mixed = rm + cm;\n",
          stderr="type error: expected Matrix, got ComplexMatrix")

    check("compound bitwise rejects float",
          "let f: float = 1.0;\n"
          "f &= 1;\n",
          stderr="type error: bitwise operator expects ints, got float and int")

    check("compound string rejects multiplication",
          'let s: string = "a";\n'
          "s *= 2;\n",
          stderr="type error: cannot use * on string and int")

    check("compound list rejects subtraction",
          "let xs: list[int] = [1];\n"
          "xs -= [1];\n",
          stderr="type error: cannot use - on list[int] and list[int]")

    check("compound pair result arity",
          "let p: pair[int, int] = (1, 2);\n"
          "p += (3, 4);\n",
          stderr="type error: expected pair[int, int], "
                 "got tuple[int, int, int, int]")

    check("typed let constructs from another type",
          "struct Tag {\n"
          "  text: string;\n"
          "  func new(value: int | string) { return Tag { text: str(value) }; }\n"
          "}\n"
          "let a: Tag = 1;\n"
          "std.console.write_line(a.text);\n"
          "a = \"hello\";\n"
          "std.console.write_line(a.text);\n"
          "let u: int | string = \"u\";\n"
          "let b: Tag = u;\n"
          "std.console.write_line(b.text);\n",
          stdout_all=["1", "hello", "u"])

    check("untyped let infers rhs type without construction",
          "struct Tag {\n"
          "  text: string;\n"
          "  func new(value: int) { return Tag { text: str(value) }; }\n"
          "}\n"
          "let a = 1;\n"
          "std.console.write_line(str(a + 1));\n",
          stdout="2")

    check("typed let rejects non-constructible source",
          "struct Tag {\n"
          "  text: string;\n"
          "  func new(value: int | string) { return Tag { text: str(value) }; }\n"
          "}\n"
          "let a: Tag = true;\n",
          stderr="type error: expected Tag, got bool")

    check("field assignment constructs from another type",
          "struct Tag {\n"
          "  text: string;\n"
          "  func new(value: int | string) { return Tag { text: str(value) }; }\n"
          "}\n"
          "struct Box { tag: Tag; }\n"
          "let b = Box { tag: 1 };\n"
          "b.tag = \"changed\";\n"
          "std.console.write_line(b.tag.text);\n",
          stdout="changed")

    check("compound assignment result constructs target type",
          "struct Op {}\n"
          "struct Wrap {\n"
          "  value: int;\n"
          "  func new(value: int) { return Wrap { value: value }; }\n"
          "  func op_add(self, rhs: Op): int { return 7; }\n"
          "}\n"
          "let w: Wrap = 0;\n"
          "w += Op {};\n"
          "std.console.write_line(str(w.value));\n",
          stdout="7")

    check("compound assignment on user struct with op method",
          "struct Num {\n"
          "  value: int;\n"
          "  func op_add(self, rhs: Num): Num { return Num { value: self.value + rhs.value }; }\n"
          "  func op_sub(self, rhs: Num): Num { return Num { value: self.value - rhs.value }; }\n"
          "  func op_mul(self, rhs: Num): Num { return Num { value: self.value * rhs.value }; }\n"
          "  func op_div(self, rhs: Num): Num { return Num { value: self.value / rhs.value }; }\n"
          "  func op_mod(self, rhs: Num): Num { return Num { value: self.value % rhs.value }; }\n"
          "}\n"
          "let n: Num = Num { value: 10 };\n"
          "n += Num { value: 5 };\n"
          "n -= Num { value: 3 };\n"
          "n *= Num { value: 2 };\n"
          "n /= Num { value: 4 };\n"
          "n %= Num { value: 4 };\n"
          "std.console.write_line(str(n.value));\n",
          stdout="2")

    check("compound tuple result arity",
          "let t: tuple[int, int, int] = (1, 2, 3);\n"
          "t += (4, 5);\n",
          stderr="type error: expected tuple[int, int, int], "
                 "got tuple[int, int, int, int, int]")

    check("generic dict initialization and insert",
          "let d: dict[int, int] = {1: 2};\n"
          "d[3] = 4;\n"
          "std.console.write_line(d);\n",
          stdout_all=["{1: 2, 3: 4}"])

    check("generic dict float keys",
          "let d: dict[float, int] = {1.5: 1};\n"
          "d[2.5] = 2;\n"
          "std.console.write_line(d[1.5]);\nstd.console.write_line(d[2.5]);\n",
          stdout_all=["1", "2"])

    check("generic dict key error",
          'let d: dict[int, int] = {1: 2};\n'
          'd["a"] = 3;\n',
          stderr="type error: expected int, got string")

    check("generic dict value error",
          'let d: dict[int, int] = {1: 2};\n'
          'd[1] = "a";\n',
          stderr="type error: expected int, got string")

    check("generic set initialization error",
          "import std;\n"
          'let s: set[int] = std.set.from_list([1, "a"]);\n',
          stderr="type error: expected int, got string")

    check("generic set add error",
          "import std;\n"
          "let s: set[int] = std.set.from_list([1]);\n"
          's = std.set.add(s, "a");\n',
          stderr="type error: expected int, got string")

    check("dict key contract mutable struct",
          "struct Bad { xs: list[int]; }\n"
          "let d: dict[Bad, int] = {};\n",
          stderr="type error: dict key type Bad is not hashable")

    check("set element contract mutable struct",
          "import std;\n"
          "struct Bad { xs: list[int]; }\n"
          "let s: set[Bad] = std.set.new();\n",
          stderr="type error: set element type Bad is not hashable")

    check("nested dict key contract",
          "struct Bad { xs: list[int]; }\n"
          "let xs: list[dict[Bad, int]] = [];\n",
          stderr="type error: dict key type Bad is not hashable")

    check("dict key contract custom hash",
          "import std;\n"
          "import std.dict_key;\n"
          "struct User { id: int; cache: list[int]; }\n"
          "impl User { func dict_hash(self): int { return self.id; } }\n"
          "let d: dict[User, int] = {};\n"
          "std.console.write_line((d).length());\n",
          stdout="0", not_stderr="type warning")

    check("set element contract custom hash",
          "import std;\n"
          "import std.dict_key;\n"
          "struct User { id: int; cache: list[int]; }\n"
          "impl User { func dict_hash(self): int { return self.id; } }\n"
          "let s: set[User] = std.set.from_list([]);\n"
          "std.console.write_line(std.set.size(s));\n",
          stdout="0", not_stderr="type warning")

    check("key_eq without dict_hash keeps structural key",
          "import std;\n"
          "struct User { id: int; }\n"
          "impl User { func key_eq(self, other): bool "
          "{ return self.id == other.id; } }\n"
          "let d: dict[User, int] = {};\n"
          "std.console.write_line((d).length());\n",
          stdout="0", not_stderr="type warning")

    check("dict hash impl must precede use",
          "struct User { xs: list[int]; }\n"
          "let d: dict[User, int] = {};\n"
          "impl User { func dict_hash(self): int { return 1; } }\n",
          stderr="type error: dict key type User is not hashable")

    check("dict key contract invalid hash return",
          "import std;\n"
          "struct User { id: int; }\n"
          "impl User { func dict_hash(self) { return \"x\"; } }\n"
          "let d: dict[User, int] = {};\n",
          stderr="type error: dict key type User is not hashable")

    check("dict key contract invalid key_eq return",
          "import std;\n"
          "struct User { id: int; }\n"
          "impl User { func dict_hash(self): int { return self.id; } }\n"
          "impl User { func key_eq(self, other) { return 1; } }\n"
          "let d: dict[User, int] = {};\n",
          stderr="type error: dict key type User is not hashable")

    check("type name is not a value",
          "let f = int;\n",
          stderr="type error: type int is not a value; call it as int(...)")

    check("conversion call still works",
          "import std;\nstd.console.write_line(str(int(1.4)));\n",
          stdout_all=["1"])

    check("type name cannot be passed as a function",
          'import std;\n'
          'std.console.write_line(str(std.list.map(["1"], int)));\n',
          stderr="type int is not a value")

    check("user binding shadows a conversion name",
          "import std;\n"
          "let list = [1, 2];\n"
          "std.console.write_line(str(list[0]));\n",
          stdout_all=["1"])

    check("ref is a type modifier",
          "let f = ref;\n",
          stderr="type error: ref is a type modifier; use ref(value)")

    check("weak requires a ref",
          "weak(1);\n",
          stderr="type error: weak expects a ref value, got int")

    check("weak is a type modifier",
          "let f = weak;\n",
          stderr="type error: weak is a type modifier")

    check("struct type name is not a value",
          "struct Point { x: int; }\n"
          "let f = Point;\n",
          stderr="type error: type Point is not a value; "
                 "use Point.new(...) or Point { ... }")

    check("enum type name is not a value",
          "enum Event { A; }\n"
          "let f = Event;\n",
          stderr="type error: type Event is not a value; "
                 "use Event.Variant { ... }")

    check("struct constructor call still works",
          "import std;\n"
          "struct Point {\n"
          "  x: int;\n"
          "  func new(x: int) { return Point { x: x }; }\n"
          "}\n"
          "std.console.write_line(str(Point(1).x));\n",
          stdout_all=["1"])

    check("value shadows a type name",
          "import std;\n"
          "struct Point { x: int; }\n"
          "let Point = [1, 2];\n"
          "std.console.write_line(str(Point[0]));\n",
          stdout_all=["1"])

    check("type-name call without constructor",
          "struct NoCtor { x: int; }\n"
          "let bad = NoCtor(1);\n",
          stderr="type NoCtor has no constructor")

    check("operator mismatch reports operator-level error",
          "import std;\nimport std.linalg;\n"
          "import {Matrix, Vector} from std.linalg;\n"
          "let m = Matrix.new([[1.0]]);\n"
          "let v = Vector.new([1.0]);\n"
          "let r = m - v;\n",
          stderr="operator - is not defined for Matrix and Vector")

    check("scalar left reports missing reverse method",
          "import std;\nimport std.linalg;\n"
          "import {Matrix} from std.linalg;\n"
          "let m = Matrix.new([[1.0]]);\n"
          "let r = 2 - m;\n",
          stderr="Matrix does not implement op_rsub")

    check("assignment mismatch is a type error at the target",
          "import std;\nimport std.complex;\n"
          "let x: int = 1 + complex.new(1, 2);\n",
          stderr="type error: expected int, got Complex")

    check("any to union warns by default",
          "let v: any = 1.5;\n"
          "let x: union[int, string] = v;\n",
          stderr="type warning: implicit any assigned to union[int, string]")

    check("any to union requires explicit as in strict mode",
          "let v: any = 1.5;\n"
          "let x: union[int, string] = v;\n",
          stderr="type error: implicit any assigned to union[int, string]",
          env=STRICT_ENV)

    check("any to union with as passes in strict mode",
          'let v: any = "x";\n'
          "let x: union[int, string] = v as union[int, string];\n"
          "std.console.write_line(x);\n",
          stdout_all=["x"],
          env=STRICT_ENV)

    check("as does not bypass the runtime union check",
          "let v: any = 1.5;\n"
          "let x: union[int, string] = v as union[int, string];\n",
          stderr="expects union[int, string], got float",
          env=STRICT_ENV)

    check("any to intersection requires explicit as in strict mode",
          "struct A { x: int; }\n"
          "struct B { y: int; }\n"
          "let v: any = A { x: 1 };\n"
          "let x: A & B = v;\n",
          stderr="type error: implicit any assigned to",
          env=STRICT_ENV)

    check("generic struct union constraint",
          "struct Box[T int | string] { value: T; }\n"
          "let b = Box[bool] { value: true };\n",
          stderr="type error: type argument bool does not satisfy generic constraint for Box")

    check("generic struct hashable constraint",
          "struct Box[T Hashable] { value: T; }\n"
          "let b = Box[list[int]] { value: [1] };\n",
          stderr="type error: type argument list[int] does not satisfy generic constraint for Box")

    check("generic struct protocol constraint",
          "proto Drawable { func draw(self); }\n"
          "struct D { func draw(self) { } }\n"
          "struct Box[T Drawable] { value: T; }\n"
          "let b = Box[int] { value: 1 };\n",
          stderr="type error: type argument int does not satisfy generic constraint for Box")

    check("generic function union constraint",
          "func pick[T int | string](x: T): T { return x; }\n"
          "let b = pick(true);\n",
          stderr="type error: type argument bool does not satisfy generic constraint for pick")

    check("generic function explicit constraint",
          "func pick[T int | string](x: T): T { return x; }\n"
          "let b = pick[bool](true);\n",
          stderr="type error: type argument bool does not satisfy generic constraint for pick")

    check("generic function Indexable constraint",
          "import std;\nimport {Indexable} from std.ops;\n"
          "func first[T Indexable[int, int]](x: T): int {\n"
          "  return x[0];\n}\n"
          "let b = first(1);\n",
          stderr="type error: type argument int does not satisfy generic constraint for first")

    check("generic value parameter rejects ref",
          "struct S { v: int; }\n"
          "func need[T Hashable](x: T): T { return x; }\n"
          "need(ref(S { v: 1 }));\n",
          stderr="type argument ref S does not satisfy generic constraint for need")

    check("generic any parameter accepts ref",
          "struct S { v: int; }\n"
          "func keep[T any](x: T): T { return x; }\n"
          "let r = ref(S { v: 1 });\n"
          "let kept = keep(r);\n"
          "std.console.write_line(str(kept.v));\n",
          stdout="1")

    check("ref constraint checks the target protocol",
          "struct S { v: int; }\n"
          "func need[T Hashable | ref Hashable](x: T): T { return x; }\n"
          "let good = ref(S { v: 1 });\n"
          "need(good);\n"
          "let bad = ref([1, 2]);\n"
          "need(bad);\n",
          stderr="type argument ref list[int] does not satisfy generic constraint for need")

    check("explicit ref type argument needs a ref-capable constraint",
          "struct Box[T T | ref T] { value: T; }\n"
          "struct Plain[T any] { value: T; }\n"
          "struct Strict[T Hashable] { value: T; }\n"
          "let r = ref(1);\n"
          "let a: Box[ref int] = Box { value: r };\n"
          "let b: Plain[ref int] = Plain { value: r };\n"
          "let c: Strict[ref int] = Strict { value: r };\n",
          stderr="type argument ref int does not satisfy generic constraint for Strict")

    check("generic constrained index result is checked",
          "import {Indexable} from std.ops;\n"
          "struct Box {\n"
          "  items: list[int];\n"
          "  func at(self, i: int): int { return self.items[i]; }\n"
          "  func length(self): int { return (self.items).length(); }\n"
          "}\n"
          "func first_bool[T Indexable[int, bool]](x: T): int {\n"
          "  return x[0];\n"
          "}\n"
          "first_bool(Box { items: [1] });\n",
          stderr="type error: expected int, got bool")

    check("struct bracket index requires at",
          "struct Point { x: int; }\n"
          "let p = Point { x: 1 };\n"
          "p[\"x\"];\n",
          stderr="type error: type Point is not indexable; implement at / Indexable")

    check("enum bracket index requires at",
          "enum E { A { x: int; } }\n"
          "let e = E.A { x: 1 };\n"
          "e[\"x\"];\n",
          stderr="type error: type E is not indexable; implement at / Indexable")

    check("struct bracket field write requires set_at",
          "struct Point { x: int; }\n"
          "let p: Point = Point { x: 1 };\n"
          "p[\"x\"] = 2;\n",
          stderr="type error: type Point is not indexable; implement at / Indexable")

    check("string slice is not assignable",
          "let s: string = \"abc\";\n"
          "s[0:1] = \"x\";\n",
          stderr="type error: string slice is not assignable")

    check("slice bound must be an integer",
          "let xs = [1, 2];\n"
          "xs[\"a\":1];\n",
          stderr="type error: slice start must be an integer or null, got string")

    check("list slice assignment checks the value type",
          "let xs: list[int] = [1, 2];\n"
          "xs[0:1] = [\"a\"];\n",
          stderr="type error: expected int, got string")

    check("empty container literal takes the target type",
          "let xs: list[int] = [];\n"
          "let d: dict[string, int] = {};\n"
          "func takes(x: list[int]) { }\n"
          "takes([]);\n"
          "func gives(): list[int] { return []; }\n"
          "gives();\n",
          not_stderr="implicit any")

    check("heterogeneous literal infers a union",
          "let xs: list[int | string] = [1, \"a\"];\n",
          not_stderr="type error")

    check("heterogeneous literal rejects a wrong target",
          "let xs: list[bool] = [1, \"a\"];\n",
          stderr="type error")

    check("intersection parameter rejects missing proto",
          "proto A { func a(self); }\n"
          "proto B { func b(self); }\n"
          "struct OnlyA { func a(self) { } }\n"
          "func take(x: A & B) { }\n"
          "take(OnlyA {});\n",
          stderr="type error: expected A & B, got OnlyA")

    check("intersection with concrete type mismatch",
          "let x: int & string = 1;\n",
          stderr="type error: expected int & string, got int")

    check("intersection in union accepts either branch",
          "proto A { func a(self); }\n"
          "proto B { func b(self); }\n"
          "struct Both { func a(self) { } func b(self) { } }\n"
          "func take(x: union[A & B, int]) { }\n"
          "take(1);\n"
          "take(Both {});\n")

    check("intersection and binds tighter than or",
          "proto A { func a(self); }\n"
          "proto B { func b(self); }\n"
          "func take(x: int | A & B) { }\n"
          "take(1);\n")

    check("intersection return type",
          "proto A { func a(self); }\n"
          "proto B { func b(self); }\n"
          "struct Both { func a(self) { } func b(self) { } }\n"
          "func make(): A & B { return Both {}; }\n"
          "let v = make();\n")

    check("explicit generic parse error keeps bracket position",
           "func identity[T any](x: T): T { return x; }\n"
           "let y = identity[int + string](1);\n",
           stderr="2:17: type error: expected ',' or end of type list")

    check("explicit generic call with pipe union argument",
           "func identity[T any](x: T): T { return x; }\n"
           "let y = identity[int | string](1);\n"
           "std.console.write_line(str(y));\n",
           stdout="1", not_stderr="type warning")

    check("explicit generic call with intersection argument",
          "func identity[T any](x: T): T { return x; }\n"
          "std.console.write_line(str(identity[int & int](1)));\n",
          stdout="1")

    check("callable constraint rejects ref to non-callable",
          "func need[T Callable](x: T): T { return x; }\n"
          "let r = ref(1);\n"
          "need(r);\n",
          stderr="type argument ref int does not satisfy generic constraint")

    check("multiline explicit generic call",
           "func identity[T any](x: T): T { return x; }\n"
           "let y = identity[\n"
           "  int\n"
           "](3);\n"
           "std.console.write_line(str(y));\n",
           stdout="3")

    check("multiline explicit generic function value",
           "func identity[T any](x: T): T { return x; }\n"
           "let g = identity[\n"
           "  int\n"
           "];\n"
           "std.console.write_line(str(g(4)));\n",
           stdout="4")

    check("multiline explicit generic struct literal",
           "struct Box[T any] { value: T; }\n"
           "let b = Box[\n"
           "  int\n"
           "] { value: 5 };\n"
           "std.console.write_line(str(b.value));\n",
           stdout="5")

    check("generic mixed proto and type constraint",
          "proto Drawable { func draw(self); }\n"
          "struct Box[T int | Drawable] { value: T; }\n"
          "let b = Box[bool] { value: true };\n",
          stderr="type error: type argument bool does not satisfy generic constraint for Box")

    check("generic union type argument constraint",
          "struct Box[T int | string] { value: T; }\n"
          "let b = Box[union[int, bool]] { value: true };\n",
          stderr="type error: type argument union[int, bool] does not satisfy generic constraint for Box")

    check("generic any argument is a wildcard",
          "struct Box[T any] { value: T; }\n"
          "let a: Box[int] = Box { value: 1 };\n"
          "let b: Box[any] = a;\n"
          "std.console.write_line(str(b.value));\n",
          stdout="1")

    check("generic arguments follow compatibility",
          "struct Box[T any] { value: T; }\n"
          "let a: Box[int] = Box { value: 1 };\n"
          "let b: Box[union[int, string]] = a;\n"
          "std.console.write_line(str(b.value));\n",
          stdout="1")

    check("protocol is not a type argument",
          "proto Drawable { func draw(self); }\n"
          "struct Box[T any] { value: T; }\n"
          "let b: Box[Drawable] = Box { value: 1 };\n",
          stderr="type error: proto Drawable cannot be used as a type argument")

    check("generic protocol constraint",
          "proto Keyed[K any] { func key(self): K; }\n"
          "struct NoKey { }\n"
          "func need[T Keyed](x: T): T { return x; }\n"
          "let a = need(NoKey {});\n",
          stderr="type error: type argument NoKey does not satisfy generic constraint for need")

    check("generic protocol type parameter consistency",
          "proto PairKeyed[K any] {\n"
          "  func first(self): K;\n"
          "  func second(self): K;\n"
          "}\n"
          "struct Bad {\n"
          "  func first(self): int { return 1; }\n"
          "  func second(self): string { return \"x\"; }\n"
          "}\n"
          "func need[T PairKeyed](x: T): T { return x; }\n"
          "let a = need(Bad {});\n",
          stderr="type error: type argument Bad does not satisfy generic constraint for need")

    check("generic protocol explicit type argument",
          "proto Keyed[K any] { func key(self): K; }\n"
          "struct StringKey { func key(self): string { return \"a\"; } }\n"
          "func need[T Keyed[int]](x: T): T { return x; }\n"
          "let a = need(StringKey {});\n",
          stderr="type error: type argument StringKey does not satisfy generic constraint for need")

    check("generic protocol self-referential rhs mismatch",
          "proto Add[R any, O any] { func op_add(self, rhs: R): O; }\n"
          "struct BadRhs { func op_add(self, rhs: int): BadRhs { return self; } }\n"
          "func add[T Add[T, T]](x: T, y: T): T { return x.op_add(y); }\n"
          "add(BadRhs {}, BadRhs {});\n",
          stderr="type error: type argument BadRhs does not satisfy generic constraint for add")

    check("generic protocol self-referential result mismatch",
          "proto Add[R any, O any] { func op_add(self, rhs: R): O; }\n"
          "struct BadOut { func op_add(self, rhs: BadOut): int { return 1; } }\n"
          "func add[T Add[T, T]](x: T, y: T): T { return x.op_add(y); }\n"
          "add(BadOut {}, BadOut {});\n",
          stderr="type error: type argument BadOut does not satisfy generic constraint for add")

    check("generic struct self-referential constraint mismatch",
          "proto Add[R any, O any] { func op_add(self, rhs: R): O; }\n"
          "struct BadRhs { func op_add(self, rhs: int): BadRhs { return self; } }\n"
          "struct AddBox[T Add[T, T]] { value: T; }\n"
          "let b = AddBox[BadRhs] { value: BadRhs {} };\n",
          stderr="type error: type argument BadRhs does not satisfy generic constraint for AddBox")

    check("generic default self-referential constraint mismatch",
          "proto Add[R any, O any] { func op_add(self, rhs: R): O; }\n"
          "struct BadRhs { func op_add(self, rhs: int): BadRhs { return self; } }\n"
          "func add[T Add[T, T] = BadRhs](x: T): T { return x.op_add(x); }\n",
          stderr="type error: default type BadRhs does not satisfy the constraint for T")

    check("std.ops equatable constraint mismatch",
          "import {Equatable} from std.ops;\n"
          "struct NoEq { }\n"
          "func equal[T Equatable[T]](a: T, b: T): bool { return a.op_eq(b); }\n"
          "equal(NoEq {}, NoEq {});\n",
          stderr="type error: type argument NoEq does not satisfy generic constraint for equal")

    check("std.ops comparable constraint mismatch",
          "import {Comparable} from std.ops;\n"
          "struct NoCmp { }\n"
          "func compare[T Comparable[T]](a: T, b: T): int { return a.op_cmp(b); }\n"
          "compare(NoCmp {}, NoCmp {});\n",
          stderr="type error: type argument NoCmp does not satisfy generic constraint for compare")

    check("std.ops arithmetic bundle constraint mismatch",
          "import {Arithmetic} from std.ops;\n"
          "struct PartialArith { func op_add(self, rhs: PartialArith): PartialArith { return self; } }\n"
          "func arithmetic[T Arithmetic[T, T]](a: T, b: T): T { return a.op_add(b); }\n"
          "arithmetic(PartialArith {}, PartialArith {});\n",
          stderr="type error: type argument PartialArith does not satisfy generic constraint for arithmetic")

    check("std.ops ordered bundle constraint mismatch",
          "import {Ordered} from std.ops;\n"
          "struct PartialOrdered { func op_eq(self, rhs: PartialOrdered): bool { return true; } }\n"
          "func ordered[T Ordered[T]](a: T, b: T): bool { return a.op_eq(b); }\n"
          "ordered(PartialOrdered {}, PartialOrdered {});\n",
          stderr="type error: type argument PartialOrdered does not satisfy generic constraint for ordered")

    check("arithmetic overload rejects wrong rhs type",
          "struct Op { func op_add(self, rhs: Op): Op { return self; } }\n"
          "let x = Op {} + 1;\n",
          stderr="type error: expected Op, got int")

    check("arithmetic without overload keeps builtin error",
          "struct NoOp { }\n"
          "let x = NoOp {} + NoOp {};\n",
          stderr="runtime error: cannot add NoOp and NoOp")

    check("equality overload rejects wrong rhs type",
          "struct Eq { func op_eq(self, rhs: Eq): bool { return true; } }\n"
          "let x = Eq {} == 1;\n",
          stderr="type error: expected Eq, got int")

    check("equality overload requires bool result",
          "struct Eq { func op_eq(self, rhs: Eq): int { return 1; } }\n"
          "let x = Eq {} == Eq {};\n",
          stderr="type error: op_eq must return bool, got int")

    check("ordering overload rejects wrong rhs type",
          "struct Cmp { func op_cmp(self, rhs: Cmp): int { return 0; } }\n"
          "let x = Cmp {} < 1;\n",
          stderr="type error: expected Cmp, got int")

    check("ordering overload requires int result",
          "struct Cmp { func op_cmp(self, rhs: Cmp): bool { return true; } }\n"
          "let x = Cmp {} >= Cmp {};\n",
          stderr="type error: op_cmp must return int, got bool")

    check("sort requires numbers or Comparable values",
          "struct NoCmp { value: int; }\n"
          "std.list.sort([NoCmp { value: 1 }]);\n",
          stderr="std.list.sort expects all numbers, strings, chars, or bytes")

    check("sort rejects non-int op_cmp result",
          "struct BadCmp { func op_cmp(self, rhs: BadCmp): bool { return true; } }\n"
          "std.list.sort([BadCmp {}, BadCmp {}]);\n",
          stderr="std.list.sort comparator must return int, got bool")

    check("min rejects non-int op_cmp result",
          "struct BadCmp { func op_cmp(self, rhs: BadCmp): bool { return true; } }\n"
          "std.math.min(BadCmp {}, BadCmp {});\n",
          stderr="min comparator must return int, got bool")

    check("generic default type must be trailing",
          "struct Bad[T = int, U any] { }\n",
          stderr="type error: default type parameters must be trailing")

    check("generic default type must satisfy constraint",
          "struct Bad[T int | string = bool] { }\n",
          stderr="type error: default type bool does not satisfy the constraint for T")

    check("generic constrained default type",
          "struct Box[K int | string = int] { value: K; }\n"
          "let b: Box = Box { value: 1 };\n",
          not_stderr="type error")

    check("generic constraint rejects concrete type in and-group",
          "struct Bad[T int & Hashable] { }\n",
          stderr="type error: concrete type int cannot be used with '&' in the constraint for T")

    check("generic mixed constraint accepts type and proto branches",
          "struct Box[T Hashable | int] { value: T; }\n"
          "let a = Box[int] { value: 1 };\n"
          "let b = Box[string] { value: \"x\" };\n"
          "std.console.write_line(str(a.value) + b.value);\n",
          stdout="1x")

    check("generic mixed constraint rejects unmatched type",
          "struct Bad { xs: list[int]; }\n"
          "struct Box[T Hashable | int] { value: T; }\n"
          "let c = Box[Bad] { value: Bad { xs: [] } };\n",
          stderr="type error: type argument Bad does not satisfy generic constraint for Box")

    check("bare generic type accepts any argument",
          "struct Box[T = any] { value: T; }\n"
          "let a: Box = Box[int] { value: 1 };\n"
          "std.console.write_line(str(a.value));\n",
          stdout="1")

    check("generic proto constraint",
          "proto Drawable { func draw(self); }\n"
          "struct Box[T Drawable] { value: T; }\n"
          "let b = Box[int] { value: 1 };\n",
          stderr="type error: type argument int does not satisfy generic constraint for Box")

    check("generic constraint and binds tighter than or",
          "proto Drawable { func draw(self); }\n"
          "proto Keyed { func key(self): int; }\n"
          "struct DK { func draw(self) { } func key(self): int { return 1; } }\n"
          "func take[T int | Drawable & Keyed](x: T): T { return x; }\n"
          "let a = take(1);\n"
          "let b = take(DK {});\n"
          "std.console.write_line(str(a) + str(b.key()));\n",
          stdout="11")

    check("generic constraint and group rejects concrete type",
          "struct Bad[T int | Hashable & string] { }\n",
          stderr="type error: concrete type string cannot be used with '&' in the constraint for T")

    check("generic constraint rejects any in or",
          "struct Bad[T any | int] { }\n",
          stderr="type error: 'any' cannot be used with '|'")

    check("generic constraint rejects any in and",
          "struct Bad[T any & Hashable] { }\n",
          stderr="type error: 'any' cannot be used with '&'")

    check("generic function type marker constraint",
          "func pick[T int | string](x: T): T { return x; }\n"
          "let b = pick(true);\n",
          stderr="type error: type argument bool does not satisfy generic constraint for pick")

    check("generic function value constraint",
          "func pick[T int | string](x: T): T { return x; }\n"
          "let g = pick[bool];\n",
          stderr="type error: type argument bool does not satisfy generic constraint for pick")

    check("generic enum explicit literal field type",
          "enum Option[T any] { None; Some { value: T; } }\n"
          "let a = Option[string].Some { value: 1 };\n",
          stderr="type error: expected string, got int")

    check("dict builtin key contract",
          "import std;\n"
          "struct Bad { xs: list[int]; }\n"
          "let d = std.dict.index_by([1], "
          "func(x) { return Bad { xs: [] }; });\n",
          stderr="type error: dict key type Bad is not hashable")

    check("set builtin key contract",
          "import std;\n"
          "struct Bad { xs: list[int]; }\n"
          "let s = std.set.from_list([Bad { xs: [] }]);\n",
          stderr="type error: set element type Bad is not hashable")

    check("dict any key keeps runtime fallback",
          "import std;\n"
          "struct Bad { xs: list[int]; }\n"
          "let d: dict[any, int] = {};\n"
          "d[Bad { xs: [] }] = 1;\n",
          stderr="runtime error: dict key must be")

    check("generic deque initialization error",
          "import std;\n"
          'let q: deque[int] = std.deque.from_list([1, "a"]);\n',
          stderr="type error: expected int, got string")

    check("generic deque push error",
          "import std;\n"
          "let q: deque[int] = std.deque.from_list([1]);\n"
          'q = std.deque.push_back(q, "a");\n',
          stderr="type error: expected int, got string")

    check("generic heap initialization error",
          "import std;\n"
          "func less(a, b) { return a < b; }\n"
          'let h: heap[int] = std.heap.from_list([1, "a"], less);\n',
          stderr="type error: expected int, got string")

    check("generic heap push error",
          "import std;\n"
          "func less(a, b) { return a < b; }\n"
          "let h: heap[int] = std.heap.from_list([1, 2], less);\n"
          'h = std.heap.push(h, "a");\n',
          stderr="type error: expected int, got string")

    check("generic function parameter error",
          "func f(xs: list[int]) { std.console.write_line(xs); }\n"
          'f([1, "a"]);\n',
          stderr="type error: expected int, got string")

    check("generic struct field construction error",
          "struct S { xs: list[int]; }\n"
          'let s = S { xs: [1, "a"] };\n',
          stderr="type error: expected int, got string")

    check("generic struct field default error",
          "struct S { xs: list[int] = [1, \"a\"]; }\n",
          stderr="type error: expected int, got string")

    check("generic struct field insert error",
          "struct S { xs: list[int]; }\n"
          "let s: S = S { xs: [1] };\n"
          's.xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("nested generic error",
          'let d: dict[int, list[int]] = {1: [2, "a"]};\n',
          stderr="type error: expected int, got string")

    check("nullable generic element",
          "let xs: list[int?] = [1, null];\n"
          "std.console.write_line(xs);\n",
          stdout_all=["[1, null]"])

    check("generic implicit any warning",
          "let raw: any = [1];\n"
          "let xs: list[int] = raw;\n"
          "std.console.write_line(xs);\n",
          stderr="type warning: implicit any assigned to list[int]",
          env=WARN_ENV)

    check("generic as suppresses warning",
          "func raw() { return [1]; }\n"
          "let xs: list[int] = raw() as list[int];\n"
          "std.console.write_line(xs);\n",
          not_stderr="type warning",
          env=WARN_ENV)

    check("generic strict rejects implicit any",
          "let raw: any = [1];\n"
          "let xs: list[int] = raw;\n",
          stderr="type error: implicit any assigned to list[int]",
          env=STRICT_ENV)

    check("generic loose suppresses any warning",
          "let raw: any = [1];\n"
          "let xs: list[int] = raw;\n"
          "std.console.write_line(xs);\n",
          not_stderr="type warning",
          env=LOOSE_ENV)

    check("unannotated let infers container type",
          "let raw = [1, 2];\n"
          "let xs: list[int] = raw;\n"
          "std.console.write_line(xs);\n",
          not_stderr="type warning")

    check("unannotated container mutation stays dynamic",
          "let xs = [1];\n"
          'xs[0] = "a";\n'
          "std.console.write_line(xs);\n",
          not_stderr="type error")

    check("unannotated method receiver is checked",
          "struct Box { xs: list[int]; }\n"
          "impl Box {\n"
          "  func add(self, x: int): list[int] { return self.xs + [x]; }\n"
          "}\n"
          "let b = Box { xs: [1] };\n"
          'b.add("a");\n',
          stderr="type error: expected int, got string")

    check("anonymous function return annotation",
          "let make = func(x: int): list[int] -> [x];\n"
          "let xs: list[int] = make(2);\n"
          'xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("map infers single-return block lambda",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          "let ys: list[int] = std.list.map(xs, func(x) { return x * 2; });\n"
          'ys[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("generic loose still reports concrete errors",
          'let xs: list[int] = [1, "a"];\n',
          stderr="type error: expected int, got string",
          env=LOOSE_ENV)

    check("generic strict accepts explicit as",
          "let raw = [1];\n"
          "let xs: list[int] = raw as list[int];\n"
          "std.console.write_line(xs);\n",
          not_stderr="type error",
          env=STRICT_ENV)

    check("strict warns on unannotated function signature",
          "export func helper(x) { return x; }\n"
          "helper(1);\n",
          stderr="parameter x of helper has no type annotation",
          env=STRICT_ENV)

    check("strict warns on missing return annotation",
          "export func helper(x: int) { return x; }\n"
          "helper(1);\n",
          stderr="function helper has no return type annotation",
          env=STRICT_ENV)

    check("strict reports an implicit any binding",
          "func give(): any { return 1; }\n"
          "func f() { let x = give(); }\n",
          stderr="cannot infer a type for x; annotate it",
          env=STRICT_ENV)

    check("strict accepts an explicit any binding",
          "func give(): any { return 1; }\n"
          "func f() { let x: any = give(); }\n",
          not_stderr="cannot infer a type",
          env=STRICT_ENV)

    check("warn mode does not require annotations",
          "export func helper(x) { return x; }\n"
          "helper(1);\n",
          not_stderr="has no type annotation")

    check("generic off keeps runtime check",
          "let xs: list[int] = 5;\n",
          stderr="variable xs expects list[int], got int",
          env=OFF_ENV)

    check("generic type arguments in is check the outer shape",
          "let xs = [1];\n"
          "std.console.write_line(xs is list[int]);\n"
          "std.console.write_line(xs is list[string]);\n"
          "std.console.write_line(1 is list[int]);\n",
          stdout_all=["true", "true", "false"])

    check("generic arity error",
          "let xs: list[int, int] = [1, 2];\n",
          stderr="type list expects 1 type argument(s)")

    check("generic user type rejects type args",
          "struct S { x: int; }\n"
          "let s: S[int] = S { x: 1 };\n",
          stderr="type S does not accept type arguments")

    check("generic cast result indexing",
          "let raw = [1];\n"
          "std.console.write_line((raw as list[int])[0]);\n",
          stdout_all=["1"])

    check("generic as is not an lvalue",
          "let raw = [1];\n"
          "(raw as list[int])[0] = 2;\n",
          stderr="cannot assign through 'as'")

    check("plain annotations reject impossible stores",
          'let x: int = "a";\n',
          stderr="type error: expected int, got string")

    check("return annotation propagates container type",
          "func numbers(): list[int] { return [1, 2]; }\n"
          "let xs: list[int] = numbers();\n"
          "xs[0] = 3;\n"
          "std.console.write_line(xs);\n",
          stdout_all=["[3, 2]"])

    check("return annotation checks container literal",
          'func numbers(): list[int] { return [1, "a"]; }\n',
          stderr="type error: expected int, got string")

    check("return annotation propagates insert checks",
          "func numbers(): list[int] { return [1, 2]; }\n"
          "let xs: list[int] = numbers();\n"
          'xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("return annotation checks plain scalar",
          'func bad(): int { return "a"; }\n',
          stderr="type error: expected int, got string")

    check("return annotation rejects missing value",
          "func bad(): int { return; }\n",
          stderr="type error: expected int, got null")

    check("nullable return annotation accepts missing value",
          "func maybe(): int? { return; }\n"
          "std.console.write_line(maybe());\n",
          stdout_all=["null"])

    check("expression body return annotation",
          "func numbers(): list[int] -> [1, 2];\n"
          "let xs: list[int] = numbers();\n"
          "std.console.write_line(xs);\n",
          stdout_all=["[1, 2]"])

    check("method return annotation checks body",
          "struct S { x: int; }\n"
          'impl S { func get(self): int { return "a"; } }\n',
          stderr="type error: expected int, got string")

    check("return annotation any warning",
          "func numbers(): list[int] {\n"
          "  let raw: any = [1];\n"
          "  return raw;\n"
          "}\n"
          "std.console.write_line(numbers());\n",
          stderr="type warning: implicit any assigned to list[int]",
          env=WARN_ENV)

    check("return annotation as suppresses warning",
          "func numbers(): list[int] {\n"
          "  let raw: any = [1];\n"
          "  return raw as list[int];\n"
          "}\n"
          "std.console.write_line(numbers());\n",
          not_stderr="type warning",
          env=WARN_ENV)

    check("function without return annotation infers the result",
          "func numbers() { return [1, 2]; }\n"
          "let xs: list[int] = numbers();\n"
          "std.console.write_line(xs);\n",
          not_stderr="type warning",
          env=WARN_ENV)

    check("return annotation callable accepts builtin",
          "func get_fn(): Callable { return std.math.sqrt; }\n"
          "std.console.write_line(get_fn()(9));\n",
          stdout_all=["3"])

    check("function type syntax",
          "let f: (int) -> int = func(x: int): int -> x * 2;\n"
          "let g: () -> int = func(): int -> 7;\n"
          "std.console.write_line(f(3));\n"
          "std.console.write_line(g());\n",
          stdout_all=["6", "7"])

    check("lambda parameters inherit the expected function type",
          "let f: (int) -> int = x -> x**2;\n"
          "let g: (int) -> float = x -> x**0.5;\n"
          "std.console.write_line(f(3));\n"
          "std.console.write_line(g(9));\n",
          stdout_all=["9", "3.0"])

    check("lambda argument inherits a callback signature",
          "func apply(cb: (int) -> int): int { return cb(2); }\n"
          "std.console.write_line(apply(x -> x + 1));\n",
          stdout_all=["3"])

    check("lambda context rejects a float result for int",
          "let f: (int) -> int = x -> x**0.5;\n",
          stderr="type error: expected int, got float")

    check("lambda return inherits the expected result type",
          "let f: () -> list[int] = () -> [];\n"
          "std.console.write_line(str((f()).length()));\n",
          not_stderr="type warning",
          stdout_all=["0"])

    check("lambda return context checks container elements",
          "let f: () -> list[int] = () -> [\"a\"];\n",
          stderr="type error: expected int, got string")

    check("lambda parameter infers Iterable from a for loop",
          "let f = x -> { for y in x { std.console.write_line(str(y)); }; };\n"
          "f([1, 2]);\n",
          stdout_all=["1", "2"])

    check("lambda Iterable inference rejects a non-iterable",
          "let f = x -> { for y in x { std.console.write_line(str(y)); }; };\n"
          "f(1);\n",
          stderr="type error: expected Iterable[any], got int")

    check("mixed uses keep the lambda parameter unconstrained",
          "let f = x -> { for y in x { std.console.write(str(y)); }; x + 1; };\n")

    check("protocol parameters accept builtin conformance",
          "import {Pow} from std.ops;\n"
          "func sq(x: Pow[int, number]): number { return std.math.sqrt(x as number); }\n"
          "std.console.write_line(str(sq(9)));\n",
          stdout_all=["3"])

    check("protocol parameters reject non conforming types",
          "import {Pow} from std.ops;\n"
          "struct NoPow { v: int; }\n"
          "func sq(x: Pow[int, number]): number { return 0; }\n"
          "sq(NoPow { v: 1 });\n",
          stderr="type error: expected Pow[int, number], got NoPow")

    check("lambda parameter infers an operator protocol",
          "import std.ops;\n"
          "let f = x -> x**2;\n"
          "std.console.write_line(str(f(3)));\n",
          stdout_all=["9"])

    check("operator protocol inference rejects a non conforming value",
          "import std.ops;\n"
          "let f = x -> x**2;\n"
          "f(\"a\");\n",
          stderr="type error: expected Pow[any, any], got string")

    check("operator protocol inference dispatches user overloads",
          "import std.ops;\n"
          "struct V {\n"
          "  v: int;\n"
          "  func op_pow(self, e: int): V { return V { v: self.v ** e }; }\n"
          "}\n"
          "let f = x -> x**2;\n"
          "std.console.write_line(str(f(V { v: 3 }).v));\n",
          stdout_all=["9"])

    check("lambda parameter infers Indexable from a read",
          "import std.ops;\n"
          "let f = x -> x[0];\n"
          "std.console.write_line(str(f([7, 8])));\n"
          "std.console.write_line(str(f({0: 1})));\n",
          stdout_all=["7", "1"])

    check("lambda Indexable inference rejects a non-indexable",
          "import std.ops;\n"
          "let f = x -> x[0];\n"
          "f(1);\n",
          stderr="type error: expected Indexable[any, any], got int")

    check("lambda parameter infers MutableIndexable from a write",
          "import std.ops;\n"
          "let h = x -> { x[0] = 10; return x; };\n"
          "std.console.write_line(str(h([1])[0]));\n",
          stdout_all=["10"])

    check("lambda parameter infers BitAnd from a bitwise use",
          "import std.ops;\n"
          "let f = x -> x & 1;\n"
          "std.console.write_line(str(f(6)));\n",
          stdout_all=["0"])

    check("bitwise protocol inference rejects a non conforming value",
          "import std.ops;\n"
          "let f = x -> x & 1;\n"
          "f(\"a\");\n",
          stderr="type error: expected BitAnd[any, any], got string")

    check("lambda parameter infers Shl from a shift",
          "import std.ops;\n"
          "let g = x -> x << 1;\n"
          "std.console.write_line(str(g(3)));\n",
          stdout_all=["6"])

    check("lambda parameter infers a protocol from a method call",
          "import std.ops;\n"
          "struct B2 {\n"
          "  items: list[int];\n"
          "  func at(self, i: int): int { return self.items[i]; }\n"
          "  func length(self): int { return (self.items).length(); }\n"
          "}\n"
          "let f = x -> x.at(0);\n"
          "std.console.write_line(str(f(B2 { items: [5] })));\n",
          stdout_all=["5"])

    check("protocol method inference rejects a non conforming value",
          "import std.ops;\n"
          "let f = x -> x.at(0);\n"
          "f(1);\n",
          stderr="type error: expected Indexable[any, any], got int")

    check("pow resolves a generic type constraint",
          "func f[T number](x: T): T { return x ** 2; }\n"
          "std.console.write_line(str(f(3)));\n",
          stdout_all=["9"])

    check("pow rejects an unconstrained type variable",
          "func f[T any](x: T): T { return x ** 2; }\n",
          stderr="type error: expected number, got T")

    check("pow distributes over a numeric union",
          "func f(x: int | float): number { return x ** 2; }\n"
          "std.console.write_line(str(f(3)));\n",
          stdout_all=["9"])

    check("pow rejects a non numeric union member",
          "func f(x: int | string) {\n"
          "  let y = x ** 2;\n"
          "}\n",
          stderr="type error: expected number, got string")

    check("pow rejects a nullable union member",
          "func f(x: int?) {\n"
          "  let y = x ** 2;\n"
          "}\n",
          stderr="type error: expected number, got null")

    check("pow distributes over two union operands",
          "func f(x: int | float, y: int | float): number {\n"
          "  return x ** y;\n"
          "}\n")

    check("pow accepts any operands",
          "func f(x: any) {\n"
          "  let y = x ** 2;\n"
          "}\n")

    check("pow accepts a union member with a user overload",
          "struct V { v: int; }\n"
          "impl V {\n"
          "  func op_pow(self, e: int): V { return V { v: 0 }; }\n"
          "}\n"
          "func f(x: V | int, e: int) {\n"
          "  let y = x ** e;\n"
          "}\n")

    check("index distributes over a union",
          "func f(x: list[int] | dict[int, string]) {\n"
          "  let y = x[0];\n"
          "  let z: list[int] = y;\n"
          "}\n",
          stderr="type error: expected list[int], got union[int, string]")

    check("index distributes over a nullable union",
          "func f(x: list[int]?): string {\n"
          "  return x[0];\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("field access resolves an intersection member",
          "struct A { x: int; }\n"
          "struct B { y: string; }\n"
          "func f(v: A & B): string { return v.x; }\n",
          stderr="type error: expected string, got int")

    check("index resolves an intersection member",
          "struct A { func at(self, i: int): int { return 0; } }\n"
          "struct B { }\n"
          "func f(v: A & B): string { return v[0]; }\n",
          stderr="type error: expected string, got int")

    check("union method lookup stays open when a member lacks the method",
          "struct A { func m(self): int { return 1; } }\n"
          "struct B { }\n"
          "func f(v: A | B) {\n"
          "  let y = v.m();\n"
          "  let s: string = y;\n"
          "}\n",
          not_stderr="type error")

    check("generic protocol constraint joins union bindings",
          "proto Keyed[K any] { func key(self): K; }\n"
          "struct KInt { func key(self): int { return 1; } }\n"
          "struct KInt2 { func key(self): int { return 2; } }\n"
          "struct KeyedBox[T Keyed[int]] { value: T; }\n"
          "func ok(x: KeyedBox[union[KInt, KInt2]]) { }\n")

    check("generic protocol constraint rejects a non-conforming union member",
          "proto Keyed[K any] { func key(self): K; }\n"
          "struct KInt { func key(self): int { return 1; } }\n"
          "struct KStr { func key(self): string { return \"s\"; } }\n"
          "struct KeyedBox[T Keyed[int]] { value: T; }\n"
          "func bad(x: KeyedBox[union[KInt, KStr]]) { }\n",
          stderr="type error: type argument union[KInt, KStr] does not satisfy generic constraint for KeyedBox")

    check("generic protocol constraint binds through an intersection",
          "proto Keyed[K any] { func key(self): K; }\n"
          "proto Tagged { func tag(self): int; }\n"
          "struct Both {\n"
          "  func key(self): int { return 1; }\n"
          "  func tag(self): int { return 2; }\n"
          "}\n"
          "struct KeyedBox[T Keyed[int]] { value: T; }\n"
          "func ok(x: KeyedBox[Both & Tagged]) { }\n")

    check("null comparison narrows the value",
          "func takes_int(v: int) {}\n"
          "func f(x: int?) { if x != null { takes_int(x); } }\n")

    check("truthiness narrows the value",
          "func takes_int(v: int) {}\n"
          "func f(x: int?) { if x { takes_int(x); } }\n")

    check("early return narrows the rest of the block",
          "func takes_int(v: int) {}\n"
          "func f(x: int?) { if x == null { return; } takes_int(x); }\n")

    check("ternary narrows its branches",
          "struct A { f: int; }\n"
          "func takes_string(v: string) {}\n"
          "func f(x: A | string) {\n"
          "  let y = (x is A) ? x.f : 0;\n"
          "  takes_string(y);\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("field access distributes over a union",
          "struct A { f: int; }\n"
          "struct B { f: int; }\n"
          "func takes_string(v: string) {}\n"
          "func f(x: A | B) { takes_string(x.f); }\n",
          stderr="type error: expected string, got int")

    check("iteration distributes over a union",
          "func f(x: list[int] | list[string]) {\n"
          "  for v in x { let z: list[int] = v; }\n"
          "}\n",
          stderr="type error: expected list[int], got union[int, string]")

    check("match expression joins arm results",
          "enum E { A; B; }\n"
          "func f(e: E): list[int] {\n"
          "  let x = match (e) {\n"
          "    case E.A => [1];\n"
          "    case E.B => [\"s\"];\n"
          "  };\n"
          "  return x;\n"
          "}\n",
          stderr="type error: expected list[int], got list[union[int, string]]")

    check("pattern bindings use the subject's generic arguments",
          "struct Box[T any] { value: T; }\n"
          "func takes_string(v: string) {}\n"
          "func f(b: Box[int]) {\n"
          "  let Box { value } = b;\n"
          "  takes_string(value);\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("recursive function value checks its own parameters",
          "let f = func(n: int): int {\n"
          "  if n <= 0 { return 0; }\n"
          "  return f(\"x\");\n"
          "};\n",
          stderr="type error: expected int, got string")

    check("recursive function value keeps branch types",
          "let fact = func(n: int): int {\n"
          "  if n <= 1 { return 1; }\n"
          "  return n * fact(n - 1);\n"
          "};\n"
          "std.console.write_line(str(fact(4)));\n",
          stdout_all=["24"])

    check("default parameter value infers the parameter type",
          "func takes_string(v: string) {}\n"
          "func f(x = 1) { takes_string(x); }\n",
          stderr="type error: expected string, got int")

    check("nested assignment joins instead of erasing",
          "func takes_string(v: string) {}\n"
          "func f() {\n"
          "  let x = 1;\n"
          "  if true { x = \"s\"; }\n"
          "  takes_string(x);\n"
          "}\n",
          stderr="type error: expected string, got union[int, string]")

    check("if else merges branch assignment types",
          "func takes_bool(v: bool) {}\n"
          "func f(c: bool) {\n"
          "  let x = 1;\n"
          "  if c { x = \"s\"; } else { x = 2.5; }\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got union[string, float]")

    check("if else both assigning the same type drops the old type",
          "func takes_bool(v: bool) {}\n"
          "func f(c: bool) {\n"
          "  let x = \"start\";\n"
          "  if c { x = 1; } else { x = 2; }\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got int")

    check("terminating branch does not flow assignments into the continuation",
          "func takes_string(v: string) {}\n"
          "func f(c: bool) {\n"
          "  let x = 1;\n"
          "  if c { x = \"s\"; return; }\n"
          "  takes_string(x);\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("switch default merges branch assignment types",
          "func takes_bool(v: bool) {}\n"
          "func f(n: int) {\n"
          "  let x = 1;\n"
          "  switch (n) {\n"
          "    case 1 => x = \"s\";\n"
          "    default => x = 2.5;\n"
          "  }\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got union[string, float]")

    check("switch without default keeps the unmatched type",
          "func takes_bool(v: bool) {}\n"
          "func f(n: int) {\n"
          "  let x = 1;\n"
          "  switch (n) {\n"
          "    case 1 => x = \"s\";\n"
          "    case 2 => x = 2.5;\n"
          "  }\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got union[int, string, float]")

    check("match statement merges branch assignment types",
          "func takes_bool(v: bool) {}\n"
          "func f(n: int) {\n"
          "  let x = 1;\n"
          "  match (n) {\n"
          "    case 1 => { x = \"s\"; }\n"
          "    default => { x = 2.5; }\n"
          "  };\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got union[string, float]")

    check("loop body assignment is joined with the pre-loop type",
          "func takes_bool(v: bool) {}\n"
          "func f(c: bool) {\n"
          "  let x = 1;\n"
          "  while c { x = \"s\"; break; }\n"
          "  takes_bool(x);\n"
          "}\n",
          stderr="type error: expected bool, got union[int, string]")

    check("switch narrows the subject in a case",
          "func takes_string(v: string) {}\n"
          "func f(x: int | string) {\n"
          "  switch (x) { case 1 => { takes_string(x); } }\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("switch narrows the subject in default",
          "func takes_int(v: int) {}\n"
          "func f(x: int | string) {\n"
          "  switch (x) { case 1 => {} default => { takes_int(x); } }\n"
          "}\n",
          stderr="type error: expected int, got string")

    check("match expression narrows its subject per arm",
          "struct A { f: int; }\n"
          "struct B { s: string; }\n"
          "func takes_string(v: string) {}\n"
          "func f(x: A | B) {\n"
          "  let y = match (x) {\n"
          "    case is A => x.f;\n"
          "    case is B => x.s;\n"
          "  };\n"
          "  takes_string(y);\n"
          "}\n",
          stderr="type error: expected string, got union[int, string]")

    check("on error handler receives an error",
          "func takes_string(v: string) {}\n"
          "func f() { 1 on error (e) { takes_string(e); }; }\n",
          stderr="type error: expected string, got error")

    check("binary operator distributes over a union",
          "func takes_string(v: string) {}\n"
          "func f(x: int | string) {\n"
          "  takes_string(x + 1);\n"
          "}\n",
          stderr="type error: expected string, got union[int, string]")

    check("distributed union results are minimized",
          "func takes_string(v: string) {}\n"
          "func f(x: int | number) {\n"
          "  takes_string(x + 1);\n"
          "}\n",
          stderr="type error: expected string, got number")

    check("union annotations drop duplicate members",
          "func takes_string(v: string) {}\n"
          "func f(x: union[int, int]) { takes_string(x); }\n",
          stderr="type error: expected string, got int")

    check("on error joins the handler result",
          "func risky(): int { return 1; }\n"
          "func takes_string(v: string) {}\n"
          "func f() { takes_string(risky() on error (e) { \"s\"; }); }\n",
          stderr="type error: expected string, got union[int, string]")

    check("bitwise union does not claim an int result",
          "func takes_int(v: int) {}\n"
          "func f(x: int | string) {\n"
          "  takes_int(x & 1);\n"
          "}\n")

    check("nested function type syntax",
          "import std;\n"
          "struct S { f: ((int) -> int) -> int; }\n"
          "let s = S { f: func(x: (int) -> int): int -> x(2) };\n"
          "let n = s.f(func(y: int): int -> y * 3);\n"
          "std.console.write_line(n);\n"
          "std.console.write_line(std.meta.fields(s));\n",
          stdout_all=["6", "((int) -> int) -> int"])

    check("function type in container and parameter",
          "let fs: list[(int) -> int] = [func(x: int): int -> x];\n"
          "func apply(f: (int) -> int, x: int): int { return f(x); }\n"
          "std.console.write_line(fs[0](4));\n"
          "std.console.write_line(apply(func(x: int): int -> x + 1, 4));\n",
          stdout_all=["4", "5"])

    check("function type accepts builtin",
          "let f: (number) -> number = std.math.sqrt;\n"
          "std.console.write_line(f(9));\n",
          not_stderr="type warning",
          stdout_all=["3"])

    check("builtin function signatures",
          "import std;\n"
          "let f: (number) -> int = std.math.floor;\n"
          "let g: (int, int) -> int = std.math.gcd;\n"
          "let h: (string) -> string = std.string.trim;\n"
          "std.console.write_line(f(2.9));\n"
          "std.console.write_line(g(12, 18));\n"
          "std.console.write_line(h(\"  x  \"));\n",
          stdout_all=["2", "6", "x"])

    check("builtin signature argument check",
          'std.math.sqrt("x");\n',
          stderr="type error: expected number, got string")

    check("function type assignment and call",
          "let f: (int) -> int = func(x: int): int -> x * 2;\n"
          "std.console.write_line(f(3));\n",
          stdout_all=["6"])

    check("function type return mismatch",
          'let f: (int) -> int = func(x: int): string -> "a";\n',
          stderr="type error: expected (int) -> int, got (int) -> string")

    check("function type parameter mismatch",
          "let f: (int) -> int = func(x: string): int -> 1;\n",
          stderr="type error: expected (int) -> int, got (string) -> int")

    check("function type guides short lambda parameters",
          "let f: (int) -> int = x -> x * 2;\n"
          "std.console.write_line(f(3));\n"
          'f("a");\n',
          stderr="type error: expected int, got string")

    check("function type parameter variance",
          "let f: (int) -> int = func(x: number): int -> 1;\n"
          "std.console.write_line(f(2));\n",
          stdout_all=["1"])

    check("function type return covariance",
          "let f: (int) -> number = func(x: int): int -> x;\n"
          "std.console.write_line(f(2));\n",
          stdout_all=["2"])

    check("function type narrow return rejected",
          "let f: (int) -> int = func(x: int): number -> x;\n",
          stderr="type error: expected (int) -> int, got (int) -> number")

    check("function type call argument check",
          "let f: (int) -> int = func(x: int): int -> x;\n"
          'f("a");\n',
          stderr="type error: expected int, got string")

    check("function type field and container calls",
          "struct S { cb: (int) -> int; }\n"
          "let s: S = S { cb: func(x: int): int -> x + 1 };\n"
          "let fs: list[(int) -> int] = [func(x: int): int -> x];\n"
          "std.console.write_line(s.cb(2));\n"
          "std.console.write_line(fs[0](2));\n"
          'fs[0]("a");\n',
          stderr="type error: expected int, got string")

    check("function type any warning",
          "let raw: any = func(x: int): int -> x;\n"
          "let f: (int) -> int = raw;\n"
          "std.console.write_line(f(2));\n",
          stderr="type warning: implicit any assigned to (int) -> int",
          env=WARN_ENV)

    check("function type as suppresses warning",
          "let raw: any = func(x: int): int -> x;\n"
          "let f: (int) -> int = raw as (int) -> int;\n"
          "std.console.write_line(f(2));\n",
          not_stderr="type warning",
          env=WARN_ENV)

    check("function type strict rejects any",
          "let raw: any = func(x: int): int -> x;\n"
          "let f: (int) -> int = raw;\n",
          stderr="type error: implicit any assigned to (int) -> int",
          env=STRICT_ENV)

    check("function type is rejected in is",
          "let f = func(x) { return x; };\n"
          "std.console.write_line(f is (int) -> int);\n",
          stderr="function type signatures are not allowed in 'is'")

    check("function call scalar argument check",
          "func f(x: int) { return x; }\n"
          'f("a");\n',
          stderr="type error: expected int, got string")

    check("method call argument check",
          "struct Box { xs: list[int]; }\n"
          "impl Box {\n"
          "  func add(self, x: int): list[int] {\n"
          "    return self.xs + [x];\n"
          "  }\n"
          "}\n"
          "let b: Box = Box { xs: [1] };\n"
          'b.add("a");\n',
          stderr="type error: expected int, got string")

    check("method return type propagates",
          "struct Box { xs: list[int]; }\n"
          "impl Box {\n"
          "  func add(self, x: int): list[int] {\n"
          "    return self.xs + [x];\n"
          "  }\n"
          "}\n"
          "let b: Box = Box { xs: [1] };\n"
          "let ys: list[int] = b.add(2);\n"
          'ys[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("destructure list element inference",
          "let xs: list[list[int]] = [[1], [2]];\n"
          "let [a, b] = xs;\n"
          'a[0] = "x";\n',
          stderr="type error: expected int, got string")

    check("destructure struct pattern inference",
          "struct P { xs: list[int]; }\n"
          "let p: P = P { xs: [1] };\n"
          "let P { xs } = p;\n"
          'xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("destructure dict pattern inference",
          'let d: dict[string, list[int]] = {"a": [1]};\n'
          "let {a: xs} = d;\n"
          'xs[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("match pattern inference",
          "let xs: list[list[int]] = [[1]];\n"
          'match (xs) { case [a] => { a[0] = "x"; } }\n',
          stderr="type error: expected int, got string")

    check("for binding inference",
          "let xs: list[list[int]] = [[1]];\n"
          'for (let a in xs) { a[0] = "x"; }\n',
          stderr="type error: expected int, got string")

    check("method value function type",
          "struct Box { xs: list[int]; }\n"
          "impl Box {\n"
          "  func add(self, x: int): list[int] { return self.xs + [x]; }\n"
          "}\n"
          "let b: Box = Box { xs: [1] };\n"
          "let f = b.add;\n"
          "let ys: list[int] = f(2);\n"
          'f("a");\n',
          stderr="type error: expected int, got string")

    check("higher-order builtin callbacks",
          "import std;\n"
          "let xs: list[int] = [1, 2, 3];\n"
          "let ys: list[string] = std.list.map(\n"
          "  xs, func(x: int): string -> str(x));\n"
          "let zs: list[int] = std.list.filter(\n"
          "  xs, func(x: int): bool -> x > 1);\n"
          "let total: int = std.list.reduce(\n"
          "  xs, func(a: int, b: int): int -> a + b, 0);\n"
          "let groups: dict[int, list[int]] = std.list.group_by(\n"
          "  xs, func(x: int): int -> x % 2);\n"
          "let sorted: list[int] = std.list.sort_by(\n"
          "  xs, func(x: int): int -> 0 - x);\n"
          "std.console.write_line(ys); std.console.write_line(zs); std.console.write_line(total);\n"
          "std.console.write_line(groups); std.console.write_line(sorted);\n",
          stdout_all=["[1, 2, 3]", "[2, 3]", "6",
                      "{1: [1, 3], 0: [2]}", "[3, 2, 1]"])

    check("filter callback return check",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          "std.list.filter(xs, func(x: int): int -> x);\n",
          stderr="type error: expected (int) -> bool, got (int) -> int")

    check("map callback parameter check",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          "std.list.map(xs, func(x: string): int -> 1);\n",
          stderr="type error: expected (int) -> any, got (string) -> int")

    check("polymorphic builtin value append",
          "import std;\n"
          "let f = std.list.append;\n"
          "let ys: list[int] = f([1], 2);\n"
          "std.console.write_line(ys);\n",
          stdout="[1, 2]", not_stderr="type warning")

    check("polymorphic builtin value element mismatch",
          "import std;\n"
          "let f = std.list.append;\n"
          'f([1], "a");\n',
          stderr="type error: expected int, got string")

    check("polymorphic builtin value assignment",
          "import std;\n"
          "let f: (list[int], int) -> list[int] = std.list.append;\n"
          "let ys: list[int] = f([2], 3);\n"
          "std.console.write_line(ys);\n",
          stdout="[2, 3]", not_stderr="type warning")

    check("polymorphic builtin value bad signature",
          "import std;\n"
          "let f: (list[int], int) -> list[string] = std.list.append;\n",
          stderr="expected (list[int], int) -> list[string], "
                 "got (list[int], int) -> list[int]")

    check("polymorphic map value",
          "import std;\n"
          "let f = std.list.map;\n"
          "let ys: list[int] = f([1, 2], x -> x * 2);\n"
          "std.console.write_line(ys);\n",
          stdout="[2, 4]", not_stderr="type warning")

    check("polymorphic map callback mismatch",
          "import std;\n"
          "let f = std.list.map;\n"
          "f([1], func(x: string): int -> 1);\n",
          stderr="type error: expected (int) -> any, got (string) -> int")

    check("polymorphic dict keys value",
          "import std;\n"
          "let f = std.dict.keys;\n"
          'let ks: list[string] = f({"a": 1});\n'
          "std.console.write_line(ks);\n",
          stdout="[a]", not_stderr="type warning")

    check("polymorphic set from_list value",
          "import std;\n"
          "let f = std.set.from_list;\n"
          "let s: set[int] = f([1, 2]);\n"
          "std.console.write_line(std.set.values(s));\n",
          stdout="[1, 2]", not_stderr="type warning")

    check("function type arity check",
          "let f: (int) -> int = func(x: int): int -> x;\n"
          "f(1, 2);\n",
          stderr="type error: function expects 1 argument(s), got 2")

    check("builtin template arity check",
          "import std;\n"
          "std.list.append([1], 2, 3);\n",
          stderr="type error: function expects 2 argument(s), got 3")

    check("optional builtin parameter type",
          "import std;\n"
          "let s: (list[int]) -> list[int] = std.list.sort;\n"
          "let xs: list[int] = s([2, 1]);\n"
          "let f = std.list.sort;\n"
          "let ys: list[int] = f([2, 1], "
          "func(a: int, b: int): int -> a - b);\n"
          "std.console.write_line(xs); std.console.write_line(ys);\n",
          stdout_all=["[1, 2]", "[1, 2]"])

    check("default parameter function type",
          "func f(a: int, b: int = 1): int { return a + b; }\n"
          "let g: (int) -> int = f;\n"
          "std.console.write_line(g(3));\n",
          stdout="4", not_stderr="type warning")

    check("default parameter as callback",
          "func add(a: int, b: int = 1): int { return a + b; }\n"
          "func apply(f: (int) -> int): int { return f(3); }\n"
          "std.console.write_line(apply(add));\n",
          stdout="4", not_stderr="type warning")

    check("variadic function as callback",
          "func count(...xs: int): int { return (xs).length(); }\n"
          "func apply(f: (int, int) -> int): int { return f(1, 2); }\n"
          "std.console.write_line(apply(count));\n",
          stdout="2", not_stderr="type warning")

    check("variadic callback rest type",
          "func count(...xs: int): int { return (xs).length(); }\n"
          "func apply(f: (string) -> int): int { return f(\"x\"); }\n"
          "apply(count);\n",
          stderr="type error: expected (string) -> int, "
                 "got (...int) -> int")

    check("variadic function value rest check",
          "func count(...xs: int): int { return (xs).length(); }\n"
          "let f = count;\n"
          "let g: (int, int) -> int = f;\n"
          "std.console.write_line(g(1, 2));\n"
          'f(1, "a");\n',
          stdout="2", stderr="type error: expected int, got string")

    check("iter callback checks",
          "import std;\n"
          "std.iter.filter([1], func(x: int): int -> x);\n",
          stderr="type error: expected (int) -> bool, got (int) -> int")

    check("iter map value infers callback types",
          "import std;\n"
          "let m = std.iter.map;\n"
          "let g = m([1, 2], func(x: int): string -> str(x));\n"
          "let xs: list[string] = std.iter.collect(g);\n"
          "std.console.write_line(xs);\n",
          stdout="[1, 2]", not_stderr="type warning")

    check("iter map value checks list callback",
          "import std;\n"
          "let m = std.iter.map;\n"
          "m([1], func(x: string): int -> 1);\n",
          stderr="type error: expected (int) -> any, got (string) -> int")

    check("iter collect value infers elements",
          "import std;\n"
          "let collect = std.iter.collect;\n"
          "let xs: list[int] = collect([1, 2]);\n"
          "let ys: list[pair[string, int]] = collect({\"a\": 1});\n"
          "std.console.write_line(xs); std.console.write_line(ys);\n",
          stdout_all=["[1, 2]", "[(a, 1)]"], not_stderr="type warning")

    check("iter take and enumerate value signatures",
          "import std;\n"
          "let take = std.iter.take;\n"
          "let enumerate = std.iter.enumerate;\n"
          "let ys: list[int] = std.iter.collect(take([1, 2, 3], 2));\n"
          "let ps: list[pair[int, string]] = "
          "std.iter.collect(enumerate([\"a\"]));\n"
          "std.console.write_line(ys); std.console.write_line(ps);\n",
          stdout_all=["[1, 2]", "[(0, a)]"], not_stderr="type warning")

    check("iter collect value binds user iterable element",
          "import std;\n"
          "struct Range {\n"
          "  start: int;\n"
          "  end: int;\n"
          "  func iter(self): generator[int] {\n"
          "    for let i = self.start; i < self.end; i = i + 1 { yield i; }\n"
          "  }\n"
          "}\n"
          "let collect = std.iter.collect;\n"
          "let xs: list[string] = collect(Range { start: 1, end: 3 });\n",
          stderr="type error: expected list[string], got list[int]")

    check("iter custom iterable annotation and transforms",
          "import std;\n"
          "struct Range {\n"
          "  start: int;\n"
          "  end: int;\n"
          "  func iter(self): generator[int] {\n"
          "    for let i = self.start; i < self.end; i = i + 1 { yield i; }\n"
          "  }\n"
          "}\n"
          "let it: Iterable[int] = Range { start: 1, end: 4 };\n"
          "let xs: list[int] = std.iter.collect(\n"
          "  std.iter.map(it, func(x: int): int -> x * 2));\n"
          "let ys: list[int] = std.iter.collect(\n"
          "  std.iter.filter(it, func(x: int): bool -> x % 2 == 0));\n"
          "std.console.write_line(xs); std.console.write_line(ys);\n",
          stdout_all=["[2, 4, 6]", "[2]"], not_stderr="type warning")

    check("iterable annotation rejects list-returning iter",
          "struct Bad {\n"
          "  func iter(self): list[int] { return [1]; }\n"
          "}\n"
          "let it: Iterable[int] = Bad {};\n",
          stderr="expected Iterable[int], got Bad")

    check("size aliases stay warning-free",
          "import std;\n"
          "let q = std.deque.from_list([1]);\n"
          "let h = std.heap.from_list([1], func(a, b) -> a < b);\n"
          "let s = std.set.from_list([1]);\n"
          "std.console.write_line(q.size()); std.console.write_line(h.size()); "
          "std.console.write_line(s.size());\n",
          stdout_all=["1", "1", "1"], env=WARN_ENV,
          not_stderr="type warning")

    check("iter map accepts dict",
          "import std;\n"
          'let g = std.iter.map({"a": 1}, '
          "func(entry) -> entry[1]);\n"
          "std.console.write_line(std.iter.collect(g));\n",
          stdout="[1]")

    check("iter keys/values/items require dict statically",
          "import std;\n"
          "std.iter.keys([1, 2]);\n",
          stderr="type error: expected dict, got list[int]")

    check("iter keys rejects non dict at runtime",
          "import std;\n"
          "std.iter.collect(std.iter.keys([1, 2]));\n",
          env=OFF_ENV,
          stderr="runtime error: uncaught fail: std.iter.keys expects a dict")

    check("iter keys/values/items keep any gradual",
          "import std;\n"
          "let xs: any = [1, 2];\n"
          "std.iter.keys(xs); std.iter.values(xs); std.iter.items(xs);\n",
          env=WARN_ENV,
          not_stderr="type warning")

    check("tuple iter element type",
          "import std;\n"
          "let xs: list[int] = std.iter.collect((1, 2).iter());\n"
          "std.console.write_line(xs);\n",
          stdout="[1, 2]", not_stderr="type warning")

    check("deque pop returns dict",
          "import std;\n"
          "let q = std.deque.from_list([1, 2]);\n"
          "let r: dict[string, any] = std.deque.pop_front(q);\n"
          "std.console.write_line(r[\"ok\"]);\n",
          stdout="true", not_stderr="type warning")

    check("heap pop returns dict",
          "import std;\n"
          "let h = std.heap.from_list([1, 2], "
          "func(a: int, b: int): bool -> a < b);\n"
          "let r: dict[string, any] = std.heap.pop(h);\n"
          "std.console.write_line(r[\"ok\"]);\n",
          stdout="true", not_stderr="type warning")

    check("iter take poly arity",
          "import std;\n"
          "std.iter.take([1], 2, 3);\n",
          stderr="type error: function expects 2 argument(s), got 3")

    check("iter for_each direct arity",
          "import std;\n"
          "std.iter.for_each([1]);\n",
          stderr="type error: expected 2 argument(s), got 1")

    check("iter for_each rejects non callable statically",
          "import std;\n"
          "std.iter.for_each([1], 42);\n",
          stderr="type error: std.iter.for_each expects a callable, got int")

    check("iter for_each keeps any gradual",
          "import std;\n"
          "let f: any = 42;\n"
          "std.iter.for_each([1], f);\n",
          env=WARN_ENV,
          not_stderr="type warning")

    check("heap from_list comparator signature",
          "import std;\n"
          "std.heap.from_list([1], func(a: int, b: int): int -> a);\n",
          stderr="type error: expected (int, int) -> bool, got (int, int) -> int")

    check("heap new comparator signature",
          "import std;\n"
          "std.heap.new(func(a: int, b: int): int -> a);\n",
          stderr="type error: expected (any, any) -> bool, got (int, int) -> int")

    check("heap comparator keeps any gradual",
          "import std;\n"
          "let c: any = 42;\n"
          "std.heap.new(c);\n"
          "std.heap.from_list([1], c);\n",
          env=WARN_ENV,
          not_stderr="type warning")

    check("generator next rejects non generator",
          "import std;\n"
          "std.generator.next([1]);\n",
          stderr="type error: expected generator, got list[int]")

    check("generator done rejects non generator",
          "import std;\n"
          "std.generator.done([1]);\n",
          stderr="type error: expected generator, got list[int]")

    check("generator close rejects non generator",
          "import std;\n"
          "std.generator.close(42);\n",
          stderr="type error: expected generator, got int")

    check("generator null sentinel keeps runtime path",
          "import std;\n"
          "let g = null;\n"
          "std.generator.next(g);\n",
          stderr="runtime error: expected a generator, got null",
          not_stderr="type error")

    check("generator next keeps any gradual",
          "import std;\n"
          "let g: any = [1];\n"
          "std.generator.next(g);\n",
          env=WARN_ENV,
          not_stderr="type warning")

    check("fn compose and pipe types",
          "import std;\n"
          "let c = std.fn.compose;\n"
          "let f: (int) -> string = c("
          "func(x: int): string -> str(x), "
          "func(x: int): int -> x + 1);\n"
          "let p = std.fn.pipe;\n"
          "let g: (int) -> string = p("
          "func(x: int): int -> x + 1, "
          "func(x: int): string -> str(x));\n"
          "std.console.write_line(f(1)); std.console.write_line(g(1));\n",
          stdout_all=["2", "2"])

    check("fn compose shape mismatch",
          "import std;\n"
          "let c = std.fn.compose;\n"
          "c(func(x: string): string -> x, "
          "func(x: int): int -> x);\n",
          stderr="type error: expected (int) -> string, got (int) -> int")

    check("fn compose exactly two arguments",
          "import std;\n"
          "let c = std.fn.compose;\n"
          "c(func(x: int): int -> x + 1, "
          "func(x: int): int -> x * 2,\n"
          "  func(x: int): int -> x - 3);\n",
          stderr="std.fn.compose expects exactly 2 argument(s), got 3")

    check("fn compose first-class arity",
          "import std;\n"
          "let c = std.fn.compose;\n"
          "c(func(x: int): int -> x + 1);\n",
          stderr="std.fn.compose expects exactly 2 argument(s), got 1")

    check("fn compose nested",
          "import std;\n"
          "let inner = std.fn.compose("
          "func(x: bool): int -> 1, "
          "func(x: string): bool -> (x).length() > 0);\n"
          "let outer = std.fn.compose("
          "func(x: int): string -> str(x), inner);\n"
          "let f: (string) -> string = outer;\n"
          "std.console.write_line(f(\"a\"));\n",
          stdout="1", not_stderr="type warning")

    check("function result type",
          "func fetch(x: int): string { return \"ok\"; }\n"
          "let s: string = fetch(1);\n"
          "let f: (int) -> string = fetch;\n"
          "std.console.write_line(s); std.console.write_line(f(2));\n",
          stdout_all=["ok", "ok"], not_stderr="type warning")

    check("function result mismatch",
          "func fetch(x: int): string { return \"ok\"; }\n"
          "let f: (int) -> int = fetch;\n",
          stderr="type error: expected (int) -> int, "
                 "got (int) -> string")

    check("launch task void",
          "func noop(): void { let x = 1; }\n"
          "let t: task[void] = launch noop();\n"
          "std.console.write_line(str(t.wait()));\n",
          stdout="null", not_stderr="type warning")

    check("launch task any",
          "func work(n) { return n + 1; }\n"
          "let t: task[any] = launch work(41);\n"
          "std.console.write_line(t.wait());\n",
          stdout="42", not_stderr="type warning")

    check("task invariant mismatch",
          "struct Dog { name: string; }\n"
          "struct Animal { name: string; }\n"
          "func make_dog(): Dog { return Dog { name: \"d\" }; }\n"
          "let t: task[Animal] = launch make_dog();\n",
          stderr="expected task[Animal], got task[Dog]")

    check("launch lambda task type",
          "let add = func(a: int, b: int): int {\n"
          "  return a + b;\n"
          "};\n"
          "let t: task[int] = launch add(1, 2);\n"
          "std.console.write_line(t.wait());\n",
          stdout="3", not_stderr="type warning")

    check("method result type",
          "struct Box { value: int; }\n"
          "impl Box {\n"
          "  func get(self, x: int): string { return \"ok\"; }\n"
          "}\n"
          "let b: Box = Box { value: 1 };\n"
          "let s: string = b.get(2);\n"
          "let f = b.get;\n"
          "let g: (int) -> string = f;\n"
          "std.console.write_line(s); std.console.write_line(g(3));\n",
          stdout_all=["ok", "ok"], not_stderr="type warning")

    check("task wait builtins",
          "import std;\n"
          "func fetch(x: int): string { return \"ok\"; }\n"
          "let ts: list[task[string]] = [launch fetch(1), launch fetch(2)];\n"
          "let rs: list[string] = std.task.wait_all(ts);\n"
          "let s: string = std.task.wait(launch fetch(3));\n"
          "std.console.write_line(rs); std.console.write_line(s);\n",
          stdout_all=["[ok, ok]", "ok"], not_stderr="type warning")

    check("task detach builtin type",
          "import std;\n"
          "func fetch(): string { return \"ok\"; }\n"
          "let d: task[string] = std.task.detach(launch fetch());\n"
          "let s: string = d.wait();\n"
          "std.console.write_line(s);\n",
          stdout="ok", not_stderr="type warning")

    check("generator element type",
          "import std;\n"
          "func parts() { yield \"hello\"; yield \"world\"; }\n"
          "let g: generator[string] = parts();\n"
          "let xs: list[string] = std.iter.collect(g);\n"
          "std.console.write_line(xs);\n",
          stdout="[hello, world]", not_stderr="type warning")

    check("generator element mismatch",
          "import std;\n"
          "func nums() { yield 1; yield 2; }\n"
          "let xs: list[string] = std.iter.collect(nums());\n",
          stderr="type error: expected list[string], got list[int]")

    check("generator for element type",
          "func parts() { yield \"a\"; }\n"
          "for (let x in parts()) {\n"
          "  let xs: list[int] = [x];\n"
          "}\n",
          stderr="type error: expected int, got string")

    check("generator next value type",
          "import std;\n"
          "func parts() { yield \"a\"; }\n"
          "let r = std.generator.next(parts());\n"
          "let xs: list[int] = [r[\"value\"]];\n",
          stderr="type error: expected int, got string")

    check("generator lambda and method",
          "import std;\n"
          "let make = func() { yield 1; yield 2; };\n"
          "let g: generator[int] = make();\n"
          "std.console.write_line(std.iter.collect(g));\n"
          "struct Box { n: int; }\n"
          "impl Box {\n"
          "  func nums(self) { yield self.n; yield self.n + 1; }\n"
          "}\n"
          "let b: Box = Box { n: 5 };\n"
          "let h: generator[int] = b.nums();\n"
          "std.console.write_line(std.iter.collect(h));\n",
          stdout_all=["[1, 2]", "[5, 6]"], not_stderr="type warning")

    check("iter generators",
          "import std;\n"
          "func nums() { yield 1; yield 2; yield 3; }\n"
          "let mapped: list[string] = std.iter.collect(\n"
          "  std.iter.map(nums(), func(x: int): string -> str(x)));\n"
          "let filtered: list[int] = std.iter.collect(\n"
          "  std.iter.filter(nums(), func(x: int): bool -> x > 1));\n"
          "std.console.write_line(mapped); std.console.write_line(filtered);\n",
          stdout_all=["[1, 2, 3]", "[2, 3]"], not_stderr="type warning")

    check("generator annotation mismatch",
          "func parts() { yield \"a\"; }\n"
          "let g: generator[int] = parts();\n",
          stderr="type error: expected generator[int], got generator[string]")

    check("generator suspension",
          "import std;\n"
          "func gen() {\n"
          "  std.task.sleep(1).wait();\n"
          "  yield 1;\n"
          "  yield 2;\n"
          "}\n"
          "let g: generator[int] = gen();\n"
          "let xs: list[int] = std.iter.collect(g);\n"
          "std.console.write_line(xs);\n",
          stdout="[1, 2]", not_stderr="type warning")

    check("generator yielded values",
          "import std;\n"
          "func fetch(x: int): int { return x * 2; }\n"
          "func gen() {\n"
          "  yield 1;\n"
          "  yield fetch(3);\n"
          "}\n"
          "let xs: list[int] = std.iter.collect(gen());\n"
          "std.console.write_line(xs);\n",
          stdout="[1, 6]", not_stderr="type warning")

    check("generator send type inference",
          "import std;\n"
          "func echo() {\n"
          "  let x: string = yield \"a\";\n"
          "  yield x + \"!\";\n"
          "}\n"
          "let g: generator[string, string] = echo();\n"
          "std.console.write_line(std.generator.next(g, \"hi\"));\n"
          "std.console.write_line(std.generator.next(g, \"!\"));\n",
          stdout_all=["a", "!!"], not_stderr="type warning")

    check("generator send value mismatch",
          "import std;\n"
          "func echo() {\n"
          "  let x: string = yield \"a\";\n"
          "  yield x;\n"
          "}\n"
          "std.generator.next(echo(), 1);\n",
          stderr="type error: expected string, got int")

    check("generator send type from an unannotated binding",
          "func takes_string(v: string) {}\n"
          "func g() {\n"
          "  let x = yield 1;\n"
          "  takes_string(x);\n"
          "}\n"
          "let gen: generator[int, int] = g();\n",
          stderr="type error: expected generator[int, int], got generator[int, string]")

    check("generator declared yield and send",
          "import std;\n"
          "func typed(): generator[int, string] {\n"
          "  yield 1;\n"
          "  let x = yield 2;\n"
          "  yield (x).length();\n"
          "}\n"
          "let g: generator[int, string] = typed();\n"
          "std.console.write_line(std.generator.next(g, \"ok\"));\n",
          stdout="1", not_stderr="type warning")

    check("generator declared yield mismatch",
          "func g(): generator[int, string] {\n"
          "  yield \"a\";\n"
          "}\n",
          stderr="type error: expected int, got string")

    check("pair indexing and destructuring",
          "import std;\n"
          "let p: pair[int, string] = (1, \"a\");\n"
          "let xs: list[int] = [p[0]];\n"
          "let ys: list[string] = [p[1]];\n"
          "let [n, s] = p;\n"
          "let zs: list[int] = [n];\n"
          "let ws: list[string] = [s];\n"
          "std.console.write_line(xs); std.console.write_line(ys); std.console.write_line(zs); std.console.write_line(ws);\n",
          stdout_all=["[1]", "[a]", "[1]", "[a]"], not_stderr="type warning")

    check("pair literal mismatch",
          "let p: pair[int, string] = (\"a\", 1);\n",
          stderr="type error: expected int, got string")

    check("pair length mismatch",
          "let p: pair[int, string] = (1, \"a\", true);\n",
          stderr="type error: pair expects 2 element(s), got 3")

    check("zip pair type",
          "import std;\n"
          "let pairs: list[pair[int, string]] = "
          "std.list.zip([1, 2], [\"a\", \"b\"]);\n"
          "let first = pairs[0];\n"
          "let xs: list[int] = [first[0]];\n"
          "let ys: list[string] = [first[1]];\n"
          "std.console.write_line(xs); std.console.write_line(ys);\n",
          stdout_all=["[1]", "[a]"], not_stderr="type warning")

    check("items and enumerate pair types",
          "import std;\n"
          "let items: list[pair[string, int]] = "
          "std.dict.items({\"a\": 1});\n"
          "let e: generator[pair[int, int]] = "
          "std.iter.enumerate([10, 20]);\n"
          "std.console.write_line(items); std.console.write_line(std.iter.collect(e));\n",
          stdout_all=["[(a, 1)]", "[(0, 10), (1, 20)]"],
          not_stderr="type warning")

    check("union values",
          "import std;\n"
          "let x: union[int, string] = 1;\n"
          "x = \"a\";\n"
          "let xs = [1, \"a\"];\n"
          "let ys: list[union[int, string]] = xs;\n"
          "std.console.write_line(ys);\n",
          stdout="[1, a]", not_stderr="type warning")

    check("union mismatch",
          "import std;\n"
          "let x: union[int, string] = true;\n",
          stderr="type error: expected union[int, string], got bool")

    check("union function parameter",
          "func f(x: union[int, string]) { }\n"
          "f(1);\n"
          "f(\"a\");\n"
          "f(true);\n",
          stderr="type error: expected union[int, string], got bool")

    check("nullable union matches optional",
          "let a: int? = null;\n"
          "let b: union[int, null] = a;\n"
          "let c: int? = b;\n"
          "let d: union[int, null];\n"
          "let e: union[int, string, null];\n"
          "std.console.write_line(a); std.console.write_line(b); std.console.write_line(c); std.console.write_line(d); std.console.write_line(e);\n",
          stdout_all=["null", "null", "null", "null", "null"],
          not_stderr="type warning")

    check("nullable union function type",
          "func f(x: int?): int? -> x;\n"
          "let g: (union[int, null]) -> union[int, null] = f;\n"
          "std.console.write_line(g(1));\n",
          stdout="1", not_stderr="type warning")

    check("nullable union runtime check",
          "func f(x: union[int, null]) { std.console.write_line(x); }\n"
          "let a: any = true;\n"
          "f(a);\n",
          stderr="runtime error: function f argument 1 (x) expects int?, got bool")

    check("nullable union suffix accepts null",
          "func f(x: union[int, string]?) {\n"
          "  if (x == null) { std.console.write_line(\"null\"); }\n"
          "  else if (x is int) { std.console.write_line(\"int\"); }\n"
          "  else { std.console.write_line(\"string\"); }\n"
          "}\n"
          "let y: union[int, string]?;\n"
          "f(null); f(1); f(\"s\");\n"
          "std.console.write_line(y);\n",
          stdout_all=["null", "int", "string", "null"],
          not_stderr="type warning")

    check("union is narrowing",
          "func use_int(v: int) { }\n"
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  if (x is int) { use_int(x); }\n"
          "  else { use_string(x); }\n"
          "}\n",
          not_stderr="type warning")

    check("union is narrowing mismatch",
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  if (x is int) { use_string(x); }\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("union negation and and narrowing",
          "func use_int(v: int) { }\n"
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  if (!(x is int)) { use_string(x); }\n"
          "  else { use_int(x); }\n"
          "  if (x is int && x > 0) { use_int(x); }\n"
          "}\n",
          not_stderr="type warning")

    check("union match narrowing",
          "func use_int(v: int) { }\n"
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  match (x) {\n"
          "    case is int => use_int(x);\n"
          "    case is string => use_string(x);\n"
          "  };\n"
          "  match (x) {\n"
          "    case is int => use_int(x);\n"
          "    default => use_string(x);\n"
          "  };\n"
          "}\n",
          not_stderr="type warning")

    check("union match narrowing mismatch",
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  match (x) {\n"
          "    case is int => use_string(x);\n"
          "    default => 0;\n"
          "  };\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("field path narrowing",
          "func use_int(v: int) { }\n"
          "func use_string(v: string) { }\n"
          "struct Box { value: union[int, string]; }\n"
          "struct Outer { box: Box; }\n"
          "func f(b: Box) {\n"
          "  if (b.value is int) { use_int(b.value); }\n"
          "  else { use_string(b.value); }\n"
          "  match (b.value) {\n"
          "    case is int => use_int(b.value);\n"
          "    default => use_string(b.value);\n"
          "  };\n"
          "}\n"
          "func g(o: Outer) {\n"
          "  if (o.box.value is int) { use_int(o.box.value); }\n"
          "}\n",
          not_stderr="type warning")

    check("field path narrowing mismatch",
          "func use_string(v: string) { }\n"
          "struct Box { value: union[int, string]; }\n"
          "func f(b: Box) {\n"
          "  if (b.value is int) { use_string(b.value); }\n"
          "}\n",
          stderr="type error: expected string, got int")

    check("field path invalidation",
          "func use_int(v: int) { }\n"
          "struct Box { value: union[int, string]; }\n"
          "impl Box { func clear(self) { } }\n"
          "func f(b: Box) {\n"
          "  if (b.value is int) {\n"
          "    b.clear();\n"
          "    use_int(b.value);\n"
          "  }\n"
          "}\n",
          stderr="type error: expected int, got union[int, string]")

    check("union or negative narrowing",
          "func use_string(v: string) { }\n"
          "func f(x: union[int, string]) {\n"
          "  if (x is int || x is int) { }\n"
          "  else { use_string(x); }\n"
          "}\n",
          not_stderr="type warning")

    check("flat union three members",
          "import std;\n"
          "let x: union[int, string, bool] = 1;\n"
          "x = \"a\";\n"
          "x = true;\n"
          "let xs = [1, \"a\", true];\n"
          "let ys: list[union[int, string, bool]] = xs;\n"
          "let z: union[int, string, bool, null] = null;\n"
          "std.console.write_line(ys); std.console.write_line(z);\n",
          stdout_all=["[1, a, true]", "null"], not_stderr="type warning")

    check("flat union narrowing",
          "func use_sb(v: union[string, bool]) { }\n"
          "func f(x: union[int, string, bool]) {\n"
          "  if (x is int) { }\n"
          "  else { use_sb(x); }\n"
          "  match (x) {\n"
          "    case is int => 0;\n"
          "    default => use_sb(x);\n"
          "  };\n"
          "}\n",
          not_stderr="type warning")

    check("pipe union type sugar",
          "import std;\n"
          "let x: int | string = 1;\n"
          "x = \"a\";\n"
          "let y: union[int, string] = x;\n"
          "let z: int | string | bool = true;\n"
          "let xs: list[int | string] = [1, \"a\"];\n"
          "std.console.write_line(y); std.console.write_line(z); std.console.write_line(xs);\n",
          stdout_all=["a", "true", "[1, a]"], not_stderr="type warning")

    check("pipe union type sugar mismatch",
          "let x: int | string = true;\n",
          stderr="type error: expected union[int, string], got bool")

    check("pipe union sugar nullable forms",
          "import std;\n"
          "let a: (int | string)? = null;\n"
          "a = 1;\n"
          "let b: int | string? = null;\n"
          "b = \"a\";\n"
          "let c: union[int, string, null] = a;\n"
          "let xs: list[int | string]? = null;\n"
          "let ys: list[int | string?] = [1, \"a\", null];\n"
          "std.console.write_line(a); std.console.write_line(b); std.console.write_line(c);\n"
          "std.console.write_line(xs); std.console.write_line(ys);\n",
          stdout_all=["1", "a", "1", "null", "[1, a, null]"],
          not_stderr="type warning")

    check("pipe union sugar keeps generic constraint or",
          "import std;\n"
          "struct Box[T int | string] { value: T; }\n"
          "let a = Box[int] { value: 1 };\n"
          "let b = Box[string] { value: \"x\" };\n"
          "let c = Box[int | string] { value: \"y\" };\n"
          "std.console.write_line(a.value); std.console.write_line(b.value);\n"
          "std.console.write_line(c.value);\n",
          stdout_all=["1", "x", "y"], not_stderr="type warning")

    check("pipe union sugar function type",
          "import std;\n"
          "func apply(f: (int | string) -> int, x: int | string): int {\n"
          "  return f(x);\n"
          "}\n"
          "let g: (int) -> int = func(x: int): int -> x * 2;\n"
          "std.console.write_line(str(apply(func(x: int | string): int -> 4, 1)));\n"
          "std.console.write_line(str(g(3)));\n",
          stdout_all=["4", "6"], not_stderr="type warning")

    check("pipe union sugar macro type fragment",
          "macro cast(T: type, v: expr) { let x = #v as #T; return x; }\n"
          "func test(): int | string | null {\n"
          "  return cast!(type((int | string)?), null);\n"
          "}\n"
          "std.console.write_line(str(test()));\n",
          stdout="null", not_stderr="type error")

    check("flat pair arity rejected",
          "let p: pair[int, string, bool] = (1, \"a\", true);\n",
          stderr="type error: type pair expects 2 type argument(s)")

    check("tuple literal inference",
          "let p = (1, \"a\");\n"
          "let t = (1, \"a\", true);\n"
          "let xs: list[int] = [p[0]];\n"
          "let ys: list[string] = [p[1]];\n"
          "let zs: list[bool] = [t[2]];\n"
          "let [a, b] = p;\n"
          "let [c, d, e] = t;\n"
          "std.console.write_line(xs); std.console.write_line(ys); std.console.write_line(zs); std.console.write_line(a); std.console.write_line(e);\n",
          stdout_all=["[1]", "[a]", "[true]", "1", "true"],
          not_stderr="type warning")

    check("tuple type annotations",
          "let p: pair[int, string] = (1, \"a\");\n"
          "let t: tuple[int, string, bool] = (1, \"a\", true);\n"
          "std.console.write_line(p); std.console.write_line(t);\n",
          stdout_all=["(1, a)", "(1, a, true)"], not_stderr="type warning")

    check("tuple length mismatch",
          "let t: tuple[int, string] = (1, \"a\", true);\n",
          stderr="type error: tuple expects 2 element(s), got 3")

    check("tuple function argument",
          "func use(p: pair[int, string]) { }\n"
          "use((1, \"a\"));\n"
          "use((1, 2));\n",
          stderr="type error: expected string, got int")

    check("tuple call boundary",
          "func id(v: pair[int, string]): pair[int, string] {\n"
          "  return v;\n"
          "}\n"
          "let p: pair[int, string] = id((1, \"a\"));\n"
          "std.console.write_line(p);\n",
          stdout="(1, a)", not_stderr="type warning")

    check("tuple match subject",
          "match (1, \"a\") {\n"
          "  case [n, s] => std.console.write_line(n);\n"
          "  default => std.console.write_line(\"no\");\n"
          "};\n",
          stdout="1")

    check("opaque userdata types",
          "import std;\n"
          "func check() {\n"
          "  let l: tcp_listener = std.net.tcp_listen(\"127.0.0.1\", 0);\n"
          "  let cl: listener = l;\n"
          "  let addr: dict[string, any] = std.net.local_addr(l);\n"
          "  let s: tcp_socket = std.net.tcp_connect(\n"
          "    \"127.0.0.1\", addr[\"port\"]);\n"
          "  let cs: socket = s;\n"
          "  let u: udp_socket = std.net.udp_bind(\"127.0.0.1\", 0);\n"
          "  let cu: socket = u;\n"
          "  let st: stream = std.fs.open(\"/tmp/x\", std.fs.OpenMode.Write);\n"
          "  let buf: stream = std.io.buffered(st, {\"size\": 1024});\n"
          "  let wt: websocket =\n"
          "    std.websocket.connect_async(\"ws://x\");\n"
          "}\n",
          not_stderr="type warning")

    check("file is a concrete stream handle",
          "import std;\n"
          "func check() {\n"
          "  let f: file = std.fs.open(\"/tmp/x\", std.fs.OpenMode.Write);\n"
          "  let s: stream = f;\n"
          "}\n",
          not_stderr="type warning")

    check("stream is not a file handle",
          "import std;\n"
          "func check() {\n"
          "  let s: stream =\n"
          "    std.io.buffered(std.fs.open(\"/tmp/x\", std.fs.OpenMode.Write), {\"size\": 4});\n"
          "  let f: file = s;\n"
          "}\n",
          stderr="type error: expected file, got stream")

    check("file read and read_text nullable types",
          "import std;\n"
          "func check() {\n"
          "  let f: file = std.fs.open(\"/tmp/x\", std.fs.OpenMode.Read);\n"
          "  let b: bytes? = std.io.read(f, 16);\n"
          "  let s: string? = std.io.read_text(f, 16);\n"
          "}\n",
          not_stderr="type warning")

    check("encoding error mode argument is statically checked",
          "import std;\n"
          "func check() {\n"
          "  let s: string = std.encoding.decode(\n"
          "    std.bytes.from_hex(\"ff\"), \"utf-8\", \"replace\");\n"
          "}\n",
          stderr="expected ErrorMode, got string")

    check("encoding error mode argument accepts enum",
          "import std;\n"
          "func check() {\n"
          "  let s: string = std.encoding.decode(\n"
          "    std.bytes.from_hex(\"ff\"), \"utf-8\",\n"
          "    std.encoding.ErrorMode.Replace);\n"
          "  let b: bytes = std.encoding.encode(\n"
          "    s, \"utf-8\", std.encoding.error_mode(\"ignore\"));\n"
          "}\n",
          not_stderr="type warning")

    check("io seek whence helper returns SeekWhence",
          "import std;\n"
          "func check() {\n"
          "  let w = std.io.seek_whence(\"end\");\n"
          "  let tag: string = std.enum.tag(w);\n"
          "}\n",
          not_stderr="type warning")

    check("file eof and close bool types",
          "import std;\n"
          "func check() {\n"
          "  let f: file = std.fs.open(\"/tmp/x\", std.fs.OpenMode.Read);\n"
          "  let e: bool = std.io.eof(f);\n"
          "  let c: bool = std.io.close(f);\n"
          "}\n",
          not_stderr="type warning")

    check("file and fs async value result types",
          "import std;\n"
          "func check() {\n"
          "  let path = \"/tmp/x\";\n"
          "  let f: file = std.fs.open(path, std.fs.OpenMode.Read);\n"
          "  let t1: bytes? = std.io.read_async(f, 16);\n"
          "  let t2: bytes = std.fs.read_bytes_async(path, {});\n"
          "  let t3: string = std.fs.read_text_async(path, {});\n"
          "}\n",
          not_stderr="type error")

    check("fs watcher and event types",
          "import std;\n"
          "func check() {\n"
          "  let w: watcher = std.fs.watch(\"/tmp\", {});\n"
          "  let one_arg: watcher = std.fs.watch(\"/tmp\");\n"
          "  let e: list[dict[string, any]] = w.events(10);\n"
          "  let t: list[dict[string, any]] = w.events_async(10);\n"
          "  let c: bool = w.close();\n"
          "}\n",
          not_stderr="type warning")

    check("fs watcher gradual any",
          "import std;\n"
          "func check() {\n"
          "  let w: any = std.fs.watch(\"/tmp\", {});\n"
          "  w.events(10);\n"
          "  w.events_async(10);\n"
          "  w.close();\n"
          "}\n",
          not_stderr="type warning")

    check("fs watcher is not a file handle",
          "import std;\n"
          "func check() {\n"
          "  let w: file = std.fs.watch(\"/tmp\", {});\n"
          "}\n",
          stderr="type error: expected file, got watcher")

    check("fs watcher event list type mismatch",
          "import std;\n"
          "func check() {\n"
          "  let w = std.fs.watch(\"/tmp\", {});\n"
          "  let e: list[int] = w.events(10);\n"
          "}\n",
          stderr="type error: expected list[int], got list[dict[string, any]]")

    check("fs watcher events timeout type mismatch",
          "import std;\n"
          "func check() {\n"
          "  let w = std.fs.watch(\"/tmp\", {});\n"
          '  w.events("x");\n'
          "}\n",
          stderr="type error: expected int, got string")

    check("io read_async result type mismatch",
          "import std;\n"
          "func check() {\n"
          "  let f: file = std.fs.open(\"/tmp/x\", std.fs.OpenMode.Read);\n"
          "  let t: file = std.io.read_async(f, 16);\n"
          "}\n",
          stderr="type error: expected file, got bytes?")

    check("removed fs read_file name",
          'import std;\nstd.fs.read_file("x")\n',
          stderr="key not found")
    check("removed fs write_file name",
          'import std;\nstd.fs.write_file("x", "y")\n',
          stderr="key not found")
    check("removed fs append_file name",
          'import std;\nstd.fs.append_file("x", "y")\n',
          stderr="key not found")
    check("removed fs remove_all name",
          'import std;\nstd.fs.remove_all("x")\n',
          stderr="key not found")
    check("removed fs temp_dir name",
          "import std;\nstd.fs.temp_dir()\n",
          stderr="key not found")
    check("removed fs read handle name", "import std;\nstd.fs.read(1)\n",
          stderr="key not found")
    with tempfile.TemporaryDirectory() as tmp:
        read_path = os.path.join(tmp, "ski-typecheck-read.txt")
        quoted_read_path = read_path.replace("\\", "\\\\")
        check("removed fs read handle on opened file",
              'import std;\n'
              f'std.fs.write_text("{quoted_read_path}", "x");\n'
              f'let f = std.fs.open("{quoted_read_path}", std.fs.OpenMode.Read);\n'
              'std.fs.read(f, 16);\n',
              stderr="key not found")
    check("removed fs write handle name",
          'import std;\nstd.fs.write(1, "x")\n',
          stderr="key not found")
    check("removed fs seek handle name", "import std;\nstd.fs.seek(1, 0)\n",
          stderr="key not found")
    check("removed fs tell handle name", "import std;\nstd.fs.tell(1)\n",
          stderr="key not found")
    check("removed fs eof handle name", "import std;\nstd.fs.eof(1)\n",
          stderr="key not found")
    check("removed fs close handle name", "import std;\nstd.fs.close(1)\n",
          stderr="key not found")
    check("removed fs flush handle name", "import std;\nstd.fs.flush(1)\n",
          stderr="key not found")
    check("removed fs file_read_bytes name",
          "import std;\nstd.fs.file_read_bytes(1)\n",
          stderr="key not found")
    check("removed fs file_write_bytes name",
          "import std;\nstd.fs.file_write_bytes(1, 1)\n",
          stderr="key not found")
    check("removed std.path.AUTO name",
          "import std.path;\npath.AUTO;\n",
          stderr="key not found")
    check("removed std.path.detect name",
          "import std.path;\npath.detect(\"a/b\");\n",
          stderr="key not found")
    check("removed std.path.host name",
          "import std.path;\npath.host();\n",
          stderr="key not found")
    check("removed std.path.join_list name",
          "import std.path;\npath.join_list([\"a\", \"b\"], {});\n",
          stderr="key not found")
    check("removed fs path_join name",
          "import std;\nstd.fs.path_join(\"a\", \"b\")\n",
          stderr="key not found")
    check("path.join rejects string parts",
          "import std.path;\npath.join(\"a\", \"b\");\n",
          stderr="list")
    check("path.absolute requires explicit cwd",
          "import std.path;\npath.absolute(\"x\");\n",
          stderr="cwd is required")
    check("mkdir rejects boolean options",
          'import std;\nstd.fs.mkdir("/tmp/ski-typecheck-fs", true)\n',
          stderr="type error: expected dict[string, any], got bool")
    check("exists is not an integer",
          'import std;\nstd.fs.exists("/tmp/ski-typecheck-fs") + 1\n',
          stderr="cannot add bool and int")

    check("opaque userdata mismatch",
          "import std;\n"
          "func check() {\n"
          "  let s: socket = std.net.tcp_connect(\"127.0.0.1\", 1);\n"
          "  let tcp: tcp_socket = s;\n"
          "}\n",
          stderr="type error: expected tcp_socket, got socket")

    check("thread channel static types",
          "import std;\n"
          "func check() {\n"
          "  let ends: pair[endpoint, endpoint] = std.thread.Channel(2);\n"
          "  let unbounded: pair[endpoint, endpoint] =\n"
          "    std.thread.Channel.unbounded();\n"
          "  let parent: endpoint = ends[0];\n"
          "  let concrete: thread_endpoint = ends[1];\n"
          "  let msg: thread_message = std.thread.Message.from({\"x\": 1});\n"
          "  let sent: bool = parent.try_send(msg);\n"
          "  let reply: dict[string, any] = parent.try_recv();\n"
          "  let any_msg: any = msg;\n"
          "  let gradual: thread_message = any_msg;\n"
          "}\n",
          not_stderr="type warning")

    check("endpoint capability rejects message",
          "import std;\n"
          "func check() {\n"
          "  let msg = std.thread.Message.from(1);\n"
          "  let ep: endpoint = msg;\n"
          "}\n",
          stderr="type error: expected endpoint, got thread_message")

    check("endpoint capability rejects reverse conversion",
          "import std;\n"
          "func check() {\n"
          "  let ends = std.thread.Channel(1);\n"
          "  let ep: endpoint = ends[0];\n"
          "  let raw: thread_endpoint = ep;\n"
          "}\n",
          stderr="type error: expected thread_endpoint, got endpoint")

    check("thread select rejects non-endpoint list",
          "import std;\n"
          "func check() {\n"
          "  let endpoints: list[endpoint] = [1];\n"
          "}\n",
          stderr="expected endpoint, got int")

    check("worker and thread jobs share the job capability",
          "import std;\n"
          "func check() {\n"
          "  let pool: worker_pool = std.worker.pool(1, \"worker.ski\");\n"
          "  let job: worker_job = std.worker.submit(pool, \"echo\", [1]);\n"
          "  let generic: job = job;\n"
          "  let value: any = std.worker.wait(job);\n"
          "  let threads = std.thread.pool(1, \"worker.ski\");\n"
          "  let future: thread_future = threads.submit(1);\n"
          "  let future_job: job = future;\n"
          "}\n",
          not_stderr="type warning")

    check("job capability rejects reverse conversion",
          "import std;\n"
          "func check() {\n"
          "  let threads = std.thread.pool(1, \"worker.ski\");\n"
          "  let future = threads.submit(1);\n"
          "  let generic: job = future;\n"
          "  let raw: thread_future = generic;\n"
          "}\n",
          stderr="expected thread_future, got job")

    check("worker call rejects invalid timeout type",
          "import std;\n"
          "func check() {\n"
          "  let pool = std.worker.pool(1, \"worker.ski\");\n"
          "  pool.call(\"echo\", [1], \"soon\");\n"
          "}\n",
          stderr="expected int, got string")

    check("process concrete and capability types",
          "import std;\n"
          "func check() {\n"
          "  let entry = std.bytes.from_string(\"entry\");\n"
          "  let h: process = std.process.spawn_entry(\n"
          "    entry, std.thread.Message.from({}));\n"
          "  let handle: process_handle = h;\n"
          "  let status: int = std.process.wait(handle);\n"
          "  let output: string = std.process.command(\"echo ok\");\n"
          "  let code: int = std.process.command_status(\"true\");\n"
          "  let piped: dict[string, any] = std.process.spawn_pipe(\"cat\");\n"
          "}\n",
          not_stderr="type warning")

    check("process capability rejects reverse conversion",
          "import std;\n"
          "func check() {\n"
          "  let entry = std.bytes.from_string(\"entry\");\n"
          "  let h: process = std.process.spawn_entry(\n"
          "    entry, std.thread.Message.from({}));\n"
          "  let handle: process_handle = h;\n"
          "  let raw: process = handle;\n"
          "}\n",
          stderr="expected process, got process_handle")

    check("process_io is not a stream",
          "import std;\n"
          "func check() {\n"
          "  let target: dict[string, any] = {};\n"
          "  let io: process_io = std.process.io(target);\n"
          "  let s: stream = io;\n"
          "}\n",
          stderr="expected stream, got process_io")

    check("process wait rejects known invalid target",
          "import std;\n"
          "func check() {\n"
          "  std.process.wait(\"not a process\");\n"
          "}\n",
          stderr="got string")

    check("process wait keeps any gradual",
          "import std;\n"
          "func check() {\n"
          "  let target: any = 42;\n"
          "  std.process.wait(target);\n"
          "}\n",
          env=WARN_ENV,
          not_stderr="type warning")

    check("sys capabilities static type",
          "import std;\n"
          "func check() {\n"
          "  let caps: dict[string, any] = std.sys.capabilities();\n"
          "  let schema: any = caps[\"schema\"];\n"
          "}\n",
          not_stderr="type warning")

    check("sys capabilities rejects arguments",
          "import std;\n"
          "std.sys.capabilities(1)\n",
          stderr="expected 0 argument(s), got 1")

    check("thread spawn_script channel option",
          "import std;\n"
          "func check() {\n"
          "  let msg = std.thread.Message.from({\"x\": 1});\n"
          "  let opts = {\"channel\": 1, \"entry\": \"main\"};\n"
          "  let t: thread = std.thread.spawn_script(\"worker.ski\", msg, opts);\n"
          "}\n",
          not_stderr="type warning")

    check("removed thread capabilities name",
          "import std;\n"
          "std.thread.capabilities()\n",
          stderr="key not found")

    check("removed process status name",
          "import std;\n"
          "std.process.status(\"true\")\n",
          stderr="key not found")

    check("removed spawn_script_with_channel name",
          "import std;\n"
          "std.thread.spawn_script_with_channel(\"a\", "
          "std.thread.Message.from({}), 1)\n",
          stderr="key not found")

    check("tcp_send rejects tcp_listener",
          "import std;\n"
          "func check() {\n"
          "  let l = std.net.tcp_listen(\"127.0.0.1\", 0);\n"
          "  std.net.tcp_send(l, \"x\");\n"
          "}\n",
          stderr="type error: expected tcp_socket, got tcp_listener")

    check("tcp_send rejects udp_socket",
          "import std;\n"
          "func check() {\n"
          "  let u = std.net.udp_bind(\"127.0.0.1\", 0);\n"
          "  std.net.tcp_send(u, \"x\");\n"
          "}\n",
          stderr="type error: expected tcp_socket, got udp_socket")

    check("udp_sendto rejects tcp_socket",
          "import std;\n"
          "func check() {\n"
          "  let s = std.net.tcp_connect(\"127.0.0.1\", 1);\n"
          "  std.net.udp_sendto(s, \"x\", \"127.0.0.1\", 1);\n"
          "}\n",
          stderr="type error: expected udp_socket, got tcp_socket")

    check("local_addr accepts udp_socket",
          "import std;\n"
          "func check() {\n"
          "  let u: udp_socket = std.net.udp_bind(\"127.0.0.1\", 0);\n"
          "  let addr: dict[string, any] = std.net.local_addr(u);\n"
          "}\n",
          not_stderr="type warning")

    check("write_all rejects udp_socket",
          "import std;\n"
          "func check() {\n"
          "  let u = std.net.udp_bind(\"127.0.0.1\", 0);\n"
          "  std.io.write_all(u, \"x\");\n"
          "}\n",
          stderr="type error: expected stream, got udp_socket")

    check("builtin async value types",
          "import std;\n"
          "func check() {\n"
          "  let d: dict[string, any] = std.http.get_async(\"http://x\");\n"
          "  let tcp: tcp_socket = std.net.tcp_connect_async(\"127.0.0.1\", 1);\n"
          "  let b: bytes = std.net.tcp_recv_async(tcp, 10);\n"
          "}\n",
          not_stderr="type warning")

    check("direct async launch and await types",
          "import std;\n"
          "func check() {\n"
          "  let t: task[string] = launch std.fs.read_text_async(\"/tmp/x\");\n"
          "  let s: string = await std.fs.read_text_async(\"/tmp/x\");\n"
          "}\n",
          not_stderr="type error")

    check("builtin async value mismatch",
          "import std;\n"
          "func check() {\n"
          "  let t: file = std.http.get_async(\"http://x\");\n"
          "}\n",
          stderr="type error: expected file, "
                 "got dict[string, any]")

    check("task control builtins",
          "import std;\n"
          "func check() {\n"
          "  let t = std.task.sleep(1);\n"
          "  let c = std.task.catch(t);\n"
          "  let r: result[null, error] = c.wait();\n"
          "  let tw: result[null, error] = std.task.try_wait(t);\n"
          "  let ta: result[list[null], error] =\n"
          "    std.task.try_wait_all([t]);\n"
          "  let to: result[null, error] = std.task.timeout(t, 10);\n"
          "  let rl = std.task.rate_limit(10, 2);\n"
          "  let ok: bool = std.task.acquire(rl);\n"
          "}\n",
          not_stderr="type warning")

    check("task try_wait mismatch",
          "import std;\n"
          "func check() {\n"
          "  let t = std.task.sleep(1);\n"
          "  let r: result[string, error] = std.task.try_wait(t);\n"
          "}\n",
          stderr="type error: expected result[string, error], "
                 "got result[null, error]")

    check("local variable shadows function name",
          "import std;\n"
          "func path(g, from, to) { return 1; }\n"
          "func walk(from: int, to: int) {\n"
          "  let path = [to];\n"
          "  let i = 0;\n"
          "  while (i < 1) {\n"
          "    path = path + [from];\n"
          "    i = i + 1;\n"
          "  }\n"
          "  let out: list[int] = std.list.append(\n"
          "    path as list[int], to);\n"
          "  return out;\n"
          "}\n"
          "std.console.write_line(walk(1, 2));\n",
          stdout="[2, 1, 2]")

    check("map infers expression lambda result",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          "let ys: list[int] = std.list.map(xs, x -> x * 2);\n"
          'ys[0] = "a";\n',
          stderr="type error: expected int, got string")

    check("map result type mismatch",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          'let ys: list[int] = std.list.map(xs, func(x: int) -> "a");\n',
          stderr="type error: expected list[int], got list[string]")

    check("zip second argument must be list",
          "import std;\n"
          "let xs: list[int] = [1];\n"
          "let ys = std.list.zip(xs, 1);\n",
          stderr="type error: expected list, got int")

    with tempfile.TemporaryDirectory() as tmp:
        pkg_dir = os.path.join(tmp, "app")
        os.makedirs(pkg_dir)
        with open(os.path.join(pkg_dir, "aa.ski"), "w",
                  encoding="utf-8") as f:
            f.write(
                "package aa {\n"
                "  export func make(n: int): list[int] {\n"
                "    return [n, n + 1];\n"
                "  }\n"
                "  export func bad(n: int): int { return n; }\n"
                "  export struct P { xs: list[int]; }\n"
                "  impl P {\n"
                "    func add(self, x: int): list[int] {\n"
                "      return self.xs + [x];\n"
                "    }\n"
                "  }\n"
                "  export func make_p(): P { return P { xs: [1] }; }\n"
                "  export let nums: list[int] = [1, 2];\n"
                "  export let nums2 = [3, 4];\n"
                "  export let changed = [1];\n"
                "  changed = [\"x\"];\n"
                "}\n")
        main = os.path.join(tmp, "app", "main.ski")
        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let xs: list[int] = aa.make(1);\n"
                'xs[0] = "a";\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                'aa.bad("x");\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let p: aa.P = aa.make_p();\n"
                'p.add("x");\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let ys: list[int] = aa.nums;\n"
                'ys[0] = "a";\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let ys: list[int] = aa.nums2;\n"
                'ys[0] = "a";\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let p = aa.make_p();\n"
                'p.add("x");\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa as lib;\n"
                "let xs: list[int] = lib.make(1);\n"
                'xs[0] = "a";\n')
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "type error: expected int, got string" in proc.stderr, proc.stderr

        with open(main, "w", encoding="utf-8") as f:
            f.write(
                "import aa;\n"
                "let ys: list[int] = aa.changed;\n")
        proc = run_file(main)
        assert proc.returncode == 1, proc.stderr
        assert "expected list[int], got list[string]" in proc.stderr, proc.stderr

    check("traits hashable constraint rejects list",
          "func f[T Hashable](x: T): T { return x; }\n"
          "f([1, 2]);\n",
          stderr="does not satisfy generic constraint")
    check("traits iterable constraint rejects int",
          "func f[T Iterable](x: T): T { return x; }\n"
          "f(1);\n",
          stderr="does not satisfy generic constraint")
    check("hashable can be used with union",
          "func f[T Hashable | int](x: T): T { return x; }\n"
          "std.console.write_line(str(f(1)) + str(f(\"a\")));\n",
          stdout="1a")
    check("hashable union rejects unmatched type",
          "func f[T Hashable | int](x: T): T { return x; }\n"
          "f([1, 2]);\n",
          stderr="does not satisfy generic constraint")
    check("iterable can be used with union",
          "func f[T Iterable | int](x: T): T { return x; }\n"
          "f(1);\n"
          "f([1, 2]);\n")
    check("iterable union rejects unmatched type",
          "func f[T Iterable | int](x: T): T { return x; }\n"
          "f(1.5);\n",
          stderr="does not satisfy generic constraint")
    check("iterable proto rejects list-returning iter",
          "struct A { func iter(self): list[int] { return [1]; } }\n"
          "func f[T Iterable](x: T): T { return x; }\n"
          "f(A {});\n",
          stderr="does not satisfy generic constraint")
    check("hashable let annotation rejects list",
          "let x: Hashable = [1, 2];\n",
          stderr="expected Hashable, got list[int]")
    check("iterable let annotation rejects int",
          "let x: Iterable = 1;\n",
          stderr="expected Iterable, got int")
    check("for in user iterable requires generator return",
          "struct B { xs: list[int]; "
          "func iter(self): list[int] { return self.xs; } }\n"
          "for x in (B { xs: [1] }) { }\n",
          stderr="does not implement Iterable; iter must return generator[T]")
    check("for in user type without iter",
          "struct N { x: int; }\n"
          "for x in (N { x: 1 }) { }\n",
          stderr="is not iterable")
    check("iterable let annotation checks element type",
          'let x: Iterable[int] = ["a"];\n',
          stderr="expected Iterable[int], got list[string]")

    proc = run(
        "func f(a: int, b: string) { return a; }\n"
        'f("x", 1);\n')
    assert proc.stderr.count("type error:") == 1, proc.stderr

    # Embedded std packages skip the checker at startup for speed.  The
    # SKI_TYPECHECK_EMBEDDED override keeps them covered by this suite.
    embedded_env = dict(os.environ, SKI_TYPECHECK="strict",
                        SKI_TYPECHECK_EMBEDDED="1")
    proc = run("import web.web;\n"
               "import auth.auth as auth;\n"
               "import std.cache;\n"
               "import std.kv;\n"
               "import fsm.fsm as fsm;\n"
               'std.console.write_line("ok");\n',
               env=embedded_env)
    assert proc.returncode == 0, proc.stderr
    assert "type error" not in proc.stderr, proc.stderr
    assert "ok" in proc.stdout, proc.stdout
