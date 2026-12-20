# Mortise 语言规范

> 修订：0.2（核心设计已定稿）
> 版本与兼容性：见[第 18 章](#18-版本与兼容性)
> 状态：核心语言设计已确定；待确认事项见文末，剩余为后续扩展（注解进阶生成等）
> Mortise 是一种编译型、静态类型、面向对象的系统编程语言。

---

## 目录

1. [概述](#1-概述)
2. [词法结构](#2-词法结构)
3. [类型系统](#3-类型系统)
4. [包与导入](#4-包与导入)
5. [命名空间](#5-命名空间)
6. [函数](#6-函数)
7. [类](#7-类)
   - 7.1 类种类与声明 / 7.2 接口类 / 7.3 抽象类 / 7.4 枚举类 / 7.5 implements 与 override / 7.6 字段 / 7.7 实例成员访问 / 7.8 构造函数 / 7.9 析构函数 / 7.10 继承与 super() / 7.11 转换 from/transform / 7.12 迭代协议 / 7.13 方法/顶层函数重载 / 7.14 静态方法
8. [系统调用与服务](#8-系统调用与服务)
9. [泛型](#9-泛型)
10. [内存管理](#10-内存管理)
   - 10.1 所有权机制（普通类型）/ 10.2 所有权细则 / 10.3 裸指针（手动管理）/ 10.4 复制类型 `copy class`
11. [控制流](#11-控制流)
12. [异常处理](#12-异常处理)
13. [表达式与运算符](#13-表达式与运算符)
14. [入口点](#14-入口点)
15. [编译模型](#15-编译模型)
   - 15.1 注解（annotation：声明/使用/内置 @Getter/@Setter/@Data）/ 15.2 编译流程 / 15.3 系统对接（Tenon）/ 15.4 动态库（`.lib`）
16. [完整示例](#16-完整示例)
17. [待确认事项](#17-待确认事项)
18. [版本与兼容性](#18-版本与兼容性)
19. [外部接口](#19-外部接口)
20. [全局数据](#20-全局数据)
21. [`readonly` 类型限定](#21-readonly-类型限定)
22. [`volatile` 类型限定](#22-volatile-类型限定)
23. [指针与整数转换](#23-指针与整数转换)
24. [编译器属性 `#align` / `#section`](#24-编译器属性-align--section)
25. [`#asm` 裸汇编函数](#25-asm-裸汇编函数)
26. [`asm()` / `asmVoid()` 编译器内建与 `mortise.arch.x86_64` 模块](#26-asm--asmvoid-编译器内建与-mortisearchx86_64-模块)
27. [附录：外部接口（全局数据）](#27-附录外部接口全局数据)
28. [内联汇编语句](#28-内联汇编语句)

---

## 1. 概述

Mortise 是一门**编译型**、**静态类型**、**面向对象**的系统编程语言。它面向需要精细控制内存与底层资源的场景，同时提供类、泛型、接口、命名空间等高层抽象。

核心设计目标：

- **编译为原生代码**，无运行时解释器。
- **Rust 所有权机制**的自动内存管理（见[第 10 章](#10-内存管理)），裸指针手动管理。
- **单继承 + 接口**，避免多重继承的复杂性。
- **包 + 命名空间**双层作用域机制，支持大型项目组织。
- **显式转换**（`transform` / `from`），类型转换语义清晰可控。

---

## 2. 词法结构

### 2.1 注释

| 形式 | 说明 |
| --- | --- |
| `// 注释` | 单行注释 |
| `/* 注释 */` | 块注释，可跨行 |
| `/** 注释 */` | 文档注释，用于生成 API 文档 |

### 2.2 标识符

- 由字母、数字、下划线组成，**不能以数字开头**。
- **区分大小写**。
- 不能与[保留字](#23-关键字)重名；**上下文关键字**（`from` / `transform` / `move` / `iteration` / `finally` / `in` / `require` / `asm` / `static`）可以作标识符（见[第 2.3 节](#23-关键字)）。

### 2.3 关键字

以下为**保留字（45 个）**，不可用作标识符：

```
package  import  namespace  class  copy  extends  interface  implements
override  enum  abstract  annotation  construct
global  readonly  volatile  final  super  throw  try  catch  if  else  for
new  self  public  private  export  extern  while
foreach  switch  case  default  break  continue  return  void
true  false  null  this  library  instance
```

**上下文关键字**：以下词**不在保留字表里**，只在语法形态明确的固定位置按关键字识别；其余位置是普通标识符（可作变量 / 字段 / 方法 / 类名，`--tokens-json` 中记作 `ident`）。

| 词 | 识别位置 | 其它位置 |
| --- | --- | --- |
| `transform` | 类成员起始处的 `transform <类型> { ... }` 声明 | 普通标识符 |
| `from` | 类成员起始处的 `from <类型> <变量> { ... }` 声明 | 普通标识符 |
| `require` | 泛型类型声明的类型参数表中、类型参数名之后：`<T require A & B, E require D>` | 普通标识符 |
| `move` | `foreach (T x in move <place>)`：`move` 后紧跟 place 起点（标识符且不是 `(` 调用、`this` / `super`、`*`） | 普通标识符（变量名、`move(...)` 调用） |
| `iteration` | 类 / 接口成员起始处的 `iteration <元素类型> { ... }` 实现体，或接口里的纯声明 `iteration <元素类型>;`（`override iteration ...` 同样识别） | 普通标识符 |
| `finally` | `try { ... } catch ... finally { ... }` 的 `finally` 子句（parser 按文本匹配） | 普通标识符 |
| `in` | `foreach (T x in 集合)` 的 `in`（parser 按文本匹配） | 普通标识符 |
| `asm` | 语句位置且其后（忽略空白/注释）紧跟 `{`：`asm { ... }` 内联汇编语句（§28） | 普通标识符（`asm` 变量/字段/函数名、`asm(...)` 内建调用） |
| `static` | 类成员修饰符位置：`static <返回类型> <方法名>(...)`（可与其他成员修饰符 / 属性交错，§7.14） | 普通标识符（类型名、字段名、方法名、函数名、变量名） |

- 声明形态由 parser 回滚判定：形态不符时按普通成员 / 表达式重新解析；因此 `s32 transform(s32 x)`（方法名）、`transform` / `from` / `iteration` 作返回类型 / 字段名 / 变量名 / 类名都是合法写法，`static` 同样可作类型名 / 字段名 / 方法名 / 函数名 / 变量名（例：`class static { ... }`、`s32 static;`、`s32 static(s32 x) { ... }`）。`require` 只在泛型声明的类型参数表里是关键字，其它位置可作普通标识符。

> 注：`self` 是权限级别修饰符（文件内可见），与 `this`（当前实例成员访问）不同，见[第 7.2 节](#72-字段)与[第 7.3 节](#73-实例成员访问)。<br>
> `copy` 是类修饰符，声明**复制类型**（赋值=拷贝），见[第 10.4 节](#104-复制类型copy-类)。<br>
> `annotation` 声明**注解类型**，见[第 15.1 节](#151-注解annotation)。<br>
> `iteration`（上下文关键字）声明**迭代协议**（`iteration T { return T[]; }`），见[第 7.12 节](#712-迭代协议iteration)。<br>
> `from` / `transform`（上下文关键字）声明用户定义转换，见[第 7.11 节](#711-转换-from--transform)；它们与 `move` / `iteration` / `finally` / `in` / `require` 都**不是保留字**，可作普通标识符。<br>
> `#` 不是关键字，也不是保留字；编译器属性 `#align` / `#section` 的 `align` / `section` 是普通标识符，仅紧跟在 `#` 后时按属性名解析（见[第 24 章](#24-编译器属性-align--section)）。`@` 注解（第 15.1 节）保持用户层语义。

### 2.4 字面量

| 类型 | 示例 |
| --- | --- |
| 整数 | `0`、`42`、`-7`、`0xFF`（十六进制）、`0b1010`（二进制） |
| 浮点 | `3.14`、`-0.5`、`1e10` |
| 字符 | `'a'`、`'\n'`、`'\0'` |
| 字符串 | `"hello"`（类型为 `char[]`） |
| 布尔 | `true`、`false` |
| 空 | `null` |

---

## 3. 类型系统

### 3.1 基础类型

Mortise 采用 **Rust 风格定宽标量类型**，并与 Tenon 系统（`kernel/include/types.h`）一一对应。目标平台为 Tenon（x86_64），**指针宽恒为 64 位**。

| Mortise | 位宽 | 说明 | 对应 Tenon |
| --- | --- | --- | --- |
| `void` | — | 无返回值 | `void` |
| `bool` | 1 | 布尔值（`true` / `false`） | `boolean` |
| `char` | 8 | 字符 / 字节（ASCII） | `char` |
| `u8` | 8 | 无符号整数 | `u8` |
| `u16` | 16 | 无符号整数 | `u16` |
| `u32` | 32 | 无符号整数 | `u32` |
| `u64` | 64 | 无符号整数 | `u64` |
| `s8` | 8 | 有符号整数 | `s8` |
| `s16` | 16 | 有符号整数 | `s16` |
| `s32` | 32 | 有符号整数 | `s32` |
| `s64` | 64 | 有符号整数 | `s64` |
| `f32` | 32 | 单精度浮点 | `f32` |
| `f64` | 64 | 双精度浮点 | `f64` |
| `usize` | 指针宽 | 无符号容量 / 索引（Rust 语义，等价 `u64`） | `usize`（=`uptr`=`u64`） |
| `ssize` | 指针宽 | 有符号容量（对应 Rust `isize`，等价 `s64`） | `ssize`/`sptr` |

**要点：**

- `usize` / `ssize` 是**指针宽度**整数：无符号 / 有符号版本，用于数组索引、内存尺寸等。在 Tenon 的 x86_64 下即 `u64`/`s64`。
- 指针类型的整数形式为 `uptr` / `sptr`（无符号 / 有符号指针宽整数），见[第 15.3 节](#153-系统对接tenon)。
- C 风格 `int`/`short`/`long`/`float`/`double` **不采用**，一律使用上面的定宽类型（`u8`~`u64`、`s8`~`s64`、`f32`/`f64`）。需要"自然宽度"整数时用 `usize`/`ssize`。

### 3.2 数组

- `T[]` 表示元素类型为 `T` 的数组。
- `char[]` 是字符串的底层表示（见[第 3.5 节](#35-字符串)）。
- **数组字面量** `new T[]{v1, v2, ...}`：长度由元素个数推出，得到堆数组（布局 `[base-8]` 为元素个数）；空字面量 `new T[]{}` 为 `null`（见[第 13.3 节](#133-对象创建)）。
- 元素类型 `T` 可以是**拥有类**：元素来自 place 时按移动语义移入数组（源失效），元素为临时值（`new` / 调用 / 用户定义转换如 `char[]` → `String`）时由数组接管所有权；数组释放时逐元素析构。元素构造中途抛出时，已构造元素与数组块都被释放（异常安全），见[第 10 章](#10-内存管理)。

### 3.3 指针与引用

`*` 与 `&` 的语义取决于所作用的类型，分为两类：

**普通类型**（参与自动内存管理的类型，如 `class` 实例）：`*` 与 `&` 与 **Rust** 含义相同。

- `&T`：对 `T` 的**引用**（借用）。引用由编译期管理生命周期 / 借用规则。
- `*`：**解引用**。
- 引用是安全的，由编译器保证借用合法性。
- **无 `mut` 关键字**。变量默认为**可变**；需要不可变时以 `final` 修饰（见[第 3.7 节](#37-变量与不可变性)）。

```mortise
class Foo { self s32 value; }

void change(Foo& f) { f.value = 1; }   // 默认可变，可直接修改
final Foo f = new Foo;                 // final 只读
```

**指针类型**（不参与自动内存管理的类型，如基础类型组成的裸数组、与外部/C 交互的原始指针）：`*` 与 `&` 与 **C** 含义相同。

- `T*`：指向 `T` 的指针。
- `&x`：取 `x` 的地址。
- `*p`：解引用指针。
- 指针是裸指针，不参与自动内存管理，需程序员手动分配、释放。

```mortise
s32 x = 10;
s32* p = &x;   // 取地址（C 语义）
s32 y = *p;    // 解引用（C 语义）
```

> 区分点：对**参与自动内存管理的普通类型**，`*`/`&` 采用 Rust 的借用语义；对**不参与自动内存管理的指针类型**（如 `char[]* text`），采用 C 的裸指针语义。

### 3.4 类类型

用户通过 `class` 定义的类型（见[第 7 章](#7-类)）。类类型通过 `new` 创建实例。

### 3.5 字符串

- 字符串字面量的类型为 `char[]`。
- 字符串字面量的字节存放在只读段 `.rodata`（前置 8 字节长度头，长度不含结尾 NUL）；写入字符串字面量为未定义行为（编译器不拒绝，运行期可能落在只读页）
- global 的 `char[]` 字符串初值是对象的副本（可写对象放 `.data`）；`readonly` 类型的字符串全局放 `.rodata`
- 标准库 `mortise.lang` 提供 `String` 类，可通过 `transform` / `from` 与 `char[]` 互转（见[第 7.11 节](#711-转换-from--transform)）。

```mortise
String a = "hello";        // 通过 from char[] 构造
char[] text = a;            // 通过 transform char[] 转换
```

### 3.7 变量与不可变性

- 变量**默认可变**，无 `mut` 关键字。
- 需要不可变绑定时用 `final` 修饰，`final` 变量一旦赋值不可再修改。
- 需要对象只读时在类型前加 `readonly`（`readonly T`，对象深只读，见[第 21 章](#21-readonly-类型限定)）；`final` 管绑定、`readonly` 管对象，二者正交。需要易失访问时在类型前加 `volatile`（`volatile T`，见[第 22 章](#22-volatile-类型限定)）。

```mortise
s32 x = 1;
x = 2;               // 合法，默认可变

final s32 y = 1;
y = 2;               // 非法，final 不可变
```

> `final` 用于字段或局部变量时表示"不可变绑定 / 只读"；用于类或方法时表示"不可继承 / 不可重写"（见[第 6.3 节](#63-性质修饰符)与[第 7.1 节](#71-声明)）。

### 3.8 类型转换

- **隐式转换**：通过类中定义的 `transform` / `from` 实现。
- **显式转换**：使用 `(目标类型) 表达式` 语法。
- **指针 / 整数互转**：显式 `(T*)整数表达式` 允许整数 → 指针，`(uptr)` 等指针宽整数类型允许指针 → 整数；窄整数指针转换与其他非法转换保持报错（见[第 24 章](#23-指针与整数转换)）。

---

## 4. 包与导入

### 4.1 package

`package <包路径>;` 声明当前文件所属的包。包路径用点号 `.` 分隔。

```mortise
package myApp;
package demo.gui;
```

### 4.2 import

`import <包路径>.<namespace>[::成员];` 导入一个命名空间或成员。

| 形式 | 说明 |
| --- | --- |
| `import mortise.io.fs;` | 导入 `fs` 这个 namespace |
| `import mortise.io.fs::readFile;` | 导入 `fs` 下的成员 `readFile`（函数） |
| `import mortise.io.fs::*;` | 导入 `fs` 下所有成员 |
| `import mortise.io.**;` | 导入 `mortise.io` 下所有 namespace 及其成员；若重名则报错 |

```mortise
import demo.gui.Widget;                             // 导入类成员
import demo.gui.structure::*;                       // 导入 namespace 下所有成员
import demo.gui.service;                            // 导入 namespace
import mortise.lang.arrays;                         // 导入 namespace
```

**注解的导入**：注解是普通成员，声明在某个包的 namespace 下，使用前需先 import，语法与其他成员相同。

```mortise
import mortise.util.annotation.data::Getter;       // 导入注解成员 Getter
import mortise.util.annotation.data::*;            // 导入 namespace data 下所有注解
import mortise.util.annotation.data;               // 导入 namespace data

@Getter
class Foo { self s32 value; }
```

> 内置注解 `@Getter`/`@Setter`/`@Data` 位于包 `mortise.util.annotation` 的 namespace `data` 下（见[第 15.1.3 节](#1513-内置注解与生成规则)）。

---

## 5. 命名空间

`namespace <名称>;` 声明一个命名空间 —— **一个文件只属于一个 namespace**。

```mortise
namespace main;
namespace std;
```

另有库命名空间形式 `library namespace <名称>;`：它同样声明本文件的 namespace，同时把该 namespace
标记为**库命名空间**（该单元按动态库 `.lib` 编译，见[第 15.4 节](#154-动态库lib)）。

```mortise
library namespace toolfottenon;   // 本文件的 namespace 是 toolfottenon，且它是库命名空间
```

规则：

- **多文件共用**：允许多个文件共用同一个 namespace，此时所有使用相同 namespace 的文件中**非 `self` 修饰**的成员都可以从该 namespace 下访问。
- **package 限制**：共用同一 namespace 的文件，其 `package` 必须相同。
- **库一致性**：一个 namespace 一旦在某文件被声明为库命名空间（`library namespace`），
  同 namespace 的**所有文件**都必须同样用 `library namespace` 声明，不得与普通 `namespace <名称>;` 混用；
  混用是编译期错误。
- **namespace 与 package 可同名**：

```mortise
package tenon;
namespace system;

package tenon.system;
package memory;
```

- **无 namespace**：若文件不设置 namespace，则该文件下的成员无法被其他文件访问。一般用于孤立文件或入口函数。

---

## 6. 函数

### 6.1 声明

```
[权限修饰符] [性质修饰符] <返回值> <函数名>([入参]) { 函数体 }
```

```mortise
s32 main(char** args)
{
    return 0;
}
```

- 顶层函数**可以重载**：同一作用域（同一 namespace，或同一文件的文件局部作用域）内同名、**形参类型列表**不同的多个函数是不同重载；调用点按实参静态类型选定（见[第 7.13 节](#713-方法顶层函数重载)）。`main` 是唯一入口，**不可重载**（出现第二个 `main` 一律报重复入口）。
- 顶层函数可另带 `export` 或 `extern` 修饰符（见[第 19 章](#19-外部接口)）。`#asm` 修饰符声明裸汇编函数（见[第 25 章](#25-asm-裸汇编函数)）。

### 6.2 访问修饰符

| 修饰符 | 可见范围 |
| --- | --- |
| `public` | 公共访问 |
| （空） | 同 package 访问 |
| `private` | 同 namespace 访问 |
| `self` | 该文件内访问 |

### 6.3 性质修饰符

| 修饰符 | 说明 |
| --- | --- |
| `final` | 该方法不允许被子类重写 |
| `abstract` | 该方法必须被子类重写，且父类不提供默认实现 |
| （空） | 该方法可以被重写，且提供默认实现 |

### 6.4 可变参数

入参支持 `T...`，表示接收 `T[]` 数组。

```mortise
void log(char[] fmt, s32... args) { ... }
```

---

## 7. 类

### 7.1 类种类与声明

```
[权限修饰符] [性质修饰符] <类种类> <类名>[<T>泛型] [extends <父类>] [implements <接口类>[, ...]] { ... }
```

**类种类**：

- `class` — 普通类（所有权类型，移动语义）。
- `copy class` — 复制类（值语义，Rust `Copy`）。
- `interface` — 接口类（只声明方法签名，无实现，见[第 7.2 节](#72-接口类-interface)）。
- `abstract` — 抽象类（可含抽象方法，不可直接实例化，见[第 7.3 节](#73-抽象类-abstract)）。
- `enum` — 枚举类（Java 语义，见[第 7.4 节](#74-枚举类-enum)）。

**性质修饰符**：

- `final` — **不可被继承**（类上）。
- `abstract` — **不可直接实例化**（可被继承）。
- `final` 与 `abstract` **互斥**，不可同时出现；同时出现为编译错误。

**权限修饰符**：`public` / 空 / `private` / `self`。

```mortise
final class String { ... }        // 不可被继承
abstract class Shape { ... }      // 不可直接实例化，可被继承
```

### 7.2 接口类 `interface`

```
[权限修饰符] [final] interface <接口名> extends <父接口>[, ...] {
    <返回值> <函数名>([入参]);   // 无权限/性质修饰符，隐式 public abstract
}
```

- 接口类只声明方法签名，**无实现体**。
- 接口之间用 `extends` 继承（可多继承接口）；**接口不 `implements` 其它接口**（`implements` 只用于 `class` / `enum`，见[第 7.5 节](#75-实现接口-implements-与-override)）。
- 接口方法**不带权限/性质修饰符**，隐式为 `public abstract`。

```mortise
public final interface Drawable {
    s32 area();
    void draw();
}
```

### 7.3 抽象类 `abstract`

```
[权限修饰符] [final] abstract <类名> extends <父类> {
    abstract <返回值> <函数名>([入参]);   // 抽象方法：无体，子类必须实现
    <返回值> <函数名>([入参]) { ... }     // 普通方法：有体
}
```

- 抽象类**不可直接实例化**，必须被继承。
- **抽象方法**（以 `abstract` 修饰、只有声明没有体）**必须被子类实现**（子类用 `override` 提供实现）；抽象类自身不提供实现。
- 抽象类中**非 `abstract` 的方法**必须有实现体（与普通类一致）。
- `abstract` 既是类修饰符也是方法修饰符。

```mortise
public abstract class Shape {
    abstract s32 area();          // 子类必须实现
    void describe() { ... }       // 普通方法，有体
}
```

### 7.4 枚举类 `enum`

```
[权限修饰符] [final] enum <枚举名> extends <父枚举> implements <接口类>[, ...] {
    <常量>[, ...],
}
```

- 模仿 **Java 枚举**语义。
- `extends` 只能是枚举类；子类**自动继承父类成员**。
- **枚举常量是实例**（非静态成员），可带关联数据、可实现接口。
- 常量可带值：`Success = 0, Error = 1`；可带关联数据：`Error("msg")`（对应枚举构造器入参）。

```mortise
public final enum Status extends BaseStatus implements Drawable {
    Success = 0, Error = 1,
}
```

### 7.5 实现接口 `implements` 与 `override`

`class` / `enum` 通过 `implements <接口类名>` 声明实现某接口类，并用 `override` 提供每个接口方法的实现（`implements` **不用于接口类**，接口之间只用 `extends`）：

```
class <类名> implements <接口类名> {
    override <接口类>::<接口方法> <返回值> <函数名>([入参]) { ... }
}
```

- `override` 后是 `<接口类>::<接口方法>`；**函数名可不同于接口方法名**。
- 新函数**继承接口方法的权限级别**（接口方法隐式 `public`，故实现函数为 `public`）。
- 目标按**签名唯一匹配**：接口可以声明多个同名重载方法；`override` 的形参类型列表必须与其中之一完全一致，接口没有匹配签名时报错，多个同名方法无法唯一确定时报歧义（见[第 7.13 节](#713-方法顶层函数重载)）。
- 目标按**显式写出的接口名 + 签名**定位：实现类同时通过 `implements` 带了别的同签名接口契约时，不按 `implements` 顺序猜测目标。

```mortise
class MyRenderer implements Renderer {
    override Renderer::draw u32 paint(u32 id) { ... }
}
```

### 7.6 字段

字段以 `self` 前缀声明，表示该字段**仅文件内可见**（即私有字段）。

```mortise
self char[]* text;   // 私有字段，仅本文件内可见
```

> **`self` 是权限级别修饰符，与 `this` 不同。** `self` 只表示可见范围（文件内），不表示"当前实例"。

### 7.7 实例成员访问

- `this.xx`：访问**当前类**中的成员（字段或方法）。
- `namespace.xx`：访问**同一 namespace** 下非 `self` 修饰的成员。
- `C.m(...)`：调用类 `C` 的**静态方法**（见[第 7.14 节](#714-静态方法)）；静态方法只经类名调用，`obj.m(...)` 不匹配静态方法。

```mortise
class Foo
{
    self s32 count;

    void inc()
    {
        this.count = this.count + 1;   // this 访问当前实例成员
    }
}
```

### 7.8 构造函数

```
<类名>([入参]) { ... }
```

- 若构造函数无入参，可省略括号：`String s = new String;`。
- **构造器可以重载**：同一类里可以声明多个同名构造器，按形参类型列表区分；`new C(实参)` / `C(实参)` 按实参的静态类型选定一个构造器（见[第 7.13 节](#713-方法顶层函数重载)）。
- **隐式 `super()`**：子类构造器不写 `super(...)` 时，编译器隐式调用父类的**无参**构造器 —— 因此父类必须声明（或隐式拥有）一个可访问的无参构造器；父类只有带参构造器时，子类每个构造器都必须显式写 `super(实参)`（见[第 7.10 节](#710-继承与-super)）。

```mortise
String()
{
    text = memory::alloc(8);
    if (text == null) throw OutOfMemoryExpection;
}
```

### 7.9 析构函数

```
~<类名>() { ... }
```

析构函数在对象生命周期结束时被调用，用于释放资源。

```mortise
~String()
{
    memory::free(text);
}
```

### 7.10 继承与 `super()`

```
class <类名> extends <父类> { ... }
```

- **只允许继承一个父类**（单继承）。
- 子类构造器通过 `super(...)` 调用父类构造器：
  - `super()` 必须是子类构造器的**第一条语句**（非首条报错）。
  - 子类构造器**不写** `super()` 时，编译器**隐式插入** `super()`（调用父类无参构造器）。
  - 父类**没有可访问的无参构造器**时 → 编译期错误。
  - `super(实参)` 调用父类指定构造器。

```mortise
class Child extends Parent
{
    Child()
    {
        super(...);
    }
}
```

### 7.11 转换 `from` / `transform`

`transform` / `from` 是**上下文关键字**（见[第 2.3 节](#23-关键字)）：只在类成员的声明位置按下面的形态识别；其它位置是普通标识符（可作返回类型、字段 / 变量 / 方法 / 类名）。两者都要求方法体（接口里只有 `iteration` 允许无体声明，见[第 7.12 节](#712-迭代协议iteration)）。

**`transform`**：从本类转换为目标类型。

```
transform <类型>
{
    return v;   // v 表示 this.value（本类实例）
}
```

- 体内 `v` 即 **`this`**（本类实例），可直接访问其字段/方法，或直接 `return <表达式>`。

```mortise
transform char[]
{
    return *text;   // text 即 this.text
}
```

用法：`char[] text = a;`（`a` 为 `String`）。

**`from`**：从源类型构造本类。体内二选一：

```
from <类型> <变量>
{
    construct v1, v2, v3;          // ≡ return new <本类>(v1, v2, v3);
    // 或
    return new <本类>(v1, v2, v3);
}
```

- `construct v1, v2, v3;` 是 `return new <本类>(v1, v2, v3);` 的简写，实参数量与构造器入参一致。
- `v1, v2, v3` 是 **`this` 的字段**（`this.value1, this.value2, this.value3`），数量与构造器入参一致。
- 源变量 `<变量>` 在体内可用（作为局部变量）。

```mortise
from s32 v
{
    construct v;                 // ≡ return new Point(v, 0);
}
```

用法：`String a = "";`。

### 7.12 迭代协议 `iteration`

**`iteration <元素类型>`** 声明本类**可以被 `foreach` 遍历**。实现体必须返回该元素类型的数组：

```
iteration <元素类型>
{
    return <T[] 表达式>;
}
```

- 一个类**至多一个** `iteration`（遍历方向唯一）。
- 实现体返回的数组是**借用视图**：通常直接 `return this.items;`，不拷贝、零分配。
  迭代期间修改容器使该视图失效 —— 见下方借用规则。
- 接口可**纯声明**（无方法体），实现类必须提供实现：

```
interface Iterable<T>
{
    iteration T;            // 声明：可迭代出 T；实现必须返回 T[]
}

class Bag implements Iterable<s32>
{
    self s32[] box;
    override iteration s32 { return this.box; }
}
```

- 接口里的 `iteration` 是**虚方法**（虚表槽名 `__iteration`），因此通过接口静态类型遍历会分派到实现类的版本。
- `iteration` 是**上下文关键字**（见[第 2.3 节](#23-关键字)）：只在类 / 接口成员起始位置按声明形态识别（`iteration T { ... }` / 接口纯声明 `iteration T;` / `override iteration ...`）；其它位置是普通标识符（可作变量 / 字段 / 方法 / 类名）。
- 同一个类里 `iteration` 与 `transform` / `from` 无冲突；`transform` / `from` 仍是**编译期静态解析**。

用法：`foreach (s32 x in bag) { ... }`（`bag` 为 `Bag` 或 `Iterable<s32>`）。

**借用规则（Rust 式）**：`foreach (x in coll)` 对 `coll` 取**不可变借用**，循环体内对 `coll` 的写操作
（下标赋值、字段赋值、方法调用、`++`/`--`、取可变引用）是编译错误：

```
cannot modify 'coll' while iterating over it (foreach takes an immutable borrow of the collection, Rust-style)
```

需要边遍历边修改时，先复制到临时数组再遍历副本。

`iteration` 返回的数组是**借用视图**：`foreach (T x in bag)` 按借用语义遍历（见[第 11 章](#11-控制流)）；按值消费只适用于数组 place 加 `move` 或临时数组，`iteration` 结果本身不能被 `move`。

### 7.13 方法/顶层函数重载

同一作用域里可以声明多个**同名**函数/方法/构造器，只要**形参类型列表**不同；调用点在编译期按实参的**静态类型**选定唯一目标。重载适用于：

- **类成员**：普通方法、构造器、`override` 实现（见[第 7.5 节](#75-实现接口-implements-与-override)）；
- **顶层函数**：命名空间函数、无 namespace 的文件局部函数、`import` 进来的函数、预编译库导出的函数（见[第 6.1 节](#61-声明)）。

`main` 是程序唯一入口，**不可重载**：出现第二个 `main` 一律报重复入口。

**签名**：重载签名 = 按顺序排列的形参类型列表。

| 规则 | 说明 |
| --- | --- |
| 返回类型不参与签名 | 同名、同形参类型、仅返回类型不同 ⇒ 重复声明 |
| `final` 不入签名 | 形参的 `final` 只表示不可变借用，`final T&` 与 `T&` 是同一签名 ⇒ 重复声明 |
| 可变参数是不同签名 | `T... xs` 与 `T[] xs` 是不同签名，可同时声明；调用时 `T...` 版本只在固定形参版本都不匹配时参与选择 |
| 类型实参 | 泛型类按**声明**的形参类型计算签名（含类型参数名），不按特化后的类型；`require` 约束不参与签名 |

**允许的重载**

| 场景 | 说明 |
| --- | --- |
| 类内方法 | 普通类 / 抽象类 / 枚举类里同名、形参类型列表不同的多个方法 |
| 接口方法 | 接口可以声明多个同名重载方法，实现类逐个实现 |
| 构造器 | 同一类里多个同名构造器；`new C(...)`、`C(...)`、`throw C(...)` 与 `super(...)` 都按实参选定 |
| 继承来的重载 | 子类可以新增与父类同名的重载；调用点同时看到基类候选 |
| 覆写与重载共存 | 同名**同签名** = 覆写（返回类型须一致）；同名**不同签名** = 新重载，不是覆写 |
| `super.m(...)` | 父类候选里按重载解析选定目标 |
| 命名空间函数 | 同一 `(package, namespace)` 下同名、形参类型列表不同的多个顶层函数（跨文件的同 namespace 函数也属于同一重载集合） |
| 文件局部函数 | 同一文件内（无 namespace）同名、形参类型列表不同的多个顶层函数；不同文件互不影响 |
| `import` | 导入一个函数名时**同一 `(package, namespace, name)` 的全部重载一起导入**，不视为歧义；不同命名空间的同名函数才按既有规则报歧义 |
| 库导出函数 | 预编译库的每个重载各导出一条 `fn` 记录（符号带签名键），消费侧把同名的多条 `fn` 当作重载候选（ABI 5 沿用，见[第 15.4.4 节](#1544-mortise-元数据内容)） |

**跨库重载限制**：同一 `(package, namespace)` 在已加载的预编译库中已导出同名函数时，本地在**同一命名空间**再声明同名函数一律拒绝（**即使形参签名不同**）—— 跨单元无法协调重载符号后缀，链接会撞符号。需要扩展重载集合时，把相关声明放回库源码重编，或让它们在同一编译单元内定义。

**禁止的重载**

| 场景 | 结果 |
| --- | --- |
| `main` | 不可重载：任何第二个 `main` 都报重复入口 |
| 仅返回类型不同 | 同一签名 ⇒ 重复声明 |
| `final T&` 与 `T&` | 同一签名 ⇒ 重复声明 |
| 枚举构造器 | 枚举至多一个构造器（关联数据常量按它校验，见[第 7.4 节](#74-枚举类-enum)） |
| 泛型方法 | 语言不支持泛型方法（见[第 9 章](#9-泛型)） |

> 顶层函数与类成员的重载判定彼此独立：同一作用域内「同名同名 + 同签名」是重复声明，「同名不同签名」是重载；顶层函数与类 / 枚举 / 接口 / 注解同名仍按既有跨种类重名规则报错。

**重载解析**：按实参的静态类型分三期，前一期无解才进入下一期。

顶层函数调用的候选集合：当前文件（同 `decl_file`）的局部函数、当前 namespace 内可见的函数（自身 namespace 或 `import` 覆盖）、限定调用 `ns::f` / `ns.f` 所指 namespace 内的全部重载、`import` 进来的全部重载，以及预编译库导出的同名函数。只有一个候选时走既有调用检查路径（行为不变）；多个候选时按三期解析。

1. **精确期**：实参静态类型与形参类型完全相同（类型身份一致、个数相同、非可变参数）。唯一命中即选中。
2. **兼容期**：每个实参都能隐式转换到对应形参（含位置表达式 → `T&` 的隐式借用与 `null` 规则）。多个候选时按「更具体」消去：`A` 优于 `B` 当且仅当每个位置 `B` 的类型都能转换到 `A` 的类型、且至少一个位置类型不相同。
3. **变参期**：只有前两期都无解时才考虑可变参数候选，尾部实参逐个按元素类型兼容。

解析结果：

- 没有匹配候选 ⇒ 编译错误（列出实参类型与候选签名）。
- 多个同样最优 ⇒ 歧义错误；用**显式转换**确定目标，例如 `f((s32) x)`。
- 实参按源码顺序**只求值一次**，重载解析不引入额外副作用。
- 顶层函数无匹配 / 歧义的诊断：`no overload of 'f' matches the argument types (...)`、`ambiguous call to overloaded function 'f' (candidates: f(s32), f(char))`。

**实现与覆写的额外约束**

- 一个类同时实现的两个接口声明了**同签名**方法时，返回类型必须一致；不一致是编译错误（`conflicting interface contracts for '<方法>(<形参类型>)': …`）。
- 同一个泛型接口不得用**不同实参列表**重复实现（`class C implements I<s32>, I<s64>` 非法：一个虚表槽无法承载两份实现）。
- `override` 的实现名与祖先类方法**同名同签名**时，该实现同时接管祖先虚表槽（经基类引用分派到最派生实现），返回类型必须与祖先声明一致；祖先方法是 `final` 时不得覆写。

```mortise
package demo.overload;

class Base {
    public s32 hits;
    public Base() { this.hits = 0; }
    public Base(s32 seed) { this.hits = seed; }
    public s32 add() { this.hits = this.hits + 1; return this.hits; }
    public s32 add(s32 v) { this.hits = this.hits + v; return this.hits; }
}

class Derived extends Base {
    public s32 tag;
    public Derived() { super(); this.tag = 0; }
    public Derived(s32 v, s32 t) { super(v); this.tag = t; }   // 构造器重载 + super(实参) 选定父构造器
    public s32 add(s32 v) { return super.add(v) + 100; }       // 同签名：覆写
    public s32 add(s32 a, s32 b) { return this.add(a + b); }   // 不同签名：新增重载
}

s32 main() {
    Base b = new Derived(2, 7);
    if (b.add(3) != 105) return 1;    // 虚分派到覆写版本：super.add(3) = 5
    if (b.add() != 6) return 2;       // 从父类继承的 add()：6
    Derived d = new Derived();
    if (d.tag != 0) return 3;
    if (d.add(1, 2) != 103) return 4; // add(3) → 覆写版本 → 103
    return 0;
}
```

**顶层函数重载示例**（命名空间函数与文件局部函数）：

```mortise
package demo.overload;

namespace out;

void show(s32 v) { /* 十进制整数 */ }
void show(char[] s) { /* 字符串 */ }
void show(bool v) { /* 布尔 */ }

s32 main() {
    show(1);          // 精确期：show(s32)
    show("hi");       // 精确期：show(char[])
    show(true);       // show(bool)
    return 0;
}
```

### 7.14 静态方法

`static` 是**上下文关键字**（见[第 2.3 节](#23-关键字)）：只在类成员的修饰符位置按声明形态识别，其余位置是普通标识符。它不进入保留字表，不新增保留字，也不提升 edition。声明形如：

```text
[权限修饰符] [static] [性质修饰符] [#asm] <返回类型> <方法名>([入参]) { 方法体 }
```

`#asm`、权限修饰符与 `static` 可交错书写（`public static`、`static public`、`static #asm`、`#asm static`、`public #asm static` 均按同一成员解析）；权限修饰符 / 属性的其它规则与[第 7.6 节](#76-字段)、[第 7.13 节](#713-方法顶层函数重载)、[第 25 章](#25-asm-裸汇编函数)一致。

**允许的对象与拒绝的组合**

| 对象 / 组合 | 结果 |
| --- | --- |
| `class`、`copy class`、`abstract class` 的方法 | 允许 |
| `interface`、`enum` 的方法 | 拒绝：`static methods are not supported in interface '<名>' yet` / `static methods are not supported in enum '<名>' yet` |
| 字段（`static s32 v;`） | 拒绝：`static data fields are not supported yet: '<类>.<字段>' must be an instance field (only static methods are supported)`；静态数据不支持 |
| 构造器、析构器 | 拒绝：`constructors cannot be 'static'` / `destructors cannot be 'static'` |
| `transform`、`from`、`iteration` | 拒绝：`'static' cannot be applied to a 'transform' method` / `... 'from' ...` / `... an 'iteration' declaration` |
| `override` | 拒绝：`'override' cannot be 'static' (static methods do not override interface or base methods)` |
| `final`、`abstract` | 拒绝：`static method '<名>' cannot be 'final' (...)` / `... 'abstract' (...)` |
| 泛型类里的静态方法 | 拒绝：`static methods are not supported in generic class '<名>' yet` |
| 泛型静态方法（`static T f<T>()`） | 拒绝：`static method '<名>' cannot declare type parameters (static methods cannot be generic)` |
| `#section` | 仍按既有规则拒绝（`#section` 只用于顶层函数与全局数据）；`#asm` 允许 |

- 同类里**静态方法与实例方法（含 `override` 的实现名 / 接口方法名）同名一律禁止**，不区分签名：`duplicate member name '<名>' in class '<类>': a static method and an instance method cannot share a name (even with different parameter types)`。
- 静态方法之间允许**重载**：同名、形参类型列表不同合法；同名同签名仍按重复方法拒绝（规则同[第 7.13 节](#713-方法顶层函数重载)）。

**调用**

```mortise
C.m(args)                  // 类名.静态方法
ns::C.m(args)              // 命名空间限定的类名 + 点号
ns.C.m(args)               // 命名空间点号限定（每层都是命名空间）
C::m(args)                 // :: 静态访问
ns::C::m(args)             // 命名空间 + :: 静态访问
```

- 类名引用先按普通作用域规则解析：局部变量 / 形参 / 全局值遮蔽类名时，`C.m(...)` 按实例调用路径解析（局部优先）；`::` 限定路径按命名空间规则解析，忽略局部值遮蔽。
- 类符号上**只匹配静态方法**；枚举常量 `E.CONST` / `ns::E.CONST` 仍优先按枚举常量解析。
- 重载解析沿用[第 7.13 节](#713-方法顶层函数重载)的精确 / 兼容 / 变参三期；候选只来自声明类的静态方法（不沿父类链收集）。静态方法不是泛型方法，写类型实参报 `static method '<名>' of class '<类>' is not generic (remove the type arguments)`。
- `obj.m(...)` 不匹配静态方法：`method '<名>' of class '<类>' is static; call it on the class: '<类>.<名>(...)'`。
- `C.m(...)` 而类里只有同名实例成员：`class '<类>' has no static method '<名>'; '<名>' is an instance method — call it on an instance (e.g. 'obj.<名>(...)')`。
- 静态方法必须调用：`C.m` / `C::m` 作值使用报 `static method '<名>' of class '<类>' must be called on the class: '<类>.<名>(...)'`。
- 裸标识符不解析静态方法（`h()` 只查顶层函数 / 局部值）：同类有静态 `h` 时报 `static method 'h' of class '<类>' must be called on the class: '<类>.h(...)'`。
- `C.v` 而 `v` 是实例字段 / 实例方法：`'<类>.<名>' — '<类>' is a class, not a value; '<名>' is an instance member of class '<类>' — access it through an instance`；类里没有该静态方法时报 `class '<类>' has no static method '<名>'`。静态数据不存在。
- **继承**：v1 不继承静态方法。`Sub.m()` 而静态 `m` 声明在 `Base`：`class 'Sub' has no static method 'm'; static method 'm' is declared in base class 'Base' and is not inherited — call 'Base.m(...)'`。静态方法不参与虚表、`override` 与抽象方法。
- 静态方法调用不受实例调用限制（无需实例）；仍按声明处可见性检查：`private static` 按同 namespace、`self static` 按同文件，跨文件不可见时报 `static method '<名>' of class '<类>' is not accessible from this file (...)`。

**方法体语义**

- 静态方法体内**没有 `this`、没有 `super`**：使用报 `'this' is not available in a static method (access an instance through an object)` / `'super' is not available in a static method` / `'super(...)' is not available in a static method`。
- 没有隐式实例成员：裸字段名不解析为当前类的实例字段（按普通作用域继续找局部 / 顶层 / 全局）；读或写裸实例字段报 `instance field '<名>' of class '<类>' is not available in a static method; access it through an object`。
- 实例字段 / 实例方法经**显式对象表达式**访问：`C c = new C(...); c.x; c.m();`。当前类上下文保留：静态方法内 `new C` 后按同类规则访问 `private` / `self` 实例成员与静态成员仍合法。
- 可调用顶层函数、访问 `global` 数据、调用其他静态方法（写 `C.helper()`；裸 `helper()` 不解析）、使用局部变量 / 形参 / `new` / 异常 / 控制流等常规语句。
- 静态方法可递归（`C.fact(n - 1)`）；可以返回拥有类对象（`return new C(...)`），所有权按普通函数返回值处理。

**码生与元数据**

- 静态方法编译为**普通全局函数**：无隐藏 `this`，参数按 SysV 从 `rdi` / `xmm0` 起；符号沿用实例方法的 mangle 与签名键：`<类符号>_<方法名><签名键>`（如 `demo$stat$statlib$C_add$s32$s32`）。同名静态 / 实例禁止，符号不与实例方法冲突。
- 调用点是普通直接 `call`；对象布局、虚表、构造 / 析构、调用约定与 ABI 不变。静态方法不占虚表槽，不进入 `vtb` 槽数。
- `#asm` 静态方法按裸汇编函数发射：无序言 / 尾声 / `this`，同样无隐藏 `rdi`，参数按 SysV 从 `rdi` 起，符号同静态方法规则。
- 库元数据新增**增量行类型** `smth`（ABI 仍为 5；旧读取器忽略未知行，见[第 15.4.4 节](#1544-mortise-元数据内容)与[第 18.5 节](#185-元数据-abi)）：

```text
smth <类> <名字> <符号> <返回类型> <形参个数> <可见性> <签名键> [<形参类型>...]
```

  `mth` 行与既有 `kind` 保持不变（静态方法不写 `mth`）；`cls` 的 `nmethod` 统计本类全部方法类成员（含静态方法）。形参类型内联在同一行（不跟 `param` 行）；可变参数写成 `...<元素类型>`。
- `--lib` 消费方从类符号解析 `C.m()`（重载、可见性、跨库调用运行）；静态方法符号在对象 / 共享库中全局可见，并被 `ext` 记录。库单元 `--obj` / `--shared` 元数据包含 `smth` 行；应用单元 `--emit` / `--elf` 自动包含静态方法定义。
- `--gc`：静态调用边保留被调静态方法并保留声明类（类从未实例化也可调用）；静态方法不因未实例化被裁；未使用的 `private static` 按既有 `private` 方法规则裁剪，并在 `--warnings` 下报 `private method '<类>.<名>' is never used`。

**当前限制**

- 仅静态方法；没有静态字段 / 静态数据，没有静态构造器 / 析构器 / 转换 / 迭代协议。
- 静态方法不继承、不可覆写、不抽象、不占虚表、不参与接口契约；`Sub.m()` 只查 `Sub` 自己声明的静态方法。
- 泛型类内不能声明静态方法，静态方法自身不能带类型参数。
- 静态方法不是一等值（不能取函数地址 / 作为回调传递）；回调位置仍用顶层函数。
- `#section` 不适用于方法（含静态方法）。
- `smth` 行形参内联，受元数据单行长度上限约束（读取方 1024 字节，与 `mth` / `fn` 同一规则）；超长静态签名需拆分或缩短类型名。
- 自持原型：`compiler/selfhost/parser.mortise`、`symbols.mortise`、`sema.mortise`、`libmeta.mortise` 已支持静态方法解析、调用解析、诊断与 `smth` 读写；`codegen.mortise` 尚未支持类与静态方法运行期，GC 运行期由 C 版覆盖；见 [docs/13](docs/13-自持编译路线图.md)。

---

## 8. 系统调用与服务

> **原设计已撤销**：早期规范曾设计「系统调用/服务 API 用接口类表达、系统调用号由 `.lib` 承载、
> 应用层永不接触系统号」。该设计未落地，也不再保留。

当前实现口径：

- 语言层不提供系统调用声明语法（无 `syscall` / `implement` 关键字）；系统调用由**平台库**封装。
- Tenon 平台库（`mortise.tenon.*`，位于 Tenon 仓库）用内建 `sys::invoke(nr, a1..a6)` 发起调用；
  系统号来自 `user/syscall.h` / `kernel/include/syscall.h`（`SYS_*` 常量）。
- 系统调用 ABI（6 个 `u64` 参数、`rax` 传号、返回 `u64`）见[第 15.3 节](#153-系统对接tenon)；
  `sys::invoke` 用法见 [08 §3.3](../docs/08-内置注解与标准库.md#33-syswrite--sysread--sysgetpid--systime--syssleepmslinux-宿主调试原语)。
- 应用层通过平台库高层函数使用系统能力；`sys::invoke` 仅作平台库的底层通道。
- 窗口程序与 display_service 之间**不是** Mortise 接口类标准，而是 **IPC + 共享内存** 的 wire protocol：
  Tenon 的 `desk_msg_t`（`object_id`/`opcode`/`size`/`data`）+ `SYS_SEND`/`SYS_RECV` + `SYS_SHM_*`；
  第三方 display_service 只需实现该协议，Mortise 侧客户端绑定为 `mortise.tenon.desk`（Tenon 平台库）。

## 9. 泛型

### 9.1 类型参数

```
class <类名><T> { ... }
```

```mortise
class List<T>
{
    self T[] items;
}
```

### 9.2 约束

- 类型参数默认**无约束**（可为任意类型，含内建标量、`copy class` 复制类型、所有权类）。
- 用 `require` 声明**要求**（要求 = 通常所说的上界）：类型实参必须**名义上**满足每一条要求。

```
class <类名><T require <要求1> & <要求2>, U require <要求3>> { ... }
```

```mortise
interface Named { s32 name(); }
interface Tagged { s32 tag(); }

class SortedList<T require Comparable> { ... }
class Registry<K require Key & Hashable, V require Named & Tagged> { ... }
```

- **逗号**分隔多个类型参数；**`&`** 连接同一参数的多个要求（`<T require A & B, E require C>`）。
- 要求是**名义上界**：类要求按继承链判定；接口要求按 `implements` 判定（含接口继承闭包）；基础类型要求按类型身份**精确匹配**。不做结构匹配。
- 每个参数**至多一条非接口要求**（类 / 枚举 / 基础类型）；**接口要求不限条数**。
- **重复要求报错**（`duplicate requirement 'A' for type parameter 'T'`）；**不做自动归一化 / 去重** —— 接口之间的包含关系（如 `interface A extends B`）不会自动合并，写 `T require A & B` 就是两条要求。
- 多个非接口要求报错：`type parameter 'T' has more than one non-interface requirement ('B' and 'C'); at most one class/enum/basic type is allowed, interfaces are unlimited`。
- 要求类型**不允许 `*` / `&` / `[]` 后缀**（不能要求指针 / 引用 / 数组类型；诊断：`requirement must be a class, interface, enum or basic type (got a pointer type)` / `… (got an array type)` / `… (got a reference type)`）。
- 经类型参数访问成员时**沿全部要求查找**；同一成员名在多个要求里出现且来自不同所有者时报歧义。
- 旧写法 `T require X` **不再接受**，报**迁移错误**（提示改写成 `T require X`）。

```mortise error
class Box<T extends Base> { ... }
```

错误文本：`parse error: the old generic bound syntax '<T extends X>' is no longer supported; use '<T require X>' (multiple constraints: '<T require A & B>')`

### 9.3 显式实例化声明

库单元可以用 `instance` 主动补充泛型实例化 —— 库对外可用的实例集合 = 库自身用到的
∪ 出现在导出字段/签名里的 ∪ 显式声明的：

```
instance Holder<u64>;
instance Pair<Holder<s32>, u64>;
```

- 只在**库单元**有效：`library namespace <名>;` 声明的单元，或按[第 15.4.1 节](#1541-产物与声明)
  推断为库的单元（无 `main`）。其它单元里写 `instance` 是编译错误。
- 该实例被强制特化，随普通类定义写进 `.lib` 元数据（见[第 15.4.4 节](#1544-mortise-元数据内容)），
  消费方按单态化名复用，无需库源码。
- 支持多个类型实参与嵌套类型实参；嵌套的内层实例一并被特化。
- 重复声明同一实例是幂等的。
- 类型检查与普通类型使用一致：未知类型、缺少或多余的类型实参、上界不满足、目标不是泛型类
  都是编译错误。
- 该声明只决定库预编译哪些实例；不含 `instance` 的库仍按前两类（自身用到 / 导出声明出现）自动特化。

---

## 10. 内存管理

Mortise 采用 **Rust 所有权机制** 作为自动内存管理，裸指针则手动管理。

### 10.1 所有权机制（普通类型）

**普通类型**（`class` 实例）采用 **Rust 所有权模型** 自动管理：

- **所有权**：每个普通类型值有唯一所有者，作用域结束时自动析构 `~Class()`，无需手动释放。
- **移动语义**：赋值或传参时**移动所有权**，旧绑定失效。
- **借用**：通过 `&` 借用访问而不转移所有权（见[第 3.3 节](#33-指针与引用)），由编译期借用检查保证安全性。
- **无手动 `free`**：普通类型由所有权机制自动释放，不调用 `memory::free`。
- **数组字面量**：`new T[]{...}` 产生的堆数组由持有它的变量拥有；元素是拥有类时随数组释放逐元素析构（见[第 3.2 节](#32-数组)）。

### 10.2 所有权细则

#### 1. 移动所有权

| 场景 | 规则 |
| --- | --- |
| 赋值 `b = a` | 所有权从 `a` 转移至 `b`，`a` 之后不可使用 |
| 传参 `f(a)` | 所有权从实参转移至形参，实参之后不可使用 |
| 函数返回 `return a;` | 所有权从局部转移至调用处 |

使用已移动的变量是**编译错误**。

```mortise
Foo a = new Foo;
Foo b = a;      // a 的所有权移至 b
// a.method();  // 错误：a 已被移动，不可再使用
```

```mortise
void consume(Foo f) { /* 拥有 f 的所有权 */ }

Foo x = new Foo;
consume(x);     // 所有权移至形参 f
// use(x);      // 错误：x 已被移动
```

#### 2. 借用（不转移所有权）

借用通过 `&` 建立，不转移所有权；借用期间原所有者仍在但受借用规则约束。

- **借用默认可变**（与变量默认可变一致）。对同一对象，同一时刻只允许**一个可变借用**或**任意多个不可变借用**，二者互斥。
- **不可变借用**以 `final Foo&` 声明：只读，可多个并存。
- 借用期间不可移动原值。

```mortise
void read(FinalFoo& f) { ... }   // final 借用：只读，可多并存
void write(Foo& f) { f.setX(1); } // 默认可变借用：独占

Foo v = new Foo;
Foo& ref = v;      // 可变借用
read(v);           // 错误：可变借用存在时，不可再建不可变借用
```

> 注：具体借用检查的细节（可变 / 不可变借用规则）与 Rust 一致，见[第 3.3 节](#33-指针与引用)。

#### 3. 析构时机

所有者离开作用域时，自动调用析构函数 `~Class()` 释放资源。普通类型不调用 `memory::free`。

### 10.3 裸指针（手动管理）

**指针类型**（不参与所有权管理的裸指针，如 `char[]*`、外部/C 交互原始指针）：由程序员**手动管理**。

- 分配：`memory::alloc(size)`。
- 释放：`memory::free(ptr)`。
- 裸指针不参与所有权 / 借用检查，需程序员保证正确释放。

```mortise
// String 类采用所有权机制自动管理；其内部 char[]* 是裸指针，需手动释放
final class String
{
    self char[]* text;

    String()
    {
        text = memory::alloc(8);              // 手动分配裸指针缓冲
        if (text == null) throw OutOfMemoryExpection;
    }

    ~String()
    {
        memory::free(text);                   // 裸指针在析构函数中手动释放
    }
}
```

> 规则：**普通类型采用 Rust 所有权机制自动管理**，**裸指针手动管理**。裸指针不参与所有权 / 借用检查。

### 10.4 复制类型 `copy class`（句柄 / 值类型）

所有权机制下，**普通 `class` 是所有权类型**：赋值/传参即移动，值只能被消费一次。但系统中常有一类**轻量、非持有的句柄/标识**（如 `Fd`、`Token`、`Slot`）——它们只是对**别处托管的对象**的表达（通常是一个 `u32`/`u64` 整数），本身**不拥有任何内存**。

这类类型用 **`copy` 修饰符**声明为**复制类型**，语义等价于 Rust 的 `Copy`：本应发生的"移动"被改为**拷贝**，因此原值仍可用。

```mortise
copy class Token
{
    self u32 id;

    void refresh() { ... }
    void attach(Widget& c) { ... }
}
```

`copy class` 表示：**赋值 / 传参 / 返回 = 拷贝而非移动**，原值与副本都有效。`copy` 是类修饰符，可与其它修饰符组合（如 `final copy class Widget`：不可继承 + 可复制）。

```mortise
Token mainToken = new Token;
Token copy = mainToken;   // 拷贝，两者都可用
mainToken.refresh();      // 原值仍有效
```


**规则：**

- **复制类型（`copy class`）**：赋值 / 传参 / 返回 = **拷贝**（成员级浅拷贝），无"被移动后失效"。适用于句柄、id、坐标、小型值对象。
- **所有权类型（`class`）**：赋值 / 传参 / 返回 = **移动**，原值失效。
- **允许的字段**：内建标量（`u8`~`u64`、`s8`~`s64`、`f32/f64`、`usize/ssize`、`char`、`bool`）、其它 `copy class` 类型、裸指针 `T*`（平凡可复制）。
- **禁止的字段**：所有权 `class` 字段、`copy class` 内的数组（数组拷贝语义尚未定义）——出现即编译错误。
- **析构**：复制类型不得拥有资源，因此**不定义析构函数**（或为平凡析构）；拷贝后不会有副作用清理。
- **本质**：复制 = 按成员逐位拷贝，代价低廉（几个机器字），因此被频繁跨进程传递也没有所有权开销。

> **结论**：句柄/标识类型声明为 **`copy class`（复制类型）** 后，赋值是拷贝而非移动，不存在"被消费一次后失效"的问题。

---

## 11. 控制流

支持以下控制流语句：

| 语句 | 说明 |
| --- | --- |
| `if (条件) { } else { }` | 条件分支 |
| `for (初始化; 条件; 步进) { }` | 计数循环 |
| `while (条件) { }` | 条件循环 |
| `foreach (T 变量 in 集合) { }` | 按借用视图遍历集合（Rust 式不可变借用） |
| `foreach (T 变量 in move 数组) { }` | 按值消费一个数组 place（循环后数组变量失效） |
| `switch (表达式) { case ...: default: }` | 多分支 |
| `break` | 跳出循环 / switch |
| `continue` | 跳过本次循环 |
| `return [值]` | 返回 |

```mortise
for (s32 i = 0; i < 10; i++)
{
    if (i == 3) continue;
    if (i == 8) break;
}

foreach (char c in text)
{
    // ...
}

switch (code)
{
    case 0: break;
    case 1: break;
    default: break;
}
```

**按值遍历**：`foreach (T x in move arr)` 消费数组变量 `arr`（循环后 `arr` 失效）；循环变量拥有元素（拥有类按值移动，可在体内再 `move` 给容器）。集合是**临时数组**（`new T[]{...}` 字面量、运行时长度 `new T[n]`、返回新建堆数组的调用）时**自动按值消费**，无需写 `move`。被消费的数组在正常结束以及 `break` / `continue` / `return` / `throw` 路径上释放尚未遍历的元素并释放数组块。

**借用遍历**：`foreach (T x in coll)`（变量 / 字段 / 形参 / `iteration` 结果的数组视图）不拥有元素：循环体内只能读取与借用，从元素 `move` 出所有权报 `cannot move out of borrowed content`；循环期间修改集合沿用既有借用检查。

`move` 的操作数必须是数组 place（`T[]`）：对 `List` / 接口或非数组使用报 `move requires an array value; iterate a List by reference`；操作数不是 place（表达式结果）报 `move requires an array variable or field (a place), not a computed value`。

---

## 12. 异常处理

采用 C++ 风格的 `try/catch/throw` 异常机制。

**抛出**：`throw <异常类型>;` 或 `throw <异常类型>(参数);`。抛出的异常是**类实例**（所有权类型），按值移动。

```mortise
if (text == null) throw OutOfMemoryExpection;
throw ValueTooLarge(s32_MAX);
```

**捕获**：`try { } catch (异常类型 变量) { }`。

- 多个 `catch` 子句从上到下匹配，命中即不再向下。
- 末尾可用 `catch (...)` 捕获其余异常（`...` 通配）。
- 可选 `finally` 块（`finally` 已定为语言一部分）：无论是否抛出都执行，用于释放非 RAII 资源。

```mortise
try
{
    String s = new String;
}
catch (OutOfMemoryExpection e)
{
    // 精确匹配
}
catch (Exception e)
{
    // 其它
}
finally
{
    // 始终执行
}
```

> 注：异常类型应派生自公共基类（如 `Exception`）。`finally` 是 C++ 的扩展，本语言**保留**，用于手工资源清理。

---

## 13. 表达式与运算符

### 13.1 运算符

| 类别 | 运算符 |
| --- | --- |
| 算术 | `+` `-` `*` `/` `%` `++` `--` |
| 比较 | `==` `!=` `<` `>` `<=` `>=` |
| 逻辑 | `&&` `\|\|` `!` |
| 位运算 | `&` `\|` `^` `~` `<<` `>>` |
| 赋值 | `=` `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` |
| 三元 | `条件 ? 值1 : 值2` |

### 13.2 成员访问

- `.`：实例成员访问；类名后的 `.` 访问静态方法（`C.m(...)`，见[第 7.14 节](#714-静态方法)）。
- `::`：namespace / 枚举常量 / 类名静态成员访问（`ns::f(...)`、`ns::C.m(...)`、`C::m(...)`）。
- `this.xx`：访问当前类中的成员。
- `namespace.xx`：访问同一 namespace 下非 `self` 修饰的成员。

```mortise
this.count = 0;              // 当前实例成员
widget.setTitle("demo");      // 实例方法
draw::refresh(widget);        // namespace 成员
s64 t = Clock::now();         // 类静态方法（等价写法：Clock.now()）
```

### 13.3 对象创建

`new <类名>` 创建对象实例。

```mortise
Widget widget = new Widget;
String s = new String;
```

**数组字面量**：`new T[]{v1, v2, ...}` 创建数组（长度由元素个数推出；空字面量 `new T[]{}` 为 `null`）。元素类型可以是拥有类，见[第 3.2 节](#32-数组)：

```mortise
String[] names = new String[]{"a", "b"};   // char[] → String 转换，数组拥有元素
String[] copy = names;                      // 移动（源 names 失效）
```

### 13.4 链式调用

方法链使用标准点号语法，逐级调用并返回对象自身。

```mortise
window
    .setTitle("myAppWindow")
    .setSizeX(100)
    .setSizeY(100)
    .setMaxSizeX(100)
    .setMaxSizeY(1001)
    .setMinSizeX(100)
    .setMinSizeY(100)
    .setLocateX(0)
    .setLocateY(0)
    .setOnClose(null);
```

---

## 14. 入口点

程序入口为 `main` 函数，返回 `s32`（退出码），接收命令行参数。

```mortise
s32 main(char** args)
{
    return 0;
}
```

**约定：**

- **参数**：`char** args`，值为以 `null` 结尾的字符串（C 风格命令行参数），数组本身以 `null` 指针结束，无需单独的 `argc`。
- **返回值**：退出码 `[0,255]`，`0` 表示成功，非 `0` 表示错误，传给内核 `SYS_EXIT`。
- 入口文件不设置 namespace（孤立文件，见[第 5 章](#5-命名空间)）。

---

## 15. 编译模型

### 15.1 注解（annotation）

注解是编译期处理的**声明式元数据 / 代码生成指令**，以 `@` 使用。语法采用声明式 `annotation`，可定义类型、带参数、并能继承组合。

> 注：**复制类型不使用注解**——它有专属关键字 `copy class`（见[第 10.4 节](#104-复制类型copy-类)）。注解仅用于代码生成 / 元数据。

#### 15.1.1 声明

```
[权限修饰符] annotation <注解名称> [extends <父注解>, ...] { 注解体 }
```

- **权限修饰符**：`public` / `private` / `self` / 空，同函数规则。
- **`extends`**：可继承一个或多个父注解，继承其全部参数与语义（可用逗号组合，用于把多个注解合成一个，如 `@Data`）。
- **注解体**：定义零个或多个**参数**（属性）。参数必须为**编译期常量类型**：字符串 `char[]`、标量（`u8`~`u64`、`s8`~`s64`、`bool`、`f64`）。
  - 参数可带默认值，使用时可省略。

```mortise
// 无参数注解
annotation Getter { }

// 带参数注解
annotation Author
{
    char[] name;
    char[] email = "unknown";
}

// 组合：Data = Getter + Setter
annotation Data extends Getter, Setter { }
```

#### 15.1.2 使用

注解是普通成员，**使用前需先 import**（见[第 4.2 节](#42-import)）。导入后按 `@<注解名称>` 使用：

```
@<注解名称>            // 无参注解，可省括号
@<注解名称>(参数 = 值, ...)   // 带参注解；有默认值的参数可省略
```

```mortise
import mortise.util.annotation.data::Data;   // 先导入注解

@Data class User
{
    self char[]* name;
    self s32 age;
}

@Author(name = "Alice")
class Foo { ... }
```

注解作用于**类 / 复制类 / 函数**等声明之前，在编译期语义阶段展开（生成代码或附元数据）。

#### 15.1.3 内置注解与生成规则

内置注解 `@Getter` / `@Setter` / `@Data` 声明在 **包 `mortise.util.annotation`**、**namespace `data`** 下，使用前需导入：

```mortise
import mortise.util.annotation.data::Getter;
import mortise.util.annotation.data::Setter;
import mortise.util.annotation.data::Data;   // 或 import mortise.util.annotation.data::*;
```

**`@Getter`**：对类每个字段生成只读访问器。

- 命名：`get` + 字段名首字母大写。`id`→`getId`，`title`→`getTitle`，`locateX`→`getLocateX`。
- 签名：`public <字段类型> get<Name>() { return this.<字段>; }`
- 对 `final` 只读字段同样生成。

**`@Setter`**：对类每个字段生成写入器。

- 命名：`set` + 字段名首字母大写。
- 签名：`public void set<Name>(<字段类型> <参数>) { this.<字段> = <参数>; }`
- 对 `final` 只读字段**不生成**（final 不可变）。

**`@Data`**：`@Getter + @Setter` 的组合，等价于 `annotation Data extends Getter, Setter`——对每个字段批量生成 getter/setter。

```mortise
@Data copy class Point { self s32 x; self s32 y; }
// 生成 getId/setId 风格：getX / setX / getY / setY
```

> 生成代码在编译期展开，行为等价于手写。其余生成能力（如构造、相等比较）作为后续扩展。

### 15.2 编译流程

**目标产物**：编译为 Tenon（x86_64）可运行的 **ELF** 可执行文件（`.elf`）或**动态库**（`.lib`，见[第 15.4 节](#154-动态库lib)），使用内核的 `user_program.ld` 链接，可被内核 ELF 加载器 `load_elf` 加载。

**编译管线**：

1. **词法**：源码 → token 流。
2. **语法**：token → AST。
3. **语义**：类型检查、符号解析（package + namespace）、泛型实例化、`@` 注解展开（代码生成）。
4. **所有权/借用检查**：按 Rust 语义检查移动与借用（见[第 10 章](#10-内存管理)）。
5. **代码生成**：AST → 目标机器码。
6. **链接**：使用 `user_program.ld`，产出 ELF。

**构建工具**：提供 `mortise` 命令行：

- `mortise build`：编译当前包/入口，产出 ELF 到 `disk.img`。
- `mortise run` / `mortise iso`：构建并交给 Tenon 运行。
- 包与命名空间用于组织源码与解析符号。

> **建议**：`mortise build` 复用 Tenon 的 Makefile 流程（见 `tenon/Makefile`、`tenon-desktop/Makefile`），把编译产物经 MUFS 写入 `disk.img`。

### 15.3 系统对接（Tenon）

Mortise 为 [Tenon 系统](../tenon)（x86_64 内核）设计，与 Tenon 的类型与 ABI 保持对齐：

**平台与指针宽度**

- 目标平台：Tenon（x86_64），指针宽恒为 64 位，对应 `uptr`/`sptr`、`usize`/`ssize` 均为 64 位。

**基本类型**

- 与 `kernel/include/types.h` 一一对应（见[第 3.1 节](#31-基础类型)）：`u8`~`u64`、`s8`~`s64`、`f32`/`f64`、`bool`、`char`、`usize`/`ssize`。

**系统调用 ABI**

- 内核 syscall 使用 **6 个 `u64` 寄存器参数**并返回 `u64`（见 `kernel/include/syscall.h` 的 `syscall_frame_type`）。
- 内建 `sys::invoke(nr, a1..a6)` 按这个 ABI 发起调用：`nr` 走 `rax`、六个参数走 `rdi/rsi/rdx/r10/r8/r9`，返回 `u64`；平台库按需截断。
- 系统调用号与 `user/syscall.h` / `kernel/include/syscall.h` 保持一致（`SYS_*` 常量）。

**常见约定**

- 字符串为 `null` 结尾的 `char[]`（C 兼容）。
- 窗口句柄、尺寸、坐标等跨层结构通常用 `u32` 表达（见 `tenon-desktop` 的 `desk.h`：`u32 win_id`、`u32 x,y,w,h`）。
- 窗口程序 ↔ display_service：`desk_msg_t` 消息（`SYS_SEND`/`SYS_RECV`）+ 共享内存（`SYS_SHM_*`，像素/事件环），
  见 `tenon-desktop` 的 `desk.h`；协议与语言无关，不是 Mortise 接口类。
- 鼠标增量、有符号局部坐标为 `s16`/`s32`。

**命名提醒**

- 内核中的 `kernel/mortise/` 模块是**内核终端行编辑模块**（`mortise_read`/`mortise_write` 系统调用的实现），与本语言的 Mortise **无关**——两者只是同名。


---

### 15.4 动态库（`.lib`）

`.lib` 是 Mortise 的动态库产物（类比 DLL/SO），预编译后安装进 Tenon 系统库目录，由程序在运行时动态绑定调用。

#### 15.4.1 产物与声明

- 一个编译单元（`.mor`）要么产出可执行文件 `.elf`，要么产出动态库 `.lib`。
- **显式声明**：`library namespace <名称>;` 明确该单元编成 `.lib`。它**同时就是本文件的 `namespace`
  声明**（见[第 5 章](#5-命名空间)），并把该 namespace 标记为**库命名空间** —— **库的身份就是它的命名空间**。
- **隐式推断**：不带 `library` 且含 `main` 入口 → `.elf`；无 `main` → 默认按 `.lib` 处理。
- 一个 `.lib` 编译单元**不应含 `main`**（库无入口），`library` 关键字可一并检查此约束。
- **一致性要求**：一个 namespace 被声明为库命名空间后，**同 namespace 的所有文件都必须用
  `library namespace` 声明**，不得与普通 `namespace <名称>;` 混用；混用报声明冲突（编译期错误）。

```mortise
// tool.mor → tool.lib（成员都在库命名空间 toolfottenon 下；库路径 = <package>.<namespace>）
library namespace toolfottenon;

public final interface Writer {
    u64 write(u32 win, char[] data);
}
...
```

```mortise
// other.mor → 同一个库的第二个文件：必须同样声明为 library（一致性要求）
library namespace toolfottenon;

public s32 helper(s32 x) { return x; }
```

```mortise
// myapp.mor → myapp.elf
package myapp;
s32 main(char** args) { ... }
```

#### 15.4.2 查找与解析

`import` 解析为点分路径后，按以下顺序查找：

1. **本工程源码目录**：若存在同名 `.mor` 且比已安装的 `.lib` 新 → 重新源码编译（源码优先）。
2. **Tenon 系统库目录**（如 `/sys/lib/`）：按包路径查 `*.lib`，读其元数据做类型检查，链接时动态绑定。
3. **均未找到** → **编译期硬错误**：`library "<路径>" not found`。

要点：

- 每个 `.lib` 内部记录自己的**规范路径**（= `<package>.<namespace>`，无 `package` 时就是 namespace 名）
  与 **ABI 版本**，编译器按此索引，而非靠裸文件名猜测。
- 缺库是编译期错误，不是运行时崩溃；应用无法偷偷链接到不存在的库。
- 可选 `--libdir <路径>` 追加应用私有库目录（在系统目录之前查找）。

#### 15.4.3 内部格式

`.lib` 为**单一 ELF 共享对象（ET_DYN, x86_64）+ 一个 `.mortise` 元数据段**，自包含、不设旁车文件：

```
ELF 头 (ET_DYN, x86_64)
  .text     代码
  .rodata   常量 / 字符串池
  .data/.bss 全局数据（`#section` 可覆盖默认节并产生自定义节）
  .dynsym/.dynstr  动态符号（loader 用）
  .mortise  Mortise 语言级元数据（自定义段，SHF_ALLOC，随 ELF 加载）
```

`.mortise` 段随 ELF 加载进内存（只读、多进程共享物理页），运行时 loader 与编译期工具链读同一份数据。其额外内存开销为元数据自身大小（典型几 KB 到几十 KB），可忽略。

#### 15.4.4 `.mortise` 元数据内容

```
.mortise
├─ 头：magic "MORTISE", ABI 版本, 目标架构(x86_64), 端序, 各子表偏移/大小
├─ 符号表   导出 API：函数/类/方法（名字已是限定名 mangle：`<package>$<namespace>$<名字>`）
│           每个符号 = 名字(方法/构造器及重载的顶层函数带重载签名键，见 §7.13) + 签名(返回/参数) + 所有权/借用标注 + 可见性(public/private/self)
├─ 类型表   规范类型定义：结构布局(字段偏移/大小/对齐)、copy-vs-move、vtable 有无
├─ 泛型实例表  库内已实例化的泛型（自身用到 / 导出声明出现 / 显式 `instance` 声明，见 9.3；外部直接复用，不重复实例化）
├─ 注解表   @Name(参数) → 目标成员（库内定义的注解可被导入方使用）
├─ 依赖清单  本库 import 了哪些 .lib（名字 + ABI 版本，供 loader 传递解析）
└─ 常量池  字符串字面量等
```

**方法条目的签名键**：方法、构造器的发射符号一律带**重载签名键**（按形参顺序的类型规范化文本，定义见[第 7.13 节](#713-方法顶层函数重载)）：方法为 `<类符号>_<方法名><签名键>`，构造器为 `<类符号>_ctor<签名键>`；析构器至多一个，仍为 `<类符号>_dtor`（不带签名键）。签名键无参数时为 `$0`，有参数时按形参顺序串接 `$<类型键>`（基础类型/类型参数名直接用名字，类用类身份，数组 `A`、指针 `P`、引用 `R`、可变参数 `V` 前缀；`final` 不入键，故 `final T&` 与 `T&` 同键）。虚表槽键为「调用名 + 签名键」；接口方法的槽键另加**接口身份前缀**（`$i$<接口身份>$<调用名><签名键>`），使两个接口声明的同名同签名方法不会互撞。

方法条目在元数据里是 `mth` 行：

```
mth <类> <kind> <名字> <槽号> <符号> <返回类型> <形参个数> <可见性> <签名键>
```

第 9 字段 `<签名键>` 对 `method` / `abstract` / `ctor` 必填，对 `dtor` / `transform` / `from` 写 `-`（这里的 `from` 是**元数据 kind 名**，属 ABI 字段，与用户语法关键字同名）；ABI 2 起缺该字段的 `method` / `abstract` / `ctor` 条目被拒绝加载（ABI 5 仍强制，见[第 15.4.6 节](#1546-版本与更新)）。

**静态方法条目（ABI 5 增量行）**：

```text
smth <类> <名字> <符号> <返回类型> <形参个数> <可见性> <签名键> [<形参类型>...]
```

- `smth` 是**新增行类型**，`mth` 行与既有 `kind`（`method` / `abstract` / `ctor` / `dtor` / `transform` / `from`）保持不变；静态方法不写 `mth`、不占虚表槽（`vtb` 槽数不变），`<符号>` 沿用 `<类符号>_<方法名><签名键>`。`cls` 的 `nmethod` 统计全部方法类成员（含静态方法）。
- 形参类型**内联在同一行**（不跟 `param` 行，避免旧读取器把未知行后的子行挂到前一条方法上）；可变参数写成 `...<元素类型>`（如 `...s32`）。
- 读取方对未知行（含旧读取器对 `smth`）整行忽略；因此 ABI 保持 **5**，不升 6。新读取方校验类存在、签名键、形参类型、静态与实例同名冲突与静态重复签名。
- `--lib` 消费方按 `smth` 解析 `C.m(...)`（重载 / 可见性 / 跨库调用）；静态方法符号在对象 / 共享库中为全局符号，被引用时进入 `ext`。库单元 `--obj` / `--shared` 元数据包含 `smth`；应用单元 `--emit` / `--elf` 自动含定义。

**顶层函数条目**：`fn <符号> <可见性> <包> <命名空间> <名字> <返回类型> <形参个数> [param…]`。同一重载集合的每个函数各写一条 `fn` 行，符号带签名键（如 `demo$math$print$s32`、文件局部 `app$f$0`）；读取侧把同 `(包, 命名空间, 名字)` 的多条 `fn` 当作重载候选。`fn` 行只列有 namespace 的可 import 函数；`export` 函数的简单符号另由 `exp` 行列出（ABI 4 起）。

**全局数据条目（ABI 5：类型串带 `volatile:` 前缀）**：

```
var <sym> <vis> <pkg> <ns> <name> <type> <size> <align> <section> <readonly>
```

- 只写有 namespace 的全局数据定义（文件局部不可 import；无 namespace 的 `export` 数据由 `exp` 行列出）
- `<sym>`：`export` 数据为简单名；其余为限定名 mangle（`<package>$<namespace>$<name>`）；`<vis>` 为访问修饰符
- `<type>`：类型串（数组 `T[]`；整体只读类型在字段/形参/返回类型串中用 `readonly:` 前缀，整体易失类型用 `volatile:` 前缀；`var` 行类型列不带 `readonly:` 前缀，只读由 `<readonly>` 字段表达，但带 `volatile:` 前缀）
- `<size>` 为对象静态存储字节数（数组含 8 字节长度头，字符串初始化数组另含结尾 NUL）；`<align>` 为**实际生效对齐**：自然对齐与 `#align(n)` 取大（自然对齐 1/2/4/8，`#align` 上限 65536；类全局取类对齐）
- `<section>` 默认按 `.data` / `.bss` / `.rodata` 选择（有初值可写 `.data`；无初值/零初值可写 `.bss`；只读或有只读初值 `.rodata`；数组长度头非零时其静态初值在 `.data`，见 §20.3）；`#section`（§24）覆盖时写实际节名
- `<readonly>`：类型只读为 `1`，否则 `0`

**类对齐与函数节增量行（ABI 4 起）**：

```
calign <cls> <align>    /* 类对齐；仅对齐 != 8 时发射，缺省按 8 */
fsec <sym> <section>    /* 顶层函数所在自定义节（`#section`）；默认节不发射 */
```

**外部符号条目（ABI 4 起）**：

```
ext <kind> <sym>          /* kind ∈ fn | var；单元级实际引用的外部门符号 */
exp <kind> <sym> <name>   /* kind ∈ fn | var；对外符号清单（export 函数与数据，含无 namespace 的 export） */
```

- `ext` 列出单元引用的外部符号（`extern` 声明与已加载库符号；按 `kind`、`sym` 去重排序）
- `exp` 列出全部 `export` 函数与数据（含无 namespace 的 `export`；按 `kind`、`sym`、`name` 排序）
- 读取方至少解析并保留 `ext` / `exp`；`--lib` 消费方读 `var` 行把命名空间 `public` 全局注册为可导入数据

**跨库重载限制**：同一 `(包, 命名空间)` 的预编译库已导出某函数名时，消费方本地再声明同名函数（**即使签名不同**）被拒绝；重载集合必须在一个库单元内完整定义（或作为同一编译单元一起编译）；跨单元时符号后缀无法协调。

#### 15.4.5 跨库类型与所有权检查

`.mortise` 的符号表/类型表携带**完整签名（含所有权/借用标注）与成员布局**，因此：

- 应用 `import` 后调用库导出的函数或类方法，编译器读元数据即可校验类型与借用。
- **动态链接边界上仍做编译期所有权/借用检查**——这是 Mortise 动态库区别于 C `.so` 的关键。
- 库内定义的注解、泛型实例可被导入方直接使用。

#### 15.4.6 版本与更新

- `.mortise` 头含 **ABI 版本**：编译器/loader 在 `import` 时硬性核对，不匹配即报错，避免"库升级但应用按旧签名链接"的静默错。当前 ABI 版本为 **5**（1→2：方法/构造器的发射符号与虚表槽键带重载签名键；2→3：新增全局数据 `var`、`ext`、`exp` 行与 `readonly` 类型限定编码；3→4：类对齐 `calign`、自定义节名与 `#align` 对齐编码属布局语义，见第 24 章；4→5：类型串新增 `volatile:` 前缀以保留易失限定；ABI 1/2/3/4 的库被拒绝加载）：`unsupported metadata ABI version ('4', this compiler speaks 5)`（旧 ABI 1/2/3/4 同理）。
- 可选**包版本**：由安装元数据 / 工具链携带，**不属于语言语法**（`library namespace <名称>;` 不接受版本参数）。
- **更新方式为直接替换 `.lib` 文件**（重新编译并替换），不做运行时热更新。

---

## 16. 完整示例

### 16.1 字符串类

```mortise
package mortise.lang;

import mortise.exception::OutOfMemoryException;

namespace std;

final class String
{
    self char[]* text;

    // 构造函数
    String(char[] v)
    {
        text = memory::alloc(8);
        if (text == null) throw OutOfMemoryException;
        // 示意：将 v 拷贝进 text
    }

    // 析构函数
    ~String()
    {
        memory::free(text);
    }

    // 转换函数
    transform char[]
    {
        return *text;
    }

    from char[] value
    {
        return new String(value);
    }
}
```

---

## 17. 待确认事项

| 编号 | 事项 | 当前假设 |
| --- | --- | --- |
| 1 | 编译流程 / 构建工具 | **已定（作者决定）**：编译为 ELF，复刻 Tenon Makefile 写入 disk.img；管线=词法→语法→语义(含注解展开)→所有权检查→代码生成→链接；提供 `mortise build/run`（见[第 15.2 节](#152-编译流程)） |
| 2 | 泛型约束语法 | **已定**：`<T require A & B, E require C>`；逗号分参数、`&` 连要求；接口要求可多条、非接口要求至多一条；重复要求报错、不做自动归一化；旧 `T require X` 报迁移错误（见[第 9.2 节](#92-约束)） |
| 3 | 异常捕获语法 | **已定**：C++ 风格 `try/catch/throw`，多 `catch` + `catch(...)` + `finally`（保留）（见[第 12 章](#12-异常处理)） |
| 4 | **注解 `annotation`** | **已定**：声明式 `[权限] annotation <名> [extends ...] { 参数 }`；内置 `@Getter`/`@Setter`/`@Data` 生成规则已定义（见[第 15.1 节](#151-注解annotation)） |
| 5 | **`main` 函数签名** | **已定**：`s32 main(char** args)`，args 为以 `null` 结尾的字符串数组，返回退出码 `[0,255]`、`0`=成功（见[第 14 章](#14-入口点)） |
| 6 | **所有权 / 借用细则** | **已定**：与"默认可变、`final` 只读"统一，**`&` 默认可变**（独占借用）、`final Foo&` 不可变（可多并存）；与 Rust 的 `&` 默认不可变不同，为命名一致性的有意背离（见[第 10.2 节](#102-所有权细则)） |
| 7 | **Tenon 对齐细则** | 基础类型与 ABI 已对齐（见[第 3.1 节](#31-基础类型)、[第 15.3 节](#153-系统对接tenon)）；原高层 GUI 抽象设计已撤销 |
| 8 | **复制类型 `copy class`** | **已定**：用关键字 `copy class` 声明复制类型，取代原注解方案（见[第 10.4 节](#104-复制类型copy-类)）；字段约束已细化：仅含标量/复制类型/裸指针，禁所有权类与数组，无析构；`copy` 已加入保留字 |

---

## 18. 版本与兼容性

### 18.1 四个版本号

| 版本号 | 形式 | 归属 | 记录位置 |
| --- | --- | --- | --- |
| 语言 edition | 递增整数 `FEATURE`，如 `1` | 语言规范 | `--edition <edition>`；`--version` 的 `edition` 行 |
| 编译器版本 | `FEATURE.UPDATE.PATCH` | `mortisec` | `--version` 首行 `mortisec <版本>` |
| 元数据 ABI | 整数，当前 `5` | `.mortise` 段与 `.lib` | `--version` 的 `abi` 行；库头 `MORTISE <abi> <arch> <endian>` |
| 标准库版本 | 与所随编译器的版本相同 | `stdlib/` | 随编译器打包，不单独发版 |

- 编译器版本的 `FEATURE` = 该编译器支持的最新 edition（当前 `1`，即 `mortisec 1.0.0`）；`UPDATE` / `PATCH` 只做维护修复，不改变语言
- 编译器可同时支持多个 edition（如 `--edition 1`）；一个 edition 可跨多个编译器版本（`UPDATE` / `PATCH` 序列）
- 本文档开头的**修订**号（`0.2`）是规范文本的修订编号，与 edition 无关
- edition 与编译器版本、元数据 ABI 相互独立
- `--version` 一行一个键值，五行顺序为 `mortisec` / `abi` / `edition` / `commit` / `target`；`edition` 行是编译器的默认 edition（当前 `1`）

### 18.2 edition 规则

- edition 是语言版本，取递增整数 `1, 2, 3…`；每个 edition 是语言的完整快照（该 edition 的全部特性与语义）
- 后续 edition 包含旧 edition 的全部特性与语义（向后兼容）；新增语言特性只出现在新 edition 中，在规范中标记为 `since edition N`
- 用旧 edition 写新特性时编译器报错或给出明确诊断；当前所有已有特性的 `since edition` 均为 `1`
- 编译器内建特性 → 起始 edition 的登记表与判定（`mc_edition_has(since)`）；当前表内全部值为 `1`，无 `since > 1` 的特性
- 当前 edition 为 `1`；`2026` 是 edition `1` 的兼容别名
- `--edition 1` 与 `--edition 2026` 等价，均选择 edition `1`；默认取编译器支持的最新 edition（当前 `1`）
- edition 一旦发布，其语义**永久冻结**；后续修订不改变该 edition 下的任何语义
- 不兼容变更只能出现在新 edition 中；旧 edition 永久保留（见[第 18.4 节](#184-废弃流程)）
- 未识别的 edition 是用法错误：编译器报 `error: unknown edition '<值>' (supported: <列表>)`，退出码 2；当前 supported 列表为 `1`（如 `error: unknown edition '2' (supported: 1)`）

### 18.3 版本状态与兼容承诺

| 编译器版本 | 状态 | 兼容承诺 |
| --- | --- | --- |
| `0.x` | 预览阶段（已结束） | 不承诺兼容；`v0.1.0` 发布物属于预览 |
| `1.0.0` 起 | 稳定版 | 对既有 edition 向下兼容；当前含 edition `1` |

- `mortisec 1.0.0` 起（含 edition `1`）为稳定版；`UPDATE` / `PATCH` 只是维护号
- `0.x` 预览阶段结束；v0.1.0 发布物为预览，不承诺兼容
- 向下兼容的含义：
  - 在旧版本下能编译的源码，在新版本下继续能编译
  - 同一 edition 下，源码的语义不因编译器升级而改变
- 新增能力只以**新 edition** 或**向后兼容**的形式引入

### 18.4 废弃流程

某项特性（语法、关键字、内置函数、标准库 API、元数据字段）的废弃需依次满足：

1. **公开讨论**：提案公开
2. **绝大多数使用者认同**：赞成废弃的意见占参与讨论使用者的绝大多数
3. **标记 deprecated**：共识达成后在 edition 中标记，编译器对该特性的使用给出 `deprecated` 警告；标记只增加警告，不改变该 edition 的语义
4. **至少跨一个 edition 周期**：标记状态持续至少一个 edition 周期
5. **只在新 edition 移除**：移除只发生在标记之后的新 edition 中

- 旧 edition 永远保留该特性：按该 edition 编译时无 `deprecated` 警告，也不移除
- 未达成共识的特性不废弃，按现有语义维护

### 18.5 元数据 ABI

元数据 ABI 是整数（当前 `5`），只在下列不兼容变化时 `+1`：

- **元数据格式**：既有读取方无法正确解析 `.mortise` 段（头字段、行格式、字段含义）
- **类布局**：字段顺序、大小、对齐或对象头改变
- **虚表契约**：槽号分配、槽内容或接口分派规则改变

- 只新增可选字段、只新增行类型等向后兼容扩展不提升 ABI（静态方法 `smth` 为 ABI 5 增量行；读取器忽略未知行，`mth` 行与既有 `kind` 不变）
- 编译器读取 ABI 不符的 `.lib` 时明确拒绝加载，不做版本猜测或降级解析；当前文案：`unsupported metadata ABI version ('<库 ABI>', this compiler speaks 5)`
- 库头 `MORTISE <abi> <arch> <endian>` 与 `--version` 的 `abi` 行同源；ABI 不同的库与消费者不得混用
- 库元数据的加载与核对见[第 15.4.6 节](#1546-版本与更新)

---

## 19. 外部接口

### 19.1 顶层函数修饰符

语法：

```mortise
[权限修饰符] (export | extern)? <返回值> <函数名>([入参]) ( { 函数体 } | ; )
```

修饰符顺序固定：访问修饰符（`public` / `private` / `self`，可省略）在前，`export` 或 `extern` 紧随其后；两者互斥，且只允许用于顶层函数。

```mortise
/* 导出：符号名 = 简单名 kmain，ELF 全局可见；public 决定其它源码单元能否 import */
public export void kmain(u64 magic) { return; }

export s32 isr_dispatch(s32 irq) { return irq; }

/* 外部声明：无函数体，以 ; 结束；符号由汇编 / C / 外部对象提供 */
extern void serial_init(u16 port);
extern u64 rdtsc();
```

### 19.2 符号与可见性

- `export` 的发射符号固定为函数简单名，不做 package / namespace / 文件词干 mangle；ELF 全局可见
- `export` 不改变源码可见性：无 namespace 仍为文件局部（其它文件不可 import）；namespace 内跨文件调用需写 `public export`
- `extern` 声明按简单名调用；访问修饰符按普通规则（`public extern` / `private extern` / `self extern`）
- `main` 保持裸名 `main`；其余非 `export` 顶层函数继续按限定名 / 文件词干 mangle
- 库单元（`--obj` 无 `main`）的 `.mortise` 元数据 `fn` 行记录导出函数的实际符号名；消费方按元数据发调用

### 19.3 限制

- 函数位置：方法、构造器、类、枚举、接口、注解、`instance` 上的 `export` / `extern` 报错
- 重载函数不能 `export`；泛型函数不能 `export` / `extern`；`main` 不能 `export`，也不能声明为 `extern`
- 同一单元内两个 `export` 的简单名重复报错（跨 namespace / 文件同样）
- 同一单元内 `extern` 与同名定义冲突报错；同一简单名的两个 `extern` 声明报错
- `extern` 不产生定义、不进入 GC 根；`export` 函数与 `export` 全局数据作为 GC 根保留（死代码消除不删除）
- 全局数据的完整规则见[第 20 章](#20-全局数据)；`#align` / `#section` 见[第 24 章](#24-编译器属性-align--section)；`naked`、内联汇编等外部接口扩展未在本章定义；`volatile` 见[第 22 章](#22-volatile-类型限定)

---

## 20. 全局数据

### 20.1 声明语法

顶层全局数据声明：

```
[权限修饰符] [export | extern] global [final] <类型> <名字>[N] [= <常量表达式>];
```

`extern` 数据声明也可以不写 `global`：

```
extern <类型> <名字>;
```

- 修饰符（`public` / `private` / `self`、`export` / `extern`、`global`、`final`，各一次）允许任意顺序；规范顺序为文档示例中的顺序；重复或冲突（`export`+`extern`、重复访问修饰符 / 重复 `global` / `final`）为解析错误
- 编译器属性 `#align(n)` / `#section("...")` 可写在声明前并与其他修饰符任意顺序混写，见[第 24 章](#24-编译器属性-align--section)
- `global` 只用于数据声明；`export` 数据声明必须带 `global`；`export` 与 `extern` 互斥
- 数组静态对象用名字后的 `[N]` 声明（`global s32 arr[4];`）；`char[]` 可以用字符串初值推断长度
- `final` 表示绑定不可重新赋值（与变量/字段一致）；元素与指向目标默认可写。全局数组对象和全局 `copy class` 对象是静态内联对象，不支持整体重新赋值（写元素 / 字段）
- `extern` 数据声明无初值、不产生定义，按简单名引用外部符号（由汇编 / C 提供）
- 带析构的拥有类型（普通 `class`）不允许作为全局数据类型；允许标量、裸指针、`T[]` / `char[]`（元素为标量 / 裸指针 / `copy class` / 枚举）与 `copy class`

### 20.2 常量初值

初值只允许常量表达式：

- 整数 / 布尔 / 字符字面量，`null`；整数域上的算术、位运算、移位、比较与逻辑常量折叠
- 显式 `(T*)整数` / `(整数类型)指针` 转换（见[第 24 章](#23-指针与整数转换)）
- `char[]` 的字符串字面量初值：对象长度为字符数（不含结尾 NUL）；写入字符串字面量为未定义行为
- 对 `final` 标量 / 指针全局常量的引用（前向引用按依赖求值，循环引用不视为常量）
- 非常量表达式（函数调用、非 `final` 全局引用等）为语义错误；全局 `copy class` 不支持非常量初值，可省略初值做零初始化；浮点非零初值暂不支持（零初始化可用）

### 20.3 存储表示与段选择

- 段选择规则：有初值且可写 → `.data`；无初值 / 零初始化可写 → `.bss`；`readonly` 类型（无论有无初值）→ `.rodata`；`#section("...")` 覆盖默认段名，`#align(n)` 把实际对齐提升到 `max(自然对齐, n)`（见[第 24 章](#24-编译器属性-align--section)）
- 数组对象与语言数组表示一致：对象在符号前放 8 字节长度头（元素个数），符号指向首元素；即长度在 `[sym-8]`、元素从 `sym` 开始、元素 `i` 地址为 `sym + i*sizeof(T)`。`arrLen` / `foreach` / 数组形参都能读长度头；字符串初始化的 `char[]` 数组在元素后另留结尾 NUL，对象大小含长度头与 NUL
- 实现说明：数组长度头是非零静态初值，因此 N>0 的可写静态数组（即使无显式初值、元素零初始化）放在 `.data`；`.bss` 承载零初始化的标量 / 指针 / `copy class` 与长度 0 的数组
- `extern` 数组声明沿用同一约定：外部符号指向首元素、`[sym-8]` 为长度头；`extern T[] name;` 为未知长度的借用视图，`extern T name[N];` 可带声明长度
- `final readonly` 全局与有初值的 `readonly` 全局放 `.rodata`；可变 `char[]` 字符串全局放 `.data`（对象副本，可写）；字符串字面量本身在 `.rodata`

### 20.4 可见性与导出

- 名字可见性同函数：无 namespace 为文件局部（不可 import）；namespace 内 `public` 才可被其他单元 import；`private` 同 namespace、`self` 同文件
- `export` 数据符号固定为简单名（不做 package / namespace / 文件词干 mangle）；ELF 全局可见；`extern` 数据按简单名引用
- 同单元内 `export` 简单名与 `export`/`extern` 函数或数据冲突报错；同一作用域的重复全局声明报错；`extern` 与同单元同名定义冲突报错
- 库单元元数据写 `var` 行（有 namespace 的定义）、`exp` 行（含无 namespace 的 export 数据与函数）与 `ext` 行（引用的外部符号）；`--lib` 消费方读 `var` 行注册命名空间 `public` 全局，可 import / 读写 / 类型检查
- `--gc` 将 `export` 全局作为根保留
- `volatile` 全局的类型记录在 `var` 行类型列的 `volatile:` 前缀中；段选择与普通可写全局一致（仍为 `.data` / `.bss`，不与 `readonly` 混淆）；`--lib` 导入时保留易失限定（见[第 22 章](#22-volatile-类型限定)）

---

## 21. `readonly` 类型限定

类型前缀 `readonly T` 表示值指向的对象**深只读**：数组元素、对象字段、嵌套对象与指针指向目标都只读；运行时表示与 `T` 相同（无额外存储、转换与布局不变）。

- 可用于全局、局部、形参、字段的类型（实现也接受返回类型）；`readonly` 不能重复
- 通过 `readonly` 值写入（字段赋值、元素赋值、解引用写入、复合赋值、`++`/`--`）为语义错误；只读对象上的只读字段 / 元素读取返回只读视图，标量基础类型读取得到值副本（可不带限定地赋给可变标量）
- 兼容方向：可变 `T` → `readonly T` 隐式允许；`readonly T` → 可变 `T` 拒绝（按类型树逐层判定）
- 与 `final` 正交：`final` 管绑定（不可重新赋值），`readonly` 管对象（不可写对象）；与 `volatile` 可组合（见[第 22 章](#22-volatile-类型限定)）。本地引用型变量（类引用 / 数组 / 指针 / 引用）的绑定仍可重绑（除非 `final`）；标量只读变量与全局只读对象的存储不可赋值；`readonly` 字段只能在声明类构造器里通过 `this.<字段>` 初始化（同 `final` 字段）
- `readonly` 全局有常量初值或无初值（零值）放 `.rodata`；`global final readonly char[] msg = "hi";` 放 `.rodata`
- 字符串字面量字节在 `.rodata`；表达式类型仍是 `char[]`；写字符串字面量为未定义行为（不增加复杂编译期拒绝）
- 元数据：`var` 行第 10 字段 `<readonly>` 为 1/0；字段 / 形参 / 返回类型串中整体只读类型带 `readonly:` 前缀供读取侧还原；`readonly` 不参与重载签名键与运行时类型身份

---

## 22. `volatile` 类型限定

类型前缀 `volatile T` 表示通过该视图的每次访问都是**易失访问**：每次读真的读内存、每次写真的写内存；运行时表示与 `T` 相同（无额外存储、转换与布局不变）。

- 可用于全局（含 `export`）、局部、形参、字段的类型（实现也接受返回类型）；`volatile` 不能重复；与 `readonly` 可各出现一次、任意顺序（`volatile readonly T` / `readonly volatile T`）；`final` 仍只管绑定
- 易失限定是深限定：数组元素、对象字段、嵌套对象与指针指向目标都按易失访问；`volatile T*` 指向易失对象，`volatile` 变量自身的局部 / 全局存储读写也不得缓存
- 优化约束：每次读 / 写直出为独立内存访问，不得折叠、合并、删除、转发、缓存到寄存器跨语句，不得与其他易失访问重排；码生对含易失访问的函数整段标记，文本层窥孔优化与函数体去重（ICF）跳过该函数；非易失函数的优化行为不变
- 转换方向：`T` → `volatile T` 隐式允许；`volatile T` → `T` 拒绝（按类型树逐层判定）；标量基础类型读取得到值副本（可不带限定地赋给非易失标量）；显式 cast 沿用既有规则
- 与 `readonly` 正交：只读硬件状态寄存器可用 `readonly volatile T`；通过 `readonly` 视图写入仍被拒绝，通过 `volatile` 视图读取仍为易失访问
- 元数据（ABI 5）：字段 / 形参 / 返回类型串中整体易失类型带 `volatile:` 前缀；`var` 行类型列同样带 `volatile:` 前缀（`readonly` 仍由第 10 字段表达）；`--lib` 读取后保持限定；`volatile` 不参与重载签名键与运行时类型身份
- 限制：不提供 `asm()` / `asmVoid()` 内建与内存屏障原语（裸汇编函数见第 25 章）；易失访问的重排约束由「含易失访问函数整段跳过优化」保证，不引入新的指令

---

## 23. 指针与整数转换

- 整数 → 指针：显式 `(T*)整数表达式` 允许（整数按 64 位地址位模式解释，不校验有效性）；`null` 可赋给指针
- 指针 → 整数：显式转换到指针宽整数类型（`uptr` / `sptr` / `usize` / `ssize` / `u64` / `s64`）允许；到窄整数（如 `u8` / `s32`）仍报错，避免静默截断
- 指针 / 数组 / 引用之间的显式转换保持原有规则；标量到类 / 接口、类到标量的其他转换仍按既有规则（需要 `transform` / `from` 或保持报错）
- 常量初值求值支持上述整数 ↔ 指针转换

---

## 24. 编译器属性 `#align` / `#section`

编译器属性以 `#` 开头，紧跟属性名与参数。`#` 不是关键字，`align` / `section` / `asm` 也不是保留字（第 2.3 节保留字表不变）。`@` 注解（第 15.1 节）保持用户层语义。编译器属性写在声明前，可有多条，与 `public` / `private` / `self` / `export` / `extern` / `global` / `final` / `copy` / `abstract` 等修饰符任意顺序混写；文档示例用规范顺序（`@注解` → 访问与性质修饰符 → 编译器属性 → 声明关键字）。未知属性、重复属性、参数非法、作用在不允许的对象上均为解析错误。

### 24.1 `#align(n)`

`#align(n)` 的 `n` 是 1..65536 的 2 的幂，表示**最小**对齐；实际对齐 = `max(自然对齐, n)`。

允许对象：

| 对象 | 语义 |
| --- | --- |
| 类字段 | 字段偏移按实际对齐插入填充；`fld` 元数据 `<off>` 随之变化 |
| 类声明 | 类对齐 = `max(自然对齐, 类 #align, 字段 #align, 父类对齐)`；类分配大小与 `calign` 元数据使用类对齐，大小含尾部填充；全局嵌入与类对象分配按该对齐 |
| 顶层 `global` 数据定义 | 段内对齐（`.p2align`）与 `var` 行 `<align>` 使用实际对齐；所在节的对齐同步提升 |

不允许顶层函数、方法、构造器、析构器、`transform` / `from` / `iteration`、注解声明与 `extern` 声明。`n` 不是 2 的幂、为 0、超过 65536、非整数或重复出现为解析错误。

堆分配器只保证 16 字节对齐：对实际类对齐超过 16 的类执行 `new` 为语义错误。`global` 静态嵌入与 `copy class` 对象分配不受此限；`copy class` 变量与数组元素仍是 8 字节句柄。

### 24.2 `#section("name")`

`#section("name")` 的参数是字符串字面量；节名非空、以 `.` 开头、最长 127 字节，字符限字母、数字、`_`、`.`、`$`、`-`。

| 对象 | 语义 |
| --- | --- |
| 顶层函数声明（含 `export`，不含 `extern`） | 代码发射到该节，flags `AX`、类型 PROGBITS；元数据在 `fn` 行后写 `fsec <sym> <section>` |
| 顶层 `global` 数据定义（不含 `extern`） | 覆盖默认段名；只读类型节 flags `A`，否则 `AW`；类型 PROGBITS（零初始化以 `.zero` 表示）。`var` 行 `<section>` 写覆盖后的节名 |

不允许类、接口、枚举、注解、`instance`、类成员与 `extern` 声明。节名与内置节同名时复用内置节的 type/flags；同一节被以冲突 flags/type 使用（例如同一自定义节既有只读又有可写全局）为汇编错误。

### 24.3 产物与测试

- `--emit` 输出 `.section <name>,<flags>,@progbits`；无属性路径与旧版一致，GNU as 可汇编
- `--obj`：内置汇编器接受任意命名 `.section`，为每个使用到的自定义节生成节头，支持 `.rela.<name>` 与符号所在节
- `--shared` / `--elf`：支持自定义节；ET_EXEC 把自定义可执行节放入 RX 段、自定义数据节放入 RW 段（PROGBITS 在 `.bss` 前，NOBITS 在 `.bss` 后）
- `--target windows`（PE32+）不支持自定义节：使用时报清晰错误
- `--gc` 照常删除自定义节里的不可达顶层函数，保留 `export` 全局与可达函数
- 元数据 ABI 4：新增 `calign` / `fsec` 增量行；`var` 行 `<section>` 可为自定义节名
- 元数据 ABI 5：类型串新增 `volatile:` 前缀（字段 / 形参 / 返回类型与 `var` 行类型列）；`volatile` 不参与签名键与运行时类型身份

---

## 25. `#asm` 裸汇编函数

`#asm` 是声明修饰符：`#asm` 修饰的函数体是原始汇编文本，编译器不为它生成 Mortise 语句、序言、尾声、清理帧或异常 handler。

```mortise
#asm
public u64 rdmsr_low(u32 msr) { mov ecx, edi; rdmsr; ret }
```

### 25.1 语法与允许对象

```
[权限修饰符] [#asm] [export] [性质修饰符] [#section("...")] <返回值> <名>([入参]) { 原始汇编文本 }
```

- `#asm` 与 `public` / `private` / `self` / `export` / `#section` 等修饰符可任意顺序混写，各出现一次；`#asm` 无参数，重复 `#asm` 或写成 `#asm(...)` 为解析错误
- 函数体一对配对花括号 `{ ... }` 之间的文本是**原始汇编**：逐字进入汇编输出，不做 Mortise 语句或表达式解析
- 指令以换行或 `;` 分隔；`#` 到行尾为行注释，`/* */` 为块注释（可跨行），行首（允许前导空白）的 `//` 为整行注释（与 GNU as Intel 语法一致，`//` 不用于行内）；字符串与注释内的花括号不参与配对
- 原文按 GNU as 的 Intel 语法（`.intel_syntax noprefix`）书写

| 对象 | 是否允许 |
| --- | --- |
| 顶层函数（含 `export`） | 允许 |
| 普通类方法（含带体方法；`this` 在 `rdi`） | 允许 |
| 构造器、析构器、`transform` / `from`、`override`、`iteration` | 拒绝（解析错误） |
| 抽象方法、泛型函数、泛型方法 | 拒绝（解析错误） |
| `extern` 声明（无体） | 拒绝（解析错误） |
| 类、字段、全局数据、注解、`instance` | 拒绝（解析错误） |
| `#align` 与 `#asm` 同一声明 | 拒绝（两者不能组合；`#align` 不用于函数） |
| `#section` 与顶层 `#asm` 函数 | 允许；类方法上的 `#section` 仍按既有规则拒绝 |

`#asm` 函数必须带体；无体方法写成 `;` 报错。泛型类中不带自身类型参数的普通方法可按类实参克隆，带自身类型参数表的泛型方法拒绝。

### 25.2 ABI 与 naked 语义

- 参数与返回值遵循现有 SysV x86_64 约定：整数 / 指针参数依次进入 `rdi`、`rsi`、`rdx`、`rcx`、`r8`、`r9`，方法调用时 `this` 占 `rdi`；浮点参数进入 `xmm0`..`xmm7`；返回值在 `rax`（或 `xmm0`）；寄存器用尽的实参按 SysV 放在栈上
- 裸函数（naked）：标签后直接是原文；不发射 `push rbp` / `mov rbp, rsp` / `leave` / 栈帧调整，不发射函数清理帧与块清理 handler，不自动保存 / 恢复 callee-saved 寄存器，不保证 16 字节栈对齐
- `ret` 由作者写在函数体里；编译器不追加 `ret`，也不为落空路径生成兜底返回
- 编译器不分析原始汇编体：不生成拥有型参数 / 局部对象的析构或清理；拥有型形参与需要析构的对象由作者负责释放
- 调用 `#asm` 函数与调用普通函数相同（普通 SysV 调用）；反过来 `#asm` 体可以 `call` 其它 Mortise / 外部符号（按普通 SysV 约定）

### 25.3 符号、可见性、元数据与优化保护

- 符号 / 命名空间 / 可见性与普通函数一致：`namespace` + `public` 可被导入；`export` 使用简单名并作为 ELF 全局符号；库元数据 `fn` 行记录可导入的 `#asm` 函数（`fsec` 照常），`export` 进 `exp` 行；`--lib` 消费方按普通函数调用
- 元数据 **ABI 仍为 5**：`#asm` 不新增元数据字段；函数的符号、参数、返回类型按既有 `fn` / `exp` 行表达
- `--gc`：`export` 顶层 `#asm` 函数为根，可达的 `#asm` 函数 / 方法随调用方与类保留，不可达的顶层 `#asm` 函数与 private 方法照常裁剪
- `--freestanding`：运行时引用扫描作用于生成文本，`#asm` 原文中按名字引用的运行时符号同样被扫描并拒绝
- 文本层优化与 ICF：码生在函数体两侧输出 `# MORTISE_ASM_BEGIN` / `# MORTISE_ASM_END` 注释标记；窥孔优化整段跳过标记区间，ICF 把含标记区间的块钉住不合并。两个同形 `#asm` 函数保持各自标签与地址
- 优化器指令模型：新增特权 / 系统指令一律按未知指令保守处理（不改写、不重排、不删），控制寄存器 `mov` 同样不被视为普通寄存器搬运
- `--emit` 输出原文并交给 GNU as；`--elf` / `--obj` / `--shared` 由内置汇编器汇编同一原文；`#section` 用于顶层 `#asm` 函数时照常切换节

### 25.4 内置汇编器指令清单

`--elf` / `--obj` / `--shared` 走内置汇编器。除既有的码生指令（`mov` / `lea` / `add` / `sub` / `and` / `or` / `xor` / `cmp` / `test` / `imul` / `div` / `idiv` / 移位 / `push` / `pop` / `call` / 跳转 / `setcc` / SSE / `lock` / `xadd` / `cmpxchg` / `mfence` / `pause` / `syscall` / `ret` / `leave` / `hlt` 等）外，内核批次新增：

| 类别 | 指令与操作数形式 |
| --- | --- |
| 端口 I/O | `in al/ax/eax, imm8`、`in al/ax/eax, dx`；`out imm8, al/ax/eax`、`out dx, al/ax/eax`（8/16/32 位；16 位加 `0x66`；端口立即数按 8 位截断，与 GNU as 一致） |
| 特权 / 状态 | `rdmsr`、`wrmsr`、`cpuid`、`rdtsc`、`cli`、`sti`、`hlt`、`swapgs`、`sysret`（别名 `sysretq`）、`pushfq`、`popfq`、`pause`、`ud2`、`int3`、`rdtscp`、`rdpmc`、`invd`、`wbinvd`、`clts`、`xgetbv`、`xsetbv` |
| 中断 / 段表 | `int imm8`（内置汇编器同时接受 `int 0x80` 与 `int $0x80`）、`iretq`、`ltr r/m16`、`lgdt m`、`lidt m`、`invlpg m` |
| 控制 / 段寄存器 | `mov r64, cr0..cr15`、`mov cr0..cr15, r64`（cr8..cr15 经 REX.R）；`mov sreg, r/m16 / r/m32 / r/m64`、`mov r/m16 / r/m32 / r/m64, sreg`（sreg = es/cs/ss/ds/fs/gs；16 位寄存器目的加 `0x66`，与 GNU as 一致） |
| 屏障 / 缓存 / 预取 | `lfence`、`sfence`、`clflush m8`、`clflushopt m8`、`prefetchnta/t0/t1/t2 m8`、`prefetchw m8`；`ldmxcsr m32`、`stmxcsr m32`、`fxsave m`、`fxrstor m` |
| 通用位 / 移位 / 条件 | `bswap r32 / r64`；`popcnt`、`lzcnt`、`tzcnt`、`bsf`、`bsr`（r16/r32/r64 或 r/m）；`bt`/`bts`/`btr`/`btc`（r/m,r 与 r/m,imm8）；`rol`/`ror`（r/m,1 / imm8 / cl）；`shld`/`shrd`（r/m,r,imm8 或 cl）；完整 `cmovcc`、`setcc` 条件及别名（O/NO/B/AE/E/NE/BE/A/S/NS/P/NP/L/GE/LE/G 与 C/NAE/NB/NC/Z/NZ/NA/NBE/PE/PO/NGE/NL/NG/NLE），`jcc` 同表别名 |
| 通用传送 | `movbe r16 / r32 / r64, m` 与 `movbe m, r16 / r32 / r64`；`movnti m32 / m64, r32 / r64`；`push`/`pop` 内存与 16 位寄存器形式；`rdrand`/`rdseed`（r32/r64）；`movntdq`/`movntps`/`movntpd`（m128,xmm） |
| SSE 传送 | `movaps`/`movapd`/`movups`/`movupd`/`movdqa`/`movdqu`（`xmm,xmm`、`xmm,m128`、`m128,xmm` 三种形式；`movss`/`movsd` 同 opcode 形式）；`movd`/`movq`（`xmm,r/m32`、`xmm,r/m64`、`r/m32,xmm`、`r/m64,xmm`、`movq xmm,xmm`；含 qword 的 `movd` 与 GNU as 一样按 movq 编码）；`movhlps`/`movlhps`（仅寄存器）；`movmskps`/`movmskpd`（r32/r64,xmm）；`lddqu m128`、`movntdqa m128`、`maskmovdqu xmm,xmm` |
| SSE 浮点算术 / 逻辑 / 比较 | `add`/`sub`/`mul`/`div`/`sqrt`/`min`/`max` 的 `ps`/`pd`/`ss`/`sd` 形式；`rcpps`/`rcpss`/`rsqrtps`/`rsqrtss`；`comiss`/`comisd`/`ucomiss`/`ucomisd`；`andps`/`andpd`/`andnps`/`andnpd`/`orps`/`orpd`/`xorps`/`xorpd`；`cmpps`/`cmppd`/`cmpss`/`cmpsd`（imm8）；`roundps`/`roundpd`/`roundss`/`roundsd`（imm8） |
| SSE 混排 / 交织 / 混合 | `shufps`/`shufpd`（imm8）；`unpcklps`/`unpckhps`/`unpcklpd`/`unpckhpd`；`pshufd`/`pshufhw`/`pshuflw`（imm8）；`pshufb`；`palignr`（imm8）；`pblendw`/`blendps`/`blendpd`（imm8）；`blendvps`/`blendvpd`（双操作数形式；第三操作数只接受隐含的 `xmm0`） |
| SSE 浮点转换 | `cvtdq2ps`/`cvtps2dq`/`cvttps2dq`/`cvtdq2pd`/`cvtpd2dq`/`cvttpd2dq`/`cvtps2pd`/`cvtpd2ps`/`cvtsd2ss`/`cvtss2sd`；`cvtsi2ss`/`cvtsi2sd`（xmm, r/m32 / r/m64）；`cvtsd2si`/`cvttsd2si`/`cvtss2si`/`cvttss2si`（r32/r64, xmm/m） |
| packed 整数（SSE2 / SSSE3 / SSE4.1） | `paddb/w/d/q`、`psubb/w/d/q`；`pmullw`/`pmulhw`/`pmulhuw`/`pmulld`/`pmaddwd`/`pmuludq`；`pavgb`/`pavgw`；`pabsb`/`pabsw`/`pabsd`；`psadbw`；`pcmpeqb/w/d/q`、`pcmpgtb/w/d/q`；`pminub`/`pminsw`/`pminuw`/`pminsb`/`pminsd`/`pminud`；`pmaxub`/`pmaxsw`/`pmaxuw`/`pmaxsb`/`pmaxsd`/`pmaxud`；`packsswb`/`packssdw`/`packuswb`/`packusdw`；`punpcklbw/lwd/ldq/lqdq` 与 `punpckhbw/hwd/hdq/hqdq`；`pand`/`pandn`/`por`/`pxor`；`ptest`、`pmovmskb` |
| packed 移位 / 提取 / 插入 | `psllw/d/q`、`psrlw/d/q`、`psraw`/`psrad`（`xmm, xmm/m128` 与 `xmm, imm8` 两种形式）；`pslldq`/`psrldq`（xmm, imm8）；`pextrw`/`pextrb`/`pextrd`/`pextrq`（r/m, xmm, imm8）；`pinsrw`/`pinsrb`/`pinsrd`/`pinsrq`（xmm, r/m, imm8） |
| AVX / VEX 浮点（第二批） | `vmovaps`/`vmovapd`/`vmovups`/`vmovupd`、`vmovss`/`vmovsd`（load / store 与 3 操作数 merge）；`vadd`/`vsub`/`vmul`/`vdiv`/`vmin`/`vmax` 的 `ps`/`pd`/`ss`/`sd`；`vsqrtps`/`vsqrtpd`/`vsqrtss`/`vsqrtsd`、`vrcpps`/`vrcpss`、`vrsqrtps`/`vrsqrtss`；`vandps`/`vandpd`/`vandnps`/`vandnpd`/`vorps`/`vorpd`/`vxorps`/`vxorpd`；`vcmpps`/`vcmppd`/`vcmpss`/`vcmpsd`（imm8）；`vucomiss`/`vucomisd`/`vcomiss`/`vcomisd`；`vroundps`/`vroundpd`/`vroundss`/`vroundsd`（imm8）；`vshufps`/`vshufpd`、`vunpcklps`/`vunpckhps`/`vunpcklpd`/`vunpckhpd`、`vmovmskps`/`vmovmskpd`、`vinsertps`、`vdpps`/`vdppd` |
| AVX / VEX 转换（第二批） | `vcvtdq2ps`/`vcvtps2dq`/`vcvttps2dq`/`vcvtdq2pd`/`vcvtpd2dq`/`vcvttpd2dq`/`vcvtps2pd`/`vcvtpd2ps`；`vcvtsd2ss`/`vcvtss2sd`；`vcvtsi2ss`/`vcvtsi2sd`（r32/r64 源）；`vcvtsd2si`/`vcvttsd2si`/`vcvtss2si`/`vcvttss2si`（r32/r64 目的） |
| AVX2 packed 整数（第二批） | `vpaddb/w/d/q`、`vpsubb/w/d/q`、`vpmullw`/`vpmulhw`/`vpmulhuw`/`vpmuludq`/`vpmulld`/`vpmuldq`、`vpmaddwd`、`vpavgb/w`、`vpabsb/w/d`、`vpsadbw`、`vpcmpeqb/w/d/q`、`vpcmpgtb/w/d/q`、`vpmin*`/`vpmax*`、`vpack*`/`vpunpck*`、`vpand`/`vpandn`/`vpor`/`vpxor`、`vptest`、`vtestps`/`vtestpd`、`vpmovmskb`、`vpsllw/d/q`/`vpsrlw/d/q`/`vpsraw`/`vpsrad`（imm8 与 xmm 计数形式）、`vpslldq`/`vpsrldq`、`vpextr*`/`vpinsr*`、`vpshufd`/`vpshufhw`/`vpshuflw`、`vpshufb`、`vpalignr`、`vpermq`/`vpermd`/`vpermpd`/`vpermps`、`vpsllvd`/`vpsrlvd`/`vpsravd`、`vpbroadcastb/w/d/q` |
| AVX / AVX2 传送 / 混排（第二批） | `vmovdqa`/`vmovdqu`（xmm/ymm）、`vmovd`/`vmovq`（VEX 形式）、`vbroadcastss`/`vbroadcastsd`、`vperm2f128`/`vperm2i128`、`vinsertf128`/`vinserti128`、`vextractf128`/`vextracti128`、`vpermilps`/`vpermilpd`（imm8 与变量形式）、`vblendps`/`vblendpd`、`vblendvps`/`vblendvpd`（第 4 操作数显式 mask 寄存器）、`vpblendd`/`vpblendw`、`vzeroupper`/`vzeroall`、`vldmxcsr`/`vstmxcsr`、`vlddqu`、`vmovntdq`/`vmovntps`/`vmovntpd`/`vmovntdqa` |
| FMA3（第二批） | `vfmadd132/213/231`、`vfmsub132/213/231`、`vfnmadd132/213/231`、`vfnmsub132/213/231` 的 `ps`/`pd`/`ss`/`sd`（3 操作数 NDS）；`vfmaddsub132/213/231ps/pd`、`vfmsubadd132/213/231ps/pd` |
| 内存操作数 | 既有 `[reg]` / `[reg ± imm]` / `[reg + index*scale + disp]` / `[rip + sym]`；固定宽度前缀 `byte ptr` / `word ptr` / `dword ptr` / `qword ptr` / `xmmword ptr`（别名 `oword ptr`，128 位）/ `ymmword ptr`（256 位） |

编码与 GNU as 逐字节一致：`tests/asm/encoding_cases.txt` 同时比较 ET_REL 的 `.text` 字节（重定位字段按重定位窗口掩码）、`.text` 重定位（偏移 / 类型 / 加数）与 ET_EXEC 反汇编形态；`xmm0..xmm15` 全部支持（REX.R / REX.B / REX.X），`66` / `F2` / `F3` 强制前缀、`0F` / `0F38` / `0F3A` 转义、ModRM / SIB / disp 与 imm8 / imm16 / imm32 尾部的两遍计量与编码路径一致；`[rip + sym]` 后随立即数字节时位移按指令末尾计算。第二批新增 `ymm0..ymm15` 与 VEX 2 字节 / 3 字节前缀（map 0F / 0F38 / 0F3A、pp none / 66 / F3 / F2、W 与 L 位、R / X / B / vvvv 反码；2 字节仅在 map 0F、W=0、X=B=0 时选用，其余 3 字节，与 GNU as 一致），支持三操作数 NDS、四操作数 imm8 / mask 与内存操作数形式；`tests/asm/encoding_cases.txt` 当前 1040 条一致、1 条已知编码分歧是 `mov [mem], imm64` 形式（GNU as 合成 movabs+store，内置只接受 imm32；编译器不生成该形式）。`--emit` 文本路径由 GNU as 自然汇编。GNU as 的 Intel 语法没有 `int $0x80` 与裸 `sysret` 拼写：需要同时走 `--emit` 时写 `int 0x80` 与 `sysretq`。内置汇编器对 `#asm` 原文中的 `#` 行注释与 `;` 语句分隔同样识别；汇编错误信息附带生成文本的行号。

### 25.5 限制与待确认

- 本批次不做 `asm()` / `asmVoid()` 内建函数、`mortise.arch.x86_64` 模块、IDT / GDT / TSS 构造帮助与内联汇编寄存器约束
- 不做自动 clobber / callee-saved 保存、自动栈对齐与异常清理；原始体中的异常 / 返回路径由作者负责
- 内置汇编器已支持 §25.4 表内指令（含 AVX / AVX2 / FMA3 的 VEX 形式）；未编码 EVEX / AVX-512（含 `zmm0..zmm31`、掩码寄存器 `k0..k7` 与 `vexpand` 等 AVX-512 指令）、APX、AES / SHA / BMI 与表外指令，这些只可经 `--emit` 交 GNU as。packed 算术 / 混排的内存操作数按硬件要求对齐（汇编器不插入对齐填充）；`vmovd xmm, xmm` 形式 GNU as 选择 EVEX，内置汇编器未接受；立即数 packed 移位的内存源形式 GNU as 选择 EVEX，内置汇编器按 VEX 编码（语义等价、字节不同，编码对拍不含该形式）。`--target windows` 上的 `#asm` 仍按 SysV 寄存器约定书写，Windows ABI 适配不在本批次（见 docs/15）
- 注释语法为 `#` 行注释、`/* */` 块注释与行首 `//` 整行注释；行内 `//` 与其它汇编方言不在规范内，原文其它部分逐字保留
- 待确认：`#asm` 函数是否允许 `#align` 的专门对齐指令序列（当前拒绝）；内置汇编器下一批（EVEX / AVX-512、APX、AES / SHA / BMI、FMA4 / XOP 与表外 AVX / AVX2 指令）的范围与优先级；跨目标（Tenon / Windows）的 `#asm` 约定属性

---

## 26. `asm()` / `asmVoid()` 编译器内建与 `mortise.arch.x86_64` 模块

`asm()` / `asmVoid()` 是编译器内建函数：把一段 Intel 风格汇编文本作为局部裸汇编函数调用，用于单条或少量内联汇编（`#asm` 声明函数见第 25 章）。它们不是关键字；源码里由标准库模块 `mortise.arch.x86_64` 的声明提供签名，编译器按 `package` + `namespace` + 名称识别为内建。

### 26.1 模块与签名

模块文件：`stdlib/mortise/arch/x86_64.mortise`，`package mortise.arch; library namespace x86_64;`，导入路径 `mortise.arch.x86_64`。模块同时导出 x86_64 IDT / GDT / TSS 布局常量与纯函数助手（§26.4）。

| 签名 | 说明 |
| --- | --- |
| `public u64 asm(char[] code)` | 返回 `rax` |
| `public u64 asm(char[] code, u64 a0)` … `asm(char[] code, u64 a0, ..., u64 a5)` | 至多 6 个 `u64` 参数；按 SysV 进 `rdi` / `rsi` / `rdx` / `rcx` / `r8` / `r9` |
| `public void asmVoid(char[] code)` … `asmVoid(char[] code, u64 a0, ..., u64 a5)` | 丢弃 `rax` |

- 导入形式：`import mortise.arch.x86_64::*;`、`import mortise.arch.x86_64::asm;`、`import mortise.arch.x86_64;` 配合 `x86_64::asm(...)` / `x86_64.asm(...)`
- `code` 必须是字符串字面量（编译期文本）；非字面量报 `asm: code must be a string literal`
- 除 `code` 外的实参必须兼容 `u64`（隐式整数转换照常；指针需显式 `(u64)` 转换）；超过 6 个实参报错
- 声明在标准库源码里写成 `public extern`；编译器内建拦截不发射定义、不要求运行期符号；库元数据以 `asmfn` 行记录这些声明（ABI 5 增量行），`--lib` 消费方同样可 import

### 26.2 语义

- 文本是 Intel 风格汇编（`.intel_syntax noprefix`）；指令以换行或 `;` 分隔；`#` 到行尾为行注释，`/* */` 为块注释，行首 `//` 为整行注释（规则同 `#asm`）
- 每个调用点在生成文本里合成一个符号唯一的局部裸汇编函数（当前 `__asm_builtin$N`）；文本原样进入该函数并在两侧输出 `# MORTISE_ASM_BEGIN` / `# MORTISE_ASM_END`
- 调用点按普通 SysV 调用发射：`code` 之后的实参依次放入 `rdi` / `rsi` / `rdx` / `rcx` / `r8` / `r9`；`asm` 取 `rax`，`asmVoid` 丢弃
- 合成函数是 naked 的：无 prologue / 尾声 / 清理帧 / 异常 handler；不自动保存 / 恢复寄存器，不自动保证栈对齐
- `ret` 由作者写在 `code` 末尾；编译器不追加 `ret`。缺少 `ret` 时执行落入后续生成文本（未定义行为）
- caller-saved 寄存器 / 标志 / 内存视为被破坏（调用即屏障）；callee-saved 寄存器由片段作者保持；不涉及 Mortise 局部变量
- 不支持自动处理浮点参数或返回（无 `xmm` 约束）；需要浮点时用 `#asm` 函数或由片段自行读写 `xmm` 并配合通用寄存器传地址

### 26.3 产物、优化与限制

- `--elf` / `--obj` / `--shared` 由内置汇编器汇编同一生成文本；`--emit` 输出原文交 GNU as；`--check` 只做签名与字面量检查
- 文本层优化与 ICF：含标记区间的合成段整段跳过 / 钉住，两个同形调用点各自保留独立符号与原文
- `--gc`：按调用点裁剪；被裁剪调用点不生成合成段
- `--freestanding`：生成文本照常做运行时符号引用扫描；`asm` 原文中按名引用运行时符号同样计入并拒绝（注释内的不计）
- 限制：仅 `u64` 参数、最多 6 个、`code` 必须字面量；无自动栈对齐 / 寄存器保存 / 清理帧；浮点自行处理；规范本批次不做全局 IDT / GDT / TSS 自动构造（布局常量与纯函数助手见 §26.4）
- 关键字表不变：`asm` / `asmVoid` / `x86_64` 不是关键字，仍可作为标识符

### 26.4 IDT / GDT / TSS 布局与纯函数助手（第三批）

同一模块导出布局常量访问函数（无全局数据）与纯函数助手。字节布局按 Intel SDM 64 位模式、小端；场景为 ring0 系统表构造，助手只写调用方提供的 `u8*` 缓冲区，无全局状态、无隐式初始化、无运行时依赖。

**尺寸与偏移常量**

| 常量组 | 函数 | 值 |
| --- | --- | --- |
| IDT 尺寸 | `IDT_ENTRIES()` / `IDT_GATE_SIZE()` / `IDT_SIZE()` | 256 / 16 / 4096 |
| 表描述符尺寸 | `IDTR_SIZE()` / `GDTR_SIZE()` | 10 / 10 |
| GDT / TSS 尺寸 | `GDT_ENTRY_SIZE()` / `TSS_DESC_SIZE()` / `TSS64_SIZE()` | 8 / 16 / 104 |
| IDT 门字段 | `IDT_OFFSET_LOW()` / `IDT_SELECTOR()` / `IDT_IST()` / `IDT_TYPE_ATTR()` / `IDT_OFFSET_MID()` / `IDT_OFFSET_HIGH()` / `IDT_RESERVED()` | 0 / 2 / 4 / 5 / 6 / 8 / 12 |
| IDTR / GDTR 字段 | `IDTR_LIMIT()` / `IDTR_BASE()` / `GDTR_LIMIT()` / `GDTR_BASE()` | 0 / 2 / 0 / 2 |
| GDT 条目字段 | `GDT_LIMIT_LOW()` / `GDT_BASE_LOW()` / `GDT_BASE_MID()` / `GDT_ACCESS()` / `GDT_FLAGS()` / `GDT_BASE_HIGH()` | 0 / 2 / 4 / 5 / 6 / 7 |
| TSS64 字段 | `TSS64_RESERVED0()` / `TSS64_RSP0()` / `TSS64_RSP1()` / `TSS64_RSP2()` / `TSS64_RESERVED1()` | 0 / 4 / 12 / 20 / 28 |
| TSS64 IST | `TSS64_IST1()` … `TSS64_IST7()` | 36 / 44 / 52 / 60 / 68 / 76 / 84 |
| TSS64 尾部 | `TSS64_RESERVED2()` / `TSS64_RESERVED3()` / `TSS64_IOMAP_BASE()` | 92 / 100 / 102 |
| 查表 | `TSS64_RSP_OFFSET(idx)` / `TSS64_IST_OFFSET(idx)` | idx 0..2 / 1..7 的字段偏移；越界返回 -1 |

**类型属性与 GDT 常量**

| 常量组 | 函数 | 值 / 语义 |
| --- | --- | --- |
| IDT 门类型属性 | `IDT_TYPE_INTERRUPT()` / `IDT_TYPE_TRAP()` | 0x8E / 0x8F（P=1、DPL=0、64 位中断门 / 陷阱门） |
| IDT 门 DPL | `IDT_TYPE_INTERRUPT_DPL(dpl)` / `IDT_TYPE_TRAP_DPL(dpl)` | DPL 取低 2 位；DPL 3 时为 0xEE / 0xEF |
| GDT access | `GDT_ACCESS_PRESENT()` / `GDT_ACCESS_DPL(dpl)` | 0x80 / `(dpl & 3) << 5` |
| GDT access | `GDT_ACCESS_DATA()` / `GDT_ACCESS_CODE()` / `GDT_ACCESS_USER_DATA()` / `GDT_ACCESS_USER_CODE()` | 0x92 / 0x9A / 0xF2 / 0xFA |
| GDT access | `GDT_ACCESS_TSS()` / `GDT_ACCESS_TSS_BUSY()` | 0x89 / 0x8B（P=1、DPL=0、S=1、64 位 TSS） |
| GDT flags 高 4 位 | `GDT_FLAG_GRANULARITY()` / `GDT_FLAG_DB()` / `GDT_FLAG_LONG()` / `GDT_FLAG_AVL()` | 0x80 / 0x40 / 0x20 / 0x10 |

**字节布局**

- IDT 门描述符 16 字节：`offset_low` u16 @0（handler 位 0..15）、`selector` u16 @2、`ist` u8 @4（位 2..0 为 IST，位 7..3 保留且清零）、`type_attr` u8 @5（P=bit7、DPL=bits6..5）、`offset_mid` u16 @6（handler 位 16..31）、`offset_high` u32 @8（handler 位 32..63）、`reserved` u32 @12（清零）
- IDTR / GDTR 10 字节：`limit` u16 @0、`base` u64 @2；64 位模式下 `lgdt` / `lidt` 读取 10 字节，`sgdt` / `sidt` 写 10 字节；GDT / IDT 基址建议 8 字节对齐
- GDT 条目 8 字节：`limit_low` u16 @0、`base_low` u16 @2、`base_mid` u8 @4、`access` u8 @5、`flags`（高 4 位）与 `limit_high`（低 4 位）@6、`base_high` u8 @7；base 为 32 位，limit 为 20 位
- TSS 描述符 16 字节：低 8 字节同 GDT 条目（base 低 32 位）、@8..11 为 base 位 32..63（u32）、@12..15 保留且清零；access 用 `GDT_ACCESS_TSS()` / `GDT_ACCESS_TSS_BUSY()`
- TSS64 104 字节：`reserved` 4 @0、`rsp0` u64 @4、`rsp1` u64 @12、`rsp2` u64 @20、`reserved` 8 @28、`ist1..ist7` u64 @36..84（步长 8）、`reserved` 8 @92、`reserved` 2 @100、`io_map_base` u16 @102

**助手 API**

| 签名 | 行为 |
| --- | --- |
| `bool setIdtGate(u8* entry, u64 handler, u16 selector, u8 ist, u8 typeAttr)` | 写 16 字节门；handler 拆到 offset_low / mid / high；reserved 清零；`ist > 7` 返回 false |
| `bool setIdtr(u8* out, u64 base, u16 limit)` | 写 10 字节 IDTR（limit u16 @0、base u64 @2） |
| `bool setGdtr(u8* out, u64 base, u16 limit)` | 写 10 字节 GDTR |
| `bool setGdtEntry(u8* out, u32 base, u32 limit, u8 access, u8 flags)` | 写 8 字节 GDT 条目；limit 取低 20 位，flags 取高 4 位 |
| `bool setTssDescriptor(u8* out, u64 base, u32 limit, u8 access, u8 flags)` | 写 16 字节 64 位 TSS 描述符；base 64 位，@12..15 清零 |
| `bool zeroTss(u8* tss)` | 清零 TSS64 的 104 字节 |
| `bool setTssRsp0(u8* tss, u64 rsp)` / `setTssRsp1` / `setTssRsp2` | 写 RSP0 / RSP1 / RSP2 |
| `bool setTssRsp(u8* tss, s32 idx, u64 rsp)` | 写 RSP`idx`（0..2，越界返回 false） |
| `bool setTssIst(u8* tss, s32 idx, u64 rsp)` | 写 IST`idx`（1..7，越界返回 false） |
| `bool setTssIoMapBase(u8* tss, u16 off)` | 写 I/O map base 偏移（@102） |
| `s32 archLayoutCheck()` | 布局常量自检；0 = 通过，非 0 = 首个不一致项编号 |

**校验、纯函数与限制**

- 空指针、`ist > 7`、RSP 索引越界（不在 0..2）、IST 索引越界（不在 1..7）时助手返回 `false` 且不写缓冲区；偏移查询函数越界返回 `-1`
- 继承 `bool` 返回值仅表示参数校验与写入是否发生；不校验 selector / type_attr / base 的架构合法性
- 助手无全局状态、无隐式初始化、无运行时依赖；不自动构造全局 IDT / GDT / TSS，不写 `u8` 缓冲区之外的内存；全局表、对齐与加载顺序由使用方管理
- 装载描述符寄存器（`lgdt` / `lidt` / `ltr`）与建立 TSS / IST / ring3 仍由使用方用 `#asm` 或汇编执行；本批次不做 TSS 自动配置与 ring3 切换
- 回归：`make test-arch-defs`（`tests/tools/check-arch-defs.py`）：常量值、各助手字节布局、非法参数、`--elf` 与 `--emit + gcc` 两条路径、`--obj --freestanding` 的 `nm -u` 为空、`--gc` 保留 / 裁剪

---

## 27. 附录：外部接口（全局数据）

全局数据的 `export` / `extern` 规则见[第 20 章](#20-全局数据)：`export` 数据符号为简单名，`extern` 数据声明无定义、由汇编 / C 提供；`extern` 数组符号约定为符号指向首元素、长度头在 `sym-8`。

---

## 28. 内联汇编语句

内联汇编语句把一小段 x86_64 汇编直接嵌在普通函数、方法、构造器、析构器、普通块、循环或 `try` 块里。与 `#asm` 裸汇编函数（第 25 章）不同，内联汇编不替代宿主函数：宿主函数照常生成序言、尾声、清理帧与异常 handler，块内不写自动序言/尾声。

### 28.1 语法与位置

```
asm { 原始汇编文本 }
```

- 语法固定为 `asm { ... }`；`asm` 是**上下文关键字**，不是保留字（第 2.3 节关键字表不变）。只有语句位置且其后（跳过空白与注释）紧跟 `{` 时，才按内联汇编语句识别
- `asm(...)` 内建函数调用（第 26 章）、名为 `asm` 的变量/字段/函数/类、`asm` 后不是 `{` 的普通标识符用法均不受影响
- 只作**语句**：可出现在函数体、方法、构造器、析构器、普通块、`if`/`for`/`while`/`foreach`/`switch`/`try`/`catch`/`finally` 的语句位置；允许空块 `asm {}`
- 不能作表达式，不能作顶层声明，不能写进 `#asm` 函数体或其他内联汇编块（后者由原始文本规则整体处理）；表达式中写 `asm { ... }` 为解析错误，顶层 `asm { ... }` 为解析错误
- 其他候选格式 **不采纳**：`!asm { ... }`、`[asm] { ... }`、`::asm { ... }`、`asm:: { ... }`、`<asm> { ... }` 均保持解析错误，不产生内联汇编语句
- `{ ... }` 内是原始汇编文本，规则同 `#asm`：以换行或 `;` 分隔指令/标签；`#` 到行尾为行注释，`/* */` 为可跨行块注释，行首（允许前导空白）的 `//` 为整行注释；字符串与注释内的花括号不参与配对
- 原文中写 Mortise 语句（如 `x = x + 1;`）不按 Mortise 语法解析，由汇编器报 `unknown instruction` 并带生成文本行号
- 文本中可写内置汇编器支持的指令与操作数（第 25.4 节：通用整数 / 分支 / 标量 SSE、`in`/`out`、`rdmsr`/`wrmsr`、`cpuid`/`rdtsc`、`cli`/`sti`/`hlt`、`lgdt`/`lidt`/`ltr`/`iretq`/`int`、`invlpg`、`mov crN`、`mov sreg`、`swapgs`/`sysret`、`pushfq`/`popfq`/`pause` 等特权指令，以及屏障 / 缓存 / 预取、`bswap` / `popcnt` / `lzcnt` / `tzcnt` / `bsf` / `bsr`、`bt*`、`rol` / `ror`、`shld` / `shrd`、完整 `cmovcc` / `setcc` / `jcc` 条件别名、`movbe` / `movnti` / `rdrand` / `rdseed`、SSE / SSE2 / SSSE3 / SSE4 的 xmm packed 指令与转换、AVX / AVX2 / FMA3 的 VEX 指令（`ymm0..ymm15`，见 §25.4 第二批）；内存操作数 `[reg]`、`[reg ± imm]`、`[reg + index*scale + disp]`、`[rip + sym]`，宽度前缀含 `xmmword ptr` / `oword ptr` / `ymmword ptr`）。**EVEX / AVX-512（`zmm` / `k` 掩码）、APX、AES / SHA / BMI 等尚未编码**；这些指令目前只能经 `--emit` 交 GNU as（见第 25.5 节与 docs/15 待确认）

### 28.2 访问 Mortise 变量、全局数据与块内标签

- **局部变量 / 形参（含 `this`）**：文本中 `[name]`，`name` 是当前语句位置可见的局部变量或形参时，改写为其栈槽地址 `[rbp±off]`（槽位按编译器布置；局部变量可写 `[name ± 立即数]`）。局部变量始终在栈槽，块前后都由编译器从槽读写
- **全局数据**：`name` 不是局部/形参，但匹配当前可见的全局数据时，改写为数据符号的 RIP 相对形式 `[rip + sym]`。可见范围：`export` 数据（简单名）、`extern` 数据（简单名）、同一 `(package, namespace)` 的命名空间全局数据、同一源文件的文件局部全局数据；`sym` 是实际发射符号（`export`/`extern` 为简单名，命名空间 / 文件局部按 mangle 结果）
- **寄存器优先**：`[name]` 的 `name` 是寄存器名（`rax`/`eax`/`r8`…、`xmm0`…、`ymm0`…、`rip` 等）时按寄存器原样交给汇编器，不按变量解析；其它寄存器与内存操作数写法照第 25.4 节的现有语法
- **解析失败**：`[name]` 既不是可见局部/形参，也不是可见全局数据时，编译期报错并带函数名与源行号（如 `inline asm in function 'f' line N: unknown operand '[x]' (...)`）；`[rip + sym]` 等已完整书写的符号形式原样保留；含 `$` / `.` 的非普通标识符也不按变量解析，交汇编器按符号处理
- **块内标签**：语句块内可在独占一行（忽略前导空白，可跟 `#` 注释或 `;`）写 `name:` 定义块局部标签；同块重名报错。块内 `jmp name` / 条件跳转 / `call name` / `loop* name` 中引用本块定义的标签时，改写为唯一符号 `__iasm$<块号>$<name>`；标签只在本块可见，不泄漏到其它函数或其它内联汇编块，不同块可同名
- **其他符号**：`call 导出函数名` / `extern` 声明的简单名、`[rip + sym]` 里的全局符号照常写；非 `export` / `extern` 的 Mortise 函数符号带 mangle/签名，不能直接写 Mangling 后的 Mortise 函数名（需要从内联汇编调用时，用 `export` / `extern` 简单名或块内标签）；未知符号由汇编器报 `undefined symbol`
- 内联汇编不改变 `asm` 查找：`[name]` 只按当前宿主函数的局部/形参与全局数据表解析，不做 Mortise 表达式解析

### 28.3 破坏 / 屏障契约

- 内联汇编语句视为对 **caller-saved 寄存器（`rax`、`rcx`、`rdx`、`rsi`、`rdi`、`r8`–`r11` 与 `xmm0`–`xmm15` / `ymm0`–`ymm15`）、标志位和内存** 的破坏；编译器不把活跃值放在这些寄存器里跨块保留（局部值在栈槽，块后重新从槽读，块前写入 `[name]` 的值块内可见，块内写入的值块后可见）
- **callee-saved 寄存器（`rbx`、`rbp`、`r12`–`r15`）** 由作者按 SysV 自行保持（可在块内 `push` / `pop`）；编译器不自动保存 / 恢复
- **`rbp` / `rsp` 归编译器所有**：修改它们（包括破坏栈对齐或帧链）为未定义行为；块内使用 `push` / `pop` 时作者需自行配对并保持调用点栈对齐
- 宿主函数继续正常生成序言 / 尾声 / 清理帧 / 异常 handler；内联汇编块本身不生成 prologue / epilogue，也不自动处理拥有型局部对象的析构
- 语义检查（未初始化、移动、借用、`readonly`）不解析内联汇编原文里的内存读写：`asm` 对局部/全局的修改对数据流分析不可见，需要初始化/所有权保证的局部变量由作者先满足检查；赋值/派生/借用的可见性由作者负责（待确认项见 docs/15）

### 28.4 优化、ICF、产物与限制

- **优化 / ICF**：含内联汇编的函数由码生在函数两侧输出 `# MORTISE_INLINE_ASM_FUNC_BEGIN` / `# MORTISE_INLINE_ASM_FUNC_END`，块文本两侧输出 `# MORTISE_INLINE_ASM_BEGIN` / `# MORTISE_INLINE_ASM_END`。文本层窥孔优化整函数跳过（不把 load/store 跨越块优化、转发、删除或跨块提升为寄存器），函数体去重（ICF）不合并含内联汇编的函数；不含内联汇编的函数优化行为不变
- **`--emit`**：标记与原文（经 `[name]` / 标签改写后的文本）原样进入生成文本，交 GNU as 汇编；原文中未改写的文本逐字保留
- **`--elf` / `--obj` / `--shared`**：由内置汇编器汇编同一生成文本；导出函数 / 库单元照常写入元数据，元数据 **ABI 仍为 5**，不新增字段；`--lib` 消费方按普通调用 / 元数据使用
- **`--gc`**：内联汇编不改 GC。`export` 顶层函数与 `export` 全局数据是根，照常保留；asm 原文里的 `call name` / `[name]` 文本引用**不计入 GC 根**：只被内联汇编文本引用的非 `export` 顶层函数可能被当作不可达裁剪（编译为汇编时才会暴露 `undefined symbol`）；此类函数应声明为 `export`，或由普通 Mortise 代码可达
- **`--freestanding`**：生成文本（含内联汇编原文）照常做运行时符号扫描；原文中按名字引用的运行时符号（如 `call __alloc`）计入并报错，注释内的不计
- **`--target windows`**：解析 / 语义 / `--check` / PE 构建路径不回归；内联汇编原文仍按 SysV 约定书写（与 `#asm` 同，不做 win64 ABI 自动适配）
- **`--check`**：只做语法与语义检查，不解析原始汇编文本；`[name]` 解析、块内标签重名、未知指令 / 汇编错误在 `--emit` / `--elf` / `--obj` / `--shared` 的码生或汇编阶段报告（`[name]` / 重复标签为码生诊断，带函数名与源行号；汇编器错误带生成文本行号）
- **限制**：内置汇编器已支持 packed SSE（SSE / SSE2 / SSSE3 / SSE4，`xmm0..xmm15`）与 AVX / AVX2 / FMA3 的 VEX 形式（`ymm0..ymm15`，见 §25.4）；EVEX / AVX-512（`zmm` / `k` 掩码）、APX、AES / SHA / BMI 与表外指令未编码（待确认清单见 docs/15 §7.3）；无寄存器约束 / 自动 clobber 声明、无自动栈对齐与 callee-saved 保存；`[name]` 只覆盖局部/形参/`this` 与全局数据，不支持字段 / 数组下标 / 复合表达式；块内标签不同于全局符号，不能跨块或跨函数引用；GC 文本引用限制见上；数据流检查不感知 asm 内存副作用（见 §28.3）
