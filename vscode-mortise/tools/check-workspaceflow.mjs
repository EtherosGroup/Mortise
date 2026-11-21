#!/usr/bin/env node
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 「工作区检查 → 问题面板集合 → 保存后增量更新」端到端自检（fake vscode + 真实 mortisec）
 *
 *  1 命令 mortise.checkWorkspace（默认模式）把诊断写入 mortise-workspace 集合
 *  2 修好文件并保存 → 该文件的集合条目被删除（其它条目不动）
 *  3 再次弄坏并保存 → 条目重新出现且条数正确
 *  4 关闭文件 → 条目删除
 *
 * 用法：cd vscode-mortise && node tools/check-workspaceflow.mjs
 * 编译器不存在时打印 SKIP 并退出 0
 */
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join, resolve } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";

import { installVscode, makeFakeVscode } from "./fake-vscode.mjs";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const repoRoot = resolve(root, "..");
const require = createRequire(import.meta.url);
const compiler = (process.env.MORTISE_COMPILER || "").trim() || join(repoRoot, "compiler", "build", "mortisec");

const notes = [];
const problems = [];
const fail = (m) => problems.push(m);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

if (!existsSync(compiler)) {
    console.log(`SKIP(workspaceflow): 未找到编译器 ${compiler}（先在 compiler/ 下 make）`);
    process.exit(0);
}

const work = mkdtempSync(join(tmpdir(), "mortise-wsflow-"));
const goodPath = join(work, "good.mortise");
const badPath = join(work, "bad.mortise");
const goodText = "package app;\ns32 main() { return 0; }\n";
const badText = "package app;\ns32 main() { return nope + 1; }\n";
writeFileSync(goodPath, goodText, "utf8");
writeFileSync(badPath, badText, "utf8");

const fake = makeFakeVscode({
    workspaceFolders: [{ uri: { toString: () => `file://${work}`, fsPath: work }, name: "ws", index: 0 }],
    findFiles: async () => [
        { toString: () => `file://${goodPath}`, fsPath: goodPath },
        { toString: () => `file://${badPath}`, fsPath: badPath },
    ],
    compilerPath: compiler,
});
const restore = installVscode(fake.vscode);

