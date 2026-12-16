# kernel-min —— 最小内核样例

以 Mortise 顶层 `export` 函数作为内核入口，验证 `--obj` → `boot.S` → `ld -T` → QEMU 的真实路径。产物不链接 Mortise 运行时实现与 libc；`kmain` 无清理帧需求，`kernel.o` 无未定义符号，`boot.S` 不提供运行时占位符号

## 目录

| 文件 | 作用 |
| --- | --- |
| `boot.S` | Multiboot v1 头、32 位入口、页表、PAE/LME/PG、64 位入口、调用 `kmain`、isa-debug-exit |
| `kernel.mortise` | 无 `main`；`public export u64 kmain(u64 magic, u32* vga)` 校验 magic、向 VGA 写 `OK`、回读后返回 `0x2A` |
| `linker.ld` | 加载基址 1 MiB；排列 `.text` / `.rodata` / `.data` / `.bss`；丢弃 `.mortise` |
| `build.sh` | `mortisec --obj`、`gcc -c boot.S`、`ld -T`、`objcopy` 重封 ELF32、打印节信息 |
| `run.sh` | QEMU 无头运行并检查退出码，输出 `KERNEL_OK` 或失败原因 |

不在 `make test-examples` 的 `examples/*.mortise` 扫描范围；构建产物在本目录 `build/`

## 依赖

| 工具 | 用途 |
| --- | --- |
| `compiler/build/mortisec` | 编译 `kernel.mortise`；根目录执行 `make -C compiler` 构建 |
| `gcc` | 汇编 `boot.S` |
| `ld` | 按 `linker.ld` 链接 ELF64 镜像 |
| `objcopy` | 把 ELF64 镜像重封成 QEMU multiboot 可加载的 ELF32 容器 |
| `qemu-system-x86_64` | 运行镜像 |
| `timeout` | `run.sh` 的 10 秒上限 |

## 构建

```sh
examples/kernel-min/build.sh
```

输出包含 `kernel.o` 的未定义符号与 `kernel.elf` 的节表：

```text
kernel.o 未定义符号
kernel.elf 节信息
...
  [ 1] .text             PROGBITS        00100000 001000 00031c 00  AX  0   0 16
  [ 2] .rodata           PROGBITS        00101000 002000 000020 00   A  0   0 4096
  [ 3] .bss              NOBITS          00102000 003000 008000 00  WA  0   0 4096
...
```

中间产物 `build/kernel64.elf` 是 `ld` 产出的 ELF64；最终 `build/kernel.elf` 是重封后的 ELF32 容器。代码、入口与节地址不变

## 运行

```sh
examples/kernel-min/run.sh
```

成功输出：

```text
KERNEL_OK
```

等价命令：

```sh
qemu-system-x86_64 -kernel examples/kernel-min/build/kernel.elf \
    -display none -serial none -monitor none -no-reboot -m 64M \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04
echo $?   # 85
```

## 退出码

`kmain` 返回值经 `outb` 写到端口 `0xF4`，QEMU 退出码为 `(value << 1) | 1`

| `kmain` 返回值 | QEMU 退出码 | 含义 |
| --- | --- | --- |
| `0x2A` | 85 | 成功 |
| 1 | 3 | multiboot magic 不符 |
| 2 | 5 | VGA 指针为空 |
| 3 | 7 | VGA 回读不符 |
| — | 124 | `run.sh` 的 timeout |

## 启动路径

1. QEMU 按 Multiboot v1 加载 ELF32 到 1 MiB，进入 32 位保护模式，`eax = 0x2BADB002`、`ebx = multiboot info`
2. `_start` 保存入口寄存器，清 PML4 / PDPT / PD，建立前 2 MiB 的 2 MiB 页恒等映射
3. 置 CR4.PAE、CR3、EFER.LME、CR0.PG，`ljmp` 到 64 位代码段
4. 64 位入口重载数据段，设 `.bss` 栈顶并以 `rsp % 16 == 0` 调 `kmain`：`rdi` = magic，`rsi` = `0xB8000`
5. `kmain` 用 `sys::atomicStore/Load` 向 VGA 写 `OK` 并回读，读栈数组后返回 `0x2A`
6. 汇编把返回值写 `0xF4`，QEMU 退出

## 当前限制

| 限制 | 实测 | 本样例的绕法 |
| --- | --- | --- |
| QEMU multiboot 只收 ELF32 | ELF64 直接 `-kernel` 报 `Cannot load x86-64 image, give a 32bit one.` | `ld` 先产 ELF64，`objcopy -O elf32-i386` 重封；`boot.S` 自己切长模式 |
| 含清理需求的函数引用运行时符号 | `try/catch`、拥有型局部、复制类型形参等仍引用 `__cleanup_top` / `__throw_clean`（嵌套块仅在直接拥有需析构变量时发射块清理帧）；样例的 `kmain` 无清理需求，`nm -u` 无未定义符号 | `boot.S` 不提供占位符号；样例不使用 `try` / `throw` / 拥有型局部 |
| 无全局变量 | `public u64 counter = 0;` 是 `parse error: expected punctuation` | 状态放形参与定长栈数组 |
| 无 `volatile` | `volatile u64 x` 是 `parse error: expected punctuation` | MMIO 用 `sys::atomicStore/Load`；默认码生下直接 `*vga` 的写与回读也保留，但没有 `volatile` 保证 |
| 整数不能转指针 | `(u8*)0xB8000` 报 `cannot cast 's32' to 'u8*'` | 指针由 `boot.S` 通过 `rsi` 传入 |
| 无 `outb` / `in` 内建 | `sys::*` 是宿主系统调用封装，不含端口指令 | 退出与端口访问放 `boot.S` |
| `.mortise` 无运行期消费者 | 对象里有 `SHF_ALLOC` 的 `.mortise`（`path` / `unit` / `fn`；无运行时引用时省略 `dep runtime`） | `linker.ld` 用 `/DISCARD/` 丢弃；最终节表只有 `.text` / `.rodata` / `.bss` |
| 只有前 2 MiB 恒等映射 | 当前镜像 `0x100000`–`0x10a000` | 增加 PDE 或在 `boot.S` 扩大映射；本样例不越界 |
| 无中断 / IDT / TSS | `boot.S` 只做启动 | 后续需要 `naked` 入口或汇编 stub |
| 无串口输出 | QEMU 的 `-serial none`，VGA 写入在无头模式下不可见 | 成功与否由 VGA 回读与 isa-debug-exit 判定 |

`try` / `catch` 与运行期长度数组会引入更多运行时符号：前者需要 `__exc_top` / `__exc_*` / `__setjmp_save` / `__throw` / `__rethrow` / `__free`，后者需要 `__alloc` / `__free` / `__oom`。本样例都不使用

## 后续

语言与编译器侧缺口、优先级与下一步见 `docs/15-内核开发能力差距.md` 的「最小内核样例」一节
