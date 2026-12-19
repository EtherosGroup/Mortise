# stdlib 分层布局与迁移对照

> 本文件是标准库**目录布局**的权威说明与**旧→新迁移对照表**。
> 各库的 API 与用法见 [`docs/08`](../docs/08-内置注解与标准库.md) §4；库索引见 [`README.md`](README.md)。
>
> 布局按本文件生效：平铺的 `stdlib/mortise/lang/*.mortise` 改为按层组织的
> `stdlib/mortise/<层>/`，目录树即包树。

旧根目录 `stdlib/mortise/lang/`（平铺）→ 新根目录 `stdlib/mortise/`（分层，目录树 = 包树，Java 风格）。

编译器侧统一入口：`--stdlib stdlib/mortise`（`--stdlib` 递归收录子目录）。

## 包/层划分

| 层 | 包 | 对应 Java | 职责 |
| --- | --- | --- | --- |
| 核心 | `mortise.lang` | `java.lang` | 规范 §16.2 的 `String`，以及语言最基础的值运算（数学、位、缓冲、进程/时间原语） |
| 容器与算法 | `mortise.util` | `java.util` | 迭代协议、集合契约、泛型容器、排序、随机、哈希容器、日志 |
| 并发 | `mortise.util.concurrent` | `java.util.concurrent` | 协作式执行器 |
| 宿主 I/O | `mortise.io` | `java.io` / `java.nio` | 标准输入输出、文件系统、路径 |
| 文本 | `mortise.text` | `java.text` | char[] 字符串工具、数字格式化、编解码、UTF-8 |
| 时间 | `mortise.time` | `java.time` | UTC 日历换算与格式化 |
| 安全 | `mortise.security` | `java.security` | 非加密哈希与校验和 |
| 数据格式 | `mortise.data` | —（Java 无对应；本项目自定义） | JSON、CSV |
| 网络 | `mortise.net` | `java.net` | TCP/UDP 传输层 + HTTP/1.x 最小实现（同库同文件） |
| 架构 | `mortise.arch` | —（本项目自定义） | x86_64 编译器内建汇编入口（`mortise.arch.x86_64`，见 README） |

## 逐文件对照（30 个库文件，数量不变）

