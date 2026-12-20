# 14 Windows 适配

范围：Windows 10 x64 宿主与目标；mortisec 现状的 Linux 依赖、目标形态选项、分阶段计划、VM 实验结论

记号：**实测** = Windows 10 VM 内运行并留下输出；**待验证** = 需重启 / 提权 / 安装工具，未实测

盘点基准：2026-12-15 01:30，`commit caa01df` + 当时工作区快照

事实来源：`working/KERF-实施计划.md`、`compiler/src/codegen.c`、`compiler/src/elf.c`、`compiler/src/sema.c`、`stdlib/mortise/`

## 1 现状盘点：Linux 依赖点

判定基线：`mortisec --version` 输出 `mortisec 1.0.0` / `abi 5` / `edition 1` / `commit <提交>` / `target host x86_64 little-endian`；`--target` 取值 `host` / `tenon` / `windows`，`windows` 阶段 P2 已落地：`--elf` 产出 PE32+ 最小可执行（入口 `_start`、退出 `ExitProcess`、控制台输出 `WriteFile`，均经 KERNEL32 导入表）；P3 第一片在其上接通堆、时间、环境与参数（`VirtualAlloc` / `GetSystemTimePreciseAsFileTime` / `QueryPerformanceCounter` / `GetCommandLineW` / `GetEnvironmentStringsW`，见 §7）；分析与 JSON 模式照常；`--obj`/`--shared`/`--emit` 仍报 `error: --target windows: only --elf is supported (PE32+ executable; --obj/--shared/--emit are host/tenon only)` 并以退出码 2 结束；未知取值仍报 `unknown --target '<值>' (expected 'host', 'tenon' or 'windows')`

### 1.1 编译器运行时装配（compiler/src/codegen.c）

| 编号 | 位置（函数 / 行） | Linux 依赖 | 影响 |
| --- | --- | --- | --- |
| L01 | `gen_program` :10496–10513 | `_start` 从 `[rsp]` 取 argc、`rsp+8` 取 argv、`rsp+16+8*argc` 取 envp | Linux 进程入口栈布局；Windows 入口不压这些 |
| L02 | `gen_program` :10575 | 函数体尾 `hlt` | 交给 `replace_hlt` 换成 exit(60) |
| L03 | `emit_exit_code` :2338–2349 | `mov eax,60` + `syscall` | 正常退出路径 |
| L04 | `__alloc` / `__alloc_nolock` / `__free` :9588 / :9681 / :9831 | 4 KiB 页粒度、`mmap` 的 `-errno` 返回判定 | 分配器按 Linux 返回值语义写 |
| L05 | `__heap_grow` :9605–9672 | `mmap(9)` + `PROT_READ` / `PROT_WRITE` + `MAP_PRIVATE` / `MAP_ANONYMOUS(34)` | 堆增长唯一入口 |
| L06 | `__heap_lock_acquire` / `__heap_lock_release` :9076–9096 | `lock cmpxchg` 自旋 + `pause` | x86 架构依赖，非 OS 依赖 |
| L07 | `__sys_out` / `__sys_flush` :9011–9074 | `write(1)` 到 fd 1、64 KiB 缓冲 | stdout 唯一出口 |
| L08 | `__thread_spawn` :9122–9202 | `clone(56)`，flags 69376（`CLONE_VM` / `CLONE_FS` / `CLONE_FILES` / `CLONE_SIGHAND` / `CLONE_THREAD`） | 线程创建 |
| L09 | `__thread_spawn_arg` :9280–9390 | `mmap` 分配 [state 4K][guard 4K][栈] + `clone(56)` | 动态线程与栈尺寸 |
| L10 | `__thread_join` / `__thread_join_arg` :9207–9260 / :9554 | `futex(202)` FUTEX_WAIT 轮询 | join 阻塞 |
| L11 | `__co_create` / `__co_resume` / `__co_yield` / `__co_free` :9427–9553 | `mmap` 协程栈 + `futex` | 栈式协程 |
| L12 | `__throw` / `__throw_clean` :8860–8925 | 无系统调用；清理帧链经 `r14` 状态块寻址 | 入口装配依赖（`r14` 由 `_start` 设置） |
| L13 | `sys::invoke` 发射 :5819–5839 | `rax`=nr、`rdi/rsi/rdx/r10/r8/r9`、`syscall` | 任意 Linux 号直发 |
| L14 | `sys::read` / `sys::write` :5759–5782 | `read(0)` / `write(1)` | fd 读写 |
| L15 | `sys::open` :5842–5855 | `open(2)`，mode 420（0644） | 路径须 NUL 结尾 |
| L16 | `sys::close` :5929–5936 | `close(3)` | fd 生命周期 |
| L17 | `sys::unlink` :5856–5863 | `unlink(87)` | 删除文件 |
| L18 | `sys::rename` :5864–5876 | `rename(82)` | 移动 / 改名 |
| L19 | `sys::mkdir` :5877–5889 | `mkdir(83)` + mode | 建目录 |
| L20 | `sys::rmdir` :5890–5897 | `rmdir(84)` | 删目录 |
| L21 | `sys::getdents` :5898–5912 | `getdents64(217)` + `linux_dirent64` 记录布局 | 目录遍历的记录格式 |
| L22 | `sys::lseek` :5913–5928 | `lseek(8)` | 文件定位 |
| L23 | `sys::getpid` :6221–6225 | `getpid(39)` | 进程标识 |
| L24 | `sys::time` / `sys::timeMs` :6226–6252 | `clock_gettime(228)` CLOCK_REALTIME | 时间源 |
| L25 | `sys::sleepMs` :6253–6270 | `nanosleep(35)` | 睡眠 |
| L26 | `sys::getenv` / `__getenv` :5938–5945 / :10029–10060 | 遍历 L01 算出的 `__envp` | 环境变量来源 |
| L27 | `sys::futexWait` / `futexWake` / `futexWaitTimeout` :6087–6140 | `futex(202)` WAIT / WAKE / WAIT_BITSET | 同步原语 |
| L28 | `sys::atomic*` :6142–6219 | `lock xadd` / `lock cmpxchg` / `lock xchg` / `mfence` | x86 架构依赖，非 OS 依赖 |
| L29 | `rt_write_err` :8760–8780 | `write(1)` 到 fd 2 | 运行时错误信息出口 |
| L30 | 运行期错误退出码 :8915 / :9918 / :9955 / :9989 / :10025 / :10092 / :10537 | 70 未捕获异常、137 OOM、138 双重释放、71 非法转换、134 越界、139 空引用、140 泄漏 | 128+信号 的 Unix 惯例 |
| L31 | `_start` 状态块 :10489 | `r14` ← `__tstate_main` | 每线程帧链，与 TLS 无关 |

小节合计：31 条（28 条 OS 依赖 + 2 条 x86 架构依赖 + 1 条入口装配依赖）

