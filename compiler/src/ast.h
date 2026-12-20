/* SPDX-License-Identifier: Apache-2.0 */
/* ast.h — Mortise 抽象语法树定义
 *
 * 约定：每个节点以 struct mc_node 作为首基类（可强转）
 * `next` 仅用于"同层列表"链接（声明表、成员表、语句表、实参表、形参表等）
 * 子节点用显式字段持有
 */
#ifndef MORTISE_AST_H
#define MORTISE_AST_H

#include "token.h"

enum mc_node_kind {
    MCN_TU,               /* 顶层声明列表 */
    /* 顶层 */
    MCN_PACKAGE,
    MCN_LIBRARY,          /* library namespace <名>; */
    MCN_NAMESPACE,
    MCN_IMPORT_SIMPLE,    /* import a.b[.c] */
    MCN_IMPORT_NS,        /* import a.b.ns::* */
    MCN_IMPORT_STAR2,     /* import a.b.** */
    MCN_ANNOT_DECL,
    MCN_ANNOT_USE,        /* @Name 使用 */
    MCN_INSTANCE_DECL,    /* instance <泛型类型>;（仅库单元，规范 9.3） */
    MCN_CLASS,            /* class / copy class / interface / abstract / enum */
    MCN_ENUM_CONST,       /* 枚举常量：Name / Name = value / Name(args) */
    /* 类成员 */
    MCN_FIELD,
    MCN_METHOD,
    MCN_GLOBAL,           /* 顶层全局数据声明 */
    MCN_OVERRIDE,         /* override <iface>::<method> <ret> <name>(params) {} */
    MCN_CONSTRUCTOR,
    MCN_DESTRUCTOR,
    MCN_TRANSFORM,
    MCN_FROM,
    MCN_ITERATION,        /* iteration T; / iteration T { return T[]; } */
    MCN_PARAM,
    /* 语句 */
    MCN_BLOCK,
    MCN_IF,
    MCN_FOR,
    MCN_WHILE,
    MCN_FOREACH,
    MCN_SWITCH,
    MCN_CASE,
    MCN_BREAK,
    MCN_CONTINUE,
    MCN_RETURN,
    MCN_THROW,
    MCN_CONSTRUCT,        /* construct v1, v2, v3;  (from 体内简写) */
    MCN_TRY,
    MCN_CATCH,
    MCN_EXPR_STMT,
    MCN_VAR_DECL,
    MCN_INLINE_ASM,       /* 内联汇编语句 asm { ... }：text 为花括号之间原文 */
    /* 表达式 */
    MCN_INT_LIT, MCN_FLOAT_LIT, MCN_CHAR_LIT, MCN_STRING_LIT,
    MCN_BOOL_LIT, MCN_NULL_LIT,
    MCN_IDENT, MCN_THIS, MCN_SUPER,
    MCN_ASSIGN, MCN_BINARY, MCN_UNARY, MCN_POSTFIX,
    MCN_CALL, MCN_MEMBER, MCN_NS_MEMBER, MCN_INDEX,
    MCN_NEW, MCN_FILL, MCN_TERNARY, MCN_CAST,
    MCN_TYPE,
};

enum mc_access { MA_NONE = 0, MA_PUBLIC, MA_PRIVATE, MA_SELF };
enum mc_type_kind { MT_PRIMARY, MT_PTR, MT_REF, MT_ARRAY };

struct mc_node {
    enum mc_node_kind kind;
    mc_src_loc loc;
    struct mc_node *next;
    /* 来源单元信息（多文件合并编译时由 main.c 标记）：`unit_id` 是输入文件序号，
     * `src_file` 是文件名；命名空间/包/import 都是**按文件**作用的（规范 4/5），
     * 故 sema/codegen 都要靠它区分「哪个文件声明的」与「哪个文件在引用」 */
    int unit_id;
    const char *src_file;
    /* `.lib` 消费侧（规范 15.4，阶段 2）：该节点由 `lib.c` 从库的 `.mortise` 元数据构造，
     * 只作为**外部声明表**参与解析/类型检查/码生查找 —— sema 不检查其函数体，
     * codegen 不发射它的方法/构造器/虚表（那些已在库对象里） */
    int is_external;
};

