#!/usr/bin/env python3
"""craft_meta.py — 为「库元数据读取的健壮性」回归构造畸形的 ET_REL 对象

用法：craft_meta.py <正常的库对象.o> <输出目录>

`mortisec --lib` 处理的是**外部输入**（可能是损坏的 `.o`），因此读取器必须把 ELF 表项当不可信数据：
节名偏移越界、偏移/长度求和在 64 位下回绕、元数据行顺序、stray `param` 等都不能读越界或误报
本脚本按下面的场景各产出一个对象（都在原对象上打补丁，大小不变）：

  badname.o        某节的 `sh_name` 指向节名字符串表之外          → 不能 SIGSEGV
  badoff.o         `.mortise` 的 `sh_offset/sh_size` 求和会回绕     → 必须干净拒绝
  fld_after_cls.o  合法元数据：`cls A` 之后才是 `fld A ...`        → 必须能解析（回查已解析的类）
  stray_param.o    `mth` → `fld` → 多出来的 `param`                → 必须报 orphan 'param'
  slotconflict.o   两个类里的同名方法给了**不同的槽号**            → 码生必须报 vtable slot conflict
  badimpl.o        `impl` 行少了接口符号                        → 必须报 malformed 'impl' line
  hugeslot.o       `mth` 的槽号是天文数字                        → 必须干净拒绝（曾让码生 SIGSEGV）
  hugevtb.o        `vtb` 的槽数是天文数字                        → 同上
  badalloc.o       `cls` 的 alloc 是负数                          → 必须干净拒绝（__alloc 0 字节 → SIGSEGV）
  badfsize.o       `cls` 的 fsize 是天文数字                      → 同上
  missing_type.o   签名 / 字段引用**解析不到**的类型名             → 必须显式拒绝（不能当 error type 短路检查）
  badsize.o        alloc 与 fsize/copy 不自洽（分配比字段区小）     → 必须显式拒绝（写出分配之外）
  badslot.o        虚方法槽号 >= `vtb` 声明的槽数                   → 必须显式拒绝（虚表越界读）
  mth_no_sig.o     `mth` 缺第 9 字段（签名键）                       → 必须干净拒绝（ABI 2 要求必填）
  badsig.o         签名键不以 `$` 开头 / 含非符号安全字符            → 必须干净拒绝
  dtor_sig.o       `dtor` 带了签名键（只有 method/abstract/ctor 才有） → 必须干净拒绝
  dup_method_sig.o 同类同 name+sig 的重复方法行                      → 必须干净拒绝
  dup_ctor_sig.o   同类两条构造器同签名                              → 必须干净拒绝
  two_ctors.o      同类两条构造器、签名不同                          → 必须能解析（构造器重载）
"""
import os
import struct
import sys