### 1.2 产物格式（compiler/src/elf.c）

| 编号 | 位置（函数 / 行） | 现状 | 缺口 |
| --- | --- | --- | --- |
| L32 | `mc_elf_assemble` :1330–1520 | 只写 ELF64 头 + 2 个 `PT_LOAD` + 节头 + `.symtab` | 无 PE / COFF 写入路径 |
| L33 | 文件布局 :1349–1461 | 固定基址 `0x400000`、`p_offset = vaddr - 0x400000` | Windows 无此映射关系 |
| L34 | 入口 :1425 | `e_entry` = `_start` 符号地址 | PE 的 `AddressOfEntryPoint` 是 RVA |
| L35 | `mc_elf_assemble_obj` / `assemble_obj` :1553–1940 | ET_REL、`R_X86_64_64` / `PC32` / `PLT32`、`.rela.<段>` | COFF 重定位为 `IMAGE_REL_AMD64_*` |
| L36 | `mc_elf_assemble_shared` :1946+ | ET_DYN、无 `.dynamic`、重定位在 `.rela.dyn` | 无 `DT_*` / 导入表 / 导出表 |
| L37 | `.mortise` 元数据段 :608 | 自定义节，内容为行式文本（首行 `MORTISE 4 x86_64 little`） | Windows 无同名节处理方 |
| L38 | `replace_hlt` :1529–1551 | `hlt` → `mov edi,eax; mov eax,60; syscall` | 换成 `ExitProcess` 才可移植 |
| L39 | 全文 | 无 DOS stub、`IMAGE_NT_HEADERS64`、导入表、`.reloc`、`.pdata/.xdata` | Windows 加载器拒绝（实测 193） |

小节合计：8 条

P2 落地后：

| 编号 | 变化 |
| --- | --- |
| L32 | `elf.c` 增加 `mc_pe_assemble`，与 ELF 写入器共用同一受限汇编器与两遍扫描；只产 `.text`/`.rdata`/`.data`/`.bss`/`.idata` |
| L34 | 入口改为 `AddressOfEntryPoint`（RVA），由 `_start` 符号地址减 `ImageBase` 得出 |
| L38 | `replace_hlt` 只服务 host/tenon；Windows 目标的 `_start` 与运行时致命路径直接发 `ExitProcess` |
| L39 | DOS 头 + `e_lfanew` + `IMAGE_NT_HEADERS64` + 5 个节 + 导入表已由写入器覆盖；`.reloc`/`.pdata`/`.xdata` 仍缺（固定基址、无异常展开） |

P3 第一片落地后：

| 编号 | 变化 |
| --- | --- |
| L01 | PE 入口 `_start` 调 `__win_init`：`GetCommandLineW` 与 `GetEnvironmentStringsW` 取 UTF-16，转 UTF-8 后填 `__argv_ptrs` / `__envp`；`main(char** args)` 收 `__argv_ptrs`（NULL 结尾） |
| L04 | `__alloc` / `__realloc` / `__free` 的块头、尺寸分级、空闲链、双释放检测、泄漏计数不变；块来源换 `VirtualAlloc` |
| L05 | `__heap_grow` 的 `mmap(9)` 分支改为 `__win_virtual_alloc`（`VirtualAlloc(NULL, size, 12288, 4)`）；失败判据从 `-errno` 的有符号判定改为 0 判定 |
| L24 | `sys::time` / `timeMs` 改走 `__win_clock_gettime`（`GetSystemTimePreciseAsFileTime` 减 1601 起偏移） |
| L25 | `sys::sleepMs` 改走 `Sleep` |
| L26 | `sys::getenv` 的 `__envp` 由 `GetEnvironmentStringsW` 的 UTF-8 副本填充 |
| L30 | 运行时致命消息在 Windows 下经 `__win_write` 写 stderr（不带行号）；退出码取低 8 位，与 Linux `exit(2)` 口径一致 |
| L23 | `sys::getpid` 改走 `GetCurrentProcessId` |

### 1.3 标准库宿主原语（stdlib/mortise）

| 编号 | 库与入口 | 依赖 | 备注 |
| --- | --- | --- | --- |
| L40 | `io/fs.mortise`：`openRead` / `openWrite` / `openAppend` / `close` / `readInto` / `writeAll` / `mkdir` / `rmdir` / `listDir` / `seek` / `remove` / `rename` / `statCode` | `sys::open` / `close` / `read` / `write` / `mkdir` / `rmdir` / `getdents` / `lseek` / `unlink` / `rename` + `sys::invoke(262)`（newfstatat） | 10 个内建 + 1 个裸号 |
| L41 | `io/stdio.mortise`：`print*` / `flush` / `readLine` | `sys::out` / `sys::flush` / `sys::read` | 控制台文本 |
| L42 | `lang/process.mortise`：`spawn` / `wait` / `waitFor` / `poll` / `kill` / `chdir` / `getcwd` / `runCaptured` | 22 处 `sys::invoke`：57 / 59 / 60 / 62 / 79 / 80 / 109 / 14 / 61 / 2 / 3 | 进程模型 |
| L43 | `lang/system.mortise`：`getpid` / `now` / `nowMs` / `nowMonoMs` / `nowMonoNanos` / `sleep` / `getenv` / `hasEnv` | `sys::getpid` / `time` / `timeMs` / `sleepMs` / `getenv` + `sys::invoke(228)` ×3 | 单调时钟 = 228 + clockid 1 |
| L44 | `lang/signals.mortise`：`block` / `unblock` / `setMask` / `SignalFd` / `take` / `wait` / `close` / `waitSignal` / `ignore` | 10 处 `sys::invoke`：14 ×3 / 289 / 0 / 7 / 3 / 128 ×2 / 13 | signalfd 为 Linux 专有 |
| L45 | `net/socket.mortise`：`rawSocket` / `rawClose` / `setReuseAddr` / `setNonBlocking` / `setOptInt` / `setOptTimeval` / `sockName` / `sockError` / `connect` / `connectNonBlocking` / `sendPtr` / `recvPtr` / `recvFull` / `shutdownWrite` / `listen` / `accept` / `open` / `sendTo` / `recvFrom` / `wait` / `init` / `waitOnce` / `ctl` | 28 处 `sys::invoke`：41 / 42 / 43 / 44 / 45 / 48 / 49 / 50 / 51 / 54 / 55 / 72 / 7 / 291 / 233 / 232 / 3 | fd 语义 + epoll |
| L46 | `net/coio.mortise`：`coYield` | `sys::coYield` | 用户态让出，无系统调用 |
| L47 | `security/csprng.mortise`：`fillGetrandom` / `fillUrandom` / `randomBytes` / `randomNew` / `randomU64` | 2 处 `sys::invoke`：318（getrandom）；回退路径 `sys::open` / `read` / `close` 读 `/dev/urandom` | 两条随机源 |
| L48 | `util/concurrent/thread.mortise`：`spawnThread` / `spawnThreadArg` / `joinThreadArg` 与原子包装 | `sys::spawnThread*` / `joinThreadArg` + `sys::futexWait` / `Wake` / `WaitTimeout` + `sys::atomic*` | 20 处 `atomicFence` |
| L49 | `util/concurrent/co.mortise`：`coCreate` / `coResume` / `coYield` / `coFree` | `sys::co*` | 协程 API |
| L50 | `time/instant.mortise` | `sys::timeMs` | 时间取整 |
| L51 | `util/logging.mortise` | `sys::write` + `sys::timeMs` | 日志落 stderr |
| L52 | `security/hash.mortise`、`util/hashmap.mortise` | 无 `sys::` 调用 | 纯计算，非依赖点 |

