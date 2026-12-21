# Mortise 编译器（mortisec）

用 C 实现 Mortise 语言的编译器，目标后端为 Tenon（x86_64）ELF。

## 项目结构

- `src/token.h` / `src/lexer.c` / `src/parser.c` / `src/ast.h` / `src/ast.c`：词法分析、递归下降语法分析与 AST
- `src/sema.h` / `src/sema.c`：语义与类型检查、所有权/借用检查、注解展开、泛型实例化
- `src/codegen.h` / `src/codegen.c`：x86_64 Intel 语法汇编生成、异常与清理帧、虚表、所有权释放
- `src/elf.h` / `src/elf.c`：内置 x86_64 汇编器与 ELF/PE 产物写入
- `src/icf.c` / `src/opt.c`：函数体去重与汇编文本层优化
- `src/lib.c`：`.mortise` 元数据读写与库消费
- `src/main.c`：CLI、编译流程与 GC 裁剪
- `selfhost/`：自持原型（阶段 A/B/C）：`lexer.mortise` / `parser.mortise` / `symbols.mortise` / `sema.mortise` / `codegen.mortise` / `elf.mortise` / `libmeta.mortise` / `icf.mortise` / `opt.mortise`
- 文档：语言规范 `../mortise-spec.md`；设计与实现说明 `../docs/`；自持路线图 `../docs/13-自持编译路线图.md`；标准库索引 `../stdlib/README.md`

## 设计决策

- **`**` 的二义性**：`char**`（指针的指针，如 `s32 main(char** args)`）与
  `import pkg.**`（全 namespace 通配）都含 `**`。lexer 把 `*` 逐个发出（`OP_STAR`），
  由 parser 按上下文组合：`. **` 为通配，类型后缀为指针。

- **关键字 `annotation` 与包名 `mortise.util.annotation`**：用户已确认采用方案 A——
  点分导入路径的包/namespace 段允许出现关键字（`path_seg_ok` 放行关键字）。

- **成员 `self` 的两种用法**：既可作访问修饰符（`self s32 x;`）也可作实例成员标记
  （`final self f64 k`，位于 `final` 之后、类型之前），parser 在类型前跳过多余 `self`。

- **上下文关键字**：`static` / `from` / `transform` / `move` / `iteration` / `require`（+ 既有 `finally` / `in`）**不进保留字表**，lexer 按标识符切；parser 在语法形态明确的固定位置按文本识别（类成员起始处的 `transform <类型> {` / `from <类型> <变量> {`；类 / 接口成员起始处的 `iteration <元素类型> { ... }` 或接口纯声明 `iteration <元素类型>;`、`override iteration ...`；`foreach (T x in move <place>)`），形态不符时回滚按普通成员/表达式解析。`require` 只在泛型声明的类型参数表（`<T require A & B, E require D>`）里按文本识别；其余位置可作变量/字段/方法/类名。`from` 曾短暂改名 `convert`，已回退为 `from`（旧 `convert` 写法不再接受）；旧 `extends` 约束改为迁移错误。保留字 45 个（`export` / `extern` / `global` / `readonly` / `volatile` 等；上下文关键字不计入）。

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

- **freestanding 模式（`--freestanding`）**：仅允许与 `--obj` / `--emit` 组合，`--elf` / `--shared` / `--check` 等模式与裸开关为用法错误、退出码 2；强制库单元码生（不发射运行时与 `_start`，不走应用单元 GC 与文本层优化），定义 `main` 报错并提示入口由 `export` + 链接器 `-e` 指定；生成后复用 `dep runtime` 的引用扫描（`emit_runtime` 定义的符号集合，`__alloc` / `__free` / `__cleanup_top` / `__throw_clean` 等），引用任一运行时符号时报错、退出码 2、列出被引用符号且不写输出文件；无引用时正常产出，`.mortise` 元数据保持库单元行为（不额外删节）


## 构建与测试

```bash
make              # 生成 build/mortisec（gcc -Wall -Wextra 等，零警告）
make test         # 全部回归（下表 + 文档同步 + 两条路径指令级等价）
make test-selfhost # 自持原型统一回归（不属 make test；全量 22 项 / --quick 21 项；SELFHOST_ARGS=--quick 跳过 stdlib 全量）
make test-selfhost-stdlib-warnings # 自持 sema 的 --stdlib / --stdlib-exclude 对拍（不属 make test；65 文件 + 组合 + 负例）
```

