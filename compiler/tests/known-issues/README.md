# 复核缺陷复现（历史记录）

这里原本保存第 6 轮独立对抗性复核的 10 处缺陷最小复现。**全部已处理**：

| 编号 | 状态 |
| --- | --- |
| S1 调用方忽略寄存器溢出实参 | 已修（特性 154；根因是内置汇编器两处静默错码，特性 153）→ `tests/codegen/args_spill_*` |
| S2 实参 >32 静默截断 | 已修（特性 149）→ `tests/sema/too_many_args` |
| S3 `foreach` 裸数组字段 0 次 | 已修（特性 148）→ `tests/codegen/bare_array_field_foreach` |
| S4 `catch (...)` 泄漏拥有类异常 | 已修（特性 157）→ `tests/codegen/catch_all_owned` |
| S5 >8 catch 子句被丢弃 | 已修（特性 149/151）→ `tests/sema/too_many_catches`、`tests/codegen/catch_many_clauses` |
| S6 局部变量重赋值不释放旧值 | 已修（特性 155）→ `tests/codegen/own_local_reassign` |
| S7 拥有类自赋值丢 dtor + 泄漏 | 已修（特性 156）→ `tests/codegen/own_self_assign` |
| S8 经 `final T&` 调方法仍可改 | 已修（特性 158）→ `tests/sema/final_ref_method_mutate`、`tests/codegen/final_ref_method_read` |
| S9 CLI 误用静默退化 | 已修（特性 150）→ `make test-cli` |
| S10 混合有无符号比较口径 | 按 **C 语义**保留 + 决策锁定（特性 159）→ `tests/codegen/mixed_sign_cmp_csem` |

另有本轮自查发现的两处（均已修）：`catch` 同名隔离临时表越界（`make check-asan` 抓到，特性 152）、
内置汇编器 `enc_mem` 未掩 ModRM.reg 与 `push imm`（`make test-asm` 抓到，特性 153）。

复现文件已全部转入 `make test`，本目录只留这份记录。

## 新发现（2026-10-08 记录，2026-10-09 已修）

临时拥有对象的数组/类字段导航（`tb.get().buf[0]` 实测 239，期望 7）：
**已改为编译期拒绝** —— 报 `array|class field '<名>' of a temporary object would dangle
(the temporary is destroyed right after this read); bind it to a variable first`。
回归用例在 `tests/sema/temp_field_nav.mortise`（3 个形态）与 `tests/codegen/temp_field_bind.mortise`（先绑定 → 7）。
本目录此前的复现文件已删除（内容并入上述用例）。

## 新发现（2026-10-10 记录，**同日已修**）

**泛型类里的 `from` 转换：特化后仍调用泛型构造器 → 段错误**

最小复现（`--check` 通过，但生成的程序段错误）：

```mortise
class Box<T> {
    public T v;
    Box(T x) { this.v = x; }
    from s32 n { construct n; }
}
s32 main(char** args) { Box<s32> b = new Box<s32>(3); Box<s32> c = 7; return c.v; }
```

症状：`--elf` 与 `--emit`+gcc 两条路径都能生成可执行文件，运行到 `Box<s32> c = 7;`
这条转换时 **SIGSEGV（exit 139）**。

机制（查 `--emit` 输出）：`from` 转换函数按**泛型**类名发射（`Box___from`），
而它函数体里的 `construct n;` 仍调用**泛型**构造器 `Box_ctor`，未重写为特化构造器
`Box$s32_ctor` —— 即**泛型特化没有重写转换成员函数体里的调用**。
对照：不含 `from` 的泛型 `override` 正常（实测 exit 42）。

发现方式：做 `codegen.c` 未覆盖行时，按「`gen_program` 的第二个成员循环遍历
`g_specialized`（泛型实例化后的类）」构造用例 —— 覆盖驱动真找出了错码。

状态：**已修（特性 265）** → 回归用例 `tests/codegen/generic_from_conv.mortise`
（泛型类 + `override` + `from`，两条路径 exit 49）。
根因：`specialize_class` 的成员循环只处理 FIELD / METHOD / CONSTRUCTOR / DESTRUCTOR / OVERRIDE，
**把 `MCN_FROM` / `MCN_TRANSFORM` 静默丢弃** —— 特化类于是没有转换成员，
调用点回落到**泛型**类的转换函数，而它函数体里的 `construct` 仍调泛型构造器。
修法：循环补一支克隆转换成员（种类 / 可见性 / 名 / 类型 / 形参 / 体 / `from_var`），
类型与体仍走既有的 `clone_type` / `clone_list`。
验牙：撤销该支 → `generic_from_conv` 在两条路径都 SIGSEGV（exit 139）；恢复后 exit 49。

## 新发现（2026-10-10 记录，**同日已修**）

**泛型类的「泛型实例字段」上的方法调用：在表达式里被误判为非数值 → 合法代码被拒**

最小复现（`o.inner.get() + 1` 报 `binary operator requires numeric operands`）：

```mortise
class Box<T> { public T v; Box(T x) { this.v = x; } T get() { return this.v; } }
class Outer<T> { public Box<T> inner; Outer(Box<T> x) { this.inner = x; } }
s32 main(char** args) {
    Box<s32> c = new Box<s32>(5);
    Outer<s32> o = new Outer<s32>(c);
    return o.inner.get() + 1;        /* 误报：binary operator requires numeric operands */
}
```

关键对照（二分得到）：
- `s32 x = o.inner.get();` **通过** —— 类型在赋值语境下是对的
- `bb.v.get() + arr[0].get()` **通过**（嵌套泛型字段、泛型数组元素都正常）
- `bb.v.get() + o.inner.get()`、`o.inner.get() + arr[0].get()`、`o.inner.get() + 1`
  都**失败** —— 共同点是 `o.inner.get()`

结论：`Outer<T>.inner`（字段类型本身是泛型实例）上的方法调用，其**返回类型在表达式语境里
没有做类型参数替换**，于是被判成非数值。赋值语境却正常 → 是**表达式类型计算**里的缺口
（sema，非 codegen）。