struct mc_int_lit   { struct mc_node base; long long value; };
struct mc_float_lit { struct mc_node base; double value; };
struct mc_str_lit   { struct mc_node base; char *text; };         /* 字符串/字符原样文本 */
struct mc_ident     { struct mc_node base; char *name;
                      char *ns_qual;   /* `ns::name` 的命名空间限定段（无则 NULL） */
                      /* `implements` 列表项的解析结果（sema 盖章；codegen 发接口虚表指针时用它） */
                      const struct mc_class *iface_resolved;     int bare_field;   /* 规范 7.11：裸字段名（`text` 即 `this.text`），由 sema 标记 */
                      const struct mc_node *resolved_global;   /* 顶层全局数据引用（sema 盖章；码生取符号名） */
                      struct mc_generics *generics;  /* `implements I<s32>` / 接口 `extends I<s32>` 的类型实参（无则 NULL） */
};

struct mc_lexpath {
    struct mc_node base;
    char **segs;   /* 点分成分（可含关键字，如 annotation） */
    int    nsegs;
    char  *member; /* `import a.b.ns::m;` 的 `m`（显式成员导入，区别于点分的 `import a.b.ns;`） */
};

struct mc_generics {
    struct mc_node base;
    struct mc_node *params;   /* mc_param 列表（仅 name） */
};

struct mc_class;   /* 前向声明（类型的解析结果要指回类声明） */

struct mc_type {
    struct mc_node base;
    enum mc_type_kind tkind;
    char   *name;             /* MT_PRIMARY 时的类型名 */
    /* 类类型的**解析结果**（sema 在 resolve_type 里盖章）：codegen 用它取代「按源码名查找」
     * 类的身份因此从「源码名」变成「限定符号名」（`ns` 同名的两个类不再混淆）
     * 只有非泛型类类型会被盖章（泛型实例的键仍是 name+实参，见 mangle_type） */
    const struct mc_class *resolved;
    /* 1 = 来自 `.lib` 元数据（lib.c 构造的声明）：其未解析类型名不走
     * 「源侧已报错的 error type」短路 —— 元数据坏掉时转成显式诊断（见 lib.c 的坏元数据检查） */
    int from_external;
    char   *ns_qual;          /* `ns::Type` 的命名空间限定段（解析用；符号名仍由 name 决定） */
    char   *qual;             /* 可选的 'final ' 等前导限定 */
    int     is_readonly;      /* `readonly T`：对象（含元素/字段）只读限定 */
    int     is_volatile;      /* `volatile T`：访问（含元素/字段/指针目标）易失限定 */
    struct mc_type *elem;     /* 指针/引用/数组 → 基础类型 */
    struct mc_generics *generics;
    struct mc_node *size;     /* 数组定长（new Type[size]），空数组为 NULL */
};

struct mc_param {
    struct mc_node base;
    struct mc_type *type;
    char *name;
    int   varargs;
    int   has_bound;   /* 兼容：n_bounds > 0（`type` = 第一个要求类型） */
    int   n_bounds;    /* 泛型类型参数的要求个数（`require A & B`） */
    struct mc_node *bounds;   /* MCN_TYPE 节点链：要求类型（名义类/接口/基础类型） */
    int   used;        /* 类型参数是否被引用（--warnings 未使用类型参数） */
    struct mc_node *default_value;   /* 注解参数默认值（规范 15.1.1，可省略） */
    int   is_final;    /* `final T& p`：不可变借用（规范 10.2 只读借用） */
};

struct mc_annot_use {
    struct mc_node base;
    char   *name;
    struct mc_node *args;     /* 实参列表：mc_assign(name=expr) 或 mc_ident(expr) */
};