`make test` 当前 2696 PASS / 52 SKIP / 0 FAIL
`make test` 的成员（与依赖顺序无关；新增 target 时同步本节，`test-doc-sync` 会核对）：

| target | 内容 |
| --- | --- |
| `test-lex` / `test-parse` | 词法 / 语法（AST）回归（`tests/fixtures/*.expected`、`*.ast`） |
| `test-cli` | 构建工具 CLI（`mortise build|check|emit|obj|shared|run`，规范 15.2；子命令须在首位、`-o` 无模式报错、`run`/`build` 在仓库布局下**自动追加随附标准库**、`run` 退出码/程序参数透传、`--stdlib` 显式追加、子命令二进制模式未给 `-o` 时默认输出 `<stem>.elf/.o/.so`、`--gc` 删除不可达顶层函数、`--nil-check` 空指针行号等）；**P0**：程序单元不发射泛型非特化骨架、特化实例照常，库单元仍导出骨架（元数据/ABI 不变）；**ICF**：同形函数体合并（行数下降）、只有立即数不同的体不合并、`-g` 下跳过；**字段级 gc**：未读写的 private 字段从布局删除、带初始值的字段保留；**堆数组返回值所有权**：方法返回/ `null 或堆数组`/ 调用结果直接作实参都在 `--check-leaks` 下 0 泄漏 |
| `test-sema` | 语义/类型检查回归（`tests/sema/*.mortise` + `.sema` 逐字比对） |
| `test-own-array-field` | 数组写进字段的所有权移交（`tests/tools/check-own-array-field.py`）：移交后读源变量报 `use of moved value`、先取长度再移交通过、数组形参写进字段是借用视图、正例 `--elf` 运行退出码 0 |
| `test-codegen` | 码生回归（`--emit` → gcc/ld 托管 ELF → 运行比对退出码） |
| `test-codegen-elf` | `--elf` 内置汇编器直接出 ELF 回归（不依赖 gcc/ld） |
| `test-export-extern` | `export` / `extern`（规范 §19）：诊断、`--obj` 简单符号、C/汇编链接、`--lib` 元数据消费与 GC 根（`tests/tools/check-export-extern.py`）；纯算术导出函数省略清理帧、有清理需求对照保留、`dep runtime` 条件化、嵌套块按直接拥有变量决定清理帧/拥有型局部异常回绕析构、纯 while/for/switch 省略循环快照、循环块拥有型局部 break 跨块析构、`examples/kernel-min` 经 gcc/ld 重新链接 |
| `test-globals` | 全局数据 / `readonly` / 指针整数互转 / ABI 5 元数据（规范 §20–§23，`tests/tools/check-globals.py`）：标量读写与常量初值、`.data` / `.bss` / `.rodata` 段、字符串全局长度、数组长度头与 `arrLen`、`copy class` 零初始化、`final` / `readonly` 写入诊断、可变→只读传参、整数↔指针转换、`export` 数据经 C / 汇编链接运行、`extern` 数据与数组约定、`var` / `exp` / `ext` 行、ABI 5 拒绝 ABI 2 旧库、`--lib` 导入全局、`--gc` 保留 `export` 全局 |
| `test-attrs` | 编译器属性 `#align` / `#section`（规范 §24，`tests/tools/check-attrs.py`）：字段填充与 `fld` 偏移、类对齐 `calign` / 类大小、全局对齐与 `var` align、`--emit` 自定义节文本、`--obj` 节头 / 符号节 / 元数据、`--elf` / `--shared` 自定义节、readonly 节 flags、GNU as 路径、`--gc`、属性与修饰符顺序组合、非法参数与不允许对象诊断 |
| `test-volatile` | `volatile` 类型限定（规范 §22，`tests/tools/check-volatile.py`）：易失全局 / 数组 / 指针 / 字段 / 局部读写计数与优化跳过、普通函数优化对照、ICF 跳过、`--lib` ABI 5 `volatile:` 限定导入、`--gc`、`--target windows` |
| `test-static` | 类内部静态方法（规范 §7.14 / §15.4.4，`tests/tools/check-static.py`、`tests/static/`，56 断言）：`static` 上下文关键字与回退（类型名 / 字段名 / 方法名 / 函数名 / 变量名）、允许 / 拒绝矩阵（interface / enum / 字段 / 构造器 / 析构器 / 转换 / 迭代 / override / final / abstract / 泛型类 / 泛型静态方法 / 静态与实例同名 / `#section`）、`this` / `super` / 裸实例成员 / 裸静态调用诊断、`C.m()` / `ns::C.m()` / `ns.C.m()` / `C::m()` / `ns::C::m()` 与继承提示、`obj.m()` 静态提示、`C.v` / `C.m` 作值提示；运行期（无实例、重载、f64、7 参数溢出、变参、静态调静态 / 顶层 / global、同类私有实例成员经对象、递归、拥有类返回、`#asm` 静态三种修饰符顺序、类型名遮蔽）、`--emit+gcc` 与 `--elf` 两路径；`--obj` / `--shared` 的 `smth` 行与 ABI 5、`nm` 全局符号、`--lib` 跨库调用运行 / 重载 / 可见性、`--emit --lib` 调用符号；`--gc` 保留未实例化类的声明类与静态方法、裁剪未使用 private 静态 / `--warnings`；`--target windows --elf` PE32+ |
| `test-asm-func` | `#asm` 裸汇编函数（规范 §25，`tests/tools/check-asm-func.py`）：语法与修饰符顺序、运行期顶层函数 / 类方法（`--elf` 与 `--emit` 两路径）、`export` 经 C 链接运行、`--lib` 导出与消费、新指令编码与 GNU as 对拍、naked 无序言 / 尾声 / 清理帧、opt / ICF 保护、`--gc`、`--freestanding` 扫描、`--obj` / `--shared`、负例诊断与体内 Mortise 语句由汇编器报错；SSE packed 运行期（`movdqu` / `movdqa` / `paddd` / `pshufd` / `pinsrw` / `pxor` / `movups` / `addps`，xmm8..xmm15）、RIP 相对 + imm8 尾部夹具、`--obj` / `--shared` 库单元；AVX / AVX2 与 FMA3 运行期（`ymm`、`vpaddd` / `vaddps` / `vfmadd231ps`、`vzeroupper`；CPU 特性检测跳过）、AVX 库单元 `--obj` / `--shared` / `--emit` 与 `--target windows` PE 编译 |
| `test-asm-builtin` | `asm()` / `asmVoid()` 编译器内建与 `mortise.arch.x86_64`（规范 §26，`tests/tools/check-asm-builtin.py`）：import 形式与 0..6 参重载、`--elf` / `--emit+gcc` / `--obj` 运行期、多参数寄存器顺序与 `asmVoid` 指针写回、caller-saved 破坏后局部变量、每调用点独立合成符号与 opt / ICF 保护、`--gc`、`--freestanding` 扫描、`--lib` 消费 `asmfn` 元数据（.o / .so）、对象文件无 prologue、未写 `ret` 不追加、非字面量 / 超 6 参 / 类型不符诊断 |
| `test-inline-asm` | 内联汇编语句 `asm { ... }`（规范 §28，`tests/tools/check-inline-asm.py`）：上下文关键字与语句位置 / 空块、表达式位置与候选格式解析错误、`[name]` 局部与全局（`export` / 文件局部 / 命名空间 / `extern` 数据）、`this`、块内标签循环与块间隔离、破坏契约下局部值、`asm("...")` 消歧、`--elf` 与 `--emit+gcc` 两路径、opt / ICF 保护与普通函数对照、`--gc` / `--freestanding` / `--obj` / `--shared` / `--lib` / `--target windows`、未知 `[name]` / 未知指令 / 块内 Mortise 语句 / 重名标签诊断、SSE packed 内联 asm 运行期（`xmm8` / `xmm9`、`movdqu`、`paddd`）；AVX / AVX2 内联 asm 运行期（`ymm8`..`ymm10`、`vmovdqu` / `vpaddd` / `vzeroupper`，CPU 特性检测跳过） |
| `test-arch-defs` | x86_64 IDT / GDT / TSS 布局常量与纯函数助手（规范 §26.4，`tests/tools/check-arch-defs.py`）：尺寸 / 偏移 / 类型属性 / GDT access / flags、各助手字节布局（16 / 10 / 8 / 16 / 104 字节）、空指针与越界 IST / RSP 索引、`--elf` 与 `--emit+gcc` 两条路径、`--obj --freestanding` 的 `nm -u` 为空、`--gc` 保留 / 裁剪 |
| `test-elf-weak` | `--obj` / `--shared --stdlib` 未定义符号绑定（`tests/tools/check-elf-weak.py`）：未声明 `.weak` 的外部符号全为 `STB_GLOBAL`，防止未初始化符号字段泄漏 `STB_WEAK` |
| `test-freestanding` | freestanding 模式（`--freestanding`）：仅 `--obj` / `--emit` 的模式约束、纯导出单元 `nm -u` 为空且 `.mortise` 与库单元一致、`--emit` 库单元汇编形态、`new` / 拥有型局部与 `try/catch` 报错列出运行时符号且不写输出、`main` 报错（`tests/tools/check-freestanding.py`） |
| `test-gc` | **死代码消除**回归：每个码生夹具都用默认 `--elf`（死代码消除开启）编译并运行，退出码必须与 `.exit` 一致（473 个）；另断言**类方法级裁剪**——未使用的 private 方法/用户转换（含泛型特化实例）被删除、被调用者与接口覆写保留，`--no-gc` 下全部保留 |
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
| `test-selfhost` | 自持原型统一回归（**不属 `make test`**）：`tests/tools/selfhost-all.sh` 构建 9 个原型后按序跑对拍门禁并输出逐项汇总；全量 22 项（tokens 1,295、parse / symbols 497、static 249、check 六模式各 1,241、libmeta 44、codegen 220、ELF 473、asm 4,918（差异 0；C 汇编夹具经 gcc 自动构建，缺 gcc 且选中 asm 时退出码 2）、PE 473（正例 473、负例 1；依赖 gdb，缺 gdb 且选中 pe 时退出码 2）、obj 73、shared 42、shared-stdlib 62、debug 588、ICF / opt / chain 675）；`--quick` 跳过 stdlib 全量（shared 62 不跑，ICF / opt / chain 取 codegen + opt 483 项，共 21 项；PE 与 asm 照跑）；`SELFHOST_ARGS=--quick` 透传参数；`--jobs N` / `--only LIST`（含 `--only pe` / `--only asm`）/ `--list`（22 项；codegen 220、asm 4,918、PE 473）/ `--help` 见脚本用法；退出码 0 全通过 / 1 失败或数量漂移 / 2 用法或环境错误；日志与逐项汇总在 `build/selfhost-all/`；16 核实测：全量 22 项通过 1,477.0 s（约 24.6 分钟）、`--quick` 388.5 s、`--only asm` 153.2 s、`--only pe` 158.4 s |
| `test-selfhost-stdlib-warnings` | 自持 sema 的 `--stdlib` / `--stdlib-exclude` 对拍（**不属 `make test`**）：`tests/tools/selfhost-stdlib-warnings.py --check --impl build/selfhost-sema`；65 个 stdlib `.mortise` 逐个（`--check --warnings --stdlib ../stdlib/mortise --stdlib-exclude <f> <f>`，期望 stdout `semantic check passed`、stderr 空、退出码 0）、整目录 / 旧根归一 / realpath 排除 / 显式输入去重 4 组合、目录树（点开头项 / 符号链接 / 非 `.mortise` 名跳过、深度 ≤8）、513 文件超限警告、`--stdlib` 缺参 / 不存在目录 / 空目录 / `--stdlib-exclude` 缺参 4 负例；`--impl` / `--compiler` / `--limit` / `--verbose`；退出码 0 全通过 / 1 差异或期望不符 / 2 用法或环境错误；16 核实测 75 / 75、154 s；`build/selfhost-sema` 缺失或过期时由目标先构建 |