发现方式：为 `codegen.c` 的 `mangle_type_into` 找触发形态时构造嵌套/数组泛型用例，
顺带撞上这条；二分三组组合即定位到唯一共同项。

状态：**已修（特性 267）** → 回归用例 `tests/codegen/generic_nested_types.mortise`
（完整表达式形态 `bb.v.get() + o.inner.get() + arr[0].get() - 10`，两条路径 exit 5）。

根因：`subst_type` 只做「参数名替换」与 `elem` 递归，**建新类型时丢掉 `generics`**，
且在 `MT_PRIMARY` 无匹配时**原样返回** —— 于是字段类型 `Box<T>` 的**实参表从未被替换**，
后续 `.get()` 的类型替换条件（`ot->generics &&`）虽成立，`gargs` 里仍是**参数名 T**
→ 替换出 `T` 本身 → 表达式语境判非数值。

修法：新增 `subst_generics` 替换实参表；`subst_type` 在 `MT_PRIMARY` 分支对「本身是泛型实例」
的类型**构造带实参表的新类型**（不再原样返回），并在 `elem` 分支同样带上替换后的实参表。

验牙：撤销 `MT_PRIMARY` 那一支 → `generic_nested_types` 在套件里 `FAIL(cg) … (emit)`；
恢复后双路径 exit 5，零警告，`src/sema.c` md5 `c0d0bec51b2c`；套件 830 PASS 无回归。

## 新发现（2026-10-10 记录，**同日已修**）

**浮点指针解引用读 `*p` 返回原始位模式，不是浮点值**

最小复现（三种形态都错，`--elf` 实测）：

```mortise
f64 get(f64* p) { return *p; }
s32 main(char** args) { f64 v = 2.5; return (s32)get(&v); }   /* 得 104，应为 2 */
```

对照（同一份代码里的**整型**版本是对的）：

```mortise
s32 deref(s32* p) { return *p; }
s32 main(char** args) { s32 v = 7; return deref(&v); }        /* 得 7 ✓ */
```

其它实测形态：局部 `f64* p = &v; (s32)(*p)` → **168**（应为 2）；
`f32* q = &w; f32 r = *q; (s32)r` → **128**（应为 1）；
而 `(s32)w`、`f32 r = w`、`(s32)v` 等**非解引用**形式全对。

机制：`gen_expr` 的裸指针解引用分支（`u->op == OP_STAR`）本有浮点分支
`if (elt && type_is_float(elt)) movss/movsd xmm0, [rax]`，但**该分支从未被走到**
（这也正解释了 `codegen.c` 的 4232/4233 两行为何一直是未覆盖行）——
即 `expr_type(指针)` 给出的 `elem` 没被判成浮点，于是落到整型路径读原始位模式。

影响：任何通过浮点指针读取的代码都会得到垃圾值；两条后端都受影响
（`--elf` 与 gcc 路径都能复现，且数值不同 —— 典型的错码而非崩溃）。

发现方式：为 `gen_expr` 的浮点族找到达条件时，按 3178-3181（`*p = v`）构造用例，
顺带撞到读侧；随后用「整型对照 + 局部/形参对照 + 非解引用对照」四步收敛。

状态：**已修（特性 274）** → 回归用例 `tests/codegen/float_ptr_deref.mortise`
（`f64*`/`f32*` 解引用 + 整型对照，两条路径 exit 12）。

根因（**修正本节的初判**）：`gen_expr` 的 OP_STAR 分支**正确** ——
插桩确认 `eltname=f64`、`isfloat=1`，汇编里也确有 `movsd xmm0, [rax]`。
真正的缺口在**宽度查询**：`expr_float_width` 的 `MCN_UNARY` 分支只处理 `-`/`+`，
`OP_STAR` 直接落到 `return 0` —— 于是 `(s32)(*p)` 认为操作数**不是浮点**，
走整数路径把**指针本身**当结果（168 = 栈地址低位）。汇编证据：
```
mov rax, [rbp-64]      ; p
movsd xmm0, [rax]      ; xmm0 = *p = 2.5   ← 取值正确
mov [rbp-72], rax      ; ✗ 存的是指针，而非转换 xmm0
```

修法：在 `expr_float_width` 的 `MCN_UNARY` 分支补 `OP_STAR`：按 `expr_type(operand)`
的 `elem` 返回 `float_type_width(elem)`，与 OP_STAR 的码生条件保持一致。

验牙：撤销该支 → `float_ptr_deref` 得 **95**（want 12）；恢复后双路径 exit 12、
零警告、`src/codegen.c` md5 `662e1e1195c9`。**同一修复还点亮了 4232/4233（浮点间接读）、
3108（f64 裸字段读）、3223（浮点减法）** —— 缺失的宽度识别此前掩盖了数条同族路径。

## 新发现（2026-10-10 记录，**未修 → 见下「已修」小节**）

**内置汇编器里 `imul` 的内存操作数形式编码错误（潜伏；仅手工汇编可触发）**

最小复现（`tests/asm` 的 harness 直接跑）：

```asm
    .intel_syntax noprefix
    .global _start
_start:
    mov ecx, 7
    imul eax, dword ptr [rbp - 8]     # 寄存器形式 imul eax, ecx 得 21 正确
    mov edi, eax                       # 内存形式：这里 SIGSEGV
    mov eax, 60
    syscall
```

实测对照（`build/asm/harness`）：

| 形式 | 结果 |
| --- | --- |
| `imul eax, ecx, 3`（寄存器） | **21** 正确 |
| `imul eax, dword ptr [rip + var]` | **0**（应为 7）——静默错 |
| `imul eax, dword ptr [rip + var], 3` | **SIGSEGV** |
| `imul eax, dword ptr [rbp - 8]` | **SIGSEGV**（与重定位无关，任何内存操作数都错） |
| `mov edi, dword ptr [rip + var]`（对照） | **7** 正确 |

结论：`elf.c` 的 `imul` 路径（`0x69`/`0x6B`/`0x0F AF` 一带，代码里 756-757 附近）
**没有按内存操作数写出 ModRM/SIB 与位移**，于是要么读到错处、要么跑飞。
**严重度：潜伏** —— `codegen.c` 发出的 `imul` 全是寄存器/立即数形式
（`imul rcx, rcx, 8`、`imul eax, eax, %d`、`imul %s, %s`），所以编译器自身的
产物不受影响；只有手工汇编会踩到。

