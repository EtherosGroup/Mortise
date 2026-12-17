# kernel-min —— 最小内核样例与软件中断入口

以 Mortise 顶层 `export` 函数作为内核入口，验证 `--obj --freestanding` → `boot.S` → `ld -T` → QEMU 的真实路径；并演示汇编 stub 接管软件中断、按 SysV 调用 Mortise 导出的处理函数、`iretq` 返回。IDT 门与 IDTR 由 Mortise 侧 `mortise.arch.x86_64` 的纯函数助手构造（`init_idt`），`load_idt` 用 `#asm` 执行 `lidt`。`--freestanding` 在编译期拒绝运行时符号引用；产物不链接 Mortise 运行时实现与 libc；`kmain`、`init_idt` 与 `on_int` 都无清理帧需求，`kernel.o` 无未定义符号，`boot.S` 不提供运行时占位符号

## 目录

| 文件 | 作用 |
| --- | --- |
| `boot.S` | Multiboot v1 头、32 位入口、页表、PAE/LME/PG、64 位入口、`.bss` 的 IDT / IDTR 缓冲、`int $0x80` stub、调用 `init_idt` / `load_idt` / `kmain` / `on_int`、结果检查、isa-debug-exit |
| `kernel.mortise` | 无 `main`；`init_idt` 用 `mortise.arch.x86_64` 助手清空并填充 IDT（向量 `0x80` 门）与 IDTR；`load_idt` 为 `#asm` 裸汇编函数（`lidt [rdi]`）；`kmain` 校验 magic 与 VGA；`on_int(u64 vec, u64* frame)` 校验向量与帧标记、写 `frame[1]`、返回 `0x2A` |
| `linker.ld` | 加载基址 1 MiB；排列 `.text` / `.rodata` / `.data` / `.bss`；丢弃 `.mortise` |
| `build.sh` | `mortisec --obj --freestanding`（输入 `kernel.mortise` + `stdlib/mortise/arch/x86_64.mortise`）、`gcc -c boot.S`、`ld -T`、`objcopy` 重封 ELF32、检查未定义符号与节表 |
| `run.sh` | QEMU 无头运行，检查退出码，输出 `KERNEL_OK` 或失败原因 |

不在 `make test-examples` 的 `examples/*.mortise` 扫描范围；构建产物在本目录 `build/`

## 依赖

| 工具 | 用途 |
| --- | --- |
| `compiler/build/mortisec` | 编译 `kernel.mortise` 与 `mortise.arch.x86_64` 源模块；根目录执行 `make -C compiler` 构建 |
| `gcc` | 汇编 `boot.S` |
| `ld` | 按 `linker.ld` 链接 ELF64 镜像 |
| `objcopy` | 把 ELF64 镜像重封成 QEMU multiboot 可加载的 ELF32 容器 |
| `qemu-system-x86_64` | 运行镜像 |
| `timeout` | `run.sh` 的 10 秒上限 |

## 构建

```sh
examples/kernel-min/build.sh
```

输出包含 `kernel.o` 的未定义符号（应为空）与 `kernel.elf` 的节表：

```text
kernel.o 未定义符号
kernel.elf 节信息
...
  [ 1] .text             PROGBITS        00100000 001000 00282c 00  AX  0   0 16
  [ 2] .rodata           PROGBITS        00103000 004000 000030 00   A  0   0 4096
  [ 3] .bss              NOBITS          00104000 005000 009010 00  WA  0   0 4096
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

## 当前已能做

- 普通 `export` 函数作为内核入口，接收汇编传入的 `u64` 与指针
- 汇编 stub 保存 15 个通用寄存器，按 SysV 调 `export` 的处理函数，恢复后 `iretq`
- 软件 `int $0x80` 经 `.bss` 中的 IDT 进入 stub；处理函数可读写传入的帧
- IDT / IDTR 由 `mortise.arch.x86_64` 的 `setIdtGate` / `setIdtr` 纯函数助手构造，`load_idt`（`#asm`）执行 `lidt`；`x86_64.mortise` 作为输入随 `kernel.mortise` 编入 `kernel.o`
- 处理函数、初始化函数与内核入口都可保持无运行时引用：`nm -u build/kernel.o` 为空，`--freestanding` 检查通过
- `kmain`、`init_idt`、中断处理函数、帧写回四类结果分开检查；失败原因有不同的 QEMU 退出码
- 与现有 `ld` 链接脚本、`objcopy` ELF32 重封、`run.sh` 检查兼容

