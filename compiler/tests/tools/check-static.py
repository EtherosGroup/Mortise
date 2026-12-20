#!/usr/bin/env python3
"""类内部静态方法回归（规范 §7.14）

覆盖：
  - 语法：`static` 上下文关键字（成员修饰符位置；仍可作类型名 / 方法名 / 字段名 / 函数名 / 变量名）；
    `public static` / `static public` / `static #asm` / `#asm static` / `public #asm static` 顺序
  - sema 允许/拒绝矩阵：class / copy class / abstract class；interface / enum / 字段 / 构造器 /
    析构器 / transform / from / iteration / override / final / abstract / 泛型类 / 泛型静态方法；
    静态与实例同名（不区分签名）；this / super / 隐式实例字段 / 裸静态调用；
    `obj.m()` / `C.m()` / `C.v` / `C.m` / `C::m` / 父类静态提示
  - codegen 运行期：无实例静态调用、参数/返回、重载、7 参数溢出、f64、变参、静态调静态、
    顶层函数 / global、显式对象访问同类私有实例成员、递归、复制类 / 抽象类静态、`C::m`、
    `#asm` 静态（三种修饰符顺序）、类名被局部值遮蔽；`--elf` 与 `--emit+gcc` 两条路径
  - 跨库：`--obj` 元数据 smth 行 + ABI 5、`nm` 全局符号、`--lib` 消费（重载 / f64 / 变参 /
    `#asm` 静态 / 库内私有静态）、可见性诊断、`--shared` 元数据与动态符号；`--emit --lib` 调用符号
  - `--gc`：静态调用保留声明类（类未实例化）；未使用 private 静态按既有规则裁剪 / --warnings；
    public 未使用静态保留；`--no-gc` 对照
  - 多文件命名空间限定：`C.m()` / `ns::C.m()` / `ns.C.m()` / `ns::C::m()` / `C::m()`
  - `--target windows --elf` 仍产出 PE32+；metadata `MORTISE 5` 与 `smth` 增量行

用法：python3 tests/tools/check-static.py   （在 compiler/ 下运行；Makefile 的 test-static 调用）
退出码：0 全部通过；1 有断言失败
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.join(ROOT, "build", "mortisec")
STATIC = os.path.join(ROOT, "tests", "static")


def run(args):
    return subprocess.run(args, capture_output=True, text=True)


def read(path):
    with open(path, encoding="utf-8") as fh:
        return fh.read()


def main():
    if not os.path.exists(BIN):
        print("缺少 build/mortisec（先 cd compiler && make）")
        return 2
    os.chdir(ROOT)
    tmp = tempfile.mkdtemp(prefix="mortise-static-")
    bad = 0
    total = 0

    def report(ok, label, detail=""):
        nonlocal bad, total
        total += 1
        if ok:
            print("PASS(static): " + label)
        else:
            bad += 1
            print("FAIL(static): " + label + (("：" + detail.strip()) if detail else ""))

    def rel(p):
        return os.path.relpath(p, ROOT)

    # ---------------- sema 正负例（.sema 逐字比对） ----------------
    for f in sorted(glob.glob(os.path.join(STATIC, "sema", "*.mortise"))):
        exp_path = f[:-len(".mortise")] + ".sema"
        if not os.path.exists(exp_path):
            report(False, "sema " + rel(f), "缺少 .sema")
            continue
        exp = read(exp_path)
        p = run([BIN, "--check", rel(f)])
        got = p.stdout + p.stderr
        want_rc = 0 if "semantic check passed" in exp else 1
        report(p.returncode == want_rc and got == exp, "sema " + rel(f),
               "rc=%s\n--- got ---\n%s--- want ---\n%s" % (p.returncode, got, exp))

    # ---------------- --warnings：未使用 private 静态方法 ----------------
    p = run([BIN, "--check", "--warnings", "tests/static/gc_prune.mortise"])
    out = p.stdout + p.stderr
    report(p.returncode == 0 and
           "private method 'C.dead' is never used" in out and
           "private method 'C.used' is never used" not in out and
           "C.pub_dead" not in out,
           "--warnings：未使用 private 静态告警，已用 / public 静态不告警", out)

    # ---------------- 运行期：本地静态方法（--elf） ----------------
    for f in sorted(glob.glob(os.path.join(STATIC, "codegen", "*.mortise"))):
        exp_path = f[:-len(".mortise")] + ".exit"
        if not os.path.exists(exp_path):
            continue
        want = int(read(exp_path).strip())
        elf = os.path.join(tmp, "case.elf")
        p = run([BIN, "--elf", rel(f), "-o", elf])
        if p.returncode != 0:
            report(False, "codegen --elf " + rel(f), p.stdout + p.stderr)
            continue
        os.chmod(elf, 0o755)
        try:
            got = subprocess.run([elf], capture_output=True).returncode
        except OSError as exc:
            report(False, "codegen --elf " + rel(f), str(exc))
            continue
        report(got == want, "codegen --elf " + rel(f) + "（exit %d）" % got,
               "want %d" % want)

    # ---------------- --emit + gcc/ld 路径 ----------------
    p = run([BIN, "--emit", "tests/static/codegen/static_runtime.mortise"])
    s_path = os.path.join(tmp, "static_runtime.s")
    if p.returncode != 0:
        report(False, "--emit 本地静态方法", p.stdout + p.stderr)
    else:
        with open(s_path, "w", encoding="utf-8") as fh:
            fh.write(p.stdout.replace("    hlt",
                                      "    mov edi, eax\n    mov eax, 60\n    syscall"))
        o_path = os.path.join(tmp, "static_runtime.o")
        e_path = os.path.join(tmp, "static_runtime.emit.elf")
        a = run(["gcc", "-c", s_path, "-o", o_path])
        b = run(["ld", "-o", e_path, o_path]) if a.returncode == 0 else None
        if a.returncode != 0 or b is None or b.returncode != 0:
            report(False, "--emit 本地静态方法（汇编/链接）",
                   (a.stderr if a.returncode != 0 else (b.stderr if b else "")))
        else:
            os.chmod(e_path, 0o755)
            got = subprocess.run([e_path], capture_output=True).returncode
            report(got == 0, "--emit+gcc 本地静态方法运行（exit %d）" % got)

    # ---------------- 多文件 + 命名空间限定的静态调用 ----------------
    elf = os.path.join(tmp, "names.elf")
    p = run([BIN, "--elf", "tests/static/names/main.mortise", "tests/static/names/lib.mortise", "-o", elf])
    if p.returncode != 0:
        report(False, "多文件命名空间静态调用（--elf）", p.stdout + p.stderr)
    else:
        os.chmod(elf, 0o755)
        got = subprocess.run([elf], capture_output=True).returncode
        report(got == 0, "多文件命名空间静态调用：C.m / ns::C.m / ns.C.m / ns::C::m / C::m（exit %d）" % got)

    # ---------------- --gc：调用边保留声明类（未实例化） ----------------
    elf = os.path.join(tmp, "gckeep.elf")
    p = run([BIN, "--elf", "--gc", "tests/static/gc_keep/main.mortise",
             "tests/static/gc_keep/lib.mortise", "-o", elf])
    if p.returncode != 0:
        report(False, "gc：静态调用保留未实例化类（--elf）", p.stdout + p.stderr)
    else:
        os.chmod(elf, 0o755)
        got = subprocess.run([elf], capture_output=True).returncode
        report(got == 42, "gc：类未实例化，静态调用仍保留声明类与静态方法（exit %d）" % got)
    p = run([BIN, "--emit", "--gc", "tests/static/gc_keep/main.mortise",
             "tests/static/gc_keep/lib.mortise"])
    out = p.stdout + p.stderr
    report(p.returncode == 0 and
           ".global demo$gc$glib$K_f$0" in out and
           "demo$gc$glib$K_f$0:" in out and
           "demo$gc$glib$K$VT:" in out,
           "gc：--emit 保留静态方法与声明类符号", out)

    # ---------------- --gc：private 静态方法裁剪与 --no-gc 对照 ----------------
    p = run([BIN, "--emit", "--gc", "tests/static/gc_prune.mortise"])
    gc_s = p.stdout + p.stderr
    q = run([BIN, "--no-gc", "--emit", "tests/static/gc_prune.mortise"])
    ngc_s = q.stdout + q.stderr
    ok = (p.returncode == 0 and q.returncode == 0 and
          "gc_prune$C_dead$0:" not in gc_s and
          "gc_prune$C_used$0:" in gc_s and
          "gc_prune$C_pub_dead$0:" in gc_s and
          "gc_prune$C_call$0:" in gc_s and
          "gc_prune$C_dead$0:" in ngc_s)
    report(ok, "gc：未使用 private 静态裁剪；已用 / public 静态与 --no-gc 对照")
    elf = os.path.join(tmp, "gcprune.elf")
    p = run([BIN, "--elf", "--gc", "tests/static/gc_prune.mortise", "-o", elf])
    if p.returncode != 0:
        report(False, "gc：静态方法裁剪后运行（--elf）", p.stdout + p.stderr)
    else:
        os.chmod(elf, 0o755)
        got = subprocess.run([elf], capture_output=True).returncode
        report(got == 2, "gc：裁剪后静态调用仍运行（exit %d）" % got)

    # ---------------- 跨库：库单元（--obj）元数据与符号 ----------------
    lib_src = "tests/static/lib/lib_static.mortise"
    app_src = "tests/static/lib/app_static.mortise"
    lib_o = os.path.join(tmp, "lib_static.o")
    app_o = os.path.join(tmp, "app_static.o")
    lib_so = os.path.join(tmp, "lib_static.so")
    p = run([BIN, "--obj", lib_src, "-o", lib_o])
    if p.returncode != 0:
        report(False, "lib：--obj 库单元", p.stdout + p.stderr)
    else:
        report(True, "lib：--obj 库单元（含静态方法定义）")

    meta = ""
    if os.path.exists(lib_o):
        r = run(["readelf", "-p", ".mortise", lib_o])
        meta = r.stdout + r.stderr

    static_rows = [
        "smth demo$stat$statlib$C add demo$stat$statlib$C_add$s32$s32 s32 2 public $s32$s32 s32 s32",
        "smth demo$stat$statlib$C add demo$stat$statlib$C_add$s32 s32 1 public $s32 s32",
        "smth demo$stat$statlib$C twice demo$stat$statlib$C_twice$s32 s64 1 public $s32 s32",
        "smth demo$stat$statlib$C avg demo$stat$statlib$C_avg$f64$f64 f64 2 public $f64$f64 f64 f64",
        "smth demo$stat$statlib$C sum demo$stat$statlib$C_sum$Vs32 s32 1 public $Vs32 ...s32",
        "smth demo$stat$statlib$C or_bits demo$stat$statlib$C_or_bits$u64$u64 u64 2 public $u64$u64 u64 u64",
        "smth demo$stat$statlib$C secret demo$stat$statlib$C_secret$0 s32 0 private $0",
        "smth demo$stat$statlib$C file_only demo$stat$statlib$C_file_only$0 s32 0 self $0",
        "smth demo$stat$statlib$C call_private demo$stat$statlib$C_call_private$0 s32 0 public $0",
    ]
    missing = [s for s in static_rows if s not in meta]
    report(not missing, "metadata：smth 增量行字段（重载 / f64 / 变参 ...s32 / #asm / private / self）",
           "缺少：" + "; ".join(missing) + "\n" + meta)
    report("MORTISE 5 x86_64 little" in meta, "metadata：ABI 保持 5（MORTISE 5 x86_64 little）")
    mth_lines = re.findall(r"\]\s+(mth .*)", meta)
    want_mth = [
        "mth demo$stat$statlib$C ctor C -1 demo$stat$statlib$C_ctor$s32 void 1 public $s32",
        "mth demo$stat$statlib$C method value 0 demo$stat$statlib$C_value$0 s32 0 public $0",
    ]
    report(mth_lines == want_mth,
           "metadata：mth 行与 kind 不变（静态方法不进 mth）", "实际：" + repr(mth_lines))
    report("vtb demo$stat$statlib$C demo$stat$statlib$C$VT 1 demo$stat$statlib$C$drop" in meta,
           "metadata：vtb 槽数只计实例方法（静态方法不占虚表槽）")
    report("cls demo$stat$statlib$C class public demo.stat statlib C 48 24 0 0 - 1 11" in meta,
           "metadata：cls 布局 / nmethod 不变（含 9 个静态方法）")

    nm_out = ""
    if os.path.exists(lib_o):
        nm_out = run(["nm", lib_o]).stdout
    syms = ["demo$stat$statlib$C_add$s32$s32", "demo$stat$statlib$C_add$s32",
            "demo$stat$statlib$C_twice$s32", "demo$stat$statlib$C_avg$f64$f64",
            "demo$stat$statlib$C_sum$Vs32", "demo$stat$statlib$C_or_bits$u64$u64",
            "demo$stat$statlib$C_call_private$0", "demo$stat$statlib$C_ctor$s32",
            "demo$stat$statlib$C_value$0"]
    miss = [s for s in syms if (" T " + s) not in nm_out]
    report(not miss, "lib：静态方法符号在对象中全局可见（nm）", "缺少：" + ", ".join(miss))

    # --check --lib：消费方解析静态方法
    p = run([BIN, "--check", "--lib", lib_o, app_src])
    report(p.returncode == 0 and "semantic check passed" in (p.stdout + p.stderr),
           "lib：--lib 消费方解析静态方法（重载 / f64 / 变参 / #asm）", p.stdout + p.stderr)

    # --obj --lib + ld + run
    p = run([BIN, "--obj", "--lib", lib_o, app_src, "-o", app_o])
    if p.returncode != 0:
        report(False, "lib：--obj 应用单元（--lib）", p.stdout + p.stderr)
    else:
        app_elf = os.path.join(tmp, "app_static.elf")
        l = run(["ld", "-e", "_start", "-o", app_elf, app_o, lib_o])
        if l.returncode != 0:
            report(False, "lib：链接应用与库", l.stderr)
        else:
            os.chmod(app_elf, 0o755)
            got = subprocess.run([app_elf], capture_output=True).returncode
            report(got == 0, "lib：跨库静态调用运行（重载 / f64 / 变参 / #asm / 库内私有静态；exit %d）" % got)

    # --emit --lib：调用点符号
    p = run([BIN, "--emit", "--lib", lib_o, app_src])
    es = p.stdout + p.stderr
    calls = ["call demo$stat$statlib$C_add$s32$s32", "call demo$stat$statlib$C_add$s32",
             "call demo$stat$statlib$C_twice$s32", "call demo$stat$statlib$C_avg$f64$f64",
             "call demo$stat$statlib$C_sum$Vs32", "call demo$stat$statlib$C_or_bits$u64$u64",
             "call demo$stat$statlib$C_call_private$0"]
    miss = [s for s in calls if s not in es]
    report(p.returncode == 0 and not miss,
           "lib：--emit 调用点按 smth 符号直接 call（无隐藏 this）", "缺少：" + ", ".join(miss))

    # --shared：元数据与动态符号
    p = run([BIN, "--shared", lib_src, "-o", lib_so])
    shared_meta = ""
    if p.returncode == 0 and os.path.exists(lib_so):
        r = run(["readelf", "-p", ".mortise", lib_so])
        shared_meta = r.stdout + r.stderr
    dnm = run(["nm", "-D", lib_so]).stdout if os.path.exists(lib_so) else ""
    report(p.returncode == 0 and
           "MORTISE 5 x86_64 little" in shared_meta and
           static_rows[0] in shared_meta and static_rows[4] in shared_meta and
           " T demo$stat$statlib$C_add$s32$s32" in dnm and
           " T demo$stat$statlib$C_or_bits$u64$u64" in dnm,
           "lib：--shared 元数据含 smth 行且静态方法符号在动态符号表", p.stdout + p.stderr)

    # 可见性：private / self 静态方法跨文件/跨 namespace 不可见
    p = run([BIN, "--check", "--lib", lib_o, "tests/static/lib/app_vis_priv.mortise"])
    out = p.stdout + p.stderr
    report(p.returncode != 0 and
           "static method 'secret' of class 'C' is not accessible from this file" in out and
           "'secret' is 'private' to namespace 'statlib'" in out,
           "lib：private 静态方法跨 namespace 不可见（static method ... not accessible）", out)
    p = run([BIN, "--check", "--lib", lib_o, "tests/static/lib/app_vis_self.mortise"])
    out = p.stdout + p.stderr
    report(p.returncode != 0 and
           "static method 'file_only' of class 'C' is not accessible from this file" in out and
           "'file_only' is 'self' (file-private) and declared in demo.stat.statlib" in out,
           "lib：self 静态方法跨文件不可见（static method ... not accessible）", out)

    # ---------------- --target windows：PE32+ 产出 ----------------
    win = os.path.join(tmp, "static_win.exe")
    p = run([BIN, "--target", "windows", "--elf", "tests/static/windows/static_win.mortise", "-o", win])
    magic = b""
    if os.path.exists(win):
        with open(win, "rb") as fh:
            magic = fh.read(2)
    report(p.returncode == 0 and magic == b"MZ",
           "--target windows --elf 静态方法调用仍产出 PE32+（MZ）", p.stdout + p.stderr)

    shutil.rmtree(tmp, ignore_errors=True)
    print("STATIC SUMMARY: %d PASS / %d FAIL" % (total - bad, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