发现方式：换前线做 `elf.c` 覆盖率时，按 `process_line_inner` 的暗行（其中
`unknown mov operands` 650、`unknown alu operands` 711、`0x69` 757 等）构造
asm 用例，撞上该分支后发现结果不对。

### 补充证据（2026-10-10，第 111 轮：插桩定位，尚未修）

在 2 操作数 `imul` 分支（`src/elf.c` 约 760 行）插桩打印解析结果：

```c
fprintf(stderr, "[DBG imul2] a.type=%d a.reg=%d a.size=%d | b.type=%d b.reg=%d b.size=%d\n", ...);
```

对 `imul eax, dword ptr [rsp + 4]` 实测：

```
[DBG imul2] a.type=0 a.reg=0 a.size=4 | b.type=3 b.reg=0 b.size=4 sym=
[DBG imul2] a.type=0 a.reg=0 a.size=4 | b.type=3 b.reg=0 b.size=4 sym=      ← 两遍扫描都走这条
```

结论：**操作数解析是对的**（`a` = eax 寄存器、`b.type` = 3 即内存、宽度都对），
且两个扫描遍**都**走这条 2 操作数路径 —— 所以问题不在解析、也不在分支选择，
应在**编码字的写出**（`0F AF` + `enc_rm(c, ab, a.reg, &b)` 对内存操作数的处理）
或**两遍的长度计算不一致**上。

后续排查方向：
- 直接读生成 ELF 的 `.text` **原始字节**对比 `mov eax, [rsp+4]`（正确）与
  `imul eax, [rsp+4]`（错），看 ModRM/SIB/位移差在哪 —— 本仓库 objdump 解不出
  该极简 ELF（无节表），要自己按字节读；
- 或查 `enc_rm` 在 `rm` 为内存时是否与 `emit_rex` 的 rm 参数一致。

### 更正（2026-10-10，第 112 轮：「任何内存操作数都错」的判断不成立）

按字节读生成 ELF 的 `.text` + 用**正确初始化**的寄存器重测后，事实是：

| 形式 | 结果 |
| --- | --- |
| `imul eax, ecx`（2 操作数，寄存器） | **正确**（eax=2, ecx=7 → 14；字节 `0f af c1`） |
| `imul eax, dword ptr [rip + var]`（2 操作数，内存） | **正确**（→ 14；字节 `0f af 44 24 04` 型编码） |
| `imul eax, ecx, 3`（3 操作数，寄存器） | **正确**（→ 21） |
| `imul eax, dword ptr [rip + var], 3`（**3 操作数，内存**） | **SIGSEGV** ← **唯一真正的问题形式** |

先前「任何内存操作数都错」的判断**不成立**，根因是测试用例的两处缺陷：
① 用 `[rbp - 8]` 而未先设 `rbp`（未初始化 → 段错误）；
② `imul eax, ecx` 为 `eax × ecx`，用例未给 `eax` 初值（eax=0 → 结果 0，「静默错」实为正确结果）。

更正后的结论：缺陷范围**只有** 3 操作数 + 内存 `src` 一处（`0x69`/`0x6B`
分支里 `enc_rm(c, ab, d.reg, &s2)` 对内存 `s2` 的处理）。可用形式已加回归：
`tests/asm/imul_forms.s`（2 操作数寄存器 + 内存，exit 98）。

### 已修（特性 290）

两处根因，都修了：

1. **3 操作数路径漏了 `strip_ptr`** —— 通用路径（约 574 行）在 `parse_oper` 之前会
   先剥掉 `dword ptr` 之类宽度前缀，`imul` 的三操作数分支没有这一步，于是
   `dword` 被当成**符号**解析（`is_rip=0`、`base=-1`），编成 `imul eax, [rdi], 3`
   （字节 `6b 07 03`）→ 读野地址。
2. **RIP 相对位移没算 disp32 之后的尾部** —— `emit_rel32_sym` 按 `t - (p + 4)` 算，
   即假设 disp32 是最后字段；3 操作数形式后面还有 **imm8（1 字节）** 或
   **imm32（4 字节）**，于是目标算偏、读到错处。

修法：给 `emit_rel32_sym` 加 `tail` 参数（其余调用点传 0），并用文件内静态
`g_rip_tail` 让 `imul` 的 `0x6B`/`0x69` 两个分支在 `enc_rm` 前后临时置位 1 / 4。

验牙：撤销 `g_rip_tail` 接线 → `tests/asm/imul_mem3.s` 得 **0**（want 52）；
恢复后两条路径都过。回归用例：`tests/asm/imul_mem3.s`（imm8 与 imm32 两个分支，
exit 52）与 `tests/asm/imul_forms.s`（2 操作数寄存器/内存，exit 98）。
修后 `src/elf.c` 覆盖率 94.1% → 94.2%（新增行被用例走到）。

## 新发现（2026-10-10 记录，**同日已修**，特性 292）

**两操作数 `imul` 的立即数形式被编成内存操作数（潜伏）**

最小复现：

```asm
    .intel_syntax noprefix
    .global _start
_start:
    mov eax, 3
    imul eax, 5            # Intel 写法：eax = eax * 5
    mov edi, eax
    mov eax, 60
    syscall
```

实测（修复前）：**SIGSEGV**。字节对照（`.text`）：

| 写法 | 修复前字节 | 说明 |
| --- | --- | --- |
| `imul eax, ecx` | `0f af c1` | **正确**（`imul r32, r/m32`） |
| `imul eax, 5` | `0f af 07` | **错**：`07` = mod00 reg000 rm111 → `imul eax, [rdi]`，立即数根本没编出来 |

根因：两操作数分支（`src/elf.c` 约 775 行）**无条件**走 `0x0F AF` +
`enc_rm(c, ab, a.reg, &b)`；当第二操作数是**立即数**时，它被 `enc_mem` 当内存处理
（`base = -1 & 7 = 7` → `[rdi]`）。正确编码应是 `6B C0 05`（imm8）或
`69 C0 05 00 00 00`（imm32）。