## 退出码

`boot.S` 最终把结果写到端口 `0xF4`，QEMU 退出码为 `(value << 1) | 1`

| `boot.S` 写出值 | QEMU 退出码 | 含义 |
| --- | --- | --- |
| `0x2A` | 85 | 成功：`kmain` 校验通过，中断处理函数已执行且返回值与帧标记一致 |
| 1 | 3 | `kmain`：multiboot magic 不符 |
| 2 | 5 | `kmain`：VGA 指针为空 |
| 3 | 7 | `kmain`：VGA 回读不符 |
| `0x33` | 103 | `init_idt` 失败：`setIdtGate` 或 `setIdtr` 参数校验返回 false |
| `0x30` | 97 | 中断未触发：`int_seen == 0`，`on_int` 未执行 |
| `0x31` | 99 | `on_int` 返回值不是 `0x2A`（`on_int` 自身失败返回 `0xE1..0xE3`） |
| `0x32` | 101 | `on_int` 未写回 `frame[1]`（返回后 `r14 != 0x2A`） |
| — | 124 | `run.sh` 的 timeout |

`kmain` 或 `init_idt` 失败时 `boot.S` 不触发中断，直接写出失败值退出

## 启动路径

1. QEMU 按 Multiboot v1 加载 ELF32 到 1 MiB，进入 32 位保护模式，`eax = 0x2BADB002`、`ebx = multiboot info`
2. `_start` 保存入口寄存器，清 PML4 / PDPT / PD，建立前 2 MiB 的 2 MiB 页恒等映射
3. 置 CR4.PAE、CR3、EFER.LME、CR0.PG，`ljmp` 到 64 位代码段
4. 64 位入口重载数据段，设 `.bss` 栈顶；以 `ptr` 参数调 `init_idt(&int_idt, &int_idt_desc, &int80_stub)` 清空并填充 IDT（向量 `0x80` 门）与 IDTR，再调 `load_idt(&int_idt_desc)` 执行 `lidt`；失败写出 `0x33`
5. 以 `rsp % 16 == 0` 调 `kmain`：`rdi` = magic，`rsi` = `0xB8000`；`kmain` 用 `sys::atomicStore/Load` 向 VGA 写 `OK` 并回读，读栈数组后返回 `0x2A`
6. `boot.S` 校验 `kmain` 返回值，设 `r15 = 0xC0DE`、`r14 = 0`，执行 `int $0x80`
7. stub 保存寄存器后调 `on_int(0x80, frame)`；处理函数写 `frame[1] = 0x2A` 并返回 `0x2A`
8. stub 恢复寄存器并 `iretq`；`boot.S` 校验 `int_seen`、`int_result` 与 `r14`，写出最终退出值

## 中断入口

- IDT / IDTR 位于 `.bss`；`init_idt` 用循环清零 4096 字节 IDT，用 `setIdtGate` 装向量 `0x80`（selector `0x08`、type_attr `0x8E`：P=1、DPL=0、64 位中断门，IST=0），用 `setIdtr` 写 limit `0x0FFF` / 64 位 base；`load_idt`（`#asm`）执行 `lidt [rdi]`
- `IF` 保持 0，由软件 `int $0x80` 触发；未接 PIC / APIC，硬件中断不会投递
- 同特权级（ring0）中断不切换栈，CPU 在当前栈压 RFLAGS / CS / RIP；因此不需要 TSS
- stub 低地址起保存帧：`r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax`
- 处理函数收到 `vec` 与 `frame` 指针；`frame[0]` 是入口 `r15` 标记，`frame[1]` 是 `r14` 写回槽
- 调用处理函数前用 `andq $-16, %rsp` 对齐栈，帧基址保存在已入栈的 `r12`；返回后从帧恢复寄存器并 `iretq`
- `on_int` 校验 `vec == 0x80`、`frame != null`、`frame[0] == 0xC0DE`；成功时写 `frame[1] = 0x2A` 并返回 `0x2A`
- `boot.S` 检查：`int_seen == 1`、`int_result == 0x2A`、`r14 == 0x2A`；三项分别对应退出码 97 / 99 / 101

