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

## 8. 审查：隐式 any 与收窄缺口

目标：变量没有显式写 `any` 时，推导应尽量保留可检查的类型，只
在真正开放的边界退化为 `any`。显式 `any` 注解、以及已测试并有意保留
的“未标注容器修改保持动态”（`tests/cases/typecheck.py` 的
`unannotated container mutation stays dynamic`）不在范围内。

以下结论均在当前代码上复核过，并尽量给出可复现的语法形式。

### 8.1 基础设施

**8.1.1 记录隐式 any 的来源。** **已实现**：`VarInfo` 增加
`implicit_any`。绑定默认在类型为 `any` 时置位，显式 `any` 注解清除。
strict 模式在 `let` / `const` 声明处报告
`cannot infer a type for x; annotate it`；显式 `any` 不报告。LSP 诊断
复用同一检查结果，后续 hover 也可以据此区分“无法推导”。

**8.1.2 union 最小化与分发。** **已实现**：

- `minimize_union(members)`：扁平化、去重、`any` 吸收、按
  `match_type` 的双向包含删除冗余成员（保留更一般者）；
- `map_union(type, fn)` / `map_union_binary`：非 union 直接应用；
  union 对每个成员应用后 `minimize_union`；任一成员得到 `any` 时短路
  为 `any`。已接入 `join_types`、二元 / 一元运算与 `**`、成员访问
  （字段 / 方法）、下标、迭代以及协议求交（union 的泛型协议绑定按成员
  合并后再最小化）；
- `finish_union_constraint`（`static_type.cpp`）在注解层仍只去掉完全
  重复的成员（`union[int, int]` → `int`），**不**做包含关系化简
  （`int | number` 保持原样）。运行时用成员列表做 ref 解包：
  `union[int, number]` 接受 `ref int`，而等价的 `number` 拒绝。这是
  已记录、暂不修复的语义不一致，详见 `docs/ref-semantics.md` 第 7 节。

### 8.2 变量绑定点的收窄

| 语法点 | 现状 | 应收窄为 |
| --- | --- | --- |
| `let x: string = 1;` | **已实现**：所有延迟边界统一走 `type_store_relation`（包含 / 隐式转化 / 隐式解包；可能收窄时警告，确定不匹配报错） | 与 `return` 一致 |
| `func h(x = 1)` | **已实现**：无注解参数的默认值参与推导（`null` / `any` 默认值保持动态） | `int` |
| `x -> { x[0]; x + 1; }` | 多个使用点无法合并时回退 `any`（`typecheck_param_infer.cpp:95`） | 对 union 约束做最小分发后再求交 |
| 前向 / 相互递归调用 | **已实现**：lint / LSP 在整份文件解析完后再检查（`enable_deferred_checks`），函数声明解析时已登记；未标注返回值的函数仍受检查顺序限制 | 带注解的签名全部可见；未注解的返回值可再做迭代或依赖排序 |
| `let f = n -> ... f(n - 1);` | **部分实现**：名字不在外层作用域且 lambda 引用自身时，先预绑定参数签名（来自 `func(...)` 注解）；无注解的参数 / 返回值仍为 `any` | 无注解时用占位类型变量或一次假设再验证 |
| `for v in (list[int] \| list[string])` | **已实现**：`iterable_element` 按 union 成员分发 | `int \| string` |
| `let Box { value } = b;`（`b: Box[int]`） | **已实现**：用 subject 的实例参数实例化模式字段类型 | `int` |
| `expr on error (e) { ... }` | **已实现**：`e` 为 `error`，handler 体总会被检查，结果 join handler 尾部类型 | 未知 handler 结果仍回退 `any` |
| 内层作用域赋值 | **已实现**：`if` / `else`、`switch`、`match` 分支结束后合并状态（终止分支不流入；无 `else` / `default` 保留原路径；循环体与进入前状态 join），不再直接降为 `any` | 分支合并已完成；流敏感分支分析覆盖赋值与路径 facts |

### 8.3 表达式推导

**8.3.1 union 操作数。** `typecheck_infer.cpp` 的运算符分支大多不处理
`TYPE_UNION`：

- `+ - * / %`、一元 `-`：union 曾落到 `any`；
- `& | ^ << >> ~`：union 曾被当成 `int`（比 `any` 更危险：会给工具
  错误的窄类型）。

**已实现**：`map_union` / `map_union_binary`（`typecheck_types.h`）按成员
分发并 `minimize_union` 合并；算术、位运算、移位、一元 `-` / `~` 和
`**` 的内置窄化都已接入。例如 `(int | string) + int` 得到
`int | string`，`(int | number) + int` 最小化为 `number`；
无法成立或含开放成员时保持 `any`。`Pow` 对数值 union 不再误报
`expected number, got union[int, float]`，非数值成员仍报
`expected number, got string`。

**8.3.2 `match` 表达式的结果。** **已实现**：`NODE_MATCH` 在 `infer` 中
推断各 arm 的值（块体取最后一条语句），并用 `join_types` 合并；arm 的
subject 收窄与语句 match 共用 `prepare_match_arm`。

**8.3.3 union 上的成员 / 下标 / 方法 / 可选链。**

- **已实现**：下标、字段、方法、迭代都按 union 成员分发：
  `list[int] | dict[int, string]` 的 `x[0]` 得到 `int | string`，
  `A | B` 的 `x.f` / `x.m` 得到成员结果的合并，
  `for v in (list[int] | list[string])` 的元素是 `int | string`；
- null 成员在成员访问与下标时被跳过（它是错误路径），因此 `A?` 的
  `x.f` 与 `x[0]` 得到非 null 成员的结果，`x?.f` 再叠加可空；
