#!/usr/bin/env python3
"""打包 VSIX —— 只用标准库 zipfile，不需要 vsce 与网络

用法：python3 vscode-mortise/tools/build-vsix.py [输出目录]
产物：<输出目录>/<name>-<version>.vsix（默认 dist/）
"""

import json
import os
import sys
import zipfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(root, "package.json"), encoding="utf-8") as f:
    pkg = json.load(f)

name = pkg["name"]
version = pkg["version"]
publisher = pkg["publisher"]
engine = pkg["engines"]["vscode"]
out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "dist")
os.makedirs(out_dir, exist_ok=True)
vsix = os.path.join(out_dir, f"{name}-{version}.vsix")

PAYLOAD = [
    "package.json",
    "language-configuration.json",
    "README.md",
    os.path.join("syntaxes", "mortise.tmLanguage.json"),
    os.path.join("src", "extension.js"),
    os.path.join("src", "keywords.js"),
    os.path.join("src", "lint.js"),
]

manifest = f"""<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011">
  <Metadata>
    <Identity Language="en-US" Id="{name}" Version="{version}" Publisher="{publisher}" />
    <DisplayName>Mortise</DisplayName>
    <Description xml:space="preserve">Mortise 语言高亮</Description>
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
  <Default Extension="vsixmanifest" ContentType="text/xml" />
  <Default Extension="md" ContentType="text/markdown" />
  <Default Extension="xml" ContentType="text/xml" />
</Types>
"""

with zipfile.ZipFile(vsix, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("[Content_Types].xml", content_types)
    z.writestr("extension.vsixmanifest", manifest)
    for rel in PAYLOAD:
        src = os.path.join(root, rel)
        if not os.path.exists(src):
            sys.exit(f"错误：缺少文件 {rel}")
        z.write(src, "extension/" + rel.replace(os.sep, "/"))

print(vsix)