对照实测（临时改动 boot/kernel 后运行）：`int $0x80` 换成 `nop` → QEMU 97；`on_int` 返回 `0x2B` → 99；不写 `frame[1]` → 101；原样 → 85 / `KERNEL_OK`

`init_idt` 的失败路径另测：临时把 `setIdtGate` 调用参数改成 `ist = 8` → 返回 1 → `0x33` / QEMU 103（未破坏 IDT）

## 当前限制

| 限制 | 实测 | 本样例的绕法 |
| --- | --- | --- |
| QEMU multiboot 只收 ELF32 | ELF64 直接 `-kernel` 报 `Cannot load x86-64 image, give a 32bit one.` | `ld` 先产 ELF64，`objcopy -O elf32-i386` 重封；`boot.S` 自己切长模式 |
| 含清理需求的函数引用运行时符号 | `try/catch`、拥有型局部、复制类型形参等仍引用 `__cleanup_top` / `__throw_clean`（嵌套块仅在直接拥有需析构变量时发射块清理帧）；`--freestanding` 下这类单元编译期报错、退出码 2 并列出符号；样例的 `kmain` / `init_idt` / `on_int` 无清理需求，`nm -u` 无未定义符号 | `boot.S` 不提供占位符号；样例不使用 `try` / `throw` / 拥有型局部 |
| 无硬件中断 / TSS / IST / ring3 | `IF` 保持 0，未接 PIC / APIC；同特权级软件 `int $0x80` 可返回，不依赖 TSS；异常带错误码时栈布局不同；布局助手不自动构造全局表、不装载 `lgdt` / `lidt` / `ltr`、不配置 TSS / IST | 只演示 ring0 软件中断向量 `0x80`；IDT / IDTR 用 `mortise.arch.x86_64` 助手构造、`#asm` 执行 `lidt`；硬件 IRQ、异常与用户态切换留给后续 |
| 中断帧与 ABI 限制 | stub 保存 15 个通用寄存器，不保存 XMM / FPU；处理函数必须是 SysV 普通函数；IDT 只装一扇门 | 当前处理函数只做整数运算与内存写 |
| `.mortise` 无运行期消费者 | `--obj --freestanding` 仍按库单元发射带 `SHF_ALLOC` 的 `.mortise`（`path` / `unit` / `fn`；无运行时引用时省略 `dep runtime`） | `linker.ld` 用 `/DISCARD/` 丢弃；最终节表只有 `.text` / `.rodata` / `.bss` |
| 只有前 2 MiB 恒等映射 | 当前镜像 `.text` `0x100000`、`.rodata` `0x103000`、`.bss` `0x104000`–`0x10d010` | 增加 PDE 或在 `boot.S` 扩大映射；本样例不越界 |
| 无串口输出 | QEMU 的 `-serial none`，VGA 写入在无头模式下不可见 | 成功与否由 VGA 回读、中断结果与 isa-debug-exit 判定 |

`try` / `catch` 与运行期长度数组会引入更多运行时符号：前者需要 `__exc_top` / `__exc_*` / `__setjmp_save` / `__throw` / `__rethrow` / `__free`，后者需要 `__alloc` / `__free` / `__oom`。本样例都不使用

`boot.S` 的 `int80_stub` / `int_idt` / `int_idt_desc` / `int_seen` / `int_result` 都是 `boot.o` 内部符号；跨目标文件符号为 `on_int`、`init_idt`、`load_idt`（`kernel.o` 导出，`boot.o` 调用）；`x86_64.mortise` 的 public 助手也作为库单元导出在 `kernel.o` 中；`linker.ld` 无需改动

## 后续

语言与编译器侧缺口、优先级与下一步见 `docs/15-内核开发能力差距.md` 的「最小内核样例」与「中断入口演示」两节
