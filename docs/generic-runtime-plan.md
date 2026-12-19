# 泛型运行时信息改进计划

记录泛型系统“统一保留运行时类型信息”的方向与分阶段工作。状态：**进行中**（G1–G4 已完成）。
相关文档：[`generic-reification-plan.md`](generic-reification-plan.md)、
[`type-inference-plan.md`](type-inference-plan.md)。

## 1. 目标

- 泛型信息不再被主动丢弃：值、句柄、函数值、闭包、帧、传输路径都保留能表达的部分；
- `any` 仍是渐进类型的显式逃逸口，不试图消除；
- 不承诺 ABI 稳定，不冻结内部表示。

非目标：

```text
单态化（每个实例重新检查 / 生成专用代码）
通用 union / 约束求解器
跨版本二进制 ABI 兼容
把容器元素类型挂到共享 payload 上
```

## 2. 当前状态

### 已保留

```text
struct / enum 值          type_instance（def + 实参）
ref / weak 句柄           实例（目标失效后仍保留）
函数代码                  generic_params + generic_constraints
Proto（跨线程）           完整类型文本、类型变量名、泛型参数与约束
调用帧                    TypeLevel TypeEnv（接收者实例 + 显式实参）
闭包                      定义帧 TypeEnv 快照（当前帧；调用时在 callee 绑定之下恢复）
存储边界                  T 解析后的运行时检查
字面量                    实参完全已知时附加实例
相等性                    先比较实例
线程传输                  struct / enum 实例实参、ref 句柄之外的完整类型文本
```

### 仍然丢弃

```text
非 struct 目标的 ref      ref(list[int]) 句柄没有泛型类型表示
默认类型实参              运行时不可见
泛型约束的非确定场景    无法判定时保持擦除（保守放行）
JIT raw async helper      不读调用描述符（有意保留）
```

## 3. 原则

1. 能表达的就保留：只在表示确实无法承载时退化为擦除；
2. 单一事实来源：同一语义（实例、约束、类型文本）只维护一份数据；
3. 运行时校验是兜底：静态检查仍尽量前置到实例化点；
4. 所有路径一致：dup / free / snapshot / equal / transfer / GC 必须同步；
5. 每阶段可独立验证，并有差分测试。

## 4. 阶段

### G0：审计与不变量

- 枚举每种值类型（scalar、container、struct、enum、ref、weak、function、method、generator、task、userdata）在运行时保留的类型信息；
- 定义不变量：
  ```text
  instance 只指向进程级 intern 表，不拥有
  句柄与函数值可以持有 shared_ptr<const type_constraint>
  任何克隆都不得共享所有权（AST / 值 / 传输）
  ```
- 产物：审计表 + 现有测试缺口列表。

### G1：函数值携带类型实参

- `func_value_t`（以及 `method_value_t`）增加可选的实例实参；
- `f[int]` 求值后保留实参，调用点优先使用值上的实参；
- dup / free / 相等性 / 传输同步；
- 验收：`let g = f[int]; g(1);` 与 `f[int](1);` 行为一致，且 `std.meta` 可读取。

**已完成**：`func_value_t` / `method_value_t` 携带 `type_args`；`f[int]` 在 AST
与 VM 中通过 `BIND_TYPE_ARGS`（复用 CallDesc）保留实参；调用点（AST 与
`ski_vm_try_jit_call_impl`）在无显式实参时使用 callee 上的实参；
dup / 相等性 / JIT 两后端同步；`std.meta.type_args` 可读取。线程传输方面
独立函数值本就不允许跨线程，CallDesc 的实参已有序列化。

### G2：闭包捕获 TypeEnv 快照

- 闭包创建时快照当前帧的绑定（owned `shared_ptr<const type_constraint>`）；
- 调用时在 callee 绑定之下恢复快照；
- 注意：不进入 GC 环，随闭包释放；
- 验收：泛型方法返回的回调在内部存储 `T` 时能正确解析。

已实现：

- `function_def::type_env` 保存快照（`type_env_capture` 结构：own 名字 +
  `shared_ptr<const type_constraint>`），不参与 GC；
- `type_env_capture()` 只快照**当前帧**（不是整个栈），保持“内层函数看不到
  外层参数”的隔离语义；同名绑定保留最内层；
- 恢复发生在 `type_env_push`：快照先入栈，接收者实例和显式实参随后入栈，
  因此 callee 自己的绑定始终优先；callee 声明的参数名即使未绑定也会遮蔽
  快照；
- 覆盖函数字面量的创建路径：AST（`eval.cpp`）、VM（`CLOSURE`）、JIT
  （`jit_closure`），以及 `_inout.bind` 的函数值复制；
- 方法值不额外保存快照：方法调用时 `T` 由接收者实例绑定，且方法的
  `function_def` 在类型定义间共享，不能写入每个值的快照；
- 跨线程传输未包含快照（见 G5）。

### G3：绑定 T 时的运行时约束校验

