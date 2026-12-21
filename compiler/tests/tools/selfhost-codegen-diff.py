#!/usr/bin/env python3
"""selfhost-codegen-diff.py —— 自持代码生成原型 --emit 逐字节对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-codegen-diff.py --list
  python3 tests/tools/selfhost-codegen-diff.py --check --impl build/selfhost-codegen

选项:
  --list               列出支持夹具与 TODO 清单
  --check              oracle 与 impl 逐字节比对
  --impl PATH          自持原型可执行文件（默认 build/selfhost-codegen）
  --only NAMES         逗号分隔的夹具名或组名 single / multi
  --limit N            最多 N 个夹具
  --verbose            逐夹具打印结果

对照口径:
  oracle = build/mortisec --emit --no-gc --no-opt --no-icf <src...>
  impl   = <impl> 同参数
  cwd = compiler 目录
  单文件夹具 = tests/selfhost-codegen/*.mortise
  多文件夹具 = tests/selfhost-codegen/*.files（每行一个相对 compiler 的源路径）
  对照项 = stdout 字节 + stderr 字节 + 退出码
  差异按行号报告首个差异、差异行数与两侧片段

覆盖范围:
  tests/selfhost-codegen 支持清单内的顶层函数原型夹具与类 / 继承 / 接口运行期夹具
  覆盖构造: 赋值与复合赋值、if/else、while/for/foreach（含 break/continue）、
            switch/case/default（贯穿、break、64 位与 char/bool 被切换值）、比较与 bool、
            逻辑与/或/非、return 控制流、局部变量与多语句块（含作用域遮蔽）、
            自增自减、三目 ?:、显式类型转换、s64/u64 类型与 64 位表达式宽度
            （赋值表达式、移位计数 >= 32、超出 s32 的字面量）、char 类型与字符字面量、
            字符串字面量与常量池（.LS 标签 + 长度头）、char[] 声明/下标读写与 arrLen helper、
            指针 T* 的取地址/解引用/下标/null 比较/形参与返回、
            引用 T& 的形参 / 局部 / 字段 / 返回、final T& 与 readonly 类型前缀、
            &local / &field / &arr[i] / &this / &(*p)、引用隐式解引用（ref.field / ref.method()）、
            引用字段读写、引用向上转换（类 → 父类 / 接口 / 父接口）、引用局部不触发析构与释放、
            getter 返回引用与 &this 链式调用、拥有字段按值返回移出（清掩码位并置 0 字段）、类指针与引用解引用恒等、
            类声明（class / copy class / abstract class）与字段布局、this、构造器 / new、
            实例方法 / 字段读写 / 虚表分派、私有成员、类名遮蔽、类类型形参与按值移交、
            拥有字段覆盖释放、静态方法（重载 / 递归 / 7 参数栈传参 / 私有 / 类名调用 / C::m）、
            static 作为类名 / 字段名 / 方法名 / 函数名 / 局部变量名、
            #asm 静态与实例方法、f64 参数 / 返回 / 运算与浮点常量池、变参 s32... 打包释放、
            全局变量、类拥有型局部变量的清理帧与 __pd_* / __ctorf_* / __vapf_* handler、
            继承（extends）字段合并与对齐、super(...) 显式/隐式父构造器、super.method()、
            super 字段读写、同名字段遮蔽、多级继承、子类先于父类声明、
            接口（interface / implements / 接口 extends）方法槽与接口身份键、
            override Iface::method 与类方法覆写、虚表父指针与槽继承、接口/抽象基类静态类型分派、
            多接口与接口继承链、implements 闭包 $IMPL、接口形参按值移交、抽象类/接口不可实例化、
            try/catch/finally 与 throw / 重抛 / 未捕获退出码、异常对象与标量类型标签匹配、
            catch(...) 隐藏拥有变量、析构器与继承析构链、字段初始化式与构造器体开头插入、
            new T[常量] 栈数组 / new T[非常量] 堆数组、数组字段所有权、类元素数组（元素槽清零、逐元素析构 / __free、栈内联元素释放、元素覆盖释放）、数组字面量 new T[]{…}（填充段、空字面量、__litf_ 部分构造清理、临时数组实参释放）、循环快照与 finally 清理帧
  其余语料与构造见 TODO 输出

退出码:
  0 全部一致
  1 存在差异
  2 用法或环境错误
"""

import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve()
ROOT = HERE.parents[2]
BIN = ROOT / "build" / "mortisec"
FIXDIR = ROOT / "tests" / "selfhost-codegen"
FLAGS = ["--emit", "--no-gc", "--no-opt", "--no-icf"]
DEFAULT_IMPL = "build/selfhost-codegen"


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def count_files(pattern):
    return len(list(ROOT.glob(pattern)))


