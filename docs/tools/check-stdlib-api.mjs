/* 标准库 API 与文档一致性检查
 *
 * docs/08 列出每个 public class 与顶层 public 函数名
 * stdlib/README.md 每个库一行，并列出 public class 名
 * 只校验名字出现，不解析签名与参数
 */
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const libDir = join(root, "stdlib/mortise");
const docsPath = join(root, "docs/08-内置注解与标准库.md");
const readmePath = join(root, "stdlib/README.md");

const docs = readFileSync(docsPath, "utf8");
const readme = readFileSync(readmePath, "utf8");

const problems = [];
/* 递归列出 stdlib/mortise 下的 .mortise；标准库分层 */
function listStdlibFiles(dir) {
    const out = [];
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
        if (entry.name.startsWith(".")) continue;
        const full = join(dir, entry.name);
        if (entry.isDirectory()) { out.push(...listStdlibFiles(full)); continue; }
        if (entry.isFile() && entry.name.endsWith(".mortise")) out.push(full);
    }
    return out.sort();
}

const files = listStdlibFiles(libDir);
for (const full of files) {
    const rel = `mortise/${relative(libDir, full).split(sep).join("/")}`;
    if (!readme.includes(rel)) problems.push(`${rel}: 缺 stdlib/README.md 索引行`);
    const text = readFileSync(full, "utf8");
    const classNames = [...text.matchAll(/^\s*public\s+class\s+(\w+)/gm)].map((m) => m[1]);
    const fnNames = [...text.matchAll(/^\s*public\s+[\w[\]<>,.*& ]+?\s+(\w+)\s*\(/gm)].map((m) => m[1]);
    for (const name of classNames) {
        if (!docs.includes(name)) problems.push(`${rel}: public class '${name}' 未出现在 docs/08`);
        if (!readme.includes(name)) problems.push(`${rel}: public class '${name}' 未出现在 stdlib/README.md`);
    }
    for (const name of fnNames)
        if (!docs.includes(name)) problems.push(`${rel}: public 函数 '${name}' 未出现在 docs/08`);
}

if (problems.length) {
    for (const p of problems) console.error(`- ${p}`);
    console.error(`错误：标准库 API 与文档不一致：${problems.length} 处`);
    process.exit(1);
}
console.log(`标准库 API 检查通过：${files.length} 个文件`);