struct mc_member {            /* 字段/方法/构造/析构/transform/from */
    struct mc_node base;
    enum mc_access access;
    int is_final, is_abstract;
    int is_static;                        /* 静态方法：无 this、不占虚表槽、不继承（smth 行） */
    int is_export;                        /* 顶层 export：符号名 = 简单名，ELF 全局可见 */
    int is_extern;                        /* 顶层 extern：无函数体的外部声明 */
    int attr_align;                       /* #align(n)：字段对齐（0 = 无） */
    mc_src_loc attr_align_loc, attr_section_loc;
    char *attr_section_name;              /* #section("...")：顶层函数所在自定义节 */
    int used;                             /* 字段/方法：是否被访问/调用（未使用私有成员警告用） */
    int abstract_explicit;                /* 源码里**显式写了** `abstract`（无体方法也会置 is_abstract，两者不同） */
    struct mc_node *annot_uses;
    struct mc_generics *generics;         /* 函数/方法的类型参数表（无则 NULL） */
    int is_generic_inst;                  /* 1 = 泛型函数的单态化实例（sema 生成，不参与骨架检查） */
    int generic_bad;                      /* 1 = 泛型声明本身已有诊断（调用点不再补级联错误） */
    int uses_volatile;                    /* 1 = 函数体含 volatile 访问（码生标记，优化器/ICF 跳过） */
    int is_asm;                           /* 1 = #asm 裸汇编函数（body 为空，asm_body 为原始汇编文本） */
    char *asm_body;                       /* #asm 函数体原文（花括号之间逐字保留） */
    int is_builtin_asm;                   /* 1 = 编译器内建 asm()/asmVoid() 声明（mortise.arch.x86_64） */
    struct mc_type *type;                 /* 字段/返回/transform 目标/from 来源 */
    char *name;
    struct mc_node *params;               /* mc_param 列表 */
    struct mc_node *body;                 /* 语句列表 */
    struct mc_node *init;                 /* 字段初始值 */
    char *from_var;                       /* from 的变量名 */
    /* 顶层函数（规范 4/5）：声明所在的 package / namespace / 文件，以及**发射用符号名**
     * （由 sema 在收集阶段按限定名 mangle 后写入；codegen 一律用它发射标签与调用） */
    const char *decl_pkg, *decl_ns;
    const char *symname;
    /* 外部声明（`.lib` 元数据，is_external=1）：字段的固定布局 / 方法在虚表中的槽位
     * 布局不能本地重算 —— 必须与库编译时的结果逐位一致 */
    int ext_offset;   /* MCN_FIELD：字段偏移（库布局） */
    int ext_size;     /* MCN_FIELD：字段大小 */
    int ext_slot;     /* MCN_METHOD/MCN_OVERRIDE：虚表槽位（-1 = 非虚方法） */
    int ext_is_dtor;  /* MCN_DESTRUCTOR：占位成员（仅为 class_has_dtor 提供信息，不发射） */
    /* MCN_ITERATION：`type` 是**元素类型**，调用结果是它的数组
     * 缓存在这里，sema / codegen 取到同一个类型对象 */
    struct mc_type *iter_ret;
    int iter_override;   /* MCN_ITERATION：由 `override iteration T {...}` 声明（实现接口的协议） */
    /* 重载签名文本：形参类型的规范化键，`$0` = 无参；`$<type_key>` 串接
     * 本地成员由 sema 计算；外部成员从元数据 `mth` 行读入；用途：重载身份、符号后缀、虚表槽键 */
    char *sig_text;
};

enum mc_class_kind { MCK_CLASS, MCK_INTERFACE, MCK_ABSTRACT, MCK_ENUM };

struct mc_override {          /* override <iface>::<method> <ret> <name>(params) {} */
    struct mc_node base;
    char *iface;              /* 接口类名 */
    char *iface_ns;           /* `override ns::Iface::m` 的命名空间限定段（无则 NULL） */
    char *iface_method;       /* 接口方法名 */
    struct mc_generics *iface_generics;  /* `override I<s32>::m` 的类型实参（无则 NULL） */
    int is_static;                       /* 源码写了 `static override`（非法，sema 报错后忽略） */
    struct mc_type *type;     /* 返回值 */
    char *name;               /* 实现函数名 */
    struct mc_node *params;
    struct mc_node *body;
    /* 参数签名文本：槽键 = iface_method + sig_text，符号 = <类>_<name><sig_text> */
    char *sig_text;
    /* 目标接口声明（sema 按 `override <iface>::<method>` 显式定位后盖章）：
     * codegen 的接口槽键 = "$i$" + 接口身份 + "$" + iface_method + sig_text
     * 未定位到时为 NULL（codegen 回退到 iface 源码名） */
    const struct mc_class *iface_resolved;
    int uses_volatile;                    /* 1 = 函数体含 volatile 访问 */
};

