#!/usr/bin/env python3
"""规范 §2.3 关键字表 ↔ 词法器关键字表的**一致性检查**

两边任何一边新增/删除关键字而另一边没跟上，都会让「保留字」的定义漂移：
用户可能写出规范说保留、实现允许的标识符（或反之），且报错位置很隐蔽

用法：python3 tests/tools/check-spec-keywords.py
退出码：0 = 一致；1 = 不一致（打印差异）
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LEXER = os.path.join(ROOT, "src", "lexer.c")
SPEC = os.path.join(ROOT, "..", "mortise-spec.md")

def lexer_keywords() -> set[str]:
    src = open(LEXER, encoding="utf-8").read()
    return set(re.findall(r'\{"(\w+)",\s*MTC_KW_', src))

def spec_keywords() -> set[str]:
    text = open(SPEC, encoding="utf-8").read()
    m = re.search(r"### 2\.3 关键字.*?```(.*?)```", text, re.S)
    if not m:
        raise SystemExit("FAIL: mortise-spec.md 里找不到 §2.3 关键字代码块")
    return set(re.findall(r"\b[A-Za-z_]+\b", m.group(1)))

def main() -> int:
    lex, spec = lexer_keywords(), spec_keywords()
    if not lex:
        print("FAIL: lexer.c 里没解析到关键字表（格式变了？）")
        return 1
    only_spec = sorted(spec - lex)
    only_lex = sorted(lex - spec)
    if only_spec or only_lex:
        print("FAIL(spec-kw): 规范与词法器的关键字表不一致")
        if only_spec:
            print("  规范有、词法器无:", ", ".join(only_spec))
        if only_lex:
            print("  词法器有、规范无:", ", ".join(only_lex))
        return 1
    print(f"PASS(spec-kw)：规范 §2.3 与词法器关键字表一致（{len(lex)} 个）")
    return 0

if __name__ == "__main__":
    sys.exit(main())
