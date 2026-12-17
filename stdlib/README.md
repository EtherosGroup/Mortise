# stdlib —— Mortise 随附标准库

标准库根目录是 `stdlib/mortise/`，**目录树就是包树**（Java 风格分层）：每个层目录对应一个 `package`，
层内每个 `.mortise` 文件是一个 `library namespace`，库路径为 `mortise.<层>.<库名>`。
编译器侧的统一入口是 `--stdlib <仓库>/stdlib/mortise`（`--stdlib` 递归收录子目录，第 905 轮）。

共 **65 个库文件、11 个层**（其中 `mortise.util.concurrent` 是 `mortise.util` 的子包）。
规范库只有两个：`mortise.lang.std`（规范 §3.5 / §16.2 的 `String`）与 `mortise.io.stdio`（Linux 宿主 I/O）；
其余全部是**实现扩展**（规范未定义，随编译器分发）。

## 层总览

| 层 | 包 | 对应 Java 包 | 库数 |
| --- | --- | --- | ---: |
| 核心 | `mortise.lang` | `java.lang` | 8 |
| 容器与算法 | `mortise.util` | `java.util` | 19 |
| 并发 | `mortise.util.concurrent` | `java.util.concurrent` | 3 |
| 宿主 I/O | `mortise.io` | `java.io` / `java.nio` | 3 |
| 文本 | `mortise.text` | `java.text` | 8 |
| 时间 | `mortise.time` | `java.time` | 4 |
| 安全 | `mortise.security` | `java.security` | 5 |
| 数据格式 | `mortise.data` | —（Java 无对应，本项目自定义） | 7 |
| 网络 | `mortise.net` | `java.net` | 2 |
| 数学统计 | `mortise.math` | —（Python `statistics` / numpy 风格，本项目自定义） | 5 |
| 架构 | `mortise.arch` | —（本项目自定义） | 1 |

**一个库 = 一个文件 = 一个 namespace**：同一个库的成员不拆到多个文件。
`--gc` 裁剪类的判据是「类名是否被**其它**输入文件文本提及」，拆开会让完全不使用该库的程序也保留整组类
（`net` 保持单文件即因此；实测见 [`LAYOUT.md`](LAYOUT.md)）。

## 按层索引

「文件」列是相对标准库根目录 `stdlib/mortise/` 的写法；「库路径」即 `import` 时写的名字。

### 核心层 `mortise.lang`