小节合计：13 条（L52 为零依赖的事实登记）

`sys::invoke` 处数分布（`grep` 实测）：

| 库文件 | 处数 | 出现的内核号 |
| --- | --- | --- |
| `net/socket.mortise` | 28 | 41 / 42 / 43 / 44 / 45 / 48 / 49 / 50 / 51 / 54 / 55 / 72 / 7 / 291 / 233 / 232 / 3 |
| `lang/process.mortise` | 22 | 57 / 59 / 60 / 62 / 79 / 80 / 109 / 14 / 61 / 2 / 3 |
| `lang/signals.mortise` | 10 | 14 / 289 / 0 / 7 / 3 / 128 / 13 |
| `lang/system.mortise` | 3 | 228 |
| `security/csprng.mortise` | 2 | 318 |
| `io/fs.mortise` | 1 | 262 |
| 合计 | 66 | — |

### 1.4 编译器可执行文件自身

| 编号 | 位置 | 依赖 | 影响 |
| --- | --- | --- | --- |
| L53 | `compiler/Makefile` :1–14 | `CC ?= gcc`、`-std=c11`、`.o` 规则 | 构建需 Linux / MinGW 工具链 |
| L54 | `main.c` :11–15、`lib.c` :19 | `<dirent.h>` `<sys/stat.h>` `<unistd.h>` `<sys/wait.h>`；`stat` / `lstat` / `opendir` / `readdir` | 文件枚举与 `--lib` / `--stdlib` 发现 |
| L55 | `main.c` 的 `run` 子命令 :1594–1611 | `fork` / `execv` / `waitpid` | 本机运行依赖 POSIX 进程 API |
| L56 | `main.c` 的 `print_version` :959 | 固定行 `target host x86_64 little-endian` | 平台声明无取值空间 |
| L57 | `docs/tools/check-examples.mjs` :163–186 | `--emit` 文本交 `gcc -c` + `ld` | 第二条编译路径只在 Linux 存在 |

小节合计：5 条

### 1.5 合计

| 组 | 条数 | 其中 OS 依赖 | 其中架构依赖 | 其中入口装配 | 其中事实登记 |
| --- | --- | --- | --- | --- | --- |
| 运行时装配 | 31 | 28 | 2 | 1 | 0 |
| 产物格式 | 8 | 8 | 0 | 0 | 0 |
| 标准库 | 13 | 12 | 0 | 0 | 1 |
| 编译器自身 | 5 | 5 | 0 | 0 | 0 |
| 合计 | 57 | 53 | 2 | 1 | 1 |

## 2 目标形态选项

### 2.1 a）WSL 下继续用 Linux 产物

| 项 | 内容 |
| --- | --- |
| 产物 | 不变：ELF64 ET_EXEC（现行 `--elf`） |
| 新增 | 无 |
| 前置（WSL1） | 启用可选特性 `Microsoft-Windows-Subsystem-Linux` + 安装发行版 |
| 前置（WSL2） | 再加 `VirtualMachinePlatform`；VM 侧需 `nested-hw-virt=on`（VM 关机后可改） |
| 限制 | Windows 原生进程不能 `CreateProcessW` 一个 ELF（实测 `GetLastError = 193`）；跨界只能经 `wsl.exe` 或 `\wsl$`；路径、权限、行尾在边界两侧语义不同 |
| VM 现状（实测） | 两个可选特性均 `Disabled`；`wsl` 状态子命令退出 50、`wsl -l -v` 退出 1、`wsl` 版本子命令退出 1；无发行版目录；`C:\Windows\System32\lxss` 不存在；`nested-hw-virt=off` |
| 未测 | WSL1 启用后的 ELF 执行、`clone` / `futex` / `epoll` 覆盖度、`/dev/urandom` 路径 |

### 2.2 b）产出 PE32+

| 项 | 内容 |
| --- | --- |
| 产物 | PE32+（`IMAGE_NT_HEADERS64`，subsystem 3 = console） |
| 写入器 | DOS stub + `e_lfanew` + 节表 + 可选头 + `DataDirectory` + `.reloc` + `.pdata/.xdata`（x64 unwind） |
| 导入 | `KERNEL32.dll`（`WriteFile` / `GetStdHandle` / `CreateFileW` / `VirtualAlloc` / `CreateThread` / `ExitProcess`）；可选 `msvcrt.dll` / `ucrtbase.dll` |
| 运行时改写 | L01–L31 逐条：`mmap`→`VirtualAlloc`、`write`→`WriteFile`、`open`→`CreateFileW`、`getdents`→`FindFirstFileW`、`clock_gettime`→`QueryPerformanceCounter`、`nanosleep`→`Sleep`、`getenv`→`GetEnvironmentVariableW`、`clone`→`CreateThread`、`futex`→`WaitOnAddress`、`exit(60)`→`ExitProcess` |
| `_start` | 改用 `GetCommandLineW` / `GetEnvironmentStringsW` 取参数与环境；用 `ExitProcess` 结束（入口返回没有 CRT 兜底） |
| 与 msvcrt 链接 | 需 `mainCRTStartup` 入口，与 `_start` 冲突；CRT 的 `malloc` 与运行时 `__alloc` 并存为两个堆 |
| 调用约定 | 内部 ABI 为 SysV（`rdi/rsi/rdx/rcx/r8/r9`、无 shadow space）；Win64 为 `rcx/rdx/r8/r9` + 32 字节 shadow；仅边界需 thunk |
| 无对应物 | `fork`、`signalfd`、`rt_sigtimedwait`、`epoll`、`/dev/urandom`、fd 编号 |
| 实测 | `ml64 /c` + `link /SUBSYSTEM:CONSOLE /ENTRY:start /NODEFAULTLIB` 可产出 0-CRT PE32+；`dumpbin /headers` 显示 `8664 machine (x64)` / `3 subsystem (Windows CUI)` / `4000 size of image`；`dumpbin /imports` 仅 `KERNEL32.dll` 的 `WriteFile` / `GetStdHandle`；控制台输出与退出码 7 均正常 |
| 自产 PE（P2） | `s32 main() { return 7; }` + `--target windows --elf -o prog.exe` → 6 656 字节；`cmd /c prog.exe` 退出码 7；`dumpbin /headers` 显示 `8664 machine (x64)` / `1000 entry point (0000000140001000)` / `3 subsystem (Windows CUI)`；`dumpbin /imports` 为 KERNEL32 的 `ExitProcess` / `GetStdHandle` / `WriteFile`；`println("hi from PE")` 版本输出该行并以 3 退出 |

