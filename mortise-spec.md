# Mortise 语言规范

> 版本：0.2（核心设计已定稿）
> 状态：核心语言设计已确定；待确认事项见文末，剩余为后续扩展（GUI 抽象、注解进阶生成等）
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
   - 7.1 类种类与声明 / 7.2 接口类 / 7.3 抽象类 / 7.4 枚举类 / 7.5 implements 与 override / 7.6 字段 / 7.7 实例成员访问 / 7.8 构造函数 / 7.9 析构函数 / 7.10 继承与 super() / 7.11 转换 from/transform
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
- 不能与[关键字](#23-关键字)重名。

### 2.3 关键字

以下为保留字，不可用作标识符：

```
package  import  namespace  class  copy  extends  interface  implements
override  enum  abstract  annotation  transform  from  iteration  construct
new  self  public  private  final  super  throw  try  catch  if  else  for
while  foreach  switch  case  default  break  continue  return  void
true  false  null  this  library  instance
```

> 注：`self` 是权限级别修饰符（文件内可见），与 `this`（当前实例成员访问）不同，见[第 7.2 节](#72-字段)与[第 7.3 节](#73-实例成员访问)。<br>
> `copy` 是类修饰符，声明**复制类型**（赋值=拷贝），见[第 10.4 节](#104-复制类型copy-类)。<br>
> `annotation` 声明**注解类型**，见[第 15.1 节](#151-注解annotation)。<br>
> `iteration` 声明**迭代协议**（`iteration T { return T[]; }`），见[第 7.12 节](#712-迭代协议iteration)。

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
- 标准库 `mortise.lang` 提供 `String` 类，可通过 `transform` / `from` 与 `char[]` 互转（见[第 7.6 节](#76-转换)）。

```mortise
String a = "hello";        // 通过 from char[] 构造
char[] text = a;            // 通过 transform char[] 转换
```

### 3.7 变量与不可变性

- 变量**默认可变**，无 `mut` 关键字。
- 需要不可变时用 `final` 修饰，`final` 变量一旦赋值不可再修改。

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

---

## 4. 包与导入

### 4.1 package

`package <包路径>;` 声明当前文件所属的包。包路径用点号 `.` 分隔。

```mortise
package myApp;
package tenon.display.desktop;
```

### 4.2 import

`import <包路径>.<namespace>[::成员];` 导入一个命名空间或成员。

| 形式 | 说明 |
| --- | --- |
| `import tenon.system.memory;` | 导入 `memory` 这个 namespace |
| `import tenon.system.memory::alloc;` | 导入 `memory` 下的成员 `alloc`（函数） |
| `import tenon.system.memory::*;` | 导入 `memory` 下所有成员 |
| `import tenon.system.**;` | 导入 `tenon.system` 下所有 namespace 及其成员；若重名则报错 |

```mortise
import tenon.display.desktop.WindowHandle;          // 导入类成员
import tenon.display.desktop.structure::*;         // 导入 namespace 下所有成员
import tenon.display.desktop.service;               // 导入 namespace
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

```mortise
class MyWindow implements service {
    override service::createWindow WindowHandle makeWindow(u32 id) { ... }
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
  - `super()` 必须是子类构造器的**第一条语句**（否则报错）。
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
- 同一个类里 `iteration` 与 `transform` / `from` 无冲突；`transform` / `from` 仍是**编译期静态解析**。

用法：`foreach (s32 x in bag) { ... }`（`bag` 为 `Bag` 或 `Iterable<s32>`）。

**借用规则（Rust 式）**：`foreach (x in coll)` 对 `coll` 取**不可变借用**，循环体内对 `coll` 的写操作
（下标赋值、字段赋值、方法调用、`++`/`--`、取可变引用）是编译错误：

```
cannot modify 'coll' while iterating over it (foreach takes an immutable borrow of the collection, Rust-style)
```

需要边遍历边修改时，先复制到临时数组再遍历副本。

---

## 8. 系统调用与服务

系统调用/服务 API 通过**接口类**表达，类用 `implements` + `override` 提供实现。系统调用号由库文件（`.lib`）内部承载，应用层不接触。

> 本语言**没有**独立的顶层 `syscall` / `implement` 声明关键字——系统调用一律通过接口类 + `implements`/`override` 表达（见[第 7.5 节](#75-实现接口-implements-与-override)）。

### 8.1 服务接口

服务 API 声明为接口类（见[第 7.2 节](#72-接口类-interface)），方法签名即服务协议。

```mortise
public final interface service {
    WindowHandle createWindow(CommonWindow window);
}
```

### 8.2 实现服务

类用 `implements` 声明实现某服务接口，用 `override` 提供实现（见[第 7.5 节](#75-实现接口-implements-与-override)）。

```mortise
class MyWindow implements service {
    override service::createWindow WindowHandle makeWindow(CommonWindow window) { ... }
}
```

### 8.3 系统调用号

- 系统调用号由 `.lib` 内部承载（见[第 15.4 节](#154-动态库lib)），编译库时由工具链从 Tenon 编号表填入。
- 应用层通过接口方法调用，**永不接触系统号**。

---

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
- 可用 `extends` 加上界约束，限定必须继承自某类或实现某接口：

```
class <类名><T extends <父类/接口>> { ... }
```

```mortise
class SortedList<T extends Comparable> { ... }
```

> 暂只支持**单上界**；多上界（`T extends A, B`）留待以后扩展。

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

所有权机制下，**普通 `class` 是所有权类型**：赋值/传参即移动，值只能被消费一次。但系统中常有一类**轻量、非持有的句柄**（如 `THandle`、`WindowHandle`、`ButtonComponent`）——它们只是对**别处托管的对象**的表达（在 Tenon 中即一个 `u32` id / 指针宽整数），本身**不拥有任何内存**。

这类类型用 **`copy` 修饰符**声明为**复制类型**，语义等价于 Rust 的 `Copy`：本应发生的"移动"被改为**拷贝**，因此原值仍可用。

```mortise
copy class WindowHandle
{
    self u32 id;

    void show() { ... }
    void addComponent(WindowComponent& c) { ... }
}
```

`copy class` 表示：**赋值 / 传参 / 返回 = 拷贝而非移动**，原值与副本都有效。`copy` 是类修饰符，可与其它修饰符组合（如 `final copy class Widget`：不可继承 + 可复制）。

```mortise
WindowHandle mainWindow = service::createWindow(window);
WindowHandle copy = mainWindow;   // 拷贝，两者都可用
mainWindow.show();                // 原值仍有效
```

**与跨进程传递结合（Tenon）**：像 `addComponent(button)` 这样的调用，实际上是把 `button` 的**值**（几个字段/句柄整数）拷贝进一条 RPC 消息（`rpc_msg_t{object_id, opcode, size, data[]}`，见 `kernel/include/service.h`），经 syscall（`SYS_SEND`）+ SHM 发给 DisplayService；发送后本地 `button` 即被丢弃。因此按钮/组件也是复制类型——传的永远是值，本地不持有远程对象。

**规则：**

- **复制类型（`copy class`）**：赋值 / 传参 / 返回 = **拷贝**（成员级浅拷贝），无"被移动后失效"。适用于句柄、id、坐标、小型值对象。
- **所有权类型（`class`）**：赋值 / 传参 / 返回 = **移动**，原值失效。
- **允许的字段**：内建标量（`u8`~`u64`、`s8`~`s64`、`f32/f64`、`usize/ssize`、`char`、`bool`）、其它 `copy class` 类型、裸指针 `T*`（平凡可复制）。
- **禁止的字段**：所有权 `class` 字段、`copy class` 内的数组（数组拷贝语义尚未定义）——出现即编译错误。
- **析构**：复制类型不得拥有资源，因此**不定义析构函数**（或为平凡析构）；拷贝后不会有副作用清理。
- **本质**：复制 = 按成员逐位拷贝，代价低廉（几个机器字），因此被频繁跨进程传递也没有所有权开销。

> **结论**：改动所有权机制后，`THandle`/`WindowHandle = ...` **依然可用**——只要把句柄类型声明为 **`copy class`（复制类型）**，赋值就是拷贝而非移动，不存在"被消费一次后失效"的问题。

---

## 11. 控制流

支持以下控制流语句：

| 语句 | 说明 |
| --- | --- |
| `if (条件) { } else { }` | 条件分支 |
| `for (初始化; 条件; 步进) { }` | 计数循环 |
| `while (条件) { }` | 条件循环 |
| `foreach (T 变量 in 集合) { }` | 遍历集合 |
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

- `.`：实例成员访问。
- `::`：namespace / 静态成员访问。
- `this.xx`：访问当前类中的成员。
- `namespace.xx`：访问同一 namespace 下非 `self` 修饰的成员。

```mortise
this.count = 0;              // 当前实例成员
window.setTitle("myApp");    // 实例方法
service::createWindow(window); // namespace 成员
```

### 13.3 对象创建

`new <类名>` 创建对象实例。

```mortise
CommonWindow window = new CommonWindow;
String s = new String;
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
- Mortise 的 `syscall` 声明在编译期映射到这个 ABI：每个参数编译为机器字（不足 64 位时扩展），返回值截断为目标宽度。
- 系统调用号与 `user/syscall.h` / `kernel/include/syscall.h` 保持一致（`SYS_*` 常量）。

**常见约定**

- 字符串为 `null` 结尾的 `char[]`（C 兼容）。
- 窗口句柄、尺寸、坐标等跨层结构通常用 `u32` 表达（见 `tenon-desktop` 的 `desk.h`：`u32 win_id`、`u32 x,y,w,h`）。
- 鼠标增量、有符号局部坐标为 `s16`/`s32`。

**命名提醒**

- 内核中的 `kernel/mortise/` 模块是**内核终端行编辑模块**（`mortise_read`/`mortise_write` 系统调用的实现），与本语言的 Mortise **无关**——两者只是同名。

**GUI 抽象（待实现）**

- 规范示例中的 `tenon.display.desktop.service::createWindow`、`CommonWindow`、`WindowComponent`、`ButtonComponent` 等是一个面向 Mortise 的**高层对象式 GUI 抽象**。
- 当前桌面环境（`tenon-desktop`）是 C 实现、基于 RPC（`SYS_SEND`/端口 10）+ SHM 的协议（`desk.h` 的 `desk_msg_t` + opcode），尚无对应的 Mortise 层。该包是面向未来的设计，具体映射待补充。

---

### 15.4 动态库（`.lib`）

`.lib` 是 Mortise 的动态库产物（类比 DLL/SO），预编译后安装进 Tenon 系统库目录，由程序在运行时动态绑定调用。它同时是**系统调用号的承载层**：库内部完成系统调用，应用层永不接触系统号。

#### 15.4.1 产物与声明

- 一个编译单元（`.mor`）要么产出可执行文件 `.elf`，要么产出动态库 `.lib`。
- **显式声明**：`library namespace <名称>;` 明确该单元编成 `.lib`。它**同时就是本文件的 `namespace`
  声明**（见[第 5 章](#5-命名空间)），并把该 namespace 标记为**库命名空间** —— **库的身份就是它的命名空间**。
- **隐式推断**：不带 `library` 且含 `main` 入口 → `.elf`；无 `main` → 默认按 `.lib` 处理。
- 一个 `.lib` 编译单元**不应含 `main`**（库无入口），`library` 关键字可顺带检查此约束。
- **一致性要求**：一个 namespace 被声明为库命名空间后，**同 namespace 的所有文件都必须用
  `library namespace` 声明**，不得与普通 `namespace <名称>;` 混用；否则报声明冲突（编译期错误）。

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
  .data/.bss 全局数据
  .dynsym/.dynstr  动态符号（loader 用）
  .mortise  Mortise 语言级元数据（自定义段，SHF_ALLOC，随 ELF 加载）
```

`.mortise` 段随 ELF 加载进内存（只读、多进程共享物理页），运行时 loader 与编译期工具链读同一份数据。其额外内存开销为元数据自身大小（典型几 KB 到几十 KB），可忽略。

#### 15.4.4 `.mortise` 元数据内容

```
.mortise
├─ 头：magic "MORTISE", ABI 版本, 目标架构(x86_64), 端序, 各子表偏移/大小
├─ 符号表   导出 API：函数/类/方法（名字已是限定名 mangle：`<package>$<namespace>$<名字>`）
│           每个符号 = 名字 + 签名(返回/参数) + 所有权/借用标注 + 可见性(public/private/self)
├─ 类型表   规范类型定义：结构布局(字段偏移/大小/对齐)、copy-vs-move、vtable 有无
├─ 泛型实例表  库内已实例化的泛型（自身用到 / 导出声明出现 / 显式 `instance` 声明，见 9.3；外部直接复用，不重复实例化）
├─ 注解表   @Name(参数) → 目标成员（库内定义的注解可被导入方使用）
├─ syscall 表  内部 API → 系统号（编译库时由工具链从 Tenon 编号表填入，仅登记/文档用途）
├─ 依赖清单  本库 import 了哪些 .lib（名字 + ABI 版本，供 loader 传递解析）
└─ 常量池  字符串字面量等
```

#### 15.4.5 跨库类型与所有权检查

`.mortise` 的符号表/类型表携带**完整签名（含所有权/借用标注）与成员布局**，因此：

- 应用 `import` 后调用 `desktop::createWindow(...)`，编译器读元数据即可校验类型与借用。
- **动态链接边界上仍做编译期所有权/借用检查**——这是 Mortise 动态库区别于 C `.so` 的关键。
- 库内定义的注解、泛型实例可被导入方直接使用。

#### 15.4.6 syscall 登记

- 库内代码在编译时把系统号作为**立即数写进 `.text`**（最快，无间接层）。
- `.mortise` 的 syscall 表仅做登记/文档用途，供 loader 校验与权限登记，**不参与运行时替换**。
- 应用层通过库导出的高层函数完成系统调用，**永不接触系统号**（见[第 8.2 节](#82-syscall)）。

#### 15.4.7 版本与更新

- `.mortise` 头含 **ABI 版本**：编译器/loader 在 `import` 时硬性核对，不匹配即报错，避免"库升级但应用按旧签名链接"的静默错。
- 可选**包版本**：由安装元数据 / 工具链携带，**不属于语言语法**（`library namespace <名称>;` 不接受版本参数）。
- **更新方式为直接替换 `.lib` 文件**（重新编译并替换），不做运行时热更新。

---

## 16. 完整示例

### 16.1 窗口应用

```mortise
package myApp;

import tenon.display.desktop.WindowHandle;
import tenon.display.desktop.structure::*;
import tenon.display.desktop.service;
import mortise.lang.arrays;

namespace main;

s32 main(char** args)
{
    CommonWindow window = new CommonWindow;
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

    // 在移动 window 之前完成对 window 的最后操作
    window.refresh();

    // createWindow 以值接收，window 的所有权被移动给系统。
    // 返回的 WindowHandle 是 copy class 复制类型：按值拷贝回来，mainWindow 正常可用。
    WindowHandle mainWindow = service::createWindow(window);
    mainWindow.show();

    // ButtonComponent 也是 copy class 复制类型：
    // addComponent 把 button 的值拷贝进 RPC 消息发给 DisplayService，之后 button 被丢弃
    WindowComponent button = new ButtonComponent("buttonA");
    button
        .setLocateX(10)
        .setLocateY(-10)
        .setSizeX(10)
        .setSizeY(10);

    mainWindow.addComponent(button);
}
```

### 16.2 字符串类

```mortise
package mortise.lang;

import tenon.system.memory;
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
| 2 | 泛型约束语法 | **已定（作者决定）**：`T extends <父类/接口>`，默认无约束，暂仅单上界（见[第 9.2 节](#92-约束)） |
| 3 | 异常捕获语法 | **已定**：C++ 风格 `try/catch/throw`，多 `catch` + `catch(...)` + `finally`（保留）（见[第 12 章](#12-异常处理)） |
| 4 | **注解 `annotation`** | **已定**：声明式 `[权限] annotation <名> [extends ...] { 参数 }`；内置 `@Getter`/`@Setter`/`@Data` 生成规则已定义（见[第 15.1 节](#151-注解annotation)） |
| 5 | **`main` 函数签名** | **已定**：`s32 main(char** args)`，args 为以 `null` 结尾的字符串数组，返回退出码 `[0,255]`、`0`=成功（见[第 14 章](#14-入口点)） |
| 6 | **所有权 / 借用细则** | **已定**：与"默认可变、`final` 只读"统一，**`&` 默认可变**（独占借用）、`final Foo&` 不可变（可多并存）；与 Rust 的 `&` 默认不可变不同，为命名一致性的有意背离（见[第 10.2 节](#102-所有权细则)） |
| 7 | **Tenon 对齐细则** | 基础类型与 ABI 已对齐（见[第 3.1 节](#31-基础类型)、[第 15.3 节](#153-系统对接tenon)）；`tenon.display.desktop` 高层 GUI 抽象为面向未来设计，待实现 |
| 8 | **复制类型 `copy class`** | **已定**：用关键字 `copy class` 声明复制类型，取代原注解方案（见[第 10.4 节](#104-复制类型copy-类)）；字段约束已细化：仅含标量/复制类型/裸指针，禁所有权类与数组，无析构；`copy` 已加入保留字 |