对应 `java.lang`。规范 §16.2 固定 `String` 的包名必须是 `mortise.lang`，核心层其余库也留在该包内
（8 个文件共用 `package mortise.lang;`，命名空间各不相同）。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/lang/std.mortise` | `mortise.lang.std` | 规范 §16.2 的 `String` 类：`char[]` 互转（`from` / `transform`）、`length` / `empty` / `at` / `equals` / `equalsChars` / `concat` / `startsWith` |
| `mortise/lang/math.mortise` | `mortise.lang.math` | 数学：`abs` / `min` / `max` / `clamp` / `sign` / `gcd` / `powI`（s32）、`abs64` 等（s64）、`sqrtF64` / `powF64` / `floor` / `ceil` / `round` / `trunc` / `fract`（f64 与 f32），以及超越函数与 IEEE 特殊值判定 |
| `mortise/lang/bits.mortise` | `mortise.lang.bits` | `u64` 位运算：`popCount` / `leadingZeros` / `trailingZeros` / `rotl` / `rotr` / `bswap32` / `isPow2` / `nextPow2` / `parity` / `gcd64` 等 |
| `mortise/lang/buffer.mortise` | `mortise.lang.buffer` | `CharBuffer`：动态增长 `char[]`，`append` / `appendChar` / `appendInt` / `appendInt64` / `appendUInt` / `appendBool` / `insertAt` / `insertStringAt` / `removeAt` / `toArray` |
| `mortise/lang/system.mortise` | `mortise.lang.system` | 宿主进程/时间：`getpid` / `now` / `nowMs`（CLOCK_REALTIME）/ `nowMonoMs` / `nowMonoNanos`（CLOCK_MONOTONIC）/ `sleep`；argv：`argsCount` / `argAt` / `argEquals` / `hasArg`；环境变量 `getenv` / `hasEnv` / `getenvInt` / `getenvBool`（原 `os` 库） |
| `mortise/lang/process.mortise` | `mortise.lang.process` | 宿主进程管理：`spawn` / `spawnIo` / `wait` / `waitFor` / `poll` / `kill` / `killGroup` / `chdir` / `getcwd` / `run` / `runCaptured` / `runCapturedIn` + 状态字解码 `exited` / `exitCode` / `termSig`；fork/execve/wait4/kill/setpgid/dup2 直发系统调用；0 成功、负 -errno；子进程非零退出不算 API 失败；argv 为 `'\0'` 分隔参数块、不含程序名；子进程单独成组，`waitFor` 超时按组杀 |
| `mortise/lang/signals.mortise` | `mortise.lang.signals` | 信号接收：`SigSet`（`add` / `remove` / `has` / `clear` / `block` / `unblock` / `setMask`）+ `SignalFd`（signalfd4：`take` / `wait` / `close`）+ `waitSignal`（sigtimedwait）+ `ignore`；常量 `SIGINT` / `SIGTERM` / `SIGPIPE` 等 |
| `mortise/lang/arrays.mortise` | `mortise.lang.arrays` | 数组工具：`s32[]`（`sizeInts` / `equalsInts` / `indexOfInt` / `lastIndexOfInt` / `fillInts` / `fillRangeInts` / `copyInts` / `copyIntsN` / `reverseInts` / `sumInts` / `minInts` / `maxInts` / `binarySearchInts`）、`s64[]`（`size64` / `equals64` / `indexOf64` / `fill64` / `copy64` / `reverse64` / `sum64` / `min64` / `max64`）、`char[]`（`sizeChars` / `equalsChars` / `indexOfChar` / `lastIndexOfChar` / `fillChars` / `copyChars` / `reverseChars`）、`f64[]`（`sizeF64` / `equalsF64` / `indexOfF64` / `fillF64` / `fillRangeF64` / `copyF64` / `copyF64N` / `reverseF64` / `sumF64` / `minF64` / `maxF64`）、`u8[]`（`sizeU8` / `equalsU8` / `indexOfU8` / `fillU8` / `copyU8` / `reverseU8` / `sumU8`→u64）、`bool[]`（`sizeBools` / `equalsBools` / `indexOfBool` / `fillBools` / `copyBools` / `reverseBools` / `countBools` / `anyBools` / `allBools`）；`size*` 返回 `usize`（长度/个数），下标/查找返回 `s32`；空数组 sum/min/max = 0（f64 为 0.0），bool 空数组 any=false / all=true；回归 `tests/stdlib/arrays` / `arrays2` |

### 容器与算法层 `mortise.util`

对应 `java.util`。迭代/集合契约、泛型容器、哈希容器、排序、随机与分级日志，19 个文件共用 `package mortise.util;`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/util/iterable.mortise` | `mortise.util.iterable` | 迭代协议 `Iterable<T>`：`iteration T;` 纯声明，实现类用 `override iteration T` 返回 `T[]`，于是 `foreach` 可遍历该类实例；经接口静态类型遍历走虚表槽 `__iteration`（真虚调用） |
| `mortise/util/collection.mortise` | `mortise.util.collection` | 集合契约 `Collection<E>`：`usize size()` / `bool isEmpty()` / `bool add(E)` / `bool contains(E)` / `ssize indexOf(E)`（`-1` 未找到）/ `bool eraseAt(ssize)`。**长度 `usize`、下标与哨兵 `ssize`**。用 `eraseAt` 而非 `removeAt`（语言无重载，容器的 `removeAt` 返回元素）；**不继承 `Iterable<E>`** |
| `mortise/util/list.mortise` | `mortise.util.list` | **`interface List<T>`**（契约，继承 `Collection<T>`）：`get`/`set`/`push`/`pushGrow`/`pop`/`insertAt`/`removeAt`/`indexOf`/`lastIndexOf`/`contains`/`reverse`/`clear`/`iteration`；**`class ArrayList<T>`**（实现，堆数组 + 显式容量）：另有 `capacity`/`isFull`/`reserve`/`at`/`itemPtr` 与 `size`/`isEmpty`/`add`/`eraseAt` |
| `mortise/util/stack.mortise` | `mortise.util.stack` | `Stack<T>`：`push` / `pop` / `top`（栈顶引用）/ `topPtr`（栈顶指针）/ `reserve` / `pushGrow` |
| `mortise/util/queue.mortise` | `mortise.util.queue` | `Queue<T>`：环形 FIFO，`push` / `pop` / `front`（队首引用）/ `frontPtr`（队首指针）/ `reserve` / `pushGrow` |
| `mortise/util/deque.mortise` | `mortise.util.deque` | `Deque<T>`：双端队列，`pushBack` / `pushFront` / `popFront` / `popBack` / `at`（引用）/ `itemPtr`（指针）+ grow 变体 |
| `mortise/util/set.mortise` | `mortise.util.set` | `Set<T>`：线性查找集合，`add` / `remove` / `contains` / `at`（引用）/ `itemPtr`（指针）/ `reserve` / `addGrow` / `sort` |
| `mortise/util/map.mortise` | `mortise.util.map` | `Map<K,V>`：并行数组映射，`put` / `reserve` / `putGrow` / `getOrDefault` / `valueRef`（按键值引用）/ `valuePtr`（按键值指针） |
| `mortise/util/hashset.mortise` | `mortise.util.hashset` | `IntHashSet`：开放寻址（线性探测 + 墓碑），负载 70% 自动倍增 |
| `mortise/util/hashmap.mortise` | `mortise.util.hashmap` | `IntHashMap`：s32→s32 开放寻址映射，负载 70% 自动倍增；迭代 `nextFilled` / `keyAt` / `valueAt` |
| `mortise/util/sort.mortise` | `mortise.util.sort` | 排序/查找：`sortInts` / `sortIntsDesc` / `sort64` / `sort64Desc` / `sortChars` / `sortCharsDesc` / `sortF64` / `sortF64Desc` / `sortF32` / `sortF32Desc`、`binarySearch*`（s32/s64/char/f64）、`isSorted*`（含 `*Desc` 降序判定）、`min*` / `max*`；小数组（<16）插入排序 + 大数组 Hoare 分区原地快排（平均 O(n log n)、无额外堆分配，最坏 O(n²)）；回归 `tests/stdlib/sort_big` |
| `mortise/util/random.mortise` | `mortise.util.random` | 确定性伪随机 `Rng`：`next` / `nextInt` / `nextIntRange` / `nextFloat` / `nextBelow` / `shuffleInts` / `shuffle64` / `shuffleF64` / `pickInt` / `pickInt64` / `pickChar`（可复现种子） |
| `mortise/util/logging.mortise` | `mortise.util.logging` | 分级日志：`Level`（Debug/Info/Warn/Error）+ `Logger(min, tag)` / `Logger(min, tag, fd)` / `Logger(min, tag, fd, timestamps)` 的 `debug` / `info` / `warn` / `error` / `log`（默认 stderr，`[LEVEL tag] msg`；时间戳为毫秒墙钟；低于 min 过滤）+ `levelName` / `levelValue`（原 `log` 库） |
| `mortise/util/bitbuffer.mortise` | `mortise.util.bitbuffer` | 位读写：`BitWriter`（固定容量 u8[]、LSB-first；`write(u32, 0..32)` → bool、容量不足 false；`bitLength`/`byteLength`/`capacityBytes`/`clear`/`copyTo(char[])` → 字节数或 -1）与 `BitReader`（借用 u8[]+位长；`read(s32, u32*)` → bool、越界 false；`bitLength`/`position`/`remaining`）；不扩容/无对齐/无 seek |
| `mortise/util/bytering.mortise` | `mortise.util.bytering` | 定长 u8 环形缓冲 `ByteRing`：构造 `ByteRing(capacity)`（<1 按 1）；`capacity`/`size`/`free`/`isEmpty`/`isFull`/`clear`；`push`（满 false）/`pop`/`peek`（空 false）；`peekAt(offset, u8*)`（相对 head 窥视，越界 false）/`skip(n)`（丢弃并返回实际数）；`write`/`writeAll` 部分写返回实际数、`read` 部分读返回实际数、`readFull(dst)` 返回是否填满（dst 空 true）；固定容量、不扩容（`ringbuffer` 与示例词干冲突，库名用 bytering；回归 `bytering` / `ringbuffer2`） |
| `mortise/util/strmap.mortise` | `mortise.util.strmap` | 字符串→s32 映射 `StrIntMap`（**线性扫描 O(n)，小配置表**）：构造 `StrIntMap(capacity)`；`put`（已存在更新）/`get(key, fallback)`/`containsKey`/`remove`（保持插入顺序）/`size`/`isEmpty`/`capacity`/`reserve`/`clear`；键复制到内部扁平 char 区（不依赖 `String`） |
| `mortise/util/heap.mortise` | `mortise.util.heap` | 二叉堆 `IntHeap`（s32）/ `Int64Heap`（s64）/ `F64Heap`（f64，NaN 行为未定义）：构造 `XHeap(cap)`（小根）/ `XHeap(cap, maxFirst)`（大根）；`push`/`peek`（空堆 0 / 0.0）/`pop`（空堆 0 / 0.0）/`tryPop(T* out)`/`size`/`isEmpty`/`capacity`/`clear`；允许重复值、按需倍增；回归 `tests/stdlib/heap` / `heap2` |
| `mortise/util/bitset.mortise` | `mortise.util.bitset` | 动态位集合 `BitSet`（u64 字数组按需倍增）：`set`/`clear`/`flip`/`get`/`clearAll`/`cardinality`/`isEmpty`/`length`/`nextSetBit`（→ssize，无 -1）/`or`/`and`/`xor`/`andNot`/`equals`；位下标 usize，构造 `BitSet(initialBits)` / `BitSet()` |
| `mortise/util/uuid.mortise` | `mortise.util.uuid` | UUID v4：`uuidV4(Rng& rng)` / `uuidV4FromSeed(u64 seed)`，返回 36 字符 `char[]`（8-4-4-4-12、version 4 / variant 10xx；非密码学安全，同种子可复现） |