修法：第二操作数为 `OT_IMM` 时改走 `0x6B`/`0x69`（`enc_rm(c, ab, a.reg, &a)`
—— 目标寄存器同时作 r/m），并补 `emit_rex`（`imul rax, 5` 的 REX.W）。

**严重度：潜伏** —— `codegen.c` 只发 `imul rcx, rcx, 8` / `imul eax, eax, %d` /
`imul %s, %s`（寄存器/三操作数形式），编译器自身产物不受影响。

验牙：撤销该分支 → `tests/asm/movmem_movsxd_imulimm.s` 得 **139**（want 15）；
恢复后 exit 15。回归：同一用例还覆盖 `mov [mem], reg`（650-655）与 `movsxd`（670-672）。

## 新发现（2026-10-10 记录，**未修 → 见下「已修（特性 316）」小节**，特性 311）

**枚举常量与整数字面量比较：语义不对称（接受但结果错）**

最小复现：

```mortise
namespace tool;
enum Color { Red = 1, Green = 2 }
s32 main() {
    if (tool::Color.Red != 1) return 1;   /* 期望不返回；实测返回 1 */
    return 0;
}
```

实测（两条代码路径一致）：**exit 1**（即 `!= 1` 判真）。而对照组：

```mortise
s32 main() { return tool::Color.Red; }   /* exit 1 —— 转换出的是元数据里的值 */
```

⇒ `return <枚举常量>` 会按元数据值转换，而 **`<枚举常量> != <整数>` 不转换**：
codegen 里枚举值本就是「**编译期单例的指针**」（见 `gen_expr` 里 `&e` 的注释），
于是与整数比较成了**指针与整数比较**。

**严重度：中** —— `sema` **接受了**这种比较（`--check` 通过），程序编译通过但结果错，
属「接受却语义错误」。语言本意应是枚举之间比较（现有用例都是 `c == Color.Red`）。

**规范依据（第 135 轮查明，方向已定）**：
- `docs/04-语句与控制流.md:367`：「表达式 | 可为整数、字符、枚举；**比较按整数进行**」
- `docs/05-类、接口与泛型.md:949`：「枚举值不拥有对象，可自由复制、比较、**隐式 / 显式转 `s32`**
  （合成的 `transform s32`）」
⇒ 当前**指针比较**的行为**违反规范** ⇒ 取向 **②**（比较按整数进行）。① 的「sema 拒绝」**不成立**
（规范明确允许与整数比较）。

**汇编级根因（第 135 轮）**：`<枚举> != 1` 生成的是

```asm
    lea rax, [.LEN_tool$Color_Red]   ; 枚举常量 = **单例的地址**
    push rax
    mov eax, 1                       ; 整数字面量
    cdqe
    mov rcx, rax
    pop rax
    cmp rax, rcx                     ; 地址 vs 1 → 永远不等
    setne al
```

而 `return <枚举>` 走**合成的 `transform s32`**，得到 1 ✓ —— 两者不一致即缺陷本体。

**第一次修复尝试与结论（第 136 轮，已回退）**：把**枚举常量自身的生成**从
`lea rax, [.LEN_…]`（单例地址）改为 `mov eax, <ival>`（整数值）后：
- 目标用例（`<枚举> != 1`）**修好了** ✓（exit 1 → 0）
- 但对照组 `return <枚举>` **段错误** ✗（原先 exit 1）

⇒ **合成的 `transform s32` 依赖「枚举常量 = 单例指针」这一表示** ✗
⇒ 该修法**太宽**，已**整份回退**（`git diff src/codegen.c` 为 0 行、零告警）。

**第二次尝试（第 137 轮，已回退）——切入点确认正确，卡在两个具体点**：
在 `MCN_BINARY` 的**操作数生成处**（codegen 约 3616/3618）插入「比较运算符 + 一侧枚举、另一侧非枚举」
时用 `emit_user_conv(b, f, <枚举侧>, <对侧类型>)`。条件**已正确识别** ✓（插桩显示
`op=27 len=Color l_enum=1 r_enum=0`），但**没有生效** ✗，插桩进一步显示原因：

```
[DBG ec] op=27 len=Color ren=- l_enum=1 r_enum=0 plt=0 prt=-1
                                                  ^^^^^^^ 整数字面量**没有类型**
```

⇒ `emit_user_conv(..., dst=NULL)` 直接返回 0 ✗。**修法**：无类型一侧回退到 **s32**，
而 codegen 里可用的助手是 **`mk_primary_of(const char *)`**（**1632 行已有前置声明**、
1861 行定义）；本次误用 `mk_primary`（codegen 未声明）导致构建失败 ✗，已整份回退。

**第三次尝试（第 138 轮）——按上面的落点实现，结果：修好目标、但回归了 `enum_addr`**：
- 目标 ✅：`<枚举> != 1` **exit 1 → 0**；对偶 ✅：`return <枚举>` 仍 **exit 1**（未被打破 ✓）
- 但 `tests/codegen/enum_addr.mortise` **回归** ✗（`exit 2, want 0`）
- 插桩显示转换**确实触发**在：`op=27 len=-（s32） ren=Tok L=0 R=1` ⇒ 即「**s32 表达式 vs 枚举**」
- 且普通枚举的单例载荷槽是 `.quad 0` ✗（**枚举的值不在单例里**）：
      .LEN_tool$Color_Red:
          .quad tool$Color$VT
          .quad 0
⇒ **经合成 transform 的转换路径对普通枚举不安全** ✗（会取到 0 / 破坏 `enum_addr`）
⇒ 已**整份回退**（零告警、`git diff src/codegen.c` 0 行、`make test-codegen` 0 FAIL、新用例已删）。

**收紧后的方案（下轮）**：只在**枚举侧是裸的 `Enum.Const` 常量**时用 **`mc_enum_const.ival`**
（sema 已解析的元数据值）直接发**立即数**，**不碰**其它形状（枚举变量、`*p`、枚举↔枚举），
从而不动 `enum_addr` 依赖的路径 ✓。**动手前先跑 `enum_addr`** ✓。


