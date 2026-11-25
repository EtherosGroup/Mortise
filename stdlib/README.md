# stdlib —— Mortise 随附标准库

规范库 `mortise.lang.String`（§3.5 / §16.2）与 Linux 宿主库 `mortise.lang.io`；其余为**实现扩展**（规范未定义，随编译器分发）。

目录可以**分层**：`--stdlib <目录>` 递归收录其子目录下的全部 `*.mortise`（第 905 轮），因此
`mortise/lang/util/iterable.mortise` 照常 `--stdlib stdlib/mortise/lang` 即可用。

| 文件 | 内容 |
| --- | --- |
| `mortise/lang/String.mortise` | 规范 §16.2 的 `String` 类：`char[]` 互转（`from` / `transform`）、`length` / `empty` / `at` / `equals` / `equalsChars` / `concat` / `startsWith` |
| `mortise/lang/io.mortise` | Linux 宿主 I/O：输出 `print` / `println` / `newline` / `printChar` / `printBool` / `printInt` / `printUInt` / `printHex` / `printlnHex` / `printlnInt` / `printlnUInt` / `printChars` / `printlnChars` / `printF64` / `printlnF64` / `printF32` / `printlnF32`；输入（stdin）`read` / `readChar` / `readLine` / `readInt` / `readInt64` / `readUInt64` / `readToken`（依赖编译器内建 `sys::write` / `sys::read`） |
| `mortise/lang/math.mortise` | 数学：`abs` / `min` / `max` / `clamp` / `sign` / `gcd` / `powI`（s32）、`abs64` 等（s64）、`sqrtF64` / `powF64` / `floor` / `ceil` / `round` / `trunc` / `fract`（f64 与 f32） |
| `mortise/lang/strings.mortise` | `char[]` 工具：`trim` / `substring` / `repeat` / `toUpperAll` / `replaceChar` / `replaceAll` / `padLeft` / `padRight` / `padCenter` / `countSubstring` / `lastIndexOf` / `splitCount` / `splitAt` / `splitFirst` / `splitLast`、`equalsIgnoreCase` / `compareIgnoreCase` / `startsWithIgnoreCase`（忽略 ASCII 大小写）、`isEmpty` / `countLines` / `lineAt` / `indexOfFrom` 等（返回新堆数组） |
| `mortise/lang/fmt.mortise` | 数字格式化：`formatInt` / `formatUInt` / `formatHex` / `formatBool` / `formatF64` / `formatUIntBase` / `formatIntBase`（任意进制 2–36）、`parseInt` / `parseInt64` / `parseUInt64` / `parseF64` / `parseBool` / `tryParseBool` / `tryParseHex` |
| `mortise/lang/sort.mortise` | 排序/查找：`sortInts` / `sortIntsDesc` / `sort64` / `sort64Desc` / `sortChars` / `sortCharsDesc` / `sortF64` / `sortF64Desc` / `sortF32` / `sortF32Desc`、`binarySearch*`（s32/s64/char/f64）、`isSorted*`（含 `*Desc` 降序判定）、`min*` / `max*` |
| `mortise/lang/util/list.mortise` | **`interface List<T>`**（契约，继承 `Collection<T>`）：`get`/`set`/`push`/`pushGrow`/`pop`/`insertAt`/`removeAt`/`indexOf`/`lastIndexOf`/`contains`/`reverse`/`clear`/`iteration`；**`class ArrayList<T>`**（实现，堆数组 + 显式容量）：另有 `capacity`/`isFull`/`reserve`/`at`/`itemPtr` 与 `size`/`isEmpty`/`add`/`eraseAt`。第 933 轮删除了 `IntList`/`Int64List`/`FloatList` 三个标量复制品，第 934 轮把类拆成接口 + 实现 |
| `mortise/lang/net.mortise` | **Linux 宿主 TCP/UDP 网络**：`SockAddr`（`encode` / `text`）+ 工厂 `addr` / `addrAny` / `addrLoopback` / `parseIp`；`TcpConn`（`connect` / `send` / `recv` / `recvFull` / `shutdownWrite` / `close` / `isOpen`）；`Listener`（`listen` / `accept` / `close`）；`UdpSock`（`open` / `sendTo` / `recvFrom` / `close`）；`PollItem` + `wait`（poll(2) 多路复用，`POLLIN` / `POLLOUT` / `POLLERR` / `POLLHUP` 事件位）；`HttpRequest`（`isGet` / `isPost` / `parseRequest` / `readRequest` / `responseHead` / `writeResponse` / `writeText` / `statusText`）；常量 `AF_INET` / `SOCK_STREAM` / `SOCK_DGRAM` / `SOL_SOCKET` / `SO_REUSEADDR` / `SO_ERROR` / `SHUT_WR` / `SHUT_RDWR` / `F_GETFL` / `F_SETFL` / `O_NONBLOCK` / `setNonBlocking`；错误 `isErr` / `errnoOf` / `errName` |\n| `mortise/lang/os.mortise` | 宿主进程/时间：`getpid` / `now` / `nowMs` / `sleep`；argv：`argsCount` / `argAt` / `argEquals` / `hasArg` |
| `mortise/lang/stack.mortise` | `Stack<T>`：`push` / `pop` / `top`（栈顶引用）/ `topPtr`（栈顶指针）/ `reserve` / `pushGrow` |
| `mortise/lang/queue.mortise` | `Queue<T>`：环形 FIFO，`push` / `pop` / `front`（队首引用）/ `frontPtr`（队首指针）/ `reserve` / `pushGrow` |
| `mortise/lang/deque.mortise` | `Deque<T>`：双端队列，`pushBack` / `pushFront` / `popFront` / `popBack` / `at`（引用）/ `itemPtr`（指针）+ grow 变体 |
| `mortise/lang/set.mortise` | `Set<T>`：线性查找集合，`add` / `remove` / `contains` / `at`（引用）/ `itemPtr`（指针）/ `reserve` / `addGrow` / `sort` |
| `mortise/lang/map.mortise` | `Map<K,V>`：并行数组映射，`put` / `reserve` / `putGrow` / `getOrDefault` / `valueRef`（按键值引用）/ `valuePtr`（按键值指针） |
| `mortise/lang/random.mortise` | 确定性伪随机 `Rng`：`next` / `nextInt` / `nextIntRange` / `nextFloat` / `nextBelow` / `shuffleInts` / `shuffle64` / `shuffleF64` / `pickInt` / `pickInt64` / `pickChar`（可复现种子） |
| `mortise/lang/buffer.mortise` | `CharBuffer`：动态增长 `char[]`，`append` / `appendChar` / `appendInt` / `appendInt64` / `appendUInt` / `appendBool` / `insertAt` / `insertStringAt` / `removeAt` / `toArray` |
| `mortise/lang/bits.mortise` | `u64` 位运算：`popCount` / `leadingZeros` / `trailingZeros` / `rotl` / `rotr` / `bswap32` / `isPow2` / `nextPow2` / `parity` / `gcd64` 等 |
| `mortise/lang/utf8.mortise` | UTF-8：`encode` / `decode` / `toCodepoints` / `fromCodepoints` / `charCount` / `isValid` / `sliceCodepoints`（按码点切片） |
| `mortise/lang/hash.mortise` | 哈希：`fnv1a64` / `fnv1a32` / `djb2` / `mix64`（非加密）；校验和 `crc32` / `crc32Update` / `adler32` / `adler32Update`（分块累加）；第 845 轮补 `sha256`（FIPS 180-4，输出 64 个小写十六进制字符） |
| `mortise/lang/hashset.mortise` | `IntHashSet`：开放寻址（线性探测 + 墓碑），负载 70% 自动倍增 |
| `mortise/lang/hashmap.mortise` | `IntHashMap`：s32→s32 开放寻址映射，负载 70% 自动倍增；迭代 `nextFilled` / `keyAt` / `valueAt` |
| `mortise/lang/log.mortise` | 分级日志：`Level`（Debug/Info/Warn/Error）+ `Logger(min, tag)` 的 `debug` / `info` / `warn` / `error`（写 stderr，`[LEVEL tag] msg`；低于 min 过滤）+ `levelName` / `levelValue` |
| `mortise/lang/codec.mortise` | 编解码：`hexEncode` / `hexEncodeUpper` / `hexDecode` / `isHex` / `base64Encode` / `base64Decode`（RFC 4648 标准字母表；缓冲不足/非法输入 -1）；第 813 轮 URL-safe `base64UrlEncode` / `base64UrlDecode`（`-`/`_` 字母表，解码兼容省略填充） |
| `mortise/lang/util/collection.mortise` | 集合契约 `Collection<E>`：`usize size()` / `bool isEmpty()` / `bool add(E)` / `bool contains(E)` / `ssize indexOf(E)`（`-1` 未找到）/ `bool eraseAt(ssize)`。**长度 `usize`、下标与哨兵 `ssize`**。用 `eraseAt` 而非 `removeAt`（语言无重载，容器的 `removeAt` 返回元素）；**不继承 `Iterable<E>`**（`iteration` 无法表达「只遍历 size 个」）。`List<T>` 已实现本接口。**子目录** |
| `mortise/lang/util/executor.mortise` | 协作式执行器（**单线程、确定性**）：`Task` 接口（`bool step()` 推进一步，返回 true = 完成）+ `Executor`（`spawn` / `pending` / `runOnce` / `runToCompletion(maxRounds)`）。轮转调度，任务自己决定让出粒度；**不提供并行**（需要内核线程，见 `docs/11`）。**子目录** |
| `mortise/lang/util/iterable.mortise` | 迭代协议 `Iterable<T>`：`iteration T;` 纯声明，实现类用 `override iteration T` 返回 `T[]`，于是 `foreach` 可遍历该类实例；经接口静态类型遍历走虚表槽 `__iteration`（真虚调用）。**子目录**（`--stdlib` 自第 905 轮起递归收录） |
| `mortise/lang/path.mortise` | POSIX 风格路径工具：`join` / `dirname` / `basename` / `extension` / `stem` / `stripExtension` / `withExtension` / `normalize` / `isAbsolute` / `endsWithSlash`（纯字符串、返回新堆数组） |
| `mortise/lang/time.mortise` | UTC 日历时间：`year` / `month` / `day` / `hour` / `minute` / `second` / `weekday` / `dayOfYear` / `isLeapYear` / `daysInMonth` / `daysFromCivil` / `civilFromDays` / `makeTimestamp` / `formatIso` / `formatIsoZ` / `parseIso` / `formatDate` / `formatTime`（proleptic Gregorian；越界返回 -1） |
| `mortise/lang/json.mortise` | 最小 JSON 读取：`valueOf` / `hasKey` / `intValue` / `int64Value` / `f64Value` / `boolValue` / `unescape`（不建 DOM；第 813 轮 `\uXXXX` 解码 BMP 与代理对，孤立代理/非法十六进制原样保留）；写侧 `jsonEscape` / `jsonQuote` |
| `mortise/lang/csv.mortise` | CSV 读写：`rowCount` / `fieldCount` / `fieldAt` / `parseIntField`（CRLF 兼容；第 813 轮 RFC 4180 引号字段：引号内逗号/`""` 转义/引号内换行；第 821 轮跳过 UTF-8 BOM）；写侧 `csvEncodeField`（与 `fieldAt` 互逆） |
| `mortise/lang/fs.mortise` | Linux 宿主文件读写：`openRead` / `openWrite` / `openAppend` / `close` / `readInto` / `writeAll` / `readFileInto` / `readFile` / `writeFile` / `appendFile` / `exists` / `size` / `remove` / `rename` / `mkdir` / `rmdir` / `mkdirAll` / `isDir` / `isFile` / `listDir` / `listDirSorted` / `copyFile`、`readFile` 分块补齐（第 839 轮）（依赖 `sys::open`/`close`/`unlink`/`rename`/`lseek`/`mkdir`/`rmdir`/`getdents`；新建文件 0644、目录 0755） |