### 并发层 `mortise.util.concurrent`

对应 `java.util.concurrent`，是 `mortise.util` 的子包。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/util/concurrent/executor.mortise` | `mortise.util.concurrent.executor` | 协作式执行器（**单线程、确定性**）：`Task` 接口（`bool step()` 推进一步，返回 true = 完成）+ `Executor`（`spawn` / `pending` / `runOnce` / `runToCompletion(maxRounds)`）。轮转调度，任务自己决定让出粒度；* 
| `mortise/util/concurrent/thread.mortise` | `mortise.util.concurrent.thread` | **动态 OS 线程 + 同步原语**：`ThreadSafe` 标记接口（`Runnable extends ThreadSafe`）+ `ThreadStatus` + `Thread<T require Runnable>`（`start` / `join` / `take`，move 任务、析构自动 join；栈大小默认 OS `RLIMIT_STACK`、可指定）；原子包装 `AtomicBool` / `AtomicI32` / `AtomicI64` / `AtomicU64` / `AtomicUsize`（`load` / `store` / `fetch*` / `swap` / `compareAndSet`，顺序一致）；`Mutex<T>` **futex 阻塞锁**（三态；`lock` / `lockFor(ms)` / `tryLock` / `acquire` / `release`）+ `MutexGuard<T>`（`valuePtr` / `unlock` / `relock` / `isLocked`）；`Condvar<T>`（`wait` / `waitFor(ms)` / `notifyOne` / `notifyAll`，futex 阻塞、允许伪唤醒）；固定大小线程池 `ThreadPool`（`submit` / `size` / `capacity` / `workers` / `completed` / `shutdown` / `join`）；读写锁 `RwLock`（`readLock` / `writeLock` / `try*`，写优先）+ 一次性初始化 `Once`（`begin` / `finish` / `beginFor`）；有界通道 `Chan<T require ThreadSafe>`（`send` / `sendFor` / `trySend` / `recv` / `recvFor` / `tryRecv` / `close` / `size` / `capacity` / `isClosed`，满/空阻塞，close 唤醒等待方）；raw `sys::futexWait` / `futexWaitTimeout` / `futexWake`（见 docs/08 §4.3.2、docs/11 附十一/附十二） |
| `mortise/util/concurrent/co.mortise` | `mortise.util.concurrent.co` | **栈式协程**（协作式、单线程，第 1029 轮）：`CoTask` 接口（`run()`）+ `Coroutine(task[, stackSize])`（默认 64 KiB 栈；`resume` / `finished` / `ok`，析构 coFree）+ `Sched(capacity)`（`add` / `runOnce` / `runToCompletion` / `pending` / `yieldNow`，轮转让出）+ `coRunTask`；底层 `sys::coCreate` / `coResume` / `coYield` / `coFree` |

### 宿主 I/O 层 `mortise.io`

对应 `java.io` / `java.nio`，3 个文件共用 `package mortise.io;`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/io/stdio.mortise` | `mortise.io.stdio` | Linux 宿主 I/O：输出为**重载** `print` / `println`（`char[]`、`char[] , s32`、`char`、`bool`、各整型宽度、`f32`、`f64`；`println()` 仅换行），另有 `newline()`、`printHex` / `printlnHex`；输入（stdin）`read` / `readChar` / `readLine` / `readInt` / `readInt64` / `readUInt64` / `readToken`（依赖编译器内建 `sys::write` / `sys::read`）（原 `io` 库；第 946 轮删除旧名 `printInt` / `printlnInt` 等，见 docs/08 §4.4.1） |
| `mortise/io/fs.mortise` | `mortise.io.fs` | Linux 宿主文件读写：`openRead` / `openWrite` / `openAppend` / `close` / `readInto` / `writeAll` / `readFileInto` / `readFile` / `writeFile` / `appendFile` / `exists` / `size` / `remove` / `rename` / `mkdir` / `rmdir` / `mkdirAll` / `isDir` / `isFile` / `listDir` / `listDirSorted` / `copyFile`；元数据 `Stat`（`size` / `mtimeMs` / `mode` / `isDir` / `isFile` / `isLink`）与 `stat`（跟随符号链接）/ `lstat`（不跟随）、递归遍历 `walk`（普通文件、字节序、不下钻符号链接、空间不足 -1）、递归删除 `removeAll`（不存在算成功）（依赖 `sys::open`/`close`/`unlink`/`rename`/`lseek`/`mkdir`/`rmdir`/`getdents`；新建文件 0644、目录 0755） |
| `mortise/io/path.mortise` | `mortise.io.path` | POSIX 风格路径工具：`join` / `dirname` / `basename` / `extension` / `stem` / `stripExtension` / `withExtension` / `normalize` / `isAbsolute` / `endsWithSlash`（纯字符串、返回新堆数组） |