**下轮正确切入点（假设）**：`return <枚举>` 能转换、而**比较**不能 —— 说明**转换是在 sema 的
*使用点*插入的**（return 语句路径有，二元比较路径没有）。因此应在 **sema** 里为
「枚举 ↔ 整数」的比较插入同样的 `transform s32` 转换（而不是改枚举常量的全局表示）。

**修改位置（次选）**：`src/codegen.c` 的 `MCN_BINARY` 类型感知分支（约 2751 / 2786 行，
那里**有**操作数类型信息；而 `cmp/setne` 的发射点 2850-2851 已无类型信息，改不到），
以及枚举常量自身的生成（`lea rax, [.LEN_…]`）。取向：当一侧是**枚举类型**、另一侧是**整数**时，
把枚举侧**按 s32 取具体值**（与合成 transform 一致）。

### 已修（特性 316，第 139 轮）

**最终修法（窄而安全）**：在 `codegen.c` 的 `MCN_BINARY` 操作数生成处，仅当

- 是**比较运算符**，且
- **一侧是枚举类型**（用类型名识别：`class_type_name` 之外再按 `t->name` 查 `class_is_enum`；
  `*p` 这类会漏判，即第 138 轮回归的根因），且
- **另一侧是整数字面量**（`MCN_INT_LIT` / `MCN_CHAR_LIT` / `MCN_BOOL_LIT`）

时，把**枚举常量那一侧**用 `mc_enum_const.ival`（sema 已解析的元数据值）发**立即数**。

**范围收窄的原因**：枚举变量的**存储**是「单例指针」（`enum_addr` 依赖此语义）。
若在 `*p != Tok.C` 里只把常量一侧换成整数，就成了「指针 vs 整数」→ 回归 `enum_addr`。
故**非枚举侧必须是字面量**才转换。

**验牙**：临时把两处 `lv`/`rv` 置 0（停用转换）→ `tests/codegen/enum_cmp_int.mortise`
得 **1**（want 0）；恢复后 exit 0 ✓。

**回归**：`tests/codegen/enum_cmp_int.mortise`（七种比较运算符 + 枚举↔枚举 + 枚举变量路径，
双路径 exit 0）；既有 `tests/codegen/enum_addr.mortise` 保持 exit 0 ✓。

**局限的进展（特性 317，第 140 轮）**：
- **枚举变量 vs 整数字面量** —— **已修** ✓：单例的 `__value` 槽本就携带 `ival`（`gen_program`
  里 `vf && off == vf->offset` 那行；**普通枚举该字段在 offset 16**，不是 8），比较时对
  枚举侧读该槽即可：`gen_int_expr(侧)` 之后 `mov rax, [rax+<vf->offset>]`。
  新增断言（`Color c = tool::Color.Green; if (c != 2) return 11;`）已进
  `tests/codegen/enum_cmp_int.mortise`；**验牙**：停用该读 → 用例得 **11**（want 0）✓。
- **解引用 `*p` 与整数** —— **也已修** ✓（特性 318，第 141 轮）：根因是 `expr_type` 对
  `MCN_UNARY / OP_STAR` **一律返回 NULL** ✗（codegen 原 1717 行），于是「枚举指针的解引用」
  拿不到枚举类型、识别漏判。改为返回**被指向的类型**（`MT_PTR` / `MT_ARRAY` 的 `->elem`）；
  非指针则仍返回 NULL ✓。

  ```c
  if (u->op == OP_STAR) {
      const struct mc_type *pt = expr_type(f, u->operand);
      return (pt && (pt->tkind == MT_PTR || pt->tkind == MT_ARRAY)) ? pt->elem : NULL;
  }
  ```

  断言已进 `tests/codegen/enum_cmp_int.mortise`：
  `Color* p = &c; if (*p != 2) return 14; if (*p == 1) return 15;`
  **验牙**：停用该返回 → 用例得 **14**（want 0）✓；恢复后过 ✓。
  **回归**：`make test` 全绿（**889 PASS / 33 SKIP**）、`enum_addr` 保持 exit 0 ✓、
  对偶 `return <枚举>` 仍 exit 1 ✓。

⇒ **枚举与整数比较的三种形态（常量 / 变量 / 解引用）现已全部按整数进行** ✓。

## 规范取向 vs 工程实际：`mortise` 命令行（第 182 轮）

规范 §15.2 的**构建工具**一节给出 `mortise` 命令行：

```
mortise build   # 编译当前包/入口，产出 ELF 到 disk.img
mortise run / mortise iso
```

并附有「`mortise build` 复用 Tenon 的 Makefile 流程」（规范原文的语气为提议）✓，§17-1 亦把编译流程标为「**已定（作者决定）**：编译为 ELF，复刻 Tenon Makefile 写入 disk.img」✓

⇒ 本工程的**实际形态**是编译器 **`mortisec`**（`--elf` / `--obj` / `--shared` / `--check` 等子选项 ✓）配合 **Tenon Makefile** 路线 ✓，**没有** `mortise build/run/iso` 子命令 ✗。
判定：规范用的是**提议**语气且作者已在 §17-1 定下流程 ✓ ⇒ **非缺陷** ✗，仅记此处以便对照（若将来要做 `mortise` 前端，可直接包装现有 `mortisec` 选项 ✓）。

## 规范空白：派生类里的「同签名裸重声明」被静默遮蔽（第 180 轮）

规范 §6.3 只说方法的三种性质（`final` 不可重写 ✓ / `abstract` 必须重写 ✓ / 空 = 可重写且有默认实现 ✓），并在 §7.5 规定重写要写 `override <类或接口>::<方法>` ✓，但**没有说明**：派生类里写一个**同签名的裸方法**（不带 `override`）算什么 ✗。

实测：**静默接受，并遮蔽基类方法** ✗ ——

```mortise
class Base2 { public s32 f() { return 1; } }
class Derived2 extends Base2 { public s32 f() { return 2; } }   // 裸声明
// d.f() 实际返回 **1**（基类实现）⇒ 子类方法成了死代码
```

⇒ 规范两种可选取向：**要求 `override`**（缺失即报错），或**明确允许遮蔽**并给出警告。
对照：写成 `override Base2::f s32 f()` 时**一切正常** ✓（端到端 exit 2 ✓）。

