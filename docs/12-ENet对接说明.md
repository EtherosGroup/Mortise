# 12 ENet 对接说明

ENet 依赖的宿主接口与选型。实现位于 `stdlib/mortise/`，回归夹具位于 `compiler/tests/stdlib/`。

## 12.1 时间

| 问题 | 结论 |
| --- | --- |
| `system.nowMs()` 的时钟 | **CLOCK_REALTIME**（墙钟）。`codegen.c` 的 `__sys_time_ms` 固定 `xor edi, edi` 后调 `clock_gettime(228)` |
| 单调时钟 | `system.nowMonoMs()` / `system.nowMonoNanos()`，`sys::invoke(228, 1, …)` 取 CLOCK_MONOTONIC；失败返回 -1 |
| 握手超时、重传、租约判定 | `nowMonoMs()`。墙钟被 NTP 调整时 `nowMs()` 会跳变，超时会提前触发或无限延长 |
| 绝对时间（日志、证书、持久化时间戳） | `nowMs()` |

已切换的库内超时：`PollLoop` 的 `after` / `runOnce` / `runFor`、`Stopwatch`、`Mutex.lockFor`、`Chan.sendFor` / `recvFor`、`Once.beginFor`。`Instant.instantNow()` 仍是墙钟（语义是 Unix 时间点）。

单调时钟起点为开机，毫秒值为小整数，不能当 Unix 时间戳写盘或跨进程比较。

## 12.2 安全随机

| API | 返回 | 说明 |
| --- | --- | --- |
| `csprng.randomBytes(u8[] out)` | 字节数 / 0（空数组）/ 负的 -errno | 填满整个数组 |
| `csprng.randomNew(s32 n)` | 新分配的 `u8[]` / null | 长度 n |
| `csprng.randomU64()` | u64 / 0（失败） | 8 字节大端组装 |

来源：`getrandom(2)`（`sys::invoke(318)`）循环补齐，EINTR 重试；内核返回 ENOSYS(38) 或被 seccomp 拒绝 EPERM(1) 时回退 `/dev/urandom`。错误码与 `net.socket` 同一约定。

`mortise.util.random.Rng` 是 xorshift64 确定性序列，不用于 nonce、密钥、握手挑战。

## 12.3 常量时间比较

| API | 用途 |
| --- | --- |
| `consttime.secureEq(u8[] a, u8[] b)` | 整段比较 |
| `consttime.secureEqN(u8[] a, u8[] b, s32 n)` | 前 n 字节（包内 MAC 字段） |
| `consttime.secureEqChars` / `secureEqCharsN` | `char[]` 版本 |

逐字节 XOR 累积，跑满全程；长度不同立即 false（长度不按秘密处理）。HMAC 校验用 `hmacVerifyRaw`，AEAD tag 校验已由 `chacha20.aeadOpen` 内部做定长常量时间比较。

## 12.4 HMAC

| API | 输出 |
| --- | --- |
| `hmac.hmacSha256(char[] key, char[] message, char[] out)` | 64 个小写十六进制字符 |
| `hmac.hmacSha256Raw(char[] …)` / `hmacSha256Raw(u8[] …)` | 32 字节原始 MAC |
| `hmac.hmacVerifyRaw(char[] …)` / `hmacVerifyRaw(u8[] …)` | bool，常量时间比较前 32 字节 |

密钥 >64 字节先 SHA-256；ipad/opad 固定 64 字节；u8 重载在进入核心前转成 `char[]`（字节值不变）。

握手认证有两条可用路径：`hmacSha256Raw` 输出 32 字节直接比，或派生 AEAD key 后由 `aeadSeal` / `aeadOpen` 一并认证加密。

## 12.5 信号

语言没有函数指针，内核 handler 里不能执行 Mortise 代码；异步信号上下文里刷日志、关 fd 也超出 async-signal-safe 允许范围。接收路径是**先屏蔽、再同步取**：

| API | 说明 |
| --- | --- |
| `SigSet` | 内核 8 字节掩码：`add` / `remove` / `has` / `clear` / `block` / `unblock` / `setMask` |
| `SignalFd(SigSet&)` | `signalfd4`，fd 可直接交给 `PollLoop.watch(fd, POLLIN, handler)` |
| `SignalFd.take()` | 非阻塞取一个信号：编号 / 0 / 负的 -errno |
| `SignalFd.wait(ms)` | poll + take：编号 / 0（超时或 EINTR）/ 负的 -errno；`ms < 0` 一直等 |
| `waitSignal(SigSet&, ms)` | `rt_sigtimedwait` 同步等待，适合专用线程 |
| `ignore(sig)` | 设置 SIG_IGN（SIGPIPE） |

总线进程的收尾序列：