def sections(b):
    if b[:4] != b"\x7fELF" or b[4] != 2 or b[5] != 1:
        sys.exit("not an ELF64 little-endian file")
    shoff = struct.unpack_from("<Q", b, 40)[0]
    shent = struct.unpack_from("<H", b, 58)[0]
    shnum = struct.unpack_from("<H", b, 60)[0]
    shstrndx = struct.unpack_from("<H", b, 62)[0]

    def sh(i):
        o = shoff + shent * i
        name, _typ = struct.unpack_from("<II", b, o)
        off, size = struct.unpack_from("<QQ", b, o + 24)
        return {"idx": i, "name": name, "off": off, "size": size, "o": o}

    strtab = sh(shstrndx)
    out = []
    for i in range(shnum):
        s = sh(i)
        start = strtab["off"] + s["name"]
        s["nm"] = b[start:b.index(b"\0", start)].decode()
        out.append(s)
    return out


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, outdir = sys.argv[1], sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    raw = open(src, "rb").read()
    mortise = [s for s in sections(raw) if s["nm"] == ".mortise"]
    if not mortise:
        sys.exit("source object has no .mortise section")
    meta = mortise[0]

    # 1) 某节的 sh_name 指向节名字符串表之外 → 旧实现直接 strcmp 越界读（SIGSEGV）
    b = bytearray(raw)
    secs = sections(raw)
    struct.pack_into("<I", b, secs[1]["o"], 0x40000000)
    open(os.path.join(outdir, "badname.o"), "wb").write(b)

    # 2) `.mortise` 的 sh_offset/sh_size 求和回绕 → 旧实现的 `off + sz > n` 检查被绕过
    b = bytearray(raw)
    struct.pack_into("<Q", b, meta["o"] + 24, 0xFFFFFFFFFFFFFFF0)
    struct.pack_into("<Q", b, meta["o"] + 32, 0x20)
    open(os.path.join(outdir, "badoff.o"), "wb").write(b)

    # 3)/4) 覆盖 `.mortise` 内容（保持节大小不变；解析器在 NUL 处停止，故尾部补 0 即可）
    def write_meta(name, text):
        b = bytearray(raw)
        payload = b"\0".join(line.encode() for line in text.split("\n")) + b"\0"
        if len(payload) > meta["size"]:
            sys.exit("crafted metadata does not fit in the .mortise section")
        b[meta["off"]:meta["off"] + meta["size"]] = payload + b"\0" * (meta["size"] - len(payload))
        open(os.path.join(outdir, name), "wb").write(b)

    write_meta("fld_after_cls.o",
               "MORTISE 3 x86_64 little\n"
               "path test.lib\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 1 1\n"
               "cls B class public test.lib t B 40 16 0 1 - 0 0\n"
               "fld A x 16 4 s32")   # 中间隔了 cls B → 必须回查**已解析过的** A（cur_cls 已是 B）
    # 5) 同一个方法名被元数据登记到两个不同槽号（两个库/一个库内部不一致）→ 虚表 ABI 冲突
    write_meta("slotconflict.o",
               "MORTISE 3 x86_64 little\n"
               "path test.conflict\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method value 0 A_value$0 s32 0 public $0\n"
               "cls B class public test.lib t B 40 16 0 1 - 0 1\n"
               "mth B method value 1 B_value$0 s32 0 public $0\n"
               "vtb A A$VT 2\n"
               "vtb B B$VT 2")

    # 8) 元数据头的目标不匹配 / 字段缺失（规范 15.4.3：ABI 版本 + 目标架构 + 端序）
    #    端序此前完全没查（`x86_64 big` 被接受），缺字段也能过
    write_meta("bigendian.o",
               "MORTISE 3 x86_64 big\n"
               "path test.big\n"
               "unit t\n"
               "fn test$big$f public test big f s32 0")
    write_meta("noarch.o",
               "MORTISE 3\n"
               "path test.noarch\n"
               "unit t\n"
               "fn test$noarch$f public test noarch f s32 0")
    # 起只接受 ABI 2：方法/构造器的符号与槽键都带签名，ABI 1 库无法链接 → 必须加载期拒绝
    write_meta("abi1.o",
               "MORTISE 1 x86_64 little\n"
               "path test.abi1\n"
               "unit t\n"
               "fn test$abi1$f public test abi1 f s32 0")
    write_meta("extrafield.o",
               "MORTISE 3 x86_64 little extra\n"
               "path test.extra\n"
               "unit t\n"
               "fn test$extra$f public test extra f s32 0")

    # 9) 元数据演进：**新增行必须对旧读取方无害**。读取器的 if 链没有「未知命令」分支 → 未知行静默忽略
    #    这条性质是「新增 ann/aparam/aext 之类不必升 ABI 版本」的依据，必须有回归锁住
    write_meta("future_row.o",
               "MORTISE 3 x86_64 little\n"
               "path test.future\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 1 1\n"
               "xwidget foo bar\n"
               "  xsub a b\n"
               "fld A x 16 4 s32")
    # 10) 孤立的新子行：`aext` 没有前置 `ann` → 必须干净拒绝（而不是把它挂到别的声明上）
    write_meta("orphan_aext.o",
               "MORTISE 3 x86_64 little\n"
               "path test.orphan\n"
               "unit t\n"
               "  aext Marked")

    # 7) 天文数字的槽号/槽数（元数据是不可信输入）→ 必须干净拒绝，不能让码生循环到崩溃
    write_meta("hugeslot.o",
               "MORTISE 3 x86_64 little\n"
               "path test.hugeslot\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 2000000000 A_bump$s32 s32 1 public $s32\n"
               "  param s32\n"
               "vtb A A$VT 2")
    write_meta("hugevtb.o",
               "MORTISE 3 x86_64 little\n"
               "path test.hugevtb\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 0 A_bump$s32 s32 1 public $s32\n"
               "  param s32\n"
               "vtb A A$VT 2000000000")

    # 20) `cls` 的布局字段（alloc/fsize）是**不可信输入**：负数会让码生分配 0 字节（堆头被写坏 → SIGSEGV）
    write_meta("badalloc.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badalloc\n"
               "unit t\n"
               "cls A class public test.lib t A -8 16 0 1 - 1 1\n"
               "fld A x 16 4 s32")
    write_meta("badfsize.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badfsize\n"
               "unit t\n"
               "cls A class public test.lib t A 40 2000000000 0 1 - 1 1\n"
               "fld A x 16 4 s32")

    # 21) 元数据引用了解析不到的类型名（未知 / 依赖闭包内歧义）→ 必须显式拒绝：
    #     不能被 `is_error_type` 当「源侧已报错」短路（类型检查静默失效）
    # 22) 布局自洽：alloc 必须等于 16 + fsize + (copy?0:8)；码生按分配之外写字段（栈/堆破坏）
    write_meta("badsize.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badsize\n"
               "unit t\n"
               "cls A class public test.lib t A 24 16 0 1 - 1 1\n"
               "fld A x 16 4 s32")
    # 23) 槽号与 `vtb` 槽数不一致：非抽象方法的槽号必须 < nslot（`call [VT+slot*8]` 越界）
    write_meta("badslot.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badslot\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 5 A_bump$0 s32 0 public $0\n"
               "vtb A A$VT 2")
    write_meta("missing_type.o",
               "MORTISE 3 x86_64 little\n"
               "path test.miss\n"
               "unit miss.mortise\n"
               "fn test$miss$take public test miss take s32 1\n"
               "  param Missing\n"
               "cls test$miss$H class public test miss H 40 16 0 0 - 1 0\n"
               "fld test$miss$H f 16 8 Missing public")

    # 6) 畸形的 `impl` 行（缺接口符号）→ 解析器必须报错而不是跳过
    write_meta("badimpl.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badimpl\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 0\n"
               "impl A")

    write_meta("stray_param.o",
               "MORTISE 3 x86_64 little\n"
               "path test.lib\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 0 A_bump$s32 s32 1 public $s32\n"
               "  param s32\n"
               "fld A x 16 4 s32\n"
               "  param f64")

    # 12) ELF 头不是 ELF64 little-endian（外部输入可能是 32 位/大端对象）
    b = bytearray(raw)
    b[4] = 1                                   # ELFCLASS32
    open(os.path.join(outdir, "badclass.o"), "wb").write(b)

    # 13) 节头表整体不成立（偏移为 0）
    b = bytearray(raw)
    struct.pack_into("<Q", b, 40, 0)           # e_shoff = 0
    open(os.path.join(outdir, "badsht.o"), "wb").write(b)

    # 14) 元数据声明的目标架构不是 x86_64
    write_meta("badarch.o",
               "MORTISE 3 aarch64 little\n"
               "path test.badarch\n"
               "unit t\n"
               "fn test$badarch$f public test badarch f s32 0")

    # 15) `aparam` 前面没有 `ann`（orphan 'aparam'）
    write_meta("orphan_aparam.o",
               "MORTISE 3 x86_64 little\n"
               "path test.orphanaparam\n"
               "unit t\n"
               "aparam tag char[] d\n"
               "fn test$orphanaparam$f public test orphanaparam f s32 0")

    # 19) 同一个 `ann` 下的**第二个** `aparam` → 走"追加到参数链尾"的分支
    write_meta("two_aparam.o",
               "MORTISE 3 x86_64 little\n"
               "path test.twoaparam\n"
               "unit t\n"
               "ann public test.lib t Marked 2\n"
               "aparam a s32\n"
               "aparam b s32\n"
               "fn test$twoaparam$f public test twoaparam f s32 0")

    # 20) 同类两条 `ctor`、签名不同 → 合法（构造器重载）；同签名另见 dup_ctor_sig.o
    write_meta("two_ctors.o",
               "MORTISE 3 x86_64 little\n"
               "path test.twocctors\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 2\n"
               "mth A ctor A -1 A$ctor$0 void 0 public $0\n"
               "mth A ctor A -1 A$ctor$s32 void 1 public $s32\n"
               "  param s32\n"
               "fn test$twocctors$f public test twocctors f s32 0")

    # 21) `from` 成员（元数据不记源码变量名 → from_var = NULL，并走成员链尾追加）
    write_meta("from_member.o",
               "MORTISE 3 x86_64 little\n"
               "path test.frommem\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A from __from -1 A___from s32 0 public -\n"
               "fn test$frommem$f public test frommem f s32 0")

    # 22) 元数据行超过 1024 字节 → 必须报错（只在基对象的 `.mortise` 节够大时生成；
    #     小节的基对象放不下，跳过）
    if meta["size"] >= 1100:
        write_meta("overlong_line.o",
                   "MORTISE 3 x86_64 little\n"
                   "path test.overlong\n"
                   "unit t\n"
                   "fn test$overlong$f public test overlong f s32 0\n"
                   + "x" * 1100)

    # 18) `fld` 行的偏移/大小不合理（超出 `1 << 20` 的允许范围）
    write_meta("badlayout.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badlayout\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 0\n"
               "fld A x 99999999 4 s32\n"
               "fn test$badlayout$f public test badlayout f s32 0")

    # 17) 元数据类型串带**未知后缀**（既非 `[]` 也非 `*`/`&`）→ 读取器必须保守跳过，
    #     不静默改变类型（lib.c 的 `else p++;` 分支）
    write_meta("badsuffix.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badsuffix\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 0\n"
               "fld A x 16 4 s32?\n"
               "fn test$badsuffix$f public test badsuffix f s32 0")

    # 16) `enumc` 指向一个不存在的类（orphan 'enumc' line）
    write_meta("orphan_enumc.o",
               "MORTISE 3 x86_64 little\n"
               "path test.orphanenumc\n"
               "unit t\n"
               "enumc NoSuchClass Red 1\n"
               "fn test$orphanenumc$f public test orphanenumc f s32 0")

    # 24) 元数据 ABI 2 的 `mth` 第 9 字段（签名键）：method/abstract/ctor 必填 → 缺失干净拒绝
    write_meta("mth_no_sig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.nosig\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 0 A_bump$0 s32 0 public\n"
               "vtb A A$VT 2")
    # 25) 签名键格式：不以 `$` 开头 → 干净拒绝（符号/槽键与源码侧算出的键对不上）
    write_meta("badsig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.badsig\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 0 A_bump s32 0 public s32\n"
               "vtb A A$VT 2")
    # 26) 签名键超过长度上限（512 字节）→ 干净拒绝（下游符号/槽键缓冲按数百字节拼）
    write_meta("longsig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.longsig\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A method bump 0 A_bump s32 0 public $" + "s32" * 200 + "\n"
               "vtb A A$VT 2")
    # 27) 非方法种类（dtor）带了签名键 → 干净拒绝（ABI 2 只给 method/abstract/ctor 定义签名键）
    write_meta("dtor_sig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.dtorsig\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 1\n"
               "mth A dtor ~ -1 A_dtor void 0 public $0\n"
               "vtb A A$VT 2")
    # 28) 同类同 name+sig 的重复方法行 → 干净拒绝
    write_meta("dup_method_sig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.dupmeth\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 2\n"
               "mth A method bump -1 A_bump$s32 s32 1 public $s32\n"
               "  param s32\n"
               "mth A method bump -1 A_bump2$s32 s32 1 public $s32\n"
               "  param s32")
    # 29) 同类两条 ctor 同签名 → 干净拒绝（构造器重载要求签名互不相同）
    write_meta("dup_ctor_sig.o",
               "MORTISE 3 x86_64 little\n"
               "path test.dupctor\n"
               "unit t\n"
               "cls A class public test.lib t A 40 16 0 1 - 0 2\n"
               "mth A ctor A -1 A$ctor$s32 void 1 public $s32\n"
               "  param s32\n"
               "mth A ctor A -1 A$ctor2$s32 void 1 public $s32\n"
               "  param s32")


if __name__ == "__main__":
    main()
