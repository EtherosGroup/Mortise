# examples —— 可运行示例

每个示例都是**完整程序**（`--elf` 产物可直接在 Linux 宿主运行），由 `make test-examples` 编译并断言输出。

| 示例 | 依赖标准库 | 说明 |
| --- | --- | --- |
| `wordcount.mortise` | `fs` + `os` + `io` | 统计文件的行数 / 单词数 / 字节数：读文件（`fs.readFile`）、`char** argv` 取值（`os.argCopy`，argv 是 C 字符串）、`io.printInt` 输出 |
| `grep.mortise` | `fs` + `strings` + `os` + `io` | 逐行查找包含子串的行：按 `'\n'` 切分（`strings.splitCount` / `splitAt`）、`contains` 匹配、命中返回 0、未命中返回 1、缺参数返回 2 |

编译（在 `compiler/` 下）：

```bash
./build/mortisec --elf ../stdlib/mortise/lang/fs.mortise \
    ../stdlib/mortise/lang/os.mortise ../stdlib/mortise/lang/io.mortise \
    ../examples/wordcount.mortise -o wordcount.elf
./wordcount.elf ../examples/README.md
```

grep 示例需要的标准库输入更多（`strings`），编译命令见 `make test-examples` 目标。

注意：Linux 交给 `main(char** args)` 的字符串是 **C 字符串**（`'\0'` 结尾、没有 Mortise 数组的 8 字节长度头）。
要把它传给按数组头取长度的 API（`fs`/`io` 的 `char[]` 参数），先用 `os.argCopy` 复制成堆数组；
逐字符比较用 `os.argEquals` 不需要复制。
