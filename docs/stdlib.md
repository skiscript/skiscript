# Ski 标准库指南

`import std;` 会加载内置标准库。本文件按模块介绍常用 API、参数、返回值和
行为细节；语言语法见 [SYNTAX.md](../SYNTAX.md)，入门内容见
[教程](tutorial.md)。

## 目录

1. 总览与约定
2. 核心运行时
3. 数据、类型与容器
4. I/O 与文件系统
5. 网络与服务
6. 进程 IPC 与 RPC
7. FFI 与原生模块
8. API 清单

## 1. 总览与约定

### 1.1 加载与访问

`import std;` 会加载内置标准库，不需要文件系统目录：

```text
import std;

std.list.slice([1, 2, 3, 4], 1, 2)
std.dict.get({"a": 1}, "a")
std.json.parse("{\"a\": 1}")
std.json.stringify({"a": 1})
std.string.join(["a", "b"], ",")
std.bytes.hex(std.bytes.from_hex("00ff"))
std.math.sqrt(9)
std.fs.read_text("data.txt")
std.process.command_status("true")
std.type.name(1)
std.net.resolve("localhost")
```

### 1.2 模块列表

模块：

```text
import std;
std.list
std.array
std.inplace
std.tuple
std.pair
std.fn
std.iter
std.dict
std.json
std.log
std.assert
std.string
std.bytes
std.encoding
std.unicode
std.regex
std.time
std.random
std.env
std.sys
std.crypto
std.password
std.db（可选）
std.cache（内嵌 Ski 源码包）
std.kv（内嵌 Ski 源码包）
std.compress
std.math
std.complex
std.grad
std.tensor
std.linalg
std.nn
std.train
std.io
std.console
std.fs
std.process
std.worker
std.thread
std.gc
std.type
std.utils
std.ref
std.meta
std.native
std.module
std.entry
std.net
std.http
std.server
std.websocket
std.tls（可选）
std.task
std.generator
std.result
std.error
std.enum
std.struct
std.ffi（可选）
std.set（原生实现）
std.deque（原生实现）
std.heap（原生实现）
web（extras/web 模块，提供 route / web 包）
std.metrics（内嵌 Ski 源码包）
std.path（内嵌 Ski 源码包）
std.dict_key（内嵌 Ski 源码包）
std.ops（内嵌 Ski 源码包）
std.traits（内嵌 Ski 源码包）
std.ipc（内嵌 Ski 源码包）
std.rpc（内嵌 Ski 源码包）
std.config（内嵌 Ski 源码包）
```

高层 Web 框架的 `route` / `web` 包已迁到 `extras/web` module，不再属于
`std`。使用前把 `extras` 加入 module 搜索路径：

```bash
SKI_PACKAGE_PATH=extras ./build/ski app.ski
# 或
./build/ski -I extras app.ski
```

应用代码使用：

```ski
import web.route;
import web.web;
```

`web` 保持轻量：只提供路由、middleware、body 解析、CORS、安全头、日志、
metrics、health、rate limit，以及响应 / cookie 辅助函数；不提供模板引擎、
ORM、OpenAPI 生成或插件系统。

认证位于独立的 `extras/auth`。需要 HTTP 适配时使用可选的 `web.auth`：

```ski
import auth.auth as core;
import web.auth as wauth;

let store = core.new_store({"cookie_name": "sid"});
let app = route.new();
app.use(wauth.middleware(store, "secret"));
```

`import web;` 不会加载 auth；只有显式 `import web.auth;` 才引入该适配层。

静态文件由 before-middleware 提供：

```ski
app.use(web.static_files({"root": "public", "prefix": "/assets"}));
```

选项：`root`（必填）、`prefix`、`index`、`cache_control`、`max_bytes`、
`fallthrough`；只处理 `GET` / `HEAD`，拒绝 `..` 段，目录路径使用 index，
默认找不到时放行给后续路由。

大文件可用流式响应，脚本不接触文件描述符：

```ski
app.get("/download", func(req) {
  return web.send_file("data/report.pdf", {"cache_control": "max-age=300"});
});
```

`send_file` 在 generator 内打开文件并用 `defer` 关闭，逐块 `yield`，返回
`body_stream` 响应；server 以 chunked 发送，内存占用有界，TLS / HTTP/2 同样可用。
选项：`chunk_size`（默认 64 KiB）、`status`、`headers`、`cache_control`、
`zero_copy`（默认 true）。

`zero_copy` 时响应携带纯数据标记 `body_file`（`{path, offset, length}`）而不是
generator：连接持有方设置 `Content-Length`，在明文 HTTP/1 TCP 连接上用
`uv_fs_sendfile` 零拷贝发送；TLS、HTTP/2、Windows 或 sendfile 失败时回退为分块读取。
`zero_copy: false` 强制使用流式 body。

`std.fsm`、`std.lru`、`std.graph`、`std.auth` 也已迁到 `extras/fsm`、
`extras/lru`、`extras/graph`、`extras/auth`，不再属于 `std`。使用方式：

```ski
import fsm.fsm as fsm;
import lru.lru as lru;
import graph.graph as graph;
import auth.auth as auth;
```

### 1.3 数学快速示例

数学补充：

```text
import std;
std.math.pi / e / tau

std.math.sign(-3)          // -1
std.math.clamp(5, 1, 3)    // 3
std.math.mod(-7, 3)        // 2
std.math.gcd(12, 18)       // 6
std.math.lcm(4, 6)         // 12
std.math.degrees(std.math.pi)  // 180.0
std.math.is_nan(float("nan"))  // true
std.math.exp2(3)               // 8.0
std.math.log1p(0)              // 0.0
std.math.sinh(0)               // 0.0
std.math.isqrt(17)             // 4
std.math.fma(2, 3, 4)          // 10.0
```

`std.math.sqrt(-1)`、`std.math.log(0)`、`std.math.log2(0)`、`std.math.log10(负数)` 返回 `nan`。`std.math.round` 的半值向远离零方向，例如 `std.math.round(-1.5) == -2`。`std.math.fmod` 始终返回 `float`；`std.math.mod` 的结果符号跟随除数。`std.math.gcd` / `std.math.lcm` 只接受整数并返回非负值。

`std.math.ipow(base: int, exp: int)` 返回精确整数幂；负指数和整数溢出都会报错。`std.math.pow` 保持浮点语义，`2 ** 10` 使用整数路径返回 `1024`，`2 ** -1` 返回 `0.5`。

- `std.math.gamma` 对应 Gamma 函数（C `tgamma`），`std.math.lgamma` 返回其对数；
- `std.math.isqrt` 只接受非负整数，返回向下取整的平方根；
- `std.math.fma(a, b, c)` 执行融合乘加 `a * b + c`；
- `exp2` / `expm1` / `log1p`、双曲函数、`erf` / `erfc`、`copysign` 和 `nextafter` 遵循 C math 的 `nan` / `inf` 语义。

## 2. 核心运行时

### 2.1 task 与并发

Task：

```text
import std;

let a = std.task.sleep(100);
let b = std.task.yield();

std.task.done(a)
std.task.wait(a)
std.task.wait_all([a, b])
```

Task API：

```text
import std;
std.task.sleep(ms)            → task
std.task.yield()              → task
std.task.in_fiber()           → bool
std.task.scope(fn)            → value
std.task.launch(fn)           → task
std.task.wait(task[, timeout_ms]) → result
std.task.wait_all(tasks[, timeout_ms]) → list
std.task.cancel(task)         → true / false
std.task.done(task)           → true / false
std.task.detach(task)         → task
std.task.catch(task)          → result task
std.task.try_wait(task[, timeout_ms]) → result
std.task.try_wait_all(tasks[, timeout_ms]) → result
std.task.retry(factory[, options]) → result
std.task.timeout(task, timeout_ms) → result
std.task.rate_limit(rate, burst) → rate_limiter
std.task.acquire(limiter[, tokens]) → bool
std.task.bounded_parallel_map(items, limit, fn) → list[result]
```

`std.task.scope(fn)` 把 `fn` 放进一个子 task/fiber 中执行。`fn` 返回后，scope 会等待其内部所有未 detach 的子任务，再返回 `fn` 的结果：

```ski
import std;
let v = std.task.scope(func() {
  launch work(1);   // 不需要显式 wait
  launch work(2);
  return 42;
});
// 两个任务都完成后 scope 才返回 42；
// 任一任务失败会取消另一个，并把首个错误抛给调用者。
```

如果 `fn` 自己已经等待了所有任务，直接调用也能得到相同结果；`scope` 的价值主要是自动 join、失败取消和错误传播：

```ski
func work_all() {
  let a = launch work(1);
  let b = launch work(2);
  return a.wait() + b.wait();
}
let v = work_all();   // 显式等待，等价于同步调用
```

- `fn` 必须是可调用值，接收 0 个参数；
- scope 正常结束时等待所有未 detach 子任务；
- 子任务失败会取消同 scope 其他子任务并传播首个错误；
- `t.detach()` 后该任务不再由 scope 等待/取消；
- scope 可以嵌套；
- 顶层 scope 仍会等待自己的子任务。

`std.task.launch(fn)` 是可调用值形式：`fn` 必须是接收 0 个参数的可调用值，返回
`task[fn 的返回类型]`。它适合管道组合；需要立即等待时把 task 管道给
`std.task.wait`：

```ski
let v = task_body |> std.task.launch |> std.task.wait;
```

带参数的调用使用闭包，避免改变参数求值时机：

```ski
let t = std.task.launch(func() { return work(3); });
let v = t |> std.task.wait;
```

可靠性工具：

```text
import std;

let r = std.task.retry(
  func() { return fetch_job(); },
  {"attempts": 5, "delay_ms": 100, "backoff": 2.0, "retry_on": "network"}
);

let t = std.task.timeout(std.task.sleep(100), 50);  // result

let limiter = std.task.rate_limit(10, 2);           // 10 次/秒，突发 2
std.task.acquire(limiter);

let results = std.task.bounded_parallel_map(
  jobs, 4, func(job) { return run(job); });
```

`retry` 的 options 支持 `attempts`、`delay_ms`、`backoff`、`max_delay_ms`、`retry_on`（错误 kind 或列表）。`retry` / `timeout` / `bounded_parallel_map` 都返回 `result`；`bounded_parallel_map` 保持输入顺序，单项失败记为 `err`。

- `sleep` / `yield` 是目前内置的原生 task；
- `std.task.yield` 是函数字段；单独的 `yield` 关键字用于生成器；
- `wait` 超时不会自动取消 task，需要显式 `cancel`；
- 退出解释器时会取消剩余 task；
- `std.net.*_async` 已经复用同一套 task 和事件循环。

`launch` 在当前 runtime 内启动新 fiber：

```text
import std;

func work(n) { return n + 1; }

let t = launch work(41);
std.console.write_line(t.wait());     // 42
std.console.write_line(t.done());     // true

func fetch() { std.task.sleep(10).wait(); return "ok"; }
let f = launch fetch();
std.console.write_line(f.wait());
```

Task 方法：

```text
t.wait([timeout_ms]) -> T
t.try_wait([timeout_ms]) -> result[T]
t.cancel() -> bool
t.done() -> bool
t.detach() -> task
t.detached() -> bool
```

结构化并发：

- `launch` 创建的任务默认挂到当前 task 的作用域；
- 当前 task/fiber 正常结束时，等待所有未 detach 的子任务；
- 子任务失败会取消同作用域其他子任务，并把首个错误传播给父任务；
- 父任务取消会递归取消未 detach 的子任务；
- `t.detach()` 后父作用域不再等待/取消它，但仍可 `wait()` / `cancel()`；
- `std.task.wait(t)` / `std.task.detach(t)` 提供函数形式，可配合管道：
  `launch f() |> std.task.wait`、`launch f() |> std.task.detach`；
- 顶层脚本没有父 task，顶层 `launch` 默认 detached，需要显式 `wait()`；
- generator fiber 没有 task 父级，其中的 `launch` 也按 detached 处理。

当前限制与写法：

- `wait` 的规范写法是内置宏 `wait!`（规范路径 `std.task.wait!`，展开为
  `t.wait()`），旧关键字形式暂时兼容；`launch` / `await` 已是表达式起始
  contextual keyword，不再是全局保留字，`await f()` 等价 `std.task.wait!(launch f())`；
- `launch` 推导为 `task[T]`；`func f(): void` 推导为 `task[void]`；
- 静态已知返回 `task[...]` 的调用不能 `launch`，会报
  `launch cannot start a call that already returns task[...]; call it directly and use .wait()`；
- 只有 `any`/未知 callee 才允许运行时 adopt/proxy，不会产生 `task[task[T]]`；
- `task[T]` 采用 invariant：`task[Dog]` 不能赋给 `task[Animal]`；
- 跨线程不能直接 `wait` task，继续使用 Channel/Message。

### 2.2 生成器

函数体出现 `yield` 时自动成为生成器，由 `std.generator.*` 驱动：

```text
import std;

func numbers() {
  yield 1;
  yield 2;
  yield 3;
}

let g = numbers();

std.generator.next(g)
std.generator.next(g)
std.generator.next(g)
std.generator.next(g)
std.generator.done(g)
```

返回：

```text
{done: false, value: 1}
{done: false, value: 2}
{done: false, value: 3}
{done: true, value: null}
true
```

规则：

- 函数体中出现 `yield` 时，该函数自动成为生成器；
- 生成器调用后不会立即执行函数体，第一次 `next` 才开始；
- `yield expr` 把值交给调用方并挂起；
- `yield;` 等价于 `yield null;`；
- `yield` 表达式恢复时会返回 `next(value)` 发送的值；
- `return` 的返回值作为生成器结束时 `{done: true, value: ...}` 的 value；
- 可以直接迭代生成器：
  ```text
import std;
  for (let x in numbers()) {
    std.console.write(x);
  }
  ```
- `std.generator.next(g[, value])` 支持向生成器发送值；第一次 `next` 的发送值会被忽略；`next/done/close` 的第一参数静态类型必须是 generator，已知非 generator 会被拒绝，`any` 值按渐进类型放行；`null` 初始化哨兵保留原有运行时错误路径；
- `std.generator.close(g)` 关闭生成器并执行 `defer`；
- 挂起生成器被直接丢弃且仍有待执行 `defer` 时，会打印 warning，但不会执行清理；
- 提前 `break` 出 `for (let x in g())` 时，临时生成器会被丢弃并触发 warning；需要清理时先绑定变量并 `defer std.generator.close(g)`；
- 未开始的生成器调用 `close` 不会执行函数体；
- 已结束的生成器调用 `close` 返回 `false`；
- `close` 期间 `defer` 抛出的 `fail` 会传给调用方，可被 `on error` / `std.result.capture` 捕获；
- 正在运行的生成器不能关闭自己；
- 不提供 `std.generator.throw`；生成器内部错误使用 `fail`，调用方使用 `on error` / `std.result.capture`；
- 生成器依赖 Boost.Context 提供的协程栈。

向生成器发送值：

```text
import std;
func echo() {
  let x = yield 1;
  yield x + 1;
}

let g = echo();
std.generator.next(g)       // {done: false, value: 1}
std.generator.next(g, 10)   // {done: false, value: 11}
```

关闭生成器：

```text
import std;
func worker() {
  defer std.console.write("cleanup");
  yield 1;
  std.console.write("not reached after close");
}

let g = worker();
std.generator.next(g)
std.generator.close(g)      // cleanup，返回 true
std.generator.done(g)       // true
std.generator.next(g)       // {done: true, value: null}
```

错误传播：

```text
import std;
func broken() {
  std.error.fail!(std.error.new("io", "generator boom"));
  yield 1;
}

let g = broken();
let v = std.generator.next(g) on error(e) {
  std.console.write(std.error.kind(e));    // io
  std.console.write(str(e));               // generator boom
  std.error.recover!(0);
};
```

没有 `std.generator.throw`。需要从外部注入错误时，用 `next(g, error)` 发送一个 `error` 值，生成器内部再显式 `fail` 它：

```text
import std;
func worker() {
  let signal = yield 1;
  if (signal is error) {
    std.error.fail!(signal);
  }
  yield 2;
}

let g = worker();
std.generator.next(g)

let v = std.generator.next(g, std.error.new("cancel", "stop")) on error(e) {
  std.console.write(std.error.kind(e));    // cancel
  std.console.write(str(e));               // stop
  std.error.recover!(0);
};
```

生成器内部错误使用 `fail`，调用方用 `on error` 或 `std.result.capture` 恢复。

### 2.3 错误与 result

错误值：

`fail`、运行时错误、`result`、task 失败和 generator 失败共用同一个 `error` 值：

```text
error(kind, message)
```

```text
import std;

let e = std.error.new("io", "connection refused");
e is error
std.error.kind(e)
std.error.message(e)
str(e)
```

`fail` 和 `std.result.err` 会自动把普通值包装成 `error`：

```text
import std;
std.error.fail!("boom");              // error(kind="fail", message="boom")
std.result.err("boom");   // error(kind="error", message="boom")
1 / 0;                    // error(kind="runtime", message="division by zero")
```

同步错误捕获：

```text
import std;

let r = std.result.capture(func() {
  return std.net.tcp_connect("127.0.0.1", 1, 100);
});

std.result.is_err(r)
std.result.error(r)
```

`on error` 同时捕获显式 `fail`、运行时错误和 `result.err`：

```text
import std;
let v = (1 / 0) on error(e) {
  std.console.write(std.error.kind(e));   // runtime
  std.console.write(str(e));              // division by zero
  std.error.recover!(42);
};
```

`on error` 也是 `result` 的统一消费语法：

```text
import std;
func parse(s) {
  if (s == "") { return std.result.err("empty"); }
  return std.result.ok(42);
}

let n = parse(input) on error(e) {
  std.console.write(str(e));
  std.error.recover!(0);
};
```

规则：

| `expr` 的结果 | `on error` 的行为 |
|---|---|
| `ok(v)` | 表达式值是 `v` |
| `err(e)` | 执行 handler |
| `fail` / 运行时错误 | 执行 handler |
| 普通值 | 原样返回 |

- `ok` 只解包一层；
- `on error` 不会自动解包嵌套在普通表达式里的 result；
- 如果只想拿到 result 本身，不要对它使用 `on error`。
- `on error()` 可以不绑定错误值；
- handler 可以用 `recover` / `pass` / `fail` 或 `return` / `break` / `continue` / `goto` 退出；控制流退出时原始错误视为已处理；
- 默认参数值和 `defer` 表达式中的 handler 仍只允许 `recover` / `pass` / `fail`；
- `std.task.wait!(t) on error(e) { ... }`、`std.task.wait!(launch f()) on error(e) { ... }`
  可直接捕获任务内的错误，等价于先写 `(std.task.wait!(t)) on error(e) { ... }`；
- `launch f() on error(...)` 会产生 `launch` warning，因为 handler 不能捕获
  任务体内的 `fail`；请改写为 `wait` 形式。

`try!` / `catch!` 是 `on error` 的默认宏别名写法：

```text
import std;
let n = try! {
  std.error.fail!("boom");
} catch!(e) {
  std.console.write(str(e));              // boom
  std.error.recover!(0);
};
```

`try!` 提供受保护的块表达式；`catch!(e) { ... }` 展开为
`(#recv) on error(e) { ... }`，同样捕获显式 `fail`、运行时错误和 `result.err`。
规范路径是 `std.error.try!` / `std.error.catch!`，可显式写出，包括后缀形式
`expr std.error.catch!(e) { ... }`。`try!` 不把结果包装成 `result`：块成功时整个
表达式直接是块的值，handler 用 `recover` 给出恢复值。需要 result 值时仍用
`std.result.capture` / `capture!`。

`do { ... }` 是块表达式，值为最后一个语句的值：

```text
let v = do {
  let a = parse(input);
  a * 2;
};                                  // v
```

块内语句必须写分号；声明、循环和空块的值是 `null`。`return` / `break` / `continue` 会直接穿出块。作为脚本语句时，块表达式和 `on error` handler 都要写结尾 `;`。

配合 `on error`：

```text
import std;
let n = do {
  let a = parse(input);
  a * 2;
} on error(e) {
  std.console.write(str(e));
  std.error.recover!(0);
};
```

`do { ... } while (...)` 是 do-while 语句，`while` 推荐和 `}` 同一行。

`std.result.unwrap` 在 `err` 时通过 `fail` 抛出，因此可以被 `on error` 捕获：

```text
import std;
let v = std.result.unwrap(std.result.err("boom")) on error(e) {
  std.error.recover!(str(e));
};
```

task 错误恢复：

```text
import std;
let t = launch std.net.tcp_connect_async("127.0.0.1", 1, 1000);
let r = std.task.catch(t).wait();

if (std.result.is_err(r)) {
  std.console.write(std.result.error(r));
}
```

Result API：

```text
import std;
std.result.ok(value)          → result
std.result.err(message)       → result
std.result.is_ok(result)      → bool
std.result.is_err(result)     → bool
std.result.unwrap(result)     → value / std.error.fail!(error)
std.result.unwrap_or(result, default)
std.result.value(result)      → value / null
std.result.error(result)      → error / null
std.result.capture(fn)        → result

std.error.new(kind, message)  → error
std.error.new(message)        → error(kind="error")
std.error.kind(error)         → string
std.error.message(error)      → string
std.error.location(error)     → dict{source, line, column} / null
std.error.trace(error)        → list[dict{source, function, line, column}]
std.error.format_trace(error) → string
```

规则：

- `result` 和 `error` 是独立值类型，不是 dict；
- `ok(result)` 为真，`err(result)` 为假；
- `std.result.error(result)` 返回 `error` 值，`str(error)` 返回消息；
- `fail` 和 `std.result.err` 会把普通值包装成 `error`；
- `fail` 与运行时错误会在抛出点记录源位置和调用栈，捕获后仍可读取；
- `std.error.location` 返回抛出点的 `source` / `line` / `column`，`std.error.new` 创建的错误返回 `null`；
- `std.error.trace` 返回调用栈（最多 64 帧），最内层帧在前；每帧是 `{source, function, line, column}`；
- `std.error.format_trace` 生成与 CLI 诊断一致的多行文本；
- `capture` 捕获同步 `fail` 和运行时错误，并转换成 result；
- `capture` 不打印被捕获的错误；
- `std.result.unwrap` 在 `err` 时通过 `fail` 抛出；
- `std.task.catch(task)` 返回一个总是以 result 完成的 task；
- 使用 `std.task.catch(task).wait()` 恢复 task 失败；
- `std.task.try_wait` / `try_wait_all` 是同步 result 等待；
- `on error` 捕获显式 `fail`、运行时错误和 `result.err`，并对 `result.ok` 解包。

### 2.4 断言

```text
import std;
std.assert.that(condition[, message]) → bool
std.assert.schema(value, spec)        → bool
```

`std.assert.that` 在条件为假时抛出 `kind = "assert"` 的错误；
`std.assert.schema` 按数据描述校验 `value`，失败时抛出同样的错误。
两者都可通过 `on error` 或 `std.result.capture` 捕获，并且不受 release
构建或 `SKI_TYPECHECK` 模式影响。

`spec` 是纯数据描述，不是类型标注：

- 字符串：检查运行时类型，例如 `"int"` / `"string"` / `"list"`；
- `|` 分隔多个类型名，例如 `"int|string"`；
- 列表：空列表表示任意 list；单元素表示同构 list；多元素表示逐位置匹配；
- dict：检查必填字段及其嵌套结构，键名以 `?` 结尾表示可选字段；
- 额外字段默认允许。

示例：

```text
import std;
std.assert.that(age >= 0, "age must be non-negative");

std.assert.schema({"name": "alice", "age": 20}, {
  "name": "string",
  "age": "int",
  "nickname?": "string"
});

std.assert.schema([1, 2, 3], ["int"]);
```

### 2.5 日志

```text
import std;
std.log.log!(level, message[, fields])                 // 宏，level 是 ident
std.log.log_to!(logger, level, message[, fields])      // 宏

std.log.new(options?)                 → logger
std.log.emit(level, message[, fields])
std.log.enabled(level)                → bool
std.log.levels()                      → list[string]
std.log.flush()
std.log.set_level(level)
std.log.format(text)                  → std.log.Format
std.log.output(text)                  → std.log.Output
std.log.timezone(text)                → std.log.TimeZone
std.log.on_error(text)                → std.log.OnError

logger.emit(level, message[, fields])
logger.enabled(level)                 → bool
logger.with(fields)                   → logger
logger.set_level(level)
logger.flush()
```

`options`：

```text
level:    "trace" | "debug" | "info" | "warn" | "error"   // 默认 info
format:   std.log.Format.Text | Json                       // 默认 Text
output:   std.log.Output.Stderr | Stdout | File            // 默认 Stderr
path:     string                                          // output=File 时必填
append:   bool                                            // 默认 true
time:     std.log.TimeZone.Local | Utc                     // 默认 Local
name:     string                                          // 默认 ""
fields:   dict                                            // 基础上下文字段
flush:    bool                                            // 每条记录后 flush，默认 true
on_error: std.log.OnError.Fail | Warn | Ignore             // 默认 Fail
writer:   func(record)                                    // 自定义输出，接收格式化后的整行
```

配置字符串通过 `log.format("text" / "json")`、`log.output("stderr" / "stdout" / "file")`、
`log.timezone("local" / "utc")` 和 `log.on_error("fail" / "warn" / "ignore")`
转换为 enum。

规则：

- 推荐用 `std.log.log!` / `std.log.log_to!` 写日志；模块级 `std.log.emit` 写入默认 logger，`std.log.new` 创建独立 logger；
- `logger` 是 `userdata`，`str(logger)` 返回 `logger(name)`；
- 级别过滤在格式化之前完成，被过滤的调用不产生输出；
- `std.log.enabled(level)` / `logger.enabled(level)` 返回该级别当前是否会输出，不修改 logger 状态；
- `std.log.levels()` 返回 `["trace", "debug", "info", "warn", "error"]`，用于配置校验、CLI 帮助或 UI 下拉；
- 日志级别保持 `string`：宏的 `level` 是 `ident[trace, debug, info, warn, error]`，展开期已校验闭集；而级别来自 `--log-level`、`SKI_LOG_LEVEL`、配置文件和请求选项等字符串边界，只作为输出阈值，不切换代码路径。闭集但纯属配置阈值的参数不强制 enum（对比 `std.bytes.ByteOrder`、`std.fs.OpenMode` 这类决定分支或格式的结构参数）；
- 字段是最后一个 `dict` 参数，与 `fields` 及 `with` 的上下文合并；同名键以调用时参数为准；
- `with` 返回新的 logger，不修改原 logger，共享同一个输出目标；
- text 格式：`2026-11-20T12:34:56.789+08:00 INFO  app: message key=value`；
- json 格式：每行一个 JSON 对象，包含 `time` / `level` / `logger` / `message` / `fields`；
- JSON 中的 `bytes` 编码为 `hex:...`，无法表示的值退化为字符串；
- `std.log.Output.File` 使用追加或覆盖模式打开文件，`flush` 默认每条记录后执行；
- `writer` 接收完整记录文本，与 `output` / `path` 互斥；
- 写入失败默认通过 `fail` 报错，可改为只警告或忽略；
- 日志默认写 stderr，不污染普通 `print` 输出。

### 2.6 defer

```text
import std;
func work() {
  let h = std.fs.open("x", std.fs.OpenMode.Read);
  defer std.io.close(h);

  ...
}
```

规则：

- `defer expr;` 在离开当前函数或代码块时执行；
- 多个 defer 按 LIFO 执行；
- 支持 return / break / continue / 运行时错误；
- 没有其他错误时，defer 内的错误会继续向外传播；
- 已有错误正在展开时，原错误优先，defer 错误以 `error in defer: ...` 作为附加诊断报告；
- 顶层 `defer` 不允许，必须放在函数或代码块中；
- 生成器正常结束时会执行 defer；
- `defer` 表达式中的 `on error` handler 只允许 `recover` / `pass` / `fail`，不能用 `return` / `break` / `continue` / `goto` 跳出；
- 生成器被直接丢弃时不会执行脚本级 defer；如果仍有待执行 defer，析构/GC 时会打印 warning。

### 2.7 std.sys 与 drain

`std.sys` 提供进程级运行时查询。自定义 server / accept loop 可以用 drain 查询
实现有界优雅关闭：

```text
std.sys.drain_requested() -> bool
std.sys.drain_remaining_ms() -> int
std.sys.drain_expired() -> bool
std.sys.drain_effective_timeout(timeout_ms) -> int
```

语义：

```text
drain_requested     收到 SIGTERM（POSIX）或控制台关闭事件（Windows）
drain_remaining_ms  剩余毫秒；无 deadline 返回 -1，已过期返回 0
drain_expired       剩余时间为 0
drain_effective_timeout
  显式 timeout_ms > 0 原样返回
  drain 中且 timeout_ms = 0 时返回剩余时间
  无 drain deadline 返回 0（无限等待）
  deadline 已过期返回 1（立即走 force 路径）
```

示例：

```ski
import std;

while (!std.sys.drain_requested()) {
  let conn = std.net.tcp_accept(listener, 1000);
  ...
}
```

`drain_remaining_ms()` 只在 drain 开始后计时；没有 drain 时返回 `-1`。
`std.server` 内部也使用同一套状态实现 drain。

## 3. 数据、类型与容器

### std.complex

`std.complex` 是内嵌 Ski 源码包，提供复数类型和常用复数运算。`Complex`
是普通的 struct 值类型；C++ 后端只实现数学内核，对脚本不可见。
`Complex` 实现 `Printable`：`str` / `print` 输出形如 `1.0+2.0i`、`1.0-2.0i`，
虚部为 0 时只输出实部。

```ski
import std;
import std.complex;

let a = complex.new(1.0, 2.0);
let b = complex.new(3.0, -1.0);

let c = a + b;
let d = complex.mul(a, b);
let p = complex.to_pair(c);
let restored = complex.from_pair(p);

std.console.write_line(c.re);
std.console.write_line(c.im);
std.console.write_line(complex.abs(c));
std.console.write_line(complex.arg(c));
```

API：

```text
complex.I                           -> Complex  // 虚数单位 0+1i
complex.new(re = 0, im = 0)         -> Complex
complex.to_pair(z)                  -> pair[float, float]
complex.from_pair(p)                -> Complex
complex.re(z)                       -> float
complex.im(z)                       -> float
complex.add(a, b) / sub / mul / div -> Complex
complex.neg(z) / conj(z)            -> Complex
complex.scale(z, factor)            -> Complex
complex.abs(z)                      -> float
complex.arg(z)                      -> float
complex.exp(z) / log(z) / sqrt(z)   -> Complex
complex.pow(a, b)                   -> Complex
complex.sin(z) / cos(z) / tan(z)    -> Complex
complex.sinh(z) / cosh(z) / tanh(z) -> Complex
```

规则：

- `Complex` 内部是独立的 `re` / `im` 字段，不是 pair；
- 目标类型是 `Complex` 时，实 `number` 可隐式转换为 `Complex(re, 0.0)`：
  `let z: Complex = 2.0`、`z + 1.0`、`z * 2.0`、`cv * 2.0`、`cm * 2.0`；
  对复数族（`Complex` / `ComplexVector` / `ComplexMatrix`）还支持可交换的
  左标量写法 `2.0 * z`、`2.0 * cv`、`2.0 * cm`、`2.0 + z`、`2.0 + cv`、
  `2.0 + cm`（以及左操作数为 `Complex` 的 `z + cv`、`z * cm` 等），反向减法
  `2.0 - z`、`2.0 - cv`、`2.0 - cm`（通过内部 `op_rsub` 方法做右操作数减左
  操作数），以及反向除法 `2.0 / z`、`2.0 / cv`、`2.0 / cm`（通过内部
  `op_rdiv` 按复数除法计算）；同一规则也适用于左操作数为 `Complex` 的
  `z - cv`、`z / cm` 等；
- `complex.new(re)` 省略 `im` 时虚部默认为 `0.0`，可显式构造实数对应的复数
  （如 `complex.new(2.0)`）；这仍只是构造函数默认参数，不会让实数在算术表达式中
  自动变成 `Complex`；
- `pair` 只用于 FFI、JSON 和外部交换格式；
- `+` / `-` / `*` / `/` 作用于静态类型已知的 `Complex`；右操作数为实
  `number` 时会隐式转成 `Complex(re, 0.0)`；
- `Complex` 是值语义；相等按 `re` / `im` 分量比较；
- `exp` / `log` / `sqrt` / `pow` / 三角函数使用 C++ 数学内核；
- 第一版不承诺与 C99 `complex.h` 的所有边界行为和分支切割完全一致。

### std.tensor

`std.tensor` 是 C++ 内建模块。`tensor` 是内建 COW 值类型，语义类似
`bytes`：复制共享底层存储，写入返回新值，不会隐式修改原 tensor。

当前实现提供存储、元数据、一维 flat 访问、共享视图、逐元素运算、
归约、轴归约、形状变换、排序、序列化、随机初始化和矩阵乘：

```ski
import std;
import std.tensor;

let m = std.tensor.from_list([[1, 2, 3], [4, 5, 6]]);
let row = std.tensor.slice(m, 0, 0, 1);
let col = std.tensor.slice(m, 1, 1, 3);
let tr = std.tensor.transpose(m);

std.console.write_line(str(std.tensor.to_list(row))); // [1.0, 2.0, 3.0]
std.console.write_line(str(std.tensor.to_list(col))); // [2.0, 5.0]
std.console.write_line(str(std.tensor.shape(tr)));    // [3, 2]
std.console.write_line(str(std.tensor.is_contiguous(tr))); // false

let col2 = std.tensor.set(col, 0, 9);
std.console.write_line(str(std.tensor.to_list(m)));    // 原矩阵不变
std.console.write_line(str(std.tensor.to_list(col2))); // [9.0, 5.0]
```

API：

```text
tensor.zeros(shape, dtype = std.tensor.DType.F64)        -> tensor
tensor.full(shape, value, dtype = std.tensor.DType.F64)  -> tensor
tensor.from_list(values, dtype = std.tensor.DType.F64)   -> tensor
tensor.copy(t)                            -> tensor

tensor.shape(t)                           -> list[int]
tensor.rank(t)                            -> int
tensor.dtype(t)                           -> std.tensor.DType
tensor.dtype_name(t)                      -> string
tensor.dtype_from_string(text)            -> std.tensor.DType
tensor.strides(t)                         -> list[int]
tensor.numel(t)                           -> int
tensor.is_contiguous(t)                   -> bool

tensor.get(t, i)                          -> number
tensor.set(t, i, value)                   -> tensor
tensor.set_many(t, indices, values)       -> tensor
tensor.set_slice(t, dim, start, stop, values) -> tensor
tensor.set_slice_assign(t, dim, start, stop, values) -> tensor
tensor.set_at(t, coordinates, value)      -> tensor
tensor.set_many_at(t, coordinates, values) -> tensor
tensor.get_pair(t, i)                     -> pair[float, float]
tensor.set_pair(t, i, real, imag)         -> tensor
tensor.real(t) / imag(t) / conj(t)        -> tensor
tensor.from_parts(real, imag)             -> tensor
tensor.to_list(t)                         -> list

tensor.slice(t, dim, start, stop[, step])  -> tensor
tensor.transpose(t)                       -> tensor
tensor.reshape(t, shape)                  -> tensor
tensor.contiguous(t)                      -> tensor
tensor.astype(t, dtype)                   -> tensor
tensor.add(a, b) / sub / mul / div        -> tensor
tensor.neg(t) / scale(t, factor)          -> tensor
tensor.fill_assign(t, value)            -> tensor
tensor.add_assign(t, other)                -> tensor
tensor.sub_assign(t, other)                -> tensor
tensor.mul_assign(t, other)                -> tensor
tensor.scale_assign(t, factor)             -> tensor
tensor.copy_assign(t, source)                -> tensor
tensor.div_assign(t, other)                -> tensor
tensor.abs_assign(t)                      -> tensor
tensor.clamp_assign(t, min, max)          -> tensor
tensor.sum(t) / mean(t) / min(t) / max(t) -> number
tensor.sum_axis(t, dim[, keepdim])         -> tensor
tensor.mean_axis(t, dim[, keepdim])        -> tensor
tensor.min_axis(t, dim[, keepdim])         -> tensor
tensor.max_axis(t, dim[, keepdim])         -> tensor
tensor.argmax(t) / argmin(t)               -> int
tensor.argmax_axis(t, dim[, keepdim])      -> tensor
tensor.argmin_axis(t, dim[, keepdim])      -> tensor
tensor.permute(t, axes)                    -> tensor
tensor.squeeze(t[, dim])                   -> tensor
tensor.unsqueeze(t, dim)                   -> tensor
tensor.slice_multi(t, starts, stops)       -> tensor
tensor.at(t, indices)                      -> number
tensor.take(t, indices)                    -> tensor
tensor.abs(t) / sqrt(t) / exp(t) / log(t)  -> tensor
tensor.pow(a, b)                           -> tensor
tensor.atan2(y, x)                         -> tensor
tensor.where(cond, a, b)                   -> tensor
tensor.clamp(t, min, max)                  -> tensor
tensor.sort(t[, dim[, descending]])        -> tensor
tensor.argsort(t[, dim[, descending]])     -> tensor
tensor.top_k(t, k[, dim])                  -> list[tensor]
tensor.to_bytes(t)                         -> bytes
tensor.from_bytes(bytes[, dtype])          -> tensor
tensor.rand(shape[, dtype])                -> tensor
tensor.randn(shape[, dtype])               -> tensor
tensor.randint(shape, low, high[, dtype])  -> tensor
tensor.seed(seed)                          -> bool
tensor.matmul(a, b)                       -> tensor
tensor.bmm(a, b)                          -> tensor
tensor.broadcast_to(t, shape)             -> tensor
tensor.concat(tensors, dim)               -> tensor
tensor.split(t, dim, parts)               -> list[tensor]
tensor.gather(t, indices, dim)            -> tensor
tensor.quantize_symmetric(t[, bits])      -> list[tensor]
tensor.quantize_symmetric_axis(t, dim[, bits]) -> list[tensor]
tensor.dequantize_symmetric(values, scale, dim[, dtype]) -> tensor
tensor.unfold2d(t, kernel_h, kernel_w[, stride_h[, stride_w[, padding[, dilation]]]]) -> tensor
tensor.matmul_i8_scaled(a, b, scale, dim[, bias[, dtype]]) -> tensor
tensor.equal(a, b)                        -> bool
tensor.all_close(a, b)                    -> bool

tensor.call(name, inputs[, options])      -> tensor | list[tensor]
tensor.has_op(name)                       -> bool
tensor.ops()                              -> list[string]

tensor.plugin_load(path_or_name)          -> string
tensor.plugin_unload(name)                -> bool
tensor.plugin_list()                      -> list[dict]

tensor.bind(name)                         -> tensor_op
tensor.call_bound(op, inputs[, options])  -> tensor | list[tensor]
tensor.op_close(op)                       -> bool

tensor.set_backend(op, backend[, options]) -> string
tensor.clear_backend(op[, options])       -> bool
tensor.backend(op[, options])             -> string | null
tensor.backends()                         -> list[dict]
```

规则：

- dtype 使用 `std.tensor.DType`：`F32` / `F64` / `F16` / `BF16` / `I8` /
  `U8` / `U16` / `U32` / `I16` / `I32` / `I64`，以及 `C64` / `C128`；默认
  `std.tensor.DType.F64`；`I8` / `U8` 使用 1 字节存储，`U16` / `I16` /
  `F16` / `BF16` 使用 2 字节，`U32` 使用 4 字节；无符号 dtype 值域为
  `0..最大值`，越界报 `tensor.overflow`，脚本侧始终以非负 `int` 读写；
  `I16` 读写按有符号整数转换；字符串别名（`uint8` / `uint16` / `uint32` /
  `int16` / `half` / `bfloat16` 等）通过
  `std.tensor.dtype_from_string(text)` 转换；
- shape 是 `list[int]`；空列表表示 rank 0，任一维为 0 表示空 tensor；
- 最大 rank 为 8，覆盖主流 ML 推理（标量到 5D 视频 / 3D 卷积并留有余量）；
  更高维数据应 reshape 或拆分为低 rank tensor；shape 乘积溢出报
  `tensor.overflow`；
- `get` / `set` 的 `i` 是逻辑 row-major 的一维 flat index，不是 `t[i, j]`；
- complex dtype 使用 `get_pair` / `set_pair` 读写实部/虚部；`get` / `set`
  对 complex dtype 报 `tensor.unsupported_dtype`；`from_parts` 要求两个
  shape 相同、同为 `f32` 或同为 `f64` 的实数 tensor，输出对应的
  `complex64` / `complex128`；
- complex tensor 支持 `slice` / `reshape` / `squeeze` / `unsqueeze` /
  `transpose` / `contiguous` 等视图操作，以及 `add` / `sub` / `mul` / `div`
  / `scale` / `neg` / `conj` / `matmul` / `equal` / `all_close` 和
  `_assign` 原地变体；`exp` / `log` / `sqrt` / `pow` 支持 complex，
  除 `abs` 返回 `f64` 幅值外，结果保持输入 complex dtype（`complex64`
  不会静默提升）；
- `set_slice` / `set_slice_assign` / `set_many` / `set_many_at` 对 complex 目标
  也接受 complex 值：`values` 可以是 complex tensor，或由数字与
  `std.complex.Complex` 组成的同 shape list（数字按虚部 `0` 写入）；实数目标
  传入 complex tensor 仍报 `tensor.unsupported_dtype`；
- `set` 始终返回新的 dense tensor，父 tensor 和别名不会改变；对视图 `set`
  返回该视图 shape 的 dense 新值，不会隐式写回父 tensor；
- `set_many(t, indices, values)` 在一个 batch 内更新多个 flat index：`indices`
  可以是 `list[int]` 或 rank-1 整数 tensor，`values` 可以是 `list[number]`
  或 rank-1 实数 tensor；只复制一次目标 tensor，复杂度从 `O(k * numel)`
  降为 `O(numel + k)`；重复索引按顺序写入，后写覆盖先写；
- `set_slice(t, dim, start, stop, values)` 更新半开区间 `[start, stop)`；
  `values` 可以匹配完整 slice shape；当 slice 长度为 1 时，也可以省略该轴
  （例如矩阵行/列更新）；同样只复制一次目标 tensor；
- `set_at(t, coordinates, value)` 使用逻辑坐标更新单个元素；`coordinates`
  是 `list[int]`，长度必须等于 tensor rank；rank 0 tensor 使用空 list；
- `set_many_at(t, coordinates, values)` 批量更新逻辑坐标；`coordinates`
  是 `list[list[int]]`，`values` 规则与 `set_many` 一致；重复坐标后写覆盖
  先写；只复制一次目标 tensor；
- 坐标接口统一使用 `list[int]`，不使用 tuple/pair；坐标按 row-major
  逻辑顺序解释，越界报 `tensor.index`，长度与 rank 不符报 `tensor.rank`；
- `from_list` 接受矩形嵌套列表，例如 `[[1, 2], [3, 4]]`；
- `slice` 使用半开区间 `[start, stop)`，不支持负索引；省略 step 或 step 为 1
  时返回共享视图，正 step 返回 strided view，负 step 返回按 `|step|` 反转的
  稠密副本（`[stop-1, stop-1-step, ... >= start]`）；step 不能为 0；
- `transpose` 反转所有轴并交换 stride，返回共享视图；rank 2 时即矩阵转置；
- `reshape` 只接受连续 tensor，或只去掉长度为 1 的轴（用于 `Matrix.col` 这类
  strided 视图）；其他非连续布局报 `tensor.not_contiguous`，元素数不匹配报
  `tensor.shape_mismatch`；
- `contiguous` 已连续时返回自身，否则返回 dense 副本；
- `astype` 总是生成 dense 副本；整数越界报 `tensor.overflow`；实数可转为
  complex（虚部为 0），complex 转实数因有损而报 `tensor.unsupported_dtype`，
  应使用 `real()` / `imag()`；
- `add` / `sub` / `mul` 要求 shape 与 dtype 一致；整数溢出报
  `tensor.overflow`；
- `div` 接受浮点或 complex dtype，整数 tensor 需先 `astype`；complex 除零
  报 `tensor.invalid_value`；
- `scale` 对整数 tensor 要求整数 factor；浮点 tensor 接受任意 number；
- tensor 的 `*_assign` 自由函数（`fill_assign` / `add_assign` / `sub_assign` / `mul_assign` / `div_assign` / `scale_assign` / `abs_assign` / `clamp_assign` / `copy_assign` / `set_slice_assign`）在 tensor 唯一且连续时直接原地更新；共享或视图时返回新 tensor，调用者应写 `t = ...` 以保留结果；dtype、shape 与溢出规则分别与 `full` / `add` / `sub` / `mul` / `scale` / `astype` 一致；
- 容器、wrapper 与 tensor 方法层统一使用 `_in_place`；tensor 的 `*_assign` 仅作为 `std.tensor` 模块自由函数保留；
- tensor 的原地操作也可以作为方法调用：`t.add_in_place(other)`、`t.sub_in_place(other)`、`t.mul_in_place(other)`、`t.div_in_place(other)`、`t.scale_in_place(factor)`、`t.abs_in_place()`、`t.clamp_in_place(min, max)`、`t.fill_in_place(value)`，分别调用对应的 `std.tensor.*_assign` 自由函数；方法形式会把结果写回接收者，接收者必须是可写变量、字段或下标；
- 浮点归约使用 `f64` 累加；整数归约使用 `i64` 累加，溢出报
  `tensor.overflow`；`mean` 返回浮点值；
- 空 tensor 的 `sum` 返回 0；`mean` / `min` / `max` 对空 tensor 报
  `tensor.shape`；complex dtype 的 `sum` / `mean` / `min` / `max` 当前报
  `tensor.unsupported_dtype`，需要显式取 `real()` / `imag()` 后再归约；
- `sum_axis` / `mean_axis` / `min_axis` / `max_axis` / `argmax_axis` /
  `argmin_axis` 沿单个轴归约；默认去掉该轴，`keepdim = true` 时保留长度 1
  的轴；整数 `mean_axis` 输出 `f64`，其他归约保持输入 dtype，`arg*_axis`
  输出 `i64`；空轴只有 `sum_axis` 返回 0，其余报 `tensor.shape`；
- `argmax(t)` / `argmin(t)` 在逻辑 row-major 顺序上返回第一个极值的 flat
  index；complex dtype 报 `tensor.unsupported_dtype`；
- `permute` 返回共享视图，`axes` 必须是 `0..rank-1` 的一个排列；
- `squeeze(t)` 去掉所有长度为 1 的轴；`squeeze(t, dim)` 只去掉指定轴，该轴
  长度不为 1 时报 `tensor.shape`；`unsqueeze(t, dim)` 在 `0..rank` 位置插入
  长度 1 的轴；两者都返回共享视图；
- `slice_multi(t, starts, stops)` 对每一维使用半开区间 `[start, stop)`，
  返回共享视图；范围越界报 `tensor.index`；
- `at(t, indices)` 按多索引返回标量，索引长度必须等于 rank；complex dtype
  使用 `get_pair` 或先取 `real()` / `imag()`；
- `take(t, indices)` 用 `i8` / `i16` / `i32` / `i64` 索引 tensor 选择 flat 元素，
  输出 shape 等于索引 shape；越界报 `tensor.index`；
- `abs` 对整数保持 dtype，对 complex 输出 `f64` 幅值；`sqrt` / `exp` /
  `log` 只接受浮点 dtype；`atan2(y, x)` 要求两个同 shape、同 dtype 的
  `f32` / `f64` tensor，逐元素返回 `atan2(y, x)`；`pow` 要求两个输入 shape 与 dtype 一致，整数指数
  必须非负，溢出报 `tensor.overflow`；
- `where(cond, a, b)` 以 `cond` 的非零元素选择 `a` 或 `b`；`a` / `b` 可以是
  tensor 或标量，tensor 分支必须与 `cond` shape 相同且 dtype 一致；
- `clamp(t, min, max)` 在下界/上界处截断；`min > max` 报
  `tensor.invalid_value`；
- `sort` / `argsort` 省略 `dim` 时按 flat 顺序排序并返回 rank-1 结果；给定
  `dim` 时在每一 lane 内排序，`argsort` 的索引是沿该轴的相对位置。
  `descending = true` 时降序；`argsort` 返回 `i64` 索引；
  `top_k(t, k[, dim])` 返回 `[values, indices]`，按数值降序取前 `k` 个；
- `to_bytes` / `from_bytes` 使用带 magic、版本、dtype、rank 和 shape 的
  小端容器，payload 是连续逻辑元素；不承诺跨版本或跨 ABI 稳定；
- `rand` / `randn` 接受浮点 dtype（默认 `f64`），`randint` 接受整数 dtype
  （默认 `i64`）且要求 `low < high`；`seed` 设置当前线程的 tensor RNG；
- `matmul` 只接受 rank 2，内维必须匹配，结果为 `(m, n)`；非连续输入在
  入口显式连续化；浮点累加使用 `f64`，整数累加使用 `i64`；complex dtype
  使用复数乘法，实部和虚部分别累加；`i8` × `i8` 使用 `int32` 累加并返回
  `i32`，连续输入走 AVX2 int8 kernel，`SKI_SIMD_LEVEL=scalar` 时回退标量；
  `u8` × `u8` 同样返回 `i32` 并有 AVX2 kernel；
  `i16` / `i32` / `i64` 保持输入 dtype，使用 `i64` 累加，结果超出目标 dtype
  时报 `tensor.overflow`；
- `bmm` 接受 rank-3 `(B, M, K)` 与 `(B, K, N)`，逐 batch 复用 `matmul`，
  结果为 `(B, M, N)`；`i8` 输入同样返回 `i32`；
- `broadcast_to` 从右侧对齐维度，源维度为 1 时扩展到目标维度，其余不匹配报
  `tensor.shape_mismatch`；只接受连续源 tensor；
- `concat` 要求所有输入 rank、dtype 一致，除拼接维度外其余维度相同；返回
  新的 dense tensor；
- `split(t, dim, parts)` 要求该维可被 `parts` 整除，返回若干共享视图；
- `gather(t, indices, dim)` 的 `indices` 是 rank-1 `i32` / `i64` tensor，
  按索引在 `dim` 上选择；越界报 `tensor.index`；
- `quantize_symmetric(t[, bits])` 对连续张量做 per-tensor 对称量化，返回
  `[values(i8), scale(f64 rank-1)]`；`bits` 支持 `2..8`；
- `quantize_symmetric_axis(t, dim[, bits])` 按 `dim` 上每个索引统计
  `max(|·|)`，返回同样 shape 的 i8 `values` 和长度 `shape[dim]` 的
  `scale`；用于按输出通道量化 Linear / Conv 权重；
- `dequantize_symmetric(values, scale, dim[, dtype])` 用标量 scale（长度 1）
  或沿 `dim` 的 per-index scale 还原为 `f32` / `f64` 张量；scale 长度与
  `shape[dim]` 不匹配报 `tensor.shape_mismatch`；
- `unfold2d(t, kernel_h, kernel_w[, stride_h[, stride_w[, padding[,
  dilation]]]])` 对 rank-4 输入做 im2col，返回
  `[N, C*KH*KW, out_h*out_w]`；支持 padding / dilation / stride，非连续
  输入自动连续化；
- `matmul_i8_scaled(a, b, scale, dim[, bias[, dtype]])` 对两个 rank-2 i8
  张量做整数 matmul，并在同一次 C++ 调用中按 `dim`（0=行，1=列）应用
  `scale` 和可选 `bias`，直接输出 `f32` / `f64`；`scale` 长度必须为 1 或
  对应轴长度，`bias` 长度必须等于对应轴长度；
- `f16` / `bf16` 读取时转 `double`，写入时按 IEEE binary16 / bfloat16
  舍入；连续输入的 matmul 使用 AVX2：`f16` 走 F16C + FMA，`bf16` 走
  位拼接转换 + FMA，均 16 列并行、`f32` 累加；逐元素 add/sub/mul/div
  与 scale 对连续输入也走 AVX2（`f16` 用 F16C，`bf16` 用位拼接）；
  `sum` / `min` / `max` 归约同样使用 AVX2，累加转 `f64`；无对应 CPU 特性
  或非连续时回退标量转换；
- 连续 `f32` / `f64` 运算使用 AVX2 运行时检测，非连续路径使用标量实现；
  `SKI_SIMD=OFF` 可关闭 SIMD，`SKI_SIMD_LEVEL=scalar|avx2` 可强制选择；
- `tensor.equal` 按 dtype、shape 和逐元素值精确比较；`tensor.all_close`
  使用 `rtol = 1e-5`、`atol = 1e-8`，整数 dtype 仍按精确值比较；
- tensor 相等按 dtype、shape 和逐元素值比较；空 tensor 为假值；
- tensor 不可作为 dict / set key。

扩展 op：

- `tensor.call(name, inputs[, options])` 调用注册表中的 op；`inputs` 可以是单个 tensor 或 tensor 列表；
- `options` 支持 `deterministic`；`allow_inplace` 为预留选项，第一版不会把输入作为可写别名传给 op；未知 key 报错；
- 单个输出直接返回 tensor，多输出返回 `list[tensor]`；
- `tensor.has_op(name)` 查询 op，`tensor.ops()` 返回已注册 op 名列表；
- 第一版内置示例 op 为 `copy`；矩阵算法和后端插件后续通过独立 tensor 插件 ABI 注册；
- 扩展 op 默认保持值语义：输入只读，输出是新 tensor；原地写需要后续受控 ABI。

Tensor 插件：

- `tensor.plugin_load(path)` 加载 `.dll` / `.so` / `.dylib`，返回插件名；
  参数也可以是短名（如 `"openblas"`）：不含路径分隔符且不以库后缀结尾时，按
  `SKI_TENSOR_PLUGIN_PATH`（路径列表）、`<exe目录>/plugins`、
  `<exe目录>/../lib/ski/plugins` 的顺序查找
  `libski_tensor_<name>.<ext>` / `ski_tensor_<name>.<ext>`；
- `tensor.plugin_unload(name)` 严格卸载；还有 bound op、active call 或 pending async 时返回 `tensor.plugin_busy`；
- `tensor.plugin_list()` 返回 `{name, path, op_count}` 列表；
- 插件 ABI 独立于 `ski_module`，通过 opaque `ski_tensor` 和 `ski_tensor_api` 访问数据；
- 第三方模块内加载仍受 `SKI_ALLOW_NATIVE` 和 check-only 策略约束。

Bound op：

- `tensor.bind(name)` 把 op 解析成 bound handle，调用时不再按名字查表；
- bound handle 必须显式 `tensor.op_close(op)`；关闭后调用报 `tensor.op_closed`；
- `op_close` 幂等；
- 只要还有 bound op，`tensor.plugin_unload` 返回 `tensor.plugin_busy`；
- bound handle 被 GC 回收时也会释放；标准库 facade 不应缓存永久 bound handle。

Backend override：

- `tensor.set_backend("matmul", "openblas.matmul")` 把核心 op 切换到插件实现；
- `set_backend("matmul", "openblas.matmul_f32", {"dtype": std.tensor.DType.F32})` 可注册 dtype 专用 backend；未匹配时回退到通用 backend；
- 设置 backend 会持有 bound op，插件在 `clear_backend` 前不能卸载；
- `tensor.backend("matmul")` 返回通用 backend 名，`tensor.backend("matmul", {"dtype": std.tensor.DType.F32})` 返回按 dtype 解析后的 backend；
- `tensor.backends()` 返回当前所有 backend override，每项形如
  `{"op": ..., "dtype": ..., "backend": ...}`；`dtype` 为 `null` 表示通用
  override，否则是 `std.tensor.DType`；
- `tensor.clear_backend("matmul")` 释放通用 backend；`clear_backend("matmul", {"dtype": std.tensor.DType.F32})` 释放对应 dtype 专用 backend；
- 当前开放 `matmul`、`solve`、`inverse`、`det` 覆盖；`solve` 覆盖同时作用于
  `linalg.solve` / `linalg.solve_vector`；OpenBLAS 参考插件提供
  `openblas.solve` / `openblas.inverse` / `openblas.det`（f64）和 `*_f32`
  版本；整数仍走 core；
- `set_backend("qr" | "svd" | "cholesky" | "lstsq" | "eigh" | "eigvals" |
  "eig" | "complex_*", backend[, options])` 同样可以覆盖 `std.linalg`
  的分解入口；未设置时保持“插件同名 op 优先，否则原生 fallback”的默认语义；
- 后端只改变实现选择，不改变 API、shape、dtype 或错误 kind；默认构建不加载任何
  可选后端。

错误 kind：

| kind | 触发条件 |
| --- | --- |
| `tensor.shape` | shape 非法、shape 乘积/字节数溢出、空 tensor 无法归约 |
| `tensor.shape_mismatch` | 逐元素运算 shape 不同、reshape 元素数不同、matmul 内维不同 |
| `tensor.dtype_mismatch` | 运算、dot、matmul 或赋值 dtype 不同 |
| `tensor.rank` | rank 超过限制（当前 8），或 Vector / Matrix / matmul 的 rank 不符合要求 |
| `tensor.index` | flat index、slice 范围、维度或视图越界 |
| `tensor.overflow` | 整数算术、整数归约/点积/矩阵乘或索引元数据溢出 |
| `tensor.not_contiguous` | 非连续布局无法做 reshape |
| `tensor.unsupported_dtype` | 未知 dtype，或整数 tensor 调用 `tensor.div` |
| `tensor.op_unknown` | 扩展 op 未注册 |
| `tensor.op_exists` | 重复注册扩展 op |
| `tensor.op_arity` | 扩展 op 输入数量不匹配 |
| `tensor.op_invalid` | op 描述符非法或输出数量不对 |
| `tensor.op_error` | 扩展 op 执行失败或抛出异常 |
| `tensor.op_closed` | bound op 已关闭 |
| `tensor.plugin_load` | 无法打开或初始化 tensor 插件 |
| `tensor.plugin_not_loaded` | 卸载未加载的 tensor 插件 |
| `tensor.plugin_busy` | 仍有 bound op、active call 或 pending async |
| `tensor.plugin_unloading` | 插件正在卸载 |
| `tensor.abi_mismatch` | tensor 插件 ABI 版本或描述符不匹配 |

### std.linalg

`std.linalg` 是内嵌 Ski 源码包，提供基于 `tensor` 的 `Vector` / `Matrix`
rank 1 / rank 2 包装类型。包装只保存 tensor handle，不复制底层数据。
同一包还提供可选的 `ComplexVector` / `ComplexMatrix` 封装，底层是单个交错的
`complex64` / `complex128` tensor；`real()` / `imag()` 返回同 shape 的分量值副本，
`to_tensor()` 返回底层 complex tensor。

```ski
import std;
import std.linalg;
import {Matrix, Vector} from std.linalg;

let m = Matrix.new(
  std.tensor.from_list([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]]));
let row = m[0];                                 // 行 Matrix view [1, 3]；m[0][j] 取标量
let col = m.col(1);
m[1][2] = 9.0;                                 // 下标链写回 m
m = m.set_row(0, Vector.new(
  std.tensor.from_list([7.0, 8.0, 9.0])));

std.console.write_line(str(m.rows()));          // 2
std.console.write_line(str(m.cols()));          // 3
std.console.write_line(str(row.length()));      // 3
std.console.write_line(str(std.tensor.to_list(row.to_tensor()))); // [1.0, 2.0, 3.0]
std.console.write_line(str(std.tensor.to_list(col.to_tensor()))); // [2.0, 5.0]
std.console.write_line(str(std.tensor.to_list(m.to_tensor()))); // [[7.0, 8.0, 9.0], [4.0, 5.0, 9.0]]

let v = Vector.new(std.tensor.from_list([1.0, 2.0, 3.0]));
std.console.write_line(str(linalg.dot(v, v))); // 14.0

let product = linalg.matmul(m, Matrix.new(
  std.tensor.from_list([[1.0, 0.0], [0.0, 1.0], [1.0, 1.0]])));
std.console.write_line(str(std.tensor.shape(product.to_tensor()))); // [2, 2]
```

API：

```text
Vector.new(t | values)      -> Vector   // tensor 或 list，rank 1 校验
Matrix.new(t | rows)        -> Matrix   // tensor 或嵌套 list，rank 2 校验
linalg.vector(values, dtype = std.tensor.DType.F64) -> Vector
linalg.matrix(rows, dtype = std.tensor.DType.F64)   -> Matrix
linalg.column_matrix(v)     -> Matrix   // 列矩阵 [v.len(), 1]（共享 view）
linalg.row_matrix(v)        -> Matrix   // 行矩阵 [1, v.len()]（共享 view）

v.len() / v.length() / v.to_tensor() / v.contiguous()
v.to_column_matrix()        -> Matrix   // 列矩阵 [v.len(), 1]（共享 view）
v.to_row_matrix()           -> Matrix   // 行矩阵 [1, v.len()]（共享 view）

MatrixLine.new(t)           -> MatrixLine  // rank-2，shape [1, n] / [n, 1]
m.line(i)                   -> MatrixLine  // 第 i 行 line view
line.length() / shape() / strides() / is_contiguous() / to_tensor()
line == other
line.get(k) / line.at(k)     -> number
line.set_at(k, value)       -> MatrixLine
line.item()                 -> number      // 恰好一个元素
line.slice(start, stop)     -> MatrixLine  // 沿长轴
line.to_vector()            -> Vector
line.to_matrix()            -> Matrix
line.contiguous()
line.equal(other) / line.all_close(other) -> bool
v.get(i)                    -> number
v.at(i)                     -> number
v.set(i, value)             -> Vector
v.set_at(i, value)          -> Vector
v[i] / v[i] = value         // 下标读写（写回接收者）
v.slice(start, stop)        -> Vector  // 下标切片 view
v.set_many(indices, values) -> Vector
v.set_slice(start, stop, values) -> Vector
v.set_slice_range(start, stop, step, values) -> Vector
v.set_in_place(i, value)     -> Vector
v.add_in_place(w) / v.sub_in_place(w) / v.scale_in_place(factor) -> Vector
v.norm()                    -> number
v.equal(w) / v.all_close(w) -> bool
v == w / v != w
v.iter()                    // generator[Complex]

m.rows() / m.cols() / m.length() / m.to_tensor() / m.contiguous()
m.shape() / m.strides() / m.is_contiguous()
m.get(i, j)                 -> number
m.at(i)                     -> MatrixLine
m.set(i, j, value)          -> Matrix
m.set_at(i, row: Vector)    -> Matrix
m[i] / m[i] = row           // 行 Matrix view [1, cols]；写回 Matrix
m[i][j] / m[i][j] = value   // 行 view 元素标量读写
m[i:j] / m[i:j][k:l]        // 行范围 / 子矩阵块 view（逐维切片）
m[0:][j]                    // 按下一轴取列 Matrix view（shape [rows,1]）
m[0:][j].to_vector()        // 显式转 Vector；目标为 Vector 时也会自动转换
m[0:][j] = vec              // 列 view 写回（Vector 右值）
m[i:j] = block / m[0:2] = vec // slice 左值赋值；退化 1D view 接受 Vector
m.to_vector()               // shape [1,n]/[n,1] 的 Matrix view 显式转 Vector
m.set_slice_range(start, stop, step, values) -> Matrix
m.slice(dim, start, stop)   -> Matrix
m.slice_multi(starts, stops) -> Matrix
m.squeeze(dim)              -> Vector
m.unsqueeze(dim)            -> tensor
m.reshape(shape)            -> tensor
m.set_many_at(coordinates, values) -> Matrix
m.set_in_place(i, j, value) -> Matrix
m.add_in_place(n) / m.sub_in_place(n) / m.scale_in_place(factor) -> Matrix
m.transpose()               -> Matrix
m.trace()                   -> number
m.norm()                    -> number
m.equal(n) / m.all_close(n) -> bool
m == n

m.row(i)                    -> Vector
m.col(j)                    -> Vector
m.set_row(i, v)             -> Matrix
m.set_col(j, v)             -> Matrix

linalg.dot(v, w)            -> number
linalg.matmul(a, b)         -> Matrix
linalg.qr(a)                -> [Matrix, Matrix]
linalg.svd(a)               -> [Matrix, Vector, Matrix]
linalg.eigh(a)              -> [Vector, Matrix]
linalg.eigvals(a)           -> [Vector, Vector]
linalg.eig(a)               -> [Vector, Vector, Matrix, Matrix]
linalg.cholesky(a)          -> Matrix
linalg.cholesky_solve(a, b) -> Matrix
linalg.cholesky_solve_vector(a, b) -> Vector
linalg.logdet(a)            -> number
linalg.least_squares(a, b)  -> Vector
linalg.pseudo_inverse(a)    -> Matrix
linalg.rank(a)              -> int
linalg.condition_number(a)  -> number
linalg.spectral_norm(a)     -> number
linalg.nuclear_norm(a)      -> number
linalg.det(m)               -> number
linalg.solve(a, b)          -> Matrix
linalg.solve_vector(a, b)   -> Vector
linalg.inverse(a)           -> Matrix
linalg.identity(n, dtype = std.tensor.DType.F64) -> Matrix
linalg.diag(v)              -> Matrix

ComplexVector.new(re: Vector?, im: Vector? = null) -> ComplexVector
ComplexMatrix.new(re: Matrix?, im: Matrix? = null) -> ComplexMatrix
linalg.complex_vector(real_values, imag_values[, dtype]) -> ComplexVector
linalg.complex_matrix(real_rows, imag_rows[, dtype]) -> ComplexMatrix
linalg.complex_vector_zeros(n[, dtype]) -> ComplexVector
linalg.complex_zeros(rows, cols[, dtype]) -> ComplexMatrix
linalg.complex_identity(n[, dtype]) -> ComplexMatrix
linalg.complex_dot(a, b) -> Complex
linalg.complex_matmul(a, b) -> ComplexMatrix
linalg.complex_solve(a, b) -> ComplexMatrix
linalg.complex_solve_vector(a, b) -> ComplexVector
linalg.complex_inverse(a) -> ComplexMatrix
linalg.complex_det(a) -> Complex
linalg.complex_eig(a) -> [ComplexVector, ComplexMatrix]
linalg.complex_eigvals(a) -> ComplexVector

v.len() / v.length() / v.to_tensor() / v.real() / v.imag()
v.to_tensors() / v.contiguous()
v.shape() / v.strides() / v.is_contiguous()
v.get(i) / v.at(i)          -> Complex
v[i] / v[i] = z             // 下标读写（写回接收者）
v.set(i, z) / v.set_at(i, z) -> ComplexVector
v.set_many(indices, values) -> ComplexVector
v.set_slice(start, stop, values) -> ComplexVector
v.set_slice_range(start, stop, step, values) -> ComplexVector
v[a:b] / v[a:b] = w        // 切片 view / 切片赋值
v.slice(start, stop) / v.slice_range(start, stop, step) -> ComplexVector
v.set_in_place(i, z) / v.add_in_place(w) / v.sub_in_place(w)
v.scale_in_place(z)         -> ComplexVector
v.to_column_matrix() / v.to_row_matrix() -> ComplexMatrix
v.conj() / v.neg() / -v
v.scale(factor) / v * scalar  // scalar: number 或 Complex
v ** w                      -> Complex  // 复数幂（std::pow 主值）
number ** v                 -> Complex  // 通过 ReversePow.op_rpow
v + scalar / v - scalar / scalar + v / scalar * v
v / scalar / scalar / v / scalar - v  // 标量按 Complex 隐式转换
v.hadamard(w)               -> ComplexVector
v.dot(w)                    -> Complex
v.norm()                    -> number
v.equal(w) / v.all_close(w) -> bool
v == w / v != w
v.iter()                    // generator[Complex]

m.rows() / m.cols() / m.length() / m.to_tensor() / m.real() / m.imag()
m.to_tensors() / m.contiguous()
m.shape() / m.strides() / m.is_contiguous()
m.get(i, j)                 -> Complex
m[i]                        // ComplexMatrixLine；m[i][j] 取 Complex 标量
m[a:b][j]                   // 列 line；m[a:b][c:d] 子矩阵块 view
m.at(i)                     -> ComplexMatrixLine
m.line(i)                   -> ComplexMatrixLine
ComplexMatrixLine.new(t)    -> ComplexMatrixLine
line.get(k) / line.at(k)     -> Complex
line.set_at(k, z)          -> ComplexMatrixLine
line.item()                -> Complex
line.slice(start, stop) / slice_range(start, stop, step) / set_slice_range(start, stop, step, values) -> ComplexMatrixLine
line.to_vector()           -> ComplexVector
line.to_matrix()           -> ComplexMatrix
line.length() / shape() / strides() / is_contiguous() / to_tensor()
line == other
m.set_at(i, row: ComplexVector)
m[i] = row / m[i][j] = z / m[a:b] = block / m[a:b][j] = vec
m.set(i, j, z)              -> ComplexMatrix
m.set_many_at(coordinates, values) -> ComplexMatrix
m.slice(dim, start, stop) / m.slice_range(start, stop, step) -> ComplexMatrix
m.set_slice_range(start, stop, step, values) -> ComplexMatrix
m.slice_multi(starts, stops) -> ComplexMatrix
m.squeeze(dim)             -> ComplexVector
m.unsqueeze(dim) / m.reshape(shape) -> tensor
m.to_vector()              -> ComplexVector  // shape [1, n] / [n, 1]
m.set_in_place(i, j, z) / m.add_in_place(n) / m.sub_in_place(n)
m.scale_in_place(z)         -> ComplexMatrix
m.conj() / m.neg() / -m
m.scale(factor) / m * scalar  // scalar: number 或 Complex
m + scalar / m - scalar / scalar + m / scalar * m
m / scalar / scalar / m / scalar - m  // 标量按 Complex 隐式转换
m.hadamard(n)               -> ComplexMatrix
m.transpose() / m.adjoint()
m.matmul(n)                 -> ComplexMatrix
m.trace()                   -> Complex
m.norm()                    -> number
m.equal(n) / m.all_close(n) -> bool
m == n
m.row(i)                    -> ComplexVector
m.col(j)                    -> ComplexVector
m.set_row(i, v) / m.set_col(j, v) -> ComplexMatrix
```

`import std.linalg;` 只绑定包命名空间；类型标注写 `linalg.Vector` /
`linalg.Matrix` / `linalg.ComplexVector` / `linalg.ComplexMatrix`。
要使用裸类型名和 `Type.new(...)`，必须选择导入类型：

```ski
import {Vector, Matrix, ComplexVector, ComplexMatrix} from std.linalg;

let m = Matrix.new(std.tensor.zeros([2, 2]));
```

普通 `import std.linalg;` 不再把导出类型泄漏到当前值/类型作用域。

这是 `std.linalg` 的构造 API 约定，不是所有包的统一规则：有的包使用
`pkg.new(...)`（如 `complex.new`），有的使用 struct literal，`Type.new`
并不是语言为所有类型自动生成的。

规则：

- `Vector.new` / `Matrix.new` 接受 tensor 或 list（list 经
  `std.tensor.from_list` 转为默认 `f64` tensor再校验 rank）；rank 不匹配时报
  `tensor.rank`；
- `v.to_column_matrix()` / `v.to_row_matrix()`（以及等价的包级辅助
  `linalg.column_matrix(v)` / `linalg.row_matrix(v)`）从 `Vector` 快速构造
  `[n, 1]` 列矩阵或 `[1, n]` 行矩阵；底层用 `tensor.unsqueeze` 共享 view
  （保持 dtype，COW 隔离），可直接传给 `linalg.matmul`；
- `linalg.vector(values)` 接受一维 list，`linalg.matrix(rows)` 接受二维
  嵌套 list；两者都支持可选 dtype，默认 `f64`；
- `get` / `set` 使用二维索引 `(i, j)` 或一维索引 `i`，越界报
  `tensor.index`；
- `set` 返回新的 Matrix / Vector，不隐式修改原值；对非连续视图调用 `set`
  会得到该视图 shape 的 dense 新值；
- `Vector` / `Matrix` 实现 `std.ops.Indexable` / `MutableIndexable`：`v[i]`
  读取元素；`Matrix` 实现 `Indexable[int, MatrixLine]`，完整 `m` 上 `m[i]`
  得到行 line（shape `[1, cols]`），`m[i][j]` 对 line 取标量；sliced view 的
  `m[0:][j]` 得到列 line（shape `[rows, 1]`）；`MatrixLine` 实现
  `Indexable[int, number]`；下标赋值 `v[i] = x`、`m[i] = row`、`m[i][j] = x`
  写回可写接收者（变量、字段、下标或 ref target），别名保持旧值；负下标从
  末尾计数，越界报 `tensor.index`；
- `v[i:j]` / `m[i:j]` 返回第 0 维的 view（`m[i:j]` 等价 `m.slice(0, i, j)`，
  边界按 Python 切片归一化，step 必须为 1，内部经 `slice_range` /
  `slice_axis_length`）；`Matrix` view 记录下一次下标作用的轴，整数下标和切片
  都逐维推进：`m[0:][j]` / `m[1:3][j]` 得到第 `j` 列的 Matrix 列 view
  （shape `[rows, 1]`，**默认不隐式转成 `Vector`**），`m[1:3][1:4]` 得到子矩阵块
  view；完整 `m[i]` 得到 `MatrixLine`，其上的 `m[i][j]` 取标量；两条轴都
  消费后继续下标（整数或切片）报 `matrix slice has no remaining dimension`
  （也可显式 `.slice(dim, start, stop)` 重新从轴 0 开始）；
- Matrix view → Vector 的转换规则：
  - 显式 API：`m.to_vector()`，只接受 shape `[1, n]` 或 `[n, 1]` 的
    1 维退化 Matrix view，返回共享底层 storage view 的 `Vector`；非退化报
    `tensor.shape`；
  - 隐式转换只在目标类型为 `Vector` 时发生（变量声明/赋值、函数参数、
    结构字段、`Vector` 切片赋值），例如 `let v: Vector = m[0]`、
    `let v: Vector = m[0:][j]`、`v = m[0:][i]`、`v[0:2] = m[0:2]`（后者要求
    RHS 是 1 维退化 view）；
  - 未标注目标的 `let x = m[i]` / `let x = m[0:][j]` 保持 `Matrix` view；
    切片读取 `m[0:2]` 仍返回 `Matrix` view 并保留 shape；
- wrapper view 支持切片左值赋值：`v[a:b] = w` / `a[a:b] = arr`（`set_slice_range`
  委托 `set_slice`），`m[a:b] = block` / `m[a:b][c:d] = block`，以及
  `m[a:b][j] = vec`（沿下一轴取列 view 写回）；写入均为 COW 值语义，
  别名保持旧值；`list` / `bytes` 支持切片赋值，`string` 不可变；
- 退化的 1 维矩阵 slice view（目标 slice 结果 shape 为 `[1, n]` 或 `[n, 1]`）
  作为左值时允许 `Vector` 右值，按目标 shape 自动 squeeze/reshape 写入；
  一般 2D 目标需要 `Matrix` 或显式转换（例如
  `Matrix.new(std.tensor.from_list(...))`），否则报 `tensor.shape_mismatch`；
- `Matrix` 的 view 接口与 tensor 对齐：`shape` / `strides` /
  `is_contiguous`、`slice` / `slice_multi` / `squeeze` / `unsqueeze` /
  `reshape`；`row` / `col` 返回共享视图 `Vector`；`contiguous` 在已连续时
  共享存储，否则返回 dense 副本；
- `Matrix + Matrix` / `Matrix - Matrix` / `Vector + Vector` /
  `Vector - Vector` 要求 shape 与 dtype 一致；
- `Matrix * number` / `Vector * number` 是 scalar 乘法，不是矩阵乘；
  矩阵乘使用 `linalg.matmul`；
- 一元负号支持 `-m` / `-v`，等价于 `m.neg()` / `v.neg()`；
- `m.transpose()` 返回共享视图；`m.trace()` 要求方阵，否则报
  `linalg.not_square`；
- `m.norm()` 使用 Frobenius 范数，`v.norm()` 使用欧几里得范数；
  空矩阵 / 空向量的 norm 为 `0.0`；
- `equal` 精确比较 dtype、shape 和值；`all_close` 使用 tensor 的
  `rtol = 1e-5`、`atol = 1e-8` 规则；
- `row` / `col` 返回共享 tensor 视图；`col` 通常是 strided，需要 SIMD 时先
  调用 `contiguous()`；
- `MatrixLine` 是一维 line 的 view 封装：行 shape `[1, n]`、列 shape `[n, 1]`；
  `m.line(i)` 取第 i 行，`line.at(k)` / `line.get(k)` 返回元素，`line.item()`
  要求恰好一个元素；line 本身不是 number，只有索引才得到 number；
  `line.to_vector()` 去掉长度为 1 的轴，`line.to_matrix()` 回到 `Matrix`；
- `MatrixLine` 实现 `Indexable[int, number]` 与
  `MutableIndexable[MatrixLine, int, number]`；存入 `Matrix` 目标时保持 view，
  存入 `Vector` 目标时 squeeze 为 rank-1 view，存入 `number` / `float` 目标时
  要求恰好一个元素（运行时检查 shape）；
- `row` / `col` 的写入不会隐式写回父矩阵；
- `v.set_many(indices, values)` / `v.set_slice(start, stop, values)` 批量更新
  Vector；`values` 可以传 `Vector`、tensor 或 list；底层只复制一次；
  `set_slice_range` 是切片下标写回使用的同义入口；
- `ComplexVector` / `ComplexMatrix` 的 `*` 和 `scale` 支持实标量（隐式转成
  虚部为 0 的 `Complex`）或 `Complex` 标量，也支持左标量 `2.0 * cv` /
  `2.0 * cm`；乘法按复数乘法作用于每个元素，例如 `cv * (1+2i)`；
- `ComplexVector` / `ComplexMatrix` 的 `+` / `-` 支持同类型容器、`Complex`
  标量和实标量（隐式转成 `Complex(re, 0.0)`），例如 `cv + 2.0`、
  `cv - z`、`cm + 2.0`、`2.0 + cv`、`2.0 - cm`；
- `ComplexVector` / `ComplexMatrix` 支持复数标量除法 `cv / 2.0`、
  `cv / z`、`cm / 2.0`、`cm / z`（内部 `op_div` 按复数除法逐元素计算）；
- 复数标量除以复容器 `z / cv`、`z / cm` 也按逐元素复数除法支持（内部
  `op_rdiv`）；右侧是复容器时左操作数可为实数（隐式转 `Complex`）或
  `Complex`；右侧是实 `Vector` / `Matrix` 时左操作数为 `Complex` 会报类型错误
  （不会把实 `Vector` 隐式转为 `ComplexVector`）；
- 实 `Vector` / `Matrix` 与 `ComplexVector` / `ComplexMatrix` **不支持隐式
  混合运算或隐式转换**，必须显式转换：
  `ComplexVector.new(v)`、`ComplexMatrix.new(m)`（虚部补零）或双参数
  `ComplexVector.new(re, im)` / `ComplexMatrix.new(re, im)`；
  反向取实/虚部使用 `.real()` / `.imag()`；
- `ComplexVector.set_many` / `ComplexVector.set_slice` /
  `ComplexMatrix.set_many_at` 的 `values` 是 `list[Complex]`、
  `list[pair[float, float]]` 或 complex tensor；
- `ComplexVector`、`ComplexMatrix`、`ComplexMatrixLine` 实现 `op_eq`
  （`==` / `!=`）；`ComplexVector.iter()` 产出 `Complex`，可用于 `for`；
  复数容器**不实现** `Arithmetic` bundle：`op_mul` 仍是复数标量乘法，
  逐元素容器乘法使用 `hadamard`；
- 复数下标语义与实数 wrapper 相同：`ComplexVector` 实现
  `Indexable[int, Complex]`，`ComplexMatrix` 实现
  `Indexable[int, ComplexMatrixLine]`，`ComplexMatrixLine` 实现
  `Indexable[int, Complex]`；`cm[i]` 是 line，`cm[i][j]` 是 `Complex` 标量，
  `cm[a:b][j]` 是列 line；`_slice_axis` 消费完后报
  `matrix slice has no remaining dimension`；`ComplexMatrixLine.to_vector()`
  把 shape `[1, n]` / `[n, 1]` 的 line 转成 `ComplexVector`，目标类型为
  `ComplexVector` / `ComplexMatrix` / `Complex` 时也会按目标转换；
  切片赋值与实数 wrapper 相同，退化 1 维
  目标接受 `ComplexVector`；
- `set_row` / `set_col` 返回新的 `Matrix`，并校验长度、dtype 与索引；
- `set_many_at(coordinates, values)` 批量更新矩阵坐标；`coordinates` 是
  `list[list[int]]`，每个坐标长度为 2，`values` 规则与 `tensor.set_many_at`
  一致；只复制一次底层 tensor；
- `linalg.dot` 要求两个 rank 1 Vector 长度一致，返回 number；
- `linalg.matmul` 要求两个 Matrix，委托 `tensor.matmul`，返回新的 Matrix；
- `matmul` 的输入 shape 必须满足 `(m, k) * (k, n) -> (m, n)`；非连续输入
  在算法入口显式连续化；
- `ComplexVector` / `ComplexMatrix` 底层是单个 `complex64` / `complex128`
  tensor（实部/虚部交错）；`f32` 分量得到 `complex64`，其他实数 dtype 提升到
  `f64` 后得到 `complex128`；`real()` / `imag()` 返回 dense 分量副本，
  `to_tensors()` 兼容返回 `[real, imag]`；
- `ComplexVector.new` / `ComplexMatrix.new` 的 `re` / `im` 都可为 `null`（`im`
  默认为 `null`）：只给一侧时另一侧自动补同 shape/dtype 的零值，两者都非空时
  校验 shape 和 dtype，不匹配分别报 `tensor.shape_mismatch` /
  `tensor.dtype_mismatch`；两侧都为 `null` 报 `tensor.shape_mismatch`；
- `linalg.complex_vector` / `linalg.complex_matrix` 接受成对的实数 list，
  可选 dtype 同时应用于实部和虚部；
- `get` 返回 `std.complex.Complex`，`set` 接受 `std.complex.Complex`；
  使用元素读写或构造标量时需 `import std.complex;`；`real()` / `imag()`
  返回共享底层 tensor 的实数包装，`to_tensors()` 返回
  `[real, imag]`；写入仍返回新的 Complex 包装，不隐式修改原值；
- `complex_dot` 是 Hermitian 内积 `sum(conj(a[i]) * b[i])`，返回
  `Complex`；`dot` / `hadamard` 的 shape 或长度不匹配报
  `tensor.shape_mismatch`；
- `m.transpose()` 只交换实部和虚部矩阵的轴；`m.adjoint()` 等价于
  `m.transpose().conj()`；
- `ComplexMatrix.matmul` 直接使用 complex tensor matmul；
  `ComplexVector` / `ComplexMatrix` 的 `norm()` 分别返回欧几里得 / Frobenius
  模长；
- `equal` 对实部和虚部分别精确比较；`all_close` 对两部分分别使用 tensor 的
  `rtol = 1e-5`、`atol = 1e-8` 规则；
- `complex_solve` / `complex_solve_vector` / `complex_inverse` / `complex_det` /
  `complex_eig` / `complex_eigvals` 要求插件注册同名 op（f32 使用 `*_f32`）；
  参考 OpenBLAS 插件在边界把 re/im 打包为交错复数 buffer，调用 LAPACK
  `zgesv` / `zgetrf` / `zgeev` 后解包；没有插件时报 `linalg.unsupported`；
- `complex_eig` 返回 `[values, vectors]`，其中 `values` 是 ComplexVector，
  `vectors` 的列是复特征向量；`complex_det` 返回完整复数行列式，
  `complex_eigvals` 只返回特征值；
- `linalg.qr` 返回约化 QR 的 `[Q, R]`；插件注册 `qr` / `qr_f32` op 时优先
  使用插件，否则使用内建 `f32` / `f64` CPU fallback；`Q` 为 `m x k`，
  `R` 为 `k x n`，`k = min(m, n)`；
- `linalg.svd` 返回约化 SVD 的 `[U, S, Vt]`，`S` 是降序奇异值 Vector；
  插件注册 `svd` / `svd_f32` op 时优先使用插件，否则使用内建 one-sided
  Jacobi fallback；`U` 为 `m x k`，`Vt` 为 `k x n`；
- `linalg.eigh` 要求已加载注册 `eigh` op 的 tensor 插件，输入必须是对称方阵；
  返回 `[values, vectors]`，特征值升序，特征向量按列存储；没有插件时报
  `linalg.unsupported`；参考 OpenBLAS 插件支持 `f32` / `f64`；
- `linalg.eigvals` 要求已加载注册 `eigvals` op 的 tensor 插件，接受任意实方阵，
  返回 `[real, imag]` 两个 Vector；不返回特征向量；没有插件时报
  `linalg.unsupported`；参考 OpenBLAS 插件支持 `f32` / `f64`；
- `linalg.eig` 接受任意实方阵，返回
  `[values_real, values_imag, vectors_real, vectors_imag]`；特征向量按列存储，
  复共轭对分别写入实部/虚部矩阵；参考 OpenBLAS 插件当前只提供 `f64`；
- `linalg.cholesky` 要求对称正定方阵，返回下三角因子 `L`，满足
  `L * L^T = A`；非正定报 `linalg.not_positive_definite`；插件注册
  `cholesky` / `cholesky_f32` op 时优先使用插件，否则使用内建 CPU fallback；
- `linalg.cholesky_solve` / `cholesky_solve_vector` 通过 Cholesky 因子求解
  `A x = b`，要求 `A` 对称正定；
- `linalg.logdet` 通过 Cholesky 对角线计算 `log(det(A))`，要求 `A` 对称正定；
- `linalg.least_squares` 要求 `rows >= cols`，求解
  `min ||A x - b||`，返回长度 `cols` 的 Vector；秩亏时使用 SVD 伪逆，
  满秩时优先使用 `lstsq` op，否则使用内建 QR / SVD CPU fallback；
- `linalg.pseudo_inverse` 通过 SVD 计算 Moore-Penrose 伪逆，返回
  `cols x rows` 的 Matrix；小于容差的奇异值按 0 处理；
- `linalg.rank` 通过 SVD 统计大于容差的奇异值数量，返回矩阵秩；
- `linalg.condition_number` 通过 SVD 返回最大/最小非零奇异值之比；
  秩亏时返回 `inf`；
- `linalg.spectral_norm` 返回最大奇异值；`linalg.nuclear_norm` 返回奇异值之和；
  按最后一维均分为 `heads` 个头，分别做 attention 后拼接；要求
  `query.cols()` 能被 `heads` 整除；
- `det` 只接受 `f32` / `f64` 方阵，内部用 `f64` 计算，返回 `float`；
  奇异矩阵返回 `0.0`，`0x0` 矩阵返回 `1.0`；
- `det` 的非方阵报 `linalg.not_square`，整数或未知 dtype 报
  `tensor.unsupported_dtype`，NaN / Inf 报 `linalg.invalid_value`；
- `solve(a, b)` 要求 `a` 是 `n x n` 方阵、`b` 是 `n x k` 矩阵；
  `solve_vector(a, b)` 要求 `b` 是长度 `n` 的 Vector；两者都要求 dtype
  一致，奇异矩阵报 `linalg.singular`；
- `inverse(a)` 只接受 `f32` / `f64` 方阵，等价于 `solve(a, I)`；
  奇异矩阵报 `linalg.singular`，`0x0` 矩阵返回 `0x0` 矩阵；
- `identity(n, dtype)` 返回 `n x n` 单位矩阵，默认 `f64`；
- `diag(v)` 返回以 Vector 为对角线的 `n x n` 矩阵，保持 Vector 的 dtype。

### std.nn

`std.nn` 提供神经网络前向数学、轻量层 struct、loss 和采样辅助；
不包含模型文件、tokenizer、训练循环或三方推理运行时。

API：

```text
nn.softmax(v)           -> Vector
nn.log_softmax(v)       -> Vector
nn.argmax(v)            -> int
nn.argmin(v)            -> int
nn.top_k(v, k)          -> dict
nn.gumbel_softmax(logits[, temperature[, hard]]) -> Vector
nn.one_hot(indices, classes[, dtype]) -> Matrix
nn.layer_norm(x[, eps[, weight[, bias]]]) -> Matrix
nn.rms_norm(x[, eps[, weight]])   -> Matrix
nn.dropout(x[, p[, training]]) -> Matrix
nn.batch_norm(x, mean, variance[, weight[, bias[, eps]]]) -> tensor
nn.group_norm(x, num_groups[, weight[, bias[, eps]]]) -> tensor
nn.instance_norm(x[, weight[, bias[, eps]]]) -> tensor
nn.conv2d(x, weight[, bias[, stride[, padding[, dilation[, groups]]]]]) -> tensor
nn.conv2d_gemm(x, weight[, bias[, stride[, padding[, dilation[, groups]]]]]) -> tensor
nn.conv2d_naive(x, weight[, bias[, stride[, padding[, dilation[, groups]]]]]) -> tensor
nn.conv1d(x, weight[, bias[, stride[, padding[, dilation[, groups]]]]]) -> tensor
nn.conv_transpose2d(x, weight[, bias[, stride[, padding[, output_padding[, dilation[, groups]]]]]]) -> tensor
nn.max_pool2d(x, kernel[, stride[, padding]]) -> tensor
nn.avg_pool2d(x, kernel[, stride[, padding]]) -> tensor
nn.adaptive_avg_pool2d(x, out_h, out_w) -> tensor
nn.adaptive_max_pool2d(x, out_h, out_w) -> tensor
nn.global_avg_pool2d(x) -> Matrix
nn.pad2d(x, top, bottom, left, right[, mode[, value]]) -> tensor
nn.unfold2d(x, kernel_h, kernel_w[, stride_h[, stride_w[, padding[, dilation]]]]) -> tensor
nn.embedding_lookup(table, indices) -> Matrix
nn.embedding_batch(table, indices) -> tensor
nn.sinusoidal_position_encoding(seq_len, dim[, base[, dtype]]) -> Matrix
nn.linear(x, weight[, bias]) -> Matrix
nn.linear_batch(x, weight[, bias]) -> tensor
nn.linear_tensor(x, weight, bias = null) -> tensor
nn.activation_tensor(x[, name]) -> tensor
nn.rope(x[, position_offset[, base]]) -> Matrix
nn.rope_batch(x[, position_offset[, base]]) -> tensor
nn.multi_head_attention_projected(q, k, v, wq, wk, wv, wo, heads[, causal[, mask[, bq[, bk[, bv[, bo]]]]]]) -> Matrix
nn.softmax_last_dim(x) / log_softmax_last_dim(x) -> tensor
nn.layer_norm_last_dim(x[, eps[, weight[, bias]]]) -> tensor
nn.rms_norm_last_dim(x[, eps[, weight]]) -> tensor
nn.attention_batch(q, k, v[, causal[, mask[, causal_offset]]]) -> tensor
nn.fused_attention(q, k, v[, causal[, mask]]) -> tensor
nn.multi_head_attention_batch(q, k, v, heads[, causal[, mask[, kv_heads[, causal_offset]]]]) -> tensor
nn.state_dict_tensors(state[, prefix]) -> dict
nn.state_dict_names(state) -> list[string]
nn.named_parameters(state) -> dict
nn.parameters(state) -> list[tensor]
nn.count_parameters(state) -> int
nn.quantize_per_tensor(x[, bits]) -> dict
nn.dequantize(values, scale, zero_point[, dtype]) -> Matrix
nn.quantize_per_channel(x[, bits]) -> dict
nn.dequantize_per_channel(values, scale, zero_point[, dtype]) -> Matrix
nn.quantized_linear(x, packed[, bias]) -> Matrix
nn.quantize_linear_weight(weight[, bits]) -> dict
nn.quantize_linear(weight[, bias[, bits]]) -> QuantizedLinear
nn.quantized_linear_packed(x, packed[, bias[, bits]]) -> Matrix
nn.quantized_linear_int8(x, weight[, bias[, bits]]) -> Matrix
nn.quantized_conv2d_int8(x, weight[, bias[, stride[, padding[, dilation[, groups[, bits]]]]]]) -> tensor
nn.fused_add_layer_norm(x, residual[, weight[, bias[, eps]]]) -> Matrix
nn.Sequential { layers }.forward(x)
nn.TransformerBlock { ... }.forward(x) -> tensor
nn.TransformerBlock { ... }.forward_cached(x, keys, values) -> dict
nn.TransformerBlock { ... }.forward_cached_into(x, keys, values, length) -> dict
nn.QuantizedLinear { values, scale, bias, bits }.forward(x) -> Matrix
nn.QuantizedLinear { ... }.forward_tensor(x) -> tensor
nn.QuantizedTransformerBlock { ... }.forward(x) -> tensor
nn.QuantizedTransformerBlock { ... }.forward_cached(x, keys, values) -> dict
nn.QuantizedTransformerBlock { ... }.state_dict() / .load_state_dict(state)
Linear / LayerNorm / Embedding / Mlp / Sequential / TransformerBlock /
  Transformer / RMSNorm / Conv2d / ConvTranspose2d / GroupNorm / SwiGlu /
  QuantizedLinear / QuantizedTransformerBlock
  .state_dict() / .load_state_dict(state) / .parameters() / .named_parameters()
nn.Linear { weight, bias }.forward(x) -> Matrix
nn.Linear { weight, bias }.forward_tensor(x) -> tensor
nn.LayerNorm { eps, weight, bias }.forward(x) -> Matrix
nn.LayerNorm { eps, weight, bias }.forward_tensor(x) -> tensor
nn.RMSNorm { eps, weight }.forward(x) -> tensor
nn.Embedding { table }.forward(indices) / .forward_batch(indices)
  / .forward_tensor(indices) -> tensor | Matrix
nn.Dropout { p, training }.forward(x) -> Matrix
nn.MultiHeadAttention { heads, causal }.forward(q, k, v) -> Matrix
nn.Mlp { first, second }.forward(x) -> Matrix
nn.Conv2d { weight, bias, stride, padding, dilation, groups }.forward(x) -> tensor
nn.ConvTranspose2d { weight, bias, stride, padding, output_padding, dilation, groups }.forward(x) -> tensor
nn.MaxPool2d { kernel, stride, padding }.forward(x) -> tensor
nn.AvgPool2d { kernel, stride, padding }.forward(x) -> tensor
nn.AdaptiveAvgPool2d { out_h, out_w }.forward(x) -> tensor
nn.AdaptiveMaxPool2d { out_h, out_w }.forward(x) -> tensor
nn.GroupNorm { num_groups, weight, bias, eps }.forward(x) -> tensor
nn.SwiGlu { weight_1, weight_2, weight_3, bias_1, bias_2, bias_3 }.forward(x) -> tensor
nn.relu(x) -> Matrix
nn.gelu(x[, approximate]) -> Matrix
nn.silu(x) / sigmoid(x) / tanh(x) -> Matrix
nn.leaky_relu(x[, negative_slope]) -> Matrix
nn.elu(x[, alpha]) -> Matrix
nn.glu(x) -> Matrix
nn.softplus(x[, beta[, threshold]]) -> Matrix
nn.mish(x) -> Matrix
nn.hardswish(x) -> Matrix
nn.hardsigmoid(x) -> Matrix
nn.logsigmoid(x) -> Matrix
nn.prelu(x[, slope]) -> Matrix
nn.selu(x[, alpha[, scale]]) -> Matrix
nn.softmax_rows(x) / log_softmax_rows(x) -> Matrix
nn.padding_mask(lengths, max_length[, dtype]) -> Matrix
nn.causal_mask(q_len, k_len[, offset[, dtype]]) -> Matrix
nn.sliding_window_mask(q_len, k_len, window[, offset[, dtype]]) -> Matrix
nn.cross_entropy(logits, targets[, label_smoothing[, ignore_index[, reduction]]]) -> number
nn.cross_entropy_tensor(logits, targets[, label_smoothing[, ignore_index[, reduction]]]) -> number
nn.mse_loss(prediction, target) -> number
nn.mse_loss_tensor(prediction, target) -> number
nn.huber_loss(prediction, target[, delta]) -> number
nn.mae_loss(prediction, target) -> number
nn.mae_loss_tensor(prediction, target) -> number
nn.binary_cross_entropy(probabilities, targets) -> number
nn.binary_cross_entropy_tensor(probabilities, targets) -> number
nn.binary_cross_entropy_with_logits(logits, targets) -> number
nn.nll_loss(log_probabilities, targets[, ignore_index]) -> number
nn.kl_divergence(p, q) -> number
nn.xavier_uniform(fan_in, fan_out[, dtype]) -> Matrix
nn.kaiming_uniform(fan_in, fan_out[, dtype]) -> Matrix
nn.masked_fill(x, mask, value) -> Matrix
nn.attention(query, key, value[, causal[, mask[, bias]]]) -> Matrix
nn.multi_head_attention(query, key, value, heads[, causal[, mask[, bias]]]) -> Matrix
nn.alibi_bias(heads, q_len, k_len[, offset[, dtype]]) -> list[Matrix]
```

规则：

- `nn.softmax` / `log_softmax` 对 Vector 做数值稳定的 softmax /
  log-softmax，保持输入 dtype；空 Vector 返回空 Vector；
- `nn.argmax` / `argmin` 返回 Vector 中最大值 / 最小值的首个索引；
  空 Vector 报 `nn.shape_mismatch`；
- `nn.top_k(v, k)` 返回 `{"values": [...], "indices": [...]}`，按值降序；
  `k` 必须在 `0..len(v)` 范围内；
- `nn.gumbel_softmax(logits[, temperature[, hard]])` 返回 Gumbel-softmax
  样本；`hard = true` 时返回 one-hot；temperature 必须为正；
- `nn.one_hot(indices, classes[, dtype])` 返回 `len(indices) x classes`
  的 one-hot Matrix，索引越界报 `nn.index`，默认 dtype 为
  `std.tensor.DType.F64`；
- `nn.layer_norm(x[, eps[, weight[, bias]]])` 按行做 layer normalization，
  默认 `eps = 1e-5`；weight / bias 长度必须等于列数，非 null 时应用 affine；
- `nn.rms_norm(x[, eps[, weight]])` 按行做 RMS normalization，默认
  `eps = 1e-5`；weight 长度必须等于列数；
- `nn.dropout` 在 `training = false` 时是 no-op；训练模式使用按元素随机掩码；
- `nn.batch_norm` 接受 rank-2 或 rank-4 tensor，按 channel 使用给定的
  mean / variance；weight / bias 可选，长度必须等于 channel 数；
- `nn.group_norm` 对 rank-4 `[N, C, H, W]` 按 group 归一化，
  `num_groups` 必须整除 channel 数；weight / bias 为按 channel 的可选 affine；
- `nn.instance_norm` 对 rank-4 输入按 `(N, C)` 在空间维归一化，
  weight / bias 为按 channel 的可选 affine；
- `nn.conv2d` 接受 `[N, C, H, W]` 输入和 `[outC, inC/groups, KH, KW]`
  权重，支持 stride / padding / dilation / groups；默认走
  `conv2d_gemm`（im2col + matmul）路径，`conv2d_naive` 保留逐元素参考实现，
  两者数值一致；
- `nn.conv1d` 接受 `[N, C, L]` 输入和 `[outC, inC/groups, K]` 权重，内部
  提升为高度 1 的 `conv2d_gemm`；
- `nn.conv_transpose2d` 接受 `[N, Cin, H, W]` 输入和
  `[Cin, Cout/groups, KH, KW]` 权重，支持 stride / padding /
  output_padding / dilation / groups；输出尺寸为
  `(H-1)*stride - 2*padding + dilation*(KH-1) + output_padding + 1`；
- `nn.max_pool2d` / `avg_pool2d` 接受 rank-4 tensor 和方形 kernel；
  `global_avg_pool2d` 返回 `[N, C]` Matrix；
- `nn.adaptive_avg_pool2d` / `adaptive_max_pool2d` 接受 rank-4 tensor 和
  目标 `out_h` / `out_w`，按自适应窗口聚合；
- `nn.pad2d(x, top, bottom, left, right[, mode[, value]])` 支持
  `std.nn.PaddingMode.Constant` / `Reflect` / `Replicate`；reflect 要求
  输入边和 padding 合法；
- `nn.unfold2d` 返回 `[N, C*KH*KW, out_h*out_w]` 的 im2col patch tensor，
  支持 stride / padding / dilation；内部委托 C++ `tensor.unfold2d`；
  `conv2d_gemm` / `quantized_conv2d_int8` 也复用它；
- `nn.embedding_lookup(table, indices)` 按索引取 `table` 行，返回
  `len(indices) x table.cols()`；越界报 `nn.index`；
- `nn.embedding_batch(table, indices)` 接受任意 rank 的整数索引 tensor，
  返回 `indices.shape + [table.cols()]` 的 tensor；
- `nn.sinusoidal_position_encoding(seq_len, dim[, base])` 返回
  `[seq_len, dim]` 的正弦/余弦位置编码 Matrix；偶数下标用 sin，奇数用 cos；
- `nn.linear(x, weight[, bias])` 计算 `x * weight + bias`；
  `x.cols()` 必须等于 `weight.rows()`，bias 长度必须等于 `weight.cols()`；
- `nn.linear_batch(x, weight[, bias])` 接受 rank >= 2 的 tensor，把前导维度
  展平后做 `linear`，返回最后一维为 `weight.cols()` 的 tensor；
- `nn.rope(x[, position_offset[, base]])` 对 `[seq, dim]` 的相邻特征对做
  rotary position embedding；dim 必须为偶数；
- `nn.multi_head_attention_projected` 依次对 q/k/v 做线性投影，调用
  `multi_head_attention`，再对输出做 `weight_o` 投影；可选 `bq` / `bk` /
  `bv` / `bo` 是各投影的 bias；
- `nn.softmax_last_dim` / `log_softmax_last_dim` 对任意 rank tensor 的最后一维
  做 softmax，保持原 shape；`layer_norm_last_dim` / `rms_norm_last_dim`
  同样按最后一维归一化，可带 affine weight / bias；
- `nn.attention_batch` 接受 rank-3 `[B, T, D]` 的 q/k/v，内部用 `tensor.bmm`
  计算 `B` 个 batch 的 scaled dot-product attention；`fused_attention` 是它的
  别名；`mask` 是 `[Tq, Tk]` Matrix；`causal_offset` 表示 query 第 0 行对应的
  绝对位置（prefill 为 0，decode 时为 cache 长度），`causal` 时允许
  `offset + Tq <= Tk`；
- `nn.multi_head_attention_batch` 在最后一维按 `heads` 切分，对每个 head
  调用 `attention_batch`，再沿最后一维 concat；可选 `kv_heads` 支持
  GQA/MQA，此时 K/V 宽度为 `kv_heads * head_dim`，query head 按组复用
  K/V head；
- `nn.rope_batch` 对 rank >= 2 tensor 的最后一维按 token 位置做相邻特征对
  RoPE，位置在各序列内从 0 开始并加上 `position_offset`；
- `nn.TransformerBlock` 组合 pre-norm attention 与 FFN：
  `x = x + attention(norm1(x))`，`x = x + ffn(norm2(x))`；支持 rank-2
  `[T, D]` 或 rank-3 `[B, T, D]` 输入、GQA/MQA、可选 bias 和
  `activation`（`std.nn.Activation` 的 `Relu` / `Silu` / `Gelu` / `Tanh` /
  `Sigmoid`）；
  `state_dict()` / `load_state_dict(state)` 保存全部配置和参数；
- `nn.TransformerBlock.forward_cached(x, keys, values)` 在已有 K/V cache 上
  `forward_cached_into(x, keys, values, length)` 直接写入预分配的
  K/V buffer（容量由 shape 决定，只使用前 `length` 行），返回
  `{output, keys, values, length}`，避免每 token 重新拼接整个 cache。
  计算一个 block，返回 `{"output", "keys", "values"}`；`keys` / `values`
  是 rank-3 `[B, Tprev, kv_dim]`，causal 时自动用 `Tprev` 作为
  `causal_offset`；
- `std.nn` 的 `linear` / `layer_norm` / `rms_norm` / `attention` / `conv2d` /
  `Transformer` 等层保留输入 dtype；权重、bias 与输入使用 `f16` / `bf16`
  时，forward 直接在这些 dtype 上计算；
- `nn.state_dict_tensors(state[, prefix])` 把嵌套 state dict 展平成
  `{name: tensor}`；`state` 可以是 tensor / Matrix / Vector / list / dict，
  也可以是带 `state_dict()` 的层 struct；`state_dict_names(state)` 返回排序后
  的参数名；`named_parameters(state)` 返回 `{name: tensor}`，`parameters(state)`
  按参数名顺序返回 tensor list；`count_parameters(state)` 汇总所有 tensor 的
  numel；Matrix / Vector 会被自动转成 tensor 统计；
- 所有参数化层都提供 `state_dict()` / `load_state_dict(state)`，以及
  `parameters()` / `named_parameters()` 参数遍历方法；这些方法只遍历
  tensor 参数，不包含 `eps` / `heads` 等配置字段；
- `nn.quantize_per_tensor` 返回 `{"scale", "zero_point", "values"}`，
  `values` 是 i32 量化矩阵；`nn.dequantize` 还原为实数 Matrix；
- `nn.quantize_per_channel` 按行做对称量化，返回标量/向量形式的
  `scale` / `zero_point` 和 i32 `values`；`dequantize_per_channel`
  使用对应行的 scale / zero 还原；`quantized_linear` 接受该 dict，
  还原权重后执行 `linear`；
- `quantize_linear_weight(weight[, bits])` 用
  `tensor.quantize_symmetric_axis(weight, 1)` 预量化权重，返回
  `{"values": Matrix(i8), "scale": Vector}`；权重只需量化一次；
- `quantized_linear_packed(x, packed[, bias[, bits]])` 用预量化权重做
  `i8 @ i8 -> i32` matmul，并用 `tensor.dequantize_symmetric` 在 C++ 侧
  反量化；输入 `x` 每次按 per-tensor 量化；
- `quantized_linear_int8` 等价于
  `quantized_linear_packed(x, quantize_linear_weight(weight, bits), ...)`；
  `bits` 支持 `2..8`，默认 `8`；
- `nn.quantize_linear(weight[, bias[, bits]])` 返回 `QuantizedLinear` 层，
  预量化权重并保留 bias；`forward(x)` 接受 Matrix，`forward_tensor(x)` 接受
  rank >= 2 tensor 并保持输入 `f32` / `f16` / `bf16` dtype；
- `nn.QuantizedTransformerBlock` 用 `QuantizedLinear` 组合 pre-norm
  attention 与 FFN，支持 rank-2 / rank-3 输入和 `forward_cached`；
  量化 matmul 内部使用 f32/f64 累加，输出再转回输入低精度 dtype；
- `nn.cross_entropy_tensor` / `mse_loss_tensor` / `mae_loss_tensor` /
  `binary_cross_entropy_tensor` 是 tensor-first loss，接受任意 shape 的
  tensor；`cross_entropy_tensor` 要求 logits rank-2、targets rank-1；
- `padding_mask` / `causal_mask` / `sliding_window_mask` /
  `sinusoidal_position_encoding` / `alibi_bias` 接受可选 `dtype`，默认
  `std.tensor.DType.F64`，便于低精度模型复用同 dtype 的 mask / bias；
- `linear_tensor(x, weight[, bias])` 接受 tensor 权重并复用
  `linear_batch`；`activation_tensor(x[, name])` 提供 tensor-first
  activation，`name` 使用 `std.nn.Activation.Relu` / `Silu` / `Gelu` /
  `Tanh` / `Sigmoid`；
- `Linear` / `LayerNorm` / `Embedding` / `Mlp` 额外提供 `forward_tensor`
  入口，避免用户在上层手动包装 `Matrix` / `Vector`；
- `fused_add_layer_norm(x, residual, ...)` 计算 `x + residual` 后做 layer
  normalization；
- `Sequential` 保存 `layers: list`，按顺序调用每层的 `forward`；
- `Linear` / `LayerNorm` / `Embedding` / `Mlp` / `Sequential` /
  `TransformerBlock` 提供 `state_dict()` / `load_state_dict(state)`，
  用于在脚本层保存和恢复参数；不负责模型文件、tokenizer 或跨进程序列化；
- `nn.Linear` / `LayerNorm` / `Embedding` 是轻量推理层 struct，分别封装
  `linear` / `layer_norm` / `embedding_lookup`，通过 `.forward(...)` 调用；
  `Embedding.forward_batch` 接受任意 rank 的索引 tensor；
- `nn.RMSNorm` 封装 `rms_norm_last_dim`，支持 rank >= 2 tensor；
  `nn.Dropout` 在 `training = false` 时是 no-op；
- `nn.MultiHeadAttention` 封装 `multi_head_attention`，通过
  `.forward(q, k, v)` 调用；
- `nn.Mlp` 是两个 `Linear` 加 ReLU 的轻量前馈层：
  `second(relu(first(x)))`；
- `nn.Conv2d` / `ConvTranspose2d` 的 `weight` 是 rank-4 tensor，分别封装
  `conv2d` / `conv_transpose2d`；
- `nn.MaxPool2d` / `AvgPool2d` / `AdaptiveAvgPool2d` / `AdaptiveMaxPool2d`
  封装对应池化函数；`nn.GroupNorm` 封装 `group_norm`；
- `nn.SwiGlu` 计算
  `linear(linear(x, w1) * silu(linear(x, w3)), w2)`，支持可选三段 bias，
  并可保存/恢复 state；
- `nn.relu(x)` 返回逐元素 `max(x, 0)`；`gelu` / `silu` / `sigmoid` /
  `tanh` / `leaky_relu` / `elu` 返回同 shape 的逐元素结果；`glu` 要求列数为偶数，
  按最后一维对半切分并返回 `a * sigmoid(b)`；
- `nn.softplus` / `mish` / `hardswish` / `hardsigmoid` / `logsigmoid` /
  `prelu` / `selu` 返回逐元素激活结果；`softplus` 使用
  `log(1 + exp(beta*x))/beta`，`scaled > threshold` 时直接返回 `x`；
  `prelu` 对负值乘 `slope`，`selu` 使用 `scale * alpha * (exp(x) - 1)`；
- `nn.softmax_rows` / `log_softmax_rows` 对 Matrix 的每一行做 softmax /
  log-softmax，返回同 shape 的 Matrix；
- `nn.padding_mask(lengths, max_length)` 返回 `len(lengths) x max_length`
  的 0/1 mask，长度不足部分为 0；
- `nn.causal_mask(q_len, k_len[, offset])` 返回 0/1 mask，允许
  `c <= offset + r`；`nn.sliding_window_mask(q_len, k_len, window[, offset])`
  额外限制 `c > offset + r - window`；可直接传给 attention 的 `mask`；
- `nn.cross_entropy(logits, targets[, label_smoothing[, ignore_index[,
  reduction]]])` 返回交叉熵；targets 是每行类别索引；`label_smoothing` 在
  `[0, 1)`；`ignore_index` 指定跳过的 target；`reduction` 使用
  `std.nn.Reduction.Mean` / `Sum`；
- `nn.mse_loss(prediction, target)` 返回逐元素均方误差；
- `nn.huber_loss(prediction, target[, delta])` 返回平均 Huber / smooth-L1
  误差；`nn.mae_loss` 返回平均绝对误差；
- `nn.binary_cross_entropy(probabilities, targets)` 返回平均二元交叉熵，
  概率会 clamp 到 `[1e-12, 1-1e-12]`；`binary_cross_entropy_with_logits`
  直接在 logits 上做稳定计算；`nll_loss` 接受 log-probabilities 和类别索引，
  可忽略 `ignore_index`；`kl_divergence` 返回按行平均的 KL；
- `nn.xavier_uniform` / `kaiming_uniform` 返回随机初始化的 Matrix，
  fan_in / fan_out 必须为正；
- `nn.masked_fill(x, mask, value)` 对 mask 为 0 的位置填入 value；
- `nn.attention(query, key, value[, causal[, mask[, bias]]])` 计算二维 scaled
  dot-product attention：`softmax(Q K^T / sqrt(d) + bias) V`；`causal = true`
  时应用下三角 mask，要求 query / key 行数一致；`mask` 是
  `query.rows x key.rows` 的 0/1 Matrix，非正项被屏蔽；`bias` 是可选
  `query.rows x key.rows` 加性偏置（如 ALiBi / relative position bias）；
- `nn.alibi_bias(heads, q_len, k_len[, offset])` 返回每个 head 一个
  `q_len x k_len` 的 ALiBi 加性偏置 Matrix，可直接传给 `attention` 或
  `multi_head_attention` 的 `bias`；
- `nn.multi_head_attention(query, key, value, heads[, causal[, mask[, bias]]])`

### std.nn.Activation / std.nn.Reduction / std.nn.PaddingMode

`std.nn` 的闭集参数使用 enum：

```ski
std.nn.Activation.Relu
std.nn.Activation.Silu
std.nn.Activation.Gelu
std.nn.Activation.Tanh
std.nn.Activation.Sigmoid

std.nn.Reduction.Mean
std.nn.Reduction.Sum

std.nn.PaddingMode.Constant
std.nn.PaddingMode.Reflect
std.nn.PaddingMode.Replicate
```

`nn.TransformerBlock` / `nn.QuantizedTransformerBlock` 的 `activation` 字段、
`nn.activation_tensor` 的 `name`、`nn.cross_entropy` / `cross_entropy_tensor`
的 `reduction`、`nn.pad2d` 的 `mode` 都使用上述 enum。

配置得到的字符串通过显式入口转换：

```ski
let activation = std.nn.activation(config["activation"]);
let reduction = std.nn.reduction(config["reduction"]);
let mode = std.nn.padding_mode(config["padding"]);
```

`nn.activation` 接受 `"relu"` / `"silu"` / `"gelu"` / `"tanh"` /
`"sigmoid"`；`nn.reduction` 接受 `"mean"` / `"sum"`；`nn.padding_mode`
接受 `"constant"` / `"reflect"` / `"replicate"`；非法值报
`nn.invalid_value`。

### LLM 推理示例（examples/llm）

生成循环、采样策略和 KV cache 的参考实现已移出 `std`，位于
[`examples/llm`](../examples/llm/README.md)：

```text
examples/llm/llm.ski        package llm：采样、KV cache、Transformer 参考接线
examples/llm/llm_test.ski   端到端测试
```

在示例目录中直接运行或复制该包：

```ski
import std;
import {Matrix, Vector} from std.linalg;
import llm;
```

它是 **reference runtime**：只做 forward 推理示例，不提供模型格式、
tokenizer、训练 / autograd 或 GPU / ONNX Runtime 集成；这些由插件或
用户层负责。`std.nn` 继续提供基础层与原语，不依赖该示例。

### std.train

`std.train` 是内嵌 Ski 源码包（`lib/std/train.ski`），提供薄层的数据集与批处理
组合，供 `std.grad` 训练使用。计划见
[`data-loader-plan.md`](data-loader-plan.md)。

```ski
import std;
import std.train;

let dataset = std.train.TensorDataset { values: [[1.0], [2.0], [3.0]] };
for (let batch in std.train.batch(dataset, 2)) {
  std.console.write_line(str(batch));
}
```

API：

```text
proto Dataset[T]            // length() / get(i)
TensorDataset { values: list }
DataLoader { dataset, batch_size = 32, shuffle = true, seed = 0,
             drop_last = false, collate = null, epoch = 0 }
train.batch(values, batch_size, drop_last = false) -> generator[list]
train.shuffle(values, seed = 0) -> generator
train.map(values, fn) -> generator
train.stack(values: list[tensor]) -> tensor
train.collate(samples: list) -> any
train.epoch(loader, optimizer, loss_fn, max_norm = 0.0)
  -> [mean_loss, optimizer]
train.evaluate(loader, optimizer, loss_fn) -> dict
train.save_checkpoint(parameters, optimizer, step = 0, metrics = {}) -> dict
train.load_checkpoint(state: dict) -> dict
```

规则：

- `TensorDataset.get` 越界报 `tensor.index`；`iter()` 按顺序产出样本；
- `batch` 要求 `batch_size > 0`；最后一批默认保留，`drop_last = true` 时丢弃；
- `shuffle` 先用本地 LCG 做 Fisher–Yates，再惰性产出；相同 seed 顺序可复现；
- `map` 是惰性映射；
- `stack` 用 `unsqueeze(0)` + `concat` 把同 shape tensor 叠成新批次轴，
  空列表报 `tensor.shape`；
- `collate` 递归处理样本：tensor 叶子走 `stack`，dict 按 key、list 按位置，
  标量保持为 list；空样本返回 `[]`；
- `DataLoader` 可迭代：按 `batch_size` 取批；`shuffle` 时每个 epoch 用
  `seed + epoch` 重排；`collate` 非空时对每批再调用；`with_epoch(e)` /
  `next_epoch()` 返回新的 loader（值语义），不会修改原值；
- 异步预取尚未实现：需要 fiber + 队列的具体设计，等真实 I/O 管线有需求再做；
- `epoch` 每个 batch 新建 tape、绑定优化器参数、调用
  `loss_fn(tape, variables, batch)`、反向、可选梯度裁剪并更新优化器，返回
  平均 loss 和新的优化器；`evaluate` 不更新参数，返回
  `{"loss": ..., "batches": ...}`；
- `save_checkpoint` 保存参数、优化器 state dict、step 和 metrics；
  `load_checkpoint` 按 `kind` 重建 `SGD` / `Adam`。

### std.struct / std.enum

`std.struct.decode(value, type_name[, options])` 是 schema 驱动解码：JSON 保持普通 object，类型由调用方提供。

```text
import std;
struct Point { x: int; y: int; }
let p = std.struct.decode({"x": 1, "y": 2}, "Point");
```

泛型类型使用显式类型描述符：

```text
import std;
struct Box[T any] { value: T; }
let a = std.struct.decode({"value": 1}, "Box[int]");
let b = std.struct.decode({"value": [1, 2]}, "Box[list[int]]");
```

类型描述符复用普通类型语法。裸泛型类型在参数都有默认值时使用默认实参；
没有完整实参时报错。反序列化按实参递归校验字段和容器元素。

`options` 支持 `{"defaults": true}`：缺失且有默认值的字段在声明包作用域中求值。
`std.enum.decode(value[, type_name][, options])` 同样支持默认值；可选类型名用于
校验 tag 或消除跨包同名歧义。泛型 enum 同样接受 `"Option[int]"` 描述符。

动态消息可使用自描述 envelope：

```text
import std;
let env = std.struct.encode(box, "Box[int]");
// {"$version": 1, "$type": "Box[int]", "payload": {...}}

let box = std.struct.decode(env);
let box = std.struct.decode(std.json.parse(std.json.stringify(env)));

let env = std.enum.encode(option, "Option[int]");
let option = std.enum.decode(env);
```

普通 payload 不保存类型实参；只有 envelope 的 `$type` 字段携带类型描述符。

`std.enum.tag(value)` 返回 `module.Enum.Variant` 规范字符串，丢弃载荷，可直接作 dict key：

```text
import std;
enum E { A { n: int; }; }
std.enum.tag(E.A { n: 1 })   // "main.E.A"
std.enum.tag(E.A { n: 2 })   // "main.E.A"
```

无实例时可用 `std.enum.tag("E", "A")`。

### std.ref

`std.ref` 提供 `ref T` / `weak T` 句柄的配套操作：

```text
import std;
std.ref.set(target, value)   // 替换整个目标内容；target.* = value 的等价形式
std.ref.get(value)           // 显式解引用：返回普通值快照，等同 snapshot
std.ref.upgrade(weak)        // weak T? -> ref T?，目标已回收时返回 null
std.ref.snapshot(value)      // 递归得到普通值快照，可跨线程发送
```

`std.ref.snapshot` 会把 `ref` / `weak` 及其容器、struct、enum 字段转换为没有
句柄的普通值；强引用环不能快照。`std.ref.get` 是它的显式解引用别名，用于把
`ref T` 转成 `T` 后传给值类型参数。`ref` 对象由 GC 在 safepoint 回收，弱引用在
目标回收后失效。ref heap 严格线程本地，`ref` / `weak` 不能作为 channel payload
（包括嵌套在容器或字段中），发送前须显式快照，或走 owner 线程消息协议。

### std.meta

`std.meta` 提供只读类型描述，内建类型和用户定义类型使用同一种形状：

```text
import std;

struct Point { x: int; y: int = 0; }
let info = std.meta.type_info("Point");
std.console.write(info["kind"]);                  // std.meta.TypeKind.Struct
std.console.write(info["fields"][0]["name"]);     // x
std.console.write(std.meta.fields(Point { x: 1 }));
std.console.write(std.meta.has_type("int"));      // true
```

`std.meta.type_info(type)` 接受 struct/enum 实例、内建类型值或类型名字符串；
字符串参数始终按类型名解释，查询 string 类型请用 `"string"`。
`std.meta` 只查询已加载且可见的类型：当前包/当前源文件的类型可见，其他包
的类型必须 `export`；不可见类型报错，`has_type` 返回 `false`。
`ref` / `weak` 句柄保留自己的类型身份：`type_info` 返回
`std.meta.TypeKind.Ref`，`name` 为 `ref` 或 `weak`，`target` 字段是目标 struct
的完整类型字典；`fields` / `methods` / `protocols` 描述目标类型。
`fields` / `variants` / `methods` / `protocols` 对不适用的类型返回空列表。
`methods` 同时包含 struct 内联方法和 `impl Type` 追加的方法，二者共享方法表；
`field(type, name)` / `method(type, name)` / `variant(type, name)` 返回与
`fields` / `methods` / `variants` 相同 schema 的描述 dict，找不到或不适用时返回
`null`；`has_method(type, name)` / `has_field(type, name)` / `has_variant(type, name)`
直接查询方法表 / 字段表 / 变体表，返回 bool，不构造完整描述列表；
`has_field` 与 `fields` 一致，只覆盖 struct（以及 ref / weak 目标）字段；
`has_variant` 与 `variants` 一致，只覆盖 enum。

所有 `std.meta` 入口接受同一类“类型参数”：

- 类型描述符字符串，例如 `"Box[int]"`、`"list[int]"`；
- 类型值或实例，例如 `Point { x: 1 }`、`ref(node)`；
- 内建类型名，例如 `"int"`、`"list"`。

例外：`generic_info` / `type_args` 的实参信息在运行时被擦除。
`generic_info(value)` 返回 `params` 但 `args` 为 `null`，
`type_args(value)` 返回 `null`，`type_params(value)` 返回参数名列表。
`generic_info` 的返回 dict 包含 `type`、`name`、`kind`、`package`、`module`、
`source`、`exported`、`params`、`defaults`、`constraints`、`args`、
`instantiated`、`defaulted`、`variadic`。`defaults` 与 `constraints` 和
`params` 等长，缺少默认值/约束的位置是 `null`；`constraints` 是源码风格文本
（如 `"int"`、`"Indexable[int, number]"`、`"(A & B) | C"`）。

方法描述 dict 的字段：

```text
{name, params, return, inout, optional, variadic, has_defaults}
```

- `params` 是不含接收者的参数类型字符串列表；
- `return` 是返回类型字符串，未标注时为 `null`；
- `inout` 表示 `&self` 接收者；
- `optional` 是带默认值参数的数量；
- `variadic` 表示可变参数；
- `has_defaults` 是 `optional > 0` 的兼容布尔值；
- proto 方法另有 `has_default`，表示该方法有默认实现。

`std.meta.TypeKind` 描述**静态类型定义**（Builtin / Struct / Enum / Proto /
Ref），与 `std.type.kind_of(value)` 的**运行时值 kind** 字符串（`"int"`、
`"struct"`、`"generator"` 等）是不同层面的查询，不要混用。

`type_info` 对 proto 还返回 `protocol` 子 dict：

```text
{builtin_kind, default_methods}
```

- `builtin_kind` 是 `"hashable"` / `"iterable"` / `"callable"` /
  `"rpc_client"` / `"rpc_job"` / `"rpc_server"` / `"lockable"` 或 `null`；
- `default_methods` 是带默认实现的 proto 方法名列表；
- 其他 kind 的 `protocol` 字段为 `null`。
`protocols` / `implements` 按结构式方法签名匹配检查 proto。反射 `kind` 使用
`std.meta.TypeKind.Builtin` / `Struct` / `Enum` / `Proto` / `Ref`。
返回字典同时包含 `package`、`module`、`source`：
`package` 是完整包身份，`module` 是 Module 容器名（普通包和入口为空字符串），
`source` 是源文件路径。
`std.meta` 不返回值默认值，只提供 `has_default` 标记。字段信息的 `nullable`
对 `T?` 和包含 `null` 的 `union` 都为 `true`，两者显示为同一个可空类型。

泛型类型通过显式类型描述符查询：

```text
import std;
std.meta.generic_info("Box[int]")   // 参数名、实参、是否实例化
std.meta.type_args("Box[int]")      // ["int"]
std.meta.type_params("Box[int]")    // ["T"]
std.meta.type_args("Box")           // 有默认实参时返回默认值
std.meta.type_args(box_value)       // null；运行时值不携带类型实参
```

类型描述符复用普通类型语法，例如 `"Box[int]"`、`"Option[list[string]]"`。
泛型信息属于类型层；运行时值仍然完全擦除类型实参，因此不能从值反推类型实参。

内建容器同样参与统一查询：

```text
import std;
std.meta.type_params("list")          // ["T"]
std.meta.type_args("list[int]")       // ["int"]
std.meta.type_args("dict[string, list[int]]")
std.meta.generic_info("generator[int]")  // params T,S; args int,any
std.meta.type_info("list[int]")       // kind=builtin, name=list
```

`type_info` 对泛型描述符只返回外层类型；需要实参时使用 `type_args` 或
`generic_info`。

### std.dict_key

`std.dict_key` 是内嵌 Ski 源码包（`lib/std/dict_key.ski`），定义自定义 struct/enum key hash 接口。完整的 key 规则见 [key-semantics.md](key-semantics.md)：

```text
import std;
import std.dict_key;

struct User {
  id: int;
  cache: list[int];

  func dict_hash(self) {
    return self.id;
  }

  func key_eq(self, other) {
    return self.id == other.id;
  }
}
```

也可以用 `impl User` 追加这些方法；inline 方法和 `impl` 方法共享方法命名空间。

`dict_hash` 必须是纯函数、确定性、无副作用，并且与 key 相等语义一致：相等的值必须返回相同的 hash。实现后该 struct/enum 可以跳过字段递归可哈希检查，直接作为 `dict` key 或 `set` 元素；hash 相同但 key 不相等的值只会在同一个桶里冲突。hash 期间禁止重入 dict/set key hash。

`KeyEquatable` 是可选的 key 相等接口：

- 只有同时实现 `DictHashable` 的 struct/enum 才会使用 `key_eq`。
- 未实现 `KeyEquatable` 时继续使用结构相等。
- `key_eq` 只影响 dict/set（以及 unique、group_by、LRU 等内部使用 dict/set 的操作），**不改变普通 `==`**。
- `key_eq` 必须是纯函数、确定性、无副作用，并且与 `dict_hash` 一致：`a.key_eq(b)` 为 true 时，`dict_hash(a)` 和 `dict_hash(b)` 必须相同。
- key_eq 期间禁止重入 dict/set key equality。

### std.ops

`std.ops` 是内嵌 Ski 源码包（`lib/std/ops.ski`），提供操作符相关 proto：
`Add[R, O]` / `Sub[R, O]` / `Mul[R, O]` / `Div[R, O]` / `Mod[R, O]` /
`ReverseSub[R, O]` / `ReverseDiv[R, O]` / `ReversePow[R, O]` /
`Pow[R, O]` / `BitAnd[R, O]` / `BitOr[R, O]` / `BitXor[R, O]` /
`Shl[R, O]` / `Shr[R, O]` / `Ushr[R, O]` /
`Incrementable[O]` / `Decrementable[O]` /
`Neg[O]`、组合协议 `Arithmetic[R, O]`、`Equatable[R]`、`Comparable[R]` 和组合协议
`Ordered[R]`、以及索引协议 `Indexable[K, V]`（`at` / `length`）、
`MutableIndexable[C, K, V]`（`set_at`）、切片协议 `Sliceable[S]`
（`slice_range(start: int?, stop: int?, step: int?)` 与 `length`）和
`MutableSliceable[C, R]`（`set_slice_range(start: int?, stop: int?, step: int?, value)`）。它们是普通结构式 proto，可用在泛型约束中；
组合协议只是把已有 `op_*` 方法收在一起，不改变运算符分派、key 相等或 dict/set 语义。
`Array` / `Vector` 实现 `Indexable[int, number]` 和
`MutableIndexable[Array/Vector, int, number]`；详细下标语义见
[wrapper-indexing.md](wrapper-indexing.md)。
对应的 `op_*` 方法也已接入运算符表达式：当左操作数是静态已知的 struct/enum 且
定义了匹配方法时，表达式会在类型检查期改写为普通方法调用；内置类型仍走原有
fast path，泛型类型变量仍使用显式方法调用。`Arithmetic` 对应的
`+=` / `-=` / `*=` / `/=` / `%=` 在同一条件下按 `x = x <op> y` 语义调用对应
`op_*` 方法；`**=`、位运算 / 移位复合赋值与 `++` / `--` 在目标定义对应 `op_*` 方法时同样参与运算符重载。

`BitOr` / `BitAnd` / `BitXor` 就是 `|` / `&` / `^` 对用户类型的分派钩子，名称沿用
位运算；不再另设 `Union` / `Intersection` 协议。原生 `set` / `enum` 的 `|` / `&`
是语言内置语义（最小集合，见 `SYNTAX.md`），不经过这些协议。线性代数 wrapper
有自己的规则：`Vector` / `Matrix` / `ComplexVector` / `ComplexMatrix` 使用
`+ - * /`（标量乘法）、一元负号，以及 `matmul` / `hadamard` / `dot` 等函数，
不使用 `|` / `&`。

`++` / `--` 等价于 `x += 1` / `x -= 1`：运行时优先调用 `op_add` / `op_sub`，
适用于变量、字段、list / dict / struct 下标；`i++` 返回自增前的值。`op_inc` /
`op_dec` 仍作为 `Incrementable` / `Decrementable` 的显式方法保留（`x.op_inc()`）。
`Pow.op_pow` 也已接线：`a ** b` 在左操作数定义了 `op_pow` 时改写为方法调用，
`**=` 同样分派。

运算符与协议方法的对应关系：

| 运算符 | 协议方法 | 说明 |
|---|---|---|
| `a + b` | `Add.op_add` | 原生数值/字符串/list 走 fast path |
| `a - b` | `Sub.op_sub` | |
| `a * b` | `Mul.op_mul` | 线性代数 `*` 是标量乘法 |
| `a / b` | `Div.op_div` | |
| `a % b` | `Mod.op_mod` | |
| `a ** b` | `Pow.op_pow` / `ReversePow.op_rpow` | 左优先，其次右反向；`**=` 同样 |
| `a & b` | `BitAnd.op_bitand` | 原生 set/enum 语义不经过协议 |
| `a \| b` | `BitOr.op_bitor` | 同上 |
| `a ^ b` | `BitXor.op_bitxor` | |
| `a << b` | `Shl.op_shl` | |
| `a >> b` | `Shr.op_shr` | |
| `a >>> b` | `Ushr.op_ushr` | |
| `-a` | `Neg.op_neg` | |
| `a++` / `a--` | `Add.op_add` / `Sub.op_sub` | 等价 `a += 1` / `a -= 1`；`op_inc` / `op_dec` 仍可显式调用 |
| `a == b` / `a != b` | `Equatable.op_eq` | 无 `op_eq` 时 struct/enum 用结构相等 |
| `a < b` 等 | `Comparable.op_cmp` | |
| `scalar - a` | `ReverseSub.op_rsub` | 类型检查期重写 |
| `scalar / a` | `ReverseDiv.op_rdiv` | 类型检查期重写 |
| `x[i]` / `x[i] = v` | `Indexable.at` / `MutableIndexable.set_at` | |
| `x[a:b]` / `x[a:b] = v` | `Sliceable.slice_range` / `MutableSliceable.set_slice_range` | |

`!` 与 `~` 没有对应的用户协议；`&&` / `||` 是短路逻辑，不支持重载。

二元运算符的解析顺序（`-` / `/`）：

1. 左操作数有对应方法且参数接受右操作数 → 用左方法；
2. 否则右操作数有 `op_rsub` / `op_rdiv` 且参数接受左操作数 → 交换后用右方法；
3. 否则只报一条运算符级错误，例如：
   ```text
   operator - is not defined for Matrix and Vector;
   Matrix.op_sub expects Matrix, got Vector;
   Vector does not implement op_rsub
   ```

`as` 是静态断言，不会绕过运行时检查；静态类型为 `any` 时仍由运行时决定。

反向回退只在左操作数的静态类型具体（不是 `any` / 类型变量 / union）时尝试；
否则保留运行时决定。复合赋值（`-=` / `/=`）始终作用于左值，不使用反向方法。

```text
import std;
struct Counter {
  value: int;
  func op_add(self, rhs: Counter): Counter {
    return Counter { value: self.value + rhs.value };
  }
  func op_eq(self, rhs: Counter): bool {
    return self.value == rhs.value;
  }
  func op_cmp(self, rhs: Counter): int {
    return self.value - rhs.value;
  }
}

let a = Counter { value: 1 };
let b = Counter { value: 2 };
let c = a + b;    // Counter { value: 3 }
a == b            // false
a < b             // true

import {Add, Arithmetic, Ordered} from std.ops;

func add[T Add[T, T]](a: T, b: T): T {
  return a.op_add(b);
}

// 需要整套算术能力时可用组合协议：
func arithmetic[T Arithmetic[T, T]](a: T, b: T): T {
  return a.op_add(b);
}

func ordered_eq[T Ordered[T]](a: T, b: T): bool {
  return a.op_eq(b) && a.op_cmp(b) == 0;
}
```

泛型约束里的 qualified proto 名称需要显式 import；`std.ops.Add[T, T]` 这种写法当前
不支持。

`std.ops.Equatable.op_eq` 与 `std.dict_key.KeyEquatable.key_eq` 是两个不同协议；
后者只服务 dict/set key。`==` / `!=` 在用户类型上走 `op_eq`（`!=` 取反），
`< <= > >=` 走 `op_cmp` 返回值的符号；`op_eq` 不改变 dict/set key、
`list.contains` 或模式匹配的既有相等逻辑。数值、字符串和 NaN 的内置比较语义
保持不变。`Comparable` 使用单一 `op_cmp` 返回负数 / 0 / 正数；
`std.list.sort` / `std.list.sort_desc` 和 `std.math.min` / `std.math.max`
在全部参数为 Comparable 用户值时也使用它，显式比较器仍然优先。

`op_eq` 不会自动作为 dict/set key 相等。若希望两者一致，可显式让 `key_eq`
委托 `op_eq`，并继续由 `dict_hash` 保证 hash 一致性。

### std.grad

`std.grad` 是内嵌 Ski 源码包（`lib/std/grad.ski`），提供反向模式自动微分。
它用 `Var` 句柄指向 `ref Tape` 上记录的节点，只在显式 `std.grad.*` 运算中建图，
不影响 `std.tensor` / `std.nn` 的推理路径。设计见
[`grad-plan.md`](grad-plan.md)。

```ski
import std;
import std.grad as grad;

let tape = grad.tape();
let x = grad.leaf(tape, std.tensor.from_list([1.0, 2.0]));
let y = grad.leaf(tape, std.tensor.from_list([3.0, 4.0]));
let loss = grad.sum(grad.mul(x, y));
grad.backward(loss);
std.console.write_line(str(std.tensor.to_list(grad.grad(x)))); // [3.0, 4.0]
```

API：

```text
grad.tape() -> ref Tape
grad.leaf(tape, value) -> Var
grad.param(tape, value) -> Var
grad.detach(v) -> Var
grad.value(v) / grad.grad(v) / grad.size(v)
grad.zero_grad(v) / grad.reset(v)
grad.backward(root)

grad.add(a, b) / sub / mul / div
grad.neg(a)
grad.matmul(a, b)
grad.sum(a) / mean(a)
grad.reshape(a, shape) / transpose(a) / slice(a, dim, start, stop)

grad.linear(x, weight, bias = null) -> Var
grad.relu(x) / sigmoid(x) / tanh(x) -> Var
grad.softmax_rows(x) / log_softmax_rows(x) -> Var
grad.cross_entropy(logits, targets) -> Var
grad.mse_loss(prediction, target) -> Var
grad.layer_norm(x, weight = null, bias = null, eps = 0.00001) -> Var
grad.embedding_lookup(table, indices) -> Var

grad.broadcast_to(x, shape) -> Var
grad.dropout(x, p = 0.5, mask = null, training = true) -> Var
grad.rope(x, position_offset = 0, base = 10000.0) -> Var
grad.max_pool2d(x, kernel, stride = 1, padding = 0) -> Var
grad.attention(query, key, value, causal = false, mask = null,
               bias = null) -> Var
grad.conv2d(x, weight, bias = null, stride = 1, padding = 0,
            dilation = 1, groups = 1) -> Var
grad.conv1d(x, weight, bias = null, stride = 1, padding = 0,
            dilation = 1, groups = 1) -> Var
grad.avg_pool2d(x, kernel, stride = 1, padding = 0) -> Var
grad.batch_norm(x, mean, variance, weight = null, bias = null,
                eps = 0.00001) -> Var
grad.group_norm(x, num_groups, weight = null, bias = null,
                eps = 0.00001) -> Var
grad.instance_norm(x, weight = null, bias = null,
                   eps = 0.00001) -> Var
grad.conv_transpose2d(x, weight, bias = null, stride = 1, padding = 0,
                      output_padding = 0, dilation = 1, groups = 1) -> Var

grad.bind(tape, parameters: dict) -> dict
grad.gradients(variables: dict) -> dict
grad.sgd(parameters, learning_rate = 0.01, momentum = 0.0,
         weight_decay = 0.0) -> SGD
grad.sgd_step(optimizer: SGD, gradients: dict) -> SGD
grad.sgd_parameters(optimizer: SGD) -> dict
grad.adam(parameters, learning_rate = 0.001,
          beta1 = 0.9, beta2 = 0.999,
          epsilon = 0.00000001,
          weight_decay = 0.0) -> Adam
grad.adam_step(optimizer: Adam, gradients: dict) -> Adam
grad.adam_parameters(optimizer: Adam) -> dict
grad.optimizer_parameters(optimizer) -> dict
grad.optimizer_step(optimizer, gradients: dict)
grad.optimizer_state_dict(optimizer) -> dict
grad.optimizer_from_state_dict(state: dict)
grad.sgd_state_dict(optimizer: SGD) -> dict
grad.sgd_from_state_dict(state: dict) -> SGD
grad.adam_state_dict(optimizer: Adam) -> dict
grad.adam_from_state_dict(state: dict) -> Adam

grad.check_gradient(traced, plain, x, eps = 0.0001) -> number
grad.checkpoint(fn, inputs: list[Var]) -> Var
grad.fake_quantize(x, bits = 8) -> Var

grad.sum_axis(x, dim, keepdim = false) -> Var
grad.mean_axis(x, dim, keepdim = false) -> Var
grad.bmm(a, b) -> Var
grad.concat(values: list[Var], dim) -> Var
grad.matrix(v) -> Matrix
grad.vector(v) -> Vector
grad.abs(x) / abs2(x) / angle(x) -> Var
grad.exp(x) / log(x) / pow(a, b) -> Var
grad.mod_relu(x, bias = null) -> Var
grad.complex_layer_norm(x, weight = null, bias = null,
                       eps = 0.00001) -> Var
grad.learning_rate(optimizer) -> number
grad.set_learning_rate(optimizer, rate) -> SGD | Adam
grad.exponential_decay(base, factor, step) -> number
grad.cosine_decay(base, minimum, step, total) -> number
grad.gradient_norm(gradients: dict) -> number
grad.clip_grad_norm(gradients: dict, max_norm) -> dict
```

公开类型 `Node`、`Tape`、`Var` 可用于类型标注；通常只持有 `Var`。

规则：

- 同一次运算的两个 `Var` 必须属于同一个 tape，否则报 `grad.tape_mismatch`；
- `f16` / `bf16` / `f32` / `f64` / `complex64` / `complex128` tensor
  （以及标量 `number`）可微；
  `f16` / `bf16` 是混合精度模式：前向和反向局部计算使用低精度 dtype，
  梯度累积与 master 参数为 `f32`；复数梯度保持 complex dtype；
  整数 tensor 在 `leaf` / `param` 报 `tensor.unsupported_dtype`；
- `null` 是梯度累加的单位元，标量相加、tensor 逐元素相加；
- `backward` 按节点 id 逆序执行；父节点 id 总是小于子节点；
- `sum` / `mean` 在 G1 中作为 loss 终点；`matmul` 只接受 rank-2 tensor；
- `slice` 反传用零 tensor + `set_slice` 散射，`reshape` 反传前先
  `contiguous`；不写入共享 storage；
- tape 保存的值会额外持有 storage 引用，原地 tensor kernel 对它们会
  COW 分离；仍建议 traced 区域内不要依赖原地操作，参数更新只在
  `backward()` 之后通过优化器进行；`SKI_GRAD_CHECK` 可进一步用快照校验；
- 暂不支持 `ref`、生成器、FFI、异步值穿过 tape；
- `detach(v)` 切断分支；`zero_grad(v)` 清空梯度；`reset(v)` 清空 tape；
- `leaf` 接受 `tensor`、`Matrix`、`Vector` 或标量 `number`；wrapper 在内部转为
  底层 tensor，`value` / `grad` 始终返回 tensor（标量除外），需要时用
  `Matrix.new(...)` / `Vector.new(...)` 包装；
- `linear` 的 `x` / `weight` 是 rank-2 tensor，`bias` 可选（长度等于输出列数）；
- `cross_entropy` 的 `targets`、`embedding_lookup` 的 `indices` 是普通值
  （不参与求导）；`cross_entropy` 按行取 mean，与 `std.nn.cross_entropy`
  默认 reduction 一致；
- `softmax_rows` / `log_softmax_rows` 按最后一维逐行归一化；
- `layer_norm` 按行归一化，可选 `weight` / `bias`（`Var`），`eps` 默认
  `0.00001`；
- `embedding_lookup` 的重复索引会把梯度累加到对应行；
- `broadcast_to` 的反向传播会沿被扩展的轴求和；
- `dropout` 可选显式 `mask`（0/1），省略时按 `p` 随机生成；反向乘
  `mask / (1 - p)`；
- `rope` 要求 rank-2、特征维为偶数，反向是逆旋转；
- `max_pool2d` 记录每个窗口的最大值位置，反向把梯度散射到这些位置；
- `attention` 计算 `softmax(QKᵀ/√d) V`，支持 `causal`、显式 0/1 `mask` 与
  `bias`（`[Lq, Lk]`，常量，加到缩放后的分数上）；
- `conv2d` 使用 `unfold2d` + `bmm` 反传，支持 `stride` / `padding` /
  `dilation` / `groups` 与可选 bias；`stride > 1` 的 col2im 使用标量索引散射
  （正确但比 stride 1 慢），`groups > 1` 按组组合 `slice` / `concat`；
- `conv1d` 通过 `reshape` 提升为 2D 卷积并复用其反向；`avg_pool2d` 对窗口内
  有效元素求平均，反向均分散射（padding 不计入分母，空窗口为 0）；
- `batch_norm` 支持 rank-2 / rank-4，`mean` / `variance` 是长度 `C` 的常量，
  `weight` / `bias` 可选且可求导；
- `group_norm` 对每个样本、每组通道+空间归一化；`instance_norm` 等价于
  `group_norm(x, C, ...)`；两者支持可选按通道仿射；
- `conv_transpose2d` 的 `x` 为 `[N, Cin, H, W]`，`weight` 为
  `[Cin, Cout/groups, KH, KW]`；支持 `stride` / `padding` / `output_padding` /
  `dilation` / `groups` 与可选 bias；`stride = 1` 使用切片累加的快路径，
  `stride > 1` 使用标量索引散射（正确但更慢）；
- `bind(tape, parameters)` 为 dict 中每个参数创建同一 tape 的 leaf，
  `gradients(variables)` 收集对应梯度（未使用参数为 `null`）；
- `SGD` / `Adam` 优化器持有参数值和状态；`*_step` 返回新的优化器（值语义），
  梯度为 `null` 的参数保持不变；`*_parameters` 取回当前参数 dict；
- SGD 支持 momentum；Adam 使用一阶/二阶矩和偏差修正；参数值在构造时统一为
  tensor，可直接传入 `std.nn.state_dict_tensors(...)` /
  `std.nn.named_parameters(...)` 的结果；
- `*_state_dict` 返回普通 dict（`kind`、超参数、`parameters` 以及
  `velocity` / `first_moment` / `second_moment`、Adam 的 `steps`），其中
  tensor 值可由调用方自行持久化（例如 `std.tensor.to_bytes`）；
  `*_from_state_dict` 校验 `kind`、必填字段和状态 tensor 与参数的 shape，
  不匹配报 `grad.invalid_value` / `tensor.shape_mismatch`；
- `check_gradient(traced, plain, x)` 用中心差分对照解析梯度，返回最大相对
  误差；`traced` 接收 `Var` 返回标量 `Var`，`plain` 接收 tensor 返回 number；
- `checkpoint(fn, inputs)` 用重计算换内存：前向执行 `fn(inputs)` 后丢弃其中间
  节点，反向时从保存的输入值在临时 tape 上重算。`fn` 接收 `list[Var]` 并只能
  依赖这些输入；要求确定性、无原地副作用，否则梯度可能不正确；
- `fake_quantize(x, bits = 8)` 做对称量化再反量化，反向使用 straight-through
  estimator（梯度恒等传过）；`bits` 必须在 `2..8`，输出 dtype 与输入一致
  （低精度输入在 f32 中计算后转回），master 权重仍由优化器持有；
- 复数 autograd 约定：对实值 loss，梯度是实梯度
  `dL/da + i·dL/db`（等价于 `2·∂L/∂z*`）。holomorphic 算子（`mul` /
  `div` / `matmul` / `linear`）反向使用共轭局部导数；`conj` 反向
  `conj(g)`；`real` 反向 `g`；`imag` 反向 `i·g`；`sum` / `mean` 支持
  complex；`reshape` / `transpose` / `slice` 反向不取共轭；
- `grad.abs(x)` 返回幅值，反向 `g·x/|x|`（零处为 0）；`abs2(x)` 返回
  `|x|²`，反向 `2g·x`；`angle(x)` 返回 `arg(x)`，反向
  `g·(-im + i·re)/|x|²`（零处为 0）；实数输入时 `abs` 用符号、`angle`
  梯度为 0；
- `grad.mod_relu(x, bias)` 实现 `relu(|x| + b)·x/|x|`，bias 是实常量且不参与
  求导；`grad.complex_layer_norm` 按特征轴用复数均值与 `|x-μ|²` 方差归一化，
  可选复数 `weight` / `bias`；两者都要求复数输入；
- `grad.exp(x)`、`grad.log(x)`、`grad.pow(a, b)` 对实数和复数都可微；
  复数使用 principal branch（`std::log` / `std::pow`），分支切割和
  `log(0)`、`pow(0, b)` 处的梯度可能未定义或为 `inf`/`nan`。
  `std.nn` 和 real-only 算子仍要求实数，可先用 `real()` / `imag()`
  分解；
- `sum_axis` / `mean_axis` 反传把梯度沿被归约的轴广播回输入 shape；
- `bmm` 要求两个 rank-3 tensor，反向使用两次批量矩阵乘；`concat` 要求所有
  输入在同一 tape，反向按 dim 切回各段；
- `matrix(v)` / `vector(v)` 把 `Var` 的 tensor 值包装成 `Matrix` / `Vector`；
- `dropout(..., training = false)` 等价恒等映射；
- `SGD` / `Adam` 的 `weight_decay` 是解耦权重衰减（AdamW 风格）：参数先乘
  `1 - learning_rate * weight_decay`，再做梯度更新；
- `gradient_norm` 是所有梯度 tensor 的全局 L2 范数；`clip_grad_norm` 超过
  `max_norm` 时按比例缩放全部梯度；
- `exponential_decay` / `cosine_decay` 返回新的学习率数值；
  `set_learning_rate` 按优化器类型返回更新后的 `SGD` / `Adam`；
- `Tape.checking`（或环境变量 `SKI_GRAD_CHECK`）开启检查模式：`value(v)`
  返回 tensor 副本，`backward` 校验保存值未被原地修改；检测到修改报
  `grad.value_modified`；
- `attention` 的 mask 若把某一行的所有 key 都屏蔽，报
  `grad.invalid_value`；`cross_entropy` 要求非空 logits，`mse_loss` 要求至少
  一个元素。

### std.traits

`std.traits` 是内嵌 Ski 源码包（`lib/std/traits.ski`），提供内置 trait proto。`Hashable`、`Keyable`、`Iterable`、`Callable`、`Printable` 都是默认导入的 prelude proto，无需显式 import。

`Printable` 用于自定义面向用户的格式化：

```ski
struct Point {
  x: int;
  y: int;
  func display(self): string {
    return "Point(" + str(self.x) + ", " + str(self.y) + ")";
  }
}

std.console.write_line(Point { x: 1, y: 2 });   // Point(1, 2)
str(Point { x: 1, y: 2 });                      // Point(1, 2)
```

`display` 只被 `print` / `println` / `std.console.write*` / `str()` 这类显式格式化入口查询；错误消息、日志、JSON 和容器内部的嵌套元素仍使用结构式输出。没有实现 `Printable` 的类型保持原来的 `Name { field: value }` 形式。

`Hashable` / `Keyable` 是 marker proto：

- `Hashable` 表示存在与 `==` 一致的 hash：所有合法 key，加上函数类值（按身份 hash）和 `float("nan")`（按位 hash，虽然 NaN 永不等于自身）；
- `Keyable` 表示可安全用作 dict/set key，按内置 key contract 计算：

```text
int / float（运行时拒绝 NaN）/ bool / string / char / byte / bytes / null
frozen tuple / pair（元素递归可哈希）
字段递归可哈希的 struct / enum
实现合法 dict_hash 的 struct / enum
强 ref（按目标判断）
```

`weak` 句柄两者都不满足：它的相等在目标存活时按值、失效时按身份，没有一致的 hash。

两者都不需要用户写 `impl`。`x is Hashable` / `x is Keyable` 是值级检查：`float("nan") is Hashable` 为 true，`is Keyable` 为 false。`dict[K, V]` 的 key 与 `set` 元素使用 `Keyable` 契约。

`Callable` 是默认导入的 prelude proto，无需 import。用户可见值包括：

```text
function、builtin、bound method、native callable
```

```text
import std;
func apply(fn: Callable, x: int) {
  return fn(x);
}

let f: Callable = std.math.sqrt;
f is Callable;                 // true
std.meta.implements("builtin", "Callable"); // true
```

`Callable` 不是内置类型名，`callable` 不再作为类型使用。

`Lockable` 是结构式协议：任何提供 `lock(self, fn)` 方法的 struct 都满足它，
可用于 `lock!` 宏和 `[T Lockable]` 约束；`std.thread.mutex` 通过
同名方法在运行时可用。

### std.set / std.deque / std.heap

`std.set` / `std.deque` / `std.heap` 是原生实现（`import std.set` / `import std.deque` / `import std.heap` 仍然可用，也可以直接使用对应的 `std.*`）：

```text
import std;
import std.set;
let s = set.from_list([1, 2, 2, 3]);
set.size(s)          // 3
set.has(s, 2)        // true
set.values(s)        // [1, 2, 3]

import std.deque;
let d = deque.from_list([2, 3]);
d = deque.push_front(d, 1);
deque.to_list(d)     // [1, 2, 3]

import std.heap;
let h = heap.from_list([3, 1, 2], func(a, b) { return a < b; });
heap.peek(h)         // 1
```

集合运算符只覆盖最小集合：`set | set`、`set | value`、`set & set`、
`set & value`；`enum | enum` 生成同类型 `set`。`set - set`、`set ^ set`、
`enum & enum`、`enum ^ enum`、`dict | dict` 不支持，使用
`std.set.union` / `std.set.intersect` / `std.set.difference` 或先转成 `set`。

`set` 元素必须是合法 dict key（`int/float/bool/string/char/byte/bytes/null`，或由这些类型递归组成的 tuple/pair，或所有字段递归可哈希的 struct/enum，或实现 `std.dict_key.DictHashable` 的 struct/enum）。`set` / `deque` / `heap` 都是原生值类型：`set` 的 add/remove/has 为 O(log n)、`from_list` 为 O(n log n)，`values` 保持插入顺序；`deque` 的 push/pop/size/peek 为均摊 O(1)、`to_list` 为 O(n)；`heap` 的 push/pop 为 O(log n)、`from_list` 为 O(n log n)。`deque.pop_*` 和 `heap.pop` 返回 dict：成功时为 `{ok: true, deque/heap: 新容器, value: 元素}`，
空容器时为 `{ok: false, error: 字符串, deque/heap: 原容器}`；静态类型是 `dict[string, any]`。
`heap.new(less)` / `heap.from_list(xs, less)` 的比较器静态签名是 `(T, T) -> bool`；
当元素类型未知时参数按 `any` 放行。`any` 值仍按渐进类型处理。
当 `K` / `T` 静态已知时，`dict[K, V]` / `set[T]` 会在类型检查阶段拒绝不可哈希的类型；`dict[any, V]` / `set[any]` 仍由运行时检查。

### std.list / std.dict / std.tuple / std.pair

`std.list` / `std.dict` 的规范构造器为 `new`：无参数返回空容器，单参数从
可迭代对象构造（list 复制元素，dict 接受 dict 或由长度 2 的 pair/list 组成的
可迭代对象）。裸 `list(x)` / `dict(x)` 是默认根绑定，等价于规范路径
`std.list.new(x)` / `std.dict.new(x)`；类型注解中的 `list[T]` / `dict[K, V]`
始终按类型命名空间解析。

`std.tuple.new()` 返回空 tuple，`std.tuple.new(x)` 从可迭代对象复制元素并冻结为
tuple；裸 `tuple(...)` 是默认根绑定，等价于规范路径 `std.tuple.new(...)`。
`pair` 是二元素 tuple 的类型别名，同时也是默认根绑定：`pair(a, b)` 与
`pair([a, b])` 都等价于 `std.pair.new(...)`，并要求恰好两个元素。
tuple / pair 统一支持 `(t).length()` / `std.*.length(t)` 与
`(t).iter()` / `std.*.iter(t)`；pair 的规范路径是 `std.pair.*`。

`std.list` 新增常用算法：

```text
import std;
std.list.new([1, 2])                     // [1, 2]
std.list.slice(xs, start, length)         // length 省略时到末尾
std.list.unique([1, 2, 1, 3, 2])        // [1, 2, 3]
std.list.unique(xs[, key])              // key 省略时按值去重
std.list.unique_by(xs, key)             // 同 unique(xs, key)
std.list.group_by(xs, key)              // {key: [items]}
std.list.chunk([1, 2, 3, 4, 5], 2)      // [[1, 2], [3, 4], [5]]
std.list.window([1, 2, 3, 4], 2)        // [[1, 2], [2, 3], [3, 4]]
std.list.zip([1, 2], ["a", "b"])        // [[1, a], [2, b]]
std.list.top_k([5, 1, 4, 2, 3], 3)      // [1, 2, 3]
std.list.binary_search([1, 3, 5], 4)    // {found: false, index: 1}
std.list.insert([1, 3], 1, 2)           // [1, 2, 3]
std.list.remove_at([1, 2, 3], 1)        // [1, 3]
```

`insert` 在 index 前插入，`index == length` 时追加到末尾；`remove_at` 删除 index 处元素。两者都返回新列表、原列表不变，越界报错。

`zip` 以最短输入为准；`binary_search` 要求升序，未找到时 `index` 是插入点；`group_by` 的 key 必须是合法 dict key（包括由合法 key 元素组成的 tuple/pair，以及字段递归可哈希或实现 `std.dict_key.DictHashable` 的 struct/enum）。`unique` / `unique_by` 的 key 可哈希时用哈希去重，O(n)；否则回退到 O(n²) 比较。`top_k` 使用 partial sort，O(n log k)。

`std.list` / `std.dict` / `std.bytes` 由内部适配层提供，原生入口保留在私有 `std._raw.list` / `std._raw.dict` / `std._raw.bytes`；当前使用语言级默认参数的有 `list.slice`、`list.sort`、`list.sort_by`、`list.is_sorted`、`list.top_k`、`list.binary_search`、`list.reduce`、`dict.get` 和 `bytes.slice`，其余函数仍直接使用原生 builtin。`import std.list` 和 `import std; std.list` 现在指向同一个命名空间。

### std.array

`std.array` 是一维 typed array 薄封装，存储层是 rank-1 `tensor`。它只支持实数数值 dtype：

```text
i8 / u8 / i16 / u16 / i32 / u32 / i64
f16 / bf16 / f32 / f64
complex64 / complex128 不支持
```

`std` 根默认可见，因此即使只写 `import std.array;`，也可以直接使用
`std.tensor.DType`，不需要额外 `import std.tensor;`。dtype 与 tensor 共用同一
enum，`std.array` 不再提供重复的 `Array.DType` 别名。

```text
std.array.new(values, dtype = std.tensor.DType.F64)       -> Array
std.array.zeros(n, dtype = std.tensor.DType.F64)          -> Array
std.array.full(n, value, dtype = std.tensor.DType.F64)    -> Array
std.array.from_tensor(t)                   -> Array
std.array.to_tensor(a)                     -> tensor
std.array.len(a)                           -> int
std.array.dtype(a)                         -> std.tensor.DType
std.array.dtype_name(a)                    -> string
std.array.get(a, i)                        -> number
std.array.set(a, i, value)                 -> Array
std.array.set_many(a, indices, values)     -> Array
std.array.set_slice(a, start, stop, values) -> Array
std.array.set_slice_range(a, start, stop, step, values) -> Array
std.array.slice(a, start, stop)            -> Array
std.array.to_list(a)                       -> list
std.array.astype(a, dtype)                 -> Array
std.array.copy(a)                          -> Array
```

`Array` 也提供同名方法：

```ski
let a = std.array.new([1, 2, 3], std.tensor.DType.I16);
a.len();
a.length();
a.at(0);
a.get(0);
a[0];
a[0] = 5;
a.set_at(0, 5);
a.set(0, 5);
a.slice(1, 3);
a.to_list();
```

`Array` 实现 `std.ops.Indexable[int, number]` 与
`MutableIndexable[Array, int, number]`：`a[i]` 读元素，`a[i] = value` 按值语义
写回可写接收者（变量、字段、下标或 ref target）；别名保持旧值。`at` / `set_at` /
`length` 是协议方法，`get` / `set` / `len` 保留；`a[i:j]` 返回第 0 维 view
（归一化规则同切片，step 必须为 1，内部经 `slice_range(start, stop, step)`）；
`a[i:j] = arr` 返回更新后的 Array（通过 `set_slice_range` 委托 `set_slice`），
别名保持旧值。负下标从末尾计数，越界读写报 `tensor.index`。

规则：

- `new` / `zeros` / `full` 必须显式指定低精度 dtype；默认
  `std.tensor.DType.F64`；
- `from_tensor` 只接受 rank-1 且实数数值 dtype 的 tensor；
- `set` / `set_many` / `set_slice` / `slice` / `astype` / `copy` 返回新
  `Array`，不修改原值；底层 tensor 继续使用 COW；
- `set_many` / `set_slice` 只复制一次底层 tensor，`values` 可以传 `Array`、
  tensor 或 list；`set_slice` 使用半开区间 `[start, stop)`；
- 索引和切片越界报 `tensor.index`，写入越界报 `tensor.overflow`；
- `iter()` 是生成器；整数 dtype 迭代出 `int`，浮点 dtype 迭代出 `float`；
- dtype 是运行时元数据，不产生 `i16` / `f32` 标量类型；f16/bf16/f32 读取时已按存储精度舍入，再扩展为 `float`；
- `set_in_place` / `set_many_in_place` / `set_slice_in_place` /
  `astype_in_place` / `fill_in_place` / `scale_in_place` / `abs_in_place` /
  `clamp_in_place` 是 `&self` 方法：直接更新 `Array` 本身（tensor 字段写回），
  并返回更新后的接收者。

### std.inplace

共享容器（通过 `ref` 持有）的原地辅助函数：

```text
std.inplace.swap_list(r, i, j)     -> list
std.inplace.set_list(r, i, value)  -> list
std.inplace.set_dict(r, key, value) -> dict
std.inplace.extend_list(r, items)  -> list
std.inplace.clear_list(r)          -> list
std.inplace.clear_dict(r)          -> dict
std.inplace.pop_deque_back(r)      -> {ok, value}
std.inplace.pop_deque_front(r)     -> {ok, value}
std.inplace.pop_heap(r)            -> {ok, value}
```

- `r` 必须是 `ref` 指向的 list / dict；修改直接作用于共享目标；
- `swap_list` / `set_list` / `set_dict` 通过下标读写原地修改共享目标，并返回更新后的目标；
- `extend_list` / `clear_list` / `clear_dict` 通过替换 ref 目标一次完成，持有同一 ref 的其他句柄可见，并返回更新后的目标；
- `pop_*` 成功时把更新后的容器写回 ref 目标，只返回 `{ok, value}`，不暴露 envelope 中的容器；
- 不改变普通值 API；需要保留旧值时先 `std.ref.snapshot(r)`。

容器方法形式也会把结果写回接收者（支持变量、字段和下标；其他表达式报错）。

`_in_place` 方法的语义分类：

| 方法 | 基础方法 | 语义 |
|---|---|---|
| `reverse_in_place` | `reverse` | 真正原地（list payload） |
| `append_in_place` | `append` | 真正原地（复用容量） |
| `sort_in_place` | `sort` | 默认比较真正原地；comparator 先排序快照再替换 |
| `unique_in_place` | `unique` | 无 key 原地压缩；key 先筛选快照再替换 |
| `insert_in_place` | `insert` | 写回 |
| `remove_at_in_place` | `remove_at` | 写回 |
| `delete_in_place` | `dict.delete` | 真正原地删除 |
| `merge_in_place` | `dict.merge` | 写回 |
| `add_in_place` | `set.add` | 写回 |
| `remove_in_place` | `set.remove` | 写回 |
| `union_in_place` | `set.union` | 写回 |
| `intersect_in_place` | `set.intersect` | 写回 |
| `difference_in_place` | `set.difference` | 写回 |
| `push_in_place` | `heap.push` | 写回 |
| `push_front_in_place` | `deque.push_front` | 写回 |
| `push_back_in_place` | `deque.push_back` | 写回 |
| `extend_in_place` | `bytes.concat` | 真正原地（唯一时复用 buffer）；无同名值方法（F6） |

wrapper / tensor 方法：

| 接收者 | 方法 | 基础 API / kernel | 语义 |
|---|---|---|---|
| Array | `set_in_place` | 下标写入 | wrapper update，返回 `self` |
| Array | `set_many_in_place` | 批量下标写入 | wrapper update，返回 `self` |
| Array | `set_slice_in_place` | 切片写入 | wrapper update，返回 `self` |
| Array | `astype_in_place` | `astype` | wrapper update，返回 `self` |
| Array / tensor | `abs_in_place` | `tensor.abs_assign` | 写回；tensor 唯一且连续时直接更新 |
| Array / tensor | `clamp_in_place` | `tensor.clamp_assign` | 写回；tensor 唯一且连续时直接更新 |
| Array / tensor | `fill_in_place` | `tensor.fill_assign` | 写回；tensor 唯一且连续时直接更新 |
| Array / tensor | `scale_in_place` | `tensor.scale_assign` | 写回；tensor 唯一且连续时直接更新 |
| Vector / Matrix | `set_in_place` | 下标写入 | wrapper update，返回 `self` |
| Vector / Matrix | `add_in_place` | 逐元素加法 | wrapper update，返回 `self` |
| Vector / Matrix | `sub_in_place` | 逐元素减法 | wrapper update，返回 `self` |
| Vector / Matrix | `scale_in_place` | 缩放 | wrapper update，返回 `self` |
| tensor | `add_in_place` | `tensor.add_assign` | 写回；tensor 唯一且连续时直接更新 |
| tensor | `sub_in_place` | `tensor.sub_assign` | 写回；tensor 唯一且连续时直接更新 |
| tensor | `mul_in_place` | `tensor.mul_assign` | 写回；tensor 唯一且连续时直接更新 |
| tensor | `div_in_place` | `tensor.div_assign` | 写回；tensor 唯一且连续时直接更新 |

命名与返回值：

- 方法层（容器 / wrapper / tensor 方法）统一使用 `_in_place`；tensor kernel
  自由函数统一使用 `_assign`；`std.inplace` 是 ref 目标辅助层；
- 所有 `_in_place` 方法返回更新后的接收者，`_assign` kernel 自由函数返回更新后的
  tensor，二者都可以直接用于赋值或链式调用；
- `std.inplace` 的 set / swap / extend / clear 返回更新后的目标；
  `pop_*` 返回 `{ok, value}`。

规则：

- 只有基础方法返回“更新后的容器”时才提供 `_in_place`；
- 返回 envelope 的 `pop*` 不提供，避免把 envelope 写回容器；
- `string` 是不可变值，不提供 `_in_place` 方法；`bytes` 目前只有 `extend_in_place`（F6 例外，值对应方法是 `concat`）；
- 持久化结构（set / heap / deque）以写回为主，不追求节点级原地修改。`reverse_in_place` / `append_in_place` / `delete_in_place` / `sort_in_place`（默认比较）/ `unique_in_place`（无 key）在目标唯一时直接原地修改，有别名时先 COW 分离；带 comparator 的 `sort_in_place` 和带 key 的 `unique_in_place` 先排序/筛选快照再替换 payload：

```text
xs.reverse_in_place()
xs.append_in_place(v)
xs.sort_in_place([cmp])
xs.unique_in_place([key])
d.delete_in_place(k)
ss.add_in_place(v)
ss.remove_in_place(v)
ss.union_in_place(other)
ss.intersect_in_place(other)
ss.difference_in_place(other)
pp.push_in_place(v)
xs.insert_in_place(i, v)
xs.remove_at_in_place(i)
d.merge_in_place(other)
qq.push_front_in_place(v)
qq.push_back_in_place(v)
t.add_in_place(other)
```

### std.bytes.builder

`std.bytes.builder()` 返回字节累加器，避免反复拼接：

```text
let b = std.bytes.builder();
b.push(65);                    // int 0..255
b.push(std.bytes.from_string("BC"));
b.extend("DE");
b.length();                    // 5
b.build();                     // bytes "ABCDE"
```

- `push` 接受 0..255 的 int、bytes 或 string；
- `extend` 接受 bytes 或 string；
- `length` 返回当前字节数；
- `build` 返回独立的 bytes 快照；
- `b.extend_in_place(chunk)` 原地追加 bytes 或 string：唯一时复用容量，有别名时先 COW 分离并写回接收者。

### std.bytes.find

`std.bytes.find` 在 bytes 中按字节查找子串：

```ski
let data = std.bytes.from_string("abc\r\n--BOUND\r\ndef");
let at = std.bytes.find(data, "\r\n--BOUND"); // 3
let next = std.bytes.find(data, "BOUND", at + 1); // -1
```

```text
std.bytes.find(haystack, needle[, start]) -> int
```

- `haystack` 必须是 bytes；`needle` 可以是 bytes 或 string；
- `start` 是可选的非负字节偏移；
- 返回第一次匹配的 byte index，未找到返回 `-1`；
- 不做 UTF-8 解码，二进制安全；
- 空 `needle` 返回 `start`（`start` 超出范围时返回 `-1`）。

### std.bytes.ByteOrder

`std.bytes` 的字节序参数使用 enum：

```ski
std.bytes.ByteOrder.Little
std.bytes.ByteOrder.Big

std.bytes.to_int(data, 4, std.bytes.ByteOrder.Big)
std.bytes.from_int(0x1234, 2, std.bytes.ByteOrder.Little)
```

配置或协议解析得到的字符串通过显式入口转换：

```ski
let order = std.bytes.byte_order(config["byte_order"]);
std.bytes.to_int(data, 4, order)
```

`byte_order` 接受 `"little"` / `"le"` / `"little-endian"` 和
`"big"` / `"be"` / `"big-endian"`；非法值报错。

### std.bytes 数值打包

`std.bytes` 提供按机器字节序打包标量的便捷入口，适合为 FFI / 图形 API
准备顶点、索引等原始缓冲区：

```text
std.bytes.from_f16(value,
                   order = std.bytes.ByteOrder.Little) -> bytes
std.bytes.from_f32(value,
                   order = std.bytes.ByteOrder.Little) -> bytes
std.bytes.from_f64(value,
                   order = std.bytes.ByteOrder.Little) -> bytes
std.bytes.from_bf16(value,
                    order = std.bytes.ByteOrder.Little) -> bytes
std.bytes.from_i32(value,
                   order = std.bytes.ByteOrder.Little) -> bytes
std.bytes.from_byte(value) -> bytes
```

- `from_f16` / `from_f32` / `from_f64` / `from_bf16` 分别按 IEEE-754 binary16、
  binary32、binary64 和 bfloat16 打包，可选字节序，默认 little-endian；
  f16 / bf16 是有损转换（f16 最大约 `65504`，溢出为 `inf`）；
- `from_i32` 打包 4 字节二补码整数，可选字节序，默认 little-endian；
- `from_byte` 接受 `byte` 或 `0..255` 的 `int`，输出 1 字节；
- 其他整数宽度继续使用 `std.bytes.from_int(value, size, order)`；
  `std.bytes.from_char(c)` 输出 UTF-8 字节；
- 默认 little-endian 对应当前支持的 x86-64 / ARM64 主机；需要网络序时
  显式传 `std.bytes.ByteOrder.Big`。

### std.fn

`std.fn` 提供函数组合与部分应用：

```text
import std;

let inc = func(x) -> x + 1;
let twice = func(x) -> x * 2;

std.fn.compose(inc, twice)(5)       // 11，先 twice 再 inc
std.fn.pipe(inc, twice)(5)          // 12，先 inc 再 twice
std.fn.partial(func(a, b) -> a + b, 10)(5)   // 15
std.fn.identity(7)                  // 7
std.fn.always("ok")()               // "ok"
```

`compose` / `pipe` 接受至少两个可调用值；`partial` 固定前若干个参数；`always` 返回一个忽略参数、总是返回给定值的函数。

### std.iter

`std.iter` 提供惰性迭代器，输入可以是 list/dict/string/bytes/deque/heap/set/pair/tuple、
生成器，或实现了 `Iterable[T]`（`iter(self): generator[T]`）的自定义 struct/enum；
强 `ref T` 在 `T` 可迭代时也可作为输入（迭代时解包目标，`weak T` 需先升级）。物化与
`for` 循环共用同一协议入口：先调用 `iter()` 得到生成器，再按需消费：

```text
import std;

std.iter.collect(
  std.iter.map(
    std.iter.filter(std.utils.range(0, 10), func(x) -> x % 2 == 0),
    func(x) -> x * x))              // [0, 4, 16, 36, 64]

std.iter.collect(std.iter.take(std.utils.range(0, 100), 3))  // [0, 1, 2]
std.iter.collect(std.iter.drop([1, 2, 3, 4], 2))   // [3, 4]
std.iter.collect(std.iter.enumerate(["a", "b"]))   // [[0, a], [1, b]]

std.iter.for_each([10, 20], func(i, x) { std.console.write_line(str(i) + ":" + str(x)); })
std.iter.for_each({"a": 1}, func(k, v) { std.console.write_line(k + "=" + str(v)); })

func gen() { yield 1; yield 2; yield 3; }
std.iter.collect(std.iter.map(gen(), func(x) -> x * 10))
                                                     // [10, 20, 30]
```

自定义 `Iterable` 可以直接作为 `std.iter.*` 输入：

```text
struct Range {
  start: int;
  end: int;
  func iter(self): generator[int] {
    for let i = self.start; i < self.end; i = i + 1 { yield i; }
  }
}
std.iter.collect(Range { start: 1, end: 3 })   // [1, 2]
```

`map` / `filter` / `take` / `drop` / `enumerate` 返回惰性生成器，可以继续用 `std.generator.*` 操作；`collect` 会立即消费输入并返回 list。`take` 提前结束时会在底层是生成器时调用 `close`。

静态类型：直接调用 `std.iter.map/filter` 时元素类型来自输入迭代器；把这些函数作为一等值使用时，元素类型按 `Iterable[T]` 协议从输入推断，无法判定则按 `any` 渐进处理，映射结果类型来自回调返回值（`map` 返回 `generator[U]`，`filter` 返回 `generator[T]`）。自定义 struct/enum 提供 `iter(self): generator[T]` 即可满足 `Iterable[T]`，并可直接作为 `std.iter.*` 输入；`iter` 返回非 generator 时不满足协议。`for_each` 的回调必须是 callable，且接受 1 或 2 个参数；静态检查会拒绝已知非 callable 的值，`any` 值仍按渐进类型放行。`take/drop` 的第二参数必须是非负整数，`enumerate` 产出 `pair[int, T]`，`collect` 返回 `list[T]`。

容器提供显式惰性迭代器；它们返回 generator，不改变原容器的 eager 方法：

```text
import std;
std.list.iter(xs)          // generator[T]
std.dict.iter(d)           // generator[pair[K, V]]
std.dict.iter_keys(d)      // generator[K]
std.dict.iter_values(d)    // generator[V]
std.dict.iter_items(d)     // generator[pair[K, V]]
std.set.iter(s)
std.deque.iter(q)
std.heap.iter(h)
std.iter.elements("ab")    // char
std.iter.elements(bytes)   // byte
std.iter.elements(d)       // dict: generator[pair[K, V]]

std.iter.elements(xs)      // 通用元素迭代
std.iter.keys(d)
std.iter.values(d)
std.iter.items(d)
```

`iter()` 也支持 string、bytes、generator、pair、tuple；dict 的 `iter()` 产出
entry pair，string/bytes 产出 char/byte，generator 产出自身元素。pair/tuple 的
静态元素类型由各位置元素合并得到，例如 `(1, 2).iter()` 推断为 `generator[int]`。

`std.iter.keys` / `std.iter.values` / `std.iter.items` 只接受 dict，非 dict 参数会在
运行时报错；它们与 `iter_*` 版本一样返回惰性 generator，适合和 `std.iter.take` /
`map` / `filter` 组合。对应的 eager list 版本是 `std.dict.keys` /
`std.dict.values` / `std.dict.items`。`for` 直接消费这些 generator：

```text
import std;
for k in std.dict.iter_keys(d) { ... }
for (k, v) in std.dict.iter(d) { ... }
```

这些函数也可以作为内置容器值的方法调用：

```text
xs.length()
xs.iter()
d.keys()
d.iter_keys()
q.push_back(3)
```

方法调用等价于把接收者作为第一个参数传给对应的 `std.list` / `std.dict` /
`std.set` / `std.deque` / `std.heap` 函数。

### std.utils

```text
std.utils.range(length) -> list[int]
std.utils.range(start, length[, step]) -> list[int]
std.utils.die(message[, code]) -> null
```

- `range(start, length[, step])` 从 `start` 开始生成 `length` 个整数，步长为
  `step`（默认 1）；
- `die(message[, code])` 先 flush stdout，把 `message` 写到 stderr 并换行，
  然后以 `code`（默认 2，范围 `0..255`）请求退出进程；用于 CLI /
  benchmark 的致命错误路径，库代码通常应优先使用 `std.error` / `Result`。

## 4. I/O 与文件系统

### std.console

`std.console` 是 stdout / stdin 上的辅助 API，不属于 stream 抽象：

```text
std.console.write(value)                  // 原始输出，单个值，不追加换行
std.console.write_line(value)             // 原始输出，单个值，追加换行
std.console.print(value, ...)             // 格式化输出，不追加换行
std.console.print_line(value, ...)        // 格式化输出，追加换行
std.console.read_line()                   // 从 stdin 读一行，不打印提示词
std.console.input([prompt])               // 打印提示词后从 stdin 读一行
```

- `write` / `write_line` 只接受 0 或 1 个值，按值的显示形式输出，不进行
  `std.string.format` 格式串插值；需要格式化时使用 `print` / `print_line`；
- `print` / `print_line` 接受单个任意值，或多参数格式串与参数，格式规则与
  `std.string.format` 一致；`format` 是纯格式化助手，只由 `std.string.format`
  提供；
- `read_line()` 不打印提示词；`input([prompt])` 在读取前把提示词写到 stdout；
- 裸 `print` / `println` / `input` 是默认绑定，分别等价于
  `std.console.print` / `print_line` / `input`；
- 原 `std.io.print` / `println` / `format` / `input` 已删除，不保留兼容别名；
  builtin ID 不变，诊断文案保持原有 case。

`std.console.read_line()` 从 stdin 读取一行，返回字符串（不含末尾换行）。

```text
import std;
let name = std.console.input("Name: ");
if (name == null) {
  std.console.write_line("no input");
} else {
  std.console.write_line("hello " + name);
}
```

- `std.console.read_line()` 不打印提示词；`std.console.input(prompt)` 的
  `prompt` 必须是字符串，并会原样输出到 stdout；
- 空行返回空字符串 `""`；
- 读到 EOF 且没有剩余内容时返回 `null`；最后一行没有换行符时仍返回该行；
- `\r`（CRLF）会被去掉；
- 交互终端支持行编辑和退格，管道输入中的退格也会被过滤。

读取多个值：

```text
import std;

let parts = std.string.split(std.console.input("x y: "));
let x = int(parts[0]);
let y = int(parts[1]);
std.console.write_line(x + y);
```

### std.io 与流式读写

文件句柄、标准流（stdin / stdout / stderr）、TCP socket 和子进程 pipe
共用 `std.io` 流接口：

```text
import std;

let f = std.fs.open("data.bin", std.fs.OpenMode.Read);
defer std.io.close(f);

std.io.readable(f)        // true
std.io.writable(f)        // false
std.io.seekable(f)        // true

let first = std.io.read(f, 4096);     // bytes，EOF 时是 null
let rest = std.io.read_all(f, {"limit": 16 * 1024 * 1024});
std.io.eof(f)

std.io.seek(f, 0, {"whence": std.io.SeekWhence.Set});
std.io.tell(f)

let buffered = std.io.buffered(f, {"size": 8192});
std.bytes.to_string(std.io.read(buffered, 4096))
std.io.close(buffered)
```

socket 异步流：

```text
import std;
let s = std.net.tcp_connect("127.0.0.1", 8080);

await std.io.write_text_async(s, "hello", {"timeout_ms": 1000});

let data = await std.io.read_async(s, 4096, {"timeout_ms": 1000});
if (data == null) {
  std.console.write("closed");
} else {
  std.console.write(std.bytes.to_string(data));
}

std.io.close(s);
```

文件异步流：

```text
import std;
let f = std.fs.open("data.bin", std.fs.OpenMode.Read);

let first = await std.io.read_async(f, 4096);
let rest = await std.io.read_async(f, 4096);

std.io.close(f);
```

```text
import std;
let f = std.fs.open("out.bin", std.fs.OpenMode.WriteUpdate);

let n = await std.io.write_async(f, std.bytes.from_string("hello"));
std.io.close(f);
```

标准流异步（stdin 为管道或重定向文件时可用；TTY 抛
`io.async_unsupported`）：

```text
import std;

let line = await std.io.read_line_async(std.io.stdin, {"timeout_ms": 1000});
await std.io.write_text_async(std.io.stdout, "ok\n");
await std.io.write_text_async(std.io.stderr, "warn\n");
```

```text
import std;
std.io.read(stream, max_bytes, options = {})       → bytes / null
std.io.read_exact(stream, size, options = {})      → bytes
std.io.read_all(stream, options = {})              → bytes
std.io.read_line(stream, options = {})             → bytes / null
std.io.read_text(stream, max_bytes, options = {})  → string / null
std.io.read_line_text(stream, options = {})        → string / null
std.io.write(stream, data, options = {})           → int
std.io.write_all(stream, data, options = {})       → int
std.io.write_text(stream, text, options = {})      → int
std.io.flush(stream)
std.io.close(stream)                               → bool
std.io.eof(stream)                                 → bool
std.io.readable(stream)                            → bool
std.io.writable(stream)                            → bool
std.io.seekable(stream)                            → bool
std.io.seek(stream, offset, options = {})          → int
std.io.seek_whence(text)                           → SeekWhence
std.io.tell(stream)                                → int
std.io.copy(src, dst, options = {})                → int
std.io.buffered(stream, options = {})              → stream
std.io.read_async(stream, max_bytes, options = {})  → bytes / null
std.io.read_exact_async(stream, size, options = {}) → bytes
std.io.read_all_async(stream, options = {})         → bytes
std.io.read_line_async(stream, options = {})        → bytes / null
std.io.read_text_async(stream, max_bytes, options = {}) → string / null
std.io.read_line_text_async(stream, options = {})   → string / null
std.io.write_async(stream, data, options = {})      → int
std.io.write_all_async(stream, data, options = {})  → int
std.io.write_text_async(stream, text, options = {}) → int
std.io.copy_async(src, dst, options = {})           → int
std.io.flush_async(stream, options = {})            → null
std.io.close_async(stream, options = {})            → bool
```

可选 `options`：

| key | 默认值 | 含义 |
| --- | --- | --- |
| `timeout_ms` | `0` | 超时（毫秒） |
| `limit` | `16 MiB` / `4096` | `read_all` / `read_line` 上限；`copy` 为 `0`（不限） |
| `encoding` | `"utf-8"` | 文本读编码 |
| `errors` | `ErrorMode.Strict` | 编码错误策略 |
| `whence` | `SeekWhence.Set` | `seek` 基准位置 |
| `size` | `8192` | `buffered` 缓冲区大小 |

`errors` 使用 `std.encoding.ErrorMode`：

```text
std.encoding.ErrorMode.Strict
std.encoding.ErrorMode.Replace
std.encoding.ErrorMode.Ignore
```

`whence` 使用 `std.io.SeekWhence`：

```text
std.io.SeekWhence.Set
std.io.SeekWhence.Current
std.io.SeekWhence.End
```

配置里的动态字符串可以用 `std.io.seek_whence(text)` 和
`std.encoding.error_mode(text)` 转成 enum。

规则：

- `read` 最多读取 `max_bytes`；
- EOF 返回 `null`，不是空 `bytes`；
- `write` / `write_all` / `write_async` / `write_all_async` 的 `data` 必须是 `bytes`；文本使用 `write_text` / `write_text_async`；
- `write` 返回实际写入字节数，`write_all` 循环写满，写不满抛 `io.short_write`；
- `read_exact` 不足抛 `io.unexpected_eof`；编码错误抛 `encoding.error`；
- `close` 幂等，返回是否实际关闭；
- `read_all` 默认上限 16 MiB；
- `seek` / `tell` 只适用于可 seek 的流；
- `copy` 统一为源在前、目标在后；
- `buffered` 包装读缓冲和写缓冲，`close` 会先 flush；
- 每个阻塞读/写/复制/flush/close API 都有对应的 `*_async` 版本，接受同样的 `options`；
- `read_async` / `write_async` 返回实际读/写结果，文件、标准流、socket 和子进程 pipe 都支持；
- 文件、标准流和 socket 的异步 I/O 使用 libuv，不阻塞事件循环；
- 同一流同时只允许一个异步操作；异步未完成时同步 read/write/seek/tell/close 会报错；
- 标准流在 TTY 等不支持异步的平台上抛 `io.async_unsupported`，不静默退化为同步调用；
- `close(std.io.stdin)` / `close(std.io.stdout)` / `close(std.io.stderr)` 默认禁止，抛 `io.not_closable`；底层 `FILE*` 不关闭，`std.console.write` / `write_line` / `read_line` 不受影响；
- `write_async` 返回实际写入字节数，可能部分写入；
- buffered 流会代理底层流的异步读写；
- 文件、标准流和 socket 共用 `std.io`。

### std.fs 与路径 API

```text
std.fs.read_bytes(path, options = {})          → bytes
std.fs.read_text(path, options = {})           → string
std.fs.write_bytes(path, data, options = {})   → int
std.fs.write_text(path, text, options = {})    → int
std.fs.append_bytes(path, data, options = {})  → int
std.fs.append_text(path, text, options = {})   → int
std.fs.exists(path)                            → bool
std.fs.open(path, mode, options = {})          → file
std.fs.open_mode(text)                          → std.fs.OpenMode
std.fs.listdir(path, options = {})             → list[string]
std.fs.stat(path, options = {})                → dict
std.fs.mkdir(path, options = {})               → bool
std.fs.remove(path, options = {})              → bool
std.fs.rename(src, dst, options = {})          → null
std.fs.copy(src, dst, options = {})            → int
std.fs.cwd()                                   → string
std.fs.chdir(path)                             → null
std.fs.glob(pattern, options = {})             → list[string]
std.fs.which(name)                             → string / null
std.fs.mkdtemp(options = {})                   → string
std.fs.watch(path, options = {})               → watcher
watcher.events([timeout_ms])                   → list[dict]
watcher.events_async([timeout_ms])             → list[dict]
watcher.close()                                → bool
```

每个阻塞 API 都有对应的 `*_async` 版本，参数与同步版本一致，可选 `options` 支持
`timeout_ms`。`options` 还包含 `encoding` / `errors`（文本读写，`errors` 是
`std.encoding.ErrorMode`）、`follow_symlinks`
（`stat`）、`absolute` / `sorted`（`listdir`）、`recursive` / `exist_ok`（`mkdir`）、
`recursive` / `missing_ok`（`remove`）、`overwrite`（`rename` / `copy`）、
`recursive`（`copy` / `glob`）和 `prefix`（`mkdtemp`）。

`open` 的 `mode` 使用 `std.fs.OpenMode`：

```text
std.fs.OpenMode.Read          // r
std.fs.OpenMode.Write         // w
std.fs.OpenMode.Append        // a
std.fs.OpenMode.ReadUpdate    // r+
std.fs.OpenMode.WriteUpdate   // w+
std.fs.OpenMode.AppendUpdate  // a+
```

动态模式字符串通过 `std.fs.open_mode(text)` 转换。文件流始终是二进制，
文本通过 `std.io.read_text` / `std.io.write_text` 显式处理。旧名 `read_file` /
`write_file` / `append_file`、`std.fs.read` 等句柄操作、`temp_dir` 和 `remove_all`
均已移除；`std.fs.path_*` 也已移除，路径字符串操作请改用 `std.path.*`。

旧名迁移见 [`migration.md`](migration.md)。

`stat` 返回 `kind`（`std.fs.FileKind.File` / `Dir` / `Other`）、`size` 和 `mtime_ns`。
`which` 未找到时返回 `null`，`glob` 无匹配时返回空列表。
失败抛出结构化 error，公开 `kind` 包括 `fs.not_found`、`fs.already_exists`、
`fs.not_dir`、`fs.is_dir`、`fs.permission`、`fs.invalid_path`、`fs.invalid_mode`
和 `fs.invalid_option`。

`std.fs.watch` 使用 OS 原生事件后端（Windows `ReadDirectoryChangesW`、Linux
`inotify`、macOS `FSEvents`），不轮询。文件监听通过父目录过滤实现，因此
delete / rename 也能可靠上报。`options` 只接受 `recursive`（默认 `false`）、
`filter`（glob 字符串，默认 `null`）和 `timeout_ms`（默认 `5000`）。事件 dict
含 `type`（`std.fs.WatchEventType.Create` / `Modify` / `Delete` / `Rename` /
`Overflow`）、`path`、
可选的 `old_path`（rename）和 `is_dir`。内核队列溢出时只上报一条 `overflow`
事件，调用方应重新扫描目录恢复状态。`events()` 最多等待 `timeout_ms`，超时
返回空列表；`events_async()` 在 fiber 内挂起等待事件，返回事件列表，
不阻塞创建线程；`close()` 停止监听线程，
重复关闭返回 `true`。监听相关错误 `kind` 另有 `fs.watch_unsupported` 和
`fs.watch_error`。

## 5. 网络与服务

### 5.1 std.net

TCP：

```text
import std;

let s = std.net.tcp_connect("127.0.0.1", 8080);
std.net.tcp_send(s, "hello");
let data = std.net.tcp_recv(s, 4096);
std.console.write(std.bytes.to_string(data));
std.net.close(s);
```

网络函数支持可选超时和地址族：

```text
tcp_connect(host, port[, timeout_ms[, family]])        → tcp_socket
tcp_listen(host, port[, timeout_ms[, family[, options]]]) → tcp_listener
tcp_accept(listener[, timeout_ms])                      → tcp_socket
tcp_send(tcp, data[, timeout_ms])                       → int
tcp_recv(tcp, size[, timeout_ms])                       → bytes
resolve(host[, timeout_ms[, family]])                   → list[dict]
tcp_shutdown(tcp[, timeout_ms])                         → null
```

`timeout_ms` 为 `0` 或省略时不设置超时；正数表示一次调用的总超时时间，检查精度约 10ms。
`family` 使用 `std.net.AddressFamily`：

```text
std.net.AddressFamily.Any
std.net.AddressFamily.Ipv4
std.net.AddressFamily.Ipv6
```

`Any` 会使用解析结果中的第一个可绑定地址；需要同时监听 IPv4/IPv6 时应分别创建 listener。

`tcp_listen` 的 `options`：

```text
reuse_port  bool，默认 false
```

`reuse_port` 使用 `SO_REUSEPORT`，仅 Linux 与 FreeBSD 12+ 支持（需要 libuv 1.49+）；
其他平台传 `true` 会报错。多个 listener 绑定同一端口时，所有 listener
都必须启用 `reuse_port`。

地址查询：

```text
import std;
std.net.local_addr(socket)
std.net.tcp_peer_addr(tcp)
std.net.address_family("ipv4")   // -> std.net.AddressFamily.Ipv4
```

`address_family` 接受 `"any"` / `"ipv4"` / `"ipv6"`，用于把配置字符串转成
`AddressFamily`。

返回：

```text
{address: "127.0.0.1", port: 8080, family: std.net.AddressFamily.Ipv4}
```

`local_addr` 接受 `socket` 能力类型：`tcp_socket`、`tcp_listener` 和 `udp_socket`
都可以查询。`tcp_peer_addr` / `tcp_shutdown` 只适用于 `tcp_socket`。
`tcp_listen("127.0.0.1", 0)` 后可以用 `local_addr` 获取实际监听端口。

`tcp_listen` / `tcp_listen_async` 的 `options` 支持 `{"reuse_port": true}`（Linux / FreeBSD）。

异步网络：

```text
import std;
let tcp = await std.net.tcp_connect_async("127.0.0.1", 8080, 1000);
```

异步函数：

```text
tcp_connect_async(host, port[, timeout_ms[, family]])       → tcp_socket
tcp_listen_async(host, port[, timeout_ms[, family[, options]]]) → tcp_listener
tcp_accept_async(listener[, timeout_ms])                    → tcp_socket
tcp_send_async(tcp, data[, timeout_ms])                     → int
tcp_recv_async(tcp, size[, timeout_ms])                     → bytes
resolve_async(host[, timeout_ms[, family]])                 → list[dict]
tcp_shutdown_async(tcp[, timeout_ms])                       → null
```

- `*_async` 的返回值分别是 `tcp_socket`、`tcp_listener`、`tcp_socket`、发送字节数、`bytes`、地址 list 或 `null`；
- `timeout_ms` 是异步操作自身的超时，不是等待 `launch` task 的超时；
- `launch std.net.*_async(...)` 得到的 task 可 `cancel`，会取消底层网络操作；
- 可以 `launch` 多个异步调用，再用 `std.task.wait_all` 并发等待；
- `std.net.close` 仍是同步操作，接受任意 `socket` 能力句柄；
- `*_async` 是普通函数，必须通过 `launch` / `await` 调用；在 fiber 内挂起当前 fiber，
  在 fiber 外调用抛 `async.requires_fiber`。
- 编译器对直接调用已知且返回 task 的 `std.*_async` builtin 的 `await` / `launch`
  使用内部 raw task fast path，不再额外创建 outer fiber/task。该优化只影响直接
  builtin 调用；包装函数、一等函数值和后置表达式链仍按普通 `launch` 执行。
  `std.ffi.call_async` 因底层直接返回值而不是 task，仍走普通 `launch` 包装。
  脚本可见语义不变。

UDP（libuv 基础能力）：

```text
import std;

let udp = std.net.udp_bind("127.0.0.1", 9000);
std.net.udp_sendto(udp, "ping", "127.0.0.1", 9001);
let packet = std.net.udp_recvfrom(udp, 4096, 1000);
std.console.write(std.bytes.to_string(packet["data"]));
std.net.close(udp);
```

同步 API：

```text
udp_open([family])                                       → udp_socket
udp_bind(host, port[, timeout_ms[, family[, options]]])  → udp_socket
udp_sendto(udp, data, host, port[, timeout_ms[, family]]) → int
udp_recvfrom(udp, size[, timeout_ms])                    → dict
udp_set_broadcast(udp, bool)                             → null
udp_set_multicast_loop(udp, bool)                        → null
udp_set_ttl(udp, ttl)                                    → null
udp_set_multicast_ttl(udp, ttl)                          → null
udp_set_membership(udp, multicast, interface, mode)      → null
```

- `udp_open` 创建未绑定 socket，首次 `udp_sendto` 时由系统自动绑定；`family`
  使用 `std.net.AddressFamily`。
- `udp_bind` 的 `options` 支持 `{"reuseaddr": true}`，对应 libuv
  `UV_UDP_REUSEADDR`；libuv 没有 UDP `REUSEPORT`。
- `udp_recvfrom` 返回 `{data: bytes, address: string, port: int, family: std.net.AddressFamily}`；
  数据报在 socket 上排队，未取走的数据不会被丢弃。默认 `timeout_ms=0`
  表示无限等待。
- `udp_set_membership` 的 `mode` 为 `std.net.MulticastAction.Join` 或
  `std.net.MulticastAction.Leave`；`interface` 传空字符串表示系统默认接口。
- `udp_socket` 是独立具体类型，只有 `udp_*` API 接受它。它属于 `socket`
  能力类型，可用 `close` / `local_addr`，但不是 `stream`，不能用 `std.io`
  读写，也不接受 `tcp_*` API。

异步 UDP：

```text
udp_bind_async(host, port[, timeout_ms[, family[, options]]])   → udp_socket
udp_sendto_async(udp, data, host, port[, timeout_ms[, family]]) → int
udp_recvfrom_async(udp, size[, timeout_ms])                     → dict
```

语义与 TCP `*_async` 一致；同一 socket 同时只允许一个 `udp_recvfrom_async`。

连接跟踪：

```text
connection_registry() -> registry
registry.add(connection)
registry.remove(connection) -> bool
registry.contains(connection) -> bool
registry.size() -> int
registry.close_all() -> int
```

- registry 持有连接引用，并把它们作为 GC 子节点；
- `close_all()` 关闭当前所有连接并返回数量，之后 registry 可继续使用；
- registry 销毁时也会关闭仍被跟踪的连接；
- 适合自定义 server 在 drain 超时后统一关闭连接；
- `remove` 只移除跟踪，不关闭连接。

#### `std.net` 破坏性迁移表

本次重构删除所有旧名，不保留别名：

| 旧名 / 旧语义 | 新名 / 新语义 |
| --- | --- |
| `socket` 表示 TCP 已连接 socket | `tcp_socket` |
| `listener` 等价于 `tcp_listener` | `tcp_listener` 为具体类型，`listener` 为能力类型 |
| `accept` / `accept_task` | `tcp_accept` / `tcp_accept_async` |
| `send` / `send_task` | `tcp_send` / `tcp_send_async` |
| `recv` / `recv_task` | `tcp_recv` / `tcp_recv_async` |
| `shutdown` / `shutdown_task` | `tcp_shutdown` / `tcp_shutdown_async` |
| `peer_addr` | `tcp_peer_addr` |
| `sendto` / `sendto_task` | `udp_sendto` / `udp_sendto_async` |
| `recvfrom` / `recvfrom_task` | `udp_recvfrom` / `udp_recvfrom_async` |
| `local_addr(socket | udp_socket)` | `local_addr(socket)` 接受 `socket` 能力类型 |

`close`、`local_addr`、`resolve` 名字不变；异步版本是 `resolve_async`。`socket` 现在是
`tcp_socket`、`tcp_listener`、`udp_socket` 的共同能力类型；`stream` 仍只表示
流式读写句柄，`udp_socket` 不属于 `stream`。

### 5.2 HTTP 与 WebSocket

统一 HTTP 客户端：

```text
import std;

let r = std.http.get("http://127.0.0.1:8080/api");

r["status"]                         // 200
r["headers"]["content-type"]        // text/plain
std.bytes.to_string(r["body"])
```

带 headers 和 timeout：

```text
import std;
let r = std.http.get("http://127.0.0.1:8080/api", {
  "headers": {"Accept": "application/json"},
  "timeout_ms": 1000
});
```

POST：

```text
import std;
let r = std.http.post("http://127.0.0.1:8080/items", "hello", {
  "headers": {"Content-Type": "text/plain"},
  "timeout_ms": 1000
});
```

自定义方法：

```text
import std;
let r = std.http.request("DELETE", "http://127.0.0.1:8080/items/1", {
  "timeout_ms": 1000
});
```

async 客户端：

```text
import std;
let r = await std.http.get_async("http://127.0.0.1:8080/api");
let r2 = await std.http.post_async("http://127.0.0.1:8080/items", "hello");
await std.http.request_async("DELETE", "http://127.0.0.1:8080/items/1");
```

`*_async` 返回响应 dict；用 `await` 在 fiber 中等待，`launch` 后得到的 task 可用 `std.task.catch` 或 `cancel`。

HTTPS 同步客户端：

```text
import std;
let r = std.http.get("https://example.com/", {
  "tls": {
    "ca_path": "/etc/ssl/certs/ca-certificates.crt",
    "cert_path": "client-cert.pem",
    "key_path": "client-key.pem"
  }
});
```

`cert_path` / `key_path` 用于 mTLS；同步和 task-returning 客户端都会透传。

HTTPS 同步服务端：

```text
import std;
let s = std.http.listen_tls("127.0.0.1", 8443, "cert.pem", "key.pem");
let req = std.http.accept(s, 5000);
std.http.respond(req, 200, {"Content-Type": "text/plain"}, "secure");
std.http.close(s);
```

mTLS 服务端可以在 `listen_tls` 的第 6 个参数传入选项：

```text
import std;
let s = std.http.listen_tls("127.0.0.1", 8443, "cert.pem", "key.pem", 0, {
  "client_ca_path": "ca.pem",
  "client_auth": std.tls.ClientAuth.Required
});
```

`std.server` 的 `tls` 配置会沿用服务端
`client_ca_path` / `client_auth`。

SNI 多证书通过 `certs` 选项传入，形状与 `std.tls.server` 相同：

```text
import std;
let s = std.http.listen_tls("127.0.0.1", 8443, "default.pem", "default-key.pem", 0, {
  "certs": [
    {"server_name": "api.example.com", "cert_path": "api.pem",
     "key_path": "api-key.pem"},
    {"server_name": "*.example.com", "cert_path": "wild.pem",
     "key_path": "wild-key.pem"}
  ]
});
```

`certs` 与证书轮换、mTLS、ALPN 以及统一服务端的 `reuse_port` 策略
组合生效。

HTTP/1.1 服务端：

```text
import std;
let s = std.http.listen("127.0.0.1", 8080);

let req = std.http.accept(s, 5000);

std.http.respond(req, 200, {
  "Content-Type": "text/plain"
}, "hello " + req["path"]);

std.http.close(s);
```

async 服务端：

```text
import std;
let s = std.http.listen("127.0.0.1", 8080);

let req = await std.http.accept_async(s, 5000);

await std.http.respond_async(req, 200, {
  "Content-Type": "text/plain"
}, "hello " + req["path"]);

std.http.close(s);
```

HTTP/2 低层服务端（可选构建）：

```text
std.http.h2_session(stream, handler[, options]) -> int
```

- `stream` 必须是已经建立的 HTTP/2 字节流：TLS ALPN `h2` 或 h2c prior knowledge；
- 函数接管并关闭该 stream，返回本次连接处理的请求数；
- `handler` 与统一 server 的 HTTP/2 handler 相同，接收 request dict；
- stream 多路复用、flow control、GOAWAY 由 `h2_session` 内部处理；
- 该入口只在启用 HTTP/2 的构建中存在。

```ski
import std;

let listener = std.net.tcp_listen("127.0.0.1", 9000);
let conn = std.net.tcp_accept(listener, 5000);
let served = std.http.h2_session(conn, func(req) {
  return {"status": 200, "body": "h2:" + req["path"]};
}, {"max_requests": 1});
```

`options`：

```text
max_requests
max_per_connection
idle_timeout_ms
handler_timeout_ms
max_body_bytes
max_concurrent_streams
stream_request_body
on_request_body
```

协议升级（Upgrade）：

客户端：

```text
import std;
let r = std.http.get(url, {
  "upgrade": true,
  "headers": {"Upgrade": "websocket"}
});

if (r["upgraded"]) {
  std.io.write_text(r["socket"], "hello");
  std.bytes.to_string(std.io.read(r["socket"], 4096));
  std.io.close(r["socket"]);
}
```

服务端：

```text
import std;
let req = std.http.accept(s, 5000);
let stream = std.http.upgrade(req, {"X-Test": "yes"});

std.io.write_text(stream, "hello");
std.bytes.to_string(std.io.read(stream, 4096));
std.io.close(stream);
```

- `upgrade: true` 时客户端使用独立连接，不进入 keep-alive 连接池；
- 服务端返回 `101` 时，响应 dict 包含 `"upgraded": true` 和 `"socket"`；
- `std.http.upgrade(request[, headers])` 发送 `101 Switching Protocols` 并返回原始 stream；
- 升级后的读写使用 `std.io`；
- `upgrade` 只适用于 HTTP/1.1；`protocol: std.http.Protocol.Http2` 时显式报错，HTTP/2 extended CONNECT 尚未实现。

WebSocket：

```text
import std;
std.websocket.connect(url[, options])          → ws
std.websocket.connect_async(url[, options])    → ws
std.websocket.accept(request)                  → ws
std.websocket.send(ws, data[, timeout_ms])     → bool
std.websocket.send_async(ws, data[, timeout_ms]) → bool
std.websocket.receive(ws[, timeout_ms])        → message
std.websocket.receive_async(ws[, timeout_ms])  → message
std.websocket.ping(ws[, data])                 → bool
std.websocket.close(ws[, code[, reason]])      → bool
```

客户端：

```text
import std;
let ws = std.websocket.connect("ws://127.0.0.1:8080/");

std.websocket.send(ws, "hello");

let msg = std.websocket.receive(ws);
std.console.write(msg["type"] + ": " + msg["data"]);

std.websocket.close(ws);
```

服务端（统一 server 的 fiber 模型或 `reuse_port` 策略）：

```text
import std;
let req = std.http.accept(s, 5000);
let ws = std.websocket.accept(req);

let msg = std.websocket.receive(ws);
std.websocket.send(ws, "echo:" + msg["data"]);
std.websocket.close(ws);
```

在统一 server 的 handler 中，升级后应返回
`{"status": 101}`；服务器不会再写普通 HTTP 响应，并在 handler 返回时关闭连接。

消息 dict：

```text
text   → {"type": std.websocket.MessageType.Text, "data": string}
binary → {"type": std.websocket.MessageType.Binary, "data": bytes}
pong   → {"type": std.websocket.MessageType.Pong, "data": bytes}
close  → {"type": std.websocket.MessageType.Close, "code": int, "reason": string}
```

规则：

- 支持 `ws://` 和 `wss://`；
- 客户端发出的帧自动 masking，服务端发出的帧不 masking；
- 自动回复 ping；
- 支持分片消息重组；
- 单条消息默认上限 16 MiB；
- `send` 对 string 使用 text 帧，对 bytes 使用 binary 帧；
- `close` 发送 close 帧并关闭底层 stream；
- 目前只支持 HTTP/1.1 WebSocket 握手，不支持 HTTP/2 extended CONNECT。

统一 server 模型：

```text
std.server.new(config) → HttpServer      // 推荐入口，protocol 是字符串
std.http.server(config) → HttpServer     // 内置 HTTP 入口，protocol 是 std.http.Protocol
```

服务端先选模型，再选策略，最后选协议：

```text
model     std.server.Model.Fiber / Threads / Processes   // 默认 Fiber
strategy  std.server.Strategy.Auto / Dispatch / ReusePort // 默认 Auto
protocol  "auto" / "http1" / "http2" / 自定义协议名        // 默认 "auto"
```

`std.server.new` 的 `protocol` 保持字符串，以支持 `register_protocol` 的
自定义协议；`std.http.server` 只承载内置 HTTP，使用
`std.http.Protocol.Auto` / `Http1` / `Http2`。

- `model` 决定 handler 在哪里执行：`Fiber` 在当前事件循环中用 `handler` 函数，
  `Threads` / `Processes` 使用 `entry` 指定的 worker 脚本；
- `strategy: std.server.Strategy.Auto` 在支持 `reuse_port` 的平台为
  `Threads` / `Processes` 解析为 `ReusePort`，其他平台解析为 `Dispatch`；
  `Fiber` 始终为 `Dispatch`，显式请求 `ReusePort` 会报错；
- `protocol: "auto"` 在 TLS 上通过 ALPN 协商 `h2` / `http/1.1`，明文探测
  h2c preface 并在失败时回退到 HTTP/1.1；`"http1"` 强制 HTTP/1.1；
  `"http2"` 强制 HTTP/2，要求 `model: std.server.Model.Fiber` 或
  `strategy: std.server.Strategy.ReusePort`。`protocol` 还接受
  `register_protocol` 注册的自定义协议名，因此保持字符串。

完整配置形状：

```text
{
  "model": std.server.Model.Fiber,
  "strategy": std.server.Strategy.Auto,
  "protocol": "auto",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "socket": listener,
  "handler": func(req) {...},
  "entry": {"script": "worker.ski", "func": "handle"},
  "workers": 4,
  "tls": {
    "cert_path": "cert.pem",
    "key_path": "key.pem",
    "client_ca_path": "...",    // 可选
    "client_auth": std.tls.ClientAuth.Required,  // 可选
    "alpn": ["h2", "http/1.1"], // 可选
    "certs": [...]              // 可选，SNI
  },
  "limits": {
    "max_requests", "max_per_connection", "idle_timeout_ms",
    "max_connections", "max_header_bytes", "max_headers", "max_body_bytes",
    "handler_timeout_ms", "worker_timeout_ms", "h2_max_concurrent_streams",
    "stream_request_body", "on_request_body"
  },
  "require": ["http2", "stream_request_body"],
  "on_unsupported": std.server.UnsupportedPolicy.Error,
  "options": {...}
}
```

配置字符串通过 `server.model("fiber" / "threads" / "processes")`、
`server.strategy("auto" / "dispatch" / "reuse_port")` 和
`server.unsupported_policy("error" / "warn" / "501")` 转换；
`server.model_name` / `strategy_name` / `unsupported_policy_name` 返回字符串。

`listen` 也可以用现成的低层 listener dict 代替：`"socket": existing_server`
（也接受 `"listener"`）。`fiber` 模型用 `"handler": func(req) {...}`；
`threads` / `processes` 模型用 `entry.script` 导出的 `handle(req)`（函数名可用
`entry.func` 覆盖），`workers` 指定池大小。示例：

```ski
import std;

let srv = std.server.new({
  "model": std.server.Model.Threads,
  "strategy": std.server.Strategy.Dispatch,
  "protocol": "auto",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "entry": {"script": "worker.ski", "func": "handle"},
  "workers": 4,
  "limits": {"max_requests": 0}
});

srv.serve();
```

`fiber` 模型可以直接内联 handler：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "protocol": "http2",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) {
    return {"status": 200, "body": "hello " + req["path"]};
  }
});
srv.start();
```

`limits` 的默认值与含义：`max_requests` 默认 0（不限制），
`max_per_connection` 默认 100（0 表示不限制），`idle_timeout_ms` 默认 0
（不设空闲超时），`max_connections` 默认 0（不限制），
`max_header_bytes` 默认 64 KiB，`max_headers` 默认 100，
`max_body_bytes` 默认 16 MiB，`handler_timeout_ms` 默认 0（task handler
超时返回 JSON 504，同步 CPU-bound handler 无法安全抢占），
`worker_timeout_ms` 默认 30000（0 表示不超时），
`h2_max_concurrent_streams` 默认 16；
`stream_request_body: true` 让 handler 通过 `std.http.read_body(req)` 逐块拉取
请求 body，`on_request_body: func(chunk) {...}` 逐块回调，两者不能同时设置。
达到请求/连接上限或空闲超时后发送 `Connection: close` 并关闭连接。

`require` 列出必需能力，缺失时按 `on_unsupported` 处理：`"error"`（默认）
启动失败并抛 `error(kind="http.unsupported")`，`"warn"` 输出警告后继续，
`"501"` 启动成功但相关请求返回 501。`options` 可透传 `queue` /
`restart_limit` / `worker_vm` / `shared_state_path` 等池参数。

方法：`start()` 启动但不等待；`serve()` 等于 `start()` + `join()`；
`join([timeout_ms])` 等待结束并返回已处理请求数；`stop()` 请求停止；
`shutdown([timeout_ms])` 优雅关闭；`stats()` / `capabilities()` 返回字典。
字段：`model`（`std.server.Model`）/ `strategy`（`std.server.Strategy`）/
`protocol` / `served` / `started` / `listener` / `config`。

协议是模型下面的一层：

| `protocol` | 行为 |
|---|---|
| `auto` | TLS 用 ALPN 协商 `h2` / `http/1.1`；明文探测 h2c preface，失败回退 HTTP/1.1 |
| `http1` | 强制 HTTP/1.1 |
| `http2` | 强制 HTTP/2；要求 `model: std.server.Model.Fiber` 或 `strategy: std.server.Strategy.ReusePort` |

能力由 `model` + `strategy` + `protocol` 共同决定：

| model + strategy | HTTP/1.1 | HTTP/2 | 流式 | WebSocket | SSE |
|---|---:|---:|---:|---:|---:|
| `fiber` | 是 | 是 | 是 | 是 | 是 |
| `threads` + `dispatch` | 是 | 否 | 否 | 否 | 否 |
| `threads` + `reuse_port` | 是 | 是 | 是 | 是 | 是 |
| `processes` + `dispatch` | 是 | 否 | 否 | 否 | 否 |
| `processes` + `reuse_port` | 是 | 是 | 是 | 是 | 是 |

`fiber` 固定使用 `dispatch`；`strategy` 只影响 `threads` / `processes` 的
部署方式。

平台建议：Linux/FreeBSD 用 `processes` + `reuse_port` + `auto`；Windows 用
`threads` + `dispatch` + `http1`；macOS 用 `threads` + `dispatch` + `auto`。
可运行示例见 [`examples/http/README.md`](../examples/http/README.md)。

`std.server.new(config)` 是惰性的：构造时只创建并配置 listener，不会立即接受
请求。除 `serve()` / `join()` 会隐式启动外，必须显式调用 `start()` 才会开始
服务。构造后立即可用 `listener` / `model` / `strategy` / `protocol` /
`capabilities()` 以及启动前的 `stats()`；`model` / `strategy` 返回
`std.server.Model` / `std.server.Strategy`。池内 worker 的统计指标只在
`start()` 之后才会出现在 `stats()` 中。

请求处理语义：

- handler 接收 request dict，必须返回 response dict；
- handler 可以是普通函数或返回 task 的函数；handler 等待期间其他连接可以
  继续处理（task handler 支持跨连接/跨 stream 并发）；
- 同一个连接可以处理多个请求（keep-alive）；`std.http.accept` /
  `respond` 这类低层接口仍是一次连接一个请求；
- 每个客户端连接（以及 HTTP/2 stream）在独立 fiber 中处理；
- `limits.max_requests` / `limits.max_per_connection` /
  `limits.idle_timeout_ms` 控制何时发送 `Connection: close` 并关闭连接；
- `join()` / `shutdown()` 返回已处理请求数。

`model: std.server.Model.Processes` 的行为：

- `strategy: std.server.Strategy.Dispatch`：accept、TLS、keep-alive 由主进程处理，每个请求通过
  内部 bootstrap + hybrid IPC 发给进程 worker；
- `strategy: std.server.Strategy.ReusePort`：父进程创建 POSIX 共享内存并启动多个子进程，每个
  子进程独立 bind + listen + accept，并在本地执行 `handle(req)`；
  `max_requests` / `served` / `max_connections` 通过共享 mmap atomic 跨进程
  精确计数；
- 当前仅 Linux/FreeBSD 支持进程 `reuse_port`；其他平台显式请求会报错；
- `entry.script` 导出的 `handle(req)`（函数名由 `entry.func` 指定）返回
  `{status, headers, body}`，`status` 必须在 `100..999`，否则按 502 处理；
  worker 错误返回 502、超时返回 504、不可用返回 503、unsupported 返回 501；
- request dict 包含
  `method/path/headers/body/http_major/http_minor/keep_alive/remote_addr/remote_port`，
  `reuse_port` 额外包含 `worker_id`；
- worker 调用使用异步等待，多个连接可以并发占用不同 worker；
- `body_stream` 在进程 dispatch 下返回 501；`stream_request_body` 仅
  `reuse_port` 支持，dispatch 下 capability 为 false，请求返回 501；
- `reuse_port` + TLS 支持 HTTP/2 ALPN，明文 `reuse_port` 支持 h2c prior
  knowledge；`reuse_port` 支持 WebSocket upgrade 与 SSE，dispatch 下返回 501；
- `join([timeout_ms])` 等待所有 worker 结束并返回已处理请求数；超时抛
  `HttpServer.join timed out`，可 `stop()` 后重试；
- `shutdown([timeout_ms])` 先优雅停止，超时后强制关闭：dispatch 终止 worker
  进程并关闭活动连接，reuse_port 直接终止子进程；完成后返回已处理请求数。

```ski
import std;

let srv = std.server.new({
  "model": std.server.Model.Processes,
  "workers": 4,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "entry": {"script": "worker.ski", "func": "handle"},
  "limits": {"max_requests": 1000}
});
srv.start();
std.console.write(std.server.strategy_name(srv.strategy));
std.console.write(srv.capabilities()["http1"]);
let served = srv.join();
```

`model: std.server.Model.Threads` 的行为：

- `strategy: std.server.Strategy.Dispatch`：accept、TLS、HTTP/1.1 解析和 keep-alive 在主线程
  event loop 中完成，每个请求通过线程池派发到 worker；
- `strategy: std.server.Strategy.ReusePort`：每个 worker 线程独立 bind + listen + accept +
  TLS + HTTP 解析，并在本地执行 `handle(req)`；
- `reuse_port` 仅 Linux/FreeBSD/DragonFly/Solaris/AIX 支持；其他平台显式
  请求会报错；`max_requests` 使用共享原子计数，超过上限的请求返回 503，
  `max_connections` 按所有 worker 的活跃连接全局限制；
- `reuse_port` + TLS 时通过 ALPN 同时支持 `h2` 和 `http/1.1`，明文
  reuse_port 通过 h2c prior knowledge 检测协议，同时保留 HTTP/1.1；
- `reuse_port` 支持 `stream_request_body`，worker 直接调用
  `std.http.read_body(req)`，不跨线程传输 body；`dispatch` 不支持，
  启动时报错；
- request dict 包含
  `method/path/headers/body/http_major/http_minor/keep_alive/remote_addr/remote_port`，
  不包含 `socket`；reuse_port 的 request dict 额外包含 `worker_id`；
- worker 返回值必须是 `{status, headers, body}`；dispatch 下 worker 崩溃
  返回 502，worker 超时返回 504，worker 全部退出返回 503；
- `join([timeout_ms])` 等待服务结束并返回已处理请求数；超时抛
  `HttpServer.join timed out`，可 `stop()` 后重试；
- `shutdown([timeout_ms])` 先优雅停止，超时后关闭活动连接并设置强制停止
  标记；线程内正在执行的 handler 不能被抢占，若仍无法退出则抛
  `HttpServer.shutdown timed out`；
- `stats()` 报告池状态，`capabilities()` 报告 `http1` / `http2` /
  `stream_request_body` / `reuse_port` / `strategies` / `platform`；
  `model`、`strategy` 和 `strategies` 使用 `std.server.Model` /
  `std.server.Strategy`；worker 级统计需先调用 `start()`；
- `require` 在启动时检查能力，缺失时按 `on_unsupported` 处理；
- `reuse_port` 支持 WebSocket upgrade（handler 内通过
  `std.websocket.accept(req)` 完成升级并收发，随后返回 `{"status": 101}`）
  与 SSE；dispatch 下返回 501；
- `max_requests` 达到后停止 accept，连接任务排空后退出。

worker 脚本导出 `handle(req)`，返回 response dict：

```ski
func handle(req) {
    return {
        "status": 200,
        "headers": {"Content-Type": "text/plain"},
        "body": "hello " + req["path"]
    };
}
```

`options` 中与池相关的项包括 `queue`（默认 1024 或 `"unbounded"`）、
`restart_limit`（默认 0）、`worker_vm`（默认 false；启用后 VM/JIT，已验证
并发 stress/TSAN）和 `shared_state_path`。

```ski
import std;

let srv = std.server.new({
  "model": std.server.Model.Threads,
  "workers": 4,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "entry": {"script": "worker.ski", "func": "handle"},
  "limits": {"max_requests": 1000}
});
srv.start();
std.console.write(std.server.strategy_name(srv.strategy));
std.console.write(srv.capabilities()["http1"]);
let served = srv.join();
```

能力矩阵：

| 能力 | dispatch | reuse_port |
|---|---|---|
| HTTP/1.1 | 是 | 是 |
| HTTP/2 | 否 | TLS ALPN `h2` / 明文 h2c prior knowledge |
| TLS | 是 | 是 |
| keep-alive | 是 | 是 |
| `stream_request_body` | 否（capability false，请求 501；`require` 启动失败） | 是 |
| `stream_response` | 否 | 是 |
| WebSocket | 否（501） | 是（handler 内完成） |
| SSE | 否（501） | 是 |
| raw socket | 否 | 否 |
| `max_requests` | 单线程 | 全局 atomic |

平台支持：

- `reuse_port` 由 libuv `UV_TCP_REUSEPORT` 提供，支持 Linux / FreeBSD /
  DragonFly / Solaris / AIX；
- Windows、macOS 不支持 `reuse_port`：显式请求该模式时报
  `reuse_port is not supported on this platform`；`strategy: std.server.Strategy.Auto` 是推荐
  值，在这类平台解析为 `dispatch`，不报错；
- `stream_request_body` 仅在 `reuse_port` 下可用；dispatch 下
  capability 为 false，请求返回 501，`require` 含该能力时启动失败；
- Windows / macOS 可以使用 `model: std.server.Model.Processes` + `strategy: std.server.Strategy.Dispatch` 做
  进程隔离，也可以使用 `model: std.server.Model.Threads` + `strategy: std.server.Strategy.Dispatch` 或
  `model: std.server.Model.Fiber`；`dispatch` 不支持 `stream_request_body` / WebSocket /
  SSE。平台名可通过 `std.sys.os_info()["reuse_port"]` 判断。

统一模型下仍然是五种运行组合，但都由 `std.server` 表达：

| 模型 + 策略 | 写法 | 平台 |
|---|---|---|
| fiber | `model: std.server.Model.Fiber` | 所有平台，轻量服务 |
| 线程池 + dispatch | `model: std.server.Model.Threads, strategy: std.server.Strategy.Dispatch` | 所有平台 |
| 线程池 + reuse_port | `model: std.server.Model.Threads, strategy: std.server.Strategy.ReusePort` | 仅支持 reuse_port 的平台 |
| 进程池 + dispatch | `model: std.server.Model.Processes, strategy: std.server.Strategy.Dispatch` | 所有平台（能力受限） |
| 进程池 + reuse_port | `model: std.server.Model.Processes, strategy: std.server.Strategy.ReusePort` | 仅支持 reuse_port 的平台 |

推荐（只是推荐，不强制）：

- 支持 `reuse_port` 的平台优先进程池 + `reuse_port`：worker 独立
  bind/accept，`max_requests` / `max_connections` 通过共享 atomic 全局计数，
  进程隔离更好；
- 不支持的平台用线程池 + `dispatch` 或 `model: std.server.Model.Fiber`：没有 `reuse_port`，
  线程池比进程 `dispatch` 少一层 IPC；
- `strategy: std.server.Strategy.Auto` 按上述规则解析，是推荐值的便捷写法；平台名可用
  `std.sys.os_info()["reuse_port"]` 判断。可运行示例见
  [`examples/http/README.md`](../examples/http/README.md)。

`require` 示例：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Threads,
  "workers": 4,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "entry": {"script": "worker.ski", "func": "handle"},
  "strategy": std.server.Strategy.ReusePort,
  "require": ["http2", "stream_request_body"]
});
srv.start();
```

优雅关闭（SIGTERM drain）：

运行时收到 `SIGTERM` 后进入 drain 状态，用于容器/滚动更新时的关机：

- 立即停止 accept 并关闭监听 socket，不再接受新连接；
- 已在执行的请求继续运行并正常返回，keep-alive 连接在空闲后关闭；
- HTTP/2 连接发送 GOAWAY，等待已接受的 stream 完成；
- 超过 drain 截止时间后强制关闭仍有活动的连接并取消对应 task；
- `model: std.server.Model.Processes` 会把 `SIGTERM` 转发给 worker 进程，并按同一截止时间
  优雅退出；到期后强制终止剩余子进程；
- drain 完成属于正常关机，进程退出码为 `0`；`Ctrl-C`（`SIGINT`）仍然是
  中断语义，不会等待请求完成。

截止时间由环境变量 `SKI_DRAIN_TIMEOUT_MS` 控制，单位为毫秒，默认
`20000`；设为 `0` 表示不设截止时间（只等待在途请求自然结束）：

```text
SKI_DRAIN_TIMEOUT_MS=15000 ./server
```

`std.server` 的各种模型都会遵守该行为；显式调用 `join` / `shutdown`
时，drain 截止时间会作为默认超时使用。`--watch` 仅是开发期的进程级重启工具，生产部署请使用
平台滚动更新 + 运行时 SIGTERM drain；watcher 自身收到 `SIGTERM` 时会先
停止子进程再退出。

对 Ski 子进程，POSIX 上 `std.process.kill(p)` 默认发送的 `SIGTERM`
同样表示 drain 而不是立即终止；需要强制结束请使用
`std.process.kill(p, 9)`。Windows 上信号不可捕获，见下面的平台差异。

平台差异：

- POSIX（Linux/BSD 等）用 `SIGTERM` 触发 drain；`SIGINT` 仍然是中断；
- Windows 没有可捕获的 `SIGTERM`，drain 由控制台 `CTRL_CLOSE` /
  `CTRL_SHUTDOWN` / `CTRL_LOGOFF` 事件触发，控制台 handler 会在返回前
  有界等待 drain 完成（关闭窗口最多等待 5 秒）；`Ctrl-C` / `CTRL_BREAK`
  仍然是中断；`taskkill`、任务管理器结束进程不会触发 drain；以 Windows
  服务方式运行时未注册 SCM stop handler，`SERVICE_CONTROL_STOP` 也不会
  触发 drain；
- Windows 上 `uv_process_kill` 等价于 `TerminateProcess`，因此
  `std.process.kill(p)` 总是立即终止，信号编号不影响结果；
  `model: std.server.Model.Processes` 的 `dispatch` 策略不依赖信号，而是关闭 worker 的
  stdin，让 worker 完成当前请求后自然退出；
- `reuse_port` 仅 Linux/BSD 支持；Windows / macOS 上 `strategy: std.server.Strategy.Auto`
  解析为 `dispatch`（显式请求 `reuse_port` 报错），因此不提供
  `stream_response` / `stream_request_body` / WebSocket 等仅 `reuse_port`
  支持的能力。

Kubernetes 部署要点：

- `terminationGracePeriodSeconds` 要大于 drain 截止时间，例如
  `SKI_DRAIN_TIMEOUT_MS=15000` 配 `terminationGracePeriodSeconds: 30`；
- 用 `preStop` 留出负载均衡摘除时间，例如 `preStop: sleep 5`；
- readiness 探针直接用统一 server 实现即可，例如用
  `std.server.new({"model": std.server.Model.Fiber, "handler": healthz})` 创建服务并调用
  `srv.start()` 暴露 `/healthz`，在 drain 开始后返回失败以尽快摘除流量；
- 容器内 Ski 可能作为 PID 1 运行；运行时会安装 `SIGTERM` handler，
  因此不会因为 PID 1 的特殊信号语义而忽略关机请求。

```yaml
terminationGracePeriodSeconds: 30
lifecycle:
  preStop:
    exec:
      command: ["sh", "-c", "sleep 5"]
```

流式 body：

```text
import std;
func parts() {
  yield "hello";
  yield " ";
  yield "world";
}

let sent = std.http.post(url, {
  "body_stream": parts()
});

let received = std.http.get(url, {
  "on_body": func(chunk) {
    std.console.write("chunk: " + std.bytes.to_string(chunk));
  }
});
```

- `body_stream` 必须是生成器，逐块产生 string/bytes；
- 使用 `body_stream` 时请求自动改为 `Transfer-Encoding: chunked`；
- `body` 与 `body_stream` 不能同时设置；
- `on_body` 逐块接收响应 body，此时响应 dict 的 `body` 为空；
- `on_body` 和 `body_stream` 都会关闭自动重试；
- `max_body_bytes` 默认 16 MiB，对 `on_body` 流式接收同样生效。

服务端也可以返回流式响应：

```ski
import std;
func parts() {
  yield "hello";
  yield " ";
  yield "world";
}

let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) {
    return {
      "status": 200,
      "headers": {"Content-Type": "text/plain"},
      "body_stream": parts()
    };
  }
});
srv.start();
```

- 统一 server 的响应 dict 支持 `body_stream`；
- `std.http.respond` 的 body 参数也可以是生成器；
- HTTP/1.1 流式响应自动使用 `Transfer-Encoding: chunked`；
- HTTP/2 流式响应通过 data provider 发送。

服务端请求 body 流式回调：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) { return {"status": 200, "body": "ok"}; },
  "limits": {
    "on_request_body": func(chunk) {
      std.console.write(std.bytes.to_string(chunk));
    }
  }
});
srv.start();
```

- `limits.on_request_body` 在请求 body 到达时逐块调用；
- 设置后 handler 的 `req["body"]` 为空，需要完整 body 时应在回调中自行累积；
- HTTP/2 多个 stream 的请求 body 可能交错回调；
- 未设置时仍整体读取请求 body；
- `limits.max_body_bytes` 同时限制流式请求 body。

handler 拉取请求 body：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) {
    let body = "";
    let chunk = std.http.read_body(req);
    while (chunk != null) {
      body = body + std.bytes.to_string(chunk);
      chunk = std.http.read_body(req);
    }
    return {"status": 200, "body": "read " + body};
  },
  "limits": {"stream_request_body": true}
});
srv.start();
```

- `stream_request_body` 为 `true` 时，handler 在请求 headers 到达后立即执行；
- 此时 `req["body"]` 为空，使用 `std.http.read_body(req)` 逐块拉取；
- `std.http.read_body` 返回 `bytes`，请求 body 结束时返回 `null`；
- 不能与 `on_request_body` 同时设置；
- HTTP/1.1 下如果 handler 未读完 body 就返回响应，连接会在响应后关闭；
- HTTP/2 下未读取的 body 会被丢弃，其他 stream 不受影响；
- `max_body_bytes` 同时限制拉取式请求 body；
- `protocol: "auto"` / `"http2"` 的统一 server 使用相同的
  `stream_request_body` 和 `std.http.read_body`。

请求 dict：

```text
method, path, target, query, cookies, headers, header_values,
body, http_major, http_minor, socket, request_id, client_ip,
forwarded_for, forwarded_proto
```

- `path` 不含 query string；原始请求目标在 `target`；
- `query` 是解析后的 query dict；同名参数会变成 list；
- `cookies` 是解析后的 Cookie dict；
- `header_values` 是“头名 → 原始值或值列表”，用于读取重复 header；
- `request_id` 优先使用合法的 `X-Request-Id`，否则自动生成；
- `client_ip` 默认等于 `remote_addr`；代理头只放入 `forwarded_for` /
  `forwarded_proto`，是否信任由应用决定。

启用 `stream_request_body` 后请求 dict 还包含 `body_reader`，供
`std.http.read_body` 使用。

响应 dict：

```text
status, status_text, headers, body, http_major, http_minor
```

响应 dict 还可以使用 `body_stream` 代替 `body`。`headers` 的值可以是
string，也可以是 string list；list 会展开成多个同名响应头，适合
`Set-Cookie`：

```ski
return {
  "status": 200,
  "headers": {
    "Content-Type": "application/json",
    "Set-Cookie": ["a=1; Path=/", "b=2; Path=/"]
  },
  "body": "..."
};
```

所有服务端响应都会自动补充 `X-Request-Id`，handler 显式设置时以 handler
为准。handler 返回 null 或抛出错误时，`std.server` 会返回统一的
JSON 500 错误。

Multipart 请求体：

```ski
let parsed = std.http.multipart(req);
parsed["fields"];   // dict
parsed["files"];    // list[{name, filename, content_type, data, size}]
```

```text
std.http.multipart(req[, options]) -> {fields: dict, files: list}
std.http.multipart(body, content_type[, options]) -> {fields: dict, files: list}
```

- request 形式读取 `req["body"]`，启用 `stream_request_body` 时自动 drain
  `body_reader`；
- 原始字节形式适合在自定义协议/测试中复用解析器；
- `options` 支持 `max_bytes`、`max_parts`、`max_fields`、`max_files`、
  `max_field_bytes`、`max_file_bytes`、`max_header_bytes`；
- 同名重复字段变成 list；文件内容保持在 `data` bytes 中，不负责写磁盘；
- 文件名保留原始值，安全 basename / 路径穿越防护由上传层负责；
- 解析失败抛运行时错误；`web.multipart_body` 会包装为 `web.invalid_multipart`。

JSON 响应 helper：

```text
import std;
std.http.json_response(status, value[, headers]) -> response
std.http.json_error(status, code, message[, details]) -> response
```

```ski
import std;
return std.http.json_response(200, {"ok": true});

return std.http.json_error(422, "BAD_INPUT", "name is required",
                           {"field": "name"});
```

`json_response` 自动设置 `Content-Type: application/json; charset=utf-8`；
`json_error` 生成 `{"error": {"code", "message", "details"?}}`。

Cookie helper：

```text
import std;
std.http.set_cookie(name, value[, options]) -> string
```

`options` 支持 `path`（默认 `/`）、`domain`、`max_age`、`secure`、
`http_only`、`same_site`（`std.http.SameSite.Lax` / `Strict` / `None`）。
`value = null` 表示删除 Cookie（自动设置 `Max-Age=0`）。配置字符串用
`http.same_site("lax" / "strict" / "none")` 转换；`http.same_site_name(...)`
返回对应字符串。返回值可直接放进响应 headers：

```ski
import std;
return {
  "status": 200,
  "headers": {
    "Set-Cookie": [
      std.http.set_cookie("sid", sid, {
        "path": "/", "http_only": true, "secure": true,
        "same_site": std.http.SameSite.Lax, "max_age": 3600
      })
    ]
  },
  "body": "{}"
};
```

限制：

- 支持 `http://` 和 `https://`；
- `https://` 支持同步和 task-returning 客户端/服务端；
- `std.http` 是唯一客户端入口，通过 `options.protocol` 选择 HTTP/1.1 或
  HTTP/2；`std.server` 用同名选项选择服务端协议；
- 所有响应都带 `protocol`：HTTP/1.1 为 `"http/1.1"`，HTTP/2 为 `"h2"`；
- 连接池按实际协议隔离，同一 origin 不会跨协议复用连接；
- 复用连接失败时，幂等方法（GET/HEAD/OPTIONS/TRACE）会自动用新连接重试一次；
- `std.server` 支持服务端 keep-alive；
- `std.http.accept` / `respond` 仍是一次连接一个请求；
- 默认整体读取请求和响应 body；可用 `body_stream` / `on_body` 流式处理；
- 客户端 `options` 还支持 `upgrade`，仅用于 HTTP/1.1 协议升级；
- `max_body_bytes` 默认 16 MiB；
- 同名 header 在 dict 中只保留最后一个；
- `std.http` 客户端和服务端都提供同步和 task-returning 接口。

协议选择：

```text
import std;
let r = std.http.get(url, {"protocol": std.http.Protocol.Auto, "decompress": true});
```

| `protocol` | 行为 |
| --- | --- |
| `std.http.Protocol.Auto`（默认） | HTTPS 先用 ALPN 协商；HTTP 先按 HTTP/1.1 请求，失败后再探测 h2c 并以 HTTP/2 重试 |
| `std.http.Protocol.Http1` | 强制 HTTP/1.1 |
| `std.http.Protocol.Http2` | 强制 HTTP/2；HTTPS 未协商出 `h2` 时报错，HTTP 使用 h2c prior knowledge |

配置字符串通过 `http.protocol("auto" / "http1" / "http2")` 转换；
`http.protocol_name(protocol)` 返回对应字符串。

- HTTPS 的 `auto` 探测只建立独立连接，不会重复发送业务请求；
- HTTP 的 `auto` 首次失败后才探测 h2c；h2c 服务会在处理 HTTP/1.1 字节前拒绝
  连接，因此重试不会重复执行非幂等请求；探测结果按 origin 缓存；
- `body_stream` 是一次性生成器，`auto` 不会在失败后重试；h2c 流式上传需显式
  指定 `protocol: std.http.Protocol.Http2`；
- `http1` 下传 `settings` 或 `max_connections` 会报错；
- `http2` 下传 `follow_redirects`、`max_redirects` 或 `upgrade` 会报错；
- HTTP/2 不支持自动重定向，避免静默忽略选项；
- `std.http.close(handle)` 保持不变，用于关闭句柄持有的底层 socket。

重定向：

```text
import std;
let r = std.http.get(url, {
  "follow_redirects": true,
  "max_redirects": 5
});
```

- `follow_redirects` 默认 `false`；
- `max_redirects` 默认 5，`0` 表示不跟随；
- 支持 `301` / `302` / `303` / `307` / `308`；
- `303` 和 `301/302` 的 POST 会改为 GET 并丢弃 body；
- `307` / `308` 保留方法和 body；
- `Location` 支持绝对 URL、`//host/path`、`/path`、`?query` 和相对路径；
- 跨 origin 重定向会删除 `Authorization` / `Cookie`；
- 重定向时删除 `Host`、`Content-Length`、`Transfer-Encoding`、`Connection`、`Upgrade`；
- `body_stream` 无法重放：`301/302/303` 会丢弃 body，`307/308` 会报错；
- 仅 HTTP/1.1 支持；`protocol: std.http.Protocol.Http2` 时这些选项会报错。

Cookie：

```text
import std;
let jar = {};

let r = std.http.get(url, {"cookie_jar": jar});
let cookies = std.http.cookies(r);

let next = std.http.get(url + "/next", {"cookie_jar": jar});
```

- `cookie_jar` 是普通 dict，可跨请求复用；
- 自动读取响应中的 `Set-Cookie`；
- 自动发送匹配 domain / path / secure / expires 的 `Cookie`；
- `Max-Age=0` 会删除对应 cookie；
- 用户显式提供 `Cookie` header 时不会覆盖；
- `std.http.cookies(response)` 返回解析后的 cookie 列表。

cookie dict：

```text
name
value
domain
path
secure
http_only
max_age
expires
same_site
host_only
```

- HTTP/1.1 与 HTTP/2 的单请求和 `request_many` 都支持自动 cookie jar；
- 两种协议的响应都提供 `set_cookie`，可用 `std.http.cookies` 解析。

压缩：

```text
import std;
let r = std.http.get(url, {"decompress": true});
std.console.write(std.bytes.to_string(r["body"]));
```

- `decompress` 默认 `false`；
- 开启后自动添加 `Accept-Encoding: gzip, deflate, br`（取决于构建支持）；
- 自动解码 `Content-Encoding`；
- 支持 `gzip`、`deflate`、`br`；
- 解码后响应带 `"decompressed": true`；
- 删除响应 header 中的 `Content-Encoding`，并更新 `Content-Length`；
- 不能与 `on_body` 同时使用；
- 同步和 task-returning 客户端都支持；
- 构建选项 `-DSKI_ENABLE_COMPRESSION=OFF` 可关闭；
- HTTP/1.1 与 HTTP/2 的单请求和 `request_many` 都支持自动解压。

资源限制：

客户端：

```text
import std;
let r = std.http.get(url, {
  "max_header_bytes": 65536,
  "max_headers": 100,
  "max_body_bytes": 1048576
});
```

服务端：

```text
import std;
let s = std.http.listen("127.0.0.1", 8080);

s["max_header_bytes"] = 65536;
s["max_headers"] = 100;
s["max_body_bytes"] = 1048576;
s["max_connections"] = 100;
```

- 超过限制时请求失败或连接关闭；
- `max_connections = 0` 表示不限制；
- `std.http.accept` / `accept_async` 也使用 server dict 中的限制；
- HTTP/2 的 `max_header_bytes` 映射为 `settings.max_header_list_size`；
  `max_headers` 保留给 HTTP/1.1；
- `settings` 和 `max_connections` 仅在
  `protocol: std.http.Protocol.Http2` 下有效。

统一客户端 API：

```text
import std;
std.http.request(method, url[, options])          → response
std.http.get(url[, options])                      → response
std.http.post(url[, body[, options]])             → response
std.http.request_async(method, url[, options])     → dict
std.http.get_async(url[, options])                 → dict
std.http.post_async(url[, body[, options]])        → dict
std.http.request_many(requests[, options])        → list
std.http.request_many_async(requests[, options])   → list[dict]
std.http.close(handle)
```

客户端示例：

```text
import std;
let a = std.http.get("https://example.com/", {
  "headers": {"Accept": "text/plain"},
  "tls": {"verify": true, "ca_path": "/etc/ssl/certs/ca-certificates.crt",
          "cert_path": "client-cert.pem", "key_path": "client-key.pem"}
});

std.console.write(str(a["status"]) + " " + a["protocol"]);
std.console.write(std.bytes.to_string(a["body"]));

let b = std.http.post("https://example.com/echo", "payload",
                      {"protocol": std.http.Protocol.Http2});
let c = await std.http.get_async("https://example.com/async");
```

批量并发请求：

```text
import std;
let responses = std.http.request_many([
  {"url": "https://example.com/a"},
  {"url": "https://example.com/b", "method": "POST", "body": "payload"},
  {"url": "https://example.com/c", "method": "PUT", "body": "x"}
], {"protocol": std.http.Protocol.Http2});

let responses2 = await std.http.request_many_async([
  {"url": "https://example.com/d"},
  {"url": "https://example.com/e", "method": "DELETE"}
]);
```

- 返回列表顺序与输入顺序一致；
- 每个请求项支持 `url`、`method`、`headers`、`body`、`body_stream`、`on_body`；
- `options` 中的 `cookie_jar` / `decompress` 分别应用到每个请求项的 URL / path；
- HTTP/2 要求所有请求属于同一 origin，并在单连接上并发提交多个 stream；
- HTTP/1.1 使用多个连接并发，结果同样按输入顺序返回，不承诺单连接复用。

服务端（统一入口）：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "protocol": "http2",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) {
    return {
      "status": 200,
      "headers": {"Content-Type": "text/plain"},
      "body": "h2 " + req["method"] + " " + req["path"]
    };
  },
  "limits": {"max_requests": 100}
});
srv.start();
```

规则：

- `protocol: std.http.Protocol.Http2` 的 `http://` 使用 h2c prior knowledge；
- `protocol: std.http.Protocol.Http2` 的 `https://` 通过 TLS ALPN 协商 `h2`，未协商成功会报错；
- 客户端 `auto` 在 HTTPS 上按 ALPN 结果选择协议，在明文上先走 HTTP/1.1、
  失败后探测 h2c 并重试；
- 统一 server 的 `protocol: "auto"` / `"http2"` 支持 h2c / TLS 服务端；
- flow control 由 nghttp2 管理：大 body 在 `initial_window_size` 较小时通过 WINDOW_UPDATE 推进；
- 服务端 draining 时会等待响应 body 发送完成后再发送 GOAWAY；
- 客户端允许在响应完成前收到 GOAWAY，只要对应 stream 已被处理；
- `stream_request_body` + `read_body` 与客户端 `on_body` / `body_stream` 形成双向背压；
- priority/weight 交给 nghttp2 默认调度，当前未暴露显式权重 API；
- 默认整体读取请求和响应 body；可用 `body_stream` / `on_body` 流式处理；
- `max_body_bytes` 默认 16 MiB；
- request dict 额外包含 `connection_id`，便于标识所属连接；
- 支持 `body_stream` 生成器流式发送请求 body；
- 支持 `on_body` 回调流式接收响应 body；
- 服务端响应 dict 支持 `body_stream` 流式发送；
- task-returning 服务端 handler 可在多个 stream 之间并发执行；
- 客户端 `options` 支持 `headers`、`body`、`body_stream`、`on_body`、`timeout_ms`、`max_body_bytes`、`tls`；
- 服务端 handler 接收 request dict，返回 response dict；
- 每个请求在独立 fiber 中执行，task-returning handler 可以跨 stream 并发；
- 每个客户端连接也在独立 fiber 中处理，多个连接可以并发服务；
- 达到 `max_requests` 后进入 graceful drain：停止接受新连接和新 stream，已启动的 handler 会继续完成并发送响应；
- 达到 `max_per_connection` 后关闭当前连接，未处理的 stream 由客户端按幂等规则重试；
- `max_requests = 0` 表示总请求数不限制；
- `max_per_connection` 默认 100，`0` 表示不限制；
- `idle_timeout_ms` 默认 0，表示不设置连接空闲超时；
- `limits.handler_timeout_ms` 默认 0；超时的 task handler 会返回 504 JSON；
- 同步和 task-returning 客户端分别按协议复用对应连接池；
- HTTP/2 的 task 请求可以共享同一连接并并发执行；
- HTTP/2 的 `request_many` / `request_many_async` 在单连接上并发提交多个 stream；
- 收到 GOAWAY 或共享连接失败时，task 幂等请求会换新连接重试一次；
- 使用 `body_stream` / `on_body` 的请求不自动重试。

HTTP/2 SETTINGS 与 flow control：

客户端：

```text
import std;
let a = std.http.get(url, {
  "protocol": std.http.Protocol.Http2,
  "settings": {"initial_window_size": 1048576}
});
```

服务端（统一入口）：

```ski
import std;
let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "protocol": "http2",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) { return {"status": 200, "body": "ok"}; },
  "limits": {"h2_max_concurrent_streams": 100}
});
srv.start();
```

支持的设置项：

```text
max_concurrent_streams   // > 0
initial_window_size      // 1 .. 2147483647
max_frame_size           // 16384 .. 16777215
max_header_list_size     // > 0
enable_push              // 仅客户端，bool
```

- 未设置时使用 nghttp2 默认值；
- 统一 server 通过 `limits.h2_max_concurrent_streams`（默认 16）设置服务端的
  `max_concurrent_streams`；
- 客户端 `settings` 参与连接池 key，不同 settings 不会错误复用同一连接；
- 批量请求在提交前会等待服务端 SETTINGS，避免超过服务端并发 stream 限制；
- `initial_window_size` 可以用于调大单 stream 流控窗口。

### 5.3 std.server

`std.server` 是服务运行时门面，配置解析与 runtime 已由 `http_server.cpp`
承接；协议、TLS 和低层 I/O 仍由 `std.http` / `std.tls` / `std.net` 提供。

```ski
import std;
import std.server;

let srv = std.server.new({
  "model": std.server.Model.Fiber,
  "strategy": std.server.Strategy.Dispatch,
  "protocol": "http1",
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(req) {
    return {"status": 200, "body": "ok"};
  }
});
srv.start();
```

API：

```text
server.new(config)          -> HttpServer
server.fiber(config)        -> HttpServer   // 强制 model = "fiber"
server.threads(config)      -> HttpServer   // 强制 model = "threads"
server.processes(config)    -> HttpServer   // 强制 model = "processes"
server.serve(config)        -> int
server.process_worker(options) -> int       // worker 脚本入口
```

规则：

- `std.server` 负责服务生命周期、并发模型、策略、limits、caps 和统计；
- 内置 `auto` / `http1` / `http2` 委托给 `std.http.server`（HTTP adapter）；
  自定义协议名走 Ski script host；
- HTTP 解析、TLS 握手、WebSocket、路由和 middleware 不在这一层；
- `config` 形状与 `std.http.server` 相同，但 `std.server` 的 `protocol` 是
  字符串，`std.http.server` 使用 `std.http.Protocol`；
- `std.http.server` 保留为长期兼容入口，文档和示例优先使用 `std.server`；
  `std.server` 配置与 runtime 已在 `http_server.cpp` 落地，fiber serve loop
  仍留在 `http.cpp`；剩余条件触发项见 [`network-plan.md`](network-plan.md)。

#### 自定义协议（G2 / G4 Threads / G4 Processes）

`std.server` 支持用户协议 adapter。adapter 使用
`dict[string, Callable]` 形式，便于 Fiber / Threads 复用和 closure 传输：

```ski
import std;
import std.server;

let line_protocol = {
  "name": func() { return "line"; },
  "capabilities": func() { return {"line": true}; },
  "open": func(connection) {
    return {
      "next": func() {
        let line = connection.read_line(5000);
        if (line == null) { return null; }
        return {"protocol": "line", "body": line, "metadata": {}};
      },
      "respond": func(response) {
        connection.write(response["body"]);
      },
      "close": func() {
        connection.close();
      }
    };
  }
};

server.register_protocol("line", func(config) {
  return line_protocol;
});

let srv = server.new({
  "model": std.server.Model.Fiber,
  "protocol": "line",
  "listen": {"host": "127.0.0.1", "port": 0},
  "handler": func(request) { return {"body": request["body"]}; }
});
```

接口：

```text
server.register_protocol(name, factory)
server.unregister_protocol(name)
server.new(config) -> HttpServer | Server
```

协议工厂：

```text
func(config) -> ProtocolAdapter
```

`ProtocolAdapter` 是 dict：

```text
"name":         func() -> string
"capabilities": func() -> dict
"open":         func(connection) -> ProtocolSession
```

`ProtocolSession` 是 dict：

```text
"next":    func() -> request | null      // 可用 result 包装错误
"respond": func(response)
"close":   func()
```

`ServerConnection` 继续保持 struct：

```text
read([max_bytes[, timeout_ms]]) -> bytes | null
read_line([timeout_ms]) -> bytes | null
write(bytes[, timeout_ms])
write_all(bytes[, timeout_ms])
close()
peer() -> dict
tls() -> bool
alpn() -> string
```

`ProtocolSession` 可选字段：

```text
"run": func(handler)   // 多流/自定义调度；存在时 host 不再驱动 next/respond
```

存在 `run` 时，adapter 自己接管该连接的全部请求调度；host 传入的
`handler` 已经包好 served 计数和 `max_requests` 处理。

共同限制：

```text
TLS / ALPN 需要构建包含 std.tls
```

##### TLS、ALPN 与 require

```ski
let srv = server.new({
  "model": std.server.Model.Fiber,
  "protocol": "line",
  "alpn": {"line": "line", "line-v2": "line-v2"},
  "tls": {
    "cert_path": "cert.pem",
    "key_path": "key.pem",
    "alpn": ["line", "line-v2"]
  },
  "require": ["tls", "line"],
  "on_unsupported": std.server.UnsupportedPolicy.Error,
  "listen": {"host": "127.0.0.1", "port": 8443},
  "handler": func(request) { return {"body": request["body"]}; }
});
```

规则：

```text
tls.cert_path / tls.key_path 必需
tls 其余字段透传给 std.tls.server
alpn 映射“协商出的 ALPN 名称 -> 已注册协议名”
未命中 alpn 映射时使用默认 protocol
ServerConnection.tls() / alpn() 返回实际连接信息
require 检查 adapter capabilities 和 tls/alpn 能力
on_unsupported = "error"（默认）或 "warn"
capabilities 包含 tls / alpn / alpn_protocols / multiplexed
```

多流协议可以实现 `ProtocolSession.run(handler)`；内置 HTTP/2 仍然走
native fast path。TLS 示例见
[`examples/server/custom_line_protocol_tls.ski`](../examples/server/custom_line_protocol_tls.ski)。

可运行示例见 [`examples/server/custom_line_protocol.ski`](../examples/server/custom_line_protocol.ski)。

##### Threads + reuse_port

`model: std.server.Model.Threads` 使用同一套 `dict + Callable` adapter，通过
`std.thread.spawn_function` 把 adapter、handler 和 `ServerConnection`
类型一起送入 worker。每个 worker 使用 `reuse_port` 独立 accept：

```ski
let srv = server.new({
  "model": std.server.Model.Threads,
  "strategy": std.server.Strategy.ReusePort,
  "protocol": "line",
  "workers": 2,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "handler": func(request) { return {"body": request["body"]}; }
});
```

约束：

```text
必须显式指定 listen.port（不能使用 0）
workers 必须为正整数
POSIX 平台；worker 计数与停止标志使用 std.ipc.shared_state
strategy 固定为 "reuse_port"
```

`serve()` 会等待所有 worker 退出并返回总请求数；`start()` 启动 worker
后立即返回；`wait_ready(timeout_ms)` 显式等待 worker 完成 `tcp_listen`，
`stats()["ready_workers"]` 可查询已就绪 worker 数；`stop()` 通过共享
`stopping` 标志通知 worker；`shutdown(timeout_ms)` 等价于
`stop()` + `join()`。

```ski
srv.start();
if (!srv.wait_ready(5000)) {
  std.error.fail!("thread server workers did not become ready");
}
```

可运行示例见
[`examples/server/custom_line_protocol_threads.ski`](../examples/server/custom_line_protocol_threads.ski)。

##### Processes + reuse_port

`model: std.server.Model.Processes` 使用 `entry.script` 指定的 worker 脚本。worker 脚本
内部定义同一套 `dict + Callable` adapter 与 handler，并调用
`server.process_worker`：

```ski
// worker.ski
import std;
import std.server;

let line_protocol = { ... };

server.process_worker({
  "protocol": line_protocol,
  "alpn": {"line": line_protocol, "line-v2": line_protocol_v2},
  "handler": func(request) { return {"body": request["body"]}; }
});
```

`process_worker` 的 `alpn` 映射是“ALPN 名称 -> worker 内 adapter 对象”。
父脚本的 `alpn` 映射只用于 fiber / threads 的 adapter 解析；TLS 配置通过
`SKI_SERVER_CONFIG` 传给 worker。

父脚本：

```ski
let srv = server.new({
  "model": std.server.Model.Processes,
  "strategy": std.server.Strategy.ReusePort,
  "protocol": "line",
  "workers": 2,
  "listen": {"host": "127.0.0.1", "port": 8080},
  "entry": {"script": "worker.ski"},
  "limits": {"max_requests": 1000}
});
srv.serve();
```

约束：

```text
必须显式指定 listen.port
必须提供 entry.script
workers 必须为正整数
POSIX 平台；停止标志与请求计数使用 std.ipc.shared_state
strategy 固定为 "reuse_port"
```

`entry.script` 的相对路径相对于父脚本所在目录解析。父进程启动每个
worker 并等待其输出 `ready`；`serve()` 等待所有 worker 退出；`stop()`
设置共享 `stopping` 标志。

自定义协议性能基准：

```text
python tools/bench_server_protocol.py --bin ./build/ski --mode all
python tools/bench_server_protocol.py --bin ./build/ski --mode fiber --check-rate 200
```

可运行示例：

```text
examples/server/custom_line_protocol_processes.ski
examples/server/custom_line_protocol_processes_worker.ski
```

### 5.4 TLS

TLS：

```text
import std;
std.tls.client(stream, server_name[, options]) → tls_stream
std.tls.server(stream, cert_path, key_path[, options]) → tls_stream
std.tls.alpn(tls_stream)                       → string
std.tls.reused(tls_stream)                     → bool
std.tls.peer_subject(tls_stream)               → string
std.tls.server_name(tls_stream)                → string
```

客户端：

```text
import std;
let socket = std.net.tcp_connect("127.0.0.1", 8443, 1000);

let tls = std.tls.client(socket, "example.com", {
  "verify": true,
  "ca_path": "/etc/ssl/certs/ca-certificates.crt",
  "alpn": ["h2", "http/1.1"]
});

std.io.write_text(tls, "hello");
std.bytes.to_string(std.io.read(tls, 4096));
std.io.close(tls);
```

服务端：

```text
import std;
let listener = std.net.tcp_listen("127.0.0.1", 8443);
let client = std.net.tcp_accept(listener, 5000);

let tls = std.tls.server(client, "cert.pem", "key.pem", {
  "alpn": ["h2", "http/1.1"]
});

let data = std.io.read(tls, 4096);
std.io.write_all(tls, data);
std.io.close(tls);
std.net.close(listener);
```

选项：

```text
verify          // bool，客户端默认 true
ca_path         // 客户端 CA 文件
cert_path       // 客户端证书（mTLS）
key_path        // 客户端私钥（mTLS）
client_ca_path  // 服务端用于校验客户端证书的 CA 文件
client_auth     // 服务端客户端证书策略：std.tls.ClientAuth.None（默认）/ Optional / Required
alpn            // 客户端/服务端 ALPN 协议列表
session_reuse   // 客户端会话复用，默认 true
certs           // 服务端 SNI 证书列表，见下节
```

路径型 option 规则：`ca_path`、`cert_path`、`key_path`、
`client_ca_path`、SNI `certs[]` 条目、`std.server` 的 TLS 路径、
`std.log.new` 的 `path` 与 `shared_state_path` 都是本地文件路径，按调用线程的
cwd 解析。非字符串抛 `fs.invalid_path`，文件不存在抛 `fs.not_found`，
权限不足抛 `fs.permission`。URI、`std.config` 的配置键路径和 HTTP request
`path` 保持原语义，不做本地路径解析。

服务端 TLS 配置在 `std.tls.server`、`std.http.listen_tls` 与
`std.server` 中共享同一套校验：
`client_auth` 只能是 `std.tls.ClientAuth.None` / `Optional` / `Required`，
非 `None` 时必须提供 `client_ca_path`；配置字符串用
`std.tls.client_auth("none" / "optional" / "required")` 转换。
`alpn` 必须是非空短字符串列表；`certs[]` 每项必须包含
`server_name`、`cert_path`、`key_path`，支持 `*.` 通配符且不允许重复。

mTLS：

```text
import std;
// 服务端要求客户端证书
let tls = std.tls.server(client, "cert.pem", "key.pem", {
  "client_ca_path": "ca.pem",
  "client_auth": std.tls.ClientAuth.Required
});

// 客户端提供证书
let tls = std.tls.client(socket, "example.com", {
  "ca_path": "ca.pem",
  "cert_path": "client-cert.pem",
  "key_path": "client-key.pem"
});
```

- `client_auth = std.tls.ClientAuth.Optional`：请求客户端证书，但客户端不提供时仍继续握手；
- `client_auth = std.tls.ClientAuth.Required`：客户端必须提供可验证证书，否则握手失败；
- `client_auth` 为 `Optional`/`Required` 时必须提供 `client_ca_path`；
- 客户端 `cert_path` 与 `key_path` 必须成对提供；
- 证书校验失败会报告 `tls: certificate verification failed: ...`。

SNI 多证书（服务端）：

```text
import std;
let tls = std.tls.server(client, "default-cert.pem", "default-key.pem", {
  "certs": [
    {"server_name": "api.example.com", "cert_path": "api.pem",
     "key_path": "api-key.pem"},
    {"server_name": "*.example.com", "cert_path": "wild.pem",
     "key_path": "wild-key.pem"}
  ]
});
```

- 按 ClientHello 的 server name 选择证书：先精确匹配，再匹配单层通配符
  （`*.example.com` 只匹配一个标签）；
- 没有匹配项时使用默认证书（`cert_path` / `key_path` 参数）；
- `certs` 条目只覆盖证书/私钥，其余选项（`client_auth`、`client_ca_path`、
  `alpn`）继承默认上下文；
- 任意一个证书/私钥文件变化都会重建整个上下文组；重建失败保留旧证书；
- `std.http.listen_tls` / `std.tls.server` 的 `certs` 选项形状相同。

会话复用与内省：

```text
import std;
std.tls.reused(tls)          // 本次握手是否复用了会话
std.tls.peer_subject(tls)    // 对端证书 CN；无证书时为空字符串
std.tls.server_name(tls)     // 服务端收到的 SNI；客户端为空字符串
```

- 服务端默认启用会话缓存和 TLS ticket；
- 客户端进程内按 server name 缓存可复用会话，默认启用；可用
  `"session_reuse": false` 关闭；
- 会话缓存只保存 OpenSSL 判定为 resumable 的会话，最多 64 条；
- 跨进程 worker 之间不共享客户端会话缓存。

OCSP / 吊销检查：Ski 不实现自定义 OCSP 拉取或 stapling，证书吊销检查
遵循当前操作系统的信任库和 OpenSSL 默认策略；需要固定 CA 时通过 `ca_path`
或 `client_ca_path` 指定。

`std.tls.alpn(stream)` 返回握手后协商出的协议：

```text
import std;
std.tls.alpn(tls)   // "h2" / "http/1.1" / ""
```

规则：

- 默认校验证书和主机名；
- 测试环境可显式 `"verify": false`；
- TLS 流实现 `std.io` 接口；
- TLS 流支持 `std.io.read_async` / `write_async`；
- TLS 握手在 `std.tls.client/server` 包装时同步完成；
- 服务端 ALPN 会按服务端列表选择第一个客户端也支持的协议；
- `std.tls.server` 按证书/私钥（含 SNI 列表）和选项缓存 `SSL_CTX`；每次接受新连接时检查所有相关文件
  时间戳，变化时重建上下文，因此新连接使用新证书，旧连接继续使用握手时的旧证书；
- 证书/私钥重建失败时保留旧上下文并输出 `tls: certificate reload failed ...`
  诊断，不中断监听，也不重试直到文件时间戳再次变化；
- 统一 server 的 `threads` / `processes` 模型与 `reuse_port` 策略使用同一套
  证书上下文缓存，轮换对所有 worker 生效；

### 5.5 配置与服务

#### std.config

`std.config` 是分层配置库，源码位于 `lib/std/config.ski`，构建时嵌入解释器；它负责配置层合并、key path 访问、类型化读取和 JSON / TOML 配置读取，不重新实现 JSON 解析，也不替代各模块自己的 options 校验：

```text
import std;
import std.config;

let cfg = config.create(
  {"db": {"host": "localhost", "port": 5432}, "debug": false},
  {"path": "app.json", "env_prefix": "APP_", "overrides": {"debug": true}}
);

config.get(cfg, "db.host")             // "localhost" / 文件 / 环境变量覆盖后的值
config.get_int(cfg, "db.port")         // int，类型不符时报 config.decode_error
std.json.stringify(config.snapshot(cfg))
```

API：

```text
config.load(path[, options])                  -> dict
config.load_async(path[, options])             -> dict
config.load_text(text[, options])             -> dict
config.save(path, value[, options])           -> int
config.save_async(path, value[, options])      -> int
config.env(prefix = "", options = {})         -> dict
config.layers(values[, options])              -> dict
config.merge(base, override[, options])       -> dict
config.create(defaults = {}, options = {})    -> dict
config.watch(path[, options])                 -> config_watcher
config_watcher.config()                       -> dict
config_watcher.events([timeout_ms])           -> list[dict]
config_watcher.events_async([timeout_ms])     -> list[dict]
config_watcher.close()                        -> bool
config.get(config, key_path[, fallback])      -> value / fallback
config.has(config, key_path)                  -> bool
config.set(config, key_path, value)           -> dict
config.snapshot(config)                       -> dict
config.decode(value, schema)                  -> T
config.get_string(config, key_path[, fallback]) -> string / fallback
config.get_int(config, key_path[, fallback])    -> int / fallback
config.get_float(config, key_path[, fallback])  -> float / fallback
config.get_bool(config, key_path[, fallback])   -> bool / fallback
config.get_list(config, key_path[, fallback])   -> list / fallback
config.get_dict(config, key_path[, fallback])   -> dict / fallback
config.format_from_string(text)                 -> std.config.Format
config.format_name(format)                      -> "json" | "toml"
config.merge_conflict_from_string(text)         -> std.config.MergeConflict
config.merge_conflict_name(conflict)            -> "overwrite" | "error"
```

`config.watch` 返回 `config_watcher`；其实现类型是包内导出的 `config.Watcher`，公开方法仍以 `config_watcher` 名称为准。

`create` 按以下顺序合并，后面的层覆盖前面的层：

```text
defaults -> JSON / TOML 文件 -> 环境变量 -> overrides
```

`key_path` 可以是点分字符串（`"db.port"`）或字符串列表（`["db", "port"]`）。Ski 的 dict/list 是值语义，因此 `set` 返回更新后的新 dict，不修改原参数；`snapshot` 也会递归复制 dict/list。

`options`：

| key | 适用 API | 默认值 | 含义 |
| --- | --- | --- | --- |
| `format` | `load` / `load_text` / `save` / `create` / `watch` | 从 `.json` / `.toml` 后缀推断；`load_text` 默认 `Format.Json` | 读取支持 `std.config.Format.Json` / `Format.Toml`；`save` 仍只支持 `Json`；配置字符串用 `config.format_from_string`；YAML / INI 未来按需求接入，不做内容嗅探 |
| `encoding` | `load` / `save` / `create` / `watch` | `null` | 传给 `std.fs` 的文本编码 |
| `missing_ok` | `load` / `create` / `watch` | `false` | 文件不存在时是否回退到 `default` / `defaults` |
| `default` | `load` / `create` / `watch` | `null` | `missing_ok` 时的文件层回退 dict |
| `overwrite` | `save` | `true` | 为 `false` 且目标存在时报错 |
| `timeout_ms` | `save_async` / `watch` | `0` / `5000` | `save_async` 的异步写超时；`watch` 的默认事件等待毫秒数 |
| `defaults` | `watch` | `{}` | 文件层之下的默认配置 dict |
| `prefix` | `env` | `""` | 只读取该前缀开头的环境变量 |
| `separator` | `env` | `"__"` | 嵌套 key 分隔符；`APP_DB__PORT` 映射为 `db.port` |
| `parse` | `env` | `true` | 对环境变量值尝试 `std.json` 标量解析，失败时保留原字符串 |
| `lower` | `env` | `true` | 是否把环境变量 key 转成小写 |
| `env_prefix` | `create` / `watch` | `null` | 非空时启用环境变量层 |
| `env_separator` / `env_parse` / `env_lower` | `create` / `watch` | 同 `env` | 配置环境变量层 |
| `overrides` | `create` / `watch` | `{}` | 最高优先级层的 dict |
| `deep` | `layers` / `merge` / `create` / `watch` | `true` | 是否递归合并 dict；list 始终整体替换 |
| `conflict` | `layers` / `merge` / `create` / `watch` | `MergeConflict.Overwrite` | `MergeConflict.Error` 时对冲突叶子值报 `config.merge_conflict`；配置字符串用 `config.merge_conflict_from_string` |

`decode(value, schema)` 使用 `std.struct.decode`；`schema` 也可以是自定义函数。`config.watch` 基于 `std.fs.watch` 的 OS 原生事件自动重载完整配置；若文件不存在且 `missing_ok` 为 `true`，会监听其父目录并在文件创建时重载。`config()` 返回当前配置；`events()` / `events_async()` 返回配置事件，字段为 `type`（`std.fs.WatchEventType`）/ `path` / `is_dir`、rename 的 `old_path`、`ok`、`config` 和 `error`。重载成功时 `ok == true` 且 `error == null`；失败时保留上一次成功的 `config`，`error` 是结构化错误对象。`close()` 幂等。

TOML 当前是**只读的务实子集**：

- 支持 table、dotted key、基本 / 字面字符串、整数、浮点、bool、数组、inline table；
- 不支持 datetime、multiline string、`[[array of tables]]`、复杂转义；
- `load` / `load_text` / `create` / `watch` 可以读取 TOML；
- `save` 仍只写 JSON；
- 不做内容嗅探，格式由 `format` 或 `.json` / `.toml` 后缀决定。

错误 `kind` 使用 `config.*` 命名空间，包括 `config.invalid_format`、`config.parse_error`、`config.serialize_error`、`config.merge_conflict`、`config.missing_key`、`config.decode_error`、`config.invalid_path` 和 `config.invalid_option`；文件层错误继续使用 `fs.*`。JSON 与 TOML 已内置；YAML / INI 未来可按需求通过注册式 format handler 接入，YAML 仅支持明确受限子集。XML 单列为独立 `std.xml` / 数据交换能力，不进入 `std.config` 默认格式矩阵。

`Iterable[T]` 是结构化迭代器 proto：

```text
proto Iterable[T any] {
  func iter(self): generator[T];
}
```

内置类型自动满足：

```text
list[T]        -> Iterable[T]
dict[K, V]     -> Iterable[pair[K, V]]
set / deque / heap[T] -> Iterable[T]
string         -> Iterable[char]
bytes          -> Iterable[byte]
generator[T]   -> Iterable[T]
pair / tuple   -> Iterable[any]
ref T          -> Iterable[E]   // 当 T 满足 Iterable[E]；迭代时解包强 ref
```

`weak T` 不会自动满足 `Iterable`；需要先 `std.ref.upgrade`。

用户类型通过匹配签名的方法满足：

```text
struct Range {
  start: int;
  end: int;

  func iter(self): generator[int] {
    for let i = self.start; i < self.end; i = i + 1 {
      yield i;
    }
  }
}
```

`Iterable` 使用严格 conformance：用户类型的 `iter` 必须返回 `generator[T]`。返回 `list[int]` 等值的类型不满足该约束；请改为 `return std.list.iter(self.xs);` 或使用 `yield`。

```text
import std;
struct Box {
  xs: list[int];

  func iter(self): generator[int] {
    return std.list.iter(self.xs);
  }
}

func collect[T Iterable](x: T) { ... }
```

用户类型满足 `Iterable` 后，可以直接用于 `for in`：

```text
import std;
for x in (Range { start: 1, end: 4 }) {
  std.console.write(x);
}
```

`Hashable` / `Keyable` / `Iterable` / `Callable` 都是默认导入的 prelude proto。`Hashable` 没有泛型参数；`Hashable[T]` 不是有效写法。`Hashable` 是纯 hash 能力（含函数身份哈希与 NaN），`Keyable` 是 dict/set key 契约。强 `ref T` 两者都按目标判断；ref 作 dict/set key 时按目标值快照，`weak` 需要先升级。

注意事项：

- `dict.iter()` 产出 entry pair；裸 `for x in dict` 也遍历 entry pair，二者语义一致。遍历 key 使用 `dict.keys()` 或 `dict.iter_keys(d)`。
- 裸 `for x in userValue` 要求 `userValue` 满足 `Iterable`；满足时 `for` 会使用其 `iter()`。不满足的用户类型会报错，`(userValue).iter()` 仍可作为显式写法。
- 强 `ref T` 在 `T` 满足 `Iterable` 时也满足 `Iterable`，`for` / `std.iter.*` 会解包一层 ref 后迭代目标；`weak T` 不自动解包，需要先升级。
- `std.meta.implements("list", "Iterable")`、`std.meta.protocols("int")` 等反射入口会看到内置 conformance。
- `std.meta.implements` 的字符串参数目前不接受 `generator[int]` 这类带类型参数的文本，使用 `type_info` 或值本身查询。

#### web.route

`web.route` 是显式注册的 Web 路由：

```text
import std;
import web.route;

let app = route.new();
app.get("/users/:id", func(req) {
  return {"status": 200, "body": req["params"]["id"]};
});
app.use(func(req) {
  if (req["path"] == "/private") {
    return {"status": 401, "body": "no"};
  }
  return null;
});

app.dispatch({"method": "GET", "path": "/users/42"});
```

`Router` 是可变引用句柄，复制后共享路由表；注册方法原地更新，不返回新 Router。支持 `:name` 参数、`*name` 通配、404/405、全局 middleware、返回 task 的 middleware 和响应后处理 middleware。静态路由走精确表，动态路由走段级 trie：静态 dispatch 为 O(1)，动态 dispatch 与路由总数基本无关。`*name` 必须是最后一段，并且可以匹配 0 段。装饰器可用于包装 handler，例如 `@logged func user(req) {...}` 后再 `app.get("/users/:id", user)`。

`app.use_after(func(req, res) { ... })` 在路由或前置 middleware 产生响应后执行，适合统一补充 CORS、安全头、request id 和响应日志。返回 `null` 表示保留当前响应，返回 dict 表示替换响应；返回 task 会被等待。

`route.dispatch` 在 handler、middleware、afterware 和 task 等待边界捕获未预期错误：请求 dict 上写入内部字段 `__route_error`、`__error_kind`、`__error_message`、`__error_location` 和 `__error_trace`（来自 `std.error.trace`，最多 64 帧），同时返回 JSON 500 `internal_error`。第一个错误胜出，后续清理错误不会覆盖；这些字段只供 afterware / 日志使用，不进入响应 body。

路由注册支持可选的 API 元数据和校验配置：

```ski
app.post("/users", create_user, {
  "summary": "Create user",
  "tags": ["users"],
  "body": {"name": "string", "age?": "int"},
  "query": {"dry_run?": "bool"},
  "params": {"tenant": "string"},
  "response": {"200": {"id": "int"}}
});
```

- `body` / `query` / `params` 使用 `std.assert.schema` 的纯数据描述校验；
- `body` 存在时会根据 Content-Type 自动解析：
  - `application/json` / `*+json` -> `req["json"]`；
  - `application/x-www-form-urlencoded` -> `req["form"]`；
  - `multipart/form-data` -> `req["multipart"]`，schema 校验 `fields`；
  - `text/plain` + body schema `"string"` -> `req["body_text"]`；
  - 省略 Content-Type 或 `application/octet-stream` + body schema `"bytes"` -> `req["body_bytes"]`；
  - 解析后的值统一放在 `req["body_value"]`。
- 校验失败返回 400 JSON：
  ```json
  {"error": {"code": "invalid_request", "message": "...",
              "details": {"source": "body", "error_kind": "assert"}}}
  ```
- `summary` / `tags` / `response` 等字段会保留在 `app.inspect()` 的 `options` 中，供后续 OpenAPI 生成使用；
- 校验发生在全局 middleware 之后、handler 之前，因此认证 / 限流等 middleware 仍先执行。

`Router` 的操作是满足 `route.RouterApi` 的方法：`add` / `get` / `post` / `put` / `delete` / `use` / `use_after` / `dispatch` / `inspect` / `schema`。具体 `Router` 的 `add` / `get` / `post` / `put` / `delete` 支持省略末尾的 options；通过 `app: route.RouterApi` 标注的 facade 调用时，proto 签名要求显式传入 options（没有就写 `{}`），也可以注册后用 `r.schema(method, pattern, options)` 补充元数据。handler / middleware 是否 callable 仍由运行时校验并给出原来的错误信息。原来的 callable 字段已改为方法；调用写法 `app.get(...)` 不变，仍可写 `let d = app.dispatch;` 取出方法值。

#### std.password

`std.password` 提供 Argon2id 密码哈希：

```ski
import std;
import std.password;

let encoded = std.password.hash("secret", {
  "memory_kib": 65536,
  "iterations": 3,
  "parallelism": 1
});
let ok = std.password.verify("secret", encoded);
```

- 默认参数：64 MiB、3 次迭代、并行度 1、32 字节 hash、16 字节 salt；
- 返回 PHC 字符串（`$argon2id$v=19$...`），salt 和参数已编码在内；
- `verify` 对错误密码或损坏的 encoded 返回 `false`；
- 密码参数只接受 string 或 bytes。
- 当前 vendored `libargon2` 以 `ARGON2_NO_THREADS` 构建；`parallelism` 会写入
  PHC 参数并影响派生结果，但计算本身是单线程执行。

#### std.db

`std.db` 是可选 SQLite / PostgreSQL / MySQL / MariaDB 驱动（构建时找到对应客户端库才启用）：

```ski
import std;

let db = std.db.open("app.db", {"busy_timeout_ms": 5000});

std.db.exec(db, "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT)");
let inserted = std.db.exec(db, "INSERT INTO users(name) VALUES (?)", ["alice"]);
let rows = std.db.query(db, "SELECT id, name FROM users WHERE id = ?", [1]);

std.db.begin(db);
std.db.exec(db, "UPDATE users SET name = ? WHERE id = ?", ["bob", 1]);
std.db.commit(db);

std.db.close(db);
```

PostgreSQL 使用 URI：

```ski
import std;
let db = std.db.open(
  "postgresql://user:password@localhost:5432/app",
  {"timeout_ms": 5000});
let rows = std.db.query(
  db, "SELECT id, name FROM users WHERE id = $1", [1]);
std.db.close(db);
```

MySQL / MariaDB 也使用 URI：

```ski
import std;
let db = std.db.open(
  "mysql://user:password@localhost:3306/app",
  {"timeout_ms": 5000});
let rows = std.db.query(
  db, "SELECT id, name FROM users WHERE id = ?", [1]);
std.db.close(db);
```

`mariadb://` 与 `mysql://` 等价。

API：

```text
import std;
std.db.open(path_or_uri, options = {}) -> db
std.db.exec(db, sql[, params]) -> {changes, last_insert_rowid}
std.db.query(db, sql[, params]) -> list[dict]
std.db.begin(db) / std.db.commit(db) / std.db.rollback(db)
std.db.close(db)
std.db.migrate(db, migrations[, options]) -> {applied, current}
std.db.pool(path_or_uri, options = {}) -> pool
std.db.drivers() -> list[string]
std.db.available(driver) -> bool
pool.acquire() / pool.release(db) / pool.stats() / pool.close()
```

- `std.db.drivers()` 返回当前构建可用的 driver，例如
  `["sqlite", "postgres", "mysql"]`；
- `std.db.available(driver)` 接受 `"sqlite"`、`"postgres"` / `"postgresql"`、
  `"mysql"` / `"mariadb"`，其他名称返回 `false`；

- 值可以是 int / float / bool / string / bytes / null；
- SQLite / MySQL / MariaDB 参数占位符是 `?`；PostgreSQL 使用原生
  `$1`、`$2`，不做跨驱动改写；
- 查询结果列名作为 dict key；
- SQLite 选项：`busy_timeout_ms`、`foreign_keys`；PostgreSQL 选项：
  `timeout_ms`；MySQL / MariaDB 选项：`timeout_ms`、`unix_socket`、`charset`；
- 本地文件路径（包括 SQLite 文件）按当前线程的工作目录解析；`scheme://` URI、
  `file:` 前缀的 SQLite URI 与 `:memory:` 保持原样，不做路径拼接；
- `std.db.pool` 的本地相对路径在 `acquire()` 时按当时线程的工作目录解析；
- PostgreSQL 的 bool / int2 / int4 / int8 / float4 / float8 映射为
  bool / int / float，`bytea` 映射为 bytes；numeric、date、time、json 等
  按 string 返回；
- MySQL / MariaDB 的 TINYINT / INT / BIGINT 映射为 int，FLOAT / DOUBLE
  映射为 float，BINARY / VARBINARY / BLOB / BIT 映射为 bytes；DECIMAL、
  DATE、TIME、JSON 等按 string 返回；参数查询使用 prepared statement；
- MySQL / MariaDB 的 `last_insert_rowid` 来自 `mysql_insert_id`；
- PostgreSQL 没有 `last_insert_rowid`，该字段固定为 0；需要新 id 时使用
  `INSERT ... RETURNING` 配合 `query`；
- 连接对象由 GC 管理，显式 `close` 后不可继续使用。

Migration：

```ski
import std;
let migrations = [
  {"version": 1, "name": "create_users",
   "up": "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT)"},
  {"version": 2, "name": "add_email",
   "up": "ALTER TABLE users ADD COLUMN email TEXT"}
];
let result = std.db.migrate(db, migrations);
// {applied: [1, 2], current: 2}
```

- 每个 migration 包含正整数 `version`、非空 `name`，以及 `up` 字符串或字符串列表；
- 默认版本表是 `ski_schema_migrations`，可用
  `{"table": "my_migrations"}` 覆盖；表名必须是合法标识符；
- 已应用的 version 不会重复执行；名称不一致会报错；
- migration 按 version 排序，每个 migration 在事务中执行；
- `std.db.migrate` 自己管理事务，不要在已打开的 `begin` 事务中调用；
- MySQL / MariaDB 的 DDL 会隐式提交，无法保证整个 DDL migration 的回滚，
  需要把风险较高的 DDL 拆成小 migration；
- 当前只支持 forward migration，不执行 down migration。

Connection pool：

```ski
import std;
let pool = std.db.pool("postgresql://user:password@localhost/app",
                       {"max": 8});
let db = pool.acquire();
let rows = std.db.query(db, "SELECT * FROM users");
pool.release(db);

let stats = pool.stats();
// {open, idle, leased, max, closed}
pool.close();
```

- 连接按需创建，最多 `max` 个；`stats` 反映当前连接数；
- `acquire` 在没有空闲连接且达到上限时会等待；
- pooled handle 必须通过 `pool.release(db)` 归还，不能对 pooled handle 调用
  `std.db.close`；
- 归还后的 handle 不能继续使用；同一 handle 不能重复归还；
- `pool.close()` 关闭空闲连接；仍在使用的连接会在归还时关闭；
- 当前事务仍由调用方显式 `begin` / `commit` / `rollback`，pool 不会自动
  绑定或回滚事务。

#### std.cache

`std.cache` 提供 Redis / Valkey 的最小 TTL key-value 客户端：

```ski
import std;
import std.cache;

let c = cache.open("redis://127.0.0.1:6379");
c.set("user:1", "alice", {"ttl_ms": 60000});
let value = c.get("user:1");       // bytes / null
let ok = c.exists("user:1");
let n = c.incr("counter");
c.expire("counter", 60000);
c.close();
```

API：

```text
cache.drivers() -> list[string]
cache.open(uri[, options]) -> Client
client.get(key) -> bytes / null
client.set(key, value[, options]) -> bool
client.delete(key) -> int
client.exists(key) -> bool
client.incr(key[, amount]) -> int
client.expire(key, ttl_ms) -> bool
client.ttl(key) -> int
client.pttl(key) -> int
client.incr_window(key, window_ms) -> {count, ttl_ms}
client.ping() -> string
client.close() -> bool
```

- URI 支持 `redis://`、`valkey://`、`rediss://`、`valkeys://`；
- `set` 选项：`ttl_ms`、`nx`、`xx`；
- 值支持 string / bytes，`get` 返回 bytes；
- `incr_window` 原子地执行 `INCR` 和首次 `PEXPIRE`，供固定窗口限流使用；
- 选项：`connect_timeout_ms`、`read_timeout_ms`、`write_timeout_ms`、
  `username`、`password`、`database`、`tls`、`verify`、`ca_path`、
  `server_name`；
- 使用现有 `std.net` / `std.tls`，不依赖外部客户端库；
- 当前不做 Cluster / Sentinel、pub/sub、Streams、任意命令透传或 Lua；
- Session / 限流共享 store adapter 后续接入。

`Client` 的操作是满足 `cache.ClientApi` 的方法：`get` / `set` / `delete` / `exists` / `incr` / `expire` / `ttl` / `pttl` / `incr_window` / `ping` / `close`。函数参数可标注 `c: cache.ClientApi` 做类型检查。原来的 callable 字段已改为方法，`set` / `incr` 仍支持默认参数；调用写法 `c.get(key)` 不变。

#### std.kv

`std.kv` 是嵌入式持久化 KV，支持 SQLite 单文件和可选的 RocksDB / LevelDB 目录后端：

```ski
import std;
import std.kv;

let store = kv.open("app.kv");
store.put("user:1", std.bytes.from_string("alice"));
let value = store.get("user:1");
let page = store.scan("user:", 100);
store.delete("user:1");
store.close();
```

RocksDB 使用 URI 前缀；是否可用由构建时是否找到 RocksDB 决定：

```ski
import std;
import std.kv;

let store = kv.open("rocksdb://data/kv",
                    {"create_if_missing": true});
store.put("user:1", "alice");
store.close();
```

LevelDB 使用同样的目录模式：

```ski
let store = kv.open("leveldb://data/kv",
                    {"create_if_missing": true});
store.close();
```

SQLite 选项使用 dict，可以直接传字面量，也可以用 `open_options` 构造：

```ski
import std;
import std.kv;

let options = kv.open_options({"table": "app_kv", "busy_timeout_ms": 5000});
let store = kv.open("app.kv", options);
// 等价写法：kv.open("app.kv", {"table": "app_kv", "busy_timeout_ms": 5000});
store.close();
```

API：

```text
kv.drivers() -> list[string]
kv.open_options(options = {}) -> dict
kv.open(path, options = {}) -> Store
store.put(key, value) -> int
store.get(key) -> bytes / null
store.delete(key) -> int
store.has(key) -> bool
store.scan([prefix[, limit]]) -> list[{key, value}]
store.count() -> int
store.clear() -> int
store.close() -> bool
store.put_async(key, value) -> int
store.get_async(key) -> value
store.delete_async(key) -> int
store.has_async(key) -> bool
store.scan_async([prefix[, limit]]) -> list
store.count_async() -> int
store.clear_async() -> int
store.close_async() -> bool
store.backend -> string
```

`Store` 的操作是满足 `kv.StoreApi` 的方法：`put` / `get` / `delete` / `has` /
`scan` / `count` / `clear` / `close` 及对应的 `*_async` 变体。函数参数可标注
`s: kv.StoreApi` 做类型检查。原来的 callable 字段已改为方法，`scan` / `count`
仍支持默认参数；`backend` 是具体 `Store` 的字段，不属于 proto。`kv.open` 的
返回类型不变，调用写法也不变。不提供 `kv.get(store, key)` 这类模块函数包装。

写操作统一返回影响行数（`int`）：`put` 恒为 `1`，`delete` 为删除条数，`clear`
为清空条数；`*_async` 变体直接返回同一结果，必须通过 `launch` / `await` 调用。

- key / value 支持 string 或 bytes；SQLite 内部按 BLOB 存储，RocksDB / LevelDB
  按原始 byte key / value 存储；
- SQLite 表结构为 `(key BLOB PRIMARY KEY, value BLOB NOT NULL) WITHOUT ROWID`；
- RocksDB / LevelDB 使用目录作为数据库，`rocksdb://` / `leveldb://` 后是目录路径；
- `scan` 按 key 字典序返回，prefix 和 limit 可选；
- `kv.drivers()` 使用 `std.db.available("sqlite")` 判断 SQLite，避免在只启用
  PostgreSQL/MySQL 的构建中误报 `sqlite`；返回当前构建可用的后端，例如
  `["sqlite", "rocksdb", "leveldb"]`；对应 `store.backend` 为 `"sqlite"`、
  `"rocksdb"` 或 `"leveldb"`；
- `open_options` 接收并返回 SQLite 的 dict；`kv.open` 的 `options` 也只接受 dict；
  - SQLite：`table`（默认 `ski_kv`）和 `busy_timeout_ms`（默认 `5000`）；
  - RocksDB / LevelDB：`create_if_missing`（默认 `true`）；
  - `table` 必须是合法标识符、`busy_timeout_ms` 必须是非负整数，未知 key 会报错；
- `kv.open` 的相对路径与 `std.db.open` 一致，按当前线程的工作目录解析；
- RocksDB / LevelDB 后端分别需要构建时启用 `SKI_ENABLE_ROCKSDB` /
  `SKI_ENABLE_LEVELDB` 并找到对应头文件和库；未启用时 `kv.drivers()` 不含
  对应后端，打开相应 URI 报 `kv.backend_unavailable`；
- 错误 `kind` 统一为 `kv.*`：`invalid_key` / `invalid_value` / `invalid_prefix` /
  `invalid_limit` / `invalid_table` / `invalid_option` / `invalid_path` /
  `backend_unavailable` / `backend_error`；底层 SQLite / RocksDB / LevelDB 错误
  会包装为 `kv.backend_error`，不直接暴露；
- 不等同于 `std.cache`：`std.kv` 是本地持久化，`std.cache` 是 Redis/Valkey。

#### std.crypto

`std.crypto.sha256` / `hmac_sha256` 返回十六进制字符串；
`std.crypto.sha256_bytes` / `hmac_sha256_bytes` 返回原始 bytes，适合 JWT、
二进制签名和协议字段。

#### web

`web` 提供 CORS、安全响应头、可信代理客户端 IP 和限流：

```ski
import std;
import web.web;

let cors = web.cors({
  "origins": ["https://app.example.com"],
  "credentials": true
});
app.use(cors["before"]);
app.use_after(cors["after"]);

app.use_after(func(req, res) {
  return web.apply_security_headers(res, {"hsts": true});
});

let limiter = web.rate_limit({
  "limit": 100,
  "window_ms": 60000,
  "trusted_proxies": ["127.0.0.1"]
});
app.use(limiter.middleware);

let ip = web.client_ip(req, {
  "trusted_proxies": ["127.0.0.1"]
});
```

- `web.cors` 返回 `before` / `after` 两个 middleware；`before` 处理 OPTIONS，
  `after` 给允许的响应补 CORS 头。
- `web.security_headers` 默认输出 `nosniff`、`X-Frame-Options: DENY`、
  `Referrer-Policy: no-referrer`；`hsts`、`csp`、`permissions_policy` 按需开启。
- `web.client_ip` 只有在 `remote_addr` 命中 `trusted_proxies` 时才信任
  `X-Forwarded-For`。
- `web.rate_limit` 默认是进程内固定窗口限流；传入 `{"cache": cache_client}`
  可切换到 `std.cache` 共享 store，`prefix` 默认是 `ski:rate:`。
- 共享限流使用 `cache.incr_window` 原子计数；返回 `429`、`Retry-After` 和
  `X-RateLimit-*`。共享模式下 `limiter.reset(key)` 必须提供 key；
  `limiter.cleanup()` 返回 0，过期由 Redis/Valkey 维护。
- HTTP 请求 dict 包含 W3C trace context：`trace_id`、`span_id`、
  `parent_span_id`、`trace_flags`、`traceparent`；入站 `traceparent` 合法时
  继承 trace id，否则生成新的 trace/span。
- 响应自动带 `X-Trace-Id`；`traceparent` 目前只做入站传播，不内置 OTel
  exporter。
- `web.access_log` 返回 `before` / `after` middleware，按请求输出结构化
  access log（request id、trace id、span id、method、path、status、latency、
  bytes、client ip）。选项：`logger`、`sample`（默认 1，每 N 个请求记录
  一次）、`always_errors`（默认 true，5xx 不受采样影响）。高吞吐场景用采样
  或文件 logger；日志写入仍是同步的。
- `web.async_access_log` 使用同样的选项外加 `queue`（默认 1024）：请求 fiber
  只入队，每个 worker 一个后台 fiber 负责写入。返回 `before` / `after` 以及
  `flush()` / `close()`。队列满时丢弃最旧条目并计数；worker 是同线程 fiber，
  不是独立 OS 线程。
- `web.stack_paths(text)` 把 `"full"` / `"base"` / `"none"` 转成
  `web.StackPaths`；`web.stack_paths_name(paths)` 返回字符串；
- `web.error_log([options])` 是 after middleware，对 5xx 响应输出结构化错误
  日志，包含 request id、trace id、span id、路径、状态和截断后的响应 body。
  对 `route.dispatch` 捕获的错误额外写 `error_kind`、`error_message`、
  `error_location`、结构化 `stack`（`{source, function, line, column}` 帧）和
  可读 `stack_text`；stack 只写日志，不写响应 body。选项：`logger`、
  `max_body`（默认 4096）、`stack`（默认 `true`）、`max_frames`（默认 64）、
  `sample_rate`（默认 `1.0`，按 `trace_id` / `request_id` 稳定采样）、
  `stack_paths`（`web.StackPaths.Full` / `Base` / `None`，默认 `Full`）。
  配置字符串用 `web.stack_paths("full" / "base" / "none")` 转换；授权 debug 请求还
  会带 `debug: true` 和 `debug_events`。
- `web.debug(options)` 返回 `{before, after}` 请求级 debug middleware：
  `before` 检查小写化的 `X-Ski-Debug` 头（可用 `header` 改名）是否等于
  `secret`，`after` 输出 `request_debug` 日志，包含 latency 和事件时间线。
  授权后可用 `web.debug_event(req, name, fields)` 记录事件，或用
  `web.debug_span(req, name, fn[, options])` 自动记录耗时；span 出错时
  `defer` 仍会写事件且原错误继续传播。事件写入日志前会脱敏并截断，
  默认 redact `authorization` / `cookie` / `password` / `secret` / `token`
  等字段，可用 `redact_fields` 追加。选项：`secret`（必填非空）、`logger`、
  `level`（默认 `debug`）、`max_events`（默认 32）、`max_value`（默认 512）、
  `max_fields`（默认 16）。debug 状态保存在进程内有界 registry（上限 256），
  只进日志，不进响应 body；生产环境应配合 token / allowlist 使用。
- `web.metrics_middleware` 记录 `http_requests_total` 和
  `http_request_duration_seconds`，需要传入 `std.metrics` registry。
- `web.metrics_route(app, registry)` 注册 `/metrics`，输出 Prometheus
  `text/plain; version=0.0.4`。
- `web.health_routes(app, {"ready": func() { ... }})` 注册 `/healthz` 和
  `/readyz`；`ready` 返回 false 时 `/readyz` 返回 503。

`Limiter` 的操作是满足 `web.LimiterApi` 的方法：`check` / `middleware` / `reset` / `cleanup`，其中 `check` 和 `middleware` 接受请求 dict。函数参数可标注 `limiter: web.LimiterApi` 做类型检查；原来的 callable 字段已改为方法，`limit` 和 `window_ms` 仍是公开数据字段。仍可写 `app.use(limiter.middleware)` 取出方法值。

请求体解析和文件上传：

```text
web.body_bytes(req[, options])            -> bytes
web.body_text(req[, options])             -> string
web.body_json(req[, options])             -> any
web.form_body(req[, options])             -> dict
web.multipart_body(req[, options])        -> {fields: dict, files: list}
web.upload_files(req, directory[, options]) -> {fields: dict, files: list}
```

`options`：

```text
max_bytes             16 MiB  请求体总大小上限
require_content_type  true    JSON/form/multipart 是否校验 Content-Type
allow_empty           false   body_json 是否允许空 body（返回 null）
max_fields            128     form / multipart 字段数上限
max_parts             256     multipart part 数上限
max_files             128     multipart 文件数上限
max_field_bytes       1 MiB   multipart 单字段上限
max_file_bytes        16 MiB  multipart 单文件上限
max_header_bytes      16 KiB  multipart 单 part header 上限
create_dir            true    upload_files 是否递归创建目录
overwrite             false   upload_files 是否覆盖同名文件
```

规则：

- 优先读取 `req["body"]`；如果启用了 `stream_request_body` 且 body 为空，会自动通过
  `std.http.read_body(req)` 读完剩余 body。解析函数会消耗流式 body，不要重复调用；
- `body_json` 接受 `application/json` 和 `application/*+json`，返回解析后的值；
  空 body 在 `allow_empty: true` 时返回 `null`；
- `form_body` 解析 `application/x-www-form-urlencoded`，重复字段名变成 list，
  `+` 解码为空格，百分号解码按 UTF-8 校验；
- `multipart_body` 返回 `fields`（重复字段为 list）和 `files`；
  文件元素包含 `name` / `filename` / `content_type` / `data` / `size`，文件顺序保留；
- `upload_files` 在 `multipart_body` 基础上把文件写入 `directory`，文件名只保留
  basename、替换不安全字符，并防止 `..` 路径穿越；同名文件默认追加 `-N`，
  `overwrite: true` 时才覆盖。返回的文件元素额外带 `path`；
- `body_text` 要求 body 是合法 UTF-8；
- 错误 kind 包括 `web.invalid_content_type`、`web.invalid_json`、`web.invalid_form`、
  `web.invalid_multipart`、`web.body_too_large`、`web.invalid_body`、
  `web.invalid_request`、`web.invalid_option` 和 `web.upload_collision`。

#### std.metrics

`std.metrics` 提供进程内 Prometheus 指标：

```ski
import std;
import std.metrics;

let registry = metrics.new();
registry.counter("http_requests_total",
                 {"method": "GET", "status": "200"});
registry.gauge("active_connections", {}, 3);
registry.observe("http_request_duration_seconds", {"method": "GET"}, 0.012);
let text = registry.render();
```

API：

```text
metrics.new() -> Registry
registry.counter(name[, labels[, delta]])
registry.gauge(name, labels, value)
registry.observe(name, labels, value[, buckets])
registry.render() -> string
registry.reset()
```

- `render()` 输出 Prometheus 文本格式；
- histogram 自动输出 `_bucket` / `_sum` / `_count`；
- 当前是进程内、非跨 worker 共享；多 worker 需要聚合或共享存储；
- `std.metrics` 与 `web.metrics_middleware` 配合使用。

`Registry` 的操作是满足 `metrics.RegistryApi` 的方法：`counter` / `gauge` / `observe` / `render` / `reset`。函数参数可标注 `registry: metrics.RegistryApi` 做类型检查；原来的 callable 字段已改为方法，`counter` / `observe` 仍支持默认参数，调用写法 `registry.counter(name)` 不变。

#### std.path

`std.path` 是纯词法的跨平台路径库，不访问文件系统；它是内嵌 Ski 源码包
（`lib/std/path.ski`），不是 C++ builtin 模块，因此其 API 不列入下文的
C++ 内建函数注册表。风格通过最后的 `options` dict 显式指定：`std.path.POSIX`
和 `std.path.WINDOWS` 是固定的 `std.path.Style` 常量，`std.path.HOST` 是
当前 OS 的宿主风格，不再根据输入字符串自动探测；因此可以在 Linux 上完整
测试 Windows 路径。配置字符串用 `path.style_from_string` 转换，展示用
`path.style_name`；`path.parse` 返回的 `"style"` 字段仍是字符串（`"posix"` /
`"windows"`）：

```text
import std;
import std.path;

path.style()                                       // std.path.Style，宿主风格
let p = path.parse("C:/Users/alice/../notes.txt", {"style": path.WINDOWS});
p["style"]       // "windows"
p["root"]        // "C:\\"
p["drive"]       // "C:"
p["base"]        // "notes.txt"
p["ext"]         // ".txt"
p["parts"]       // ["Users", "alice", "..", "notes.txt"]
p["absolute"]    // true
p["normalized"]  // "C:\\Users\\notes.txt"

path.normalize("/a/./b/../c", {"style": path.POSIX})    // "/a/c"
path.join(["C:/a", "b"], {"style": path.WINDOWS})       // "C:\\a\\b"
path.relative("/a/b", "/a/c/d", {"style": path.POSIX})  // "../c/d"
path.with_ext("a/b.txt", "md", {"style": path.POSIX})   // "a/b.md"
path.to_posix("C:/a/b", {"style": path.WINDOWS})        // "C:/a/b"
```

API：

```text
std.path.POSIX                             = std.path.Style.Posix
std.path.WINDOWS                           = std.path.Style.Windows
std.path.HOST                              = std.path.Style.Host
std.path.style()                           -> std.path.Style
std.path.style_name(style)                 -> "posix" | "windows" | "host"
std.path.style_from_string(text)           -> std.path.Style
std.path.sep(options = {})                 -> "/" | "\\"
std.path.delimiter(options = {})           -> ":" | ";"
std.path.parse(text, options = {})         -> dict
std.path.join(parts, options = {})         -> string
std.path.normalize(text, options = {})     -> string
std.path.is_absolute(text, options = {})   -> bool
std.path.is_relative(text, options = {})   -> bool
std.path.resolve(base, text, options = {}) -> string
std.path.absolute(text, options = {})      -> string
std.path.relative(from, to, options = {})  -> string
std.path.basename(text, options = {})      -> string
std.path.dirname(text, options = {})       -> string
std.path.extname(text, options = {})       -> string
std.path.stem(text, options = {})          -> string
std.path.with_ext(text, extension, options = {}) -> string
std.path.equals(a, b, options = {})        -> bool
std.path.to_posix(text, options = {})      -> string
std.path.to_windows(text, options = {})    -> string
```

`options`：

```text
style  默认 std.path.HOST；可取 std.path.POSIX / std.path.WINDOWS / std.path.HOST
cwd    仅供 std.path.absolute；默认 null，不提供时报错
```

`parse` 返回：

```text
style / input / root / drive / dir / base / stem / ext
parts / absolute / rooted / normalized / sep
```

`parts` 保留原始 `.` 和 `..`；`normalized` 是规范化后的结果。`rooted` 表示路径
带可钳制 `..` 的根（如 `/`、`C:\\`、`\\server\share\`、`\\?\C:\\`），
drive-relative 的 `C:foo` 和普通相对路径为 `false`。

规则：

- `style` 省略或为 `std.path.HOST` 时固定使用宿主风格，不再自动探测输入字符串；
  显式 `std.path.POSIX` / `std.path.WINDOWS` 使用对应风格；
- POSIX 只把 `/` 当分隔符，反斜杠是普通文件名字符；
- Windows 输入同时接受 `/` 和 `\`，输出统一为 `\`；支持盘符、UNC、`\\?\`、`\\?\UNC\`、
  drive-relative（`C:foo`）和 rooted（`\foo`）；
- `..` 在根处钳制；drive-relative 路径可以保留开头的 `..`；
- `join` 接收路径片段列表，遇到带根的后续片段会重置累积结果；可选参数通过最后的
  `options` dict 传入，例如 `path.join(["a", "b"], {"style": path.WINDOWS})`；
- `absolute` 不再隐式读取 `std.fs.cwd()`，必须通过 `options.cwd` 显式传入，例如
  `path.absolute("x", {"cwd": std.fs.cwd()})`；
- `resolve` 要求 `base` 是绝对路径；跨盘符的 drive-relative 路径会报错；
- `relative` 在根不同（不同盘符 / UNC / verbatim 前缀）时返回规范化后的目标绝对路径；
- `\\?\` 只作为词法前缀处理，不会调用 Win32 长路径或 `GetFullPathName` 规范化；
- `equals` 的 Windows 比较只做 ASCII 大小写不敏感，不做 Unicode 大小写折叠；
- `std.path` 只做路径字符串运算；真实文件 I/O 仍由 `std.fs` 完成。
  `std.path.AUTO` / `detect` / `join_list` 与宿主原生 `std.fs.path_*` 均已移除，
  路径字符串处理请使用本节 API。

## 6. 进程 IPC 与 RPC

`std.ipc` 与 `std.rpc` 属于进程间通信层，不属于网络协议：

```text
std.ipc   transport / framing
std.rpc   request/response semantics
```

两者都构建在 `std.process` 的 `process_io` 与 `std.io` 流之上，不依赖
`std.net` / `std.http`。

### std.worker 与 RPC prelude

`RpcClient` / `RpcJob` / `RpcServer` 是默认导入的结构式 prelude proto：

```text
proto RpcJob {
  func wait(self, timeout_ms: int);
}

proto RpcClient {
  func call(self, method: string, args: list);
  func submit(self, method: string, args: list);
}

proto RpcServer {
  func serve(self): int;
}
```

内置实现自动满足：

```text
worker_pool -> RpcClient
worker_job  -> RpcJob
rpc.Server  -> RpcServer
```

用户 struct 只要方法签名匹配也自动满足：

```text
struct Client {
  base: int;
  func call(self, method: string, args: list) { return self.base; }
  func submit(self, method: string, args: list) { return self.base; }
}

Client { base: 4 } is RpcClient;   // true
Other { x: 1 } is RpcClient;       // false
```

`worker_pool` / `worker_job` 同时提供方法式接口：

```text
pool.call(method, args[, timeout_ms])
pool.call_bytes(method, args, body[, timeout_ms])
pool.submit(method, args)
pool.submit_bytes(method, args, body)
pool.map(method, items[, timeout_ms])
pool.shutdown()
pool.stats()

job.wait([timeout_ms])
job.id
job.done
```

### std.ipc

`std.ipc` 是内嵌 Ski 源码包，提供进程间通信的传输/分帧层。它建立在
`std.process.spawn_pipe` 的 `process_io` 和 `std.io` 流之上，不依赖
`std.net` / `std.http`，也不是网络协议。

```ski
import std;
import std.ipc;

let channel = ipc.spawn("worker", {"args": ["worker.ski"]});
channel.send({"op": "ping"});
let reply = channel.receive(5000);
std.console.write(str(reply["frame"]));
channel.close();
```

API：

```text
ipc.connect(io[, options]) -> Channel
ipc.spawn(command[, options]) -> Channel
ipc.protocol(text) -> std.ipc.Protocol
ipc.protocol_name(protocol) -> string
channel.send(frame[, body])
channel.receive([timeout_ms]) -> {frame, body}
channel.close()
channel.reconnect() -> result
channel.pid() -> int
channel.stats() -> dict

ipc.encode_frame(frame[, options]) -> string
ipc.decode_frame(line[, options]) -> dict
ipc.write_frame(output, frame[, body[, options]])
ipc.read_frame(input[, options[, timeout_ms]]) -> {frame, body} | null
ipc.shared_state(path[, options]) -> SharedState   // POSIX only
ipc.lock(path[, options]) -> Lock
ipc.mutex(path[, initial[, options]]) -> Mutex
mutex.lock(fn)
mutex.get()
mutex.set(value)
```

`options`：

```text
protocol   std.ipc.Protocol.Jsonl（默认）或 std.ipc.Protocol.Hybrid
encode     func(frame) -> string，自定义编码
decode     func(string) -> dict，自定义解码
max_line_bytes   单个 frame 行上限，默认 16 MiB
max_body_bytes   hybrid body 上限，默认 64 MiB
```

配置字符串通过 `ipc.protocol("jsonl" / "hybrid")` 转换；
`ipc.protocol_name(protocol)` 返回对应的字符串。

规则：

- `jsonl` 每个 frame 一行 JSON；`hybrid` 在 frame 后追加可选二进制 body，
  通过 `body_len` 描述长度。
- `Channel` 封装 `process_io`；`connect` 借用调用方的流，`spawn` 拥有子进程
  并负责 `close` 时回收。`channel.stats()["owns"]` 反映当前通道是否拥有
  子进程。
- `close()` 幂等；关闭后 `send` / `receive` 抛出 `ipc channel is closed`。
- `spawn` 通道的 `close()` 会结束并回收子进程；`connect` 通道只关闭借用流，
  不动调用方的进程。
- `Channel.reconnect()` 只对 `spawn` 创建的 Channel 可用，返回 `result`；
  `connect` 通道调用时返回 `err`。
- `write_frame` 在 `hybrid` 模式下根据 `body` 自动写入 `body_len`；
  `read_frame` 把缺失的 `body_len` 视为 0，并用 `read_exact` 读取 body。
  `timeout_ms` 同时约束 frame 行和 body 读取。
- `read_frame` 与 `Channel` 默认限制单行 16 MiB、hybrid body 64 MiB；
  可通过 `max_line_bytes` / `max_body_bytes` 调整，超出时报错。
- `body_len` 必须是非负整数；读取 body 前会校验 `max_body_bytes`，
  避免异常长度触发超大分配。
- `read_frame` / `write_frame` 面向 `std.io` 流，供 IPC server 或自定义
  传输使用；`read_frame` 在 EOF 返回 `null`。
- `std.rpc` 构建在 `std.ipc` 之上；RPC 负责请求 id、handler、pool 和
  错误 envelope，IPC 只负责 transport/framing。
- IPC 不提供序列化格式、认证或网络加密；这些由上层协议或 `std.rpc` 处理。

#### IPC 上传输带类型的值

frame 是 JSON，struct 等值放进去会被解码成普通 dict（enum 可用 `std.enum.decode` 恢复）。
需要完整类型时，把 `std.entry.encode_value(value)` 的结果作为 hybrid 协议的二进制 body：

```ski
import std;
import std.ipc;

// 发送方
let payload = std.entry.encode_value(Point { x: 1, tags: ["a"] });
ipc.write_frame(io, {"kind": "point"}, payload);

// 接收方
let msg = ipc.read_frame(input);
let point = std.entry.decode_value(msg["body"]);
```

- `std.entry.encode_value(value)` 接受任意 data-only 值：bytes、struct、enum、
  list、dict 及嵌套组合；
- `std.entry.decode_value(bytes)` 恢复原始类型；损坏或截断的输入报错；
- 不接受 ref / weak / 函数 / native handle；
- JSON frame 仍用于路由字段（例如 `{"kind": "point"}`）。

#### std.ipc.shared_state

`ipc.shared_state` 提供跨进程共享的 64 位计数和标志，用于自定义
`processes + reuse_port` 服务。POSIX 使用 mmap，Windows 使用
CreateFileMapping / MapViewOfFile 与 Interlocked 原子操作。

```ski
import std;
import std.ipc;

let state = ipc.shared_state("/tmp/app.state", {
  "create": true,
  "slots": ["served", "stopping"]
});
state.fetch_add("served", 1);
state.store("stopping", 1);
std.console.write_line(str(state.load("served")));
state.close();
```

API：

```text
ipc.shared_state(path[, options]) -> SharedState
shared.load(slot) -> int
shared.store(slot, value)
shared.fetch_add(slot, delta) -> int
shared.compare_exchange(slot, expected, desired) -> bool
shared.slots() -> list[string]
shared.close()
```

`options`：

```text
create: bool           默认 false；true 时文件不存在则创建
slots: list[string]    必填，开启和创建时需一致
remove_on_close: bool  默认 false；close 时删除文件
```

规则：

- 每个 slot 是 64 位整数；布尔值用 `0/1`。
- slot 名称必须唯一且非空；内部按字典序固定布局。
- 打开已有文件会校验 magic / version / slot 列表；不匹配报
  `ipc.state_mismatch`。
- 创建使用 `O_EXCL`，文件权限固定为 `0600`，拒绝符号链接。
- `store` / `fetch_add` / `compare_exchange` 使用跨进程原子操作。
- `close()` 幂等；关闭后继续使用会报错。
- `remove_on_close` 只应在确认没有其他进程使用时开启。

#### std.ipc.lock

`ipc.lock` 在一个普通文件上取 OS 级 advisory 排他锁（POSIX 用 `flock`，
Windows 用 `LockFileEx`），用于跨进程互斥。进程退出时内核自动释放锁，
所以持有者崩溃不会永久卡住其他进程。

```ski
import std;
import std.ipc;

let guard = ipc.lock("/tmp/app.lock", {"timeout_ms": 1000});
defer guard.release();
// critical section
```

API：

```text
ipc.lock(path[, options]) -> Lock
lock.held -> bool
lock.release() -> bool
```

`options`：

```text
timeout_ms: int   默认 0（无限等待）；> 0 时超时报 ipc.lock
```

规则：

- 锁文件不存在时创建，权限 `0600`；
- 同一进程用不同 fd 打开同一路径也会互斥；
- guard 析构时自动释放；
- 锁是 advisory：只有同样使用 `ipc.lock` 的进程会遵守；
- timeout 等待在 fiber 中会让出调度。

#### std.ipc.mutex

`ipc.mutex` 是跨进程的带锁值：文件锁负责互斥，值用
`std.entry.encode_value` 的二进制格式存放在同路径的 data 文件中。
初始化在锁内完成，只有第一次创建时写入 `initial`。值可以是任何
data-only 值：int / float / bool / string / null、bytes、list、dict、
struct、enum（含嵌套）。类型随二进制格式一起恢复，无需额外配置。

```ski
import std;
import std.ipc;

let m = ipc.mutex("/tmp/app.counter", 0);
m.lock(func(v) { return v + 1; });
std.console.write_line(str(m.get()));
m.set(10);
```

API：

```text
ipc.mutex(path[, initial[, options]]) -> Mutex
mutex.lock(fn)           独占执行 fn 并写回返回值
mutex.get()              锁内读取
mutex.set(value)         锁内替换
ipc.mutex_close(m)       释放共享映射
```

规则：

- 锁是 advisory 文件锁，进程退出时自动释放；
- `options` 透传给文件锁，支持 `timeout_ms` 和 `create`；
- 同一个路径多次 `ipc.mutex` 共享同一值，后续 `initial` 被忽略；
- 闭包失败时值保持不变，锁会释放；

### std.rpc

`std.rpc` 在 `std.ipc` 之上提供 worker RPC 请求循环，支持 `jsonl` 和 `hybrid`；IPC 负责 transport/framing，RPC 负责 请求 id、handler、pool 和错误 envelope。

```text
import std;
import std.rpc;

rpc.serve(func(method, params) {
  if (method == "add") {
    return params[0] + params[1];
  }
  std.error.fail!("unknown method " + method);
}) -> served
```

hybrid：

```text
rpc.serve(func(method, params, body) {
  if (method == "echo") {
    return {"value": params[0], "body": body};
  }
  std.error.fail!("unknown method " + method);
}, {"protocol": std.ipc.Protocol.Hybrid}) -> served
```

- 自动发送 ready 帧；hybrid 额外带 `"protocol":"hybrid"`；
- 默认从 stdin 读取请求，从 stdout 写响应；
- jsonl handler 参数为 `(method, params)`；
- hybrid handler 参数为 `(method, params, body)`，可返回普通值或 `{value, body}`；
- handler 抛错时返回 `ok:false`，循环继续；
- 输入关闭时返回已处理请求数。

`options` 支持自定义传输流：

```text
import std;
rpc.serve(handler[, options])
rpc.server(handler[, options]) -> rpc.Server
rpc.spawn(command[, options]) -> rpc.Connection
rpc.connect(io[, options]) -> rpc.Connection
rpc.pool(clients[, options]) -> rpc.Pool

pool options:
  failure_limit: int      // 连续失败熔断阈值，默认 3，0 关闭
  cooldown_ms: int        // 熔断冷却时间，默认 5000

options:
  protocol: "jsonl" | "hybrid"   // 默认 "jsonl"
  input: readable stream          // 默认 std.io.stdin
  output: writable stream         // 默认 std.io.stdout
  ready: bool                     // 默认 true，是否发送 ready 帧
  encode: func(dict) -> string    // 默认 std.json.stringify
  decode: func(string) -> dict    // 默认 std.json.parse
```

可以配合文件句柄、socket 或进程 pipe 使用：

```text
import std;
let input = std.fs.open("requests.jsonl", std.fs.OpenMode.Read);
let output = std.fs.open("responses.jsonl", std.fs.OpenMode.WriteUpdate);

let server = rpc.server(handler, {
  "input": input,
  "output": output,
  "ready": false
});
server.serve();
```

自定义 framing：

```text
import std;
func enc(frame: dict): string {
  return "RPC1 " + std.json.stringify(frame);
}

func dec(line: string): dict {
  return std.json.parse(std.string.substr(line, 5));
}

let server = rpc.server(handler, {"encode": enc, "decode": dec});
let conn = rpc.spawn("ski", {
  "args": ["worker.ski"],
  "encode": enc,
  "decode": dec
});
```

- `encode` 把 frame dict 编码成一行字符串；
- `decode` 把一行字符串解码成 frame dict；
- 两者同时作用于 ready 帧、请求和响应；
- `hybrid` 的二进制 body 不经过 encode/decode，仍按 `body_len` 原样读写。

也可以先构造 `RpcServer` 对象，再启动循环：

```text
let server = rpc.server(func(method, params) {
  return params[0] + params[1];
});

server is RpcServer;   // true
server.serve();        // 阻塞运行服务端循环
server.stats();        // {"served": ..., "errors": ..., "protocol": "jsonl"}
```

`rpc.server(handler[, options])` 返回 `rpc.Server`，它通过结构式 `RpcServer` proto；`rpc.serve(handler[, options])` 等价于直接调用该循环。

`server.stats()` 返回计数器快照：

```text
{
  "served": int,      // 已处理请求数
  "errors": int,      // handler 错误 + 解析错误数
  "protocol": string  // "jsonl" 或 "hybrid"
}
```

客户端也可以不经过 worker pool，直接建立单连接：

```text
import std;
let conn = rpc.spawn("ski", {"args": ["worker.ski"]});

// 或复用已有管道：
let io = std.process.spawn_pipe("ski", {"args": ["worker.ski"]});
let conn2 = rpc.connect(io, {"protocol": std.ipc.Protocol.Jsonl});

conn is RpcClient;   // true

let one = conn.call("add", [2, 3]);              // ok(5)
let slow = conn.call_timeout("add", [2, 3], 1000);
let bin = conn.call_bytes("echo", [], body);      // ok({value, body})
let job = conn.submit("add", [4, 5]);
let raw = conn.submit_bytes("echo", [], body);

job is RpcJob;       // true
job.wait(5000);      // ok(9)
job.done();          // true
job.id();

conn.stats();        // {calls, errors, reconnects, protocol, closed, owns, pending}
conn.pid();
conn.reconnect();    // ok(true)，重新 spawn 子进程（仅 rpc.spawn 创建的连接）
conn.close();
```

流水线（pipelining）：

```text
let a = conn.submit("add", [1, 2]);   // 立即发送
let b = conn.submit("add", [3, 4]);   // 立即发送

b.wait(5000);        // ok(7)，同时缓存 a 的响应
a.done();            // true
a.wait(5000);        // ok(3)，直接取缓存
```

- `rpc.spawn(command[, options])` 用 `std.process.spawn_pipe` 启动子进程并持有其生命周期；
- `Connection.reconnect()` 关闭当前子进程，用相同的 command/options 重新 spawn 并完成握手，然后清空 `pending` 并解除 closed；`rpc.connect` 借用的连接没有 command，调用返回 `err`；
- `rpc.connect(io[, options])` 复用已有 `process_io`，只借用，不接管进程；
- 两者支持 `protocol`、`ready`、`timeout_ms`、`encode`、`decode` 选项；
- `call` / `call_timeout` / `call_bytes` 返回 `ok(result)` 或 `err(error(kind, message))`；
- `submit` / `submit_bytes` 立即发送请求并返回 `rpc.Job`；
- `Job.wait()` 读取自己的响应，期间会把其他 job 的响应缓存到 `pending`，支持乱序等待；
- `Connection.stats()` 返回 `{calls, errors, reconnects, protocol, closed, owns, pending}`，`pending` 是已缓存但尚未取走的响应数。

连接池 `rpc.pool(clients)` 把多个 `RpcClient` 包装成 round-robin 客户端。传入的 clients 可以是 `rpc.Connection`、`std.worker.pool` 或任何满足 `RpcClient` 的对象：

```text
let a = rpc.spawn("ski", {"args": ["worker.ski"]});
let b = rpc.spawn("ski", {"args": ["worker.ski"]});
let pool = rpc.pool([a, b]);

pool is RpcClient;   // true

let one = pool.call("add", [1, 2]);                // ok(3)
let two = pool.call_timeout("add", [10, 20], 5000);
let raw = pool.call_bytes("echo", [], body);
let job = pool.submit("add", [4, 5]);

job is RpcJob;       // true
job.wait(5000);      // ok(9)
job.id();
job.done();

let results = pool.map("double", [1, 2, 3, 4]);   // list[result]，按 round-robin 派发
let timed = pool.map_timeout("double", [1, 2, 3, 4], 5000);

pool.stats();        // {clients, calls, errors, reconnects, closed, healthy}
pool.health();       // [{index, failures, open}, ...]
pool.reset();        // 清除失败计数并重新闭合所有熔断
pool.close();
```

`pool.submit` 返回 `rpc.PoolJob`，它满足 `RpcJob` 协议，方法是 `wait` / `id` / `done`；字段是实现细节，不作为公开 API。

- `call` / `submit` 按 round-robin 顺序选择客户端；
- `call_timeout` / `call_bytes_timeout` 优先调用客户端的 timeout 方法，不存在时回退到基础接口（因此 `worker_pool` 和 `rpc.Connection` 都可用）；
- `map(method, items)` / `map_timeout(method, items, timeout_ms)` 按 round-robin 逐项派发，每项返回 `ok(result)` 或 `err(error)`；同一 `rpc.Connection` 只有一条响应流，因此池不做并发调用。
- `pool.stats()` 返回聚合计数，`healthy` 是未熔断的客户端数；
- `close()` 尝试关闭所有支持 `close()` 的客户端；
- 关闭后的池调用返回 `ok`/`err` 结果，不会直接抛出。

熔断器默认开启，可通过选项调整：

```text
rpc.pool(clients, {
  "failure_limit": 3,      // 连续失败次数，0 表示关闭熔断
  "cooldown_ms": 5000      // 熔断后禁止使用该客户端的时间
})
```

- 客户端连续失败达到 `failure_limit` 后，其熔断打开，`stats().healthy` 减一；
- 熔断打开时，池会尝试调用客户端的 `reconnect()`（如果存在）。重连成功会清空该客户端的失败计数并立即闭合熔断，`stats().reconnects` 加一；显式 `close()` 过的客户端会被跳过，`worker_pool` 等没有 `reconnect()` 的客户端也不受影响；
- `pick` 会跳过熔断中的客户端；如果全部熔断，则按 round-robin 选一个做半开探测；
- 超过 `cooldown_ms` 后熔断自动闭合，下一次调用会重新探测该客户端；
- 调用成功后对应客户端的失败计数清零，熔断闭合；
- `health()` 返回每个客户端的 `{index, failures, open}`；`reset()` 清除所有失败计数并闭合所有熔断。


## 7. FFI 与原生模块

### std.ffi 与 std.native

`std.ffi` 提供动态库、符号、回调、struct/buffer 和 manifest 绑定；
`std.native` 负责加载原生模块。

> 状态：**Beta**。完整支持范围、所有权契约和已知限制见
> [ffi.md](ffi.md)。

```text
import std;

let lib = std.ffi.open("libm.so.6");
std.ffi.call(lib, "cos", "f64", ["f64"], [0.0])
std.ffi.close(lib)
```

二进制输入和输出：

```text
import std;

let lib = std.ffi.open("libc.so.6");
let data = std.bytes.from_string("hello");

let buf = std.ffi.buffer(8);
std.ffi.call(lib, "memcpy", "void",
             ["buffer", "bytes", "usize"],
             [buf, data, 5]);

std.console.write(std.bytes.to_string(std.ffi.buffer_bytes(buf, 5)));
std.ffi.buffer_free(buf);
std.ffi.close(lib);
```

FFI 字节参数：

```text
bytes        const void *（脚本 bytes 的临时副本）
buffer       ffi_buffer 的原生内存
usize        size_t
isize        ssize_t / intptr_t 宽度
```

FFI 结构体与指针：

```text
import std;

let Point = std.ffi.struct("Point", [["x", "f64"], ["y", "f64"]]);
let p = std.ffi.new(Point, {"x": 1.0, "y": 2.0});
p.x
p.x = 3.0
std.ffi.to_dict(p)

let raw = std.ffi.alloc(Point);   // 零初始化，返回指针
let view = std.ffi.deref(raw);
view.x = 1.0;

let lib = std.ffi.open("./libpoints.so");
std.ffi.call(lib, "point_len", "f64", [std.ffi.pointer(Point)], [raw]);
std.ffi.call(lib, "point_make", Point, ["f64", "f64"], [1.0, 2.0]);
```

- 结构体按标准 C ABI 自然对齐布局，加载时用 libffi 校验 size/offset/alignment；
- packed 和 bitfield 不由通用 FFI 支持，需要静态 C++ 绑定；
- `ffi.new` 创建由 C++ 管理内存的值，`ffi.alloc` 返回指针，`ffi.deref` 共享同一块内存；
- 字段读写使用 `p.x` / `p.x = v`，类型和布局检查在 C++ 完成；
- `ffi.get` / `ffi.set` 用于数组和指针索引，`ffi.offset` / `ffi.cast` 只做受控的指针运算；
- `ffi.offsetof` 查询字段偏移，`ffi.address_of` 取 struct/array/buffer 的地址并共享 owner；
- 脚本层没有 `free` / `release` / `own`；内存由引用计数和 GC 回收，C 返回的指针默认借用。

FFI 回调：

```text
import std;

let lib = std.ffi.open("./libalgo.so");
let Cmp = std.ffi.signature("i32", ["ptr", "ptr"]);

let cmp = std.ffi.callback(Cmp, func(a, b) {
  let left = std.ffi.deref(std.ffi.cast(a, std.ffi.pointer("i32")));
  let right = std.ffi.deref(std.ffi.cast(b, std.ffi.pointer("i32")));
  if (left < right) { return -1; }
  if (left > right) { return 1; }
  return 0;
});

std.ffi.call(lib, "sort", "void", [Cmp, "ptr", "usize"], [cmp, data, 8]);
```

- 回调必须是同步函数；生成器在 `ffi.callback` 时直接拒绝；
- 回调不能在执行期间挂起（不要调用会挂起的 task 操作）；
- 只允许同步、同一 OS 线程、同一 fiber、且在活动的 `ffi.call` 范围内的回调；
- 回调里可以继续调用 `ffi.call`（受递归深度限制），也可以 `spawn` 后立即返回；
- 回调里不能 `yield`；
- 其他线程调用 `void` 回调时，回调会投递到 event loop，在脚本下次 pump
  （`std.task.wait` / `sleep`）时执行，C 侧立即返回默认值；
- 跨线程回调必须返回 `void`；需要返回值的回调必须在同步 `ffi.call` 内执行；
- 回调失败不会跨 C ABI 抛异常，错误在 `ffi.call` 返回后统一报告；
- C 侧保存函数指针时，用 `std.ffi.retain(lib, cb)` 把回调挂到库的生命周期，
  之后再释放脚本变量也仍然安全；
- C 调用后可以用 `std.ffi.errno()` / `std.ffi.set_errno(v)` 读写当前线程的 errno；
  建议在同一个函数或表达式中紧随 C 调用读取，顶层语句边界可能被解释器内部 I/O 改变。

需要从其他线程执行 C 调用并等待回调结果时，使用 `std.ffi.call_async`：

```text
import std;

let lib = std.ffi.open("./libalgo.so");
let Cmp = std.ffi.signature("i32", ["i32", "i32"]);
let cmp = std.ffi.callback(Cmp, func(a, b) { return a - b; });

// C 函数在 worker 线程执行；脚本阻塞，但事件循环继续运行，
// 回调会被投递回解释器线程并等待返回值。
std.ffi.call_async(lib, "compare", "i32",
                   [Cmp, "i32", "i32"], [cmp, 9, 4]);
```

- 比同步 `ffi.call` 多了线程切换，适合会阻塞或回调耗时较长的 C 调用；
- 回调仍然运行在解释器线程，可以安全访问脚本状态；
- 回调内可以继续 `ffi.call` / `ffi.call_async`（有递归深度限制）；
- `ffi.call_async` **不可取消，也没有超时**：当前 fiber 会一直等到 C 返回；
  每次调用创建一个 worker 线程，不适合高频短调用；
- C 调用运行在独立 worker 线程，看到的是进程环境和进程 cwd，不继承当前线程的
  `std.env` / `std.fs.cwd` 覆盖；需要的值请通过参数传入；
- 对可能永久阻塞或不受信任的 C 调用，建议放到外部进程，而不是依赖进程内取消。

旧名 `std.ffi.call_task` 已移除；请使用 `call_async`。

C 函数指针（例如 C 返回的函数指针或 struct 里的 callback 字段）可以用
`ffi.call_address` 调用：

```text
import std;

let lib = std.ffi.open("./libalgo.so");
let fn = std.ffi.call(lib, "get_compare", "ptr", [], []);
let Cmp = std.ffi.signature("i32", ["i32", "i32"]);

std.ffi.call_address(fn, Cmp, [9, 4]);
std.ffi.call_address(fn, "i32", ["i32", "i32"], [9, 4]);
```

- 3 参数形式使用 `ffi.signature` 的 callback 类型；
- 4 参数形式显式提供返回类型、参数类型列表和参数值列表；
- 空指针会报错，不会尝试调用。

`ffi.symbol(lib, name)` 可以直接解析任意导出符号，配合 `ffi.call_address`
或 `ffi.cast` 使用：

```ski
import std;
let sym = std.ffi.symbol(lib, "strlen");
std.ffi.call_address(sym, "usize", ["cstring"], ["hello"]);
```

`ffi.string(pointer)` 把 `char*` 地址按 NUL 结尾字符串读成脚本 string；
`ffi.offsetof` 现在也接受 struct 值/指针；`ffi.address_of` 接受 pointer 并返回
同一地址的共享视图。

变参函数使用 `ffi.call_variadic`：

```text
import std;

let lib = std.ffi.open("./libutil.so");

// 显式形式：返回类型、完整参数类型、完整参数值、固定参数个数
std.ffi.call_variadic(lib, "log_message", "i32",
                      ["cstring", "i32", "f64"],
                      ["value", 7, 2.5], 1);
```

manifest 声明 `"variadic": true` 后，也可以只传固定参数：

```text
import std;
std.ffi.call(lib, "log_message", ["value"]);
std.ffi.call_variadic(lib, "log_message", ["value"],
                      ["i32", "f64"], [7, 2.5]);
```

- 变参部分必须显式提供类型；调用者负责 C 默认提升（`float`→`f64`、
  窄整数→`i32`）；
- 普通 `ffi.call` / `lib.fn` 只能传固定参数，变参部分会报错提示使用
  `ffi.call_variadic`。

manifest 函数可以声明调用约定：

```json
"shim_i32": {
  "result": "i32",
  "args": ["i32"],
  "calling_convention": "stdcall"
}
```

- 支持 `"c"`/`"cdecl"`、`"stdcall"`、`"fastcall"`，平台/架构不支持时
  manifest 加载或调用会报错；
- FFI 仅支持 64 位 CPU（x86-64 / ARM64），x86-32 与 arm32 明确不支持；
- x86_64/ARM64 上 stdcall/fastcall 与默认约定一致，会按默认 ABI 调用；
- 回调目前固定使用默认 ABI，带调用约定的回调类型会被 bindgen 拒绝。

FFI manifest（可选）：

```text
// shapelib.ffi.json
// {
//   "ffi": 1,
//   "types": {"Point": {"kind": "struct", "fields": {"x": "f64", "y": "f64"}}},
//   "functions": {
//     "point_len": {"result": "f64", "args": ["Point"]},
//     "point_new": {"result": "pointer", "args": ["f64", "f64"],
//                   "returns_owned": {"free": "point_free"}}
//   },
//   "variables": {
//     "POINT_COUNT": {"type": "i32"},
//     "POINT_VERSION": {"type": "i32", "const": true}
//   },
//   "constants": {"POINT_MAX": 16}
// }

import std;

let lib = std.ffi.open("./libshape.so", "./shapelib.ffi.json");
let Point = std.ffi.type(lib, "Point");
let p = std.ffi.new(Point, {"x": 1.0, "y": 2.0});
std.ffi.call(lib, "point_len", [p]);
std.ffi.constant(lib, "POINT_MAX");
std.ffi.variable(lib, "POINT_COUNT");      // 读取全局变量
lib.POINT_COUNT;                           // 等价的点语法
lib.POINT_COUNT = 3;                       // 写入全局变量
std.ffi.set_variable(lib, "POINT_COUNT", 4);
```

- manifest 是纯数据，JSON 文件和脚本 dict 共用同一套校验与类型模型；
- 支持 struct / pointer / array / opaque / callback、函数签名、全局变量和常量；
- 全局变量通过 `ffi.variable` / `ffi.set_variable` 或 `lib.VAR` 读写；
  `"const": true` 的变量拒绝写入；
  `--check-ffi` 会同时校验函数、变量和 `returns_owned` 的 free 符号；
- `returns_owned` / `consumes` / `retains` 由 manifest 声明所有权，脚本层不出现 `free`；
  `returns_owned` 的 free 函数必须接收一个指针参数；默认按 `void(void*)` 调用，
  也支持 `{"free": "name", "free_result": "i32"}` 这类有返回值的 free；
  `consumes` 只保证被传递的那个 handle 被标记为已消费；同一块内存的其他
  alias/view 在 C 接管后不应再访问；对借用指针只标记为已被消费；
  `retains` 同时支持 userdata 和 `cstring`/`bytes` 参数存储；
- 加载时校验 ABI、布局、重复类型、递归 by-value 类型和参数索引；
- packed / bitfield 直接拒绝，交给静态 C++ 绑定；
- 显式传入 manifest，不做自动 sidecar 查找。

manifest 绑定函数：

```text
import std;

let lib = std.ffi.open("./libshape.so", "./shapelib.ffi.json");

let point_len = std.ffi.function(lib, "point_len");
point_len(p);

lib.point_len(p);      // 等价的点语法
lib.POINT_MAX;         // manifest 常量

// 也可以再打开库后增量声明
let lib2 = std.ffi.open("./libother.so");
std.ffi.declare(lib2, {"ffi": 1, "functions": {
  "add": {"result": "i32", "args": ["i32", "i32"]}
}});
lib2.add(1, 2);
```

- `std.ffi.function(lib, name)` 返回原生可调用值，`kind_of` 为 `native`；
- `lib.foo(...)` 和 `lib.CONST` 直接读取 manifest 声明的函数和常量；
- `ffi.declare(lib, spec)` 增量合并声明，重复类型/函数/常量会报错；
- 绑定函数持有库句柄；`ffi.close` 后再次调用会报 "ffi library is closed"。

FFI 支持范围（完整契约见 [ffi.md](ffi.md)）：

- 只支持 **C ABI 边界**：C 编译的库，或 C++ 中 `extern "C"` 导出的函数；
- 不支持 C++ ABI：类、模板、异常、RTTI、引用、`std::` 类型、重载；
- 即使合法 C，下列也拒绝：packed/bitfield、union、柔性数组、匿名
  struct/union、`long double`、`_Complex`、`__int128`、平台不支持的调用约定，
  以及 `aligned` / `vector_size` / `mode` 等影响布局的属性；
  变参函数通过 `ffi.call_variadic` 显式传入变参类型；
- `--ffi-gen` 遇到 C++ 头文件或影响布局的属性时直接失败，避免生成错误 manifest。

声明式 FFI 绑定（`extern lib`）：

```text
import std;

extern "c" lib shape from "./libshape.so" {
  type Point {
    x: f64;
    y: f64;
  }

  type PointPtr = *Point;

  callback Compare(a: i32, b: i32) => i32;

  func point_len(p: Point) => f64;
  func point_new(x: f64, y: f64) => Point;
  func sort(base: *Point, n: usize, cmp: Compare);

  const POINT_MAX: i32 = 16;
}

shape.point_len({"x": 1.0, "y": 2.0});
shape.POINT_MAX;
```

- 块内声明会 lowering 到 manifest，运行时走 `ffi.open`，不新增 FFI 语义；
- `type` 支持 struct、别名、指针和定长数组；`callback` 声明回调签名；
- 块内条目用 `;` 结束，返回类型箭头是 `=>`；语言函数的表达式体使用 `->`；
- 所有权注解：
  - `func make() => *Point owns "point_free";`：返回值由 C++ 自动释放；
  - `func destroy(p: *Point) consumes p;`：参数所有权转移给 C；
  - `func watch(cb: Cmp) retains cb;`：C 保留回调，库生命周期内保持存活。

```text
func point_new(x: f64, y: f64) => *Point owns "point_free";
func point_destroy(p: *Point) consumes p;
func point_sort(base: *Point, n: usize, cmp: Compare) retains cmp;
```

原生模块（C ABI）：

```text
// 插件导出唯一符号：
// const ski_module *ski_module_descriptor(void);

import std;

let name = std.native.load("./libexample.so");
std.console.write(name);              // example.math

import example.math;
example.math.add(1, 2);
example.math.ANSWER;
```

- 插件只包含 `ski_module.h`，不链接解释器符号；
- `ski_api` 由 host 通过 `init` 传入，值以 opaque handle 传递；
- `ski_api` v1 追加了 `new_list` / `new_dict` / `as_userdata`；使用新字段前
  应检查 `size`，旧 host 的 ABI 表会更短；
- ABI v2 追加了 `call_task` / `task_cancelled`；ABI v5 将 `call_task` 原地
  改名为 `call_async`，并只接受 `abi_version == 5`，v1–v4 模块需要重新编译。
  使用 v2 及以后字段前检查
  `api->size >= offsetof(ski_api, task_cancelled) + sizeof(api->task_cancelled)`；
  ABI v3 追加了 `new_string_len`，从 `(data, len)` 构造字符串（输入不必 NUL
  结尾，内嵌 NUL 会存入值缓冲；但脚本字符串操作仍是 UTF-8 语义），检查
  `api->size >= offsetof(ski_api, new_string_len) + sizeof(api->new_string_len)`；
  ABI v4 追加了 `post_callback` / `cancel_post_callback`：worker 线程可把 Ski
  函数投递到 owner 线程执行，参数被复制，投递可用 id 撤销；检查
  `api->size >= offsetof(ski_api, cancel_post_callback) + sizeof(api->cancel_post_callback)`；
- 静态绑定在启动时注册，动态插件通过 `std.native.load` 加载；
- `std.native.unload(name)` 只移除注册表；已存在的绑定函数/userdata 会继续持有
  模块引用，最后一份引用释放时才调用 `fini` 并 `dlclose`；静态模块不能卸载；
- 模块名是建议 import path，内部 key 由 loader 生成；
- 源码形式发布的 module 由 `ski build` 显式编译；封装包可用
  `std.module.dir(path)` 取得缓存源码目录、`std.module.native(path)` 取得
  动态库路径，再交给 `std.native.load` / `std.ffi.open`；
- 主脚本允许加载原生库；第三方 module 内默认禁止，需显式
  `SKI_ALLOW_NATIVE=1`（`0` / `false` / `off` / `no` 全局禁止）；
- 重复 import path、模块与包同名、ABI 版本不匹配都会报错；
- packed/bitfield 不进通用 FFI，由 C++ 绑定通过 `get_field`/`set_field` 处理，
  `example.math` 里的 `PackedHeader` / `PackedFlags` 是示例。

#### 异步导出（ABI v5）

插件可以把耗时函数导出为标准的 `task`，脚本用 `t.wait()` 或 `std.task.wait(t)`
等待，也可以用 `std.task.cancel(t)` 取消：

```c
struct job { int64_t input, output; ski_value *task; ski_context *ctx; };

static void work(void *data) {          /* 工作线程：只能处理裸 C 数据 */
    struct job *job = data;
    job->output = job->input * 2;
}
static ski_value *finish(ski_context *ctx, void *data) {
    struct job *job = data;             /* owner 线程：可以用 ski_api */
    return g_api->new_int(ctx, job->output);
}
static void destroy(void *data) { free(data); }

static ski_status twice_async(ski_context *ctx,
                                const ski_value *const *args, size_t argc,
                                ski_value **result) {
    struct job *job = calloc(1, sizeof(*job));
    g_api->as_int(args[0], &job->input);
    *result = g_api->call_async(ctx, work, finish, destroy, job);
    job->task = g_api->dup_value(ctx, *result);
    job->ctx = ctx;
    return *result ? SKI_OK : SKI_ERROR;
}
```

`work` 运行在 worker 线程，**不得调用任何 `ski_api` 函数**（值 API 不是线程
安全的）；需要轮询取消时调用 `g_api->task_cancelled(job->ctx, job->task)`。
`finish` 和 `destroy` 在 owner 线程执行，由事件循环泵（`fiber_pump`）驱动，
因此 `finish` 创建的 userdata 仍持有插件引用。`call_async` 立即返回 task，
不会阻塞调用纤维；`fini`/`dlclose` 会等到所有未完成任务结束。
`examples/mysql` 的 `Connection.query_async()` 是连接真实 C 客户端的完整示例，
包括取消检查、连接 userdata 保活和 SQL 结果转换。

`std.native.load` 和 `std.ffi.open` 在 `lint` / `fmt` / `lsp` 的 check-only
模式下被禁止，避免静态检查加载并执行原生库；`extern "c" lib` 的 ABI 校验
不受影响。

从 C 头文件生成 manifest：

```text
ski --ffi-gen \
  --header include/shape.h \
  --ffi-include include \
  --ffi-define SHAPE_API= \
  --symbols "shape_*" \
  --module shape \
  --cc gcc \
  -o shape.ffi.json
```

- 使用系统 C 编译器（gcc/clang，Windows 为 MinGW gcc）的 `-E` 做预处理，
  不引入 libclang；
- 支持 struct、typedef、指针、数组、函数声明、函数指针 typedef、enum、
  `extern` 全局变量和对象式宏常量；`static` 函数/变量视为内部符号并跳过；
  struct 里的函数指针字段会生成 inline callback 类型，可用 `ffi.call_address` 调用；
- 支持无条件 `extern "C" { ... }` 块；`const` 全局变量标记为只读；
  `_Thread_local` / `__thread` 变量直接拒绝；
- `__stdcall` / `WINAPI` / `CALLBACK` / `APIENTRY` 生成
  `"calling_convention": "stdcall"`，`__fastcall` 生成 `"fastcall"`；
  `__vectorcall` 和带调用约定的回调类型会被拒绝；
- 只导出 `--header` 指定头文件里的符号，但会解析被包含头文件里的
  typedef/struct/enum，用于解析跨头文件类型；依赖头里的不支持构造只记 warning；
  `--no-include-types` 可以关闭依赖头解析；
- 常量支持整数表达式（算术、位运算、比较、逻辑、三元、标量强制转换、
  二进制字面量）以及浮点字面量（含 `f` 后缀）；
- 通过 `cc -dM` 探测目标 ABI 的 `long`/指针/`wchar_t` 宽度，支持 `--cc`、
  `-m32` 和 sysroot，而不是假设生成机就是目标机；
- `char*` 映射为 `cstring`，`unsigned char*` / `uint8_t*` 映射为 `bytes`；
  函数参数里的定长数组会按 C 规则退化为指针；
- packed、bitfield、柔性数组、匿名 struct/union、影响布局的属性、
  未知类型默认直接失败；`--tolerate-errors` 可显式降级为警告并继续；
- `--allow-opaque-types` 会把无法解析的 struct/union/typedef 恢复为 opaque
  类型，继续生成使用其指针的函数，并跳过按值使用该类型的函数/变量；
  这是 best-effort，默认仍然 fail-closed；
- `--symbols` 过滤函数、变量和常量，并裁剪未被引用到的类型（`*`/`?` 通配符）；
- `--check` 用于 CI 校验生成的 manifest 是否过期；
- 运行时不依赖 C 编译器和头文件，只读 manifest。

校验 manifest 与库是否匹配（不执行脚本）：

```text
ski --check-ffi ./libshape.so shape.ffi.json
```

- 加载库和 manifest，校验 ABI/布局，并解析所有声明的符号；
- 缺失符号会逐条列出并以非零状态退出；
- 适合作为构建/发布前的检查。

## 8. API 清单

当前提供的函数：

```text
import std;
std.list.new
std.list.length
std.list.iter
std.list.slice
std.list.contains
std.list.index
std.list.reverse
std.list.sort
std.list.sort_by
std.list.sort_desc
std.list.is_sorted
std.list.append
std.list.map
std.list.filter
std.list.reduce
std.list.unique
std.list.unique_by
std.list.group_by
std.list.chunk
std.list.window
std.list.zip
std.list.top_k
std.list.binary_search
std.list.builder

std.array.new
std.array.zeros
std.array.full
std.array.from_tensor
std.array.to_tensor
std.array.len
std.array.dtype
std.array.dtype_name
std.array.get
std.array.set
std.array.set_many
std.array.set_slice
std.array.slice
std.array.to_list
std.array.astype
std.array.copy

std.tuple.new
std.tuple.length
std.tuple.iter

std.pair.new
std.pair.length
std.pair.iter

std.fn.compose
std.fn.pipe
std.fn.partial
std.fn.identity
std.fn.always

std.iter.map
std.iter.filter
std.iter.take
std.iter.drop
std.iter.enumerate
std.iter.collect
std.iter.for_each
std.iter.elements
std.iter.keys
std.iter.values
std.iter.items

std.dict.new
std.dict.length
std.dict.get
std.dict.has
std.dict.keys
std.dict.values
std.dict.items
std.dict.iter
std.dict.iter_keys
std.dict.iter_values
std.dict.iter_items
std.dict.delete
std.dict.merge
std.dict.index_by

std.enum.decode
std.enum.encode
std.enum.tag

std.struct.decode
std.struct.encode

std.deque.new
std.deque.from_list
std.deque.iter
std.deque.size
std.deque.length
std.deque.push_front
std.deque.push_back
std.deque.peek_front
std.deque.peek_back
std.deque.pop_front
std.deque.pop_back
std.deque.to_list

std.heap.new
std.heap.from_list
std.heap.iter
std.heap.size
std.heap.length
std.heap.peek
std.heap.push
std.heap.pop
std.heap.to_list

std.set.new
std.set.from_list
std.set.iter
std.set.add
std.set.remove
std.set.has
std.set.size
std.set.length
std.set.values
std.set.union
std.set.intersect
std.set.difference
std.set.is_subset

std.json.parse
std.json.try_parse
std.json.stringify

std.string.length
std.string.find
std.string.substr
std.string.split
std.string.trim
std.string.trim_start
std.string.trim_end
std.string.to_lower
std.string.to_upper
std.string.builder
std.string.join
std.string.replace
std.string.starts_with
std.string.ends_with
std.string.contains
std.string.repeat
std.string.format

std.math.sqrt
std.math.exp
std.math.exp2
std.math.expm1
std.math.log
std.math.log1p
std.math.abs
std.math.sin
std.math.cos
std.math.tan
std.math.asin
std.math.acos
std.math.atan
std.math.atan2
std.math.sinh
std.math.cosh
std.math.tanh
std.math.asinh
std.math.acosh
std.math.atanh
std.math.pow
std.math.floor
std.math.ceil
std.math.round
std.math.trunc
std.math.log2
std.math.log10
std.math.hypot
std.math.min
std.math.max
std.math.sign
std.math.clamp
std.math.fmod
std.math.mod
std.math.is_nan
std.math.is_inf
std.math.is_finite
std.math.cbrt
std.math.erf
std.math.erfc
std.math.gamma
std.math.lgamma
std.math.copysign
std.math.nextafter
std.math.fma
std.math.gcd
std.math.lcm
std.math.isqrt
std.math.ipow
std.math.degrees
std.math.radians

std.tensor.zeros
std.tensor.full
std.tensor.from_list
std.tensor.copy
std.tensor.shape
std.tensor.rank
std.tensor.dtype
std.tensor.dtype_name
std.tensor.dtype_from_string
std.tensor.strides
std.tensor.numel
std.tensor.is_contiguous
std.tensor.get
std.tensor.set
std.tensor.set_many
std.tensor.set_slice
std.tensor.set_at
std.tensor.set_many_at
std.tensor.get_pair
std.tensor.set_pair
std.tensor.real
std.tensor.imag
std.tensor.conj
std.tensor.from_parts
std.tensor.to_list
std.tensor.slice
std.tensor.transpose
std.tensor.reshape
std.tensor.contiguous
std.tensor.astype
std.tensor.add
std.tensor.sub
std.tensor.mul
std.tensor.div
std.tensor.neg
std.tensor.scale
std.tensor.sum
std.tensor.mean
std.tensor.min
std.tensor.max
std.tensor.sum_axis
std.tensor.mean_axis
std.tensor.min_axis
std.tensor.max_axis
std.tensor.argmax
std.tensor.argmin
std.tensor.argmax_axis
std.tensor.argmin_axis
std.tensor.permute
std.tensor.squeeze
std.tensor.unsqueeze
std.tensor.slice_multi
std.tensor.at
std.tensor.take
std.tensor.abs
std.tensor.sqrt
std.tensor.exp
std.tensor.log
std.tensor.pow
std.tensor.atan2
std.tensor.where
std.tensor.clamp
std.tensor.to_bytes
std.tensor.from_bytes
std.tensor.rand
std.tensor.randn
std.tensor.randint
std.tensor.seed
std.tensor.sort
std.tensor.argsort
std.tensor.top_k
std.tensor.matmul
std.tensor.bmm
std.tensor.broadcast_to
std.tensor.concat
std.tensor.split
std.tensor.gather
std.tensor.quantize_symmetric
std.tensor.quantize_symmetric_axis
std.tensor.dequantize_symmetric
std.tensor.unfold2d
std.tensor.matmul_i8_scaled
std.tensor.equal
std.tensor.all_close
std.tensor.call
std.tensor.has_op
std.tensor.ops
std.tensor.plugin_load
std.tensor.plugin_unload
std.tensor.plugin_list
std.tensor.bind
std.tensor.call_bound
std.tensor.op_close
std.tensor.set_backend
std.tensor.clear_backend
std.tensor.backend
std.tensor.backends

std.console.write
std.console.write_line
std.console.print
std.console.print_line
std.console.read_line
std.console.input

std.io.read
std.io.write
std.io.write_all
std.io.write_text
std.io.flush
std.io.close
std.io.eof
std.io.readable
std.io.writable
std.io.seekable
std.io.seek
std.io.tell
std.io.read_exact
std.io.read_all
std.io.read_line
std.io.read_text
std.io.read_line_text
std.io.copy
std.io.buffered
std.io.read_async
std.io.read_exact_async
std.io.read_all_async
std.io.read_line_async
std.io.read_text_async
std.io.read_line_text_async
std.io.write_async
std.io.write_all_async
std.io.write_text_async
std.io.copy_async
std.io.flush_async
std.io.close_async

std.io.stdin
std.io.stdout
std.io.stderr

std.fs.read_bytes
std.fs.read_text
std.fs.write_bytes
std.fs.write_text
std.fs.append_bytes
std.fs.append_text
std.fs.exists
std.fs.open
std.fs.open_mode
std.fs.read_bytes_async
std.fs.read_text_async
std.fs.write_bytes_async
std.fs.write_text_async
std.fs.append_bytes_async
std.fs.append_text_async
std.fs.exists_async

std.process.command
std.process.command_status
std.process.run_command
std.process.spawn_command
std.process.spawn_pipe
std.process.io
std.process.run_entry
std.process.spawn_entry
std.process.run_function
std.process.spawn_function
std.process.result

std.type.kind_of
std.type.name
std.type.package_name
std.type.module_name
std.type.source

std.utils.range
std.utils.die

std.ref.set
std.ref.upgrade
std.ref.snapshot

std.meta.type_info
std.meta.fields
std.meta.variants
std.meta.methods
std.meta.protocols
std.meta.implements
std.meta.has_type
std.meta.has_method
std.meta.has_field
std.meta.has_variant
std.meta.field
std.meta.method
std.meta.variant
std.meta.generic_info
std.meta.type_args
std.meta.type_params

std.native
std.native.load
std.native.unload
std.module.dir
std.module.native

std.net.tcp_connect
std.net.tcp_listen
std.net.tcp_accept
std.net.tcp_send
std.net.tcp_recv
std.net.close
std.net.tcp_shutdown
std.net.connection_registry
std.net.resolve
std.net.address_family
std.net.local_addr
std.net.tcp_peer_addr
std.net.tcp_connect_async
std.net.tcp_listen_async
std.net.tcp_accept_async
std.net.tcp_send_async
std.net.tcp_recv_async
std.net.resolve_async
std.net.tcp_shutdown_async
std.net.udp_open
std.net.udp_bind
std.net.udp_sendto
std.net.udp_recvfrom
std.net.udp_set_broadcast
std.net.udp_set_multicast_loop
std.net.udp_set_ttl
std.net.udp_set_multicast_ttl
std.net.udp_set_membership
std.net.udp_bind_async
std.net.udp_sendto_async
std.net.udp_recvfrom_async

std.http.request
std.http.get
std.http.post
std.http.request_async
std.http.get_async
std.http.post_async
std.http.request_many
std.http.request_many_async
std.http.server
std.http.protocol
std.http.protocol_name
std.http.same_site
std.http.same_site_name
std.http.multipart
std.http.listen
std.http.listen_tls
std.http.h2_session
std.http.accept
std.http.accept_async
std.http.respond
std.http.respond_async
std.http.upgrade
std.http.cookies
std.http.read_body
std.http.close
std.http.json_response
std.http.json_error
std.http.set_cookie

std.tls.client
std.tls.server
std.tls.client_auth
std.tls.alpn
std.tls.reused
std.tls.peer_subject
std.tls.server_name

std.websocket.connect
std.websocket.connect_async
std.websocket.accept
std.websocket.send
std.websocket.send_async
std.websocket.receive
std.websocket.receive_async
std.websocket.ping
std.websocket.close

std.task.sleep
std.task.yield
std.task.in_fiber
std.task.scope
std.task.launch
std.task.wait
std.task.wait_all
std.task.cancel
std.task.done
std.task.detach
std.task.catch
std.task.try_wait
std.task.try_wait_all
std.task.retry
std.task.timeout
std.task.rate_limit
std.task.acquire
std.task.bounded_parallel_map

std.generator.next
std.generator.done
std.generator.close

std.result.ok
std.result.err
std.result.is_ok
std.result.is_err
std.result.unwrap
std.result.unwrap_or
std.result.value
std.result.error
std.result.capture

std.error.new
std.error.kind
std.error.message
std.error.location
std.error.trace
std.error.format_trace

std.assert.that
std.assert.schema

std.log.new
std.log.emit
std.log.enabled
std.log.levels
std.log.flush
std.log.set_level
std.log.format
std.log.output
std.log.timezone
std.log.on_error

std.ffi.open
std.ffi.close
std.ffi.call
std.ffi.call_async
std.ffi.call_address
std.ffi.call_variadic
std.ffi.buffer
std.ffi.buffer_len
std.ffi.buffer_bytes
std.ffi.buffer_free
std.ffi.struct
std.ffi.pointer
std.ffi.array
std.ffi.signature
std.ffi.new
std.ffi.alloc
std.ffi.ptr
std.ffi.deref
std.ffi.offset
std.ffi.cast
std.ffi.get
std.ffi.set
std.ffi.to_dict
std.ffi.sizeof
std.ffi.alignof
std.ffi.offsetof
std.ffi.address_of
std.ffi.callback
std.ffi.manifest
std.ffi.constant
std.ffi.symbol
std.ffi.string
std.ffi.variable
std.ffi.set_variable
std.ffi.retain
std.ffi.errno
std.ffi.set_errno
std.ffi.function
std.ffi.declare
std.ffi.type

std.bytes.length
std.bytes.get
std.bytes.slice
std.bytes.concat
std.bytes.builder
std.bytes.find
std.bytes.hex
std.bytes.from_hex
std.bytes.to_int
std.bytes.from_int
std.bytes.byte_order
std.bytes.to_string
std.bytes.from_string
std.bytes.from_char
std.bytes.to_char
std.bytes.from_f16
std.bytes.from_f32
std.bytes.from_f64
std.bytes.from_bf16
std.bytes.from_i32
std.bytes.from_byte

std.encoding.decode
std.encoding.encode
std.encoding.supports
std.encoding.error_mode

std.unicode.normalize
std.unicode.is_normalized
std.unicode.normalization_form
std.unicode.version
std.unicode.casefold

std.encoding.base64_encode
std.encoding.base64_decode
std.encoding.url_encode
std.encoding.url_decode

std.regex.match
std.regex.search
std.regex.find_all
std.regex.replace
std.regex.split

`search` / `find_all` 返回 `{text, start, end, groups[, named]}`：`groups` 是位置捕获组，`named` 只在 pattern 含命名捕获组时出现，形如 `{name: text}`，未参与匹配的组为 `null`。`start` / `end` 在 `u` flag 下按码点计数。`replace` 的替换参数可以是字符串（PCRE2 `$1` 形式）或函数 `func(match) -> string`，函数收到与 `search` 相同的 match dict。flags 参数可以是字符串 `"imu"`，也可以是 `std.regex.Flag.Caseless` 这样的 enum 或 `Flag.Caseless | Flag.Multiline` 组合出的集合。正则请使用原始字符串 `r"..."`。

std.time.now
std.time.now_ms
std.time.monotonic_ms
std.time.utc_offset
std.time.format
std.time.parse
std.time.sleep

std.random.seed
std.random.int
std.random.float
std.random.bytes
std.random.choice
std.random.shuffle
std.random.uuid

std.env.get
std.env.has
std.env.set
std.env.unset
std.env.all

std.sys.args
std.sys.script
std.sys.executable
std.sys.exit
std.sys.is_main
std.sys.os_info
std.sys.capabilities
std.sys.drain_requested
std.sys.drain_remaining_ms
std.sys.drain_expired
std.sys.drain_effective_timeout

std.gc.stats

std.crypto.sha256
std.crypto.hmac_sha256
std.crypto.sha256_bytes
std.crypto.hmac_sha256_bytes
std.password.hash
std.password.verify
std.db.open
std.db.exec
std.db.query
std.db.begin
std.db.commit
std.db.rollback
std.db.close
std.db.migrate
std.db.pool
std.db.drivers
std.db.available

std.compress.gzip
std.compress.gunzip
std.compress.zlib
std.compress.unzlib
std.compress.deflate
std.compress.inflate

std.fs.listdir
std.fs.mkdir
std.fs.remove
std.fs.rename
std.fs.stat
std.fs.cwd
std.fs.chdir
std.fs.copy
std.fs.which
std.fs.glob
std.fs.mkdtemp
std.fs.watch
std.fs.listdir_async
std.fs.mkdir_async
std.fs.remove_async
std.fs.rename_async
std.fs.stat_async
std.fs.copy_async
std.fs.which_async
std.fs.glob_async
std.fs.mkdtemp_async

std.process.run_command
std.process.spawn_command
std.process.spawn_pipe
std.process.io
std.process.run_entry
std.process.spawn_entry
std.process.run_function
std.process.spawn_function
std.process.result
std.process.wait
std.process.kill
std.process.close
std.process.pid
std.process.rss
std.process.children
std.process.tree_rss
std.process.stderr_mode

std.worker.pool
std.worker.call
std.worker.call_bytes
std.worker.map
std.worker.submit
std.worker.submit_bytes
std.worker.wait
std.worker.shutdown
std.worker.stats

std.thread.Channel
std.thread.Channel.unbounded
std.thread.mutex
std.thread.Message.from
std.thread.pool
std.thread.spawn_script
std.thread.spawn_source
std.thread.spawn_function
std.entry.encode
std.entry.encode_value
std.entry.decode_value
std.thread.spawn_entry
std.thread.debug_counts
std.thread.select
std.thread.try_broadcast
std.thread.broadcast
```

线程 / Channel / 进程相关句柄有静态类型标注：`worker_pool`、`worker_job`、
`thread`、`thread_message`、`thread_endpoint`、`thread_pool`、`thread_future`、
`process`、`process_io`、`process_pipe`。其中 `thread_endpoint` 可赋给能力类型
`endpoint`，`thread_future` / `worker_job` 可赋给 `job`，`process` 可赋给
`process_handle`；反向赋值不成立。`process_pipe` 同时属于 `stream`。

- `std.thread.Channel.unbounded` 是 `Channel` 的注册静态成员，等价于 `Channel(-1)`；
- `std.thread.mutex(value)` 创建跨线程共享的带锁单元：`lock(fn)` /
  `lock_timeout(fn, ms)` 独占执行并写回 `fn` 的返回值，`get()` 取副本，
  `set(v)` 替换，`acquire([timeout_ms])` 返回 guard（`value` / `set(v)` /
  `release()`），`wait(predicate[, timeout_ms])` / `notify()` / `notify_all()`
  提供条件等待。句柄可放在 `Message.from(payload, handles)` 的 handles 中
  传给其他线程，接收端通过 `ctx.handles` 使用；

`std.thread.mutex` 注意事项：

- `T` 必须是 data-only 值：闭包、`ref` / `weak` 会在构造时被拒绝；需要共享
  复杂对象时传句柄或使用 owner 线程协议；
- 锁内拿到的是 `T` 的副本：修改必须通过闭包返回值或 guard 的 `set(v)` 写回，
  只改副本不会生效；
- 不可重入：同一 fiber task 或线程再次加锁（含嵌套 `lock!` / guard）报
  `thread.mutex_reentrant`；
- 只在同一进程的线程之间共享，不支持跨进程；
- `lock(fn)` 在整个闭包执行期间持锁，包括闭包内的挂起（IO、`sleep`、
  `wait`）。临界区应短小，不要在锁内等待另一把可能反序的锁；
- 没有死锁检测：多把锁需要全局一致的加锁顺序；
- `wait(predicate[, timeout_ms])` 必须在持锁时调用，等待期间释放锁并在返回时
  重新持锁。`set()` 不会自动唤醒，改变 predicate 依赖的状态后必须调用
  `notify()` / `notify_all()`；不确定时使用超时；
- 超时报 `thread.mutex_timeout`；
- fiber 中竞争会 park 当前 fiber，不阻塞 worker 线程；普通线程阻塞在条件变量上；
- 优先使用 `lock(fn)`，或 `acquire()` 配合 `defer guard.release()`；guard 未释放
  时析构会自动解锁；
- `std.thread.spawn_script(script, message[, options])` 的 `options` 支持 `entry`
  和 `channel`：`channel` 为非负整数或 `-1`，子端注入 `ctx.handles["channel"]`，
  父端通过 `thread.channel` 访问；旧 `spawn_script_with_channel` 已删除；
- `std.thread.debug_counts()` 返回 `messages/channels/pairs/endpoints`
  诊断计数；Endpoint 失效后访问返回 `thread.handle_stale`；
- `std.gc.stats()` 返回当前线程的 GC 快照 dict：`collections`、
  `cleared_scopes`、`swept_cells`、`swept_refs`、`live_scopes`、
  `live_cells`、`live_function_values`、`live_refs`、`scope_budget`、
  `cell_budget`、`pending_scopes`、`stress`；
- `std.sys.capabilities()` 返回可追加的运行时能力快照，字段与旧
  `std.thread.capabilities()` 一致；只追加 key，不重命名或删除，不替代
  `std.sys.os_info()` 的静态平台信息。

规则：

- `std` 是内置包，不参与文件系统查找，也不需要满足目录名规则；
- `std` 名称保留，不能通过源码包覆盖；
- `std` 是语言级默认根绑定，无需 `import std;` 即可使用；显式 `import std;` 仍然合法且幂等；
- 默认导入只提供 `std` 这个根名字，不等于 `import std.*`：`std.list` / `std.math` / `std.type` 等模块及其中的函数都不会展开到全局，新增 std API 不会隐式改变已有脚本的全局空间；
- `std.*` 是规范形式；通过 `std.list`、`std.string` 等方式访问；
- 默认裸值是语言级固定白名单，目前只有 `list` / `dict` / `tuple` / `pair` / `input` / `print` / `println`；新增 std 函数不扩大这份白名单。`len` / `iter!` 已完全移除，`range` 与类型内省裸名也不再提供，分别使用 `std.utils.range` / `std.type.*`；
- 容器长度统一使用 `length()` 或 `std.*.length`，包括 `deque` / `heap` / `set`、`lru` 与 tuple / pair；`size()` 是不推荐使用的兼容别名（本阶段不产生类型警告）；迭代器长期主路径为 receiver `.iter()`（直接迭代）与 `std.iter.*`（通用惰性变换），`std.dict.iter_*` 与容器模块 `iter` 保留为兼容入口；不提供 `std.string.iter` / `std.bytes.iter` / `std.generator.iter`，string / bytes / generator 用 `.iter()` 或 `std.iter.elements`；不再提供 `.len()` / `std.utils.len` / `std.utils.iter!`；
- 数学、字符串、格式化、文件与 bytes 的旧全局函数（如 `find`、`split`、`bytes_*`、`file_*`）已移除，请改用对应的 `std.math` / `std.string` / `std.fs` / `std.bytes` 函数；
- `std` 导入得到的是命名空间副本，修改自己的副本不会污染内置缓存；
- 新函数只通过 `std.*` 提供，不再增加全局函数名；
- `std.list.slice` 的 `start` / `length` 不能为负数；
- `std.list.index` 找不到时返回 `-1`，`std.list.contains` 返回 `1` / `0`；
- `std.dict.get` 缺少键时返回 `null` 或提供的默认值；
- `std.list.reverse` / `std.list.sort` / `std.list.sort_by` / `std.list.append` 返回新 list，不修改参数；
- `std.list.append(xs, v)` 在 `xs = std.list.append(xs, v)` 形式下（VM/JIT 后端）使用 COW 原地增长，避免复制整个 list；`xs = xs + [v]` 同样处理；
- `s = s + "..."` / `s = s + 'c'` 在 VM 与 AST 下使用 COW 原地追加（100k 次约 20–26ms，改前约 680ms）；
- `std.list.builder()` 提供 O(1) 摊销的 `push` / `extend`，`build()` 每次返回独立 list；
- `std.string.builder()` 提供 O(1) 摊销的字符串拼接，`push` 接受 string 或 char；
- 排序稳定；`std.list.sort(xs)` / `std.list.sort_desc(xs)` 接受全数字、全字符串、全 `char`，或全部实现 `std.ops.Comparable.op_cmp` 的用户 struct/enum；`std.list.sort(xs, cmp)` 的显式比较器优先；
- 使用 `op_cmp` 排序时它必须返回 `int`，取负值表示小于、零表示相等、正值表示大于；
- 默认排序和 `sort_by` 中，`NaN` 永远排在最后；`char` / `byte` 按码点 / 数值排序；
- `std.list.sort_by(xs, key[, {"desc": true}])` 的 key 每个元素只调用一次；
- `std.list.is_sorted(xs[, cmp])` 返回 bool；
- `std.list.map` / `std.list.filter` / `std.list.reduce` 接收函数值，回调出错时中止；
- `std.list.reduce` 回调参数顺序是 `(accumulator, element)`；没有初始值时不能用于空 list；
- `std.dict.items` 返回 `[[key, value], ...]`；
- `std.dict.delete` 删除缺失键时返回原 dict 的副本；单次删除 O(n)（重建），批量删除请尽量一次构造；
- `std.dict.merge` 中右侧 dict 覆盖同名键；`dict` 的 `==` 使用哈希索引逐键比较，O(n)；
- `std.dict.index_by(xs, key_fn)` 返回新 dict，key 是 `key_fn(element)`，值是元素本身；重复 key 时后者覆盖值并保留首次出现位置；key 必须是合法 dict key；
- JSON 编码中 `deque` / `heap` / `set` 按数组输出；
- 循环拼接字符串是 O(n²)，建议用 list/deque 收集片段后 `std.string.join`；
- `std.json.parse` 把 JSON object 映射为 `dict`，key 一律是 `string`；参数可以是 `string` 或 `bytes`；
- `std.json.try_parse` 返回 `result`，非法 JSON 不会直接抛错；
- `std.json.stringify` 只接受 JSON 子集，dict key 必须是 `string`；
- JSON 整数在 int64 范围内映射为 `int`，否则映射为 `float`；重复 key 以最后一个为准；
- `std.json.stringify` 拒绝 `bytes`、`function`、`userdata`、`result`、`error` 和 `NaN` / `Inf`；
- `struct` 编码为普通 object，`enum` 编码为 `{"$enum":"Type.Variant","payload":{...}}`，`char` 编码为单字符字符串，`byte` 编码为整数；
- `std.string.join` 只接受字符串元素；
- `std.string.replace` 替换全部匹配，空查找串会报错；
- `std.string.contains` 返回 `1` / `0`；
- `std.string.repeat` 的次数不能为负数；
- `std.string.trim_start` / `trim_end` 只按 ASCII 空白裁剪；
- `std.string.to_lower` / `to_upper` 使用 Unicode 默认完整大小写映射（与 locale 无关）：`to_upper("ß")` 是 `SS`，`to_upper("ﬁ")` 是 `FI`，`to_lower("İ")` 是 `i` + `U+0307`，希腊文词尾 `Σ` 映射为 `ς`；输出长度可能变化，映射有损且不可逆；无效 UTF-8 报错；
- `std.unicode.casefold` 是完整大小写折叠，`ß` / `ẞ` / `SS` 都折叠为 `ss`，`ς` 折叠为 `σ`；结果可能变长，仅用于大小写不敏感比较，不用于展示；
- 大小写不敏感比较应先 NFC 归一化，再 `casefold`，再比较；`casefold` 本身不做归一化；
- 数学函数统一通过 `std.math` 提供，不再保留全局数学函数别名；
- `std.io` 提供文件和 socket 通用的流式读写与标准流句柄；控制台辅助已迁至 `std.console`，格式化使用 `std.string.format`；
- `std.fs` 只提供路径式文件读写、目录操作和 `open`；打开后的 `file` 通过 `std.io` 读写；
- `std.process` 提供命令执行和状态查询；
- `std.process.spawn_pipe(command[, options])` 返回 `{"process": <spawn_command dict>, "io": <process_io>}`，复用子进程已有的 stdin/stdout pipe；`process` 字段含 `handle` / `stdin` / `stdout`，可直接传给 `wait` / `kill` / `pid`；
- `process_io` 只提供 `write(bytes|string)` / `flush()` / `read_line([timeout_ms])` / `read_exact(size[, timeout_ms])` / `close()`；不再提供 `wait` / `kill` / `pid` / `process`，也不属于 `stream` 能力；`std.process.io(process_dict)` 借用现成进程 dict 的 `stdin` / `stdout`，进程生命周期仍由传入句柄管理；
- `std.process.wait(target[, timeout_ms[, options]])` 超时默认只报错、不终止子进程；显式传 `{"terminate_on_timeout": true}` 才发送 SIGTERM；调用方也可以在超时后自行 `std.process.kill(target)`，再 `wait` 回收；
- `std.type` 提供 `kind_of`、`name`、`package_name`、`module_name`、`source`；
- `std.ref` 提供 `ref` / `weak` 句柄的替换、升级和值快照；
- `std.meta` 提供只读类型反射，查询字段、变体、方法和 proto；
- `std.net` 提供同步和 task 形式异步的 TCP/DNS，数据使用 `bytes`，底层由 libuv 驱动；
- `std.net` 的阻塞操作支持可选 `timeout_ms`，超时是运行时错误；
- `std.net` 的 `local_addr` / `peer_addr` 返回 `address`、`port`、`family` 三项 dict，`family` 是 `std.net.AddressFamily`；
- `std.net.*_async` 返回同步版本的值，底层复用同一事件循环；
- `std.http` 提供统一 HTTP/1.1 / HTTP/2 客户端和统一服务端；客户端支持 sync 和 `*_async`；
- `std.tls` 提供基于 OpenSSL 的同步 TLS 流包装（可选）；
- task 网络操作的 `timeout_ms` 是操作自身超时，`std.task.wait` 的超时是等待超时；
- `std.task` 提供原生 task 句柄、等待、批量等待、取消和完成状态；
- task 是协作式调度的，只有在 `wait` / `wait_all` 或同步网络等待运行事件循环时才推进；
- `std.task.wait` / `wait_all` 超时不会取消 task，剩余 task 需要显式 `cancel`；
- 普通函数可以挂起和恢复；可用 `launch` 把函数作为独立 task 启动；
- `yield` 用于生成器；生成器通过 `std.generator.next` 拉取值，`std.generator.close` 关闭并清理；
- `std.result` 提供独立 result 值和错误捕获；
- `std.error` 提供独立 error 值和 `kind` / `message` 访问；
- `defer` 是块级清理语句，按 LIFO 执行；
- Ctrl-C 或超时中断时，`accept` / `recv` 保留 socket，`connect` / `send` 关闭当前 socket；
- `std.ffi` 使用 libffi 调用 C ABI 函数，支持整数、浮点数、`cstring`、`bytes` 输入和 `buffer` 输出；
- `std.ffi` 的 `u64` / `usize` 返回值必须在脚本 `int` 范围内，否则报错；
- `bytes` 传给 C 的是调用期间的临时副本，C 侧不能保存指针；
- `buffer` 的容量和写入边界由调用方保证，C 侧越界写入会破坏内存；
- `std.ffi` 是可选模块，缺少 libffi 时不可用；
- 网络 I/O 和 FFI 错误是运行时错误，可以通过 `on error` 或 `std.result.capture` 捕获；
- FFI 可以执行任意本地代码，默认不建议对不受信任脚本开放；
- `std.net` 暂不支持 TLS、HTTP；
- task 和生成器使用 Boost.Context 提供的有栈协程；
- `std.result.capture` 捕获同步 `fail` 和运行时错误；task 使用 `std.task.catch`；
- 显式 `std.generator.close(g)` 会执行生成器的 `defer`；被直接丢弃的挂起生成器不会执行，但会打印 warning；
- DNS 超时依赖 libuv 取消系统解析请求，极端情况下可能延迟返回；
- 内置函数以 `std.*` 为规范路径；默认裸值只有 `list` / `dict` / `tuple` / `pair` / `input` / `print` / `println`。
