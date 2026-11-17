#!/usr/bin/env python3
"""文档声明核对：`docs/*.md` 里引用的**诊断文本**与**退出码**必须与本编译器实测一致

检查两类机器可核的声明：
  - ```mortise error ``` 块：`--check` 必须失败；块后（正文或紧随的普通围栏）若引用诊断
    （`sema error:` / `parse error:` / `lex error:`），其消息体必须出现在实测输出里
  - ```mortise run ``` 块：正文若声明「退出码 N」，`--elf` 运行结果必须等于 N

比较前统一剥掉临时目录前缀（`/tmp/…/x.mortise: `）与「…」截断：文档常写
「sema error: … use of moved value …」这类省略式引用，按非空片段依序出现来核对

用法：cd compiler && python3 tests/tools/check-doc-claims.py [--verbose]
"""
import glob
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))          # compiler/
DOCS = os.path.abspath(os.path.join(ROOT, "..", "docs"))
STDLIB = os.path.abspath(os.path.join(ROOT, "..", "stdlib", "mortise", "lang"))
_BIN_ENV = os.environ.get("BIN")
BIN = (os.path.join(ROOT, _BIN_ENV) if _BIN_ENV and not os.path.isabs(_BIN_ENV)
       else (_BIN_ENV or os.path.join(ROOT, "build", "mortisec")))

DIAG_RE = re.compile(r'(?:^|\s)(sema error:|parse error:|lex error:)')
PATH_RE = re.compile(r'^[^\s:]*\.(?:mortise|mor):\s*')


def strip_path(s):
    return PATH_RE.sub('', s).strip()


def run(args, cwd=None):
    return subprocess.run(args, capture_output=True, text=True, cwd=cwd)


def parse_blocks(text):
    lines = text.split('\n')
    blocks, cur = [], None
    for i, l in enumerate(lines):
        m = re.match(r'^```(.*)$', l)
        if m:
            if cur is None:
                cur = {'start': i, 'kind': m.group(1).strip(), 'body': []}
            else:
                cur['end'] = i
                blocks.append(cur)
                cur = None
        elif cur is not None:
            cur['body'].append(l)
    return blocks, lines


def claims_after(lines, blk, window=20):
    """块**结束围栏之后** window 行内的诊断引用（紧随的普通围栏整行 + 正文行内代码）"""
    out, i, seen = [], blk['end'] + 1, 0
    while i < len(lines) and seen < window:
        l = lines[i]
        if l.startswith('```mortise'):
            break
        if DIAG_RE.search(l):
            out.append(strip_path(l.strip('` ').strip()))
        i += 1
        seen += 1
    return out


def fragments(claim):
    """把「…」截断式引用拆成需要依序出现的片段"""
    parts = [p.strip() for p in re.split(r'…|\.\.\.', claim)]
    return [p for p in parts if p]


def block_flags(blk):
    """标签里的布尔旗标（如 `mortise run --bounds-check exit=134`）"""
    return re.findall(r'(?:^|\s)(--[A-Za-z0-9-]+)', blk['kind'])


def stdlib_flags(blk):
    """块里 import 了标准库命名空间时补 `--stdlib`（文档示例也能跑标准库）"""
    body = "\n".join(blk['body'])
    if "mortise.lang." not in body:
        return []
    return ["--stdlib", STDLIB] if os.path.isdir(STDLIB) else []


def check_block(blk, verbose):
    d = tempfile.mkdtemp(prefix='docclaim.')
    src = os.path.join(d, 'x.mortise')
    with open(src, 'w', encoding='utf-8') as f:
        f.write('\n'.join(blk['body']) + '\n')
    flags = block_flags(blk) + stdlib_flags(blk)
    if blk['kind'] == 'mortise error':
        r = run([BIN, '--check', *flags, src])
        if r.returncode == 0:
            return ['`mortise error` 块却通过 --check（marker=%d）' % blk['start']]
        actual = strip_path((r.stdout + r.stderr).strip())
        bad = []
        for claim in claims_after(blk['lines'], blk):
            parts = fragments(claim)
            pos, ok = 0, True
            for p in parts:
                k = actual.find(p, pos)
                if k < 0:
                    ok = False
                    break
                pos = k + len(p)
            if not ok:
                bad.append('声明「%s」与实测不符：%s' % (claim[:90], actual[:110]))
        return bad
    if blk['kind'] == 'mortise run':
        elf = os.path.join(d, 'x.elf')
        r = run([BIN, '--elf', *flags, src, '-o', elf])
        if r.returncode != 0:
            return ['`mortise run` 块编译失败：%s' % (r.stderr.strip().split('\n')[0][:110])]
        os.chmod(elf, 0o755)
        rr = run([elf], d)
        # 正文窗口必须在**下一个围栏**处截止：否则下一块的注释/表格会被误当成本块的声明
        window = []
        for l in blk['lines'][blk['end'] + 1:]:
            if l.startswith('```'):
                break
            window.append(l)
            if len(window) >= 14:
                break
        prose = '\n'.join(window)
        want = re.search(r'\bexit=(\d+)', blk['kind'])
        claims = [int(x) for x in re.findall(r'退出码[^0-9]{0,8}(\d+)', prose)]
        if want:
            claims = [int(want.group(1))]
        if claims and rr.returncode not in claims:
            return ['声明退出码 %s，实测 %d（marker=%d）' % (claims, rr.returncode, blk['start'])]
    return []


def main():
    if not os.path.exists(BIN):
        print('找不到编译器：%s（先 make）' % BIN)
        return 2
    verbose = '--verbose' in sys.argv
    nblocks = nbad = 0
    problems = []
    for path in sorted(glob.glob(os.path.join(DOCS, '*.md'))):
        text = open(path, encoding='utf-8').read()
        blocks, lines = parse_blocks(text)
        for blk in blocks:
            kind = blk['kind']
            if kind.startswith('mortise run'):
                blk['kind'] = 'mortise run'     # 允许 `mortise run exit=N` 这类带标签的块
            elif kind.startswith('mortise error'):
                blk['kind'] = 'mortise error'
            else:
                continue
            blk['lines'] = lines
            nblocks += 1
            bad = check_block(blk, verbose)
            if bad:
                nbad += len(bad)
                problems.append((path, blk['start'], bad))
    for path, start, bad in problems:
        for b in bad:
            print('%s:%d: %s' % (os.path.basename(path), start, b))
    print('文档声明核对：%d 个可验证块，%d 处不符' % (nblocks, nbad))
    return 1 if nbad else 0


if __name__ == '__main__':
    sys.exit(main())