### 文本层 `mortise.text`

对应 `java.text`，8 个文件共用 `package mortise.text;`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/text/strings.mortise` | `mortise.text.strings` | `char[]` 工具：`trim` / `substring` / `repeat` / `toUpperAll` / `replaceChar` / `replaceAll` / `padLeft` / `padRight` / `padCenter` / `countSubstring` / `lastIndexOf` / `splitCount` / `splitAt` / `splitFirst` / `splitLast`、`equalsIgnoreCase` / `compareIgnoreCase` / `startsWithIgnoreCase`（忽略 ASCII 大小写）、`isEmpty` / `countLines` / `lineAt` / `indexOfFrom` 等（返回新堆数组） |
| `mortise/text/fmt.mortise` | `mortise.text.fmt` | 数字格式化：`formatInt` / `formatUInt` / `formatHex` / `formatBool` / `formatF64` / `formatUIntBase` / `formatIntBase`（任意进制 2–36）、`parseInt` / `parseInt64` / `parseUInt64` / `parseF64` / `parseBool` / `tryParseBool` / `tryParseHex` |
| `mortise/text/codec.mortise` | `mortise.text.codec` | 编解码：`hexEncode` / `hexEncodeUpper` / `hexDecode` / `isHex` / `base64Encode` / `base64Decode`（RFC 4648 标准字母表；缓冲不足/非法输入 -1）；第 813 轮 URL-safe `base64UrlEncode` / `base64UrlDecode`（`-`/`_` 字母表，解码兼容省略填充） |
| `mortise/text/template.mortise` | `mortise.text.template` | 简单占位符替换 `renderOne(tpl, key, value)` → 新 char[]（替换所有 `{{key}}`、不递归 value、空 key 匹配 `{{}}`、缺失 `}}` 不替换、无匹配返回原文副本；一次一个 key，无转义/条件/循环） |
| `mortise/text/casing.mortise` | `mortise.text.casing` | 标识符大小写转换：`toCamel` / `toPascal` / `toSnake` / `toKebab` / `toUpperSnake`（返回新 char[]；分隔符 `_`/`-`/空白 + 驼峰边界分词；连续大写当一个词；空串空数组；ASCII-only） |
| `mortise/text/html.mortise` | `mortise.text.html` | HTML 实体转义/反转义：`escape(in, out)`（& < > " ' → &amp; &lt; &gt; &quot; &#39;，返回写入长度，缓冲不足 -1）/ `unescape(in, out)`（命名实体 + 十进制/十六进制数字实体；未知/不完整原样保留；非 BMP → '?'）/ `escapeNew` / `unescapeNew`（返回新堆数组） |
| `mortise/text/regex.mortise` | `mortise.text.regex` | 小型正则：`regexFind`（最早匹配起点，-1）/ `regexContains` / `regexFullMatch`（锚定整串）；支持字面量、`.`、`* + ?`、`{m}`/`{m,}`/`{m,n}`（贪婪，n 省略=无上限）、`[abc]`/`[a-z]`/`[^...]`、`^`/`$`、**顶层备选 `a|b`**（`\|` 字面、`[|]` 类内、空备选；每备选独立锚定；取最早位置）、`\d`/`\w`/`\s`、反斜杠转义；非法量词按字面量；不支持分组/嵌套选择/反向引用/捕获/多行/懒惰量词；递归回溯、无动态分配 |
| `mortise/text/utf8.mortise` | `mortise.text.utf8` | UTF-8：`encode` / `decode` / `toCodepoints` / `fromCodepoints` / `charCount` / `isValid` / `sliceCodepoints`（按码点切片） |

### 时间层 `mortise.time`

对应 `java.time`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/time/instant.mortise` | `mortise.time.instant` | Unix 时间点 `Instant`：`seconds`+`nanos`（nanos∈[0,1e9)）、两个构造器、`toMillis`/`before`/`after`/`compareTo`/`plusNanos(s64)`/`minusNanos(s64)`/`plusSeconds(s64)`/`plusMillis(s64)`/`millisSince(Instant&)→s64`/`formatIso(char[])`（UTC 20 字符带 Z；复用 calendar，不引用 Duration）；顶层 `instantNow()`（sys::timeMs，毫秒精度）/`instantFromIso(char[])`（复用 calendar.parseIso） |
| `mortise/time/format.mortise` | `mortise.time.format` | 日期时间模式格式化：`formatPattern(unixSec, pattern, out)` → 写入长度（缓冲不足 -1、年份越界 -1）；token `YYYY`/`MM`/`DD`/`hh`/`mm`/`ss`，其它字符原样，反斜杠转义下一字符；UTC，依赖 calendar |
| `mortise/time/duration.mortise` | `mortise.time.duration` | 时长与秒表：`Duration`（`seconds`+`nanos`，构造/`isZero`/`isNegative`/`toNanos`/`toMillis`/`plus`/`minus`/`multiplied`/`negated`/`compareTo`/`toString`，nanos∈[0,1e9)）+ 顶层 `durationFromMillis`/`durationFromNanos` + `Stopwatch`（`reset`/`elapsedMs`/`elapsedSeconds`/`elapsed`） |
| `mortise/time/calendar.mortise` | `mortise.time.calendar` | UTC 日历时间：`year` / `month` / `day` / `hour` / `minute` / `second` / `weekday` / `dayOfYear` / `isLeapYear` / `daysInMonth` / `daysFromCivil` / `civilFromDays` / `makeTimestamp` / `formatIso` / `formatIsoZ` / `parseIso` / `formatDate` / `formatTime`（proleptic Gregorian；越界返回 -1）（原 `time` 库） |