/* 顶层全局数据（MCN_GLOBAL）：
 *   [public|private|self] [export|extern] global [final] T name[N] [= const];
 *   extern T name;（无 global）
 * 布局/段信息由 sema 校验常量初值后、码生发射前填写（size/align/section） */
struct mc_global {
    struct mc_node base;
    enum mc_access access;
    int is_final;                        /* final：绑定不可重新赋值 */
    int is_export;                       /* export：符号名 = 简单名、ELF 全局可见 */
    int is_extern;                       /* extern：无定义，按简单名引用外部符号 */
    struct mc_type *type;                /* 类型（含 readonly 标记） */
    char *name;
    struct mc_node *init;
    const char *decl_pkg, *decl_ns, *decl_file;
    const char *symname;                 /* 发射符号名（sema 填写） */
    /* 常量初值求值结果（sema 填写，码生/元数据共用） */
    int const_kind;                      /* 0=无初值/全零；1=整数/指针；2=字符串 */
    int const_state;                     /* 常量求值状态（0 未求值 / 1 求值中 / 2 已求值） */
    long long const_int;
    char *const_str;                     /* 解码后的字符串字节 */
    int const_len;                       /* 字符串字符数（不含 NUL） */
    int array_len;                       /* 数组元素个数（静态对象长度头值） */
    int size;                            /* 对象存储字节数（数组含 8 字节长度头） */
    int align;                           /* 实际生效对齐字节数（自然对齐与 #align 取大） */
    int section;                         /* 0=.data；1=.bss；2=.rodata */
    int attr_align;                      /* #align(n)：0 = 无 */
    mc_src_loc attr_align_loc;
    char *attr_section;                  /* #section("...")：覆盖默认段；NULL = 默认 */
    mc_src_loc attr_section_loc;
    int is_readonly;                     /* 类型只读（元数据 var 行第 10 字段） */
};

struct mc_class {
    struct mc_node base;
    enum mc_access access;
    enum mc_class_kind ckind;
    int is_copy, is_final;
    char *name;
    struct mc_generics *generics;
    char *parent;                 /* extends 基类名（限定写法时只存末段名） */
    char *parent_ns;              /* `extends ns::Base` 的命名空间限定段（无则 NULL） */
    struct mc_generics *parent_generics;   /* `extends Base<T>` 的类型实参（无则 NULL） */
    const struct mc_class *parent_resolved;  /* sema 解析出的基类声明（codegen 用它，不按名猜） */
    /* sema 的**父类检查视图**：泛型父类按本类的类型实参替换后的克隆，成员类型已具体化
     * （仅检查期使用；codegen 不读，父类身份仍由 parent_resolved 给出） */
    struct mc_class *parent_view;
    /* 跨库父类在**依赖闭包内同名多义**时的标记：置位后 sema 不按名回退（会绑到错误父类），
     * 使用该类的继承成员时报错（见 lib.c 的依赖距离查找） */
    int parent_ambiguous;
    struct mc_node *implements;   /* implements 接口类名列表（mc_ident 链） */
    struct mc_node *annot_uses;
    struct mc_node *members;              /* 成员列表 */
    /* 声明所在的 package / namespace / 文件 + 发射用符号名（见 mc_member 的同名字段） */
    const char *decl_pkg, *decl_ns;
    /* 成员级访问修饰符（规范 6.2）以**声明所在类**的上下文判定，故类也要记声明文件：
     * `self`（同文件）与「无 namespace = 文件局部」都要拿它比对 */
    const char *decl_file;
    const char *symname;
    /* 泛型特化克隆：被特化**声明类**的 symname（接口槽键身份；声明类为 NULL）
     * 特化克隆的 symname 带 `$实参` 后缀，接口槽键必须回到声明身份；经接口静态类型
     * 调用（resolved_owner = 声明接口）与特化接口自身的虚表键对不上 */
    const char *origin_symname;
    /* 泛型类实例上下文（sema 合成，仅检查期使用）：被具体化的声明类与类型实参
     * 类型比较按声明类归并（`Box$s32` 与 `Box<s32>` 是同一个类的不同具体化） */
    struct mc_class *inst_of;
    struct mc_node *inst_args;
    /* 外部类（`.lib` 元数据，is_external=1）：布局/虚表信息由库编译时决定，不能本地重算 */
    int ext_alloc_size;    /* `new` 的分配大小 */
    int ext_fields_size;   /* 字段区总大小（含基类字段） */
    int ext_nslot;         /* 虚表槽总数（元数据 vtb 行） */
    const char *ext_vtsym; /* 导出虚表符号（`<sym>$VT`） */
    const char *ext_drop;   /* 导出动态 drop 符号（`<sym>$drop`，元数据 vtb 行第 4 项） */
    int ext_has_dtor;      /* 库内声明了析构（用于 class_has_dtor） */
    int cg_built;              /* codegen：布局是否已构建（父类优先的拓扑构建去重用） */
    int attr_align;            /* #align(n)：类对齐，0 = 无 */
    mc_src_loc attr_align_loc;
    int ext_align;             /* 库元数据 calign 对齐值（0 = 未提供，按 8） */
};

