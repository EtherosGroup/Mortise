#!/usr/bin/env python3
"""打包 VSIX —— 只用标准库 zipfile，不需要 vsce 与网络

payload 从 package.json 推导：main、语言配置、grammar、snippets、src/ 下全部 .js 与 .mjs，
外加 package.json 与 README.md。缺文件直接报错，不产出半成品
（起包含 src/mcp/*.mjs：MCP 服务器随扩展一起分发，用户可在扩展目录直接 node 启动。）

用法：
  python3 vscode-mortise/tools/build-vsix.py                  # 产物 dist/<name>-<version>.vsix
  python3 vscode-mortise/tools/build-vsix.py --dry-run        # 只打印 payload 清单
  python3 vscode-mortise/tools/build-vsix.py [--dry-run] [输出目录]
"""

import json
import os
import posixpath
import sys
import zipfile


def fail(message):
    sys.exit(f"错误：{message}")


def rel_path(path):
    """package.json 里的相对路径 → zip 内的 POSIX 相对路径"""
    rel = posixpath.normpath(path.replace(os.sep, "/"))
    if rel.startswith("/") or rel.startswith(".."):
        fail(f"清单里的路径必须位于扩展目录内：{path}")
    return rel


root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(root, "package.json"), encoding="utf-8") as f:
    pkg = json.load(f)

name = pkg["name"]
version = pkg["version"]
publisher = pkg["publisher"]
engine = pkg["engines"]["vscode"]
description = "Mortise 语言支持"

args = sys.argv[1:]
dry_run = "--dry-run" in args
out_dir_arg = None
for arg in args:
    if arg == "--dry-run":
        continue
    if arg.startswith("-"):
        fail(f"未知参数：{arg}")
    if out_dir_arg is not None:
        fail("最多只接受一个输出目录参数")
    out_dir_arg = arg
out_dir = os.path.abspath(out_dir_arg) if out_dir_arg else os.path.join(root, "dist")

contributes = pkg.get("contributes", {})
payload = ["package.json", "README.md"]
if not pkg.get("main"):
    fail("package.json 缺 main")
payload.append(rel_path(pkg["main"]))
for lang in contributes.get("languages", []):
    if lang.get("configuration"):
        payload.append(rel_path(lang["configuration"]))
for grammar in contributes.get("grammars", []):
    if not grammar.get("path"):
        fail("package.json 的 contributes.grammars 缺 path")
    payload.append(rel_path(grammar["path"]))
for snippet in contributes.get("snippets", []):
    if not snippet.get("path"):
        fail("package.json 的 contributes.snippets 缺 path")
    payload.append(rel_path(snippet["path"]))
# 图标与发布元数据：icon 必须存在于 payload；CHANGELOG/LICENSE 存在则一并打包
icon = pkg.get("icon")
if icon:
    payload.append(rel_path(icon))
# ：icon.svg 是 icon.png 的矢量源（同一份几何生成），一并分发便于再生成/放大使用
if os.path.isfile(os.path.join(root, "icon.svg")):
    payload.append("icon.svg")
for extra in ("CHANGELOG.md", "LICENSE", "LICENSE.md", "LICENSE.txt", "NOTICE"):
    if os.path.isfile(os.path.join(root, extra)):
        payload.append(extra)

# 仓库根的 LICENSE / NOTICE（：扩展作为仓库一部分，许可证文件在仓库根）
repo_root = os.path.dirname(root)
repo_license_files = []
for extra in ("LICENSE", "NOTICE"):
    src = os.path.join(repo_root, extra)
    if os.path.isfile(src) and extra not in payload:
        repo_license_files.append((src, extra))

src_dir = os.path.join(root, "src")
if not os.path.isdir(src_dir):
    fail("缺少目录 src/")
for base, _dirs, files in os.walk(src_dir):
    for file_name in sorted(files):
        if file_name.endswith(".js") or file_name.endswith(".mjs"):
            payload.append(
                posixpath.normpath(
                    os.path.relpath(os.path.join(base, file_name), root).replace(os.sep, "/")
                )
            )

# 去重且保持顺序
payload = list(dict.fromkeys(payload))

missing = [rel for rel in payload if not os.path.isfile(os.path.join(root, rel))]
if missing:
    fail("缺文件，打包中止：\n  " + "\n  ".join(missing))

if dry_run:
    print(f"payload：{len(payload)} 个文件" + (f"（另附仓库根 {', '.join(n for _s, n in repo_license_files)}）" if repo_license_files else ""))
    for rel in payload:
        print(f"  {rel}")
    print(f"将写入：{os.path.join(out_dir, f'{name}-{version}.vsix')}")
    sys.exit(0)

os.makedirs(out_dir, exist_ok=True)
vsix = os.path.join(out_dir, f"{name}-{version}.vsix")

manifest = f"""<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011">
  <Metadata>
    <Identity Language="en-US" Id="{name}" Version="{version}" Publisher="{publisher}" />
    <DisplayName>Mortise</DisplayName>
    <Description xml:space="preserve">{description}</Description>
    <Tags>mortise,tenon</Tags>
    <Categories>Programming Languages</Categories>
    <GalleryFlags>Public</GalleryFlags>
    <Properties>
      <Property Id="Microsoft.VisualStudio.Code.Engine" Value="{engine}" />
    </Properties>
  </Metadata>
  <Installation>
    <InstallationTarget Id="Microsoft.VisualStudio.Code" />
  </Installation>
  <Dependencies />
  <Assets>
    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true" />
  </Assets>
</PackageManifest>
"""

content_types = """<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="json" ContentType="application/json" />
  <Default Extension="js" ContentType="application/javascript" />
  <Default Extension="vsixmanifest" ContentType="text/xml" />
  <Default Extension="md" ContentType="text/markdown" />
  <Default Extension="xml" ContentType="text/xml" />
</Types>
"""

with zipfile.ZipFile(vsix, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("[Content_Types].xml", content_types)
    z.writestr("extension.vsixmanifest", manifest)
    for rel in payload:
        z.write(os.path.join(root, rel), "extension/" + rel)
    for src, name in repo_license_files:
        z.write(src, "extension/" + name)

print(vsix)
