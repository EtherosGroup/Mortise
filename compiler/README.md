# Mortise 编译器（mortisec）

用 C 实现 Mortise 语言的编译器，目标后端为 Tenon（x86_64）ELF。

## 当前进度

**前端第一阶段 — 词法分析器 + 语法分析器 + AST（已完成，已测试）**

- `src/token.h`：token 类型、标点/运算符编码、源码位置。
- `src/lexer.c`：完整词法——全部关键字、运算符（含 `::`、`...`）、
  整数（十进制 / `0x` / `0b`）、浮点、字符/字符串字面量与转义、三种注释。
- `src/ast.h` / `src/ast.c`：AST 定义与打印（按 arena 设计不释放节点）。
- `src/parser.c`：递归下降语法分析器，覆盖核心语法——
  包 / 库(`library namespace …;`) / 导入(含 `.`、`::member`、`::*`、`.**`) / 命名空间 / 注解声明与使用 /
  class / copy class / interface(接口类) / abstract(抽象类) / enum(枚举类) / 泛型(`<T require …>`) /
  继承(extends) / 实现接口(implements + override) / 构造 / 析构 / 方法(含无体抽象方法) / 字段(self/final) /
  上下文关键字 transform / from / iteration（含 `construct` 简写）/ move / require、控制流(if/else, for/while/foreach, switch/case, break/continue/return,
  try/catch(含 `catch(...)`)/finally, throw) / 显式转换 `(类型)表达式` / 完整运算符与优先级（三目、位、逻辑、移位、赋值）。
- `src/main.c`：驱动 CLI。`mortisec <file>` 打印 token 流；`mortisec --parse <file>` 打印 AST；
  `mortisec --check <file>` 运行语义/类型检查；`mortisec --emit <file>` 生成 x86_64 汇编。

**前端第二阶段 — 语义 / 类型检查（已完成，已测试）**

- `src/sema.h` / `src/sema.c`：符号表（作用域链）、类型解析与兼容性判断、表达式/语句类型检查。
- 覆盖：基础类型 + 类类型 + 指针/引用/数组；顶层函数 / 类（字段、方法、构造、析构、transform/from）；
  表达式（字面量、标识符、一元/二元/三元、赋值、调用、成员访问、`new`、显式转换）；
  语句（变量声明、if/while/for/foreach/switch/return/throw/try-catch、块）。
- 错误：未定义符号、未知类型、类型不匹配、参数数量/类型不符、return 类型不符、条件非 bool 等，均带 行:列。

**前端第三阶段 — 所有权/借用检查 + 注解展开 + 泛型（已完成，已测试）**

- **所有权/借用**：移动语义（赋值/传参/返回移动，移动后使用报错）；借用（`&` 可变独占、`final Foo&` 不可变可多并存、借用冲突、借用期间不可移动）。
- **注解展开**：`@Getter`/`@Setter`/`@Data` 在语义阶段生成 getter/setter 并附加到类成员（`final` 字段不生成 setter）。
  注解是普通成员：使用前需 `import mortise.util.annotation.data::Getter;`（或 `::*`）—— 规范 4.2/15.1。
- **泛型**：`class<T require Bound>` 声明与约束校验；`Foo<s32>` 使用与类型参数数量校验；泛型方法调用/返回的类型替换。
- **泛型函数/方法**：`T f<T require Bound>(T x)`；调用点按实参推断类型实参，每个实参组合按需生成一个实例并**按具体类型检查函数体**；未特化骨架不发射（与泛型类同口径）；实例符号 `<函数>$<实参>` / `<类>_<方法>$<实参><签名>`；接口/抽象方法、类型参数做实参明确拒绝。
- **泛型类的泛型方法**：`class Box<T> { U pick<U>(U x) }`；在已具体化的接收者上调用（`Box<s32>` / `Box<Foo>`），类参数取接收者、方法参数取调用点（推断或 `::<>`）；实例符号 `<类>$<类实参>_<方法>$<方法实参><签名>`，挂在特化类上（`--gc` 随类保留）；未具体化接收者与「方法参数名与类参数同名」各报单条诊断。
- **泛型基类继承**：`class Child<T> extends Base<T>` / `extends Base<s32>` / `extends Base<Box<T>>`；父类按实参特化（`Child<s32>` 的父类是 `Base$s32`），子类合并字段/方法/构造器/虚表；父类成员在子类上下文按实参替换后检查（`super(...)`、覆盖、抽象实现、接口实现、析构链）；跨库泛型父类复用库内预编译实例（`instance Base<s32>;`），缺实参/个数/约束不符与未预编译各有定点诊断；夹具 `tests/codegen/generic_inherit_*`、`tests/sema/generic_base_*`。
- **定长数组**：`new Type[size]`（`size` 为整数表达式，非整数报错）；`new Type[]` 空数组。

**外部函数接口 `export` / `extern`（规范 §19；已完成，已测试）**

- 顶层函数 `export`：发射符号固定为简单名，ELF 全局可见；源码可见性不变；重载 / 泛型 / `main` 不可 `export`；作为 GC 根保留
- 顶层函数 `extern`：无函数体声明，按简单名调用外部汇编/C 符号；不产生定义、不进入 GC 根；与同单元同名定义冲突报错
- 同单元导出裸名重复报错；库元数据 `fn` 行记录导出函数的实际符号名，`--lib` 消费方按元数据调用
- 方法与类等非顶层位置报错；已知限制与待确认见 `docs/15` §3

**全局数据 / `readonly` / `volatile` / 指针整数互转（规范 §20–§23；已测试）**

- `global` 顶层数据：修饰符任意顺序，常量表达式初值（算术位运算折叠、`final` 全局引用、字符串字面量）、`.data` / `.bss` / `.rodata` 段、`char[]` 长度（不含 NUL）、静态数组长度头（`arrLen` 可用）、`copy class` 零初始化、`final` 绑定只读、带析构拥有类报错；`export` / `extern` 数据简单符号名，`--gc` 保留 `export` 全局
- `readonly T` 类型前缀（深只读，与 `final` 正交，可用于全局 / 局部 / 形参 / 字段）；字符串字面量在 `.rodata`（写入为 UB）；`readonly` 全局放 `.rodata`
- 指针 / 整数互转：显式 `(T*)整数` 与 `(uptr)` 等指针宽整数转换；窄化指针→整数仍拒绝
- 元数据升 **ABI 5**：`var` / `ext` / `exp` 行、`readonly` 类型编码与 `volatile:` 类型前缀；读取侧拒绝 ABI 2/3/4 旧库；`--lib` 导入命名空间 `public` 全局并保持易失限定
- `volatile T` 类型前缀（深易失，可与 `readonly` 任意顺序组合；全局 / 局部 / 形参 / 字段 / 返回类型）：每次读写直出独立内存访问；码生对含易失访问函数输出标记，窥孔优化与 ICF 整段跳过（非易失函数优化不变）；`volatile T` → `T` 拒绝（顶层标量值副本除外）
- 回归 `make test-globals`、`make test-volatile`（`tests/tools/check-volatile.py`）与 `tests/sema/volatile_*` / `tests/codegen/volatile_runtime`；数组 `.bss` 例外等限制见 `docs/15` §7.1

**编译器属性 `#align` / `#section` 与自定义节（规范 §24；第一批，已测试）**

- `#align(n)`（1..65536 的 2 的幂）：类字段偏移插入填充、类对齐与大小含尾部填充、`calign` 元数据、全局 `.p2align` 与 `var` 实际对齐；`new` 的堆分配器只保证 16 字节对齐，类对齐 > 16 的 `new` 报语义错误
- `#section("name")`：顶层函数（flags `AX`）与顶层 `global`（只读 `A` / 可写 `AW`）进入自定义节；`--emit` 透传 `.section`、`--obj` / `--shared` / `--elf` 内置汇编器与 ELF 写入器支持任意命名节；`--target windows` 拒绝自定义节
- 元数据 **ABI 4 起**：新增 `calign` / `fsec`，`var` 节名可为自定义节（ABI 5 沿用并新增 `volatile:` 前缀）；读取侧拒绝 ABI 2/3/4 旧库
- 回归 `make test-attrs`（`tests/tools/check-attrs.py`）与 `tests/sema/attrs_errors` / `tests/codegen/attrs_layout_section`；限制与待确认见 `docs/15` §7.5

**`#asm` 裸汇编函数与内核指令（规范 §25；第一批，已测试）**

- `#asm` 声明修饰符：顶层函数（含 `export`）与普通类方法（`this` 在 `rdi`）的函数体是原始汇编文本，标签后逐字输出，不发射序言 / 尾声 / 函数清理帧 / 异常 handler（naked，`ret` 由作者写）；指令以换行或 `;` 分隔，`#` 到行尾为行注释、`/* */` 为块注释、行首 `//` 为整行注释（与 GNU as Intel 语法一致）
- 拒绝构造器、析构器、`transform` / `from` / `override` / `iteration`、抽象方法、泛型函数 / 方法、`extern`、与 `#align` 组合以及类 / 字段 / 全局数据位置；`#section` 可用于顶层 `#asm` 函数；`#asm` 其余修饰符任意顺序
- 符号 / 命名空间 / `export` / `--gc` 根 / `--lib` 元数据（`fn` / `exp` / `fsec`，ABI 仍为 5）与普通函数一致；`--freestanding` 运行时引用扫描覆盖原文；`--emit` / `--elf` / `--obj` / `--shared` 四条路径均可产出
- 码生在原文两侧发 `# MORTISE_ASM_BEGIN` / `# MORTISE_ASM_END`：`opt.c` 整段跳过标记区间、`icf.c` 钉住含标记区间的块（两个同形 `#asm` 函数不合并）；优化器把新增系统 / 特权指令与 `mov crN` 归为未知保守处理
- 内置汇编器在 `elf.c` 新增（编码与 GNU as 逐字节一致）：`in` / `out`（8/16/32 位、imm8 或 `dx`）、`rdmsr` / `wrmsr`、`cpuid`、`rdtsc`、`cli` / `sti`、`hlt`、`lgdt` / `lidt`、`ltr`、`iretq`、`int imm8`（另接受 `int $0x80`）、`invlpg`、`mov r64, cr0..cr15` / `mov cr0..cr15, r64`、`mov sreg`、`swapgs`、`sysret`（别名 `sysretq`）、`pushfq` / `popfq`、`pause` 与 `[reg]` / `[reg ± imm]` / `[rip + sym]` 内存操作数；指令扩展第一批新增通用扩展（`lfence` / `sfence`、`clflush` / `clflushopt`、`prefetch*`、`ud2` / `int3` / `rdtscp` / `rdpmc` / `invd` / `wbinvd` / `clts` / `xgetbv` / `xsetbv`、`bswap`、`popcnt` / `lzcnt` / `tzcnt` / `bsf` / `bsr`、`bt*`、`rol` / `ror`、`shld` / `shrd`、全部 `cmovcc` / `setcc` / `jcc` 条件别名、`movbe`、`movnti`、`rdrand` / `rdseed`、`push` / `pop` 内存与 16 位形式）与 SSE / SSE2 / SSSE3 / SSE4 packed（`xmm0..xmm15`，含 REX.R/B/X；`movaps` / `movdqa` / `movdqu` / `movd` / `movq`、算术 / 比较 / 逻辑 / 混排 / 转换、`padd*` / `psub*` / `pmul*` / `pabs*` / `pmin*` / `pmax*` / `pack*` / `punpck*`、packed 移位与 `pextr*` / `pinsr*`、`ldmxcsr` / `stmxcsr` 等）；指令扩展第二批新增 AVX / AVX2 / FMA3 的 VEX 编码（`ymm0..ymm15`、VEX 2/3 字节前缀、map 0F / 0F38 / 0F3A、pp none / 66 / F3 / F2、W / L、R / X / B / vvvv，3/4 操作数、内存 / 立即数、FMA 132 / 213 / 231 的 fmadd / fmsub / fnmadd / fnmsub / fmaddsub / fmsubadd 的 ps / pd / ss / sd、`ymmword ptr`）；EVEX / AVX-512（含 `vexpand` 等）、APX、AES / SHA / BMI 与表外指令未编码（见 docs/15 §7.3）；`--emit` 交 GNU as 路径逐字输出原文
- 回归 `make test-asm-func`（`tests/tools/check-asm-func.py`）、`make test-asm-encoding`（`tests/asm/encoding_cases.txt` 新增用例）与 `tests/sema/asm_*` / `tests/codegen/asm_func_runtime`；含 SSE / AVX / AVX2 / FMA3 运行期夹具（AVX2 / FMA 按 CPU 特性检测跳过）、`--obj` / `--shared` / `--target windows` PE 编译断言；实现口径见 `docs/07` §2.10，限制与待确认见 `docs/15` §7.3

**`asm()` / `asmVoid()` 编译器内建与 `mortise.arch.x86_64` 模块（规范 §26；第二批，已测试）**

- 标准库 `stdlib/mortise/arch/x86_64.mortise`（`package mortise.arch; library namespace x86_64;`）声明 `public extern u64 asm(char[] code[, u64 a0..a5])` 与 `public extern void asmVoid(char[] code[, u64 a0..a5])`；`code` 必须是字符串字面量（Intel 语法、换行或 `;` 分隔、注释规则同 `#asm`、末尾写 `ret` 且编译器不追加），非字面量报 `asm: code must be a string literal`；参数仅 `u64`、最多 6 个（指针需显式 `(u64)` 转换）
- 编译器按 package + namespace + 名称识别内建：sema 拦截调用并校验签名 / 字面量 / 实参数，codegen 为每个调用点合成一个符号唯一的局部裸汇编函数（`__asm_builtin$N`）并按普通 SysV 调用发射（`rdi` / `rsi` / `rdx` / `rcx` / `r8` / `r9`；`asm` 取 `rax`，`asmVoid` 丢弃）；caller-saved 寄存器 / 标志 / 内存视为被破坏；无自动栈对齐 / 寄存器保存 / 清理帧
- 内建声明不发射定义与运行时符号，不进入 `fn` / `ext` 元数据；库元数据用 `asmfn` 行（ABI 5 增量行），`--lib` 消费方（.o / .so）可直接 import；`--elf` / `--obj` / `--shared` / `--emit` 全路径与 `--gc`、`--freestanding`、`--check` 均已覆盖
- 合成段两侧带 `# MORTISE_ASM_BEGIN` / `# MORTISE_ASM_END`：文本优化与 ICF 整段跳过，两个同形调用点各自保留独立符号与原文；`--freestanding` 照常扫描 `asm` 原文中的运行时符号（注释内的不计）；`ret` 缺失时落入后续生成文本（未定义行为）
- 回归 `make test-asm-builtin`（`tests/tools/check-asm-builtin.py`）与 `tests/stdlib/asm_builtin`；实现口径见 `docs/07` §2.11，限制与待确认见 `docs/15` §7.3
- **内联汇编语句 `asm { ... }`（规范 §28）**：`asm` 是上下文关键字（语句位置且后跟 `{`；`asm(...)` 内建调用与 `asm` 标识符不变），块内原始文本规则同 `#asm`，宿主函数照常发射序言 / 尾声 / 清理帧 / handler；`[name]` 解析局部 / 形参 / `this` 栈槽与可见全局数据（`export` / `extern` / 同命名空间 / 同文件文件局部），块内 `name:` 标签与跳转 / 调用引用改写为 `__iasm$<块号>$<name>`（同块重名报错、不泄漏）；caller-saved / 标志 / 内存视为破坏；码生在函数两侧发 `# MORTISE_INLINE_ASM_FUNC_BEGIN/END`、块两侧发 `# MORTISE_INLINE_ASM_BEGIN/END`，优化 / ICF 整函数跳过；元数据 ABI 5 不变；`--gc` 不改（asm 文本引用不计根）、`--freestanding` 扫描含原文文本、`--target windows` 不回归；回归 `make test-inline-asm`（`tests/tools/check-inline-asm.py`）与 `tests/sema/inline_asm_*` / `tests/codegen/inline_asm_runtime`；实现口径见 `docs/07` §2.12，限制与待确认（EVEX / AVX-512 等指令扩展下一批）见 `docs/15` §7.3

**`mortise.arch.x86_64` IDT / GDT / TSS 布局与纯函数助手（规范 §26.4；第三批，已测试）**

- 标准库 `stdlib/mortise/arch/x86_64.mortise` 新增布局常量访问函数：IDT 门 16 字节（`IDT_OFFSET_LOW` 0 / `IDT_SELECTOR` 2 / `IDT_IST` 4 / `IDT_TYPE_ATTR` 5 / `IDT_OFFSET_MID` 6 / `IDT_OFFSET_HIGH` 8 / `IDT_RESERVED` 12）、IDTR / GDTR 10 字节（limit u16 @0、base u64 @2）、GDT 条目 8 字节（limit_low / base_low / base_mid / access / flags / base_high）、TSS 描述符 16 字节、TSS64 104 字节（RSP0 @4 / RSP1 @12 / RSP2 @20 / IST1..7 @36..84 / I/O map base @102）；门类型 `IDT_TYPE_INTERRUPT` 0x8E、`IDT_TYPE_TRAP` 0x8F 与 DPL 构造；GDT access / flags 常量（`GDT_ACCESS_TSS` 0x89 等）；`archLayoutCheck()` 自检
- 纯函数助手只写调用方提供的 `u8*` 缓冲区（小端）：`setIdtGate`（handler 拆 offset_low / mid / high、reserved 清零）、`setIdtr` / `setGdtr`、`setGdtEntry`、`setTssDescriptor`（base 64 位、@12..15 清零）、`zeroTss`、`setTssRsp0..2` / `setTssRsp`（idx 0..2）、`setTssIst`（idx 1..7）、`setTssIoMapBase`；空指针、`ist > 7`、RSP / IST 索引越界返回 `false` 且不写缓冲区；无全局状态、无隐式初始化、不自动构造全局 IDT / GDT / TSS；`--obj --freestanding` 下 `nm -u` 为空；`--gc` 按调用保留 / 裁剪
- 回归 `make test-arch-defs`（`tests/tools/check-arch-defs.py`）：常量值、各助手字节布局、非法参数、`--elf` 与 `--emit+gcc` 两条路径、freestanding 与 GC；`examples/kernel-min` 改为 Mortise 侧 `init_idt` 用助手构造 IDT / IDTR 并由 `#asm` `load_idt` 执行 `lidt`（QEMU `KERNEL_OK`）；实现口径见 `docs/07` §2.11，规范见 `mortise-spec.md` §26.4，限制与待确认见 `docs/15` §6.4 / §6.5 / §7.3

**后端 — 代码生成与 ELF 产物形态（已完成，已测试）**