### 安全层 `mortise.security`

对应 `java.security`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/security/hmac.mortise` | `mortise.security.hmac` | HMAC-SHA256：`hmacSha256` → 64 hex；`hmacSha256Raw(char[] / u8[])` → 32 字节原始 MAC；`hmacVerifyRaw(char[] / u8[])` → bool（常量时间）；key>64 字节先 SHA-256；依赖 hash.sha256Raw 与 consttime |
| `mortise/security/csprng.mortise` | `mortise.security.csprng` | 密码学安全随机：`randomBytes(u8[])` → 字节数/-errno（getrandom(318)，ENOSYS/EPERM 回退 `/dev/urandom`）、`randomNew(n)` → u8[]、`randomU64()` |
| `mortise/security/consttime.mortise` | `mortise.security.consttime` | 常量时间比较：`secureEq` / `secureEqN`（u8[]）、`secureEqChars` / `secureEqCharsN`（char[]）；长度不同直接 false |
| `mortise/security/chacha20.mortise` | `mortise.security.chacha20` | ChaCha20 流密码 + Poly1305 MAC + AEAD（RFC 8439）：`chacha20Block` / `chacha20Xor` / `poly1305` / `aeadSeal` / `aeadOpen`（key 32 / nonce 12 / tag 16 字节）；RFC 8439 测试向量见 `tests/stdlib/chacha` |
| `mortise/security/hash.mortise` | `mortise.security.hash` | 哈希：`fnv1a64` / `fnv1a32` / `djb2` / `mix64`（非加密）；校验和 `crc32` / `crc32Update` / `adler32` / `adler32Update`（分块累加）；第 845 轮补 `sha256`（FIPS 180-4，输出 64 个小写十六进制字符）；第 980 轮补 `sha256Raw`（32 字节大端原始摘要；out<32 返回 -1；与 sha256 共用 `sha256Digest` 核心） |

### 数据格式层 `mortise.data`

Java 无对应包（本项目自定义），7 个文件共用 `package mortise.data;`。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/data/json.mortise` | `mortise.data.json` | 最小 JSON 读取：`valueOf` / `hasKey` / `intValue` / `int64Value` / `f64Value` / `boolValue` / `unescape`（不建 DOM；第 813 轮 `\uXXXX` 解码 BMP 与代理对，孤立代理/非法十六进制原样保留）；写侧 `jsonEscape` / `jsonQuote` |
| `mortise/data/jsondom.mortise` | `mortise.data.jsondom` | 扁平 JSON 节点文档：`JsonDoc` + 顶层 `jsonParse`；节点下标即句柄，`ok` / `root` / `kindOf` / `keyOf` / `stringOf` / `intOf` / `numOf` / `boolOf` / `child` / `childAt` / `countOf` / `rawOf` / `depthOf`；类型编码 0 null / 1 bool / 2 number / 3 string / 4 array / 5 object；上限深度 64、节点 100000、输入 8 MiB；重复键取第一个；错误带行列 |
| `mortise/data/jsonpath.mortise` | `mortise.data.jsonpath` | 嵌套 JSON 路径读取：`jsonPath(data, path, out)` → 长度/-1（路径 `a.b[2].c`；字符串反转义含 `\u` BMP；数字/true/false/null 原样）；`jsonPathInt(..., fallback)` / `jsonPathBool(..., fallback)`；只读、不校验整体 JSON、无通配/写 |
| `mortise/data/jsontree.mortise` | `mortise.data.jsontree` | 嵌套 JSON 写入 `JsonWriter`：构造 `(initialCap)`（<8 按 8）；`beginObject`/`endObject`、`beginArray`/`endArray`、`key`、`string`/`integer`/`boolean`/`nullValue`；每层栈管理逗号/数组/等 key；`finish(out)`（depth 必须 0、不足 -1）；转义同 jsonwriter；无解析/浮点/缩进 |
| `mortise/data/jsonwriter.mortise` | `mortise.data.jsonwriter` | 简易 JSON 写入：`JsonObjectWriter`（构造写 `{`；`putString(key,value)`/`putInt(key,s64)`/`putBool`/`putNull`）与 `JsonArrayWriter`（构造写 `[`；`putString(value)`/`putInt`/`putBool`/`putNull`）；构造 `(initialCap)`（<8 按 8）；`finish(out)` 写 `}`/`]` 并复制，返回长度或 -1；转义 `\"`/`\\`/`\b`/`\f`/`\n`/`\r`/`\t` 与 `<0x20` 的 `\u00XX`（控制字符按字符码判定）；无嵌套/浮点/解析；回归 `jsonwriter` / `jsonarray` |
| `mortise/data/ini.mortise` | `mortise.data.ini` | INI 配置读写：`iniGet(data, section, key)`（新建 char[]；不存在/空值都空数组）/ `iniHas`（区分存在与空值）/ `iniGetInt(..., fallback)` / `iniGetBool(..., fallback)`；`iniSetInto(data, section, key, value, out)`（写入调用方缓冲，返回长度/不足 -1；已存在替换、不存在按 section 追加、保留注释与其它行）；`iniRemoveInto(data, section, key, out)`（删除整行含行尾换行、其余行保留；缺失键输出原文副本；缓冲不足 -1；重复键只删第一条）；支持 `[section]`、`key=value`、前后空白、空行、`;`/`#` 行注释、全局键（空 section）、CRLF；section/key 大小写敏感、重复键取第一次、不支持行内注释；回归 `ini`/`ini2`/`ini3` |
| `mortise/data/csv.mortise` | `mortise.data.csv` | CSV 读写：`rowCount` / `fieldCount` / `fieldAt` / `parseIntField`（CRLF 兼容；第 813 轮 RFC 4180 引号字段：引号内逗号/`""` 转义/引号内换行；第 821 轮跳过 UTF-8 BOM）；写侧 `csvEncodeField`（与 `fieldAt` 互逆）；第 987 轮新增 `CsvWriter`（扁平 CSV 写入：构造 `(initialCap)` <16 按 16；`field(char[])` 必要时加引号/双引号翻倍；`endRow()` 写 `\n`；`finish(out)` 长度/不足 -1） |