struct mc_enum_const {            /* 枚举常量 */
    struct mc_node base;
    char *name;
    struct mc_node *value;        /* `= 常量表达式`（sema 归一化为 MCN_INT_LIT）或 `(args)` 实参列表 */
    int is_data;                  /* 1 = `Name(args)` 关联数据形式；0 = 纯值常量 */
    long long ival;               /* sema 解析出的常量值（自动递增时不写 value） */
    int used;                     /* 是否被引用（--warnings 未使用枚举常量） */
};

struct mc_annot_decl {
    struct mc_node base;
    enum mc_access access;
    char *name;
    char **extends;
    int    nextends;
    struct mc_node *params;               /* 参数声明（mc_field）列表 */
    /* 声明所在的 package / namespace（由 sema 盖章）：元数据 `ann` 行与**跨单元**注册都要用，
     * 没有它就无法把库里的注解按 `import <pkg>.<ns>::Name` 解析出来 */
    const char *decl_pkg, *decl_ns;
};

/* `instance <泛型类型>;`（规范 9.3）：强制特化一个实例并随普通类记录写进库元数据 */
struct mc_instance {
    struct mc_node base;
    struct mc_type *type;
};

/* 语义引用（`--refs-json`，LSP 精确定义/引用/重命名用）：
 * 每个被解析成功的标识符出现位置 + 它的声明位置（文件可跨 .lib 提供的声明） */
struct mc_ref {
    char *name;
    const char *file;          /* 出现位置所在文件 */
    mc_src_loc loc;            /* 出现位置（行 1-based，列 0-based，与编译器诊断一致） */
    const char *decl_file;     /* 声明所在文件（外部库为库路径） */
    mc_src_loc decl_loc;       /* 声明位置 */
    const char *kind;          /* var / param / field / method / function / class / interface / enum / enumConstant */
    char *type;                /* 出现位置的静态类型（可空；LSP typeDefinition 用） */
    struct mc_ref *next;
};

/* 调用边（`--refs-json` 的 calls 数组，LSP call hierarchy 用）：
 * caller = 当前正在检查的函数声明；callee = 被调函数/方法/构造器声明 */
struct mc_call_edge {
    char *callee_name;
    const char *callee_file;
    mc_src_loc callee_loc;
    const char *kind;          /* function / method / constructor */
    const char *caller_name;
    const char *caller_file;
    mc_src_loc caller_loc;
    mc_src_loc call_loc;       /* 调用点（被调名位置） */
    struct mc_call_edge *next;
};