自持原型（不属 `make test`）：统一入口 `make test-selfhost`（`bash tests/tools/selfhost-all.sh`，`SELFHOST_ARGS=--quick` 或 `--quick` 跳过 stdlib 全量）；全量 22 项（codegen 期望 220；asm 4,918 / 4,918、差异 0；PE 473 / 473、负例 1，依赖 gdb；asm 的 C 汇编夹具经 gcc 自动构建）、`--quick` 21 项（shared 62 不跑，ICF / opt / chain 取 483 项；PE 与 asm 照跑），16 核实测：全量 22 项通过 1,477.0 s（约 24.6 分钟）、`--quick` 21 项通过 / 1 跳过（shared-stdlib）388.5 s（约 6.5 分钟）、`--only asm` 通过（153.2 s，其中 asm 2.6 s）、`--only pe` 通过（158.4 s），逐项汇总与日志在 `build/selfhost-all/`；`selfhost/` 9 个原型用 C 版编译（`./build/mortisec --elf --stdlib ../stdlib/mortise selfhost/<名>.mortise -o build/selfhost-<名>`），对拍工具 `tests/tools/selfhost-*.py`（含 `selfhost-static-diff.py`、`selfhost-obj-diff.py`、`selfhost-shared-diff.py`、`selfhost-debug-diff.py`、`selfhost-pe-diff.py`、`selfhost-asm-diff.py`、`selfhost-selfcompile.py`、`selfhost-stdlib-warnings.py`）；自持 sema 的 `--stdlib` / `--stdlib-exclude` 对拍为独立目标 `make test-selfhost-stdlib-warnings`（65 文件 + 组合 / 目录树 / 超限 / 负例 = 75 / 75，实测 154 s，不属 `make test` 与统一入口）；阶段 A/B/C 实测：tokens 1,295 / 1,295、parse / symbols 497 / 497、static 249 / 249（83 文件 × tokens / parse / symbols 各 83）、check / diagnostics-json / warnings / warnings-as-errors / refs-json / refs-doc-only 六模式各 1,241 / 1,241（静态分组 43；跳过 0）、codegen 220 / 220（218 单文件 + 2 多文件；222 `.mortise` + 2 `.files`；原 192 个全过，新增 28 个：类元素数组、数组字面量、`foreach` 临时集合、place / 三元移出、临时接收者清理帧；含继承 / 接口 / 静态运行期、异常、析构器、字段初始化、数组与拥有清理）、汇编指令编码 4,918 / 4,918（差异 0；C / 自持表 360 / 360、助记符 640 / 640，25 个助记符补齐；已接入统一入口 asm 门禁）、ELF 473 / 473、PE 473 / 473（474 语料，正例 473、负例 1；`--default` 473 / 473；`--corpus windows` 3 / 3；oracle 汇编文本由 gdb 断点 `mc_pe_assemble` 捕获，C 版 `--target windows` 拒绝 `--emit`；Windows VM E19 复测 469 个可执行、468 一致、1 处已知不一致 `arr_elem_width_store`，`foreach_shapes` 36 / 36）、ET_REL 73 / 73（`--obj`；文件 / stdin 双路径，`--default` 也 73 / 73）、ET_DYN 42 / 42（stdlib 62 / 62；文件 / stdin 原始字节一致，无需 `--allow-oracle-weak-ub`）、DWARF 588 / 588（593 语料：exec 473、obj 73、shared 42；5 个 C 拒绝负例）、元数据 44 / 44、ICF 675 / 675、opt 28 / 28 个 pass 与全量 675 / 675、链式 675 / 675（codegen 473 / 473）；阶段 D 就绪度探针（不属统一入口）：`selfhost-selfcompile.py`，C 版 emit 9 / 9、自持 direct 0 / 9（首错全为 import）、特性 32 用例 C 32 / 32 / 自持一致 18 / 静默差异 3 / 失败 11、9 源缺口 import 18 / ref 3,473 / new[] 455 / sys:: 67 等，P0 为 import / 库解析、`sys::` 内建、`new T[n]` / 非 char / 类数组（引用 `T&` 已在 C1 落地，`--stdlib` / `--stdlib-exclude` 已在自持 sema 落地）（`--check` 预期退出码 1）；命令与结果见 `../docs/13-自持编译路线图.md` §3.0.1