### 网络层 `mortise.net`

对应 `java.net`。**TCP/UDP 传输层与 HTTP/1.x 在同一个库、同一个文件**里。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/net/socket.mortise` | `mortise.net.socket` | **Linux 宿主 TCP/UDP 网络**：`SockAddr`（`encode` / `text`）+ 工厂 `addr` / `addrAny` / `addrLoopback` / `parseIp`；`TcpConn`（`connect` / `send` / `recv` / `recvFull` / `shutdownWrite` / `close` / `isOpen`）；`Listener`（`listen` / `accept` / `close`）；`UdpSock`（`open` / `sendTo` / `recvFrom` / `close`）；`PollItem` / `PollSet`（poll(2) 集合，打包缓冲复用）`PollHandler` / `PollLoop`（事件循环：watch / close / setEvents / runOnce / runFor / after + cancelTimer 一次性定时器；回调返回 false 取消监听）`HttpConn`（缓冲 HTTP 连接：readRequest / bodyPtr / bodyLen / writePtr / keepAlive / writeChunkedHead + writeChunk + writeChunkEnd 分块响应；`parseRequest` 返回请求对象，`wantsKeepAlive()` 判定长连接）；`HttpResponse`（status / chunked / contentLength / body / bodyLen）与 `HttpClient`（阻塞客户端：connect / sendRequest / readResponse / exchange（断链自动重连重试一次），读定长与 chunked）+ `HttpPool`（按地址复用 keep-alive 连接：acquire / release / live / closeAll）；DNS：`dnsBuildQuery` / `dnsParseA` / `dnsLookup` / `dnsReadResolv` / `resolve`（A 记录，UDP + resolv.conf）；非阻塞取回 `HttpScan` / `AsyncFetch`（跑在 PollLoop 上，`TcpConn.connectNonBlocking` + `connectCheck`），`POLLIN` / `POLLOUT` / `POLLERR` / `POLLHUP` 事件位）；`HttpRequest`（`isGet` / `isPost` / `parseRequest` / `readRequest` / `responseHead` / `writeResponse` / `writeText` / `statusText`）；常量 `AF_INET` / `SOCK_STREAM` / `SOCK_DGRAM` / `SOL_SOCKET` / `SO_REUSEADDR` / `SO_ERROR` / `SHUT_WR` / `SHUT_RDWR` / `F_GETFL` / `F_SETFL` / `O_NONBLOCK` / `setNonBlocking`；错误 `isErr` / `errnoOf` / `errName` + errno 常量 `EAGAIN` / `EWOULDBLOCK` / `EINTR` / `EINPROGRESS` / `EALREADY` / `ECONNRESET` / `ETIMEDOUT` / `ECONNREFUSED` 等（原 `net` 库；定时器走 nowMonoMs） |
| `mortise/net/coio.mortise` | `mortise.net.coio` | **协程 + 事件循环**（第 1030 轮）：`CoLoop(capacity)`（`await(Coroutine*, fd, events)` 让当前协程等到 fd 就绪、返回事件位，`awaitFor(..., ms)` 带超时；`runOnce(Sched*, ms)` / `runUntilDone(Sched*, maxRounds)` / `size()`）；让协程里能用顺序写法做非阻塞 I/O（连接/发送/收响应各自 await 一次）；`CoHttp` / `CoResponse` 是现成的一次性取回（get 顺序写完整个 HTTP 交互；`getHost` 支持域名，内部走非阻塞 `CoDns`（`coResolve` 是阻塞版备用）） |

### 数学统计层 `mortise.math`

本项目新增（Java 无对应包）：`f64[]` 的基础统计。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/math/vector.mortise` | `mortise.math.vector` | 2D/3D 向量 `Vec2`/`Vec3`（f64）：构造 `(x,y)` / `(x,y,z)`；`add`/`sub`/`scale`/`dot`/`lengthSq`/`length`/`normalize`（零向量→零）/`equals`（精确）；Vec3 另有 `cross` |
| `mortise/math/matrix.mortise` | `mortise.math.matrix` | 2x2 矩阵 `Mat2`（f64 行主序）：构造 `(a00,a01,a10,a11)` / `()` 单位阵；`add`/`sub`/`mul(Mat2&)`/`scale(f64)`/`transpose`/`det`/`trace`/`inverse`（奇异 → 全 0 矩阵）/`equals`（精确比较） |
| `mortise/math/fraction.mortise` | `mortise.math.fraction` | 有理数 `Fraction`：`public s64 num` / `public s64 den`（构造约分、分母为正；den=0 → 0/1）；构造 `(num, den)` / `(num)`；`isZero`/`isNegative`/`toF64`/`add`/`sub`/`mul`/`div`（除 0 → 0/1）/`neg`/`compareTo`/`equals`/`toString`（a/b）；溢出未定义（s64 运算） |
| `mortise/math/complex.mortise` | `mortise.math.complex` | 复数 `Complex`（`public f64 re` / `public f64 im`）：构造 `(re,im)` / `(re)`；`add`/`sub`/`mul`/`div`（分母 0 → 0+0i，不抛）/`neg`/`conjugate`/`absSq`/`abs`（sqrtF64）/`equals`（f64 精确比较） |
| `mortise/math/statistics.mortise` | `mortise.math.statistics` | 基础统计：`mean(f64[])` / `variance(f64[], bool sample)`（`sample` 为 true 用 n-1、false 用 n）/ `stddev(f64[], bool sample)` / `median(f64[])`（复制后排序，奇偶处理）/ `percentile(f64[], f64 p)`（p 夹到 [0,1]，线性插值）；空数组均 0.0；依赖 sort.sortF64 / arrays.copyF64 / math.sqrtF64 |