### 2.3 c）中间路线：COFF .obj + 外部 link.exe

| 项 | 内容 |
| --- | --- |
| 产物 | COFF（`IMAGE_FILE_MACHINE_AMD64`）+ 外部 `link.exe` |
| 需新增 | COFF 写入器：`IMAGE_FILE_HEADER` / `IMAGE_SECTION_HEADER`、符号表、`IMAGE_REL_AMD64_ADDR64` / `REL32` / `REL32_1..5` |
| 元数据 | `.mortise` 段需在 COFF 下另定节名与属性；`lib.c` 的读取器只认 ELF 段表 |
| 现有 `--obj` | ET_REL + `R_X86_64_*` + `.rela.<段>`；`link.exe` 拒绝（实测 `LNK1107`，偏移 `0x638`；`dumpbin` 报 `LNK4048`） |
| 限制 | `link.exe` 需要 `/ENTRY` 或 CRT 入口；`--emit` 文本是 GAS 语法（`.intel_syntax noprefix` / `.global` / `.section`），VM 内无 `as` / `ld`（实测） |
| 优点 | 复用现成链接器：导入库、`.reloc`、unwind、PDB 由链接器生成，后端只需发字节与重定位 |
| 未测 | 自写 COFF 与 `link.exe` 的符号 / 重定位兼容性 |

### 2.4 d）交叉：保留 ELF，Windows 侧只跑驱动

| 项 | 内容 |
| --- | --- |
| 产物 | 不变；Windows 侧不执行 Mortise 产物 |
| 事实 | Kerf 只有计划文档 `working/KERF-实施计划.md`；文中写明「实现语言：Mortise（宿主 Linux 工具）」「明确不做：… Windows/macOS 宿主」 |
| 循环 | Kerf 本身是 Mortise 程序 → 其 Windows 运行仍落到 a / b / c；`mortisec` 是 gcc 构建的 Linux ELF（L53–L55）→ 驱动需远端或在 WSL 内调用 |
| 净效果 | 只把「构建编排」搬到 Windows，不解决产物执行与编译器宿主 |

### 2.5 对比

| 选项 | 产物 | 编译器改动 | 标准库改动 | 外部工具 | 主要限制 | 实测 |
| --- | --- | --- | --- | --- | --- | --- |
| a）WSL | 不变 | 无 | 无 | WSL + 发行版 | 原生进程不认 ELF；VM 需嵌套虚拟化（WSL2） | 特性 Disabled、无发行版 |
| b）PE32+ | PE32+ | PE 写入器 + `_start` + 31 条运行时原语 | 12 个库的 `sys::` 映射 | 无（自含）或 `msvcrt` | 导入表 / 重定位 / unwind 全自写；无 `fork` | 0-CRT PE 由 `ml64` + `link` 生成成功 |
| c）COFF | COFF | COFF 写入器 + 目标选择 | 同 b | `link.exe` + 导入库 | 元数据段与 `lib.c` 读取器需重构 | `link.exe` 拒绝 ELF 目标（LNK1107） |
| d）驱动 | 不变 | 无 | 无 | WSL 或远端 `mortisec` | Kerf 未实现；仍是 Mortise 程序 | 无实现 |

## 3 分阶段计划

| 阶段 | 主题 | 最小可验证目标 | 主要改动 | 风险 |
| --- | --- | --- | --- | --- |
| P0 | 基线与门禁 | §1 的 57 条与 §4 实测值可复跑；`mortisec --version` 的 `abi 5` / `target host x86_64 little-endian` 不变 | 无 | `sys::` 新增原语未登记导致清单漂移 |
| P1 | 目标开关 | `--target windows` 从 `unknown --target` 变为受控取值；分析与 JSON 模式照常，产物模式明确拒绝（已落地） | `main.c` 目标枚举与 usage、`codegen.h` 的 `MC_TARGET_WINDOWS`、后续 `codegen.c` / `elf.c` 分支 | host / tenon 两个分支已散布 40 余处，新增一维放大组合 |
| P2 | PE32+ 最小可执行（已落地） | `s32 main() { return 7; }` → `.exe`；`cmd /c` 退出码 7；`dumpbin /headers` 显示 `8664 machine (x64)` / `3 subsystem` | PE 写入器、Windows 版 `_start`、`__sys_flush` 走 `WriteFile` | 加载失败只报 193 /「不是有效的 Win32 应用程序」，无字段级诊断；空节会被加载器整体拒绝（已规避） |
| P3a | 运行时原语第一片：堆 / 时间 / 环境 / 参数（已落地） | 堆 + `println` 程序在 VM 与 Linux 输出一致、退出码一致；`--heap-size` 上限与 `--check-leaks` 同码 | `sys::` 在 Windows 目标改发 Win32；`--heap-size` 由分配器记账；命令行与环境块转 UTF-8 | 无 fd、无路径、无线程 |
| P3b | 运行时原语第二片：文件 IO | `examples/wordcount.mortise` 在 Windows 读文件并输出，退出码与 Linux 一致 | `io/fs` 的 `sys::` 号表替换（`CreateFileW` / `ReadFile` / `WriteFile` / `FindFirstFileW`）；`io/stdio` 的 stdin | fd 与 HANDLE 语义、路径分隔符、控制台代码页、错误码从 `-errno` 改为 `GetLastError` |
| P4 | 并发与网络 | `sys::spawnThreadArg` 双线程计数与 join；`net/socket` 的 127.0.0.1 TCP echo | `clone`→`CreateThread`、`futex`→`WaitOnAddress`、`socket`→`ws2_32`（`WSAStartup` / `SOCKET`）、`poll/epoll`→`WSAPoll` / IOCP | 无 `fork` 对应物（`lang/process` 的 `spawn` 语义需重定义）；`signalfd` 无对应物 |
| P5 | 宿主工具链（`mortisec` 本体与 Kerf） | `mortisec.exe` 对 `examples/` 完成 `--check`；Kerf 完成一次 build | `main.c` / `lib.c` 的 POSIX 调用替换（`opendir` / `readdir` / `stat` / `fork` / `execv` / `waitpid`）、构建脚本、Kerf 实现 | 编译器宿主层覆盖 `--lib` / `--libdir` / `--stdlib` / `--deps-json` 的文件枚举路径 |