let ext = null;
try {
    ext = require(join(root, "src", "extension.js"));
    const ctx = { subscriptions: [], extensionPath: root, extension: { packageJSON: { version: "0.2.0" } } };
    ext.activate(ctx);
    await sleep(200);

    const collection = () => fake.record.collections.find((c) => c.name === "mortise-workspace");

    /* 1 执行工作区检查 */
    let before = problems.length;
    const checkWorkspace = fake.record.commands.get("mortise.checkWorkspace");
    if (typeof checkWorkspace !== "function") fail("未注册 mortise.checkWorkspace 命令");
    if (checkWorkspace) await checkWorkspace();
    await sleep(300);
    const coll = collection();
    if (!coll) fail("未创建 mortise-workspace 诊断集合");
    else {
        const keys = [...coll.map.keys()];
        if (keys.length !== 1) fail(`工作区集合应有 1 个条目（bad.mortise），实得 ${keys.length}`);
        else if (!keys[0].endsWith("bad.mortise")) fail(`条目不是 bad.mortise：${keys[0]}`);
        const diags = coll.map.get(keys[0]) ?? [];
        if (diags.length !== 1) fail(`bad.mortise 应有 1 条诊断，实得 ${diags.length}`);
        else if (Number(diags[0].severity) !== 0) fail("诊断 severity 应为 0（Error）");
        else if (!String(diags[0].source ?? "").includes("工作区")) fail(`诊断来源应标记工作区，实得 ${diags[0].source}`);
    }
    const info = fake.record.messages.filter((m) => m.kind === "info").pop();
    if (!info || !/工作区.*条诊断/.test(info.message)) fail(`未弹出工作区诊断汇总：${info?.message}`);
    if (problems.length === before) notes.push("工作区检查 OK（集合条目数 / severity / 来源标记 / 汇总提示）");

    /* 2 修好并保存 → 条目删除 */
    before = problems.length;
    writeFileSync(badPath, goodText, "utf8");
    const saveDoc = (path, text, version) => ({
        uri: fake.vscode.Uri.file(path), languageId: "mortise", fileName: path.split("/").pop(),
        isDirty: false, version, getText: () => text, lineCount: 2, lineAt: () => ({ text: "" }),
    });
    fake.record.listeners.save(saveDoc(badPath, goodText, 2));
    await sleep(2500);
    if (collection().map.size !== 0) fail(`修好并保存后集合条目应清空，实得 ${collection().map.size}`);
    if (problems.length === before) notes.push("保存后增量更新 OK（修好 → 条目删除）");

    /* 3 再弄坏并保存 → 条目回来 */
    before = problems.length;
    writeFileSync(badPath, badText, "utf8");
    fake.record.listeners.save(saveDoc(badPath, badText, 3));
    await sleep(2500);
    const back = collection().map;
    if (back.size !== 1) fail(`再弄坏并保存后应有 1 个条目，实得 ${back.size}`);
    else {
        const [key, diags] = [...back.entries()][0];
        if (!key.endsWith("bad.mortise")) fail(`条目不是 bad.mortise：${key}`);
        if ((diags ?? []).length !== 1) fail(`诊断数应为 1，实得 ${(diags ?? []).length}`);
    }
    if (problems.length === before) notes.push("保存后增量更新 OK（再弄坏 → 条目恢复，其它文件不受影响）");

    /* 4 关闭文件 → 条目删除 */
    before = problems.length;
    fake.record.listeners.close({ languageId: "mortise", uri: fake.vscode.Uri.file(badPath) });
    await sleep(200);
    if (collection().map.size !== 0) fail(`关闭文件后集合条目应清空，实得 ${collection().map.size}`);
    if (problems.length === before) notes.push("关闭文件 OK（条目删除）");

    /* 4b 生命周期：删除文件 → 剪枝；重命名 → 旧 URI 剪枝；关闭全部 → 清空；工作区变化 → 清空 */
    before = problems.length;
    {
        /* 重新跑一次工作区检查，把 bad.mortise 的条目建立起来 */
        writeFileSync(badPath, badText, "utf8");
        await fake.record.commands.get("mortise.checkWorkspace")();
        await sleep(300);
        const sizeAfterCheck = collection().map.size;
        if (sizeAfterCheck !== 1) fail(`重新检查后应有 1 个条目，实得 ${sizeAfterCheck}`);
        /* 删除事件 → 条目剪掉 */
        fake.record.listeners.deleteFiles?.({ files: [fake.vscode.Uri.file(badPath)] });
        await sleep(150);
        if (collection().map.size !== 0) fail(`删除文件后条目应被剪掉，实得 ${collection().map.size}`);
        /* 重命名事件（旧 URI）→ 条目剪掉 */
        await fake.record.commands.get("mortise.checkWorkspace")();
        await sleep(300);
        if (collection().map.size !== 1) fail(`再次检查后应有 1 个条目，实得 ${collection().map.size}`);
        fake.record.listeners.renameFiles?.({
            files: [{ oldUri: fake.vscode.Uri.file(badPath), newUri: fake.vscode.Uri.file(join(work, "renamed.mortise")) }],
        });
        await sleep(150);
        if (collection().map.size !== 0) fail(`重命名后旧 URI 条目应被剪掉，实得 ${collection().map.size}`);
        /* 关闭全部 Mortise 文档 → 清空 */
        await fake.record.commands.get("mortise.checkWorkspace")();
        await sleep(300);
        if (collection().map.size !== 1) fail(`清空前应有 1 个条目，实得 ${collection().map.size}`);
        fake.record.listeners.close({ languageId: "mortise", uri: fake.vscode.Uri.file(goodPath) });
        await sleep(150);
        if (collection().map.size !== 0) fail(`关闭全部 Mortise 文档后集合应清空，实得 ${collection().map.size}`);
        /* 工作区文件夹变化 → 清空 */
        await fake.record.commands.get("mortise.checkWorkspace")();
        await sleep(300);
        fake.record.listeners.workspaceFolders?.({ added: [], removed: [] });
        await sleep(150);
        if (collection().map.size !== 0) fail(`工作区变化后集合应清空，实得 ${collection().map.size}`);
    }
    if (problems.length === before) notes.push("集合生命周期 OK（删除/重命名剪枝、关闭全部清空、工作区变化清空）");

    /* 5 未跑过工作区检查的保存不写集合 */
    before = problems.length;
    ext.deactivate();
    ext.activate({ subscriptions: [], extensionPath: root, extension: { packageJSON: { version: "0.2.0" } } });
    await sleep(200);
    fake.record.listeners.save(saveDoc(badPath, badText, 4));
    await sleep(1200);
    const collNew = fake.record.collections.filter((c) => c.name === "mortise-workspace");
    const last = collNew[collNew.length - 1];
    if (last && last.map.size !== 0) fail(`未跑过工作区检查时保存不应写集合，实得 ${last.map.size}`);
    if (problems.length === before) notes.push("惰性行为 OK（未跑过工作区检查时保存不写集合）");
    ext.deactivate();
} catch (err) {
    fail(`异常：${err?.stack ?? err}`);
} finally {
    try { ext?.deactivate?.(); } catch { /* ignore */ }
    restore();
    try { rmSync(work, { recursive: true, force: true }); } catch { /* ignore */ }
}

const passed = problems.length === 0;
console.log(`工作区检查流程：${passed ? "PASS" : "FAIL"}`);
for (const n of notes) console.log(`  · ${n}`);
for (const p of problems) console.log(`  ✗ ${p}`);
process.exit(passed ? 0 : 1);