## 规范自相矛盾：`final Foo&` 与示例里的 `FinalFoo&`（第 179 轮）

`mortise-spec.md` 第 **665** 行说「**不可变借用**以 `final Foo&` 声明：只读，可多个并存」✓，但第 **669** 行的示例写的是 `void read(FinalFoo& f) { ... }` ✗（多了一个 class 名 `FinalFoo` ✗）。第 **1253** 行「已定：与『默认可变、`final` 只读』统一」支持前者的说法 ✓。

⇒ 判定：**示例疑为笔误** ✓，正确写法是 `final Foo&`（本轮探针即用此写法，**通过** ✓，并已固化为 `tests/codegen/final_borrow_multi*` ✓）。**规范第 669 行待改为 `final Foo&`** ✓。

## 多上界歧义：`T extends A, B` 与多形参 `<T extends A, U>` 不可区分（第 175 轮记录；**第 948 轮已解决**）

`mortise-spec.md` §9.2 当时说「暂只支持**单上界**；多上界（`T extends A, B`）留待以后扩展」✓，但**类型形参列表本身用逗号分隔** ✗ ⇒ 这两种写法在语法上**不可区分**：

```
class Two<T extends A, B>   // 是「多上界（应拒绝）」还是「两个形参、第一个有上界」？
class Two<T extends A, U>   // 两个形参、第一个有上界
```

当时实现按**后者**解析（`B` 成为**第二个类型参数**）✓ ⇒ 既不接受多上界、也不会报错。

**第 948 轮已解决** ✓：泛型约束改为显式 `require` 关键字语法，多约束用 `&` 分隔，歧义消失：

```
class Multi<T require A & B>     // 多接口约束（合法，接口不限个数）
class Two<T require A, U>        // 两个形参，第一个有约束
```

`&` 是显式分隔符 ⇒ 逗号只分隔类型形参；旧 `<T extends X>` 写法被 parser 报**迁移错误**（提示改用 `require`）。本项关闭。

## 泛型实例表：技术澄清（2026-10-10，第 147 轮）

> **结论（第 168 轮，以规范原文定音）：该项关闭，无待办 ✓**
>
> `mortise-spec.md` 已经规定好这件事，**方案 ① 就是规范**，方案 ② 反而违反规范：
>
> - **§15.4.3**：`.lib` 为「单一 ELF 共享对象 + 一个 `.mortise` 元数据段，**自包含、不设旁车**」
>   ⇒ ②（在消费方随附/携带泛型源码或 IR 再实例化）违背「不设旁车」。
> - **§15.4.4** 元数据子表：「**泛型实例表 库内已实例化的泛型（外部直接复用，不重复实例化）**」
>   ⇒ 规范要求**库内实例化、导入方直接复用** ⇒ ② 违背「不重复实例化」。
> - **§15.4.5**：「**库内定义的注解、泛型实例可被导入方直接使用**」⇒ 与 ① 一致。
>
> 因此：第 148 轮实现的**消费侧查找**正是规范所需；库若想对外提供 `Holder<f64>`，
> **规范要求它在库里实例化**；库里没有时的编译期报错是**合规且可操作**的行为
> （第 149 轮已验证其两条出路）。**本项不再有待办。**
>
> 附：本节第 147 / 149 轮的两次框架（「待定的设计问题」/「方案 ② 的窄缺口」）
> **均已被本结论取代**。

 里长期挂着「泛型实例表」待定项（① 库预编译实例化 / ② 元数据携带泛型源码或 IR）。
本轮把它**从设计问题降级为实现缺口**，证据如下。

**元数据里已有实例化类**（`mortisec --obj lib_genarr.mortise` 后用 `strings` 看）：

```
cls ...Holder$As32 class public demo.lib libgenarr Holder$As32 48 24 0 0 - 1 1
fld ...Holder$As32 v 16 8 s32[] public          ← 字段类型已按实参替换
cls ...Holder$Ps32 class public demo.lib libgenarr Holder$Ps32 48 24 0 0 - 1 1
cls ...Holder      class public demo.lib libgenarr Holder      48 24 0 0 - 1 1
fld ...Holder v 16 8 T public                   ← 泛型声明：字段仍是 T
```

且**没有任何** `gpar` / 类型形参记录（`grep -ci 'gpar|typeparam|generic'` = **0**）。

**消费侧报错的原因**：`sema.c` 的泛型检查只在**实参数量不匹配**时才会走到那条错误
（`want != got`），而外部类的 `want` 来自元数据记录的形参表 —— 元数据**没记** ⇒ `want = 0` ≠ `got = 1`
⇒ 报「the library was compiled without this instantiation, and its type parameters are not recorded」。

**⇒ 结论：方案 ① 的元数据侧已经完成；缺的只是消费侧查找。**
消费侧在**外部泛型类**实参数量不匹配时，应**先按实例化 mangle**（`Holder$As32` / `Holder$Ps32`）
查一次类表，查到就直接用（字段类型已正确），查不到再报现在的错。
**不改 `.lib` 格式**，改动集中在 `sema.c` / `lib.c` 的查找路径 ⇒ 风险低。

**已实现（特性 325，第 148 轮）** —— 消费侧查找已补上：
- `sema.c` 新增 `mangle_inst_key()`（与 `codegen.c` 的 `mangle_type_into` **逐字一致**：
  源码名 + `$` + 实参 mangle，数组 `A` / 指针 `P` / 引用 `R`）；
- 泛型检查里 `gc->base.is_external && want != got` 时，**先**用该键查类表
  （`find_class_by_name`）—— 命中就把 `t->resolved` 指向库里**已预编译**的实例化类并返回，
  不再报错；查不到才走原来的错误 ✓。
- **未改 `.lib` 格式** ✓。

**验证**：`tests/lib/app_genarr.mortise`（`Holder<s32[]>` + `Holder<s32*>`）现在**能编译、链接、运行**，
双数 3；`test-lib` 里原来那条**负向断言已翻转为正向端到端断言**
（`--obj --lib` → `ld` → 跑 → 比对 `tests/lib/app_genarr.exit` = **3** ✓）。
全套 `make test` **890 PASS / 33 SKIP**、`check-asan` **1036 输入 0 报告** ✓。

