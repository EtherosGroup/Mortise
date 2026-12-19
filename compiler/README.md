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

## 设计决策

- **`**` 的二义性**：`char**`（指针的指针，如 `s32 main(char** args)`）与
  `import pkg.**`（全 namespace 通配）都含 `**`。lexer 把 `*` 逐个发出（`OP_STAR`），
  由 parser 按上下文组合：`. **` 为通配，类型后缀为指针。

- **关键字 `annotation` 与包名 `mortise.util.annotation`**：用户已确认采用方案 A——
  点分导入路径的包/namespace 段允许出现关键字（`path_seg_ok` 放行关键字）。

- **成员 `self` 的两种用法**：既可作访问修饰符（`self s32 x;`）也可作实例成员标记
  （`final self f64 k`，位于 `final` 之后、类型之前），parser 在类型前跳过多余 `self`。

- **上下文关键字**：`from` / `transform` / `move` / `iteration` / `require`（+ 既有 `finally` / `in`）**不进保留字表**，lexer 按标识符切；parser 在语法形态明确的固定位置按文本识别（类成员起始处的 `transform <类型> {` / `from <类型> <变量> {`；类 / 接口成员起始处的 `iteration <元素类型> { ... }` 或接口纯声明 `iteration <元素类型>;`、`override iteration ...`；`foreach (T x in move <place>)`），形态不符时回滚按普通成员/表达式解析。`require` 只在泛型声明的类型参数表（`<T require A & B, E require D>`）里按文本识别；其余位置可作变量/字段/方法/类名。`from` 曾短暂改名 `convert`，已回退为 `from`（旧 `convert` 写法不再接受）；旧 `extends` 约束改为迁移错误。保留字 43 → **41**。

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
  库导出的接口引用（`Value& v = c;`）。**注解表（`ann`/`aparam`/`aext`）**已实现（**跨库父注解**也可解析：父注解来自依赖库元数据，消费方无需 import 它）：库导出的注解可被 import 后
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
make test         # 全部回归（下表 + 文档同步 + 两条路径指令级等价；当前 2626 PASS / 52 SKIP / 0 FAIL）
```
`make test` 的成员（与依赖顺序无关；新增 target 时同步本节，`test-doc-sync` 会核对）：

| target | 内容 |
| --- | --- |
| `test-lex` / `test-parse` | 词法 / 语法（AST）回归（`tests/fixtures/*.expected`、`*.ast`） |
| `test-cli` | 构建工具 CLI（`mortise build|check|emit|obj|shared|run`，规范 15.2；子命令须在首位、`-o` 无模式报错、`run`/`build` 在仓库布局下**自动追加随附标准库**、`run` 退出码/程序参数透传、`--stdlib` 显式追加、子命令二进制模式未给 `-o` 时默认输出 `<stem>.elf/.o/.so`、`--gc` 删除不可达顶层函数、`--nil-check` 空指针行号等）；**P0**：程序单元不发射泛型非特化骨架、特化实例照常，库单元仍导出骨架（元数据/ABI 不变）；**ICF**：同形函数体合并（行数下降）、只有立即数不同的体不合并、`-g` 下跳过；**字段级 gc**：未读写的 private 字段从布局删除、带初始值的字段保留；**堆数组返回值所有权**：方法返回/ `null 或堆数组`/ 调用结果直接作实参都在 `--check-leaks` 下 0 泄漏 |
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
| `test-opt` | **窥孔优化**回归：`tests/opt/*.mortise` 每个夹具在默认（优化开启）与 `--no-opt` 下构建运行，退出码都必须等于 `.exit`；再断言优化后指令数严格下降、无拥有型变量的块不发射清理帧与 handler、含 `try`/`throw` 的块保留清理帧 |
| `test-size` | **产物体积预算**（`tests/tools/check-size.py`）：hello ≤ 20 KB、`wordcount --stdlib` ≤ 40 KB、`grep` ≤ 50 KB、`jsoncfg` ≤ 80 KB（防止码生/标准库改动让产物意外膨胀） |
| `test-codegen-parity` | **两条路径指令级等价**（反汇编逐条比较；见 `tests/tools/check-codegen-parity.py`） |
| `test-multi` / `test-multi-sema` | 多文件合并编译回归（`tests/multi/*.files`，两条路径）/ 其语义负例 |
| `test-stdlib` | 标准库消费（`stdlib/mortise/**/*.mortise` 由 import 自动发现；标准库按层组织，`--stdlib` 指向 `stdlib/mortise`） |
| `test-stdlib-leaks` | 标准库夹具的 `--check-leaks` 体检：137 个夹具（该目标覆盖子集）逐个用 `--check-leaks` 编译/运行，退出码必须与 `.exit` 一致（泄漏 = 运行期 exit 140，门禁失败） |
| `test-leaks` | **语言级泄漏回归**：`tests/leaks/*.mortise` + `.exit`，每个夹具用 `--elf --check-leaks` 编译并运行，退出码必须等于 `.exit`（泄漏 = 运行期 exit 140）；覆盖拥有类数组字面量 / 按值遍历的异常与部分构造清理 |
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
`--syslibdir <目录>`（系统库目录，默认 `/sys/lib`，在 `--libdir` 之后查找）、`--stdlib <目录>`（把目录**及子目录**里全部 `*.mortise`（按完整路径排序）追加为输入；**迁移归一**：传旧根 `…/mortise/lang` 时自动改用父目录 `…/mortise` 并打 `warning: … pre-layering root …`——标准库源码随入口一起编译，省去手写 20+ 个文件；**递归**（深度 ≤8、上限 512 文件）；**可执行单元默认开启死代码消除**，`wordcount` 实测 459 809 → 20 141 字节）、`--stdlib-exclude <文件>`（从 `--stdlib` 结果里排除该文件，可重复；编辑器用：缓冲区快照替代的原文件不收录；收录后同一批声明进单元两次 → `duplicate declaration of function 'println' in namespace 'io'`）、
`--edition <整数>`（语言 edition，默认 `1`；`1` 与旧别名 `2026` 等价 edition `1`；新特性按 `since edition` 门控，源按 edition 选择语义，规范 §18；未识别的值报 `error: unknown edition '<值>' (supported: 1)` 并退出码 2）、`--version`（打印工具链标识：`mortisec 1.0.0` / `abi 5` / `edition 1` / `commit` / `target`，一行一个键值，构建工具按行解析）、`--target <host|tenon|windows>`（目标平台，默认 `host` = Linux 宿主语义：`_start` 读栈上 argc/argv/envp、退出用 `exit(60)`；`tenon` = Tenon 内核用户态：Tenon 的 ELF 加载器只设置 `rip`/`rsp`、**不构造 argc/argv**，故入口不读栈参数、退出走 `SYS_EXIT(28)`（`hlt` 在 ring3 会 #GP）、控制台输出走 `SYS_MORTISE_WRITE(11)`（NUL 结尾字符串），`sys::write`/`sys::read` 自动映射到 Tenon 编号；运行时致命路径（未捕获异常/双重释放/OOM/越界/空引用）同样按目标选编号。语言语义与产物主体不变，仅入口与错误路径的少量汇编不同；`windows` = PE32+ 可执行（仅 `--elf`：入口 `_start` 走 `ExitProcess`，控制台输出走 `GetStdHandle` + `WriteFile`，堆走 `VirtualAlloc`，墙钟走 `GetSystemTimePreciseAsFileTime`、单调钟走 `QueryPerformanceCounter`、睡眠走 `Sleep`、进程标识走 `GetCurrentProcessId`，`argv` 与环境变量走 `GetCommandLineW` / `GetEnvironmentStringsW` 转 UTF-8，导入表含 KERNEL32 的 12 个函数；固定基址、无 `.reloc`、无 `.pdata`；文件 IO / 线程 / 网络仍为 Linux 号；`--obj`/`--shared`/`--emit` 仍显式拒绝并退出码 2，分析/JSON 模式照常；docs/14 P2/P3a）、`--bounds-check`（数组下标越界检查，调试用、默认关闭；**静态定长数组用常量长度比较**，运行时长度堆数组读长度头）、`--gc`（死代码消除，**可执行单元默认开启**：按精确调用边删除从 `main`（及 `export` / `spawnThread` 根）不可达的**顶层函数**、**在其它输入文件里从未被提及的类/枚举/接口**，以及**可达类里从未被调用过的 private 方法/用户转换**、**未调用的带形参构造器**与**从未读写的字段（无初始值，public/private 均可，布局重算）**（含泛型声明类——特化实例由裁剪后的声明克隆）；库单元保留全部导出）、`--no-gc`（关闭死代码消除，保留全部函数/类/方法/字段）、`--no-opt`（关闭**汇编文本层的窥孔优化（P2）**；默认开启。优化器在 ICF 之后运行：复制传播（含 lea 与内存地址）、存储→装载转发、复制回写消除、死定义删除、直接调用实参收窄、64 位乘 1 强度削减、push/pop 折叠、不可达指令与跳转到下一条标签的 `jmp` 删除，以及**无异常可抛的块不压运行时清理帧**；不跨基本块搬动指令、不改导出符号与 `.mortise` 段、`-g` 时自动跳过）、`--no-icf`（关闭**汇编文本层的函数体去重（ICF，P1）**；程序单元默认开启，`-g` 时自动跳过。ICF 把「规范化后同形 + 引用目标同价」的函数体/方法体合并为一份实现、其余名字用同址多标签别名，不改变语义、不合并只有立即数不同的体）、`wordcount + 全部标准库` 实测 **547 013 → 28 444 字节（-94.8%）**、`--warnings`（语言警告：未使用变量/import/形参、未使用私有字段（含内部类的字段）/私有方法、未使用文件局部函数、未使用文件局部/private/self 类（含枚举、接口）、未使用枚举常量（private/self 枚举）、未使用泛型类型参数、枚举 switch 未覆盖全部常量（无 default）、不可达的 catch（前面的 catch 已覆盖该类型或 catch(...)）、重复 catch 类型、隐式窄化常量越界（初始化/赋值/返回/实参；值仍按取低位截断）、常量超出类型范围的比较恒真/恒假、自赋值、恒定条件、无副作用表达式语句、常量表达式算术溢出、非空 case 隐式贯穿（C 式贯穿语义下未写 break/return/throw）、内层声明遮蔽外层变量、重复 case 常量值/重复 default、不可达代码、非 void 函数缺 return；以下划线开头的局部变量/形参/泛型类型参数/枚举常量/私有成员/文件局部函数视为有意忽略；默认关闭、不影响退出码）、`--warnings-as-errors`（警告视为错误，隐含 `--warnings`，有警告则退出码 1）、`--prefer-source`（源码提供方优先于已安装 `.lib`，含库元数据 `unit` 行记录的构建源文件，用于重编库源码/新泛型实例）、`--heap-size <字节>`（运行时堆**硬上限**，可选；`0`/省略 = 不限制（由 OS 资源决定），显式范围 64KiB–1GiB）、`-g` / `--debug`（调试行号：`--elf`/`--obj`/`--shared` 产出 DWARF `.debug_line`/`.debug_info`/`.debug_abbrev`（obj 带 `.rela.debug_*` 地址重定位），gdb 可按源码行断点；`--emit` 输出 `.file`/`.loc` 交由 GNU as）、`-o/--output <路径>`（默认 stdout；`build`/`obj`/`shared` 子命令未给 `-o` 时默认写到输入文件旁边的 `<stem>.elf`/`.o`/`.so`，裸开关保持 stdout）、`-h/--help`。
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
- **线程 / 同步的限制**：`ThreadSafe` 是**标记接口 + raw 入口边界检查**，**不是**完整的跨线程所有权/数据竞争检查；`Mutex` 是三态 futex 阻塞锁（无公平性/重入/优先级继承），`Condvar` 支持 `waitFor(g, ms)` 超时且允许伪唤醒、需正确谓词循环，futex raw 只有 `WAIT`/`WAKE`；原子包装只有**顺序一致**语义（无 `Acquire`/`Release`/`Relaxed` 参数）、`MutexGuard.valuePtr()` 是 `T*` 指针 API（泛型 `T&` 返回暂不稳定）；栈溢出由 guard page 兜底为 SIGSEGV（栈大小可由 `Thread(task, stackSize)` / raw 第三实参指定，≥16 KiB、页对齐，但仍不可捕获）；手工 raw `sys::spawnThreadArg` 调用需自行配对 `joinThreadArg`；库单元异常/清理帧链仍走全局别名（仅主线程安全）；并发 `print` 的输出缓冲无锁；每线程小对象缓存上限 64 块、线程 join 时归还全局尺寸链；默认线程栈不缓存；并发压力回归为 `tests/stdlib/thread_race`，手动长压力为 `tests/tools/mt_stress.sh`。
- **重载的范围外项**：**顶层函数重载**支持（同作用域名+同签名仍是重复声明；`main` 不可重载）；
  **仅返回类型不同**、**`final T&` 与 `T&`** 视为同一签名（重复声明报错）；**枚举构造器**不可重载
  （枚举至多一个构造器，关联数据常量按它校验）；**泛型函数/方法**按实现扩展支持（调用点推断 + 按需单态化；接口/抽象方法与类型参数做实参拒绝）；**泛型类的泛型方法**同样支持（接收者须已具体化，类参数取接收者、方法参数取调用点；未具体化接收者与参数同名各报单条诊断）。
  **LSP 的签名级 UI** 未提供：`--symbols-json` / `--refs-json` 保持原名，同名重载各出现一条（按位置区分），
  签名不作为符号名的一部分暴露。**其它已知限制**：跨库「继承库类再绑定其泛型接口」受元数据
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
  起：数组字面量支持**拥有类元素**（元素移动/转换构造、数组释放时逐元素析构、异常安全）；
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
- **限定路径（命名空间）**：`ns::name` 与**多段** `pkg.ns::name` / `a.b::f` 都支持：
  表达式（函数/枚举常量访问）、类型名、`extends` / `implements` / `override a.b.c::I::m` 均可；
  解析时按最后一个 `.` 拆成 package + namespace，且该 namespace 仍需对本文件可见（自身 namespace 或 import 覆盖）。
  回归 `tests/multi/nsdeep.files`（含限定基类的 ctor super / 继承字段 / 接口 + rename override / 枚举常量）。
  其余身份相关问题均已实现（见上一段与 `ns_generic_dup_name` / `app_xname` / `app_xparent`）。
- **库（规范 15.4）**：**阶段 1**（`--obj` 产出 ET_REL + `.mortise` 元数据）、**阶段 2**
  （`--lib` / `--libdir` / `--syslibdir` 消费元数据 + 源码优先自动并入 + 跨 `.lib` 继承 / 实现接口 / 注解 /
  枚举 / 依赖传递 / 泛型实例复用）、**阶段 3**（`--shared` 产出 ET_DYN）均已实现（`make test-lib*`）。
  剩余：**运行期动态绑定**不在本仓库（Tenon loader）；**包版本钉定**未实现。**含枚举关联数据常量的库单元**已支持
  （库发射唯一 `eninit` 初始化函数 + 元数据 `eninit` 行，应用入口调用；`test-cli` 覆盖）。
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