1. `SigSet` 加入 SIGTERM、SIGINT，`block()`（在创建其它线程之前）
2. 建 `SignalFd`，把 fd 注册进 `PollLoop`
3. handler 里 `take()`；收到 SIGTERM / SIGINT 置停止标志，不再读新请求
4. 事件循环退出后按序关监听 fd、刷日志、关连接

`systemd` 的 `systemctl stop` 发 SIGTERM；终端 Ctrl-C 发 SIGINT；两条路径同一处理。`SIGKILL` / `SIGSTOP` 不能屏蔽。socket 代码已用 `MSG_NOSIGNAL`；写其它已关闭 fd 时 SIGPIPE 默认终止进程，处置用 `ignore(SIGPIPE())`。

## 12.6 socket errno

`socket.mortise` 提供与 Linux x86_64 数值一致的常量，业务代码不写字面量：

`EAGAIN`（11）/ `EWOULDBLOCK`（11）/ `EINTR`（4）/ `EINPROGRESS`（115）/ `EALREADY`（114）/ `ECONNRESET`（104）/ `ECONNABORTED`（103）/ `ECONNREFUSED`（111）/ `ETIMEDOUT`（110）/ `EPIPE`（32）/ `ENOTCONN`（107）/ `ENETUNREACH`（101）/ `ENETDOWN`（100）/ `EADDRINUSE`（98）/ `EADDRNOTAVAIL`（99）/ `EMFILE`（24）/ `ENOSPC`（28）/ `ENOSYS`（38）/ `ENOBUFS`（105）/ `ESHUTDOWN`（108）/ `EINVAL`（22）/ `EACCES`（13）/ `EBADF`（9）/ `EPERM`（1）/ `ENOENT`（2）/ `EIO`（5）/ `EFAULT`（14）/ `EEXIST`（17）。

判断 `isErr(v)`，取码 `errnoOf(v)`，名字 `errName(e)`（未收录值返回 `"ERR"`）。非阻塞 connect 返回 1 表示 EINPROGRESS；之后用 `connectCheck()` 取最终结果。

## 12.7 配置格式

选 **JSON**，不新增 YAML 解析器。

| 依据 | 事实 |
| --- | --- |
| 读 | `data.json`（`valueOf` / `hasKey` / `intValue` / `int64Value` / `boolValue` / `f64Value`）、`data.jsonpath`（`a.b[2].c`） |
| 写 | `data.jsonwriter`（扁平对象/数组）、`data.jsontree`（嵌套） |
| 简单键值 | `data.ini` 已有读/写/删，适合无嵌套的小配置 |
| YAML 成本 | YAML 1.2 需要锚点/别名、标签、多文档、折叠块与多种标量推断；解析器与错误定位都远超当前标准库规模，ENet 配置用不到这些特性 |

ENet 配置：单个 JSON 对象，字段平铺或一层嵌套；启动时用 `jsonPath*` 读，缺键走默认值；JSON 不支持注释，说明写进 `"doc"` 字段或随包 README。

## 12.8 日志

| 项 | 内容 |
| --- | --- |
| 级别 | `logging.Level`：Debug(0) / Info(1) / Warn(2) / Error(3)；`min` 过滤 |
| 构造 | `Logger(Level, char[] tag)`（stderr）/ `Logger(Level, char[], s32 fd)` / `Logger(Level, char[], s32 fd, bool timestamps)` |
| 文件输出 | 传 fd：`fs.openAppend(path)` 的返回值；stdout 用 1，stderr 用 2 |
| 时间戳 | `timestamps = true` 时前缀为毫秒墙钟，例 `[1712345678901 INFO app] message` |
| 格式 | `[LEVEL tag] message\n`；tag 为空时 `[LEVEL] message\n` |
| 写 | `sys::write` 循环补齐部分写，EINTR 重试；不加锁 |

ENet 输出：`Logger.info` / `warn` / `error` 替代 `println`；启动时建一个 `Logger`，`min` 由配置控制。多线程写同一个 fd 时由调用方串行化（`Logger` 内部无锁）。

## 12.9 回归

| 夹具 | 覆盖 |
| --- | --- |
| `system_mono` | CLOCK_MONOTONIC 前进、墙钟区别、纳秒 |
| `csprng` | getrandom 填充、两轮互异、空数组、`randomNew` / `randomU64` |
| `consttime` | 整段/定长、长度不等、char 版本 |
| `hmac_raw` | RFC 4231 原始 32 字节向量、u8 重载、校验改一位失败 |
| `signals` | SIGPIPE 忽略、signalfd 收 SIGTERM、sigtimedwait 收 SIGUSR1、超时 |
| `socket_errno` | 常量数值与 `errName` |
| `logging_fd` | 文件 fd、时间戳前缀、级别过滤 |