- 交集类型 `A & B` 的字段与方法、以及实现了 `at` 的下标都按成员解析；
- 任一成员无法提供该成员 / 方法时结果保持 `any`（方法查找不再跳过
  缺少该方法的成员）；

**8.3.4 空容器。** **不做**：写入是否执行由运行时 / 控制流决定，
`let xs = []; xs.append(1); xs[0]` 的元素保持 `any`，与既有
`unannotated container mutation stays dynamic` 策略一致。需要元素
类型时请显式注解（`let xs: list[int] = [];`）。

**8.3.5 `on error` 表达式。** **已实现**：结果取成功类型与 handler
尾部表达式类型的最小 union；handler 前面的语句正常检查，尾部表达式只
推断一次。`void` handler 按 null 处理，未知 handler 结果仍回退 `any`。

**8.3.6 generator 的 send 类型。** **已实现**：`let x = yield ...;`
中若 `x` 只声明一次且从不重新赋值，`x` 在具体期望类型的位置被使用
（调用参数、带注解的存储）时会细化 generator 的 send 类型；多个使用
冲突时放弃细化、保持 `any`。yield 的元素类型仍由全部 yield 值 join。

### 8.8 检查模式下的声明注册

- 带内联方法的 `struct` 会与自动生成的 `impl` 组成一个语句序列；
  `ast_is_declaration` 现在把“全部成员都是声明”的 `'L'` 也视为声明，
  check-only 模式不再跳过它；
- 因此 lint / LSP 里内联方法定义的类型和方法可见，
  `has_user_operator_method` 对 `op_*` 的行为与 `impl` 一致。

### 8.4 控制流收窄

- **已实现**：`x != null` / `x == null` 收窄（true/false 分支互补）；
- **已实现**：`if x { ... }` 的真值判断：真分支排除 null，
  假分支不收窄（可能是 0 / 空串 / false）；
- **已实现**：提前返回：`if x == null { return; }` 之后的语句按
  未终止分支的事实收窄（`stmt_terminates` 覆盖 return / 失败 /
  break / continue / goto / 嵌套块 / 双分支 if）；
- **已实现**：三元 `cond ? a : b` 用条件事实检查两个分支；
- **已实现**：`switch (x) { case 1 => ... }` 按字面量 case 值收窄，`default` 排除全部已列出的 case 类型；
- **已实现**：`match` 表达式 arm 与语句 match 共用 subject 收窄；
  但 match 结束后仍不合并分支环境；
- **已实现**：`if` / `else`、`switch`（区分是否有 `default`）、`match`
  arm、三元表达式与循环体结束后都会合并分支环境：先对每个分支的状态做
  快照，在分支内非固定变量赋值按线性路径替换类型，结束后按是否可到达
  继续点合并（终止分支不流入；无 `else` / 无 `default` / 非全覆盖 `match`
  保留原路径；循环体与进入前状态 join）；`match` / `if` 内的嵌套分支递归
  合并，Narrowed 字段路径 facts 在任一分支失效后丢弃；

### 8.7 检查阶段与顺序

- `ski lint` / `ski lsp` 现在把当前源文件的顶层语句排队，等整份文件
  （含导入包）解析完再检查；导入包仍按原顺序即时检查；
- 队列保存每条语句的 source / package，检查时恢复，因此持久绑定和
  诊断位置仍按文件隔离；
- 收益：带注解的函数、相互递归、`struct` / `enum` 之后的调用都能解析；
- 带注解的顶层 `let` / `const` 在按序检查前先登记，因此前向引用也能
  得到声明类型；
- 仍受限：未注解的顶层 `let` 在 check-only 模式下不执行，前向引用它的
  语句仍会拿到 `any`；未注解返回值的函数按源码顺序推断，前向调用者也
  可能先看到 `any`。这两类依赖初始化 / 函数体的推导，需要迭代或依赖排
  序，暂不做。

可空收窄和提前返回是使用频率最高、对 LSP 体验最大的两项。

### 8.5 对工具的消费方式

- **错误检查**：先补齐 8.2 的标量存储检查与 8.3.1 的运算符结果，
  否则 union / 标量变量的错误只能等运行时；
- **LSP**：hover、补全、签名提示都读 `VarInfo`。8.2 的前向引用、
  递归 lambda、模式绑定和 8.4 的可空收窄直接决定 hover 显示具体类型
  还是 `any`；
- **lint**：strict 目前只在“具体期望类型遇到 any”时告警；8.1.1 的
  来源标记可以在声明处报告隐式 any，并让 8.2 的修复可度量。

### 8.6 建议顺序

1. union 最小化 + `map_union` 分发助手（已落地：`join_types`、
   运算符、`**`、成员访问 / 下标 / 迭代；协议求交按 union 成员合并并
   最小化泛型协议绑定）；
2. 隐式 any 来源标记（已实现，strict 声明处告警）；
3. 顶层声明前置扫描（前向引用 / 相互递归）：lint / LSP 已改为解析完整文件后统一检查；`let` 的前向引用与未注解返回值仍需后续处理；
4. `match` 表达式结果合并与 arm 内 subject 收窄（已实现）；
5. 可空 / 真值 / 提前返回 / 三元 / switch 收窄（已实现）；
6. 内层赋值与分支合并（已实现：`if` / `else`、`switch`、`match`、三元与循环体合并分支状态）；
7. 模式绑定代入 subject 的泛型实参（已实现）；
8. 标量存储检查与 return 对齐（已落地：`type_store_relation`）；
9. 其余局部项：递归 lambda 的无注解场景（空容器已决定不做；递归
   lambda 的注解预绑定、默认参数、switch、generator send 已实现）。