### 回归夹具库（不在标准库内）

`compiler/tests/lib/` 下的库单元只用于回归，不属于标准库：`demo.lib.libmath`（`lib_math.mortise`）、
`demo.lib.libbase` / `demo.lib.libuser`（`lib_dep_*.mortise`）。

## 拥有型元素（重要限制）

泛型容器（`List<T>` / `Stack<T>` / `Queue<T>` / `Deque<T>` / `Set<T>` / `Map<K,V>`）按值语义实现：`T` 为普通类时，
返回元素的方法会按所有权规则**移出**元素（如 `List.get`、`Map.getOrDefault`），被移出的槽位清空而 `count` 不变——
再次读取同一位置得到 `null`。只读访问用公开数组字段的引用（`A& r = l.items[i];`），或使用会同时移除的
`pop` / `removeAt`。详见 `docs/08` §4.2.14 与 `compiler/tests/known-issues/README.md`。

## 用法

与其他单元一起编译，统一用 `--stdlib` 指向**标准库根目录**（不指到某个层）：

```
cd compiler
./build/mortisec --check --stdlib ../stdlib/mortise your_app.mortise
./build/mortisec --elf   --stdlib ../stdlib/mortise your_app.mortise -o app.elf
./build/mortisec --obj   ../stdlib/mortise/lang/std.mortise -o std.o     # 单个库作为库单元分发
```