> **现状（稳定摘要）**：码生直接发 x86_64 汇编，两条路径都可出可执行文件 ——
> ① `--elf`：内置汇编器 + ELF 写入器（不依赖 gcc/ld）；② `--emit`：交给 GNU as（`gcc -c` + `ld`）。
> 两条路径要求**指令级等价**（`test-codegen-parity` 逐条比较反汇编）且退出码一致。
> 产物形态还有 `--obj`（ET_REL + `.mortise` 元数据段）与 `--shared`（ET_DYN，规范 15.4.3 的 `.lib`）。
> 库模型（规范 15.4）已打通三阶段：导出元数据 → `--lib` 读回消费 → 跨 `.lib` 继承/接口/注解/依赖传递；
> 运行期动态绑定由 Tenon loader 负责（不在本仓库）。**逐条状态与已知限制以 `docs/07`、`docs/09` 为准**
> —— 本节以下保留各轮的历史记述，仅作设计背景，可能落后于现状。
>
> **汇编文本层优化器（第 992–1020 轮）**：`src/opt.c` 在 ICF 之后对整份汇编做优化 ——
> 局部改写：复制传播（`mov A, X` 后紧跟只读 A 的指令时把 X 代进去；立即数只在编码范围允许时进 `mov`/ALU/`cmp`）、
> 存储→装载转发、`push R … pop R` 折叠、无条件转移后的不可达指令与跳到下一条标签的 `jmp` 删除；
> 全局改写（先建 CFG + 「寄存器 + 条件码」活跃性）：**死定义删除**（跨基本块，`mov`/`lea` 结果在不被读到的情况下被覆盖）、
> **比较→分支融合**（`cmp; setcc al; movzx; test; jcc` → `cmp; jcc'`）、**装载→比较融合**
> （`mov R,[M]; cmp R,X; jcc` → `cmp <宽> ptr [M], X; jcc`）；
> 以及**无异常可抛的块不压运行时清理帧**（块内无 `call`、无跳出块的跳转、handler 只做回绕时删那 8 条压帧与 3 条弹帧）。
> 第 994 轮再加：**循环内栈槽提升**（`.Lh: … jmp .Lh` 循环里只作 32/64 位 `mov`/`cmp` 读写的 `[rbp-N]` 槽提升到调用者保存寄存器，入口前一基本块装载、出口标签写回；循环内无 call/ret/未知指令、header 单外部前驱）、
> **寄存器复制消除**（`mov D,S; cmp/test D,X` → `cmp/test S,X`；`mov D,S; <alu> D,X; mov S,D` → `<alu> S,X`）、
> **乘法强度削减**（`mov C,K; imul D,C` → `shl D,log2(K)` 或 `imul D,D,K`）。
> 第 995 轮再加：**函数级清理帧消除**（函数体内无 `call`/跳出函数的跳转、且没有残留块清理帧时，删掉序言里那 8 条函数清理帧与每个返回点前的 2 条恢复；`[r14]` 全程保持调用者的值）与
> **返回路径遗弃帧消除**（块清理帧的弹帧代码在 `ret` 之后、中间无标签因而不可达时，压帧与死弹帧一起删）。
> 第 996 轮再加：**函数级死栈槽删除**（函数区域内含 handler 块都没有读、也没被取址的 `[rbp-N]` 槽，其存储删除；`lea R, [rbp-M]` 会把 `[M-256, M+256]` 内的槽一并视为已取址；含 xmm 等未知指令的函数整体跳过）。
> 第 997 轮把函数清理帧消除放宽到**含 `call` 的函数**：函数区域内没有 try 帧、且所有 handler 都只做「恢复 rbp + 继续回绕」时，被调方抛出时少弹一层等价，序言 8 条与返回点 2 条照样删。
> 第 1000 轮修了 CFG 的一个真 bug：**只有标签、没有指令的块**（连续两个标签，如 `.L14:` 紧跟 `.L8:`）被当成「末项是未知指令」标成 `USE_ALL`，把整条活跃性链污染成「全部寄存器活跃」——嵌套循环的比较→分支融合因此全部失效（`matmul` 三层循环的 7 条比较物化链一条都合不了）。改成「无副作用、直接落到下一块」后融合生效，`cmp; setl al; movzx; test; jz` 变成 `cmp; jge`。
> 第 1001 轮加 **左操作数延迟装载**：`mov D,S; push D; <右段>; pop D; <op> D,C` 里把 `mov D,S` 推到右段之后（`pop D` 改写成 `mov D,S`），省掉 push/pop 两条；条件：右段无 call/标签/`[rsp]` 引用、不改写 S 与源操作数的地址寄存器、对 D 的第一次访问是写。
> 第 1002 轮加 **循环不变量外提**：循环内纯且不影响标志的指令（`mov R,imm` / `mov R,R` / `lea` / rbp 相对槽的 `mov R,[rbp-N]`），若源寄存器循环不变、目标寄存器在循环内别处不被写、且循环内无 call/未知指令，就提到循环前的入口基本块（一次执行代替每轮执行）；槽装载还要求槽在循环内不被写、不被取址，且 256 字节窗口内没有其它 rbp 访问。
> 第 1003 轮加 **基本块内装载转发**：同一块内 `[rbp-N]` 的值已在某寄存器时，重复装载改成寄存器搬运；目标寄存器恰好就是持有者时整条删掉。追踪 `槽 -> 寄存器`（宽度一致才算），寄存器被写、call、标签、未知指令、非 rbp 的指针写都会让记录失效。
> 第 1004 轮加 **`cdqe` 折叠**：`mov eax, K; cdqe` → `mov rax, K`（K 非负且 < 2^31，`mov r64, imm32` 本身就是符号扩展）、`mov eax, [M]; cdqe` → `movsxd rax, [M]` —— 两条都是 2 条并 1 条，wordcount 里 36 处 `cdqe` 折掉 86 条指令。
> 第 1005 轮把死定义删除的「可安全移除的装载」扩到 **`[r14]`**：r14 指向每线程状态块（`__cleanup_top`/`__exc_top`/tid），永远有效、不会 fault，于是循环 `loop_save` 留下的死 `mov rax, [r14]` 能跟着死存储一起删掉（44 → 26 处）。
> 第 1020 轮加 **叶函数栈槽提升**：体内没有 `call` 的叶函数（异常不会在它存活期间发生）可以把形参与局部变量的 `[rbp-N]` 槽整体搬进 `r12/r13/r15/rbx` —— 序言先压栈、每个 `leave` 之后按逆序弹栈，其余位置直接把槽操作数换成寄存器（宽度 8/16/32/64 取自限定词或另一操作数）；压栈让 rbp 下移 8×n，`[rbp+N]` 形式的栈上传参按同样位移补回。前提：序言为 `push rbp`/`mov rbp,rsp`、体内无 call/push/pop/未知指令、无 r14 与 rbx/r12–r15 引用、rbp 只作 `[rbp-N]` 基址、槽不被取址或索引、跳转目标都在函数内、每个 `ret` 前紧跟 `leave`；访问次数须多于「返回点数 + 1」才提。配套的 `pass_prune_push` 删掉被死定义删除清空后不再引用的压栈/弹栈对，帧指针省略也认这层前缀压栈与 `leave` 后的弹栈。三层取模基准 55 ms → **49 ms**、2000 万 int 求和 14 ms → **9 ms**；`--stdlib` 四示例 `.text` 再降 0.4%~0.5%，指令数基本不变。
> 第 1019 轮加 **小函数内联**：只内联「单块、无栈、无调用、无标签、不写 callee-saved、以 ret 结束、≤ 12 条」的叶函数（这类函数体只剩寄存器运算，实参已在 rdi/rsi/... 里、结果在 rax），把 `call f` 换成函数体本身。空函数调用基准 200M 次 163 ms → **157 ms**；代价是 `.text` 约 +1%（wordcount 10 054 → 10 156）。
> 第 1018 轮给近几轮的改动补回回归断言：`tests/opt/bool_chain` 对比短路 `||`/`&&` 的物化次数（17 → 7），`test-opt` 也把它纳入指令数下降断言；同时尝试过跨基本块装载转发（可用值数据流），对 wordcount 的字节循环无效（那里是 8 位载入）且指令数反升，已回退。