阶段数：6（P0–P5）

各阶段要点：

- P0 不改代码；§1 的条目与 §4 的实测输出即对照；`--target` 的拒绝行为、`--elf` 的 ET_EXEC 布局、`--obj` 的 ET_REL 重定位类型三处可作回归基线
- P1 只开放目标取值，不产出新格式；`--elf` 在 `windows` 目标下以明确诊断拒绝，避免「目标名接受但产物不变」的静默错编
- P2 刻意不含标准库：只验证 PE 结构、入口、退出码、`WriteFile` 四件事
- P3a 的验收用例取只含堆与 `println` 的程序（文件 IO 未接通前 `examples/wordcount.mortise` 跑不了），输出与退出码和 Linux 侧逐行对齐，不新增语言特性
- P3b 的验收用例取 `examples/` 现有程序，退出码与 Linux 侧对齐
- P4 的 `fork` 缺口需要语义决策：`lang/process` 的 `spawn` 要么改为 `CreateProcessW` + 管道重定向，要么在 Windows 目标下移除
- P5 与 P1–P4 可并行；`mortisec` 的宿主层不依赖产物格式

## 4 Windows 侧实验清单

### 4.1 环境事实（实测）

| 项 | 值 |
| --- | --- |
| 宿主 | VirtualBox `Windows10`，NAT 端口转发 `127.0.0.1:2222` → 客机 22 |
| 系统 | Microsoft Windows 10 专业工作站版，build 19045，AMD64 |
| 主机名 / 用户 | `DESKTOP-OJS1C5E` / `Administrator` |
| PowerShell | 5.1.19041.7802（SSH 默认 shell） |
| MSVC | Visual Studio 18 Community，`cl` / `link` / `ml64` 14.51.36231、`dumpbin` 14.51.36260.0（HostX64\x64） |
| Windows SDK | 10.0.26100.0；`um\x64\kernel32.lib` / `ucrt\x64\ucrt.lib` 均存在 |
| CRT 库 | `msvcrt.lib` / `libcmt.lib` / `vcruntime.lib` 存在；`libucrt.lib` 不在该目录 |
| 其他工具 | git 2.55.0、node 26.13.0、python 3.14.7、cmake、nmake、winget 1.29.380 |
| 缺失 | `gcc` / `g++` / `clang` / `ld` / `objdump`（Git 自带 bash / sh / grep / sed，无 binutils / make） |
| WSL | `Microsoft-Windows-Subsystem-Linux`、`VirtualMachinePlatform` 均 `Disabled`；无发行版；`wsl` 状态子命令退出 50 |
| 虚拟化 | `nested-hw-virt=off`（宿主 VirtualBox 设置） |
| 磁盘 / 网络 | C: 可用 49.1 GB；`curl https://www.microsoft.com` 返回 200 |
| 共享盘 | `Z:` 可列出（只读） |

### 4.2 实验与结果（实测）

