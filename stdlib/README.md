# stdlib —— Mortise 随附标准库

目前有 `mortise.lang.String`（规范 §3.5 / §16.2）与 Linux 宿主输出库 `mortise.lang.io`

| 文件 | 内容 |
| --- | --- |
| `mortise/lang/String.mortise` | `public final class String`：`char[]` 互转（`from` / `transform`）、`length` / `empty` / `at` / `equals` / `equalsChars` / `concat` / `startsWith` |
| `mortise/lang/io.mortise` | Linux 宿主 I/O：输出 `print` / `println` / `newline` / `printChar` / `printBool` / `printInt` / `printUInt` / `printlnInt` / `printlnUInt` / `printChars` / `printlnChars` / `printF64` / `printlnF64` / `printF32` / `printlnF32`；输入（stdin）`read` / `readChar` / `readLine` / `readInt`（依赖编译器内建 `sys::write` / `sys::read`） |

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
    char[] chars = s;            /* transform char[] */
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