| 旧路径（相对 `stdlib/mortise/lang/`） | 新路径（相对 `stdlib/mortise/`） | 旧库路径 | 新库路径 |
| --- | --- | --- | --- |
| `String.mortise` | `lang/std.mortise` | `mortise.lang.std` | `mortise.lang.std`（规范 §16.2 固定 `package mortise.lang`） |
| `math.mortise` | `lang/math.mortise` | `mortise.lang.math` | `mortise.lang.math` |
| `bits.mortise` | `lang/bits.mortise` | `mortise.lang.bits` | `mortise.lang.bits` |
| `buffer.mortise` | `lang/buffer.mortise` | `mortise.lang.buffer` | `mortise.lang.buffer` |
| `os.mortise` | `lang/system.mortise` | `mortise.lang.os` | `mortise.lang.system` |
| `util/iterable.mortise` | `util/iterable.mortise` | `mortise.lang.util.iterable` | `mortise.util.iterable` |
| `util/collection.mortise` | `util/collection.mortise` | `mortise.lang.util.collection` | `mortise.util.collection` |
| `util/list.mortise` | `util/list.mortise` | `mortise.lang.util.list` | `mortise.util.list` |
| `stack.mortise` | `util/stack.mortise` | `mortise.lang.stack` | `mortise.util.stack` |
| `queue.mortise` | `util/queue.mortise` | `mortise.lang.queue` | `mortise.util.queue` |
| `deque.mortise` | `util/deque.mortise` | `mortise.lang.deque` | `mortise.util.deque` |
| `set.mortise` | `util/set.mortise` | `mortise.lang.set` | `mortise.util.set` |
| `map.mortise` | `util/map.mortise` | `mortise.lang.map` | `mortise.util.map` |
| `hashset.mortise` | `util/hashset.mortise` | `mortise.lang.hashset` | `mortise.util.hashset` |
| `hashmap.mortise` | `util/hashmap.mortise` | `mortise.lang.hashmap` | `mortise.util.hashmap` |
| `random.mortise` | `util/random.mortise` | `mortise.lang.random` | `mortise.util.random` |
| `sort.mortise` | `util/sort.mortise` | `mortise.lang.sort` | `mortise.util.sort` |
| `log.mortise` | `util/logging.mortise` | `mortise.lang.log` | `mortise.util.logging` |
| `util/executor.mortise` | `util/concurrent/executor.mortise` | `mortise.lang.util.executor` | `mortise.util.concurrent.executor` |
| `io.mortise` | `io/stdio.mortise` | `mortise.lang.io` | `mortise.io.stdio` |
| `fs.mortise` | `io/fs.mortise` | `mortise.lang.fs` | `mortise.io.fs` |
| `path.mortise` | `io/path.mortise` | `mortise.lang.path` | `mortise.io.path` |
| `strings.mortise` | `text/strings.mortise` | `mortise.lang.strings` | `mortise.text.strings` |
| `fmt.mortise` | `text/fmt.mortise` | `mortise.lang.fmt` | `mortise.text.fmt` |
| `codec.mortise` | `text/codec.mortise` | `mortise.lang.codec` | `mortise.text.codec` |
| `utf8.mortise` | `text/utf8.mortise` | `mortise.lang.utf8` | `mortise.text.utf8` |
| `time.mortise` | `time/calendar.mortise` | `mortise.lang.time` | `mortise.time.calendar` |
| `hash.mortise` | `security/hash.mortise` | `mortise.lang.hash` | `mortise.security.hash` |
| `json.mortise` | `data/json.mortise` | `mortise.lang.json` | `mortise.data.json` |
| `csv.mortise` | `data/csv.mortise` | `mortise.lang.csv` | `mortise.data.csv` |
| `net.mortise` | `net/socket.mortise` | `mortise.lang.net` | `mortise.net.socket` |

## 为什么 net 没有拆成两个库（重要，别改回去）

一度把 `net.mortise` 拆成 `net/socket.mortise`（`mortise.net.socket`）与
`net/http.mortise`（`mortise.net.http`）。**已回退**，原因：

`--gc` 的类裁剪判据是「类名是否被**其它**输入文件文本提及」。拆开后 http 文件里写着
`HttpRequest` / `TcpConn` / `SockAddr`，于是即使程序完全不用网络，这些传输类也会被
当作「被别的文件提及」而保留。实测：

| 示例 | 拆开（两文件） | 合并（单文件） | 预算 |
| --- | --- | --- | --- |
| wordcount | 56 666 B | 27 407 B | 40 960 B |
| grep | 57 049 B | 27 790 B | 51 200 B |
| jsoncfg | 83 105 B | 53 877 B | 81 920 B |

拆开时三个示例全部超预算（`test-size` 失败）。合并后恢复原值。
**结论：一个库放一个文件，不要把同一个库的成员分散到多个文件**（这也符合「库 = 命名空间」的语义）。

## 文件数

旧 30 个库文件 → 新 30 个库文件（**数量不变**，只是重新分目录、改名）。
`mortise.lang` 下只剩 5 个：`std` / `math` / `bits` / `buffer` / `system`。

上述 30 个为最初迁移的库；当前标准库为 **65 个可见库文件、11 个层**（另有 `mortise.arch.x86_64` 内建汇编入口，不属最初迁移表），清单见 [README](README.md)。

## 需要替换的机器路径

- `--stdlib` 参数：`stdlib/mortise/lang` → `stdlib/mortise`
- 单独列文件的构建：`stdlib/mortise/lang/xxx.mortise` → 按上表的新路径
- 编辑器标准库探测后缀：`["stdlib","mortise","lang"]` → `["stdlib","mortise"]`（且判定必须递归）
- 文档索引相对路径：`mortise/lang/xxx.mortise` → `mortise/<层>/xxx.mortise`
