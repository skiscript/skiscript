# 类型推导设计

记录未标注类型的 lambda / 函数的参数与返回值推导规则。状态：**设计定稿，分步实现**。

## 1. 目标

- 为没有类型标注的参数和返回值提供有用的推导；
- 保持渐进类型：静态推导只缩小“静态接受、运行时报错”的窗口，运行时仍是最终保障；
- 不误拒用户定义的操作符 / 协议重载。

## 2. 参数推导

每个使用点给出一个“可接受类型集合”，参数的最终约束是这些集合的**交集**；交集为空即报错。

- 单个使用点的集合可以用 union 表示（例如 `**` 的内置部分是 `int | float`）；
- 多个使用点之间是交集，不是 union；
- 只对**封闭集合**推导（见下表）；
- 命名类型 / 类型变量通过协议解析（`Pow`、`Add`、`Indexable`、`Iterable` …）；
- 开放项（任何类型都可能通过 `op_*` 或协议加入）贡献 `any`；与任何集合求交后仍为 `any`，因此不会误拒用户重载；
- 反向协议（`ReverseSub` / `ReverseDiv` / `ReversePow`）是右侧操作数的约束来源，同样属于放宽项；
- 上下文（期望的函数签名）给出的类型优先用于参数。

### 封闭集合

| 操作 | 内置集合 | 用户扩展入口 |
| --- | --- | --- |
| `**` | `int \\| float \\| byte` | `Pow` / `ReversePow` |
| 下标 | `list \\| dict \\| string \\| bytes \\| tensor \\| tuple \\| pair \\| deque \\| heap \\| set` | `Indexable` / `at` / `set_at` |
| 迭代 | 容器、字符串、字节、generator | `Iterable` / `iter` |
| 位运算 / 移位 | `int \\| byte \\| set \\| enum` | `BitAnd` / `BitOr` / `BitXor` / `Shl` / `Shr` / `Ushr` |
| 一元 `-` | `int \\| float \\| byte` | `Neg` |
| `++` / `--` | `int \\| byte \\| float` | `Incrementable` / `Decrementable` |

带“用户扩展入口”的项不是真正封闭的；无法枚举时按 `any` 处理。

## 3. 返回值推导

- 收集所有 `return` 表达式的静态类型，用 `join_types` 合并；
- 合并结果写入 `function_code::inferred_ret_type`；
- 推不出、没有 return 或全为 `any` 时返回 `any`；
- 显式 `ret_type` 优先，运行时仍按它做返回路径的强制转换。

## 4. 内置类型与协议

- 内置类型（`int`、`float`、`byte`、`string`、容器等）在检查器里“声明”满足相关协议，仅用于通过类型检查；
- 运行时对内置值做 O(1) 的 kind 短路，不做结构化方法集匹配；
- `apply_binary_value` 等快路径保持不变，不查询协议；
- 用户类型仍走结构化协议检查；
- 内置 conformance 表应只有一份（运行时持有，检查器查询），避免两处漂移。

## 5. 已实现：`**` 的窄化

- `int ** 非负整数字面量` -> `int`；
- 有 `float` 参与 -> `float`；
- 其余（含可能为负的指数、`number` 操作数）-> `number`。

因此 `func(x: int): int { return x**2; }` 合法，而 `return x**0.5` 在 `int` 函数里被静态拒绝。

## 6. 实现顺序

1. 上下文传播：把期望的函数签名传给 lambda 参数与返回检查（已完成：参数与返回）；
2. 封闭集合约束：按第 2 节收集使用点集合并求交；
   - 已完成：`Iterable`（`for` 循环）、`Pow` / `ReversePow`（`**`）、
     `Indexable` / `MutableIndexable`（下标读 / 写）、
     `BitAnd` / `BitOr` / `BitXor` / `Shl` / `Shr` / `Ushr`、
     协议方法调用（仅 `std.ops` 协议）；
   - 已完成：内置类型对 `std.ops` 操作符协议的静态一致性，以及运行时的 kind 短路；
3. 通用求解：暂不做。

## 7. 非目标

- 不做通用 union / 约束求解器；
- 不冻结推导规则，也不承诺推导结果的 ABI 稳定性；
- 不在开放集合上强行推导；
- 不改变运行时操作符分派的语义。