> 第 1017 轮给分配器加**尺寸分级**：≤ 256 字节的块按 16 字节一档各挂一条 LIFO 链，分配与释放都是 O(1)，不再走「按地址有序插入 + 合并」那条 O(列表长)的路径；大块仍走原路径，立刻重复释放仍然报 exit 138。csv2json 200k 行 **0.414 s → 0.264 s**。顺带修了 `BitSet` 对「复用块是零」的隐式假设（docs/08 已写明不保证零初始化）。
> 第 1016 轮加 **布尔物化链折叠**：短路 `||`/`&&` 先被物化成 0/1 再 `test` 一遍（`mov eax,0; jmp .U; .T: mov eax,1; .U: test eax,eax; jnz .L`），现在把每个「跳到 .T」的条件跳转直接指向 .L，并删掉物化与那对标签。wordcount 按字节扫描的循环每次少 6 条，整体指令数 2590 → 2575，17.6 MB 文本处理 0.05 s → **0.039 s**。
> 第 1015 轮把 `docs/10` 的基线表同步到当前代码：优化器规则补上帧指针省略/形参驻留/rsp 槽清理三条，产物表换成 `hexdump`/`wordcount`/`grep`/`jsoncfg` 四个实测点（`.text` -35.5%~-38.9%、指令数 -38.9%~-42.2%），运行期表换成 `loop-sum`/`fib(40)`/`triple`/`array-sum`（5.1× / 2.1× / 2.7× / 2.3×），并新增一小节记录运行期侧（无锁分配、空闲链表上限、输出缓冲）的改动与数字。
> 第 1014 轮把形参驻留的范围放开到**含循环的叶函数**：上一轮 `tests/stdlib/sync`（16 线程）挂死的根因是“函数异常清理块（`__fc_`/`__bsc_` handler）会读形参槽”，而扫描到 handler 就停了、没看见后面的读；现在只要函数里有 handler 就整个跳过。另外 FPO 补了“帧已被前面的 pass 删干净”的情形（没有 `sub rsp` 也能去掉 push/mov/leave）。整数重循环基准 **66 ms → 55 ms**。
> 第 1013 轮加 **形参驻留寄存器**（仅直线叶函数）：没有 call、没有分支/循环、实参寄存器不被写、槽不被写也不被取址时，`mov [rbp-48], rdi` 与后续的 `[rbp-48]` 读直接换成 `rdi`，并删掉入口存储。另外补了内置汇编器的 **16 位寄存器名**（`sp/bp/si/di` 原本不在表里，`movzx eax, di` 会被当成内存操作数静默编错。放宽到循环函数会让 `tests/stdlib/sync`（16 线程）挂死，所以先只做直线函数）。
> 第 1012 轮省掉叶函数的帧指针：没有 call/push/pop、没有异常帧、rbp 只作 `[rbp-N]` 基址的函数，把 `push rbp; mov rbp,rsp` 与 `leave` 换成 `sub rsp,K+8` / `add rsp,K+8`，并把所有 `[rbp-N]` 改写成 `[rsp+(K-N)]`；随后删掉只写不读的 rsp 槽与空帧。`ident(x){return x;}` 从 7 条指令变成 **`mov eax, edi; ret`**，空函数调用 1.25 ns → **0.83 ns**（200M 次：250 ms → 166 ms）。
> 第 1011 轮给输出加了缓冲：运行期新增 `__sys_out` / `__sys_flush`（64 KiB 缓冲，`_start` 在进程退出前兜底 flush），`mortise.io.stdio` 的 `print`/`println` 改走缓冲，新增 `sys::out(data[, n])` / `sys::flush()` 两个内建与 `stdio.flush()`；读 stdin 前会先 flush。`sys::write` 仍是直写。200k 次小输出：**18 ms → 2 ms**，200k 行 CSV 转 JSON 的 `write` 系统调用从 ~200k 次降到 10 次。
> 第 1010 轮继续治平方级：`examples/csv2json.mortise` 逐字段调 `csv.fieldAt`（内部 `rowStart` 每次从串首数行），10k 行要 41.9 s；给 `mortise.data.csv` 加了顺序读接口 `rowEndAt(data,start,n)` / `fieldIn(data,start,end,col)`，并把输出改成每行一次 `write`（原来每字段一次系统调用）—— 10k 行 **41.9 s → 0.032 s**。200k 行（6.8 MB）从跑不完到 **0.41 s**。同时发现并修了分配器的碎片病态：空闲链表一长，每次分配都从头扫到尾（O(列表长)），给扫描加了 24 个节点的上限，超了就直接从 bump 区分。
> 第 1009 轮修**标准库/示例里的平方级实现**（实测数据说话）：`json.mortise` 的 `skipString` 每遇到一个引号就调一次 O(n) 的 `lengthOf`，`valueOf` 因此是 O(n²)——300 KB 的 JSON 要 8.76 s，2.5 MB 超过 2 分钟；改成把长度由调用方传入后，300 KB → **0.003 s**、2.5 MB → **0.017 s**。`examples/grep.mortise` 逐行调 `splitAt`（每次都从串首数到第 idx 段）同样 O(n²)：1 MB 31.9 s → **0.013 s**，17.6 MB → 0.203 s。另把 `html.unescape` 的 `cap(out)`、`regex` 的 `len(seg)` 提到循环外。
> 第 1008 轮改 **运行时分分配路径**：`__alloc`/`__free` 原先每次都走全局自旋锁（`lock cmpxchg` + `mfence`），实测每对象 40.2 ns。现在运行期维护 `__heap_mt` 标志（起线程前置 1），单线程程序直接走无锁分配；锁的 release 也去掉 `mfence`（x86 TSO 的 store-store 顺序已足够）。对象分配+释放 **40.2 ns → 7.6 ns**（C++ `new/delete` 4.4 ns、Java 5.9 ns）；起过线程后自动回到加锁路径。另外把「存储→装载」转发扩展到 `movzx`/`movsx`（`mov [槽], al; movzx eax, byte ptr [槽]` → `movzx eax, al`）。
> 第 1007 轮加 **除以常量的强度削减**：`mov ecx,K; cdq; idiv ecx`（32 位）与 `mov ecx,K; cqo; idiv rcx`（64 位）在 K 为正常量时改写成魔数乘法 + 移位（Granlund-Montgomery 形式，商在 rax、余数在 rdx，只生成仍活跃的那一侧）；K 是 2 的幂时用移位与符号修正。魔数用**精确判据**（x*e < 2^(N+s)，e = M*d - 2^(N+s)）筛选而不是抽样，判据不满足就保留 idiv。实测除法密集的三重循环从 143 ms 降到 65 ms（C++ -O2 38.8 ms、Java 21 41.4 ms）。
> 第 1006 轮把 `call` 的寄存器模型再收窄：本语言**不用 SysV 的 `al` 变参计数**（变参打包成数组传参），所以调用**用户函数**时不读 rax —— 实参布置的 `mov rax, [slot]; mov rdi, rax` 能折成 `mov rdi, [slot]` 并让装载跟着消失。`__` 开头的运行期入口仍是手写汇编（`__throw` 就用 rax 传异常值），保守保留 rax 读。
> 第 999 轮把循环栈槽提升放宽到**入口活跃的寄存器**（循环体不碰 rsp 时用 `push`/`pop` 保存，退出后弹回），并按访问次数做收益判据（不用保存时 ≥2 次、要保存时 ≥3 次）；matmul 这类三层嵌套循环的内层循环现在能整体提到寄存器。
> 第 998 轮补齐指令模型：**`idiv`/`div`**（读 rax/rdx，写 rax/rdx，置标志）、**`setcc`**（读标志、写 8 位目标）、`pause`/`mfence` 等归为已知；**`call` 按 SysV 精确建模**（读 rax/rcx/rdx/rsi/rdi/r8/r9，写 rax/rcx/rdx/rsi/rdi/r8–r11，rbx/r12–r15 由被调方保存）—— 含除法/比较物化的循环不再被当作未知指令切断，可以继续参与提升与删除；另加**下标缩放折叠**（`imul R,R,K; add B,R` → `lea B,[B+R*K]`）。
> 只在 `.text` 内工作，不搬动指令、不改导出符号与 `.mortise` 段；`-g` 时跳过，`--no-opt` 关闭。
> 实测 `loop-sum`（2 亿次累加）约 **6.1×**、`fib(30)` 约 **2.1–2.3×**、三层 `matmul` 约 **1.5–2.3×**；叶函数密集调用（每轮两次小函数调用）**2.2×**
> （`tests/tools/bench-opt.py` 与 `tests/opt/leaf_call.mortise`，机器相关；计数循环 16 → 5 条指令）；
> `--stdlib` 四示例 `.text` **-35.7% ~ -38.5%**、指令数 **-38.9% ~ -42.1%**。库单元（`--obj`/`--shared`）不走优化器
> （与 ICF 同口径：保持导出符号与产物形态稳定；标准库随入口一起按源码编译，仍全部优化）。**实测否决**：`add <宽> ptr [M], reg` 形式的读改写合并（`mov R,[M]; add R,X; mov [M],R`）
> 在串行依赖链上比 load/add/store 慢约 3 倍（store→load forwarding 无法加速），该规则已删除。
> 回归 `make test-opt`。
>
> **方法/构造器重载（第 942 轮）**：同一类里可声明多个同名方法/构造器，按**形参类型列表**区分
> （返回类型不参与签名、`final` 不入签名、`T...` 与 `T[]` 是不同签名）；调用点按实参静态类型经
> 「精确 → 兼容 → 变参」三期解析选唯一目标（歧义要求显式转换）；支持继承来的重载、覆写与重载共存、
> 接口方法重载、构造器重载与 `super(...)` 选定父构造器。方法/构造器的发射符号一律带签名键
> （`<类>_<方法名><sig>` / `<类>_ctor<sig>`），元数据升 **ABI 2**（`mth` 行第 9 字段 `<sig>`；当前 ABI 5 见全局数据章节），
> ABI 1 库被拒绝加载。范围外：仅返回类型不同、`final T&` 与 `T&`、枚举构造器（泛型函数/方法参与重载：非泛型候选优先；顶层函数重载自第 946 轮起支持）。
> 语言语义见 `mortise-spec.md` §7.13。
>
> **顶层函数重载 + 标准库输出 API 合并（第 946 轮）**：同一作用域（同 namespace，或同一文件的文件局部作用域）内的
> 顶层函数可按**形参类型列表**重载；`import` 一个函数名时该名字的全部重载一起导入，预编译库每个重载各一条 `fn` 行
> （符号带签名键，ABI 5 沿用），`main` 不可重载。`mortise.io.stdio` 的 `print` / `println` 改为**重载函数**
> （`char[]` / `char[] , n` / `char` / `bool` / 各整型宽度 / `f32` / `f64`，`println()` 仅换行），删除
> `printInt` / `printlnInt` / `printChar` / `printlnChar` 等旧名（`printHex` / `printlnHex` / `newline` / 输入函数保留）。
> 语言语义见 `mortise-spec.md` §7.13。
>
> **上下文关键字（第 943–948 轮）**：保留字 **43 → 41 → 40**；`from` / `transform` / `iteration` / `require` 均退出保留字表改为
> **上下文关键字**（`from` / `transform` 只在类成员声明位置分别声明用户转换；`iteration` 只在类 / 接口成员声明位置
> 声明迭代协议），新增 `move` 上下文关键字（`finally` / `in` 为既有），第 948 轮新增泛型约束上下文关键字 `require`；其余位置可作变量 / 字段 / 方法 / 类名。
> `from` 的改名史：第 943 轮曾改为 `convert`，第 945 轮**回退为 `from`**（旧 `convert` 写法不再接受）；
> 元数据/ABI 与发射符号不变（`mth` kind 仍 `from`、`<类>___from$<源类型>`）。
>
> **按值遍历/拥有类数组字面量（第 944 轮）**：`foreach (T x in move 数组)` 按值消费数组、临时数组自动按值消费
> （借用视图语义不变）；`new T[]{...}` 支持**拥有类元素**（元素移动/转换构造、逐元素析构、异常安全）；新增 `test-leaks` 泄漏门禁。
> 语义见 `mortise-spec.md` §2.3/§11。
>
> **标准库 Thread（第 947 轮）**：新增 raw 动态线程原语 `sys::spawnThreadArg(entry, arg)` / `sys::joinThreadArg(handle)`
> （每次 spawn 一块 mmap：`[state 4 KiB][guard 4 KiB][stack]`，栈取 `RLIMIT_STACK` 当前值、unlimited 时兜底 8 MiB，
> `CLONE_THREAD|CLONE_CHILD_CLEARTID`，`join` 用 futex 等完成字后 `munmap`）；标准库 `mortise.util.concurrent.thread`
> 提供 `Runnable` / `ThreadStatus` / `Thread<T require Runnable>`（move 任务、`start` / `join` / `take`、析构自动 `join`）。
> 旧的 `sys::spawnThread` 4 槽静态池保持不动（原型/回归用，业务代码用 `Thread<T>`）。
> 运行时细节见 `docs/11` 附十。
>
> **泛型约束 `require`（第 948 轮）**：泛型约束改为 `<T require A & B, E require D>` —— **逗号**分类型参数、**`&`** 连同一参数的要求；
> 每个参数至多一条**非接口**要求（类 / 枚举 / 基础类型），**接口要求不限条数**；要求是名义上界（类按继承链、接口按 `implements`、基础类型精确匹配）；
> **重复要求**报错、**不做自动归一化 / 去重**；要求类型**不允许 `*` / `&` / `[]` 后缀**；经 `T` 访问成员沿全部要求查找（冲突报歧义）。
> 旧 `<T extends X>` **一次性迁移**为 `<T require X>`，旧写法报迁移错误；`require` 是**上下文关键字**（保留字仍 40，上下文关键字 7 个）。
> 标准库 `Thread<T require Runnable>` 等全量迁移。设计/实现见 `mortise-spec.md` §9.2 与 `docs/05` §5.10。
>
> **线程安全边界 + 同步原语（第 949 轮）**：标准库 `mortise.util.concurrent.thread` 新增 `ThreadSafe` 标记接口（`Runnable extends ThreadSafe`）、
> 原子包装 `AtomicBool` / `AtomicI32` / `AtomicI64` / `AtomicU64` / `AtomicUsize`（`load` / `store` / `fetchAdd` / `fetchSub` / `fetchAnd` / `fetchOr` / `fetchXor` / `swap` / `compareAndSet`；
> `load` / `store` 前后各一条 `mfence`（seq-cst），RMW 是单条 `lock` 指令）、`Mutex<T>` 自旋锁 + `MutexGuard<T>`（`valuePtr()` 返回 `T*`、析构自动解锁）。
> raw `sys::spawnThreadArg` 现在要求 entry 形参**类型**与第二实参都带 `ThreadSafe`（B-推荐版跨线程边界检查；`Runnable` 自动满足）；不满足即编译错误。
> 内存序参数未做；`Condvar` 已在第 950 轮补上（见下）。回归：`tests/stdlib/sync`（16 线程共享 `AtomicI32` + `Mutex`）、`tests/sema/spawn_thread_arg_not_threadsafe`。
> 细节见 `docs/08` §4.3.2 与 `docs/11` 附十一。
>
> **Condvar + futex（第 950 轮）**：新增 raw `sys::futexWait(ptr, expected)` / `sys::futexWake(ptr, n)`（x86_64 futex syscall 202；`FUTEX_WAIT` 仅在 `*ptr == expected` 时睡眠、`timeout = NULL` 无超时；`FUTEX_WAKE` 最多唤醒 n 个，`n = INT32_MAX` 为全部）。标准库 `Condvar<T>` 必须与 `Mutex<T>` 配套：`wait(MutexGuard<T>&)` 先释放 guard 锁 → `futexWait` 睡 → 醒来重新加锁；`notifyOne` / `notifyAll` 递增内部 `seq` 后唤醒；**无超时、允许伪唤醒**，调用方必须在外层用 `while (!谓词) wait(g);`。`MutexGuard` 新增 `unlock()` / `relock()` / `isLocked()`，析构只解仍持有的锁。回归：`tests/stdlib/condvar`（waiter + 主线程置值/notify，`--check-leaks` 0 泄漏）；细节见 `docs/08` §4.3.2 与 `docs/11` 附十二。
>
> **fs.readFile 单次 open 优化（第 989 轮）**：`mortise.io.fs.readFile` 原先先 `size(path)`（开/关一次）取大小、再 `openRead` 一次；现改为**一次 `openRead` + `lseek(SEEK_END)` 取大小 + `lseek(SEEK_SET)` 复位**后读取，任一步失败均 `close` 返回 `null`；1 GiB 上限与「首读未满 64 KiB 分块补齐」逻辑不变（API/行为不变）。文档块/夹具/体积不变；说明见 `docs/08` §4.4.2。
>
> **新增 `mortise.data.jsonpath`（第 988 轮）**：`jsonPath(data, path, out)` 读嵌套 JSON 标量到 `out`（路径 `a.b[2].c`；字符串反转义含 `\n`/`\t`/`\r`/`\b`/`\f`/`\uXXXX` 基本 BMP；数字/true/false/null 原样文本；缺失/非法/缓冲不足 -1）；`jsonPathInt(..., fallback)` / `jsonPathBool(..., fallback)`。只读**合法** JSON、不做完整校验/写/通配/过滤。stdlib **55 → 56**（数据层 5→6）；回归 `tests/stdlib/jsonpath`（`--check-leaks` 0）；API/路径/限制见 `docs/08` §4.8.6。
>
> **csv 新增 `CsvWriter`（第 987 轮）**：`mortise.data.csv` 新增 `CsvWriter`（**扁平 CSV 写入**；构造 `(initialCap)` <16 按 16）；`field(char[])` 写字段（含逗号/双引号/换行时加引号、内部 `"` 翻倍）；`endRow()` 写换行；`finish(out)` 复制并返回长度（不足 **-1**）；只做 CSV 文本输出（无解析/表头/类型，`endRow` 固定 `\n`）。stdlib 文件数仍 **55**（只扩展现有库）；回归 `tests/stdlib/csvwriter`（`--check-leaks` 0）；API/限制见 `docs/08` §4.8.2。
>
> **新增 `mortise.data.jsontree`（第 986 轮）**：`JsonWriter`（**嵌套 JSON 写入**；构造 `(initialCap)` <8 按 8；每层栈管理逗号/数组/等 key）：`beginObject`/`endObject`、`beginArray`/`endArray`、`key`、`string`/`integer`/`boolean`/`nullValue`；`finish(out)`（**depth 必须 0**、不足 -1）；对象内先 key 后值、数组内禁 key、根单值；转义同 jsonwriter（控制字符按码）。stdlib **54 → 55**（数据层 4→5）；回归 `tests/stdlib/jsontree`（`--check-leaks` 0）；API/语义见 `docs/08` §4.8.5。
>
> **数学层新增 vector（第 985 轮）**：新增 `mortise.math.vector`：`Vec2`（x/y）与 `Vec3`（x/y/z，f64）；构造 `Vec2(x,y)` / `Vec3(x,y,z)`；`add`/`sub`/`scale`/`dot`/`lengthSq`/`length`/`normalize`（**零向量返回零向量**，不抛）/`equals`（f64 精确比较）；Vec3 另有 `cross`。stdlib **53 → 54**（数学层 4→5）；回归 `tests/stdlib/vector`（`--check-leaks` 0）；API/限制见 `docs/08` §4.10.5。
>
> **新增 `mortise.util.bitbuffer`（第 984 轮）**：`BitWriter`（固定容量 u8[]、**LSB-first**；构造 `(capacity)`；`write(u32, 0..32)` → bool、容量不足 false；`copyTo(char[])` → 字节数或 -1；`bitLength`/`byteLength`/`capacityBytes`/`clear`）与 `BitReader`（借用 u8[]+位长；`read(s32, u32*)` → bool、越界 false；`bitLength`/`position`/`remaining`）。stdlib **52 → 53**（容器层 18→19）；回归 `tests/stdlib/bitbuffer`（`--check-leaks` 0）；语义/限制见 `docs/08` §4.2.20。
>
> **ini 新增 `iniRemoveInto`（第 983 轮）**：`mortise.data.ini` 新增 `iniRemoveInto(data, section, key, out)` → `s32`（写调用方缓冲，返回长度；不足 -1）：删除 `(section, key)` 所在**整行（含行尾换行）**并保留其余行；**键不存在时输出原文副本**；重复键只删第一条。stdlib 文件数仍 **52**（只扩展现有库）；回归 `tests/stdlib/ini3`（`--check-leaks` 0）；API/语义见 `docs/08` §4.8.3。
>
> **新增 `mortise.text.template`（第 982 轮）**：新增 `mortise.text.template`：`renderOne(char[] tpl, char[] key, char[] value)` → **新建 `char[]`**，把所有 `{{key}}` 替换为 `value`；**不递归替换 value 内的占位符**；无匹配返回原文副本；空 key 匹配 `{{}}`；缺失 `}}` 不替换。一次只替换一个 key，无转义/条件/循环/嵌套。stdlib **51 → 52**（文本层 7→8）；回归 `tests/stdlib/template`（`--check-leaks` 0）；语义/限制见 `docs/08` §4.5.8。
>
> **JsonArrayWriter 扁平数组（第 981 轮）**：`mortise.data.jsonwriter` 新增 `JsonArrayWriter`（扁平 JSON 数组；构造 `(initialCap)` <8 按 8、构造写 `[`）；`putString(value)` / `putInt(s64)` / `putBool` / `putNull`（无 key、逗号分隔）；`finish(out)` 写 `]` 并复制，返回长度或 **-1**；转义规则同 `JsonObjectWriter`，并修正 `\b`/`\f`/`\r`/`\t` 按字符码 8/12/13/9 判定（避免把 `b`/`f` 误转义）。stdlib 文件数仍 **51**（只扩展现有库）；回归 `tests/stdlib/jsonarray`（`--check-leaks` 0）；API/限制见 `docs/08` §4.8.4。
>
> **hash.sha256Raw + HMAC 优化（第 980 轮）**：`mortise.security.hash` 新增 `sha256Raw(char[] data, char[] out)` → `s32`（写 **32 字节大端原始摘要**、返回 32；`out < 32` 返回 -1）；`sha256` 与 `sha256Raw` **共用 `sha256Digest` 核心**。`hmacSha256` 改为用 `sha256Raw` 做超长密钥哈希与内层摘要，**避免 hex 往返**（API/输出不变）。stdlib 文件数仍 **51**（只扩展现有库）；回归 `tests/stdlib/hashraw`（`abc` 32 字节向量 + 缓冲不足；`--check-leaks` 0）；说明见 `docs/08` §4.7.1 / §4.7.2。
>
> **bytering 扩展 peekAt/skip/writeAll/readFull（第 979 轮）**：`mortise.util.bytering` 新增 `peekAt(usize offset, u8* out)`（相对 head 窥视，越界 false）/ `skip(usize n)`（丢弃并返回实际数）/ `writeAll(u8[] src)`（尽量写满，返回实际写入；同 `write`）/ `readFull(u8[] dst)`（尽量填满，返回是否填满；dst 空视为 true）。stdlib 文件数仍 **51**（只扩展现有库）；回归 `tests/stdlib/ringbuffer2`（`--check-leaks` 0）；API/示例见 `docs/08` §4.2.19。
>
> **数学层新增 matrix（第 978 轮）**：新增 `mortise.math.matrix`：`Mat2`（`public f64 a00/a01/a10/a11`，行主序）；构造 `Mat2(a00,a01,a10,a11)` / `Mat2()` 单位阵；`add`/`sub`/`mul(Mat2&)`/`scale(f64)`/`transpose`/`det`/`trace`/`inverse`（**奇异返回全 0 矩阵**，不抛）/`equals`（f64 精确比较）；所有运算返回新对象。stdlib **50 → 51**（数学层 3→4）；回归 `tests/stdlib/matrix`（`--check-leaks` 0）；API/语义/限制见 `docs/08` §4.10.4。
>
> **regex 顶层备选 `|`（第 977 轮）**：`mortise.text.regex` 支持**顶层备选** `a|b|c` —— 按未转义、字符类外的 `|` 分段分别匹配；`regexFind` 取所有备选中**最早**匹配位置，`regexFullMatch` 任一备选整串匹配即 true；`^`/`$` 可在每个备选开头/结尾生效；`\|` 是字面 `|`、`[|]` 是类成员、**空备选合法**；仍不支持分组/嵌套选择。stdlib 文件数仍 **50**（只扩展现有库）；回归 `tests/stdlib/regex3`（`--check-leaks` 0）；语法/限制见 `docs/08` §4.5.5。
>
> **新增 `mortise.data.jsonwriter`（第 976 轮）**：新增 `mortise.data.jsonwriter`：`JsonObjectWriter`（顺序写**扁平 JSON 对象**；构造 `(initialCap)`，<8 按 8）；`putString`/`putInt`/`putBool`/`putNull`（逗号分隔、首个无逗号）；`finish(out)` 写 `}` 并复制，返回总长度或 **-1**；字符串转义 `"`/`\`/`\b`/`\f`/`\n`/`\r`/`\t` 与 `<0x20` 的 `\u00XX`（key/value 同样转义）。stdlib **49 → 50**（数据层 3→4）；回归 `tests/stdlib/jsonwriter`（`--check-leaks` 0）；API/转义/限制见 `docs/08` §4.8.4。
>
> **SHA-256 消息扩展工作区复用（第 975 轮）**：`mortise.security.hash` 的 `sha256Compress` 原先**每个 64 字节块**都 `new u32[64]` 作为消息扩展 `w`；现由 `sha256()` **每次调用分配一次 `w`** 并传入 `sha256Compress` 复用（K 常量表已在第 974 轮复用）。API/输出/已知向量不变（hash/hash3/hash4/hmac fixtures 全过）；文档块/夹具/体积不变；说明见 `docs/08` §4.7.1。
>
> **SHA-256 轮常量表复用（第 974 轮）**：`mortise.security.hash` 的 `sha256` 优化 —— 原先 `sha256Compress` **每轮**调用 `sha256K(i)`，每次 `new u32[64]` 并重填 64 个常量（每块 64 次分配）；现改为 **`sha256KTable()` 在每次 `sha256` 调用时创建一次**、传入 `sha256Compress` 复用，每个块不再分配常量表。API/输出/已知向量不变（HMAC 与 `hash_main`/`hash3_main`/`hash4_main` 全过）；文档块数/夹具数不变；说明见 `docs/08` §4.7.1。
>
> **时间层新增 format（第 973 轮）**：新增 `mortise.time.format`：`formatPattern(s64 unixSec, char[] pattern, char[] out)` → `s32`（按模式写日期时间到调用方缓冲，返回长度；缓冲不足 -1；年份越界 -1）；token `YYYY`/`MM`/`DD`/`hh`/`mm`/`ss`（2 位补零），其它字符原样，反斜杠转义下一字符；UTC，依赖 `calendar`。stdlib **48 → 49**（时间层 3→4）；回归 `tests/stdlib/timeformat`（epoch/闰日/字面量/转义/缓冲不足；`--check-leaks` 0）；token/限制见 `docs/08` §4.6.4。
>
> **安全层新增 hmac（第 972 轮）**：新增 `mortise.security.hmac`：`hmacSha256(char[] key, char[] message, char[] out)` → `s32`（输出 **64 个小写十六进制字符**，与 `hash.sha256` 文本格式一致；`out` 容量 < 64 返回 **-1**）；密钥 > 64 字节先 `sha256(key)`；内部 64 字节 `ipad(0x36)`/`opad(0x5c)`；依赖 `mortise.security.hash::sha256`。stdlib **47 → 48**（安全层 1→2）；回归 `tests/stdlib/hmac`（RFC 4231 向量 + 经典 key/message + 空 key/message + 长密钥；`--check-leaks` 0）；API/语义/限制见 `docs/08` §4.7.2。
>
> **数学层新增 fraction（第 971 轮）**：新增 `mortise.math.fraction`：`Fraction`（`public s64 num` / `public s64 den`，**构造时约分、分母恒为正**；`den = 0` 规范成 `0/1`）；构造 `(num, den)` / `(num)`；`isZero`/`isNegative`/`toF64`/`add`/`sub`/`mul`/`div`（除 0 → `0/1`，不抛）/`neg`/`compareTo`/`equals`/`toString`（`"a/b"`）；**溢出未定义**（s64 运算）。stdlib **46 → 47**（数学层 2→3）；回归 `tests/stdlib/fraction`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.10.3。
>
> **新增 `mortise.util.bytering`（第 970 轮）**：新增 `mortise.util.bytering`（`ringbuffer` 与 `examples/ringbuffer.mortise` 文件词干冲突，库名用 **bytering**）：`ByteRing`（**定长 u8 环形缓冲**，固定容量、无扩容）；构造 `ByteRing(capacity)`（<1 按 1）；`capacity`/`size`/`free`/`isEmpty`/`isFull`/`clear`；`push`（满 false）/`pop`/`peek`（空 false）；`write`/`read` **部分写读**返回实际字节数。stdlib **45 → 46**（容器层 17→18）；回归 `tests/stdlib/bytering`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.2.19。
>
> **新增 `mortise.util.strmap`（第 969 轮）**：新增 `mortise.util.strmap`：`StrIntMap`（String 键→s32、**线性扫描 O(n)**、适合小配置表；避免字符串哈希复杂度）；构造 `StrIntMap(capacity)`；`put`（已存在更新）/`get(key, fallback)`/`containsKey`/`remove`（保持插入顺序）/`size`/`isEmpty`/`capacity`/`reserve`/`clear`；`put` 时键**复制到内部扁平 `char[]` 区**（不依赖 `String` 类；初版用 String 键会让 `--gc` 跨文件保留 String 类、wordcount --stdlib 一度 **49 985 B**，改后回到 **36 067 B**）。stdlib **44 → 45**（容器层 16→17）；回归 `tests/stdlib/strmap`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.2.18。
>
> **新增 `mortise.text.casing`（第 968 轮）**：新增 `mortise.text.casing`（`case` 是关键字，库名用 casing）：`toCamel` / `toPascal` / `toSnake` / `toKebab` / `toUpperSnake`（均返回新建 `char[]`）。分词：`_` / `-` / 空格 / tab 分隔 + **驼峰边界**（小写/数字后接大写）；连续大写（`HTTP`、`XMLParser`）当一个词、**不拆缩写**；首尾/连续分隔符丢弃；空串返回空数组；仅 ASCII。stdlib **43 → 44**（文本层 6→7）；回归 `tests/stdlib/casing`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.5.7。
>
> **regex 支持 `{m}` / `{m,}` / `{m,n}`（第 967 轮）**：`mortise.text.regex` 量词从 `*` / `+` / `?` 扩到 **`{m}`**（恰好 m 次）/ **`{m,}`**（至少 m 次，n 省略=无上限）/ **`{m,n}`**（[m,n] 次）；贪婪；`m`/`n` 十进制、上限 `INT_MAX`；非法/不完整量词（`{x}`、`{2,1}`、无 `}`）**按字面量继续匹配**。stdlib 文件数仍 **43**（只扩展现有库）；回归 `tests/stdlib/regex2`（边界/`{0}`/非法量词/字符类组合）；语法与限制见 `docs/08` §4.5.5。
>
> **ini 新增写入 `iniSetInto`（第 966 轮）**：`mortise.data.ini` 新增 `iniSetInto(data, section, key, value, out)` → `s32`（写入调用方缓冲，返回长度；缓冲不足 -1）。已存在则替换该键值并保留其余行；不存在时 section 存在 → 插到该 section 末尾（下个 section 前），不存在 → 追加 `[section]`；全局键插到第一个 section 之前；保留注释 / 其它行。stdlib 文件数仍 **43**（只扩展现有库）；回归 `tests/stdlib/ini2`（`--check-leaks` 0）；API/语义/限制见 `docs/08` §4.8.3。
>
> **数学层新增 complex（第 965 轮）**：新增 `mortise.math.complex`：`Complex`（`public f64 re` + `public f64 im`；构造 `Complex(re, im)` / `Complex(re)`）；`add`/`sub`/`mul`/`div`（分母 0 返回 `0+0i`，不抛）/`neg`/`conjugate`/`absSq`/`abs`（sqrtF64）/`equals`（f64 精确比较）；所有运算返回新对象。stdlib **42 → 43**（数学层 1→2）；回归 `tests/stdlib/complex`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.10.2。
>
> **新增数学统计层 `mortise.math`（第 964 轮）**：新增层 `mortise.math`（`package mortise.math;`）与首个库 `mortise.math.statistics`（`stdlib/mortise/math/statistics.mortise`；库名 **statistics**，避免与 `examples/stats.mortise` 词干冲突）：`f64[]` 的 `mean` / `variance(f64[], bool sample)`（`sample` 为 true 用 n-1、false 用 n）/ `stddev` / `median`（复制后排序，奇偶）/ `percentile(f64[], f64 p)`（p 夹到 [0,1]、线性插值）；空数组均 0.0；依赖 sort.sortF64 / arrays.copyF64 / lang.math.sqrtF64。stdlib **41 → 42**（层 **9 → 10**）；回归 `tests/stdlib/stats`（18 条断言，`--check-leaks` 0）；API/语义/限制见 `docs/08` §4.10.1。
>
> **heap 扩展 Int64Heap / F64Heap（第 963 轮）**：`mortise.util.heap` 新增 `Int64Heap`（s64）与 `F64Heap`（f64，NaN 行为未定义），API 与 `IntHeap` 对称：构造 `(cap)` 小根 / `(cap, maxFirst)` 大根；`push` / `peek`（空 0 / 0.0）/ `pop`（空 0 / 0.0）/ `tryPop(T* out)` / `size` / `isEmpty` / `capacity` / `clear`；允许重复值、按需倍增。stdlib 文件数仍 **41**（只扩展现有库）；回归 `tests/stdlib/heap2`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.2.17。
>
> **arrays 扩展 f64/u8/bool（第 962 轮）**：`mortise.lang.arrays` 新增 `f64[]`（size/equals/index/fill/fillRange/copy/copyN/reverse/sum/min/max，空数组 sum/min/max=0.0）、`u8[]`（size/equals/index/fill/copy/reverse/sum→u64）、`bool[]`（size/equals/index/fill/copy/reverse/count/any/all，空数组 any=false / all=true）。stdlib 文件数仍 **41**（只扩展现有库）；回归 `tests/stdlib/arrays2`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.1.6。
>
> **标准库 HTML 实体转义（第 961 轮）**：新增 `mortise.text.html`：`escape(in, out)`（`&` `<` `>` `"` `'` → `&amp;` / `&lt;` / `&gt;` / `&quot;` / `&#39;`，写缓冲返回长度、缓冲不足 -1）、`unescape(in, out)`（命名实体 + 十进制/十六进制数字实体；未知/不完整实体原样保留；非 BMP 码点输出 `'?'`）；`escapeNew` / `unescapeNew` 返回新堆数组。stdlib 文件 **40 → 41**（文本层 5→6）；回归 `tests/stdlib/html`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.5.6。
>
> **标准库 Instant（第 960 轮）**：新增 `mortise.time.instant`：`Instant`（`public s64 seconds` + `public s32 nanos`，nanos 规范化到 [0,1e9)；构造 `Instant(seconds, nanos)` / `Instant(seconds)`）；`toMillis`/`before`/`after`/`compareTo`/`plusNanos(s64)`/`minusNanos(s64)`/`plusSeconds(s64)`/`plusMillis(s64)`/`millisSince(Instant&)→s64`/`formatIso(char[])`（UTC ISO 8601，20 字符带 Z；复用 calendar，**不引用 Duration**）；顶层 `instantNow()`（`sys::timeMs`，毫秒精度）/ `instantFromIso(char[])`（复用 `calendar.parseIso`）。stdlib 文件 **39 → 40**（时间层 2→3）；回归 `tests/stdlib/instant`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.6.3。
>
> **标准库 IntHeap（第 959 轮）**：新增 `mortise.util.heap`：`IntHeap`（s32 二叉堆，数组存储、按需倍增；构造 `IntHeap(cap)` 默认小根 / `IntHeap(cap, maxFirst)` 大根）；`push`/`peek`/`pop`（空堆 0）/`tryPop(s32* out)`/`size`/`isEmpty`/`capacity`/`clear`；允许重复值；暂无 s64/f64 版本。stdlib 文件 **38 → 39**（容器 15→16）；回归 `tests/stdlib/heap`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.2.17。**GC 修复**：原顶层私有函数 `heapCapacity` 会被 `--gc` 当根、连带保留整个 heap 文件（wordcount --stdlib 48 494 B），已内联进 `capacity()`/`ensure()` 并删除，产物恢复 36 067 B。
>
> **标准库小型正则（第 958 轮）**：新增 `mortise.text.regex`：`regexFind(char[] pattern, char[] text)` → `s32`（首次匹配起点，无匹配 -1）/ `regexContains` / `regexFullMatch`（锚定整串）；支持字面量、`.`、`*`/`+`/`?`、`[abc]`/`[a-z]`/`[^...]`、`^`/`$`、`\d`/`\w`/`\s`、反斜杠转义；**不支持**分组/选择/`{m,n}`/反向引用/捕获/多行；贪婪 + 递归回溯、无编译缓存/无动态堆分配（长模式受栈深限制）。stdlib 文件 **37 → 38**（文本层 4→5）；回归 `tests/stdlib/regex`（36 条断言）；API/语法/限制见 `docs/08` §4.5.5。
>
> **标准库 BitSet（第 957 轮）**：新增 `mortise.util.bitset`：`BitSet`（`public u64[] words` + `nwords`，按需倍增；构造 `BitSet(initialBits)` / `BitSet()`）；位下标 `usize`：`set`/`clear`/`flip`/`get`/`clearAll`、`size`/`cardinality`/`isEmpty`/`length`（最高置位+1）、`nextSetBit(usize)→ssize`（无 `-1`）、`or`/`and`/`xor`/`andNot`/`equals`。stdlib 文件 **36 → 37**（容器 14→15）；回归 `tests/stdlib/bitset`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.2.16。
>
> **sort 改混合快排（第 956 轮）**：`mortise.util.sort` 的 `sortInts` / `sortIntsDesc` / `sort64` / `sort64Desc` / `sortChars` / `sortCharsDesc` / `sortF64` / `sortF64Desc` / `sortF32` / `sortF32Desc` 从纯插入排序改为**小数组（<16）插入排序 + 大数组 Hoare 分区原地快排**：平均 **O(n log n)**、原地无额外堆分配，最坏仍 O(n²)；`isSorted*` / `binarySearch*` / `min*` / `max*` 与 API 不变。新增回归 `tests/stdlib/sort_big`（1000 随机 / 全相等 / 逆序 / 降序 + s64/char/f64/f32）。细节见 `docs/08` §4.2.11。
>
> **标准库 INI（第 955 轮）**：新增 `mortise.data.ini`（只读）：`iniGet(data, section, key)` 返回新建 `char[]`（不存在 / 空值都空数组，用 `iniHas` 区分）、`iniGetInt(..., fallback)`、`iniGetBool(..., fallback)`（true/false、1/0、yes/no、on/off 忽略大小写）。支持 `[section]`、`key = value`、前后空白、空行、`;` / `#` 行注释、全局键（空 section）、CRLF；section/key 大小写敏感、重复键取第一次、不支持行内注释。stdlib 文件 **35 → 36**（数据层 2→3）；回归 `tests/stdlib/ini`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.8.3。
>
> **标准库 duration（第 954 轮）**：新增 `mortise.time.duration`：`Duration`（`public s64 seconds` + `public s32 nanos`，构造时 nanos 规范化到 [0,1e9)；`isZero`/`isNegative`/`toNanos`/`toMillis`/`plus`/`minus`/`multiplied`/`negated`/`compareTo`/`toString`，格式化固定 9 位小数 + `s`）、顶层 `durationFromMillis` / `durationFromNanos`、`Stopwatch`（基于 `sys::timeMs`：`reset`/`elapsedMs`/`elapsedSeconds`/`elapsed`）。stdlib 文件 **34 → 35**（时间层 1→2）；回归 `tests/stdlib/duration`（`--check-leaks` 0）；API 表与示例见 `docs/08` §4.6.2。
>
> **标准库 arrays + uuid（第 953 轮）**：新增 `mortise.lang.arrays`（规范 §4.2/§16.1 提到的 namespace）：`s32[]` / `s64[]` / `char[]` 的 size/equals/index/fill/copy/reverse/sum/min/max/二分（`fillRangeInts` 左闭右开、`copyIntsN`=Java `copyOf`、空数组 sum/min/max=0；数组形参是借用视图）；新增 `mortise.util.uuid`：`uuidV4(Rng&)` / `uuidV4FromSeed(u64)` 返回 36 字符 8-4-4-4-12（version 4 / variant 10xx，非密码学安全，同种子可复现）。stdlib 文件 **32 → 34**（核心 6、容器 14）；回归 `tests/stdlib/arrays` / `tests/stdlib/uuid`；API 表与示例见 `docs/08` §4.1.6 / §4.2.15。
>
> **默认堆改为 OS 决定（第 952 轮）**：运行时不再有静态 1 MiB 堆；`__alloc` 首次/不足时按需扩堆（host `mmap`；`--target tenon` 用 `SYS_SBRK(36)`；一次至少 4 MiB 或 `need + 8 KiB`、页对齐），默认**无上限**（由 OS 资源决定），空闲链表首次适配 + 切分/合并不变。`--heap-size <字节>` 变为**可选硬上限**：`0` / 省略 = 不限制，显式范围 64KiB–1GiB；`--heap-size 65536` 可复现 OOM（`new`/数组 OOM 退出码 137，`memory::alloc` 返回 `null`）。回归：`tests/codegen/heap_grow`（默认 8 MB 分配成功）、`new_oom`/`memory_alloc_free` 改为默认成功语义、`test-cli` 三条断言（默认成功 / 64KiB 上限 OOM / `--heap-size 0` 不限制）。细节见 `docs/06` §6.6、`docs/07` 选项表。
>
> **可配置线程栈大小（第 951 轮）**：`sys::spawnThreadArg(entry, arg[, stackSize])` 增加可选第三实参（整数）：`0` / 省略 = OS `RLIMIT_STACK`（unlimited/0 兜底 8 MiB）；非 0 = 指定栈字节数，运行时**按页向上取整**并 clamp 到**最小 16 KiB**，guard page 仍在栈低地址端。标准库 `Thread<T>` 新增第二构造器 `Thread(T task, usize stackSize)`，`start` 走 3 实参 raw 形式；默认构造仍用 OS 默认栈。栈溢出仍是 guard page 兜底的 SIGSEGV（不可捕获）。回归：`tests/stdlib/thread_stack`（默认 / `262144` / `0` 三种）。细节见 `docs/07`、`docs/08` §4.3.2 与 `docs/11` 附十三。

