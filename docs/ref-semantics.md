# ref / weak 语义

本文是 `ref T` / `weak T` 的行为总表。语法细节见
[SYNTAX.md](../SYNTAX.md)，容器下标规则见
[wrapper-indexing.md](wrapper-indexing.md)，教程示例见
[tutorial.md](tutorial.md)。

## 1. 值模型

- `ref T` / `weak T` 是静态类型；运行时是 `T_userdata` 句柄，指向线程本地
  registry 中的 `ref_object`。
- `ref` 对象由 GC 管理；普通值仍使用引用计数 + COW。
- 复制 `ref` 只复制句柄，不复制目标：
  `let b = a;` 后两者指向同一目标。
- `a = b;` 重新绑定 `a`；替换目标内容用 `a.* = v` 或 `std.ref.set(a, v)`。
- `ref.*` / `std.ref.get` 返回目标快照；`std.ref.snapshot` 用于跨线程传输。
- `weak T` 不保活目标，通过 generation 失效；写回前必须
  `std.ref.upgrade` 得到 `ref T`。

## 2. 转换方向

| 方向 | 规则 |
|---|---|
| `T` → `ref T` | 隐式包装，复制内容；`as ref T` 除外，它只是断言 |
| `ref T` → `T` | 显式具体 `T` 目标自动解包为目标快照；`T?`（包括 `int?`、`list[int]?` 等可空值类型）同样解包；无标注保持 `ref T` |

ref 存入 union 目标时：若 union 有成员直接接受句柄（例如 `ref T`，或右值本身就是 `ref P` 时的协议成员 `P`），保持 ref；仅“结构上满足协议”不会优先于具体成员。否则解包，并在多个具体成员匹配时选择最具体的那个（可赋给其余所有匹配成员），只有最具体成员不唯一时才报错。
| `ref T` → `ref U` | 内层类型匹配 |
| `ref T` → `weak U` | 允许 |
| `weak T` → `ref T` | 只能 `std.ref.upgrade` |
| `ref T` → 协议 `P` | 目标满足 `P` 时允许 |
| `ref T` → `union[...]` | 只匹配显式的 `ref T` 成员 |

运行时 store coercion 与静态检查一致：把 ref 存入具体 struct / enum 槽位会解包为目标快照（显式具体类型，含 `T?`）。

容器规则：

- 容器**字面量构造**按目标元素类型解包：`let xs: list[S] = [r];`、`let d: dict[string, S] = {"a": r};`；
- 整体容器赋值不做逐元素转换：`list[ref S]` 不能赋给 `list[S]`；
- 元素写入不解包：`xs[0] = r`、`xs.append(r)` 仍要求 `ref S` 元素类型或显式 `r.*`。

## 3. 协议分类

| 协议 | `ref T` 的匹配方式 |
|---|---|
| 用户自定义 `proto` | 解包目标 |
| `Lockable` / `RpcClient` / `RpcJob` / `RpcServer` | 解包目标 |
| `Iterable` | 解包目标 |
| `Hashable` | 解包目标（纯 hash 能力）；ref 作 key 时按目标值快照 |
| `Keyable` | 解包目标（key 契约）；`weak` 不满足 |
| `Callable` | 解包目标；ref 可调用 |

`[T Iterable]`、`for`、`std.iter.*` 与 `x is Iterable` 使用同一规则。
`Hashable` 在 `is`、`[T Hashable]` 和 `std.meta.implements` 中按目标判断。
强 `ref` 进入 dict/set key 位置时按目标值快照处理（`weak` 仍需先升级）。

## 4. 迭代

- 强 `ref T` 在 `T` 可迭代时可迭代：
  - `for x in r`；
  - 双变量 `for k, v in r`；
  - `std.iter.collect` / `map` / `filter` 等。
- 迭代时解包一层强 ref，目标为 struct 时以共享 payload 的视图迭代。
- `weak T` 不自动升级，需要先 `std.ref.upgrade`。

## 5. `is` 与模式