def load_cases():
    cases = []
    for p in sorted(FIXDIR.glob("*.mortise")):
        cases.append(("single", p.stem, [p.relative_to(ROOT).as_posix()]))
    for p in sorted(FIXDIR.glob("*.files")):
        srcs = [ln.strip() for ln in p.read_text(encoding="utf-8").splitlines() if ln.strip()]
        if srcs:
            cases.append(("multi", p.stem, srcs))
    return cases


def select_cases(cases, only, limit):
    if only:
        keys = [k.strip() for k in only.split(",") if k.strip()]
        known = {"single", "multi"} | {c[1] for c in cases}
        unknown = [k for k in keys if k not in known]
        if unknown:
            die("未知夹具或组: " + ", ".join(unknown))
        cases = [c for c in cases if c[0] in keys or c[1] in keys]
    if limit and limit > 0:
        cases = cases[:limit]
    return cases


def resolve_exe(raw):
    q = Path(raw)
    candidates = [q] if q.is_absolute() else [Path.cwd() / q, ROOT / q]
    for c in candidates:
        if c.is_file():
            return c.resolve()
    return None


def coverage_lines():
    lines = [
        "覆盖构造:",
        "  s32/bool/s64/u64/char/void 顶层函数（含指针返回）、s32/bool/s64/u64/char/指针/char[] 形参与局部变量、整数字面量（含 0x/0b 与 64 位写法）、bool/字符/字符串/null 字面量",
        "  字符串字面量与常量池（.LS 标签、长度头、按原始字面量去重、登记逆序发射）",
        "  算术与位运算、比较、逻辑与/逻辑或/逻辑非、一元 - + ~ & *、自增自减（前缀/后缀，含下标与解引用左值）、显式类型转换 (s32/bool/s64/u64/char)",
        "  赋值与复合赋值（含 char[] 下标与 *p 左值）、if/else、while/for（含 break/continue）、foreach 遍历 char[]/字符串字面量、switch/case/default（贯穿、break、64 位与 char/bool 被切换值）、块作用域与同名遮蔽、return 控制流、顶层函数调用、三目 ?:",
        "  64 位表达式宽度与 s64/u64 运算（无符号除法/取余/右移/比较、宽窄隐式转换与符号扩展）",
        "  char[] 声明/赋值/下标读写与复合赋值、arrLen helper 形态、指针 T* 的 &/*/下标/null 比较/形参与返回",
        "  类声明（class / copy class / abstract class）、字段布局与 this、构造器 / new、实例方法 / 字段读写 / 虚表分派、私有成员、类名遮蔽、类类型形参与按值移交、拥有字段覆盖释放",
        "  继承（extends）：父类字段合并与自然对齐、同名字段遮蔽、多级继承与子类先于父类声明、显式 super(...) / 隐式 super() / super.method() / super 字段、override 与普通重声明分派、抽象方法（含重载）槽与继承槽补齐、虚表父指针与全局槽继承、drop 逆序与父/子掩码偏移、copy class 字段独立块分配 / 逐位拷贝 / 临时块释放 / 覆盖复用与动态 drop",
        "  接口（interface / implements / 接口 extends）：接口方法槽与接口身份键、override Iface::method（目标解析到声明接口）、接口静态类型分派、多接口与接口继承链、implements 闭包 $IMPL、接口形参按值移交、抽象类与接口不可实例化、抽象基类/接口引用分派",
        "  静态方法（重载、递归、7 参数栈传参、私有、类名调用、C::m 调用、经实例调用）、static 作类名 / 字段名 / 方法名 / 函数名 / 局部变量名、#asm 静态与实例方法",
        "  f64 参数 / 返回 / 运算与浮点常量池、变参 s32... 打包与释放、全局变量、类拥有型局部变量的清理帧 / __pd_* / __ctorf_* / __vapf_* handler / $drop / $VT",
        "  异常（try/catch/finally）：throw 标量 / 浮点 / 类实例 / 裸类型名、catch 类与接口 is-a 匹配（__exc_matches）与标量类型标签（__exc_kind）精确匹配、catch(...) 兜底与隐藏拥有变量、catch 体同名变量隔离、重抛 __rethrow、未命中逐层重抛、异常对象按值移交与释放、finally 清理帧 __finf_* 与 try 落地 handler __tryland_*、finally 内 return/break 覆盖、return 值先求值再执行 finally、未捕获异常退出码 70",
        "  析构器与字段初始化：~Class() 声明与 <类>_dtor 发射、$drop 内本类→逐级父类析构链、析构器抛出经异常传播、块/函数/return/形参路径析构、字段初始化式插入每个构造器体开头（先于显式 super(...)）、无构造器类合成无参构造器、隐式 super() 下父先子后的初始化顺序、重载构造器各自一套字段初始化",
        "  数组与拥有清理：new T[常量] 栈内联（块首长度头）、new T[非常量] 堆数组 __alloc/__free、基本类型数组字段所有权与掩码、数组字段释放、运行时数组局部 move 与块清理帧、函数清理帧 __fc_* 与块清理帧 __bsc_*（入口回填 + 槽位清零）、循环快照 __LOOP_SNAPSHOT_/__LOOP_RESTORE_ 在 break/continue 恢复 rsp 与清理链、返回堆数组的调用所有权判定（含局部数组变量按初始化式递归判定）、表达式语句丢弃拥有类临时量的动态 drop、switch/循环/块内拥有对象清理",
        "  类元素数组：new C[n] 堆数组与 new C[字面量] 栈内联（元素槽 8B 指针清零）、出作用域逐元素动态 drop + __free（栈内联只逐元素释放、数组本身不 __free）、元素覆盖先释放旧元素与同值跳过、数组形参借用视图不释放",
        "  数组字面量 new T[]{…}：显式元素 / 逗号填充段 / 空字面量、s32 / s64 / char / f64 元素宽度与存储、字面量作实参与返回值（临时堆数组实参调用后释放元素与块）、拥有类元素逐个构造与 __litf_<id> 部分构造清理帧、元素构造中途抛出",
        "  place / 三元移出：成员 / 下标 / 三元分支 / 转换按值取用当场移出（清掩码位并置 0 字段 / 元素槽 / 源槽）、变量声明从 place 初始化移出、调用实参 place 移出、拥有局部重新赋值先销毁旧值、同一 place 自赋值不释放不清掩码、三元两支都产出所有权、临时方法接收者 __recvf_* 清理帧（正常路径销毁 + 抛出回绕）",
        "  foreach 临时集合：字面量 / new T[非常量] 堆数组 / new T[常量] 栈数组登记为循环作用域拥有变量（出作用域释放元素与块、括号回绕按块清理帧）、拥有类元素按值移出到逐轮独立作用域的拥有型循环变量、循环体抛出时逐轮变量与集合变量分别清理",
        "  引用（T&）：引用形参 / 局部 / 字段与引用返回、final T& 与 readonly 类型前缀、&local / &field / &arr[i] / &this / &(*p)、引用隐式解引用（ref.field / ref.method()）、引用字段读写、引用向上转换（类 → 父类 / 接口 / 父接口）、引用局部不触发析构与释放、getter 返回引用与 &this 链式调用、拥有字段按值返回移出（清掩码位并置 0 字段）、类指针与引用解引用恒等、基础类型引用形参的隐式借用与显式 &、针对引用标签的 null 比较",
        "  内嵌解析器仅解析上述子集；未接 selfhost/parser.mortise",
        "TODO 语料:",
        f"  tests/codegen/*.mortise ({count_files('tests/codegen/*.mortise')} 个；emit 全量语料)",
        f"  tests/stdlib/*.files ({count_files('tests/stdlib/*.files')} 组；标准库多文件单元)",
        f"  tests/multi/*.files ({count_files('tests/multi/*.files')} 组；多文件单元)",
        f"  tests/lib/*.mortise ({count_files('tests/lib/*.mortise')} 个；库单元与 --lib 依赖)",
        f"  tests/sema/*.mortise ({count_files('tests/sema/*.mortise')} 个；诊断语料)",
        "TODO 构造:",
        "  枚举、泛型与泛型析构（dtor_generic / G<T>）、copy class 按值局部 / 形参 / 返回 / 指针复制语义（字段赋值已覆盖）、接口默认方法",
        "  引用剩余：类元素数组元素的 &arr[i]、*ref 与引用目标复合赋值、三元 / 转换分支的引用与移出、引用值作为拥有类实参或返回的 place 移出（getter 字段返回已覆盖）、volatile 类型限定与 # MORTISE_VOLATILE_BEGIN/END 标记、全局 readonly 数据段（.rodata）、泛型 T&",
        "  抽象方法未实现、override 签名不匹配、抽象类/接口实例化等语义诊断（原型仅在 new 抽象类/接口时报错）",
        "  f32 与浮点转换矩阵（f32 局部 / 形参 / 返回值路径未覆盖）、__colf_* 临时集合清理帧（依赖 sema 的 __iteration() 归一，原型不解析 iteration）、memory::alloc 内建与裸指针字段数组（own_array_elem_move_arg）、foreach_temp_owned / foreach_temp_throw 原夹具以 memory::alloc 计数，改写为全局计数版本",
        "  数组元素为 s64/u64/指针/类时的下标与 foreach（当前夹具仅基本类型数组与 char[] 视图）",
        "  其余整数宽度（s8/s16/u8/u16/u32 等）与显式/隐式转换的完整类型矩阵",
        "  sema 约束校验（条件必须 bool、类型不匹配诊断等；原型只生成语法子集）",
        "  其余 place 移出形态：数组字段 / 元素作为拥有类实参、转换链上的多级移出、copy class place 移出",
        "  switch 内嵌套块 break 的 destroy_above_scope",
        "  package/namespace/import、跨文件类/接口可见性、库单元（无 main）、泛型、跨文件继承",
        "  多输入同名词干哈希后缀、重复文件检查",
        "  --stdlib/--lib 与 --gc/--opt/--icf 的行为实现",
        "  运行时前导常量与 C 版 emit_runtime 规则同步",
        "  内嵌解析器与 selfhost/parser.mortise 的合并",
    ]
    return lines