/* ---- 语句 ---- */
struct mc_block   { struct mc_node base; struct mc_node *body; };     /* body 为语句链 */
struct mc_stmtexpr { struct mc_node base; struct mc_node *expr; };
struct mc_vardecl  { struct mc_node base; struct mc_type *type; char *name; struct mc_node *init; int is_final;
                     mc_src_loc name_loc;   /* 变量名位置（诊断与引用跳转指向名字） */ };
/* 内联汇编语句：只作语句；body_line 是原文首行在源文件中的行号（1 基，诊断用） */
struct mc_inline_asm { struct mc_node base; char *text; unsigned body_line; };
struct mc_if       { struct mc_node base; struct mc_node *cond, *then_body, *else_body; };
struct mc_for      { struct mc_node base; struct mc_node *init, *cond, *step, *body; };
struct mc_while    { struct mc_node base; struct mc_node *cond, *body; };
/* `iter_move`：`foreach (T x in move <place>)` —— 按值消费该数组，
 * 元素从槽位移出给循环变量；未写 move 时是借用视图（临时数组仍按值消费） */
struct mc_foreach  { struct mc_node base; struct mc_node *var, *col, *body; int iter_move; };
struct mc_switch   { struct mc_node base; struct mc_node *expr, *cases; };
struct mc_case     { struct mc_node base; struct mc_node *value, *body; };
/* MCN_RETURN：`value` 是常规返回值；`value2` 只用于 `iteration` 的**双返回值**
 * `return <数组>, <长度>;` —— 见 docs/02 迭代协议
 * 其它位置的 `value2` 恒为 NULL（parser 只在 iteration 体里允许逗号形式） */
struct mc_return   { struct mc_node base; struct mc_node *value; struct mc_node *value2; };
struct mc_throw    { struct mc_node base; struct mc_node *value;
                     const struct mc_node *resolved_ctor;   /* `throw Ex;` 选中的无参构造器（可空） */ };
struct mc_construct { struct mc_node base; struct mc_node *args;
                     const struct mc_node *resolved_ctor; };  /* construct v1, v2, v3; */
struct mc_try      { struct mc_node base; struct mc_node *body, *catches, *finally_body; };
struct mc_catch    { struct mc_node base; struct mc_type *type; char *var; struct mc_node *body; };

/* ---- 表达式 ---- */
struct mc_binary   { struct mc_node base; enum mc_punct_op op; struct mc_node *l, *r; };
struct mc_unary    { struct mc_node base; enum mc_punct_op op; struct mc_node *operand; };
struct mc_assign   { struct mc_node base; enum mc_punct_op op; struct mc_node *l, *r; };
struct mc_call     { struct mc_node base; struct mc_node *fn, *args;
                     /* 调用点的显式类型实参（turbofish `f::<s32>(x)`；无则 NULL）
                      * sema 用它们取代推断：个数须与目标泛型函数的类型参数一致 */
                     struct mc_generics *type_args;
                     /* sema 解析结果（命名空间感知）：顶层函数/类被解析到的声明节点与发射符号名
                      * codegen 用它取代"按名字在 g_root 里线性查找"（同名函数存在于不同命名空间时会找错） */
                     const struct mc_node *resolved_decl;
                     /* `foreach (T x in iterable)` 归一出的一次 `coll.__iteration()`：
                      * sema 在此盖章**元素类型**，codegen 的 foreach 直接取用（接口/泛型特化下
                      * 按名字反查类不可靠）；NULL = 普通调用 */
                     const struct mc_type *iter_elem;
                     /* 重载解析结果；方法调用 → 选中的 METHOD/OVERRIDE，
                      * 构造调用 → 选中的 CONSTRUCTOR；codegen 用它们取槽键与发射符号 */
                     const struct mc_node *resolved_member;
                     const struct mc_class *resolved_owner;   /* resolved_member 的声明类 */ };
struct mc_memberx  { struct mc_node base; struct mc_node *obj; char *name; mc_src_loc name_loc;
                     const struct mc_node *resolved_global;   /* `ns::var` 引用的顶层全局数据（sema 盖章） */ };