- `x is T`：
  - 普通类型（`int` / `list` / struct / 结构式 proto / `Lockable` 等）检查目标；
  - `Hashable` 检查目标；
  - `Iterable` / `Callable` 检查目标；
  - `x is ref T` / `x is weak T` 检查句柄本身。
- `x is T` 收窄到 `T` 时可能丢失 ref 信息；`x is ref T` 保留。
- 模式中的 `case is T` 使用同一解包规则；容器模式（`case S { ... }`、`case [a, b]`、`case {k: v}`）对强 ref 也会先解包目标，再做只读匹配。
- `weak T` 的 `is T` 需要先升级；`is weak T` 直接检查句柄。

## 6. 相等性与 key

- 强 `ref` 的 `==` 按目标值比较：两个不同句柄指向相等值时相等，ref 与同值普通值也比较相等。
- 循环 ref 图使用 bisimulation（已访问句柄对）比较，不会因环而无限递归。
- `weak` 句柄在目标存活时按目标值比较（包括与强 ref 或普通值比较）；目标失效后只与观察身份相同的 weak 相等，且不等于 `null`。
- `Hashable` 表示目标值可哈希，与 ref 在 key 位置的判定一致。
- 强 `ref` 可以作 `dict` / `set` key：插入和查找按目标值快照；`weak` 不能直接作 key，需要先 `std.ref.upgrade`。
- 目标在插入后被修改时，旧 key 不再匹配（与 struct key 的快照语义相同）。
- `ref` / `weak` 不能跨线程发送；使用 `std.ref.snapshot()` 或 owner 线程
  消息协议。
- `ref T` 没有默认值，必须初始化；`ref T?` 默认为 `null`。
- `?` 绑定整个 `ref T`：`ref T? == (ref T)?`，即**可空 ref**，不是“ref 指向可空值”。
  指向可空值的非空 ref 写成 `ref union[T, null]`（或 `ref Box[T?]`）；
  `ref (T?)` 目前不支持。

## 7. union / intersection / 泛型

- `ref T` 是 union 的普通成员：`union[ref T, int]`。
- 已知不一致（暂不修复）：`union[int, number]` 与 `number` 在静态上互相可
  赋值，但运行时对强 ref 的处理不同。前者按 union 成员选择最具体成员，
  `ref int` 可以解包存储；后者是非 named 标量目标，不解包，会报
  `expects number, got ref`。因此注解层不做包含关系化简
  （`docs/type-inference-plan.md` 8.1.2）；需要这种存储时保留显式 union，
  或先写 `r.*` 读取目标。
- `union[T, int]` 不再隐式接受 `ref T`；先显式读取或使用
  `union[ref T, int]`。
- `A & B` 中 ref 只作为协议成员匹配，例如 `ref A & B`。
- `Box[ref S]` 是合法类型实参，泛型实例保持 invariant。
- `ref T` 作为泛型实参时，协议约束按第 3 节规则判断。

## 8. 方法分派与写回

- `r.method()` 按目标类型分派；`&self` 方法写回目标。
- 通过 ref 调用容器方法时，返回容器的方法把结果写回共享目标；
  `std.inplace` 是显式辅助层。
- `pop*` 这类返回 envelope 的方法暂不支持通过 ref 方法写回。

## 9. 快速自检

```text
r = ref(Point { x: 1 });

r is Point                 // true
r is ref Point             // true
r is Hashable              // true（目标可哈希）
r == ref(Point { x: 1 })    // true（值比较）
let p: Point = r           // 显式具体类型：自动解包为目标快照
let kept = r               // 无标注：保持 ref Point
let p: Point = r.*         // 正确
let rp: ref Point = p      // 正确：隐式包装（复制）

rl = ref([1, 2]);
rl is list                 // true
rl is Iterable             // true
rl is Hashable             // false（目标 list 不可哈希）
for x in rl { ... }        // 迭代目标
d[rl]                      // 按目标快照作 key（rl 目标不可哈希时仍报错）

rf = ref(func(x) { return x + 1 });
rf(1)                     // 2：Callable 解包
rf is Callable            // true
```