| 编号 | 实验 | 做法 | 结果 | 判定 |
| --- | --- | --- | --- | --- |
| E01 | 直接执行 mortisec 产物 | `--elf` 产 14904 字节的 `s32 main(){return 7;}`，scp 到 `C:\Windows\Temp` | `CreateProcessW` 返回 FALSE，`GetLastError = 193`（`ERROR_BAD_EXE_FORMAT`，提示「不是有效的 Win32 应用程序」）；`Start-Process` 抛「系统找不到所需的全部信息」 | 不能跑 |
| E02 | `dumpbin` 读 ELF | `dumpbin /headers hello.elf` | `warning LNK4048: 无效的格式文件；已忽略` | 无 ELF 解析 |
| E03 | `link.exe` 吃 `--obj` 产物 | 库单元 `--obj` → `objlib.o`（ET_REL，含 `.mortise` / `.rela.text`） | `dumpbin` → `LNK4048`；`link` → `fatal error LNK1107: 文件无效或损坏: 无法在 0x638 处读取` | 不能链 |
| E04 | WSL 可用性 | `Get-WindowsOptionalFeature` + `wsl` 三条命令 | 两特性 `Disabled`；`wsl` 状态子命令退出 50、`wsl -l -v` 退出 1、`wsl` 版本子命令退出 1；无发行版包目录 | 无 WSL |
| E05 | 嵌套虚拟化 | `VBoxManage showvminfo` 的机器可读输出 | `nested-hw-virt=off`、`hwvirtex=on` / `nestedpaging=on` | WSL2 需先改设置 |
| E06 | MSVC 工具链自检 | `cl hi.c` + 运行 | 编译成功；`Start-Process -Wait` 取到退出码 5 | 工具链可用 |
| E07 | 0-CRT PE32+ | `ml64 /c main.asm` + `link /SUBSYSTEM:CONSOLE /ENTRY:start` + `kernel32.lib` | `cmd /c pe_probe.exe` → `EXITCODE=7`；`dumpbin /headers` → `8664 machine (x64)` / `1000 entry point (0000000140001000)` / `3 subsystem (Windows CUI)` / `4000 size of image` | PE 路线可行 |
| E08 | 0-CRT PE 的控制台输出 | `GetStdHandle(-11)` + `WriteFile` | 输出 `hello from PE32+ without CRT`，退出码 0 | 无 CRT 可写控制台 |
| E09 | 无默认库链接 | E07 加 `/NODEFAULTLIB` | 链接成功；`dumpbin /imports` 仅 `KERNEL32.dll` 的 `WriteFile` / `GetStdHandle` | 无 CRT 依赖 |
| E10 | GNU 工具缺失 | `Get-Command` 扫 `C:\Program Files\Git\usr\bin` | 有 `bash` / `sh` / `grep` / `sed`；无 `ld` / `objdump` / `as` / `make` | `--emit` + `gcc/ld` 路径在 VM 内不可用 |
| E11 | 网络与安装能力 | `curl` + `winget` 版本命令 | HTTP 200、302；winget 1.29.380 | 可装工具（未装） |
| E12 | 共享盘 | 列 `Z:\` | 可列目录（`relay` / `win-test` / `BloomeryGUI`）；只读 | 只作文件投递 |
| E13 | 自产 PE 退出码 | `--target windows --elf` 产 `prog.exe`（6 656 B），scp 到 `C:\Windows\Temp` 后 `cmd /c prog.exe` | `CMD_EXIT=7` | 入口与 `ExitProcess` 链正确 |
| E14 | 自产 PE 头 | `dumpbin /headers prog.exe` / `dumpbin /imports prog.exe` | `8664 machine (x64)` / `1000 entry point (0000000140001000)` / `3 subsystem (Windows CUI)` / `IMP KERNEL32.dll` + `ExitProcess` / `GetStdHandle` / `WriteFile` | PE32+ / console / 导入表正确 |
| E15 | 自产 PE 控制台输出 | `println("hi from PE")` 的 PE 版本 | 输出 `hi from PE`，退出码 3 | `__sys_flush` → `__win_write`（`GetStdHandle` + `WriteFile`）可用 |
| E16 | 空节拒载 | 手写汇编只含 `.text`/`.data`/`.idata` 时，写入器仍补空 `.rdata`/`.bss`（修复前） | `CreateProcess` 193 /「不是有效的 Win32 应用程序」 | 空节必须不产；已改为按 `VirtualSize` 过滤 |
| E17 | P3 冒烟：堆 / 时间 / argv / 环境 | `compiler/tests/tools/windows-p3-smoke.sh`（宿主 ELF 与 PE32+ 各跑一次） | 15 行 stdout 与 Linux 逐行一致、退出码 0；`--heap-size 65536` 两侧 137；`--check-leaks` 两侧 140 | 堆、时间、参数、环境、诊断输出可用 |
| E18 | 非 ASCII 参数与环境 | PowerShell 传 `中文` 与 `😀`（代理对）作 argv、`P3ENV=中文` | argv 字节序列 `E4 B8 AD E6 96 87` / `F0 9F 98 80`；env 字节序列 `228,184,173,230,150,135` | UTF-16 → UTF-8 含代理对 |
| E19 | 473 个码生夹具批量对拍（当前语料；2026-12-21 复测） | 469 个（排除 3 个线程夹具与 1 个自定义节夹具）`--target windows --elf` 产物在 VM 逐个执行，退出码与 `.exit` 比对 | 468 一致；1 处不一致：`arr_elem_width_store` 退出码 6 / 期望 0（`new T[字面量]` 栈数组未清零）；`foreach_shapes` 本次 36 / 36；0 个无 `.exit` 或 skip | 堆/输出路径覆盖到位；剩余 1 例为宿主既有语义问题 |
| E20 | PE 默认后端与 `-g` 抽查（2026-12-21） | 11 个夹具（10 个码生 + `static_win`）各以默认、`-g`、`--no-gc --no-opt --no-icf -g` 产 PE 33 个；`p3_heap_time_env` / `p3_heap_cap` / `p3_leak` 的 `-g` 版；VM 执行 | 33 个产物 30 个符合预期，`arr_elem_width_store` 三变体 6 / 期望 0（同 E19）；`foreach_shapes` 36 / 36、`static_win` 42 / 42；`-g` 版 P3 stdout 15 行一致、上限 137、泄漏 140；`selfhost-pe-diff` 9 样本 × 默认 / `--default` / `--debug` / `--default --debug` 全过，自持产 18 个 PE 在 VM 结果同 C | 默认后端与 `-g` 的 PE 在 VM 可执行；`-g` 不产调试信息 |

### 4.3 待验证

| 项 | 阻塞原因 |
| --- | --- |
| WSL1 下的 ELF 执行与 syscall 覆盖 | 需启用可选特性并重启 VM |
| WSL2 | 需 `nested-hw-virt=on`（VM 关机）+ 双特性 + 发行版 |
| 自写 COFF 与 `link.exe` 兼容性 | 需 COFF 写入器（`--target windows --obj` 仍拒绝） |
| MinGW-w64 / MSYS2 下的 `--emit` 第二路径 | 需 winget 安装（未装） |
| PE 的控制台编码（UTF-8 vs 代码页 936） | 需 PE 版 `print` 的代码页处理 |
| PE 的文件 IO / 线程 / 网络 | P3b / P4（`sys::open` 等仍发 Linux 号） |
| PE 的 `.reloc` / ASLR | 固定基址 `0x140000000`、`DllCharacteristics` 不置 `DYNAMIC_BASE` |
| PE 的 `.pdata` / `.xdata`（x64 unwind） | P2 不含异常展开；运行时异常路径按 `ExitProcess` 退出 |
| `mortisec.exe` | 需编译器宿主层移植 |

## 5 立即可做的三件事（本仓库内）

| 事项 | 落点 | 内容 | 验收 |
| --- | --- | --- | --- |
| 产物契约用例 | `compiler/tests/tools/elf-contract.py` + `compiler/Makefile` 的 `test-elf-contract` | 解析 `--elf` 产物：ET_EXEC、`e_entry` = `_start`、2 个 `PT_LOAD`、首个 `PT_LOAD` 虚拟地址 `0x401000`；解析 `--obj` 产物：ET_REL、`.rela.text` 与 `.mortise` 存在；P2 起解析 `--target windows --elf` 产物：PE 签名、machine 0x8664、PE32+ magic、subsystem 3、节表与入口、导入表（KERNEL32 的 12 个函数）、IAT，及三种产物模式拒绝 | `make test-elf-contract`；已接入 `make test` |
| `--target windows` 取值用例 | `compiler/Makefile` 的 `test-cli` + `tests/tools/elf-contract.py` | P1：`error: --target windows: PE32+ backend not implemented yet`、退出码 2；P2：`--elf` 产出 `pei-x86-64`，`--obj`/`--shared`/`--emit` 报 `only --elf is supported` 并退出 2 | `make test-cli` / `make test-elf-contract` |
| PE 样板脚本 | `docs/tools/pe-sample.ps1` | 固化 `ml64 /c` → `link /SUBSYSTEM:CONSOLE /ENTRY:start /NODEFAULTLIB` 两步；断言 `dumpbin /headers` 的 `8664 machine (x64)` / `3 subsystem`、`dumpbin /imports` 的 KERNEL32 三个导入、运行输出与退出码 | `powershell -ExecutionPolicy Bypass -File docs/tools/pe-sample.ps1 -OutDir <目录>`；2026-12-15 在 VM 实测通过（输出 `PE sample: ok`） |

三件事均不改编译器源码、不改标准库、不改现有测试

## 6 P2 落地记录（PE32+ 最小可执行）

### 6.1 产物布局

| 项 | 值 |
| --- | --- |
| 镜像基址 / 节对齐 / 文件对齐 | `0x140000000` / `0x1000` / `0x200` |
| 头 | DOS 头 64 字节（无 stub，`e_lfanew = 0x40`）+ `PE\0\0` + COFF（machine `0x8664`、PE32+ 可选头 `0xF0`）+ 节表 |
| 节 | `.text`(RX) / `.rdata`(R) / `.data`(RW) / `.bss`(RW，仅 `VirtualSize`) / `.idata`(RW) |
| 导入 | `KERNEL32.dll` 的 `ExitProcess` / `GetStdHandle` / `WriteFile`；ILT + IAT + hint/name；`DataDirectory[1]` 与 `[12]` |
| 入口 | `_start` 的 RVA（最小例 `0x1000`） |
| 重定位 | 无（固定基址；`DllCharacteristics` 只置 `NX_COMPAT`，不置 `DYNAMIC_BASE`） |
| 最小例体积 | 8 192 字节；`SizeOfImage = 0xA1000`（运行时 `.bss` 约 616 KiB；P2 时 6 656 字节 / `0x56000` / 约 320 KiB，P3 的命令行与环境缓冲再增约 300 KiB） |
| 空节 | `VirtualSize` 为 0 的节不产（加载器拒绝空节，见 §4.2 E16） |

写入器为 `compiler/src/elf.c` 的 `mc_pe_assemble`：与 ELF 路径共用同一受限汇编器（`run_pass` 两遍扫描），
第一遍后按节计量排 RVA/文件偏移、定义 `__imp_*` 符号，第二遍编码；随后写头、节表、节内容与导入表

### 6.2 入口与退出

- `_start`（Windows）：`and rsp, -16` → `call __win_init`（命令行与环境块转 UTF-8，P3）→
  `lea rdi, [rip + __argv_ptrs]` → `call main` → `push rax; call __sys_flush; pop rax` →
  `mov ecx, eax; and ecx, 255` → `call qword ptr [rip + __imp_ExitProcess]`；
  不读栈上 argc/argv/envp（PE 入口不按 SysV 栈布局进入）
- `emit_exit_code`：host `exit(60)`、tenon `SYS_EXIT(28)`、windows `mov ecx,<code>` + `and ecx, 255` + `ExitProcess`；
  未捕获异常 / 双重释放 / OOM / 越界 / 空引用 / 泄漏检查的退出路径同此
- 控制台：`__sys_flush` 与 `__sys_out` 的超大块路径走 `__win_write`（内部 SysV → Win64 thunk：
  `GetStdHandle` + `WriteFile`，`lpOverlapped` 置 0）；`rt_write_err` 经同一 thunk 写 stderr
- 进程参数、环境、堆、时间已改走 Win32（§7）；文件、线程、网络仍走 Linux 系统调用（P3b / P4）

### 6.3 测试

- `tests/tools/elf-contract.py`：新增 PE 断言（签名 / machine / PE32+ magic / subsystem / 节表 / 入口 /
  `SizeOfImage` / `SizeOfHeaders` / 节 RVA 顺序 / 文件边界 / 导入 DLL 与 12 个函数 / IAT / 三种产物模式拒绝 / `--check`）；
  Linux 侧运行，不依赖 VM
- `compiler/Makefile` 的 `test-cli`：`--elf --target windows` 产出 `pei-x86-64`；
  `--obj` / `--shared` / `--emit` 报 `only --elf is supported` 并退出 2
- VM 侧证据：§4.2 E13–E15

### 6.4 复现

```bash
cd compiler
printf 's32 main() { return 7; }\n' > /tmp/min.mortise
./build/mortisec --elf --target windows /tmp/min.mortise -o /tmp/prog.exe
scp -F ~/.ssh/config /tmp/prog.exe 'winvm:C:/Windows/Temp/prog.exe'
# VM：cmd /c prog.exe → 7；dumpbin /headers prog.exe / dumpbin /imports prog.exe
```

### 6.5 剩余限制

| 项 | 状态 |
| --- | --- |
| 产物模式 | `--target windows` 只放行 `--elf`；`--obj`/`--shared` 需 COFF 写入器 |
| 重定位 / ASLR | 固定基址，无 `.reloc`；加载地址冲突时加载器拒绝 |
| 异常展开 | 无 `.pdata`/`.xdata`；异常路径只保证退出码 |
| argv / 环境变量 | 已接通（`GetCommandLineW` / `GetEnvironmentStringsW` → UTF-8）；参数表上限 1024 项、环境表 4096 项 |
| 运行时原语 | 堆 / 时间 / 环境已改 Win32；文件 / 线程 / 网络仍为 Linux 号（P3b / P4） |
| 控制台代码页 | 未处理（UTF-8 与代码页 936 的差异留给 P3b） |


## 7 P3a 落地记录（堆 / 时间 / 环境 / 参数）

### 7.1 Win32 映射清单

导入表只含 `KERNEL32.dll`，12 个函数（P2 的 3 个 + P3 的 9 个）：

| 用途 | Win32 API | 发射位置（`compiler/src`） | 返回语义 |
| --- | --- | --- | --- |
| 进程退出 | `ExitProcess` | `emit_exit_code` | 退出码取低 8 位，与 Linux `exit(2)` 截断一致 |
| 控制台句柄 | `GetStdHandle` | `__win_write`（P2） | `STD_OUTPUT_HANDLE` / `STD_ERROR_HANDLE` |
| 控制台写 | `WriteFile` | `__win_write`、`__sys_flush`、超大块路径（P2） | 同步写，`lpOverlapped = NULL` |
| 堆块 | `VirtualAlloc` | `__win_virtual_alloc` ← `__heap_grow` | 64 KiB 对齐、已清零；失败 0 |
| 墙钟 | `GetSystemTimePreciseAsFileTime` | `__win_clock_gettime`（clockid 0） | 100 ns 自 1601-01-01；减 `116444736000000000` 得 Unix 时间 |
| 单调计数 | `QueryPerformanceCounter` | `__win_clock_gettime`（clockid ≠ 0） | 计数；频率经下一项取一次后缓存 |
| 单调频率 | `QueryPerformanceFrequency` | `__win_clock_gettime` | 固定频率 |
| 睡眠 | `Sleep` | `__win_sleep` ← `sys::sleepMs` | 毫秒 |
| 进程标识 | `GetCurrentProcessId` | `__win_getpid` ← `sys::getpid` | PID |
| 命令行 | `GetCommandLineW` | `__win_init` | UTF-16 整行 |
| 环境块 | `GetEnvironmentStringsW` | `__win_init` | UTF-16 双 NUL 结尾块 |
| 释放环境块 | `FreeEnvironmentStringsW` | `__win_init` | 归还系统块 |

`sys::invoke(228, clockid, &ts, ...)` 在 Windows 目标下按 clockid 转 `__win_clock_gettime`（值语义同 Linux：成功返回 0，`ts[0]` 秒、`ts[1]` 纳秒）；其余内核号仍原样发 `syscall`（P3b / P4）

### 7.2 堆：选 `VirtualAlloc`

- 块来源：`__heap_grow` 的 `mmap(9)` 分支在 Windows 目标换成 `VirtualAlloc(NULL, chunk, 12288, 4)`（`MEM_COMMIT | MEM_RESERVE`、`PAGE_READWRITE`）
- 选它的理由：与 `mmap` 一样**页对齐且清零**，`new T[n]` 与对象字段依赖的「新块为零」语义不变；`HeapAlloc` 不保证清零、`HeapReAlloc` 会搬块，分配器的块头（`[blk-8]` 长度）、尺寸分级（16..256 每 16 字节一档）、地址排序空闲链、双释放检测与泄漏计数都依赖这些前提
- `memory::alloc` / `realloc` / `free` 的对外语义与宿主一致：`free` 只把块放回空闲链，**不调 `VirtualFree`**，与 Linux 目标 `mmap` 不 `munmap` 的行为相同
- 4 MiB 起步、`need + 8 KiB` 取大的分块策略不变；一次 6 MiB 分配与随后 1 MiB 分配在 VM 实测通过（E17 之外的补充用例）
- `--heap-size`：沿用 `[65536, 1073741824]` 范围，由分配器记账（`__heap_limit` / `__heap_used`），不预留地址空间；超上限时 `new` 以 137 结束（E17），`memory::alloc` 返回 null；Windows 侧没有额外需要映射的 `RLIMIT` 类限制，故不拒绝
- `.bss` 增加约 300 KiB 静态缓冲（命令行 128 KiB、环境块 128 KiB、参数表 8 KiB、环境表 32 KiB、频率 8 B），只占虚拟内存，不进文件

### 7.3 时间

| 入口 | 路径 | 口径 |
| --- | --- | --- |
| `sys::time` | `__win_clock_gettime(0, ts)` | Unix 秒 |
| `sys::timeMs` | 同上 + `sec*1000 + nsec/1e6` | Unix 毫秒 |
| `lang.system.nowMonoMs` / `nowMonoNanos` | `sys::invoke(228, 1, ts)` → QPC | 单调秒/纳秒（`sec = ticks / freq`、`nsec = (ticks % freq) * 1e9 / freq`） |
| `sys::sleepMs` | `Sleep(ms)` | 毫秒 |
| `sys::getpid` | `GetCurrentProcessId` | 进程标识 |

单调钟原点是开机（QPC），与 Linux `CLOCK_MONOTONIC` 的「未指定原点、只保证不回退」语义一致；频率首次调用取一次并缓存（当前 Windows 目标无线程，无并发首次调用竞争）

### 7.4 环境与参数

- `__win_init`：`GetCommandLineW` → `__win_utf16_to_utf8` → `__win_split_args` 就地切分；`GetEnvironmentStringsW` → 逐条转 UTF-8 存进 `__win_envbuf`，指针表 `__env_ptrs` 以 NULL 结尾，`__envp` 指向它；环境块用 `FreeEnvironmentStringsW` 归还
- UTF-16 → UTF-8：BMP 1–3 字节、代理对 4 字节、孤立代理项写 `U+FFFD`（`EF BF BD`）；实测 `中文` → `E4 B8 AD E6 96 87`、`😀` → `F0 9F 98 80`（E18）
- 命令行切分：`CommandLineToArgvW` 的规则（空白分隔、双引号成组、`n` 个反斜杠后接引号时折半并决定转义/切换引号态）；UTF-8 多字节序列的字节均 ≥ `0x80`，与空格 / `"` / `\` 不重叠，故按字节处理
- `main(char** args)`：`rdi = __argv_ptrs`，元素是 NUL 结尾的 UTF-8 `char*`，无 argc；`args[0]` 是程序路径；`argsCount` / `argCopy` / `argAt` 等 `lang.system` 辅助照常工作
- 上限与截断：参数表 1024 项、环境表 4096 项，超出部分丢弃；命令行与环境块按 Windows 的 32767 个 UTF-16 单元上限预留 128 KiB
- 环境变量名按字节精确匹配（与 Linux 目标一致，不做 Windows 的大小写折叠）；`=C:=...` 这类隐藏项以 `=` 开头，名字查找不会命中