## 拥有型元素（重要限制）

泛型容器（`List<T>` / `Stack<T>` / `Queue<T>` / `Deque<T>` / `Set<T>` / `Map<K,V>`）按值语义实现：`T` 为普通类时，
返回元素的方法会按所有权规则**移出**元素（如 `List.get`、`Map.getOrDefault`），被移出的槽位清空而 `count` 不变——
再次读取同一位置得到 `null`。只读访问请用公开数组字段的引用（`A& r = l.items[i];`），或使用会同时移除的
`pop` / `removeAt`。详见 `docs/08` §4.0.28 与 `compiler/tests/known-issues/README.md`。

## 用法

与其他单元一起编译（`.lib` 分发时用 `--obj` + `--lib`）：

```
cd compiler
./build/mortisec --check ../stdlib/mortise/lang/String.mortise your_app.mortise
./build/mortisec --elf   ../stdlib/mortise/lang/String.mortise your_app.mortise -o app.elf
./build/mortisec --obj   ../stdlib/mortise/lang/String.mortise -o String.o
```

应用侧：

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

`io` 的用法（在 Linux 上 `--elf` 的产物可直接运行；`--obj` 作为库分发同样可用）：

```mortise
package app;

import mortise.lang.io::*;

s32 main() {
    print("value = ");
    printInt(42);
    newline();
    return 0;                       /* 终端输出：value = 42 */
}
```

```
cd compiler
./build/mortisec --elf ../stdlib/mortise/lang/io.mortise your_app.mortise -o app.elf
./build/mortisec --obj ../stdlib/mortise/lang/io.mortise -o io.o   # 库分发
```

浮点输出最多 6 位小数、四舍五入、去尾零；`nan` / `inf` 显式输出。
输入侧从 stdin（fd 0）读取：`readLine(char[])` 去掉行尾换行并补 `'\0'`，`readInt()` 跳过前导空白读十进制整数，`readChar()` 返回 `-1` 表示 EOF。
`print`/`println` 按数组头长度整段输出；只写了前 n 字节的缓冲请用 `printChars`/`printlnChars`。

约束：`io` 依赖编译器内建的 `sys::write` / `sys::read`（Linux `write(2)` / `read(2)` 系统调用），**只适用于 Linux 宿主调试**；
Tenon 目标按规范 §8 / §15.4.6 由「平台库 + 系统调用编号表」提供实现，届时替换 `io.mortise` 的实现即可，
上层调用方不变。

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
