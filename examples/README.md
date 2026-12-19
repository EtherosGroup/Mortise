# examples —— 可运行示例

每个示例都是**完整程序**（`--elf` 产物可直接在 Linux 宿主运行），由 `make test-examples` 编译并断言输出。

| 示例 | 依赖标准库 | 说明 |
| --- | --- | --- |
| `wordcount.mortise` | `fs` + `os` + `io` | 统计文件的行数 / 单词数 / 字节数：读文件（`fs.readFile`）、`char** argv` 取值（`os.argCopy`，argv 是 C 字符串）、`io.printInt` 输出 |
| `grep.mortise` | `fs` + `strings` + `os` + `io` | 逐行查找包含子串的行：按 `'\n'` 切分（`strings.splitCount` / `splitAt`）、`contains` 匹配、命中返回 0、未命中返回 1、缺参数返回 2 |
| `jsoncfg.mortise` | `fs` + `json` + `os` + `io` | 读 JSON 配置并打印字段：`fs.readFile` → `json.valueOf` / `intValue` / `boolValue` → `io` 输出；缺参数返回 2、读不到文件返回 1 |
| `stats.mortise` | `fs` + `list` + `sort` + `os` + `io` | 统计文本里的整数（任意空白分隔）：`List<s64>.pushGrow` 攒值、`sort64` 排序取中位数，输出 `count/sum/min/max/median`；缺参数 2、无整数 3 |
| `csv2json.mortise` | `fs` + `csv` + `json` + `strings` + `os` + `io` | 简单 CSV → JSON 对象数组（首行为列名，值按字符串 + `jsonEscape` 转义）；缺参数 2、读不到文件 1 |
| `tail.mortise` | `fs` + `strings` + `fmt` + `log` + `os` + `io` | 打印文件最后 N 行（默认 10）：`strings.countLines`/`lineAt` 取行、`fmt.parseInt` 解析 N、`log` 写 stderr 错误；缺参数 2、读不到文件 1 |
| `checksums.mortise` | `fs` + `hash` + `os` + `io` | 打印文件的字节数、CRC-32、Adler-32 与 SHA-256：`fs.readFile` → `hash.crc32` / `adler32` / `sha256` → `io` 输出；缺参数 2、读不到文件 1 |
| `hexdump.mortise` | `fs` + `buffer` + `os` + `io` | 十六进制转储文件：`fs.readFile` 二进制 → 每 16 字节一行 `offset: hex  |ascii|`（不可打印字节显示 `.`）；缺参数 2、读不到文件 1 |
| `dirstat.mortise` | `fs` + `path` + `strings` + `buffer` + `os` + `io` | 目录清单：`fs.listDirSorted` 按字节序取名字、`path.join` 拼路径、`fs.size` 取字节数，`CharBuffer` 拼「字节数<TAB>名字」并逐行输出，末行 `total N entries, M bytes`；缺参数 2、目录打不开 1 |
| `du.mortise` | `fs` + `path` + `strings` + `buffer` + `os` + `io` | 递归统计目录下普通文件个数与总字节数（类似 `du -s`）：`fs.listDirSorted` 递归、`path.join` 拼路径、`fs.isDir` / `fs.size`、基础类型指针出参累计；缺参数 2、目录打不开 1 |
| `ringbuffer.mortise` | `io` | 自定义容器的**迭代协议**（`iteration`）：接口纯声明 `iteration T;`、实现类 `override iteration T { return this.buf; }`、经接口静态类型遍历走虚分派；同时演示 Rust 式迭代借用（`foreach` 期间不得改容器） |

`kernel-min/` 为裸机样例，不含 `main`，不参与 `make test-examples`；构建与运行见 [`kernel-min/README.md`](kernel-min/README.md)。

编译（在 `compiler/` 下）：

```bash
# 推荐：--stdlib 把整个标准库目录一起编入，不必逐个列举文件（可执行单元默认开启死代码消除，产物不膨胀）
./build/mortisec --elf --stdlib ../stdlib/mortise \
    ../examples/wordcount.mortise -o wordcount.elf
./wordcount.elf ../examples/README.md

# 或者只提供真正用到的库源码
./build/mortisec --elf ../stdlib/mortise/io/fs.mortise \
    ../stdlib/mortise/lang/system.mortise ../stdlib/mortise/io/stdio.mortise \
    ../examples/wordcount.mortise -o wordcount.elf
```

grep 示例需要的标准库输入更多（`strings`），编译命令见 `make test-examples` 目标；同样可用 `--stdlib`。

`mortise run` / `mortise build` 会自动追加随附标准库目录，直接跑/编示例最省事：

```bash
cd compiler
./build/mortisec run   ../examples/wordcount.mortise -- ../examples/README.md
./build/mortisec build ../examples/wordcount.mortise      # → ../examples/wordcount.elf（可执行）
```

注意：Linux 交给 `main(char** args)` 的字符串是 **C 字符串**（`'\0'` 结尾、没有 Mortise 数组的 8 字节长度头）。
要把它传给按数组头取长度的 API（`fs`/`io` 的 `char[]` 参数），先用 `os.argCopy` 复制成堆数组；
逐字符比较用 `os.argEquals` 不需要复制。