- 把 `generic_constraints` 从字符串升级为可匹配的运行时表示（`type_constraint` 叶子 + and/or 结构）；
- 绑定 `T`（接收者实例、显式实参、函数值实参）时校验；
- 自引用约束（`T: Add[int, T]`）通过当前帧的 `TypeEnv` 解析；
- 失败给出明确错误，而不是静默擦除；
- 验收：`f[string]` 在运行时被约束拒绝（若静态检查未能前置）。

**已完成**：绑定（接收者实例、显式实参、函数值实参）时，约束文本经
`type_text_parser` 解析为 interned `TypeNode`（按文本 + 声明处 source + 变量集
缓存），并用 `resolve_type_node` 在已推入的帧里解析类型变量（自引用约束
`T: Add[int, T]` 可直接解析）；匹配复用运行时的 `match_type`，对具名用户类型
再做结构协议复核（`structtype_satisfies_protocol`，避免内建协议在静态层的宽松
判定），只拒绝**确定**不满足的实例化，`Unknown` 一律放行。绑定时还会先把形如
`need_hash[U]` 的类型变量实参在外层环境中解析。验收见
`tests/ski/generic_meta.ski`（`forward[list]` 与带 list 字段的 struct 在
VM / AST / JIT 下都被 `Hashable` 约束拒绝，`forward[string]` / `forward[int]` /
可哈希 struct 通过）。

### G4：部分实例

- 字面量只已知部分实参时，保留已知项、未知项记为 `any`（或引入 partial 表示）；
- 存储检查按已知项比较；
- 验收：`Box { value: 1, other: unknown }` 至少保留 `int`。

**已完成**：字面量推断实参时，未知项写为 `any` 而不是整体丢弃
（`typecheck_literal.cpp`）；运行时把 `any` 当通配符，已知项照常比较，
因此存储检查不会因未知项误拒。验收见 `tests/ski/generic_meta.ski`
（`MetaPair { first: 1, second: y }` 在泛型函数内得到 `[int, any]`，完全已知时
仍是 `[int, string]`）。

**运行时解析**：`is T` / `T?` 与字面量构造的类型实参在运行时先经当前帧
`TypeEnv` 解析（`resolve_runtime_constraint` / `resolve_runtime_type_args`；
`TYPE_VAR` 与文本解析产生的同名 `TYPE_NAMED` 都按绑定解析，并保留可空性），
再用于匹配或附加 `type_instance`；VM、AST、JIT 共用同一实现。验收见
`tests/ski/generic_meta.ski`（泛型函数与闭包内的 `is T`、`Box[U]` /
`list[U]` / 枚举构造在调用帧中的实参解析）。

### G5：传输完整性

- 函数代码：`ret_type`、`generic_constraints` 随 Proto 传输；
- 函数值：实例实参与捕获的绑定可序列化；
- 非 struct 目标的 ref：保留泛型类型文本或约束；
- 接收端无法解析时明确拒绝，而不是静默退化。

**已覆盖可行部分**：struct / enum 实例实参与 Proto 的 `generic_params` /
`generic_constraints` 已经随传输序列化（`thread_transfer_codec.cpp`、
`thread_transfer_serialize.cpp`）；函数值与 ref 句柄的传输是运行时有意的
限制，接收端会明确拒绝并给出说明，而不是静默退化。`Proto` 没有 `ret_type`
字段（返回类型在 `function_code` 上），函数代码本身不跨线程序列化，因此该条
不适用。

### G6：路径审计与测试

- 覆盖 dup / free / snapshot / equal / hash / thread transfer / GC / JIT 帧恢复；
- 差分测试：AST / VM / JIT 三后端同一程序结果一致；
- 泄漏与双重释放检查（sanitizer 构建）。

**持续进行**：每个阶段都跑三后端差分、完整语言套件与 JIT smoke/differential。
本轮用 `-DSKI_SANITIZE=ON`（ASan + UBSan）构建并运行 `generic_meta.ski`
的 VM / AST / JIT 三种模式，无告警。

### G7：性能评估

- intern 命中率、实例比较、TypeEnv 压栈、函数值实参的内存占用；
- 以现有微基准为基线，超过阈值再优化。

**基线（x86-64，`tools/bench_jit.py --repeats 5 --check`）**：JIT 相对 VM
2.10x（pattern）到 3.87x（fib），门槛通过，暂不需要优化。A64 的性能数据需要
真机（QEMU 模拟不具参考性），待 macOS/ARM CI 或硬件环境补齐。

## 5. 验收标准

- `f[int]` 作为值可以往返并保持类型；
- 闭包内可以解析外层 `T`；
- 运行时约束校验在错误实例化时给出清晰错误；
- 线程传输后上述信息仍完整；
- 三后端差分一致；
- 无泄漏、无双重释放；
- 性能开销有数据、有上限。

## 6. 风险

- 闭包绑定快照的生命周期与 GC 边界；
- 约束的运行时表示与静态 `TypeNode` 的重复维护；
- 函数值增大导致内存与传输成本上升；
- 部分实例的匹配规则容易与“兼容匹配”混淆。

## 7. 待决问题

- 函数值保存完整 `type_instance` 还是仅实参列表？
- 部分实例用 `any` 占位还是显式 partial 标记？
- 运行时约束校验是否默认开启，还是仅显式泛型调用时？
- 闭包快照是否跨线程传输？