自持语料（`git ls-files` + `wc -l`，仅跟踪文件）：全部 `.mortise` 1,678 文件 / 49,249 行（`compiler/tests` 1,598、`examples` 15、`stdlib/mortise` 65）；`--parse` 正例 1,646 / 负例 32；`tests/selfhost-codegen` 222 `.mortise` + 2 `.files`（218 单文件 + 2 多文件，220 个夹具）；`tests/static` 45 `.mortise` + 31 `.sema` + 7 `.exit`；`tests/fixtures` 13 `.mortise` + 13 `.ast` + 12 `.expected`；`tests/asm` 31 `.s` + `selfhost_cases.txt` 363 条。

不属 `make test` 的自检：`make test-fuzz`（变异 fuzz：确定性种子 `20240101`、
每文件 3 次变异、约 1.7k 次运行；工具 `tests/tools/fuzz-mutate.py`，其
参数 iters / seed / bin 调规模、strategy 选 mutations 类型（`bytes` / `tokens` / 两者交替，默认），bin 传 `build/mortisec-asan` 即用 ASan 构建；fuzz 报错时打印**缩减命令**，
用 `tests/tools/fuzz-reduce.py`（delta debugging：行级 + token 级最小化，保留
目标诊断/退出码）把失败输入削成最小回归用例）、`make check-asan`（ASan+UBSan 跑全部语料，输入数由语料决定、`make test-doc-sync` 按 glob 现场推导核对，含汇编器、库元数据与标准库夹具路径）、
`make check-fuzz`（变异扫描：源码深变异 + 库元数据 obj/shared，依赖 `check-asan`）、
`make check-coverage`（gcov 真实覆盖率，按 `make test` 的模式集 + JSON 工具模式（`--symbols-json`/`--refs-json`/`--tokens-json`/`--deps-json`/`--diagnostics-json`）与 `--warnings` 跑；不设阈值，`--dead <文件>` 列未覆盖行与函数分布）；Windows 侧复跑 `tests/tools/windows-p3-smoke.sh`（堆/时间/argv/环境与 `--heap-size` / `--check-leaks` 的宿主-对拍）与 `tests/tools/windows-p3-fixtures.sh`（当前 473 个码生夹具中 469 个可执行 PE 产物的退出码与 `.exit` 比对：排除 3 个线程夹具与 1 个自定义节夹具，VM 实跑 468 一致、1 处已知不一致 `arr_elem_width_store`，`foreach_shapes` 36 / 36），两者需可达 VM。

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
`tests/static/`：类内部静态方法回归（`sema/` 正负例 `.mortise` + `.sema`、`codegen/` 运行期 `.exit`、`lib/` 跨库库与消费方、`names/` 多文件命名空间限定、`gc_keep/`、`gc_prune`、`windows/`），由 `test-static` 驱动。
其余夹具目录（`test-doc-sync` 会核对本段是否覆盖 `tests/` 下的每个目录）：
`tests/asm/`（汇编器直通 `.s` + `.exit`，`.err` 为必须拒绝的负例；指令用例表 `encoding_cases.txt` 1,041 条、`parity_cases.txt` 44 条、`selfhost_cases.txt` 363 条）、
`tests/bounds/`（`--bounds-check`）、`tests/multi/`（`*.files` 多文件组）、
`tests/stdlib/`（标准库消费）、`tests/leaks/`（语言级泄漏回归：`--elf --check-leaks` 运行、泄漏 exit 140）、`tests/lib/`（库对象/元数据/消费侧/畸形对象 `craft_meta.py`）、
`tests/tools/`（常驻检查脚本：文档同步、诊断质量、可复现性、汇编器与码生一致性；自持对拍 `selfhost-*.py`（含阶段 D 就绪度探针 `selfhost-selfcompile.py`）；并发长压力 `mt_stress.sh`）、
`tests/selfhost-codegen/`（C1 码生子集：218 单文件 + 2 多文件，共 222 个 `.mortise`、2 个 `.files`；220 个夹具，原 192 个全过，新增 28 个：类元素数组、数组字面量、`foreach` 临时集合、place / 三元移出、临时接收者清理帧；含 `tests/static/codegen` 4 个静态运行期夹具拷贝）、`tests/libmeta/`（C3b 元数据覆盖库：2 个 `.mortise`）、
`tests/fuzz/`（变异扫描：源码 `mutate.py`、元数据 `mutate_lib.py`）、
`tests/known-issues/`（已知问题的最小复现，不参与 `make test`）、
`tests/contract/`（编译契约最小样例）。

## 许可证

本项目以 **Apache License 2.0** 授权：全文见仓库根 [LICENSE](../LICENSE)，归属声明见 [NOTICE](../NOTICE)。
编译器源码（`src/*.c` / `src/*.h`，23 个文件）与扩展源码（`vscode-mortise/src`、`vscode-mortise/tools`，
33 个文件）的文件头均带 `SPDX-License-Identifier: Apache-2.0` 短标识；两处分别由
`tests/tools/check-spdx.py`（随 `make test-doc-sync` 执行）与 `vscode-mortise/tools/check-package.mjs` 校验。