### 7.5 运行时错误输出与退出码

- Windows 目标的致命消息（未捕获异常 / OOM / 非法转换 / 越界 / 空引用 / 泄漏）统一经 `rt_write_err` → `__win_write(…, 2)` 写 stderr；文案与宿主 `*_AT` 版本同前缀但**不带行号**
- 退出码：`ExitProcess` 收 `ecx` 前先 `and ecx, 255`，与 Linux `exit(2)` 的低 8 位截断一致；致命码 70 / 71 / 134 / 137 / 138 / 139 / 140 均小于 256，不受影响

### 7.6 复跑

```bash
cd compiler
make
# 主用例：堆 / 时间 / argv / 环境 / 上限 / 泄漏（宿主 ELF 与 PE32+ 对拍）
tests/tools/windows-p3-smoke.sh
# 全量码生夹具：473 个夹具中 469 个 PE 产物在 VM 上执行，退出码与 .exit 比对（排除 3 个线程夹具与 1 个自定义节夹具）
tests/tools/windows-p3-fixtures.sh
```

### 7.7 剩余限制

| 项 | 状态 |
| --- | --- |
| 文件 IO | `sys::open` / `read` / `write` / `getdents` / `lseek` / `stat` 仍发 Linux 号，Windows 下不可用（P3b） |
| 线程 / 协程 / 信号 | `clone` / `futex` / `signalfd` 未映射（P4）；3 个线程夹具不在批量对拍内 |
| 自定义节 | `--target windows` 拒绝自定义节；`attrs_layout_section`（`.text.boot`）不入批量对拍，自持 PE 对拍中为负例 |
| 网络 | `net/socket` 的 `sys::invoke` 号未映射（P4） |
| `sys::invoke` | 只映射 228（`clock_gettime`）；其余号原样发 `syscall` |
| 控制台代码页 | 输出按 UTF-8 字节直写；控制台代码页 936 下的显示由宿主终端决定 |
| 未初始化栈数组 | `new T[字面量]` 不显式清零（宿主既有行为）；2 个码生夹具受影响，本次复测 `arr_elem_width_store` 退出码 6 / 期望 0、`foreach_shapes` 36 / 36 |
| 静态缓冲上限 | 参数 1024 项、环境 4096 项、命令行与环境块各 128 KiB；超出截断 |
| `--heap-size` | 只是分配器记账上限，不向系统预留；进程地址空间不受它约束 |
| 时间源可用性 | `GetSystemTimePreciseAsFileTime` 需 Windows 8 及以上；无 `GetSystemTimeAsFileTime` 回退 |
| 控制台部分写 | `__win_write` 只调一次 `WriteFile`，不按 `lpNumberOfBytesWritten` 续写（P2 既有；控制台大块输出可能截断） |
| 非堆指针守卫 | `__free` 以 `p < __heap_lo` 判定非堆指针；Windows 的 `VirtualAlloc` 地址（实测 `0x670008`）低于镜像基址 `0x140000000`，静态地址不再被该守卫拦住；码生不对字面量发 `__free`，469 个可执行夹具（当前语料复测）未触发 |
| 产物模式 | 仍只放行 `--elf`；无 `.reloc` / `.pdata` / `.xdata` |
| 调试信息（`-g`） | PE 产物无调试节 / 调试目录；`-g` 跳过 opt / ICF，`.file` / `.loc` 不进入 PE（11 个抽查夹具与 `--no-opt --no-icf` 逐字节一致） |