def print_inventory(cases, full):
    nsingle = sum(1 for c in cases if c[0] == "single")
    nmulti = sum(1 for c in cases if c[0] == "multi")
    print(f"支持夹具: {len(cases)}（single {nsingle} / multi {nmulti}）")
    if full:
        print("支持清单:")
        for group, name, srcs in cases:
            print(f"  {group}:{name}  {' '.join(srcs)}")
    for line in coverage_lines():
        print(line)


def run(exe, srcs):
    p = subprocess.run(
        [str(exe)] + FLAGS + srcs,
        cwd=str(ROOT),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=120,
    )
    return p.returncode, p.stdout, p.stderr


def diff_lines(a, b):
    la = a.split(b"\n")
    lb = b.split(b"\n")
    out = []
    for i in range(max(len(la), len(lb))):
        x = la[i] if i < len(la) else b"<missing>"
        y = lb[i] if i < len(lb) else b"<missing>"
        if x != y:
            out.append((i + 1, x, y))
    return out


def report_diff(group, name, rc1, out1, err1, rc2, out2, err2):
    print(f"DIFF {group}:{name}")
    dl = diff_lines(out1, out2)
    if dl:
        print(f"  stdout 首个差异行 {dl[0][0]} 差异行数 {len(dl)}")
        for line, a, b in dl[:3]:
            print(f"  L{line} oracle: {a[:160]!r}")
            print(f"  L{line} impl  : {b[:160]!r}")
    if rc1 != rc2:
        print(f"  退出码 oracle={rc1} impl={rc2}")
    if err1 != err2:
        ed = diff_lines(err1, err2)
        if ed:
            print(f"  stderr 首个差异行 {ed[0][0]} 差异行数 {len(ed)}")
        print(f"  stderr oracle: {err1[:160]!r}")
        print(f"  stderr impl  : {err2[:160]!r}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--impl", default=DEFAULT_IMPL)
    ap.add_argument("--only")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    cases = select_cases(load_cases(), args.only, args.limit)
    if not cases:
        die(f"夹具目录为空: {FIXDIR}")

    if not args.check:
        print_inventory(cases, full=True)
        return 0

    if not BIN.is_file():
        die(f"找不到 oracle: {BIN}")
    impl = resolve_exe(args.impl)
    if impl is None:
        die(f"找不到实现: {args.impl}")

    print(f"oracle: {BIN}")
    print(f"impl  : {impl}")
    ok = diff = 0
    for group, name, srcs in cases:
        rc1, out1, err1 = run(BIN, srcs)
        rc2, out2, err2 = run(impl, srcs)
        if (rc1, out1, err1) == (rc2, out2, err2):
            ok += 1
            if args.verbose:
                print(f"PASS {group}:{name}")
            continue
        diff += 1
        if diff <= 20:
            report_diff(group, name, rc1, out1, err1, rc2, out2, err2)
    total = ok + diff
    rate = (100.0 * ok / total) if total else 0.0
    print(f"比对结果(codegen): 通过 {ok} / {total} 差异 {diff} 匹配率 {rate:.1f}%")
    if diff <= 20:
        for line in coverage_lines():
            print(line)
    return 0 if diff == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
