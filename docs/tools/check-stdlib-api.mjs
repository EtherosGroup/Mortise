/* 标准库 API 与文档一致性检查：
 *  ① docs/08 是库 API 的**规范表**：每个 `public class` 与顶层 `public` 函数名都必须出现；
 *  ② stdlib/README.md 是库索引：每个库文件都要有一行，且每个 `public class` 名字要出现
 * 只做「名字是否被提到」的弱校验（不解析签名/参数），用于防止新增 API 忘记写文档，
 * 以及历史轮次里「声称更新了文档但文本没匹配上」的静默遗漏（加入）
 */
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const libDir = join(root, "stdlib/mortise/lang");
const docsPath = join(root, "docs/08-内置注解与标准库.md");
const readmePath = join(root, "stdlib/README.md");

const docs = readFileSync(docsPath, "utf8");
const readme = readFileSync(readmePath, "utf8");

const problems = [];
const files = readdirSync(libDir).filter((f) => f.endsWith(".mortise")).sort();
for (const file of files) {
    const rel = `mortise/lang/${file}`;
    if (!readme.includes(rel)) problems.push(`${rel}: 缺 stdlib/README.md 索引行`);
    const text = readFileSync(join(libDir, file), "utf8");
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
    console.error(`FAIL(stdlib-api): ${problems.length} 处标准库 API 与文档不一致`);
    process.exit(1);
}
console.log(`PASS(stdlib-api): ${files.length} 个标准库文件的公开 API 均在 docs/08 与 stdlib/README 有记录`);