struct mc_index    { struct mc_node base; struct mc_node *obj, *idx; };
struct mc_new      { struct mc_node base; struct mc_node *type, *args;
                      /* `new T[]{...}` 数组字面量：elems 非 NULL 表示字面量形式，
                       * type 仍是 `T[]`（size 为空）；args 不用
                       * elems 的每个元素若 kind == MCN_FILL，表示「此处是升序填充段」：
                       * `{1,,9}` → elems = [1, FILL, 9]，语义 = 从上一个元素的下一个整数
                       * 递增到下一个元素减一；元素类型必须是整数类（sema 校验） */
                      struct mc_node *elems;
                      int lit;   /* 1 = 本节点是 `new T[]{...}` 字面量（区分「空字面量」与「非字面量」） */
                      const struct mc_node *resolved_ctor;   /* 重载解析选中的构造器 */
                    };
struct mc_ternary  { struct mc_node base; struct mc_node *cond, *a, *b; };
struct mc_cast     { struct mc_node base; struct mc_type *type; struct mc_node *operand; };

/* 泛型单态化：深拷贝 AST/类型，并把类型参数（params 的 name）替换为实参
 * （args 是 mc_param 链，type 承载实参类型；params/args 可为 NULL = 纯拷贝）
 * sema 生成函数特化实例与 codegen 特化泛型类共用这一份实现 */
struct mc_type *mc_clone_type(const struct mc_type *t, const struct mc_node *params, const struct mc_node *args);
struct mc_node *mc_clone_node(const struct mc_node *n, const struct mc_node *params, const struct mc_node *args);
struct mc_node *mc_clone_list(const struct mc_node *n, const struct mc_node *params, const struct mc_node *args);

/* 泛型实例名 mangle：**类特化名**与**实例键**共用同一套规则
 *  - 叶子类用类身份（`resolved->symname`），泛型类用源码名；同一单元里存在同名泛型类时
 *    泛型类也改用类身份（见 `mc_ast_generic_name_shared`）
 *  - 基名 + `$` + 每个实参的类型键；数组/指针/引用加 `A`/`P`/`R` 前缀
 * root 供「同名泛型类」判定（sema 传自己的 root，codegen 传 g_root） */
void mc_ast_mangle_ident_into(const struct mc_node *root, const struct mc_type *t, char *buf, int n);
char *mc_ast_class_inst_name(const struct mc_node *root, const char *base, const struct mc_node *gargs);
/* 泛型类实例的深拷贝（成员按实参替换）：codegen 的特化类与 sema 的类实例上下文共用
 * 成员集合/签名/名字规则一致，两侧不会各克隆一套；`base.src_file` 不复制（发射端点沿用宿主类） */
struct mc_class *mc_clone_class_inst(const struct mc_node *root, const struct mc_class *c,
                                     const struct mc_node *gargs);

/* 工具 */
static inline struct mc_type *mc_to_type(const struct mc_node *n) { return (struct mc_type *)n; }

void mc_ast_print(const struct mc_node *root, int level);

/* 数组块所有权分析（语法层面，sema 与 codegen 共用，保证两侧判定一致）：
 *  `mc_expr_is_fresh_heap_array`：表达式是否为「本函数新产生的**堆**运行时数组」——
 *    `new T[非常量长度]`，或本函数体内以该形式初始化的数组局部变量，或调用一个「所有 return 都这样返回」的函数
 *    定长栈数组（`new T[3]`）**不算**：其存储在被调用方的栈帧里，跨函数交出会悬空
 *  `mc_fn_returns_owned_array`：`fn` 的所有 `return <e>` 是否都满足上式（且至少有一个返回值） */
int mc_expr_is_fresh_heap_array(const struct mc_node *root, const struct mc_node *body,
                                const struct mc_node *expr, int depth);
int mc_fn_returns_owned_array(const struct mc_node *root, const struct mc_node *fn);
/* 单个表达式是否为定长栈数组（`new T[字面量]` 或本函数内以该形式初始化的数组局部变量） */
int mc_expr_is_stack_array(const struct mc_node *root, const struct mc_node *body, const struct mc_node *expr);

#endif /* MORTISE_AST_H */