> 本轮：**枚举类 `enum`**（值常量 + 自动递增 + 比较 + 隐式/显式转整型 + switch 分派）、
> **多文件合并编译**（`mortisec a.mortise b.mortise ...`，含顶层重复声明检查）、
> **构造器链 `super(...)`** 与**抽象方法校验**（规范 7.3 / 7.10）、**`transform`/`from` 转换**、
> **裸指针** `&x` / `*p` / `*p = v`、**复制类型 `copy class` 值语义**（规范 10.4：赋值/传参/返回逐位拷贝）、
> **字符字面量**、**`final` 强制**、数组元素宽度按静态类型求、`return` 先求值再跑 `finally`、
> **泛型嵌套单态化**、**foreach `continue` / switch 贯穿语义**、**浮点复合赋值**、**定长栈数组不得存入字段**、
> **裸指针算术（`p±n` / `p[i]` / `p-q`）**、**未初始化变量检查**、**覆写签名 / 接口实现 / 实例化规则校验**、
> **`null` 发射码修复**、**枚举关联数据 `Error("msg")`**、
> **`--bounds-check / --check-leaks` 数组越界检查（调试开关）**、**裸指针算术**、**真实程序回归（tokenizer / 求值器）**。
>
> 本批：**命名空间 / `import` 的符号解析**（规范 4/5）——
> 每个文件的 `package` / `namespace` / `import` 参与解析（`import ns`、`ns::m`、`ns::*`、`pkg.**` 四级形式），
> 解析顺序为「当前 namespace → import 列表 → 本文件的文件局部声明」；顶层符号按限定名 mangle
> （`package myapp; namespace math;` → `myapp$math$apply`），于是**不同命名空间的同名函数可以共存**；
> 访问修饰符生效（`public` / 无修饰符=同 package / `private`=同 namespace / `self`=同文件，规范 6.2）；
> 支持 `ns::Type` 限定类型名与 `ns::Enum.Const` 限定常量访问；`import` 不能解析、同名歧义、不可见都有针对性诊断。
> 另修：构造调用 `T(args)` 实参被求值两次（副作用翻倍）、`ns::f()` 返回浮点时宽度判成整数、
> 内置汇编器把未定义符号静默编成地址 0（现在直接报 `undefined symbol`）。
>
> 本批：**`.lib` 动态库阶段 1**（规范 15.4）——`library namespace <名>;`
> （本文件的 namespace 即库命名空间；同一 namespace 的所有文件都必须统一为 library）或
> 无 `main` 的单元按**库单元**编译，`mortisec --obj` 产出 **ET_REL 目标文件 + `.mortise` 元数据段**
> （头/库路径/依赖清单/符号表(签名+可见性)/类型表(布局+字段+方法+虚表槽+枚举常量)）。
> 库**不实现运行时**：`__alloc`/`__free`/`__throw`/… 留作**未定义外部引用**由应用单元提供，
> 于是链接后全局只有一个堆与清理链——库内 `new` 出来的对象可由应用 `__free`（回归断言了这一闭环）。
> 内置汇编器为此补齐 **ET_REL 写入器**（节表/符号表/字符串表/.rela 重定位、节符号 + 加数表示本地跨段引用）、
> `.asciz`（带转义）与 `.mortise` 段；`--emit` + GNU as 与 `--obj` 两条路径产出的库对象行为一致。
>
> 本批：**`.lib` 阶段 2 —— 消费侧**（规范 15.4）——`mortisec --lib <库对象>`
> 读库的 `.mortise` 元数据当**外部声明表**（新增 `src/lib.c`：ELF 节读取 + 元数据行解析 → 外部 AST 声明），
> 应用单元**无需库源码**即可 `import <库路径>::<成员>`、按元数据校验签名，并对库符号发 `call`；
> codegen 用元数据的**分配大小 / 字段偏移 / 虚表槽**支持 `new 库里的类`、方法分派、`transform`/`from`、
> 跨单元 `catch (库里的类/接口 e)`。为此：**虚表符号导出为全局 `<类>$VT`**（元数据 `vtb` 行记录；
> 阶段 1 的本地 `.LVT_` 标签跨单元引用不到），并**把 implements 列表改为虚表头 `[8]` 的指针**，
> 使异常 is-a 判定与槽位数无关（应用与库的槽数不同也能互相消费）。同时修掉内置 ELF 写入器的 bug：
> RW 段 `p_filesz`/`p_memsz` 只按各段长度相加、**漏算段间对齐间隙** → 变长的 `.data` 尾部未加载
> （`call [vt+16]` 跳到地址 0）、堆末尾 16 字节未映射。回归：`tests/lib/app_libmath.mortise`（真正的
> Mortise 应用单元，两条路径链接运行）+ `tests/lib/consume_*.mortise`（缺成员 / 错命名空间 / override 签名与继承方法不一致）。
> 本批：**标量异常按类型标签分派**（规范第 12 章的多 catch 匹配缺口）——
> 新增运行期全局 `__exc_kind`（有符号整型 / 无符号整型 / f32 / f64 / 指针·数组 / 对象），抛出点按表达式静态类型写入、
> catch 侧比较，于是 `catch (s32 e)` 不再吞掉 f64 异常、`catch (f64 d)` 不再吞掉整型、f32 与 f64 互相区分
> （`__rethrow` 不改标签，原值语义继续传播）；以及**枚举 `extends` 父枚举的常量继承**（规范 7.4
> 「子类自动继承父类成员」）——`Derived.A` 用**声明类** `Base` 发射的同一单例 `.LEN_Base_A`，
> 子枚举不再合成重复的 `__value` 字段（`transform` 读到错误偏移）。
> 随后一轮**独立对抗性复核**（复核方只读、在 /tmp 自建复现）确认了构建零警告、全绿、虚表布局一致、
> 跨单元路径真实、枚举继承无重复字段、`__exc_kind` 完整；并在 `src/lib.c` 发现 4 处**健壮性缺陷**并全部修掉：
> 节名偏移越界 `strcmp` → SIGSEGV、边界检查 `off+sz>n` 64 位回绕 → 越界读、解析期间不回查已解析的类
> → 合法元数据被误判 `orphan 'fld'`、`fld/vtb/enumc` 未清 `last_sub` → stray `param` 静默改签名；
> 新增 `make test-lib-robust`（畸形/冲突对象由 `tests/lib/craft_meta.py` 构造，现 18 条断言）与
> `make test-lib-dep`（依赖清单传递解析：应用只给上层库 + 缺依赖/重复导出负例）。
> 本批：**成员级访问修饰符生效**（规范 6.2）——字段/方法/**构造器**
> 与顶层声明共用同一张可见性表（`public`=任意 / 无修饰符=同 package / `private`=同 namespace / `self`=同文件），
> 接口方法与 `override` 隐式 `public`（规范 7.5）；类**内部**访问自己的成员不受限制。跨 `.lib` 时按元数据
> `fld`/`mth` 末段新增的 `<vis>` 判定（外部声明的「声明方文件」用库规范路径，诊断与命令行路径无关）。
> 同时修 parser bug：构造器/析构函数此前**丢掉**了解析出的访问修饰符。
> 本批：**限定名形式的继承/实现/覆写** —— `extends ns::Base`、`implements ns::Iface`、
> `override ns::Iface::m` 都支持（限定段与名字分开存，语义查找走 `find_sym_qual`；codegen 按源码名查类、无需改动）。
> 本批：**文件局部符号 mangle**（规范 5）——无 namespace 的**函数**发射时加
> 文件名词干前缀（`<stem>$<name>`，只去掉结尾 `.mortise`，其余字符换 `_`），于是不同文件可以各自定义
> 同名的私有 `helper`；`main` 保持裸名（入口约定）。重复声明检查相应改为「同文件重名 / 同发射符号」才报错。
> 本批：**类身份 = 限定符号名**（规范 4/5）——不同 namespace 的同名类/接口可共存。
> sema 在 `resolve_type` 里把解析出的类盖进类型（`mc_type.resolved`），并有一个**预扫描**给
> `extends`/`implements` 盖章（按**声明所在文件**的上下文，且早于任何类型判定）；codegen 的按名查找改成
> **双键**（源码名 / 限定符号名），发射时用节点自己的符号名；类型兼容性判定优先按**类指针**比较。
> 仍未覆盖：泛型类的实例键仍是 name+实参、文件局部类不加前缀、元数据 `parent` 仍发源码名。
> 本批：**跨 `.lib` 继承 / 实现库接口（虚表槽号互操作）**——
> codegen 在登记本单元方法之前按元数据 `mth ... <slot>` 预登记库的槽号（`global_vslot_at`），
> 并把 `g_gmethod_count` 抬到库的 `vtb <nslot>`；覆写占据同一槽、继承方法在虚表里引用库导出的符号、
> `super.m()` 静态调库实现；**槽号冲突**（同名方法在不同库给了不同槽）→ 硬报错。sema 的两条跨库护栏已移除。
> 本批：**元数据 `impl` 清单（跨库 is-a）**——库编译时发射每个类的
> implements 关系，导入方在解析完整段后把接口符号解析成同库接口类指针（父类同样按源码名解析），
> 于是 `type_is_subclass` 的类指针比较在跨库场景也成立：库类实例可绑定到库接口引用（引用与按值两种）。
> 本批：**`dep` 依赖清单传递解析**——库编译时记录 `dep <库规范路径>`；
> 导入方 `load_one` 递归加载依赖（先当前库所在目录、再 `--libdir`；三种路径形态 × 三种后缀），
> 缺失是编译期硬错误、深度上限兜底循环；多库导出同名符号报 `duplicate external symbol`，
> 库加载按 realpath 去重。回归 `make test-lib-dep`（两条路径 + 三个负例）。
> 本批：**`--shared` 产出 ET_DYN 共享对象**（规范 15.4.3 的阶段 3 产物形态）——
> 与 `--obj` 共用同一个汇编器（`assemble_obj(dyn)`），差异只在 e_type、节名/类型（`.dynsym`/`.dynstr`）、
> 单一 `.rela.dyn`（`r_offset` 用虚拟偏移）与 alloc 节虚拟地址；`.mortise` 元数据与 `--obj` 版本逐行一致，
> 且能被 `--lib` 直接读回。**ET_REL 路径的产物字节未变**（用 `cmp` 验证）。
> 随后一轮**独立对抗性复核**（只读、在 /tmp 自建复现）在最近 8 个批次里发现 **9 处真实缺陷**并全部修复：
> 类身份残留 4 处（字段类型/泛型实参/构造调用返回类型/`super` —— 其中两处是**静默错编译**：`call 错误 dtor`、
> 链式泛型访问被整段丢弃）、元数据不可信输入加固（一条天文数字槽号曾让码生 SIGSEGV）、
> `super(...)` 绕开构造器可见性、ET_DYN 符号值写成段内偏移、诊断里的 `(null)`。
> 新增回归 `nsclass_field` / `nsclass_generic` / `nsclass_assign` / `nsclass_super` / `memvis_superctor`
> 与两个畸形对象用例，逐修复验牙（H1 139 / H2 160 / H3 SIGSEGV / H4·H5·H6 期望变化 / H7 断言失败）。
> 本批：**不带 `new` 的泛型构造调用** `Box<s32>(...)` —— parser 对 `IDENT <`
> 做有限前瞻（大写首字母基名 + 配对 `>` + 紧跟 `(`），命中即按构造调用，其余情形仍是比较运算；
> 另外**修正一条过时记录**：数组元素之间的赋值/交换（`items[j] = items[j+1]`）在 place move 落地后
> 已经可用，新增用例锁定（标量 + 拥有类元素）。
> 另外把「未知类型」的**级联错误**收掉：`byte b = 1;` 这类拼错/不存在的类型名现在只报一条
> 「未知类型」（以前连带报初始化/返回类型不匹配）。`byte`/`dword`/`qword` 保留在 parser 的类型名
> 识别里，以便给出明确的一条错误。
> 再收尾**枚举实现接口**（规范 7.4）：修两处枚举体 parser 缺陷（常量列表 `Red, Green;` 的分号收尾、
> 常量与成员混排），并验证枚举单例虚表的 implements 分派（引用绑定 `I& r = e;`）；
> 按值把枚举单例交给拥有型目标会被拒，诊断提示改用引用（按值交付会 `__free` 静态数据）。
> 再修掉待办 7 的一处求值顺序角落：方法调用**接收者先于实参**求值（码生里接收者先求值压栈，
> 弹参后再 `pop rdi`）。此前 `w.m(c ? w : x)`（选中分支就是接收者）会因实参的 place move
> 先清零变量槽位而读到 0 → SIGSEGV。
> 再按规范补齐**注解 import 可见性**（规范 4.2/15.1）：内置 `@Getter`/`@Setter`/`@Data` 登记在
> 包 `mortise.util.annotation` 的 namespace `data` 下，使用前必须 import（未导入报错并给出写法）；
> 同时把注解展开改为**预扫描**——此前就地展开会顺序敏感（先检查的文件看不到后检查的类里生成的方法）。
> 再修四类**内存管理缺陷**（都由「循环十万轮耗尽 1 MiB 堆 / 段错误」复现）：
> ① 循环体内创建的对象在 **return 路径**把码生期的 alive 标志吞掉，导致循环体末尾的析构根本不发射
> （每轮泄漏，约 1.5 万轮 OOM）；② **break/continue** 绕过块末尾的 `scope_pop` 而不析构；
> ③ 释放多个拥有字段时 `__free` 破坏 rax，第二个字段按垃圾指针释放；
> ④ `new` 分配后**字段区未清零**（复用块残留的指针槽会让复制类型路径指向已释放块）。
> 同时补上待办 6 的字段部分：复制类型值存入字段时按逐位拷贝到字段自己的块，容器析构时释放。
> 继续挖**堆数组**：数组基址 = 块首+16（块首+8 存元素个数）而 `__free` 期望块首+8，释放时少减 8 →
> 数组块永远不会被复用，循环里每次 `new T[n]` 都扩展堆（约 2 万轮 OOM）；另修「数组字段不算可拥有字段」
> （字段掩码位从不置位 → 每轮泄漏数组块）与复制类型数组元素的释放/元素槽清零。
> 再修**数组所有权**三处：堆数组**变量**被误判成临时量而传不进数组形参（具名变量持有块、传的是视图）；
> 返回堆数组的函数其所有权判定恒为否（局部声明查找把「语句列表」当成单节点，只查第一条语句）
> → 调用方从不释放返回的数组；`foreach` 的临时堆数组集合（`new T[非常量]`）循环后不释放。
> 再修两处临时对象/数组字段的释放：数组**字段**的元素（拥有类对象）此前只释放数组块不释放元素；
> 子表达式里的临时拥有对象（`b.get().v`，含泛型特化）读完字段后要销毁。
> 已知未覆盖：临时拥有对象作为**方法接收者**（`f().method()`）仍每轮泄漏一处对象块。
> 再修**字段覆盖赋值**：拥有类/数组/复制类字段被重复赋值时，旧值必须先释放（带析构的字段先 `~dtor`，
> 数组按 -8 释放且元素逐个释放）—— 不释放时每次覆盖泄漏一块。
> 同时修掉一个**开发中触发的真实崩溃**：枚举字段被当成可拥有字段，析构/覆盖时 `__free` 枚举单例
>（指向 `.data`）→ 后续分配覆盖静态数据、程序挂死。枚举值不拥有资源，现已从「可拥有字段」中排除。
> 再修三处：**嵌套容器**（A 持 B、B 持数组）释放外层对象时递归释放内层拥有字段；
> **嵌套泛型** `Box<Box<s32>>` 的 `>>` 收尾（此前直接 parse error）；
> **泛型实例字段访问的类型参数替换**（`Pair<s32, s32> p; p.a + p.b` 此前报「非数值操作数」）。
> 再修**嵌套泛型实例名**：`Box<Pair<s32, s32>>` 的外层实例名在计算过程中被内层实例名覆盖（单静态缓冲），
> 导致外层 `new` 调用内层的 ctor（对 Box 对象调 Pair 的 ctor）→ 段错误；改为 16 槽轮转缓冲。
> 另补泛型组合回归：多类型参数方法、泛型类持泛型实例字段、泛型实例作形参。
> 再修 `foreach` 遍历**类元素数组**：未赋值的元素槽（0）此前会被直接解引用 → 段错误；
> 现在对拥有/复制类元素跳过空槽（标量元素的 0 是有效值，不跳过）。
> 另外把「实例名轮转缓冲」这一缺陷类做了全量排查（`class_type_name`/`type_str`/`csym`/`vt_sym` 等
> 返回静态缓冲的助手在多调用点均已轮转或返回稳定指针，无遗留）。
> 本轮做「审计 + 工具」：把此前未被循环压测覆盖的八条路径（转换、枚举关联数据、字符串、深递归、
> 异常穿透循环、复制类元素数组、接口元素、`for`+`finally`+`continue`）各加一个回归用例锁定；
> 新增 `make check-asan` —— 用 ASan/UBSan 重建编译器并把 284 个语料输入跑一遍，验证**编译器自身**
> 没有越界/UB（当前 0 报告）。
> 关掉最后一个已知泄漏：**临时拥有对象作为方法接收者**（`f().method()`）用完即销毁
>（调用后先保住结果，再走 `~dtor`/drop/`__free`，然后恢复结果）。
> 排查教训：`alloc_anon` 返回**负**偏移，哨兵必须 `-1` 配 `!= -1`；先前写成 `>= 0` 导致分支永不进入，
> 「打印消失/没有销毁码」的怪象都源于此 —— 不是编译器内存问题。
> 补上**成员重名检查**（规范没有重载）：一个类声明两个构造器/析构器或两个同名字段此前被放过 ——
> 两个构造器都发射 `<类>_ctor`，于是 `--elf` **静默调用最后一个**（程序返回错值）、`--emit` + gcc 报
> 重复符号；两个同名字段则让其中一个永远不可达。现在一律编译期报错，并修正了一处误导性的覆写诊断
>（同类内同名方法曾被判成「覆写了继承来的方法」）。
> 第二轮独立对抗性复核又发现 6 处（D2–D7），本轮修掉两处**严重**的：
> ① 数组字段把「视图」（成员/下标/三元/转换）当成所有权移交 → 字段与来源同时拥有同一块
>（别名、双重释放，复核重现 exit 2 / SIGSEGV / exit 1）；② 覆盖数组元素不释放旧元素 → 每轮泄漏；
> 另修 `h.xs = h.xs` 自赋值会把即将写回的值释放掉（use-after-free）。
> 未修的四项（D4 复制类型临时量作实参/返回值泄漏、D5 基类/接口字段按静态类型析构、
> D6 自引用 drop 深度上限 8、D7 getter 移出字段后仍可读）。
> 继续修复核的 D4（实参部分）：复制类型临时量作为**函数实参**或**构造器实参**（`take(new C(i))`、
> `new X(new C(i))`）此前没人释放 → 每轮泄漏一块；现在调用返回后由调用方 `__free`（结果先保住）。
> D4 的**返回值**子情形（`C x = mk(i)`）仍在：已定位到「调用方把返回对象拷进本帧对象，泄漏的是被调方
> 返回的临时块」；D5–D7 也仍开。
> 修完复核 D4 的**返回值**部分：`C x = mk(i)` 里局部持有的是**本帧对象**（逐位拷贝），
> 被调方返回的临时块必须在拷贝完成后释放（赋值路径同理）。约束：局部不标 `is_owned_cls` 接管返回块；
> 标记后 `__free` 一个栈地址。
> 复核 D6：嵌套 drop 的递归深度上限从 8 提到 64（深链自引用容器不再泄漏；更深仍截断）。
> 复核 D5/D6 一并解决：对象尾部（固定 [8]）存**动态 drop** 指针 `<类>$drop`，释放时按对象自己的类分派 ——
> 字段/数组元素的静态类型是基类或接口也能释放到具体类的拥有字段（D5），递归改到运行期（D6 无深度上限）。
> 布局：`[0]=虚表 [8]=drop 16..=字段 …=掩码`；跨单元时 `vtb` 元数据行带上 drop 符号。
> 约束：drop 与虚表符号缓存分开（共用会让虚表符号被换成 `$drop`，`--elf` 报 undefined symbol）。
> 复核 D7：getter 消费接收者的拥有字段时（`P get() { return this.p; }`），调用点把 `接收者.p` 标记为
> 已移出 → 之后再读报「use of moved value」，而不是生成一个运行期空指针的程序；重新赋值后仍可正常使用。
> 至此**两轮独立复核的全部 15 处缺陷（第一轮 9 处 + 本轮复核 D1–D7）全部修复**。
> 另外补上**子类析构链到父类析构**（动态 drop 按「本类 → 逐级父类」调用 `~dtor`；原先只跑静态类型的 dtor）。
> 按规范补齐 **10.3 裸指针的手动管理**：`memory::alloc(size)` / `memory::free(ptr)` 内建（无需 import），
> `memory::alloc` 返回无元素类型的裸指针（等价 `void*`，只与指针/数组/引用相容）；codegen 侧零改动
>（合成 `__alloc`/`__free` 符号名走正常调用路径）。
> 补上 **`final` 字段只读**（规范 3.7/7.6）：赋值目标解析到 final 字段时，只允许声明类的构造器里
> `this.<字段> = ...` 初始化，其它位置报错（此前静默写入成功）；`@Setter` 不给 final 字段生成 setter。
> 按规范章节逐条审计后补齐 **15.1 用户自定义注解**：`annotation` 声明（参数 + 默认值）、
> 使用点参数校验（未知/缺失/类型）、`extends` **继承内置语义**（`annotation MyData extends Getter, Setter`
> 照样生成 getter/setter）与父注解存在性检查。
> 按 3.5s 的审计表推进：实现 **§6.4 可变参数 `T...`** —— 形参在函数体内是 `T[]`，调用方把尾部实参
> 打包成运行时堆数组（拥有类元素移交所有权、调用返回后释放包装数组）。支持浮点元素、方法变参、
> 固定形参 + 变参混合；零个尾部实参即空数组。
> 继续按 3.5s 审计：**§2.4 字面量**全部通过；**§12 异常**发现并修复一处高严重度缺陷 ——
> 多个 catch 子句用**同名**变量时，子句体会解析到另一个子句的槽（读未初始化对象 → 段错误），
> 现在生成子句体前把其它子句变量临时改名为唯一内部名。
> 继续按 3.5s 审计 §3.3 / §7.11 / §10.2，补齐四项：**`final T&` 不可变借用**（形参 `final` + 写成员报错）、
> **裸字段名**（`text` 即 `this.text`，只读；赋值/移动/取址要求显式 `this.`）、**引用形参的隐式借用**
> （`read(v)`，并按形参 finality 建借用、借用恢复改逆序）、**`&place` 取地址**（基础类型 C 语义；
> 类实例仍是借用）——后者修掉了一个既有缺陷：`&this.n` 取到字段值当地址、`*p = v` 段错误。
> 继续审计 §3.1 与 §15.4.2：补 **`uptr`/`sptr`**（指针宽整数，规范 3.1/15.3）与 **系统库目录**
> （`--syslibdir`，默认 `/sys/lib`，在私有 `--libdir` 之后查找；名字形式的库查找支持末段名等 9 种路径变体）。
> 补上规范 15.2 的**构建工具 CLI**：`mortise build/check/parse/emit/obj/shared/help/version` 子命令
> （子命令映射成内部开关后复用同一套参数解析，旧的无子命令用法不变）；`run`/`iso`/`install` 需要
> Tenon 的 Makefile/MUFS（不在本仓库）→ 明确报错并提示用 `mortise build`。
> 第 6 轮做了一次**最终独立对抗性复核**（只读、`/tmp` 自建复现）：基线三项（零警告 / 572 PASS /
> check-asan 0 报告）全部复现 ✓，另外发现 **10 处缺陷**（S1–S10，均带最小复现）。本轮先修 4 处：
> `foreach` 裸数组字段静默 0 次、实参 >32 与 catch 子句 >64 的静默截断/丢弃、CLI 误用静默退化。
> 仍在队列：**S1 调用方忽略寄存器溢出实参（严重，误编译/段错误）**、S4 `catch (...)`
> 泄漏拥有类异常、S6 局部变量重复赋值不释放旧值、S7 拥有类自赋值、S8 经 `final T&` 调方法仍可改、
> S10 混合有无符号比较口径。
> 第 7 轮专攻 **S1（严重，调用方忽略寄存器溢出实参）**：按 SysV 重写了实参传递（临时槽 → 寄存器分配 →
> 溢出按序压栈 + 对齐 + 调用后清理）—— `--emit`+gcc 路径上复核用例全部正确，但**内置汇编器路径**
> 对 `args_many` / `arr_elem_width` 产生 SIGILL，根因未定位 → **已回退**保持基线全绿；
> 复现进 `compiler/tests/known-issues/`（含说明与期望值）。另补 9 个子句 catch 的正向用例（91）。
> 另：自查修掉一处**栈越界**——`catch` 同名隔离的临时表在上限提到 64 后仍是 8（9 子句起越界），
> 由 `make check-asan` 报出（stack-buffer-overflow）；两处数组改 64 后 329 输入 0 报告。
> **第 8 轮：S1（严重）修复落地**。第 7 轮的卡点定位到**内置汇编器**的两处静默错码：
> `enc_mem` 未把 ModRM.reg 掩到 3 位（`mov r8/r9…,[rbp+disp32]` 丢位移、指令流失步）与 `push imm` 编成
> `push rax`。定位手段是新增的常驻直通夹具 **`make test-asm`**（把 asm 文本直接交给 `mc_elf_assemble`
> 并按行为断言）；修掉后 S1 的 SysV 实参传递（临时槽 → 寄存器分配 → 溢出按序压栈 + 对齐 + 收尾清理；
> 接收者不再压栈）在 `--elf` 与 `--emit`+gcc **两条路径**都通过，复现转入 `make test`（`args_spill_*`）。
> **第 9 轮：S6/S7 修复** —— 局部变量重复赋值先销毁旧值（`~dtor` → drop → `__free`，结果先存临时槽）；
> 拥有类自赋值（`a=a` / `h.x=h.x`）统一判为「不是移动」（不清源槽、不释放再写回同一指针）。
> 至此复核 10 项已修 7 项；剩 S4（`catch (...)` 泄漏拥有类异常）、S8（经 `final T&` 调方法仍可改）、
> S10（混合有无符号比较口径，待规范决策）。
> **第 10 轮：S4 修复** —— `catch (...)` 也会释放**拥有类**异常（给无变量的子句建隐藏拥有变量，
> 命中且是对象异常时接管，退出作用域/异常回绕时走动态 drop + `__free`；标量异常保持 0 不释放）。
> 至此复核 10 项已修 8 项；只剩 S8（经 `final T&` 调方法仍可改）与 S10（混合有无符号比较口径，
> 待规范决策）。
> **第 11 轮：S8 修复** —— 经 `final T&` 调**可能修改接收者**的方法被拒（轻量过程间分析：`this.<字段>`
> 赋值/自增自减、对 `this` 调方法、把 `this` 当实参传出；递归深度 4），只读方法（含只调只读方法的链）仍允许。
> 至此复核 10 项已修 9 项；S10 按 **C 语义保留并文档化 + 用例锁定**（规范未规定混合有无符号比较，
> 改 Rust 语义会连带拒绝「usize 长度 vs s32 索引」这类常见写法；若要改，需按 `docs/03` 的隐式转换规则全量调整）。
> **S10 口径（已决策并锁定）**：混合有无符号比较保持 **C 语义**（按无符号解释），
> 用例 `tests/codegen/mixed_sign_cmp_csem.mortise` 锁定该行为。规范未规定此项；改按 Rust 语义
>（拒绝混合比较）需要全量调整隐式转换规则，会连带拒绝「usize 长度 vs s32 索引」这类常见写法。
> 基线 **604 PASS / 21 SKIP / 0 FAIL**。
> 数值后端**真正做到 64 位**（`s64`/`u64`/`usize`：算术/除法/移位/比较/转换、
> 无符号语义、窄整数符号扩展、movabs 大字面量、64 位 switch/下标）；运算符补全（`++`/`--` 前后缀、`~`、`!`、
> 复合赋值 `+= -= *= /= %= &= |= ^= <<= >>=`）；`transform`/`from` 用户定义转换与 `construct` 简写；
> 裸指针 `&x` / `*p` / `*p = v`；数组统一带元素个数头使 `foreach` 可遍历数组视图；
> 浮点常量精度（`%.17g`）与嵌套浮点求值修正；调用约定（栈上传参、>8 实参）、控制流标签全局唯一；
> 内置汇编器补齐 `shl/shr/sar reg,cl`、`cdq/cqo/cdqe`、`idiv/div/neg/not`、`movsx/movsxd`、`test r/m,imm`、
> SSE 转换 REX.W 与 **r8–r15**。基线 **256 PASS / 4 SKIP / 0 FAIL**。

- `src/codegen.h` / `src/codegen.c`：AST → x86_64 汇编（Intel 语法）。
- 入口 `_start` 调用 `main` 后 `hlt`（裸机 Tenon ELF）；`--target windows` 的 PE32+ 入口改走 `ExitProcess`、控制台输出改走 `WriteFile`，堆 / 时间 / 进程标识 / 命令行 / 环境块 / 睡眠改走 KERNEL32（见 docs/14 §7）。
- 已支持：顶层函数、参数、局部变量、`return`、`if/else`、`while`、`for`、`foreach`、
  `switch/case/default`、`break`/`continue`、表达式语句、算术（`+ - * / %`）、
  比较（`< <= > >= == !=`）、逻辑短路（`&& ||`）、位运算（`& | ^ << >>`）、赋值、
  函数调用（System V 传参）、类（字段、方法、构造、`this`、`new` 栈上分配）、
  定长数组（`new Type[size]` 栈上分配、下标读写 `a[i]`、`foreach` 遍历）、
  运行时数组 & 堆分配（`new Type[e]` 当 `e` 为运行时表达式时走内置**可释放堆分配器**：堆按需
  `mmap`（host）/ `SYS_SBRK(36)`（`--target tenon`）（4 MiB 起步、页对齐；第 952 轮起默认无固定上限）+ 空闲链表 `__alloc`（首次适配/切分）
  + `__free`（按地址插回并与相邻块合并）；
  数组带长度头，块首存元素个数、数组指针取块首+8；`foreach` 对运行时数组从
  `[base-8]` 读长度遍历，支持 f32/f64/类等元素类型、`new Type[n]` 直接作 foreach 集合）、
  浮点（`f32`/`f64`：SSE 指令、`xmm` 传参/返回、字面量常量池、算术/比较、`(f64)/(s32)` 等显式转换；
   **隐式数值转换**：f32↔f64 互转与整数→浮点自动转换（浮点→整数仍需显式转换），实参按**形参宽度**、返回值按**返回类型宽度**、
   存储按目标宽度规范化，混合宽度运算/比较提升到较宽者——统一由 `gen_float_expr` 发射 `cvtss2sd`/`cvtsd2ss`/`cvtsi2s*`；
   回归 `float_conv_assign` / `float_conv_call` / `float_conv_ret` / `float_conv_elem` / `float_mixed_ops`）、
  字符串字面量（`.rodata` 段字节池、转义解码、`lea` 取址）、
  继承/接口（基类字段布局、虚表 `vtable` + 全局方法槽位保证接口/实现槽位一致、`override` 动态分派、
  子类→基类赋值兼容）、泛型实例化（按具体类型参数在码生阶段做单态化，为每个实例生成具体函数/字段布局）、
  异常 `try/catch/throw`（`setjmp`/`longjmp` 式异常帧、嵌套 try、跨函数抛出、`finally`）、
  析构 `~Class()`（块作用域退出 / `return` / 函数结束时反向调用 `~Class` 释放资源；支持泛型类析构）、
  **Rust 式所有权**（运行时堆数组 `new T[e]` 局部变量作用域退出自动 `__free`；普通类局部变量/按值形参
  析构自动释放——带析构类调 `~Class`，**无析构类** `new`/move 局部变量也 __free 对象块；赋值 `b=a` /
  初始化 `T b=a` / 传参 / 返回 按 **move** 转移所有权——源槽位置 0，作用域退出时
  `__free`/`~Class` 跳过已转移的槽位，杜绝双重释放；`__free` 归还空闲链表复用）、
  **`new 类` 走堆分配**（`__alloc(size)` + 设虚表 + 构造器，对象在堆上可安全按值跨函数返回 / move；
  析构 `~Class()`（释放内部资源）后 `__free` 对象块；`copy class` 复制类型保持栈上值语义，不追踪）。
   **异常路径资源释放 / 作用域感知回绕**：`try/catch/throw` 维护两条运行时链——`__cleanup_top`
   作用域/函数清理帧链 + `__exc_top` try 帧链；`throw` 统一回绕器沿清理链逐帧析构 `try` 作用域与沿途
   每个函数/块作用域拥有的变量，直到 try 的清理边界再经落地 handler 恢复 setjmp 落 catch。函数序言压函数
   清理帧（存入口链值供 `return` 恢复；仅拥有型变量、复制类型形参、块清理帧、异常帧或清理链引用需要时发射，无清理需求时省略；库单元元数据 `dep runtime` 按运行时引用条件化）、块作用域直接拥有变量时压块清理帧（无直接拥有型变量时不压帧、不写 handler）、循环/switch 体内有清理/异常帧且存在 `break`/`continue` 时压循环入口快照，跳越块作用域时恢复栈与清理链（无帧或无跳转时快照、恢复与 `__lrsp` / `__lcln` 隐藏槽一并省略）——从而**异常不再泄漏**同函数或跨函数（被调用方）作用域中
   `new` 出来的拥有块 / 需要析构的对象；回归用例见 `own_try_leak` / `own_try_callee` / `own_try_break` /
   `own_try_continue`。
   **数组元素为拥有类**（运行时数组 `new T[n]` 的元素槽存指向堆对象的指针，8B）：`new T[n]` 分配后先清零
   元素槽（未赋值槽为 0，可安全跳过），销毁时逐非空槽调用元素 `~dtor`（若类带析构）再 `__free` 元素对象块，
   最后 `__free` 数组块——普通作用域退出与**异常回绕**两条路径都覆盖；下标记在被调用方保护的 `rbx` 并从
   数组变量槽每轮重取基址/个数（避免析构/`__free` 函数调用破坏计数器），并**跨 `~dtor` 调用显式保存/恢复 `rbx`**
   （不保存时 dtor 体内部的嵌套元素释放循环覆盖下标 → 外层漏释放）。回归用例 `own_arr_clselem` /
   `own_arr_clselem_try` / `own_arr_clselem_nested`。
   **定长栈数组元素释放**（`new T[字面量]` 走栈内联，数组本身在栈上）：元素为拥有类时，创建时先清零元素槽
   （未赋值槽为 0，释放循环可安全跳过），退出作用域 / 异常回绕时逐元素 `~dtor`（若带析构）+ `__free` 元素对象块，
   **不** `__free` 数组本身。与运行时数组共用同一个逐元素释放发射器 `emit_release_elem_loop`（元素数：定长取
   编译期常量，运行时取 `[base-8]`；跨 `~dtor` 调用保存/恢复 `rbx` 以支持嵌套释放）。回归用例 `own_arr_stack` /
   `own_arr_stack_try` / `own_arr_stack_gap` / `own_arr_stack_nested`。
   **字段级所有权 / 递归 drop**：非复制类对象在字段末尾预留一个「拥有字段掩码」字（位 i 表示字段 i
   拥有）。经 `new`（新拥有的值）写入字段时置位、写其它（借用，如 ctor 按值传参）时清位——从而对象销毁时
   drop 胶水按掩码**递归释放**确认为拥有的字段（数组 `__free`；非复制类字段 call `~dtor` 后 `__free`，再
   `__free` 对象块）。既有「字段=借用」的共享数组模式不受影响（位未置则不释放）。回归用例 `own_field`。
   字段写入时：存 `new`（新拥有值）或从「被拥有变量」**move 进字段** → 置拥有位（并置 0 源槽，避免其作用域
   退出时重复释放）；存借用（数组/标量字段，或来源为非拥有值的写入）→ 清位。
   既有「字段=借用」的共享数组模式不受影响（数组/标量字段不判为拥有）。回归 `own_field` / `own_field_move` /
   `own_field_move_rel`。
   **无析构普通类形参同样按值接收所有权**（与 sema 的 `is_owning_type` 一致：按值传普通类即 move）：函数/方法/
   构造器形参在函数内拥有对象块、退出时 `__free`（`this` 始终为借用，不拥有）；调用点（普通调用 + `new` 构造器
   调用，**含泛型特化类的构造器**）对「拥有来源的实参变量」置 0 槽位移交所有权。由此经形参 move 进字段
   （`this.f = v`）时字段掩码位正确置位，修掉「无析构类形参不被标为拥有 → 字段未拥有 → 实参出块即释放、
   字段悬空」的 bug（泛型构造器此前还因只查 `g_root` 而漏判 move → 双重析构）。回归
   `own_field_move_nodtor` / `own_method_move_nodtor` / `own_param_free_nodtor` / `own_generic_ctor_move`。
   **按值使用 place = 所有权移出（Rust 式闭环）**：实参 / 初始化 / 赋值 / 返回 / `throw` 里，只要目标是拥有类，
   右侧若是**位置**（变量 / 字段 / 数组元素 / 三元分支 / 显式转换）就把该位置移出——成员清「拥有字段掩码位」并把字段置 0、
   元素清槽、变量置 0 槽位；sema 同步记账（`move_place` + 本函数内的 moved 路径表 + 静态 `owns` 标记），
   于是「移出后再读取」在编译期报 `use of moved value`，重新赋值即重新初始化可再用，从借用内容（`this`/`T&`/foreach 与
   catch 变量）移出报 `cannot move out of borrowed content`，未初始化使用报 `use of possibly-uninitialized value`。
   调用结果 / place 移出 / 三元 / 转换初始化局部变量即**接管所有权**（消除此前的泄漏），表达式语句里被丢弃的拥有值
   （`make(a);`）也会当场析构释放。回归 `own_place_arg_move` / `own_place_init_move` / `own_place_return_move` /
   `own_elem_arg_move` / `own_place_reinit` / `own_ternary_move` / `own_call_ret_own` / `own_discard_temp` /
   `own_uninit_then_assign` + sema `place_move_*`。
   **零参构造器与 `Type(args)` 构造调用**：类声明了构造器就一定会被调用（`new P()` / `P()` 此前从不调用 `P()`）；
   表达式 `Type(args)` 与 `new Type(args)` 等价（规范 `throw <异常类型>(参数)` 的形式）。回归 `ctor_zeroarg` + sema `ctor_argcount`。
   **`finally` 规范语义**：`finally` 在「try 正常完成 / catch 命中 / 无 catch 命中后重抛 / 异常穿越本层（含 catch 体内再抛出）/
   `return`、`break`、`continue` 退出 try」**所有**路径上都执行（内层优先，嵌套按内→外）；未捕获异常在 finally 执行后以退出码 70
   （EX_SOFTWARE）结束而非 `hlt` 崩溃。实现：try 入口压一个「finally 清理帧」guard（异常穿越时由回绕机制执行 finally 并继续传播），
   编译期维护「待执行 finally 栈」供 return/break/continue 使用。回归 `exc_finally_throw` / `exc_finally_return` /
   `exc_finally_break_continue` / `exc_finally_nested_order` / `exc_finally_uncaught`。
   **类异常（规范第 12 章）**：`throw Ex(args);` / `throw Ex;` / `throw x;` 抛出的异常是类实例并**按值移动**——
   抛出方交出所有权（源位置置 0），catch 变量按值接收并拥有该异常（try 入口清零其槽位，未触发 catch 时安全跳过），
   异常对象在外层作用域结束时释放恰好一次。**多个 catch 自上而下做类型分派**：类类型按 `__exc_matches` 做 is-a 判定
   （父类链 + 每级 `implements` 接口虚表列表）、基本类型（含浮点）只匹配非对象异常、`catch (...)` 通配兜底；
   未命中则异常原值继续向外传播（`__rethrow`）。**浮点异常**同样支持（抛出时规范为 f64 位模式，catch 侧按声明宽度转回）。
   回归 `exc_class_throw` / `exc_throw_var_move` / `exc_type_dispatch` / `exc_wildcard_float` / `exc_rethrow_unmatched`。
   **数组块所有权**：拥有数组 move 时块随变量转移（源失效）、调用返回的**堆运行时数组**由调用方接管（消除整类泄漏）、
   两条护栏（禁止返回定长栈数组、禁止堆数组临时量按值传给数组形参）——判定由 sema 与码生共用的语法分析
   （`ast.c` 的 `mc_expr_is_fresh_heap_array` / `mc_fn_returns_owned_array`）保证一致。回归
   `own_arr_ret_own` / `own_arr_arg_view` + sema `arr_move_use_after` / `arr_ret_stack` / `arr_temp_arg`。
> 本批：**显式实例化声明 `instance X<Args>;`**（规范 §9.3）——
> 库单元可以主动补充泛型实例化：`instance Holder<u64>;` 强制特化该实例并随普通类记录写进 `.lib` 元数据
> （**不加新表、不升 ABI**，消费侧走既有「按 mangle 名找库内预编译实例」路径）。支持多实参与嵌套实参，
> 重复声明幂等；只在库单元（`library namespace` 或无 `main` 的推断库）合法，非泛型类 / 未知类型 /
> 实参个数与上界沿用既有泛型诊断。词法新增保留字 `instance`（41 → 42），规范 §2.3 / §9.3 / §15.4.4
> 与 `docs/02`、`docs/05 §5.10`、`docs/07 §2.2` 同步。回归：`tests/lib/lib_instforce.mortise` +
> `tests/lib/app_instforce.mortise`（仅凭元数据消费强制实例，exit 35）与 `tests/sema/instance_*.mortise` 4 例。
- **引用 / 借用 `Foo&` 码生**：引用类型 `T&` 是 8 字节指针（非拥有别名），`Pt p = new Pt()` 的 `p` 本身就是指向堆
  对象的指针，故 `&p` = 拷贝该指针并标记借用。sema：成员访问 / 方法调用可经 `T&`（取其被引用类型）；`&expr` 产生
  `T&`；`void change(Pt& f)` 需显式 `bump(&p)`（Rust 风格）；调用实参的 `&var` 为**临时借用**（调用结束恢复，
  故 `bump(&p); p.x` 可用）；`final T& r = &p` 为不可变借用，借用期间重新赋值 / 再次可变借用报错（`cannot assign/
  borrow ... while borrowed`）。码生：`class_type_name` 识别 `MT_REF`，getter 可 `Pt& getP(){ return &this.field; }`
  （读出不转移所有权），`change(Foo& f)` 就地修改可达。回归 `own_ref` / `own_ref_getter` / sema `ref_borrow`。
  嵌套成员访问已支持：码生新增「表达式→静态类型」解析（变量 / `this` / 成员 / 下标 / 调用结果 / `&`），
  成员读 / 写与方法分派统一按对象表达式求指针再取 `[ptr+offset]`——故 `b.inner.x`、`arr[i].x`、
  `b.getP().x`、`b.inner.getX()` 均可。回归 `own_nested` / `own_nested_chain`。
- **直接生成 Tenon ELF**：`src/elf.h` / `src/elf.c` 内置一台受限 x86_64 汇编器 + ELF64 写入器，
  直接把后端发射的 Intel 汇编文本组装并链接为静态 `ET_EXEC`（无需外部 `gcc`/`ld`）。
  两遍扫描（计量→布局→编码），支持全部后端指令形态（mov/lea/alu/跳转/SSE 浮点（含 `movss/movsd/addss/…/ucomiss/
  cvtsi2ss/cvtsd2ss/cvtss2sd/cvttss2si/xorpd`）/`setcc`（含 `setb/setbe/setae`）/`imul`/`shl`/`syscall` 等）、
  两个 `PT_LOAD`（`.text` RX / `.rodata+.data+.bss` RW，RW 段放在文本页之后避免内核降为 NX），
  符号表/节表齐全。**内存操作数支持 `[base+disp]`、`[rip+sym]`、`[base+index*scale+disp]`（SIB）**——
  第 551 轮补齐变址编码：此前 `[base+index]` 的变址被当 disp 解析并静默丢弃（`lea rsi,[rdi+rdx]`
  被编成 `lea rsi,[rdi]`）。`mortisec --elf <file>` 直接输出可运行 ELF。
  **多文件**：`mortisec --elf a.mortise b.mortise -o out`（各文件顶层声明合并为一个编译单元）。
  **越界检查（调试）**：`mortisec --bounds-check --elf prog.mortise` —— 数组下标访问会对照长度头
  （`new T[...]` 与字符串常量都带）做 0 ≤ i < len 判定，越界以退出码 134 结束。默认关闭。
  `new` 的运行时长度非法 / 分配失败以退出码 **137** 结束（`__oom`）。
- 栈帧：局部变量栈槽（8 字节对齐）、帧 16 字节对齐（保证嵌套调用前 rsp 对齐）、块作用域追踪。

## 设计决策

- **`**` 的二义性**：`char**`（指针的指针，如 `s32 main(char** args)`）与
  `import pkg.**`（全 namespace 通配）都含 `**`。lexer 把 `*` 逐个发出（`OP_STAR`），
  由 parser 按上下文组合：`. **` 为通配，类型后缀为指针。

- **关键字 `annotation` 与包名 `mortise.util.annotation`**：用户已确认采用方案 A——
  点分导入路径的包/namespace 段允许出现关键字（`path_seg_ok` 放行关键字）。

- **成员 `self` 的两种用法**：既可作访问修饰符（`self s32 x;`）也可作实例成员标记
  （`final self f64 k`，位于 `final` 之后、类型之前），parser 在类型前跳过多余 `self`。

- **上下文关键字（第 944–948 轮）**：`from` / `transform` / `move` / `iteration` / `require`（+ 既有 `finally` / `in`）**不进保留字表**，lexer 按标识符切；parser 在语法形态明确的固定位置按文本识别（类成员起始处的 `transform <类型> {` / `from <类型> <变量> {`；类 / 接口成员起始处的 `iteration <元素类型> { ... }` 或接口纯声明 `iteration <元素类型>;`、`override iteration ...`；`foreach (T x in move <place>)`），形态不符时回滚按普通成员/表达式解析。`require` 只在泛型声明的类型参数表（`<T require A & B, E require D>`）里按文本识别；其余位置可作变量/字段/方法/类名。第 945 轮把第 943 轮的 `from → convert` 改名回退为 `from`（旧 `convert` 写法不再接受）；第 948 轮旧 `extends` 约束改为迁移错误。保留字 43 → **41**。

- **接口 / 系统调用（原设计已撤销）**：**没有**顶层 `syscall` / `implement` 声明关键字，也不提供「接口类式系统调用」。
  系统调用由平台库封装内建 `sys::invoke`（见 `docs/07` §6.2）；`interface` / `abstract` / `enum` 均为类种类，走 `parse_class`。
  `final`=不可继承、`abstract`=不可直接实例化，二者互斥。

- **`transform` / `from` 语义**：`transform` 体内 `v` 即 `this`；`from` 体内 `construct v1, v2, v3;`
  是 `return new <本类>(v1, v2, v3);` 的简写，`v1..` 为 `this` 的字段。

- **动态库 `.lib`（阶段 1 产出侧 / 阶段 2 消费侧 / 阶段 3 产物形态均已实现）**：`library namespace <名>;` —— 它**就是本文件的 namespace 声明**，
  同时把该 namespace 标记为**库命名空间**（于是本单元按库编译；无 `main` 的单元也默认按库处理）。
  **一致性要求**：一个 namespace 被声明为 library 后，同 namespace 的**所有文件**都必须用
  `library namespace` 声明（与普通 `namespace <名>;` 混用会报声明冲突）。
  产出为 **ET_REL 目标文件 + `.mortise` 元数据段**（`mortisec --obj`）：符号表（签名 + 可见性 + 包/命名空间）、
  类型表（类布局 / 字段偏移 / 方法 / 虚表槽 / 枚举常量）、库规范路径、依赖清单、ABI 版本；库**不实现运行时**
  （`__alloc`/`__free`/`__throw`/… 留作未定义引用，由应用单元提供）。`library package <路径>;` 已废弃
  （作者决定；规范 `mortise-spec.md` 第 5 章与本节的原文已同步改为本口径）。

  **阶段 2（消费侧，`--lib`）**：`mortisec --lib <库对象> [--libdir <目录>] ...` 把库的 `.mortise`
  当**外部声明表**读入（新增 `src/lib.c`：ELF 节读取 + 元数据行解析 → `is_external` 的 AST 声明），
  于是应用单元**不需要库源码**就能解析 `import <pkg>.<ns>::<成员>` 与 `ns::member`，按元数据校验签名；
  codegen 照常发射 `call <限定符号名>`（未定义引用由链接器与库对象解析），并用元数据的
  **分配大小 / 字段偏移 / 虚表槽 / 导出虚表符号** 支持 `new 库里的类`、方法分派、`transform`/`from`、
  以及跨单元 `catch (库里的类或接口 e)`（is-a 判定走库虚表 `[8]` 的 implements 列表指针）。
  跨单元的 `__alloc`/`__free` 仍是**同一个堆**（库不实现运行时）。**跨 `.lib` 继承与实现库接口已支持**：
  编译库时把方法槽号写进元数据，导入方**按库槽号预登记**（`global_vslot_at`）——覆写落在同一个槽、
  继承来的方法在虚表里直接引用库导出的符号、`super.m()` 静态调库实现；同名方法槽号冲突会硬报错。
  元数据 `impl` 行记录 implements 关系 → 导入方按**类指针**做跨库 is-a 判定，库类实例可绑定到
  库导出的接口引用（`Value& v = c;`）。**注解表（`ann`/`aparam`/`aext`）**已实现（第 568 轮起**跨库父注解**也可解析：父注解来自依赖库元数据，消费方无需 import 它）：库导出的注解可被 import 后
  `@Name(...)` 使用，参数按库里的声明校验（含默认值存在性与 `extends` 继承来的父注解参数）。当时列出的剩余项：
  **泛型实例表**（后续已由 `instance X<Args>;` 显式声明补上，规范 §9.3）、
  **常量池**（规范 §15.4.4）与**包版本固定**。`dep` 依赖清单传递解析**已支持**（见下），
  **阶段 3（产物形态）已落地**：`mortisec --shared <库单元>` 产出单一 **ET_DYN 共享对象**
  （`.text/.rodata/.data/.bss/.dynsym/.dynstr/.mortise` + `.rela.dyn`），元数据与 `--obj` 版本**逐行一致**
  且能被 `--lib` 直接读回；运行期动态绑定（`.dynamic`/PLT/GOT）由 loader 完成，不在本仓库。**依赖清单传递解析**已支持：库编译时把 `--lib` 引入的库写进元数据 `dep` 行，
  导入方递归加载（当前库目录 → `--libdir`），应用只给上层库也能引用其依赖库的符号；
  多库导出同名符号报 `duplicate external symbol`。

  查找顺序（本工程源码优先 → `--libdir` → `--syslibdir`（默认 `/sys/lib`），缺则编译期报错）、
  ET_DYN 共享对象 + 运行期动态绑定 = **阶段 3**（见 `docs/07` 工具链一节）
  与 `mortise-spec.md` 第 15.4 节。

- **freestanding 模式（`--freestanding`）**：仅允许与 `--obj` / `--emit` 组合，`--elf` / `--shared` / `--check` 等模式与裸开关为用法错误、退出码 2；强制库单元码生（不发射运行时与 `_start`，不走应用单元 GC 与文本层优化），定义 `main` 报错并提示入口由 `export` + 链接器 `-e` 指定；生成后复用 `dep runtime` 的引用扫描（`emit_runtime` 定义的符号集合，`__alloc` / `__free` / `__cleanup_top` / `__throw_clean` 等），引用任一运行时符号时报错、退出码 2、列出被引用符号且不写输出文件；无引用时正常产出，`.mortise` 元数据保持库单元行为（不额外删节）。已知未覆盖：`--elf` 组合、`.mortise` 是否省略、`main` 处理见 `docs/15`「待确认」

- **符号身份与泛型实例（设计稿，待评审）** —— 记录四类**实测**问题
  （同身份重复定义 / 不同身份同名 / 同身份不同实现 / 两侧 mangle 不一致）、统一身份规则表、
  「单点生成优先 + 码生选项校验」的分阶段决策，以及可直接复现的实验命令。

## 构建与测试

```bash
make              # 生成 build/mortisec（gcc -Wall -Wextra 等，零警告）
make test         # 全部回归（下表 + 文档同步 + 两条路径指令级等价；当前 2617 PASS / 52 SKIP / 0 FAIL）
```
`make test` 的成员（与依赖顺序无关；新增 target 时同步本节，`test-doc-sync` 会核对）：

| target | 内容 |
| --- | --- |
| `test-lex` / `test-parse` | 词法 / 语法（AST）回归（`tests/fixtures/*.expected`、`*.ast`） |
| `test-cli` | 构建工具 CLI（`mortise build|check|emit|obj|shared|run`，规范 15.2；子命令须在首位、`-o` 无模式报错、`run`/`build` 在仓库布局下**自动追加随附标准库**、`run` 退出码/程序参数透传、`--stdlib` 显式追加、子命令二进制模式未给 `-o` 时默认输出 `<stem>.elf/.o/.so`、`--gc` 删除不可达顶层函数、`--nil-check` 空指针行号等）；**P0**：程序单元不发射泛型非特化骨架、特化实例照常，库单元仍导出骨架（元数据/ABI 不变）；**ICF**：同形函数体合并（行数下降）、只有立即数不同的体不合并、`-g` 下跳过；**字段级 gc**：未读写的 private 字段从布局删除、带初始值的字段保留；**堆数组返回值所有权**：方法返回（第 840 轮）/ `null 或堆数组`（第 841 轮）/ 调用结果直接作实参（第 842 轮）都在 `--check-leaks` 下 0 泄漏 |
| `test-sema` | 语义/类型检查回归（`tests/sema/*.mortise` + `.sema` 逐字比对） |
| `test-codegen` | 码生回归（`--emit` → gcc/ld 托管 ELF → 运行比对退出码） |
| `test-codegen-elf` | `--elf` 内置汇编器直接出 ELF 回归（不依赖 gcc/ld） |
| `test-export-extern` | `export` / `extern`（规范 §19）：诊断、`--obj` 简单符号、C/汇编链接、`--lib` 元数据消费与 GC 根（`tests/tools/check-export-extern.py`）；纯算术导出函数省略清理帧、有清理需求对照保留、`dep runtime` 条件化、嵌套块按直接拥有变量决定清理帧/拥有型局部异常回绕析构、纯 while/for/switch 省略循环快照、循环块拥有型局部 break 跨块析构、`examples/kernel-min` 经 gcc/ld 重新链接 |
| `test-globals` | 全局数据 / `readonly` / 指针整数互转 / ABI 5 元数据（规范 §20–§23，`tests/tools/check-globals.py`）：标量读写与常量初值、`.data` / `.bss` / `.rodata` 段、字符串全局长度、数组长度头与 `arrLen`、`copy class` 零初始化、`final` / `readonly` 写入诊断、可变→只读传参、整数↔指针转换、`export` 数据经 C / 汇编链接运行、`extern` 数据与数组约定、`var` / `exp` / `ext` 行、ABI 5 拒绝 ABI 2 旧库、`--lib` 导入全局、`--gc` 保留 `export` 全局 |
| `test-attrs` | 编译器属性 `#align` / `#section`（规范 §24，`tests/tools/check-attrs.py`）：字段填充与 `fld` 偏移、类对齐 `calign` / 类大小、全局对齐与 `var` align、`--emit` 自定义节文本、`--obj` 节头 / 符号节 / 元数据、`--elf` / `--shared` 自定义节、readonly 节 flags、GNU as 路径、`--gc`、属性与修饰符顺序组合、非法参数与不允许对象诊断 |
| `test-volatile` | `volatile` 类型限定（规范 §22，`tests/tools/check-volatile.py`）：易失全局 / 数组 / 指针 / 字段 / 局部读写计数与优化跳过、普通函数优化对照、ICF 跳过、`--lib` ABI 5 `volatile:` 限定导入、`--gc`、`--target windows` |
| `test-asm-func` | `#asm` 裸汇编函数（规范 §25，`tests/tools/check-asm-func.py`）：语法与修饰符顺序、运行期顶层函数 / 类方法（`--elf` 与 `--emit` 两路径）、`export` 经 C 链接运行、`--lib` 导出与消费、新指令编码与 GNU as 对拍、naked 无序言 / 尾声 / 清理帧、opt / ICF 保护、`--gc`、`--freestanding` 扫描、`--obj` / `--shared`、负例诊断与体内 Mortise 语句由汇编器报错；SSE packed 运行期（`movdqu` / `movdqa` / `paddd` / `pshufd` / `pinsrw` / `pxor` / `movups` / `addps`，xmm8..xmm15）、RIP 相对 + imm8 尾部夹具、`--obj` / `--shared` 库单元；AVX / AVX2 与 FMA3 运行期（`ymm`、`vpaddd` / `vaddps` / `vfmadd231ps`、`vzeroupper`；CPU 特性检测跳过）、AVX 库单元 `--obj` / `--shared` / `--emit` 与 `--target windows` PE 编译 |
| `test-asm-builtin` | `asm()` / `asmVoid()` 编译器内建与 `mortise.arch.x86_64`（规范 §26，`tests/tools/check-asm-builtin.py`）：import 形式与 0..6 参重载、`--elf` / `--emit+gcc` / `--obj` 运行期、多参数寄存器顺序与 `asmVoid` 指针写回、caller-saved 破坏后局部变量、每调用点独立合成符号与 opt / ICF 保护、`--gc`、`--freestanding` 扫描、`--lib` 消费 `asmfn` 元数据（.o / .so）、对象文件无 prologue、未写 `ret` 不追加、非字面量 / 超 6 参 / 类型不符诊断 |
| `test-inline-asm` | 内联汇编语句 `asm { ... }`（规范 §28，`tests/tools/check-inline-asm.py`）：上下文关键字与语句位置 / 空块、表达式位置与候选格式解析错误、`[name]` 局部与全局（`export` / 文件局部 / 命名空间 / `extern` 数据）、`this`、块内标签循环与块间隔离、破坏契约下局部值、`asm("...")` 消歧、`--elf` 与 `--emit+gcc` 两路径、opt / ICF 保护与普通函数对照、`--gc` / `--freestanding` / `--obj` / `--shared` / `--lib` / `--target windows`、未知 `[name]` / 未知指令 / 块内 Mortise 语句 / 重名标签诊断、SSE packed 内联 asm 运行期（`xmm8` / `xmm9`、`movdqu`、`paddd`）；AVX / AVX2 内联 asm 运行期（`ymm8`..`ymm10`、`vmovdqu` / `vpaddd` / `vzeroupper`，CPU 特性检测跳过） |
| `test-arch-defs` | x86_64 IDT / GDT / TSS 布局常量与纯函数助手（规范 §26.4，`tests/tools/check-arch-defs.py`）：尺寸 / 偏移 / 类型属性 / GDT access / flags、各助手字节布局（16 / 10 / 8 / 16 / 104 字节）、空指针与越界 IST / RSP 索引、`--elf` 与 `--emit+gcc` 两条路径、`--obj --freestanding` 的 `nm -u` 为空、`--gc` 保留 / 裁剪 |
| `test-freestanding` | freestanding 模式（`--freestanding`）：仅 `--obj` / `--emit` 的模式约束、纯导出单元 `nm -u` 为空且 `.mortise` 与库单元一致、`--emit` 库单元汇编形态、`new` / 拥有型局部与 `try/catch` 报错列出运行时符号且不写输出、`main` 报错（`tests/tools/check-freestanding.py`） |
| `test-gc` | **死代码消除**回归：每个码生夹具都用默认 `--elf`（死代码消除开启）编译并运行，退出码必须与 `.exit` 一致（472 个）；另断言**类方法级裁剪**——未使用的 private 方法/用户转换（含泛型特化实例）被删除、被调用者与接口覆写保留，`--no-gc` 下全部保留 |
| `test-opt` | **窥孔优化**回归（第 992 轮）：`tests/opt/*.mortise` 每个夹具在默认（优化开启）与 `--no-opt` 下构建运行，退出码都必须等于 `.exit`；再断言优化后指令数严格下降、无拥有型变量的块不发射清理帧与 handler、含 `try`/`throw` 的块保留清理帧 |
| `test-size` | **产物体积预算**（`tests/tools/check-size.py`）：hello ≤ 20 KB、`wordcount --stdlib` ≤ 40 KB、`grep` ≤ 50 KB、`jsoncfg` ≤ 80 KB（防止码生/标准库改动让产物意外膨胀） |
| `test-codegen-parity` | **两条路径指令级等价**（反汇编逐条比较；见 `tests/tools/check-codegen-parity.py`） |
| `test-multi` / `test-multi-sema` | 多文件合并编译回归（`tests/multi/*.files`，两条路径）/ 其语义负例 |
| `test-stdlib` | 标准库消费（`stdlib/mortise/**/*.mortise` 由 import 自动发现；标准库按层组织，`--stdlib` 指向 `stdlib/mortise`） |
| `test-stdlib-leaks` | 标准库夹具的 `--check-leaks` 体检：137 个夹具（该目标覆盖子集）逐个用 `--check-leaks` 编译/运行，退出码必须与 `.exit` 一致（泄漏 = 运行期 exit 140，门禁失败） |
| `test-leaks` | **语言级泄漏回归**（第 944 轮）：`tests/leaks/*.mortise` + `.exit`，每个夹具用 `--elf --check-leaks` 编译并运行，退出码必须等于 `.exit`（泄漏 = 运行期 exit 140）；覆盖拥有类数组字面量 / 按值遍历的异常与部分构造清理 |
| `test-examples` | `examples/*.mortise` 集成示例（**11 个**：wordcount：fs + os + io；grep：fs + strings；jsoncfg：fs + json；stats：fs + list + sort 统计整数；checksums：fs + hash 打印 CRC32/Adler32；tail：fs + strings + fmt + log 取最后 N 行；csv2json：csv + json 转对象数组；dirstat：fs.listDirSorted + path + buffer 输出目录清单；du：递归统计目录文件数与字节数（listDirSorted + path + 指针出参）；hexdump：十六进制转储（offset/hex/ascii）；ringbuffer：自定义容器 `iteration` 迭代协议；断言输出/命中退出码/缺参数退出码；构建用 `--stdlib`） |
| `test-stdlib-warnings` | 标准库自身零告警（`--check --warnings` 跑 `stdlib/mortise/**/*.mortise`，任何 `warning:` 即失败） |
| `test-bounds` | 数组越界检查（`--bounds-check`，两条路径） |
| `test-lib` | 库单元回归（`--obj` 出 ET_REL + `.mortise` 元数据段；两条路径链接后运行；含 **ET_EXEC 拒绝**：链接产物不得被当作库候选——显式 `--lib` 明确报错、目录索引跳过） |
| `test-lib-consume` | 库**消费侧**（`--lib` 读元数据；真正 Mortise 应用单元，两条路径 + 链接） |
| `test-lib-sema` | 库消费侧语义负例（缺成员 / 错命名空间 / override 签名与继承方法不一致） |
| `test-lib-robust` | 元数据读取健壮性（18 条断言：畸形/冲突对象、目录/FIFO/软链、头字段与 ABI 核对） |
| `test-lib-dep` | 依赖清单传递解析（应用只给上层库；缺依赖 / 重复导出两条负例） |
| `test-lib-giface` | 跨库泛型接口的元数据卫生（泛型类实现别库泛型接口时，特化骨架 `Collection$T` 不得进元数据；`impl` 行须指向泛型声明；库可被第三方加载） |
| `test-lib-shared` | `--shared` ET_DYN 产物形态（节集 / 导出符号 / 重定位 / 元数据与 `--obj` 逐行一致） |
| `test-lib-sysdir` | 库查找顺序（工程源码 → `--libdir` → `--syslibdir`）与规范路径 |
| `test-lib-source` | import 驱动的提供方自动发现（源码优先 / 源码较新 / 注解表） |
| `test-asm` | 汇编器直通夹具（`tests/asm/*.s` + `.exit`；有 `.err` 则断言必须拒绝） |
| `test-asm-parity` | 内置汇编器与 GNU as 的**判定一致**（`tests/asm/parity_cases.txt`） |
| `test-asm-encoding` | 内置汇编器与 GNU as 的**编码一致**（`tests/asm/encoding_cases.txt`：ET_REL `.text` 字节 + 重定位逐条比较、ET_EXEC 反汇编形态比较；`!` 标记已知分歧） |
| `test-determinism` | 同一命令行两次编译逐字节一致 + 换环境变量一致 + 输出无绝对路径/时间戳/指针 |
| `test-diagnostics` | 每条 `sema/parse/lex` 诊断都带 `line ≥1 col ≥0` |
| `test-docs` | `docs/*.md` 的示例块实测（两条路径，退出码必须一致） |
| `test-doc-sync` | 文档漂移检查（本节的 target 清单、CLI 选项、基线数字）+ 标准库 API 文档核对（`docs/tools/check-stdlib-api.mjs`：每个 `public class`/顶层函数必须出现在 docs/08，库文件与类名必须出现在 `stdlib/README.md`） | 另外校验 `src` 下的 `.c` / `.h` 文件头都有 `SPDX-License-Identifier: Apache-2.0`（`tests/tools/check-spdx.py`）。
| `test-size-types` | 尺寸类类型约定（规范 §3.2）：标准库**公开 API 的返回类型与 public/self 字段**中，名字属长度/容量/个数语义的必须是 `usize`（下标哨兵用 `ssize`）。`s32` 与 `usize` 可隐式互转 ⇒ 编译器不报错，故用这条门禁兜住「语义对但类型不精确」。**不查函数体内的局部变量**（不构成契约、噪音大）；位计数类（`popcount*`/`parity`）与三值比较（`compare`）列为例外 | `tests/tools/check-size-types.py` |
| `test-elf-contract` | 产物契约（docs/14 §1/P2）：`--elf` 的 ET_EXEC、入口指向 `_start`、两个 PT_LOAD、首个 PT_LOAD 虚拟地址 0x401000；`--obj` 的 ET_REL 与 `.rela.text` / `.mortise`；`--target windows --elf` 的 PE32+（machine 0x8664、subsystem 3、入口在 `.text`、`KERNEL32.dll` 导入 P2/P3 的 12 个函数）；`--obj` / `--shared` / `--emit` 在此目标下明确拒绝（退出码 2） | `tests/tools/elf-contract.py` |

不属 `make test` 的自检：`make test-fuzz`（变异 fuzz：确定性种子 `20240101`、
每文件 3 次变异、约 1.7k 次运行；工具 `tests/tools/fuzz-mutate.py`，其
参数 iters / seed / bin 调规模、strategy 选 mutations 类型（`bytes` / `tokens` / 两者交替，默认），bin 传 `build/mortisec-asan` 即用 ASan 构建；fuzz 报错时打印**缩减命令**，
用 `tests/tools/fuzz-reduce.py`（delta debugging：行级 + token 级最小化，保留
目标诊断/退出码）把失败输入削成最小回归用例）、`make check-asan`（ASan+UBSan 跑全部语料，输入数由语料决定、`make test-doc-sync` 按 glob 现场推导核对，含汇编器、库元数据与标准库夹具路径）、
`make check-fuzz`（变异扫描：源码深变异 + 库元数据 obj/shared，依赖 `check-asan`）、
`make check-coverage`（gcov 真实覆盖率，按 `make test` 的模式集 + JSON 工具模式（`--symbols-json`/`--refs-json`/`--tokens-json`/`--deps-json`/`--diagnostics-json`）与 `--warnings` 跑；不设阈值，`--dead <文件>` 列未覆盖行与函数分布）；Windows 侧复跑 `tests/tools/windows-p3-smoke.sh`（堆/时间/argv/环境与 `--heap-size` / `--check-leaks` 的宿主-对拍）与 `tests/tools/windows-p3-fixtures.sh`（463 个 PE 产物的退出码与 `.exit` 比对），两者需可达 VM。

一次调用最多 4096 个输入文件（`--stdlib` 追加的标准库文件也计入）。

命令行模式：`mortisec run <入口.mor> [-- 程序参数...]`（本机编译并立即执行，退出码透传；Linux 宿主；**自动追加随附标准库目录**，`mortise run examples/wordcount.mortise -- file` 直接可用）、`mortisec build <入口.mor>`（同样自动追加随附标准库；`--elf` 输出到文件时自动加可执行位）、`mortisec <file>`（token 流）、`--parse`（AST）、`--symbols-json`（声明级符号 JSON + `namespaces` 命名空间索引，LSP/工具用）、`--refs-json`（语义引用 JSON：位置/声明/静态类型 + calls 调用边，LSP 精确定义/类型定义/重命名/调用层级用）、`--refs-doc-only`（`--refs-json` 只导出第一个输入文件（当前文档）的引用，额外输入仅用于声明定位；LSP 用，payload 从 ~0.9 MB 降到几百字节）、`--tokens-json`（词法 token JSON，LSP semanticTokens 用）、`--deps-json`（依赖 JSON：输入/自动并入源码/库 path、unit、boundsCheck 与依赖，构建选项 `gc` / `stdlib`，元数据 `abi`，以及逐文件 `imports`（`file`/`path`/`kind`/`line`/`unit`/`member`，`unit` 为 `files` 下标），构建工具集成用）、`--diagnostics-json`（诊断 JSON：`{"format":"mortise-diagnostics/1","warningsAsErrors":<bool>,"diagnostics":[{file,line,col,severity,message}]}` 输出到 stdout，隐含 `--check`（只与 check 组合）、与 `-o` 及其它 JSON/产物模式互斥；编辑器/CI 集成用）、`--check`（语义检查）、
`--emit`（x86_64 汇编文本）、`--elf`（内置汇编器直接出可执行 ELF）、
`--obj`（出**可链接目标文件** ET_REL；无 `main` 的单元按库单元编译并附 `.mortise` 元数据段）、
`--freestanding`（仅配合 `--obj` / `--emit`：强制库单元码生，不发射运行时与 `_start`；`main` 与任何 `emit_runtime` 符号引用报错、退出码 2、列出符号且不写输出；`.mortise` 按库单元保留）、
`--shared`（出 **ET_DYN 共享对象**，规范 15.4.3 的 `.lib` 形态）、
`--lib <库对象|库名>`（读 `.mortise` 元数据作为外部声明表，规范 15.4 阶段 2；ET_REL 与 ET_DYN 都可读）、
`--libdir <目录>`（`--lib` 给出的是库名时按此查找：`<dir>/<名>[.o|.lib]`）、
`--syslibdir <目录>`（系统库目录，默认 `/sys/lib`，在 `--libdir` 之后查找）、`--stdlib <目录>`（把目录**及子目录**里全部 `*.mortise`（按完整路径排序）追加为输入；**迁移归一**（第 941 轮）：传旧根 `…/mortise/lang` 时自动改用父目录 `…/mortise` 并打 `warning: … pre-layering root …`——标准库源码随入口一起编译，省去手写 20+ 个文件；**递归**（第 905 轮，深度 ≤8、上限 512 文件）；**可执行单元默认开启死代码消除**，`wordcount` 实测 459 809 → 20 141 字节）、`--stdlib-exclude <文件>`（从 `--stdlib` 结果里排除该文件，可重复；编辑器用：缓冲区快照替代的原文件不收录；收录后同一批声明进单元两次 → `duplicate declaration of function 'println' in namespace 'io'`，第 906 轮）、
`--edition <整数>`（语言 edition，默认 `1`；`1` 与旧别名 `2026` 等价 edition `1`；新特性按 `since edition` 门控，源按 edition 选择语义，规范 §18；未识别的值报 `error: unknown edition '<值>' (supported: 1)` 并退出码 2）、`--version`（打印工具链标识：`mortisec 1.0.0` / `abi 5` / `edition 1` / `commit` / `target`，一行一个键值，构建工具按行解析）、`--target <host|tenon|windows>`（目标平台，默认 `host` = Linux 宿主语义：`_start` 读栈上 argc/argv/envp、退出用 `exit(60)`；`tenon` = Tenon 内核用户态：Tenon 的 ELF 加载器只设置 `rip`/`rsp`、**不构造 argc/argv**，故入口不读栈参数、退出走 `SYS_EXIT(28)`（`hlt` 在 ring3 会 #GP）、控制台输出走 `SYS_MORTISE_WRITE(11)`（NUL 结尾字符串），`sys::write`/`sys::read` 自动映射到 Tenon 编号；运行时致命路径（未捕获异常/双重释放/OOM/越界/空引用）同样按目标选编号。语言语义与产物主体不变，仅入口与错误路径的少量汇编不同；`windows` = PE32+ 可执行（仅 `--elf`：入口 `_start` 走 `ExitProcess`，控制台输出走 `GetStdHandle` + `WriteFile`，堆走 `VirtualAlloc`，墙钟走 `GetSystemTimePreciseAsFileTime`、单调钟走 `QueryPerformanceCounter`、睡眠走 `Sleep`、进程标识走 `GetCurrentProcessId`，`argv` 与环境变量走 `GetCommandLineW` / `GetEnvironmentStringsW` 转 UTF-8，导入表含 KERNEL32 的 12 个函数；固定基址、无 `.reloc`、无 `.pdata`；文件 IO / 线程 / 网络仍为 Linux 号；`--obj`/`--shared`/`--emit` 仍显式拒绝并退出码 2，分析/JSON 模式照常；docs/14 P2/P3a）、`--bounds-check`（数组下标越界检查，调试用、默认关闭；**静态定长数组用常量长度比较**，运行时长度堆数组读长度头）、`--gc`（死代码消除，**可执行单元默认开启**：删除从 `main` 不可达的**顶层函数**、**在其它输入文件里从未被提及的类/枚举/接口**，以及**可达类里从未被调用过的 private 方法/用户转换**与**从未读写的 private 字段（无初始值）**（含泛型声明类——特化实例由裁剪后的声明克隆）；库单元保留全部导出）、`--no-gc`（关闭死代码消除，保留全部函数/类/方法/字段）、`--no-opt`（关闭**汇编文本层的窥孔优化（P2）**；默认开启。优化器在 ICF 之后运行：复制传播、存储→装载转发、死定义删除、push/pop 折叠、不可达指令与跳转到下一条标签的 `jmp` 删除，以及**无异常可抛的块不压运行时清理帧**；不跨基本块搬动指令、不改导出符号与 `.mortise` 段、`-g` 时自动跳过）、`--no-icf`（关闭**汇编文本层的函数体去重（ICF，P1）**；程序单元默认开启，`-g` 时自动跳过。ICF 把「规范化后同形 + 引用目标同价」的函数体/方法体合并为一份实现、其余名字用同址多标签别名，不改变语义、不合并只有立即数不同的体）、`wordcount + 全部标准库` 实测 **547 013 → 28 444 字节（-94.8%）**、`--warnings`（语言警告：未使用变量/import/形参、未使用私有字段（含内部类的字段）/私有方法、未使用文件局部函数、未使用文件局部/private/self 类（含枚举、接口）、未使用枚举常量（private/self 枚举）、未使用泛型类型参数、枚举 switch 未覆盖全部常量（无 default）、不可达的 catch（前面的 catch 已覆盖该类型或 catch(...)）、重复 catch 类型、隐式窄化常量越界（初始化/赋值/返回/实参；值仍按取低位截断）、常量超出类型范围的比较恒真/恒假、自赋值、恒定条件、无副作用表达式语句、常量表达式算术溢出、非空 case 隐式贯穿（C 式贯穿语义下未写 break/return/throw）、内层声明遮蔽外层变量、重复 case 常量值/重复 default、不可达代码、非 void 函数缺 return；以下划线开头的局部变量/形参/泛型类型参数/枚举常量/私有成员/文件局部函数视为有意忽略；默认关闭、不影响退出码）、`--warnings-as-errors`（警告视为错误，隐含 `--warnings`，有警告则退出码 1）、`--prefer-source`（源码提供方优先于已安装 `.lib`，含库元数据 `unit` 行记录的构建源文件，用于重编库源码/新泛型实例）、`--heap-size <字节>`（运行时堆**硬上限**，可选；`0`/省略 = 不限制（由 OS 资源决定），显式范围 64KiB–1GiB）、`-g` / `--debug`（调试行号：`--elf`/`--obj`/`--shared` 产出 DWARF `.debug_line`/`.debug_info`/`.debug_abbrev`（obj 带 `.rela.debug_*` 地址重定位），gdb 可按源码行断点；`--emit` 输出 `.file`/`.loc` 交由 GNU as）、`-o/--output <路径>`（默认 stdout；`build`/`obj`/`shared` 子命令未给 `-o` 时默认写到输入文件旁边的 `<stem>.elf`/`.o`/`.so`，裸开关保持 stdout）、`-h/--help`。
完整清单以 `mortisec --help` 为准（`test-doc-sync` 会核对本节与源码里的选项一致）。

`tests/windows/`：Windows P3 冒烟夹具（堆 alloc/realloc/free、时间、argv、环境变量、`--heap-size` 上限、`--check-leaks`），由 `tests/tools/windows-p3-smoke.sh` 与 `tests/tools/windows-p3-fixtures.sh` 在 VM 上复跑。

`tests/fixtures/`：`window.mortise`（词法/解析覆盖示例）、`tokens.mortise`（词法全覆盖）、
`spec.mortise`（语法核心覆盖：泛型/接口类/抽象类/枚举类/implements+override/控制流/异常/注解声明）、
`lib.mortise`（`library namespace` 声明 + 接口类 + 类 + 函数）。
`tests/sema/`：语义回归（合法程序 + 类型错误 + 所有权/借用 + 注解展开 + 泛型）。
`tests/codegen/`：代码生成回归（`.mortise` + `.exit` 期望退出码），同一批夹具
既跑 `test-codegen`（外部 gcc/ld 托管路径）也跑 `test-codegen-elf`（内置汇编器直接生成 ELF），
两条路径退出码一致。
其余夹具目录（`test-doc-sync` 会核对本段是否覆盖 `tests/` 下的每个目录）：
`tests/asm/`（汇编器直通 `.s` + `.exit`，`.err` 为必须拒绝的负例）、
`tests/bounds/`（`--bounds-check`）、`tests/multi/`（`*.files` 多文件组）、
`tests/stdlib/`（标准库消费）、`tests/leaks/`（语言级泄漏回归：`--elf --check-leaks` 运行、泄漏 exit 140）、`tests/lib/`（库对象/元数据/消费侧/畸形对象 `craft_meta.py`）、
`tests/tools/`（常驻检查脚本：文档同步、诊断质量、可复现性、汇编器与码生一致性；并发长压力 `mt_stress.sh`）、
`tests/fuzz/`（变异扫描：源码 `mutate.py`、元数据 `mutate_lib.py`）、
`tests/known-issues/`（已知问题的最小复现，不参与 `make test`）、
`tests/contract/`（编译契约最小样例）。

## 待做与已知限制

- **未实现**（需外部输入或规范决策）：**常量池**（规范 §15.4.4 列出的子表；当前字符串字面量在 `.rodata`，
  元数据无独立常量池）、**包版本钉定**
  （规范 §15.4.6：由安装元数据 / 工具链携带，不属于语言语法）、**泛型特化内存复用**（当前每个实例各生成
  一份方法与布局）。`.lib` 的**运行期动态绑定**（`.dynamic` / `DT_*` / PLT/GOT）由 Tenon loader 负责，
  不在本仓库。
- **线程 / 同步的限制（第 947–1027 轮）**：`ThreadSafe` 是**标记接口 + raw 入口边界检查**（第 949 轮），**不是**完整的跨线程所有权/数据竞争检查；`Mutex`（第 1021 轮起）是三态 futex 阻塞锁（无公平性/重入/优先级继承），`Condvar`（第 950/1022 轮）支持 `waitFor(g, ms)` 超时且允许伪唤醒、需正确谓词循环，futex raw 只有 `WAIT`/`WAKE`；原子包装只有**顺序一致**语义（无 `Acquire`/`Release`/`Relaxed` 参数）、`MutexGuard.valuePtr()` 是 `T*` 指针 API（泛型 `T&` 返回暂不稳定）；栈溢出由 guard page 兜底为 SIGSEGV（第 951 轮起栈大小可由 `Thread(task, stackSize)` / raw 第三实参指定，≥16 KiB、页对齐，但仍不可捕获）；手工 raw `sys::spawnThreadArg` 调用需自行配对 `joinThreadArg`；库单元异常/清理帧链仍走全局别名（仅主线程安全）；并发 `print` 的输出缓冲无锁；每线程小对象缓存上限 64 块、线程 join 时归还全局尺寸链；默认线程栈不缓存；并发压力回归为 `tests/stdlib/thread_race`，手动长压力为 `tests/tools/mt_stress.sh`。
- **重载的范围外项（第 942/946 轮）**：**顶层函数重载**自第 946 轮起支持（同作用域名+同签名仍是重复声明；`main` 不可重载）；
  **仅返回类型不同**、**`final T&` 与 `T&`** 视为同一签名（重复声明报错）；**枚举构造器**不可重载
  （枚举至多一个构造器，关联数据常量按它校验）；**泛型函数/方法**按实现扩展支持（调用点推断 + 按需单态化；接口/抽象方法与类型参数做实参拒绝）；**泛型类的泛型方法**同样支持（接收者须已具体化，类参数取接收者、方法参数取调用点；未具体化接收者与参数同名各报单条诊断）。
  **LSP 的签名级 UI** 未提供：`--symbols-json` / `--refs-json` 保持原名，同名重载各出现一条（按位置区分），
  签名不作为符号名的一部分暴露。**其它已知限制**（第 942 轮）：跨库「继承库类再绑定其泛型接口」受元数据
  `impl` 只记泛型声明的限制（既有）；多个可变参数候选的固定形参个数不同时可能报歧义（需显式转换）；
  多构造器类的字段初始化式在 `--warnings` 下可能重复报；`override` 的实现名与祖先方法同名同签名时
  同时接管祖先虚表槽（返回类型须与祖先一致）—— 见 `mortise-spec.md` §7.13、`docs/05` §5.4.1 与 §5.14、`docs/09` §2.2。
- **库未预编译的泛型实例**：库对外可用的实例 = 库自身用到的 ∪ 导出字段/签名里出现的 ∪ `instance X<Args>;`
  显式声明（规范 §9.3，`tests/lib/lib_instforce.mortise`）；不在其中的实参可把库源码作为输入、用
  `--prefer-source` 经元数据 `unit` 行回退重编源码（源码不在磁盘上则仍报错），或让库补 `instance`
  —— 单点编译的既定约束。
- **数组与所有权**：按规范第 10 章，数组是值、`T[]*` 才是手动管理的裸指针，因此
  **数组形参、从字段/元素取出的 `T[]` 都是借用视图**（不拥有、不释放）；只有 `new T[...]` / **数组字面量 `new T[]{...}`**（或从拥有者 move、
  由返回**新建堆数组**的调用接管，`own_arr_ret_own`）的数组块由变量释放。已实现：拥有数组 move 时块所有权随之转移（源失效，
  编译期报 `use of moved value`）、调用返回的**堆**运行时数组由调用方接管、禁止跨函数返回定长栈数组、
  禁止把堆数组临时量按值传给数组形参（`tests/codegen/own_arr_*`、`tests/sema/arr_*`）。
  自动释放覆盖：`new` / move 局部变量、**拥有类字段与数组字段**（按字段掩码逐字段释放，`own_field`）、
  数组元素、按值形参、函数返回值与 getter 返回的字段值（`own_call_ret_own`、`getter_moved_twice`）；
  **裸指针（`T*` / `memory::alloc`）不自动释放**，需显式 `memory::free`。
  仍未覆盖：数组形参/返回值本身不参与移动（视图语义），数组字段默认借用（由写入来源决定是否置拥有位）。
  第 944 轮起：数组字面量支持**拥有类元素**（元素移动/转换构造、数组释放时逐元素析构、异常安全）；
  `foreach (T x in move 数组)` 按值消费数组、临时数组自动按值消费，借用遍历仍不能 `move` 出元素（见 `mortise-spec.md` §11）。
- **异常**：`catch` 类型分派按「类（含基类链与 implements 接口）/ 基本类型（按 `__exc_kind` 标签区分
  有符号整型 / 无符号整型 / `f32` / `f64` / 指针·数组）/ `catch (...)` 通配」工作（规范第 12 章，
  `tests/codegen/exc_wildcard_float.mortise`）；**整型宽度不区分**（语言有隐式整数转换），浮点宽度区分；
  `catch` 子句按书写顺序匹配。
- **数值后端**：**已支持真正的 64 位整数**（`s64`/`u64`/`usize`/`ssize`）——字面量、算术、除法/取模、移位、比较、
  整数↔浮点转换、`switch`、数组下标、复合赋值与自增自减都按操作数宽度选择 32/64 位形式，并有 C 风格无符号语义。
  内置汇编器已支持 REX.W 与 r8–r15，gcc 托管与 `--elf` 两条路径行为一致。
  **裸指针算术已实现**（实现行为）：`p ± n` 按元素宽度缩放、`p - q` 为元素个数、`p[i]` 下标、
  指针比较与 `*(p + n)` 均可用（`fixed_array_decl_ptr_arith` / `ptr_index_cmp`）；
  **不支持指针复合赋值**（`p += n` 报可操作诊断「write 'p = p + n' (or use 'p[i]')」，`ptr_compound_assign`）。
  `char` 一律按无符号字节处理。
- **枚举**：`enum`（规范 7.4）已实现值常量（显式值 + 自动递增）、**关联数据常量**（`Error("msg")`，
  实参须为编译期字面量）、比较、隐式/显式转整型、`switch` 分派、作为形参/返回值、取地址作出参、
  **`extends` 父枚举的常量继承**（`Derived.A` 拿到父枚举 `Base` 发射的同一单例；子枚举不再合成重复的
  `__value` 字段）。**枚举常量单例的虚表槽已实现**：枚举可 `implements` 接口并 `override` 分派，
  经接口引用调用走对象自带虚表（`enum_implements`、跨库 `lib_iface_enum`）。
- **命名空间 / 包 / import（规范 4/5）已参与符号解析**：`package <路径>;` + `namespace <名>;` 是**按文件**的上下文
  （一个文件只属于一个 namespace），顶层函数与类记限定身份（pkg + ns + 文件）并按限定名发射符号
  （`package myapp; namespace math;` → `myapp$math$apply`；无 namespace 的声明是**文件局部**的）。
  解析顺序：**当前 namespace → import 列表 → 本文件的文件局部声明**；`ns::member` 限定访问要求该 namespace
  对本文件可见（自身 namespace 或被 import 引入）。
  `import` 四级形式：`import pkg.ns;`（引入命名空间，成员需 `ns::m` 限定）、`import pkg.ns::m;`（引入单个成员）、
  `import pkg.ns::*;`（引入全部成员）、`import pkg.**;`（引入该包前缀下所有命名空间及其成员；重名报错）；
  点分形式 `import pkg.ns.C;` 末段不是命名空间时按「导入成员」处理（规范 4.2 的 `import ...Widget;`）。
  访问修饰符生效（`public` / 无修饰符=同 package / `private`=同 namespace / `self`=同文件），
  **顶层声明与类成员共用同一张表**（成员级：字段/方法/构造器，规范 6.2；接口方法与 `override` 隐式 public，
  跨 `.lib` 按元数据 `fld`/`mth` 行末段的 `<vis>` 判定）；
  支持限定类型名 `ns::Type`、限定构造 `ns::Type(args)`、限定枚举常量 `ns::Enum.Const`，
  以及限定形式的继承/实现/覆写 `extends ns::Base` / `implements ns::Iface` / `override ns::Iface::m`。
  **类的身份 = 限定符号名**：不同 namespace 的同名类/接口可共存（`nsclass`，含同名接口与接口赋值）；
  **泛型实例键同样按类身份**（`ns_generic_dup_name`、跨库 `app_xname`）；**文件局部类**的符号名带文件词干前缀
  且不导出（`nsclass_fl`）。
  回归：`tests/multi/ns*.mortise`（同名共存 / 四级 import / 共用 namespace / `.**` 前缀 / 签名不同的同名函数 /
  限定名继承实现 `nsqual` / 同名类共存 `nsclass`）、`tests/multi/ns*.sema`（未 import、文件局部、private/self、
  歧义、import 不可解析的报错）、`tests/codegen/ns_features.mortise`（命名空间里的
  ctor/dtor/方法/虚表/implements/枚举单例/异常分派/泛型/转换/@Getter）。
- **限定路径（命名空间）**：`ns::name` 与**多段** `pkg.ns::name` / `a.b::f` 都支持（第 554 轮）：
  表达式（函数/枚举常量访问）、类型名、`extends` / `implements` / `override a.b.c::I::m` 均可；
  解析时按最后一个 `.` 拆成 package + namespace，且该 namespace 仍需对本文件可见（自身 namespace 或 import 覆盖）。
  回归 `tests/multi/nsdeep.files`（含限定基类的 ctor super / 继承字段 / 接口 + rename override / 枚举常量）。
  其余身份相关问题均已实现（见上一段与 `ns_generic_dup_name` / `app_xname` / `app_xparent`）。
- **库（规范 15.4）**：**阶段 1**（`--obj` 产出 ET_REL + `.mortise` 元数据）、**阶段 2**
  （`--lib` / `--libdir` / `--syslibdir` 消费元数据 + 源码优先自动并入 + 跨 `.lib` 继承 / 实现接口 / 注解 /
  枚举 / 依赖传递 / 泛型实例复用）、**阶段 3**（`--shared` 产出 ET_DYN）均已实现（`make test-lib*`）。
  剩余：**运行期动态绑定**不在本仓库（Tenon loader）；**包版本钉定**未实现。**含枚举关联数据常量的库单元**已支持
  （第 569 轮：库发射唯一 `eninit` 初始化函数 + 元数据 `eninit` 行，应用入口调用；`test-cli` 覆盖）。
  库声明只有 `library namespace <名>;` 一种形式（同 namespace 的所有文件必须统一为 library）。
- **复制类型（`copy class`，规范 10.4）**：按值拷贝（形参/返回含），字段按成员**逐位浅拷贝**、无析构，
  不得含拥有类 / 数组字段；存入字段/元素的对象块由容器释放（`copy_class_field_own` / `copy_class_elem_loop`）。
- **其他语法**：`do { } while (c);` 未解析（规范控制流表亦未列入）；`byte` / `dword` / `qword` 不被 sema 识别
  （parser 保留这些类型名以便报一条明确的「未知类型」）；通过引用给**基础类型**赋值未支持
  （`s32& r; r = 1;` 报可操作诊断，替代写法 `T*` + `*p = v`）；**多维数组**（`s32[][]` / `new s32[2][3]`）
  明确报错（尚未实现）；数组越界默认不做检查（`--bounds-check` 开启运行期检查，越界退出码 134）。
- **已知例外**：`@Getter` 对非复制类字段生成**按值 getter**（= 取走字段，二次调用报
  `use of moved value`，`getter_moved_twice`）；只读访问需手写 `T& getX(){ return &this.x; }`。
- **ELF 后端**：可执行 ELF、ET_REL 目标文件（`.o`）、ET_DYN 共享对象（`.lib`）三种产物均支持；
  内置汇编器（`--elf`）与 GNU as 托管（`--emit`）两条路径要求指令级等价（`test-codegen-parity`），
  汇编器与 GNU as 的判定一致性由 `test-asm-parity` 锁定。

## 许可证

本项目以 **Apache License 2.0** 授权：全文见仓库根 [LICENSE](../LICENSE)，归属声明见 [NOTICE](../NOTICE)。
编译器源码（`src/*.c` / `src/*.h`，20 个文件）与扩展源码（`vscode-mortise/src`、`vscode-mortise/tools`，
33 个文件）的文件头均带 `SPDX-License-Identifier: Apache-2.0` 短标识；两处分别由
`tests/tools/check-spdx.py`（随 `make test-doc-sync` 执行）与 `vscode-mortise/tools/check-package.mjs` 校验。