应用侧（`String`：包名按规范 §16.2 必须是 `mortise.lang`，命名空间是 `std`）：

```mortise
package app;

import mortise.lang.std::String;

s32 main(char** args) {
    String s = "hello";          /* from char[] */
    char[] chars = s;            /* transform char[]：长度 == s.length()，无终止符 */
    String t = s.concat(s);
    if (t.length() != 10) return 1;
    return 0;
}
```

`stdio` 的用法（在 Linux 上 `--elf` 的产物可直接运行；`--obj` 作为库分发同样可用）：

```mortise
package app;

import mortise.io.stdio::*;

s32 main() {
    print("value = ");
    print(42);
    newline();
    return 0;                       /* 终端输出：value = 42 */
}
```

```
cd compiler
./build/mortisec --elf --stdlib ../stdlib/mortise ../stdlib/mortise/io/stdio.mortise your_app.mortise -o app.elf
./build/mortisec --obj ../stdlib/mortise/io/stdio.mortise -o stdio.o   # 库分发
```

浮点输出最多 6 位小数、四舍五入、去尾零；`nan` / `inf` 显式输出。
输入侧从 stdin（fd 0）读取：`readLine(char[])` 去掉行尾换行并补 `'\0'`，`readInt()` 跳过前导空白读十进制整数，`readChar()` 返回 `-1` 表示 EOF。
第 946 轮起输出函数是**重载**：`print(x)` / `println(x)` 按实参静态类型选目标（`char[]` / `char` / `bool` / 各整型宽度 / `f32` / `f64`），`print(s, n)` / `println(s, n)` 只输出前 n 字节，`println()` 只换行；旧名 `printInt` / `printlnInt` / `printChar` / `printlnChar` / `printUInt` / `printlnUInt` / `printBool` / `printF64` / `printlnF64` / `printF32` / `printlnF32` / `printChars` / `printlnChars` 已删除。

约束：`mortise.io.stdio` 依赖编译器内建的 `sys::write` / `sys::read`（Linux `write(2)` / `read(2)` 系统调用），**只适用于 Linux 宿主调试**；
Tenon 目标按规范 §8 / §15.4.6 由「平台库 + 系统调用编号表」提供实现，届时替换该文件的实现即可，上层调用方不变（`import mortise.io.stdio::*` 不变）。

## 回归

```
cd compiler && make test-stdlib     # tests/stdlib/*.files，两条代码路径
```

`tests/stdlib/*.files` 列出参与联编的文件（路径相对 `compiler/`），期望退出码写在 `.exit`、期望 stdout 写在 `.out`、stdin 输入写在 `.in`（两条路径都会带同样的 stdin）

## 实现约束

- `from <类型>` 必须带源变量名：`from char[] value`，省略名字是 parse error
- 按值传递拥有类会移动实参：只读参数写 `final String&`
- 隐式 `from char[]` 只作用于初始化与赋值，不作用于借用形参（用 `equalsChars` 或先绑定变量）
- 字符串缓冲用拥有类型 `char[]`，对象析构时自动释放；规范 §16.2 示意版用的是 `char[]*` + `memory::alloc/free`
- 一个库放一个文件：把同一 namespace 的成员拆到多个文件会让 `--gc` 无法裁剪整组类（见上文「一个库 = 一个文件」）

### 架构层 `mortise.arch`

本项目自定义（Java 无对应包）：x86_64 编译器内建汇编入口与 IDT / GDT / TSS 布局助手。

| 文件 | 库路径 | 内容 |
| --- | --- | --- |
| `mortise/arch/x86_64.mortise` | `mortise.arch.x86_64` | 编译器内建 `asm(char[] code[, u64 a0..a5])` → `u64`（取 `rax`）与 `asmVoid(...)`（丢弃返回值）；`code` 必须是字符串字面量（Intel 语法，最后写 `ret`），调用点合成局部裸汇编函数并按 SysV 传参；内建声明不发射符号、不要求运行时；IDT 门（16 字节）/ IDTR / GDTR（10 字节）/ GDT 条目（8 字节）/ TSS 描述符（16 字节）/ TSS64（104 字节）的尺寸、偏移、access / flags / 门类型常量与纯函数助手（`setIdtGate` / `setIdtr` / `setGdtr` / `setGdtEntry` / `setTssDescriptor` / `zeroTss` / `setTssRsp*` / `setTssIst` / `setTssIoMapBase` / `archLayoutCheck`）；只写调用方缓冲区，无全局自动构造，空指针与越界索引返回 false |