**更正（第 149 轮实测）：库里没有的实例化，**用源码优先即可**，并不需要方案 ②。**

那条诊断自己给了两条出路，本轮**两条都实测可用**：

1. `pass the .mor as an input` —— 把库源码当**输入文件**一起编译：
   `mortisec --check lib_genarr.mortise app.mortise` → **semantic check passed** ✓
2. `make the source newer than the installed .lib so source priority applies` ——
   让库源码**位于消费者旁边**（文件名按**库命名空间**命名，如 `libgenarr.mortise` ✓）
   且**比已安装的 `.o` 新** ✓：`mortisec --obj --libdir <dir> app.mortise` → 通过 ✓

端到端实测（`Holder<f64>`，库里**没有**这个实例化）：编译 → 链接 → 运行 → **exit 2**（= `(s32)2.5`）✓。

⇒ 因此方案 **②** 只影响**「只发行 `.o`、不随附源码」**这一种分发场景 ✓ —— 比原先认为的**窄得多** ✓。
（`test-lib-source` 已覆盖「普通函数」的源码优先 ✓，但**「泛型实例化 + 源码优先」这一组合尚未进套件** ✗ —— 列为下一步 ✓。）

**原判断（已更正，保留）**：库里**没有**的实例化仍报原来的错 ✓ —— 元数据没记泛型形参，无法在消费侧自行实例化。

**原始待办（保留）**：
1. 把实例化名的拼法（`Holder` + `$A`/`$P` + 实参名，与 `codegen.c` 的 `mangle_type_into` 一致）
   在 sema/lib 侧复刻一份（或抽成共享函数）；
2. `sema.c` 泛型检查里，`gc->base.is_external && want != got` 时先查该实例化名；
3. 翻转 的负向断言（`test-lib` 里那条「仍不可用」）。

## 语义说明：泛型容器对拥有型元素的**非移除读取**会移出元素（第 804 轮记录；第 831 轮更正「语言无泛型引用返回」的错误结论，已提供引用访问器）

**现象**（最小复现）：

```mortise
package t;
import mortise.lang.list::*;

class A { public s32 v; public A(s32 x) { this.v = x; } }

s32 main() {
    List<A> l = new List<A>(4);
    l.pushGrow(new A(1));
    l.pushGrow(new A(2));
    A a = l.get(0);        /* 移动语义：元素被移出，items[0] 被清空 */
    if (l.items[0] == null) return 2;   /* 实测 exit 2 */
    A b = l.get(0);        /* 再次读取得到 null；访问 b.v 即段错误 */
    return 0;
}
```

`Map<K,V>.getOrDefault` 同理（`V` 为普通类时第一次取后该键值变为 `null`，第二次**得到 `null`**——键仍在，不会回退 `def`）。

**原因**：语言的所有权规则把「按值返回数组元素」当作**移出**；泛型容器按值语义保存 `T`，
所以 `get` / `getOrDefault` 这类**返回值** API 只能移出。`pop` / `removeAt` 因为同时减少 `count`，
语义是正确的；`indexOf` / `contains` 只比较指针，不受影响；标量元素没有所有权，不受影响。

**更正（第 831 轮）**：第 804 轮把原因写成「语言没有泛型引用返回（`public T& at(...)` 被拒绝）」是**错误结论**——
当时的探针写的是 `return this.items[i];`（值 → 引用不存在隐式转换）。实际语言**支持**泛型引用返回，
只要写 `return &this.items[i];`（取地址）；探针 `class Box<T> { public T& getRef() { return &this.v; } }`
与 `List` 形态的 `T& at(i) { return &this.items[i]; }` 均通过 `--check` 并正确运行。

**处置**：作为**API 语义**说明文档化（docs/08 §4.0.28、`stdlib/README.md` 顶部说明）；非移除访问的两种访问器：

1. **引用访问（读 + 就地写，不移动）**：`List.at(i)` / `Set.at(i)` / `Map.valueRef(k)` / `Stack.top()` /
   `Queue.front()` / `Deque.at(i)`（第 831 轮；`A& r = l.at(i); r.v = 9;` 或 `l.at(i).v = 9;`；引用在容器变更后失效，回归 `refat`）；
2. **指针访问（只读，可判空）**：`itemPtr` / `valuePtr` / `topPtr` / `frontPtr`（第 829 轮；指针在容器变更后失效，回归 `ownptr`）；
3. 需要取出所有权时用 `pop` / `removeAt`（同时删除）；
4. 容器里只放标量或句柄/ID。

**`get` 不再移出元素的途径**：改 API 语义或加特化类（`ListA` 之类），或用引用访问器代替；
语言层「泛型引用返回」已可用。

**补充（第 829 轮）**：该限制的**只读场景已可直接规避**——标准库新增指针访问器
`List.itemPtr(i)` / `Set.itemPtr(i)` / `Map.valuePtr(k)` / `Stack.topPtr()` / `Queue.frontPtr()` /
`Deque.itemPtr(i)`（返回元素槽指针、不移动元素；指针在容器变更后失效），回归 `ownptr`。
同时修掉 `Set.add` 对拥有型元素的静默错存（重复检查按值传参把元素 move 走 ⇒ 槽为 null），
并注明 `contains`/`remove` 的按值形参对拥有型元素会移动调用方变量。


## 块注释内容影响产物体积（第 912 轮发现，第 913 轮**已修**）

**现象**：给 `stdlib/mortise/util/collection.mortise` 加一段 17 行块注释后，
`examples/wordcount.mortise` 的 `--stdlib` 产物从 **25 540 B 涨到 56 145 B**
（`.text` 从 `0x218c` → `0x6cd8`，`check-size` 门禁失败）。注释所在文件甚至**没有被 import**。

**根因**（第 913 轮定位）：`--gc` 的**类裁剪**用「文本是否出现该标识符」判断某个类是否被引用
（`main.c` 的 `class_name_mentioned_elsewhere` → `ident_mentioned_in_text`，数据来自
`gc_load_texts` 读入的**原始源文件全文**）。注释里的出现也被算成引用 ⇒ 注释提到某个类名，
该类就被保留、随它的方法一起发射 ⇒ 产物显著变大。

**复现要点**（三个条件缺一不可）：
1. 类声明在**另一个文件**（例如 `--stdlib` 的库单元或同单元另一个输入文件）；
2. 有个**第三个输入文件**的**注释**里提到该类名；
3. `--gc` 生效（可执行单元；`--no-gc` 下两版本产物完全相同，468 262 B）。

**修复**：`ident_mentioned_in_text` 增加 `pos_in_comment_or_string` 判定 ——
从文件头单遍扫描到命中位置，若落在 `//`、`/* */`、字符串或字符字面量内则**不算引用**。

**回归**：`tests/tools/check-size.py` 新增用例（同一程序「注释提到类名」vs「不提」，
尺寸必须一致）。已验证该用例**能抓住原 bug**（无修复时报 `19 370 B ≠ 11 934 B`）。

**顺带收益**：修复后 `wordcount` 从 25 540 B 降到 **24 795 B**（原先注释里的类名被误算，
导致与注释无关的类也被保留）。


## 泛型类体内跳过所有权/借用检查（第 919 轮记录，未修）

**现象**：同一段「从 `foreach` 变量移出」的代码，非泛型版本在编译期被正确拒绝，
写成泛型类后**静默放行**；特化到拥有类元素时运行期**双重释放**（exit 138）。

非泛型（正确报错）：

```mortise
void f(I... xs) {
    I out = new I(0);
    foreach (I v in xs) { out = v; }     // sema error: cannot move out of borrowed content 'v'
}
```

泛型等价写法（**错误地通过**）：

```mortise
class G<T> {
    void f(T... xs) {
        T out = xs[0];
        foreach (T v in xs) { out = v; } // 编译通过；特化为 G<拥有类> 时运行期双释放
    }
}
```

**根因**：`is_owning_type()` 对**类型参数** `T` 返回 0（`class_sym_of_type` 查不到类），
于是 `move_place()` 里「目标为拥有类型才检查」的整段被跳过。`foreach` 变量本身是
借用（`sym->owns == 0`），但**赋值目标**的拥有性判定不出来 ⇒ 检查不发生。

**影响**：泛型类里凡「以类型参数为元素类型」的所有权转移都没被检查 ——
包括 `foreach` 元素移出、`T out = xs[i]` 之类的搬移。特化为标量/复制类型时无害，
特化为拥有类时导致泄漏或双重释放。

**未立即修复的原因**：正确做法是**特化后重新做所有权检查**（在 `specialize_class`
之后跑一遍 move 分析）。保守地在泛型体里一律拒绝会误伤 `Bag<s32>` 这类完全合法的用法
（标量特化没有所有权问题），代价过大。这属于「泛型与所有权分析」的结构性问题，
需要单独设计（可参考 Rust 在 monomorphization 之后做 borrowck 的顺序）。

**规避写法**：泛型类里的变参 / 元素搬移限于**标量或复制类型**；
容器持有拥有类元素时改用非泛型类（走完整检查）。

**回归**：`tests/stdlib/generic_varargs` 只断言标量特化与转发路径。

**待查方向**：`specialize_class` 之后补一次 `move_place` 级别的复检；
或给 `mc_type` 的泛型参数加「可能是拥有类型」的三态标记，让泛型体走保守分支。

## 新发现（2026-12-15 记录，未修）

**类实例经函数返回值赋给字段后泄漏**

最小复现：

```mortise
class A { public char[] s; public A() { this.s = ""; } }
class H { public A a; public H() { this.a = new A(); } }

A make() { A x = new A(); x.s = "hello"; return x; }

s32 main() { H h = new H(); h.a = make(); return 0; }
```

实测（`--check-leaks`）：exit 140，报 1 块泄漏。经局部中转同样：
`A t = make(); h.a = t;`。构造实参路径正常 ——
`new H(new A(cnt))` 在 `H` 析构时 `~A` 执行 1 次（计数器实测）。

**影响**：字段承接函数返回的拥有类实例时，该实例不进入析构链。

**规避写法**：原地构造或原地解析（`loadInto(path, &target)` 这类「直接写目标对象」的形态），
或先 `h.a = new A()` 再逐字段赋值。

**待查方向**：字段赋值的右值是否按 move 处理（当前既不 move 也不析构，
与 S6/S7 对局部变量与自赋值的修复路径不同）。

## 新发现（2026-12-15 记录，**同日已修**）

**拥有数组的局部变量仍持有字符串字面量 → 释放静态数据，第二次触发 double free**

最小复现（旧编译器 exit 138）：

```mortise
char[] mk() { s32 n = 2; char[] o = new char[n]; o[0] = 'x'; o[1] = '\0'; return o; }

s32 main() {
    char[] a = "";
    char[] b = "";
    bool flag = false;
    if (flag) { a = mk(); b = mk(); }   /* 声明期不拥有，赋值后被静态提升为拥有 */
    return 0;
}
```

**根因**：声明 `char[] x = "abc"` 不置 `is_arr_owned`；函数体内若有赋值路径把堆数组写入 `x`，
该变量整体变成拥有资源并在作用域退出无条件 `__free`。分支未走时槽里仍是静态字面量，
`__free` 把字面量前的长度字当块头挂进空闲链（写坏 .data），第二处释放命中 `.Lfree_dup`。

**修复**：运行时新增 `__heap_lo`（.data，初值 -1，首次扩堆后取最小块基址）；
`__free_nolock` 在判空之后加 `cmp rdi, __heap_lo; jb 返回`，非堆指针（字面量等静态地址）不释放。
`__heap_grow` 成功后按最小值更新。

**回归**：`tests/codegen/own_local_literal_guard.mortise`（exit 0），双路径 `make test` 覆盖。

**附**：同一改动顺带覆盖「循环体内 `new` 类实例」「嵌套块给外层局部赋值」两类此前随机段错误的报告；
两者在修复后实测通过（后者在 `--check-leaks` 下仍有 4 块泄漏，属另一条 ownership 缺口）。