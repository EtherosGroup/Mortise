/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Mortise 扩展入口：诊断、悬停 / 补全、行内提示
 *
 * 诊断两路来源，合并进同一个 DiagnosticCollection：
 * - mortise：本地轻量规则（lint.js），随输入实时刷新
 * - mortisec：真实编译器 check（compiler.js），打开 / 保存时运行；compilerOnType 时输入也运行
 *   未保存内容写同目录临时快照再编译，结束后删除，诊断位置仍映射回编辑器
 * 悬停与补全：关键字（含上下文关键字）+ 基础类型，带中文名、语义、规范出处与本地文档链接
 *
 * 纯逻辑放在 keywords.js / lint.js / compiler.js，这里只做 vscode 接线，便于 tools/check-extension.mjs 单测
 */

const path = require("node:path");

const { KEYWORDS, CONTEXTUAL_KEYWORDS, TYPES, keywordOf, contextualOf, typeOf, docLinkUri, hoverMarkdown } = require("./keywords");
const { lintText, blankOutLiterals } = require("./lint");
const compiler = require("./compiler");
const { STDLIB_NAMESPACES, importPathPrefix, filterNamespaces } = require("./imports");
const { parameterHints } = require("./inlay");
const mcpconfig = require("./mcpconfig");
const workspacediag = require("./workspacediag");
const stdlibmod = require("./stdlib");
const { LspClient } = require("./lspclient");
const { registerLspFeatures } = require("./lspwiring");

const LANGUAGE = "mortise";
const CONFIG = "mortise";
const OUTPUT_NAME = "Mortise";
const DEBOUNCE_MS = 800;

/* 代码读取的全部设置项（完整键名）；tools/check-extension.mjs 与 package.json 比对
 * formatting.* 只被 LSP（src/lsp/server.js）使用，这里与 package.json 声明保持一致，供设置界面展示 */
const SETTINGS = [
    "mortise.diagnostics.enabled",
    "mortise.diagnostics.severity",
    "mortise.diagnostics.compiler",
    "mortise.diagnostics.compilerOnType",
    "mortise.compiler.path",
    "mortise.compiler.args",
    "mortise.stdlib.path",
    "mortise.inlayHints.keywordNames",
    "mortise.inlayHints.parameterNames",
    "mortise.inlayHints.referenceCounts",
    "mortise.formatting.lineWidth",
    "mortise.formatting.alignCaseValues",
    "mortise.lsp.enabled",
    "mortise.lsp.trace",
];
const [DIAG_ENABLED, DIAG_SEVERITY, COMPILER_ENABLED, COMPILER_ON_TYPE, COMPILER_PATH, COMPILER_ARGS, INLAY_HINTS, INLAY_PARAMS] = SETTINGS;
const LSP_ENABLED = "mortise.lsp.enabled";
const LSP_TRACE = "mortise.lsp.trace";

/* 注册的命令（checkFile 在 package.json contributes 里；openDoc 只注册，供文档链接调用） */
const COMMANDS = [
    "mortise.checkFile",
    "mortise.openDoc",
    "mortise.showReferences",
    "mortise.copyMcpConfig",
    "mortise.showOutput",
    "mortise.checkWorkspace",
    "mortise.restartLsp",
    "mortise.statusMenu",
];

/* 工作区检查（命令/默认模式）一次最多检查的文件数 */
const WORKSPACE_CHECK_MAX_FILES = 50;

const KIND = {
    module: "Module", class: "Class", interface: "Interface", method: "Method",
    enum: "Enum", operator: "Operator", constructor: "Constructor", modifier: "Keyword",
    keyword: "Keyword", type: "Struct", constant: "Constant", variable: "Variable",
};

let runtime = null;

/* 光标处的词；顺序：关键字 → 上下文关键字 → 基础类型 */
function symbolAt(documentText, offset) {
    let start = offset, end = offset;
    const isWord = (c) => c !== undefined && /[A-Za-z0-9_]/.test(c);
    while (start > 0 && isWord(documentText[start - 1])) start--;
    while (end < documentText.length && isWord(documentText[end])) end++;
    const word = documentText.slice(start, end);
    const kw = keywordOf(word);
    if (kw) return { kind: "keyword", entry: kw, kw, start, end };
    const contextual = contextualOf(word);
    if (contextual) return { kind: "contextual", entry: contextual, kw: contextual, start, end };
    const type = typeOf(word);
    if (type) return { kind: "type", entry: type, type, start, end };
    return null;
}

/* 光标处的关键字（标识符为界），保留旧签名 */
function keywordAt(documentText, offset) {
    const hit = symbolAt(documentText, offset);
    if (!hit || hit.kind !== "keyword") return null;
    return { kw: hit.kw, start: hit.start, end: hit.end };
}

/* 一行里出现的所有关键字（含上下文关键字；注释/字符串已屏蔽） */
function keywordsInLine(rawLine) {
    const blanked = blankOutLiterals(rawLine);
    const out = [];
    for (const m of blanked.matchAll(/[A-Za-z_][A-Za-z0-9_]*/g)) {
        const kw = keywordOf(m[0]) ?? contextualOf(m[0]);
        if (kw) out.push({ kw, index: m.index });
    }
    return out;
}

function activate(context) {
    const vscode = require("vscode");

    const config = () => vscode.workspace.getConfiguration(CONFIG);
    /* 完整键名 → getConfiguration("mortise").get(去掉前缀) */
    const setting = (fullKey, fallback) => {
        const key = fullKey.startsWith(`${CONFIG}.`) ? fullKey.slice(CONFIG.length + 1) : fullKey;
        return config().get(key, fallback);
    };
    const lspEnabled = setting(LSP_ENABLED, false);   /* 实验性：需重载窗口生效（必须在 setting 之后取值） */

    const output = vscode.window.createOutputChannel(OUTPUT_NAME);
    /* 启用 LSP 时诊断由 LSP 客户端接管（单独的 DiagnosticCollection），避免两套诊断打架 */
    const collection = lspEnabled ? null : vscode.languages.createDiagnosticCollection(LANGUAGE);
    context.subscriptions.push(output);
    if (collection) context.subscriptions.push(collection);

    const state = {
        lint: new Map(),        // uriString -> vscode.Diagnostic[]
        compiled: new Map(),    // uriString -> vscode.Diagnostic[]
        runs: new Map(),        // uriString -> {promise, rerun}（同一文档复用进行中的运行）
        timers: new Map(),      // uriString -> timeout
        controllers: new Map(), // uriString -> AbortController
        missingNotified: false,
    };
    runtime = { state, output, collection, lsp: null, lspClients: [], get workspaceCollection() { return workspaceCollection; } };
    let lspClient = null;
    /* LSP 模式下载入真正的重启实现；默认给出「未启用」提示 */
    let restartLsp = async () => {
        vscode.window.showWarningMessage("Mortise: LSP 客户端未启用（设置 mortise.lsp.enabled 后重载窗口）");
    };
    /* 工作区检查结果落在独立集合里（只读性质：每次命令运行整体替换，不参与实时诊断） */
    let workspaceCollection = null;
    /* 上次工作区检查覆盖的文件（含没有诊断的）：保存后据此决定是否增量刷新该文件，
     * 这样「修好 → 条目消失」之后「再次弄坏 → 条目重新出现」也能覆盖 */
    const workspaceCheckedUris = new Set();
    /* 工作区集合的**单项增量更新**（保存/关闭/重命名时用）：只替换该 URI 的条目，
     * 不动其它文件的诊断——避免每次保存都整体重算/清空问题面板 */
    function updateWorkspaceDiagnosticFor(uri, flatDiagnostics) {
        if (!workspaceCollection) return;
        const textUri = typeof uri === "string" ? vscode.Uri.parse(uri) : uri;
        /* 语义与 workspacediag.upsertEntry 一致：空诊断 → 删除该 URI 条目 */
        if (!Array.isArray(flatDiagnostics) || flatDiagnostics.length === 0) {
            workspaceCollection.delete(textUri);
            return;
        }
        const diags = flatDiagnostics.map((d) => {
            const range = new vscode.Range(d.line, d.col, d.line, d.col + d.length);
            const diag = new vscode.Diagnostic(range, d.message, d.severity);
            diag.source = "mortise（工作区）";
            if (d.code !== undefined) diag.code = d.code;
            return diag;
        });
        workspaceCollection.set(textUri, diags);
    }

    /* 工作区集合的重置：清空集合与被覆盖 URI（工作区根变化 / 需要整体重算时用） */
    function resetWorkspaceDiagnostics(reason) {
        if (!workspaceCollection) return;
        workspaceCollection.clear();
        workspaceCheckedUris.clear();
        if (reason) output.appendLine(`[workspace] 已清空工作区诊断（${reason}）`);
    }

    /* 删除/重命名后的剪枝：文件没了，它的工作区条目也不该留着 */
    function dropWorkspaceEntries(uris, reason) {
        if (!workspaceCollection || !Array.isArray(uris) || !uris.length) return;
        let dropped = 0;
        for (const raw of uris) {
            const text = typeof raw === "string" ? raw : String(raw ?? "");
            if (!text) continue;
            const uri = vscode.Uri.parse(text);
            if (workspaceCollection.has?.(uri) ?? true) {
                workspaceCollection.delete(uri);
                workspaceCheckedUris.delete(uri.toString());
                dropped += 1;
            }
        }
        if (dropped) output.appendLine(`[workspace] 已移除 ${dropped} 个条目的工作区诊断（${reason}）`);
    }

    function publishWorkspaceDiagnostics(report) {
        if (!workspaceCollection) workspaceCollection = vscode.languages.createDiagnosticCollection("mortise-workspace");
        workspaceCollection.clear();
        workspaceCheckedUris.clear();
        for (const item of report?.items ?? []) {
            if (typeof item?.uri === "string") workspaceCheckedUris.add(item.uri);
        }
        const flat = workspacediag.reportToDiagnostics(report);
        for (const entry of flat.byUri) {
            const uri = vscode.Uri.parse(entry.uri);
            const diags = entry.diagnostics.map((d) => {
                const range = new vscode.Range(d.line, d.col, d.line, d.col + d.length);
                const diag = new vscode.Diagnostic(range, d.message, d.severity);
                diag.source = "mortise（工作区）";
                if (d.code !== undefined) diag.code = d.code;
                return diag;
            });
            workspaceCollection.set(uri, diags);
        }
        return flat;
    }

    const keyOf = (doc) => doc.uri.toString();
    const compilerEnabled = () => setting(COMPILER_ENABLED, true);

    function locate() {
        const folders = (vscode.workspace.workspaceFolders ?? []).map((folder) => folder.uri.fsPath);
        const pathEntries = (process.env.PATH ?? "").split(path.delimiter).filter(Boolean);
        return compiler.locateCompiler({
            configuredPath: setting(COMPILER_PATH, ""),
            workspaceFolders: folders,
            pathEntries,
        });
    }

    function reportMissingCompiler() {
        if (state.missingNotified) return;
        state.missingNotified = true;
        output.appendLine("[compiler] 未找到 mortisec：依次查找 mortise.compiler.path、PATH、<工作区>/compiler/build/mortisec");
        output.appendLine("[compiler] 设置 mortise.compiler.path 指向可执行文件后重新打开文件");
    }

    function clearTimer(key) {
        const timer = state.timers.get(key);
        if (timer !== undefined) {
            clearTimeout(timer);
            state.timers.delete(key);
        }
    }

    /* ---- 诊断集合：本地 lint + 编译器诊断 ---- */

    function publish(doc) {
        if (!collection) return;
        const key = keyOf(doc);
        const items = [...(state.lint.get(key) ?? []), ...(state.compiled.get(key) ?? [])];
        if (items.length) collection.set(doc.uri, items);
        else collection.delete(doc.uri);
    }

    function toLocalDiagnostic(vscode, doc, item, severity) {
        const lastLine = Math.max(0, doc.lineCount - 1);
        const line = Math.min(Math.max(0, item.line - 1), lastLine);
        const lineText = doc.lineAt(line).text;
        const start = Math.min(Math.max(0, item.col - 1), lineText.length);
        const end = Math.min(start + 1, lineText.length);
        const diag = new vscode.Diagnostic(new vscode.Range(line, start, line, Math.max(start, end)), item.message, severity);
        diag.code = item.code;
        diag.source = "mortise";
        return diag;
    }

    function toCompilerDiagnostic(vscode, doc, item) {
        const lastLine = Math.max(0, doc.lineCount - 1);
        const line = Math.min(Math.max(0, item.line ?? 0), lastLine);
        const lineText = doc.lineAt(line).text;
        const start = Math.min(Math.max(0, item.col ?? 0), lineText.length);
        const end = Math.min(start + Math.max(1, item.length ?? 1), lineText.length);
        const severity = item.severity === "warning"
            ? vscode.DiagnosticSeverity.Warning
            : vscode.DiagnosticSeverity.Error;
        const diag = new vscode.Diagnostic(new vscode.Range(line, start, line, Math.max(start, end)), item.message, severity);
        diag.code = item.code;
        diag.source = "mortisec";
        return diag;
    }

    function refreshLint(doc) {
        if (lspEnabled) return;   /* LSP 客户端自带 lint + 编译器诊断 */
        if (doc.languageId !== LANGUAGE) return;
        const key = keyOf(doc);
        const enabled = setting(DIAG_ENABLED, true);
        const severitySetting = setting(DIAG_SEVERITY, "warning");
        if (!enabled || severitySetting === "off") {
            state.lint.delete(key);
            publish(doc);
            return;
        }
        const severity = severitySetting === "error" ? vscode.DiagnosticSeverity.Error : vscode.DiagnosticSeverity.Warning;
        state.lint.set(key, lintText(doc.getText()).map((item) => toLocalDiagnostic(vscode, doc, item, severity)));
        publish(doc);
    }

    function clearCompiler(doc) {
        const key = keyOf(doc);
        if (!state.compiled.has(key)) return;
        state.compiled.delete(key);
        publish(doc);
    }

    /* 标准库定位：设置 → 环境变量 → 工作区根 → 编译器上两级 → 扩展目录（详见 src/stdlib.js）
     * 结果缓存到 (compilerPath, 根列表, 设置值) 变化为止，避免每次检查都 stat 一遍 */
    let stdlibCache = { key: "", result: null };
    function resolveStdlib() {
        const folders = (vscode.workspace.workspaceFolders ?? []).map((f) => f.uri.fsPath);
        const found = locate();
        const configured = setting("mortise.stdlib.path", "") || "";
        const key = [found?.path ?? "", configured, ...folders].join("\u0000");
        if (stdlibCache.result && stdlibCache.key === key) return stdlibCache.result;
        const result = stdlibmod.detectStdlib({
            configured,
            workspaceRoots: folders,
            compilerPath: found?.path ?? "",
            extensionPath: context.extensionPath,
        });
        stdlibCache = { key, result };
        return result;
    }

    /* 编译器参数：用户的 mortise.compiler.args + 自动追加 --stdlib（用户已显式给过则不重复加） */
    function compilerArgsFor() {
        const args = normalizeArgs(setting(COMPILER_ARGS, []));
        if (stdlibmod.hasStdlibArg(args)) return args;
        const stdlib = resolveStdlib();
        return stdlib.dir ? [...args, "--stdlib", stdlib.dir] : args;
    }

    function normalizeArgs(value) {
        if (!Array.isArray(value)) return [];
        return value.filter((arg) => typeof arg === "string" && arg.trim() !== "");
    }

    /* 单次运行：定位编译器、跑 check、把结果写进诊断集合
     * 脏缓冲区把 doc.getText() 写同目录临时快照（.mortise-check-*）再编译，结束删除；
     * 写失败 / 删失败只写输出通道，不抛异常 */
    async function runOnce(doc, options) {
        if (!compilerEnabled() && !options.ignoreDisabled) return null;

        const key = keyOf(doc);
        const found = locate();
        if (!found) {
            reportMissingCompiler();
            clearCompiler(doc);
            return null;
        }
        state.missingNotified = false;

        const controller = new AbortController();
        state.controllers.set(key, controller);
        const version = doc.version;
        const startedAt = Date.now();
        const folder = vscode.workspace.getWorkspaceFolder(doc.uri);
        const extraArgs = compilerArgsFor();
        const cwd = folder?.uri.fsPath;
        let result = null;

        try {
            if (doc.isDirty) {
                result = await compiler.runBufferCompiler(found.path, doc.uri.fsPath, doc.getText(), {
                    extraArgs, signal: controller.signal, cwd,
                });
                if (result.writeError) {
                    output.appendLine(`[compiler] ${doc.fileName}: ${result.error}，跳过本次检查`);
                    return null;
                }
                if (result.cleanupError) {
                    output.appendLine(`[compiler] ${doc.fileName}: 删除临时检查文件失败（${result.cleanupError}）`);
                }
            } else {
                result = await compiler.runCompiler(found.path, doc.uri.fsPath, {
                    extraArgs, signal: controller.signal, cwd,
                });
            }
        } catch (err) {
            output.appendLine(`[compiler] ${doc.fileName}: 运行失败（${err?.message ?? err}）`);
            return null;
        } finally {
            if (state.controllers.get(key) === controller) state.controllers.delete(key);
        }

        /* deactivate 已发生 / 文档已关闭：不再碰已释放的集合与输出通道 */
        if (!runtime || runtime.state !== state) return null;
        if (!state.runs.has(key)) return null;

        if (!compilerEnabled() && !options.ignoreDisabled) {
            clearCompiler(doc);
            return result;
        }
        if (version !== doc.version) {
            output.appendLine(`[compiler] ${doc.fileName}: 丢弃过期结果（运行期间文档已修改）`);
            return null;
        }

        state.compiled.set(key, result.diagnostics.map((item) => toCompilerDiagnostic(vscode, doc, item)));
        publish(doc);
        output.appendLine(`[compiler] ${doc.fileName}: ${result.ok ? "通过" : "失败"}，${result.diagnostics.length} 条诊断，${Date.now() - startedAt} ms（${found.path}）`);
        return result;
    }

    /* 运行编译器检查；同一文档已有运行则复用同一个 Promise，运行期间的新请求合并成一次重跑
     * options.ignoreDisabled：手动命令不受 mortise.diagnostics.compiler 关闭影响 */
    function runCompilerFor(doc, options = {}) {
        if (lspEnabled) return Promise.resolve(null);   /* 由 LSP 客户端负责；手动检查走 pull diagnostics */
        if (!doc || doc.languageId !== LANGUAGE) return Promise.resolve(null);
        const key = keyOf(doc);
        const existing = state.runs.get(key);
        if (existing) {
            existing.rerun = existing.rerun ?? options;
            return existing.promise;
        }

        const entry = { promise: null, rerun: null };
        entry.promise = (async () => {
            let result = await runOnce(doc, options);
            while (entry.rerun && state.runs.get(key) === entry) {
                const next = entry.rerun;
                entry.rerun = null;
                result = await runOnce(doc, next);
            }
            return result;
        })().catch((err) => {
            if (runtime?.state === state) output.appendLine(`[compiler] ${doc.fileName}: 内部错误（${err?.message ?? err}）`);
            return null;
        }).finally(() => {
            if (state.runs.get(key) === entry) state.runs.delete(key);
        });

        state.runs.set(key, entry);
        return entry.promise;
    }

    /* 保存后只刷新「工作区集合」里已有该文件的条目：单文件 check → 扁平化 → 替换条目
     * 集合里没有该 URI（用户没跑过工作区检查）时什么都不做，避免平白多跑编译器 */
    async function refreshWorkspaceEntryFor(doc) {
        if (!workspaceCollection || doc.languageId !== LANGUAGE) return;
        if (!workspaceCheckedUris.has(doc.uri.toString())) return;   /* 上次工作区检查没覆盖它 */
        const found = locate();
        if (!found) return;
        try {
            const result = await compiler.runCompiler(found.path, doc.uri.fsPath, {
                extraArgs: compilerArgsFor(),
            });
            const flat = workspacediag.reportToDiagnostics({
                items: [{
                    uri: doc.uri.toString(),
                    kind: "full",
                    diagnostics: result.diagnostics.map((d) => ({
                        range: { start: { line: d.line, character: d.col }, end: { line: d.line, character: d.col + (d.length ?? 1) } },
                        severity: d.severity === "warning" ? 1 : 0,
                        message: d.message,
                        code: d.code,
                    })),
                }],
            });
            updateWorkspaceDiagnosticFor(doc.uri, flat.byUri[0]?.diagnostics ?? []);
        } catch (err) {
            output.appendLine(`[workspace] 增量刷新失败（${doc.fileName}）：${err?.message ?? err}`);
        }
    }

    /* 输入时运行：debounce；脏缓冲区在 runOnce 里写同目录临时快照检查 */
    function scheduleCompiler(doc, delay = DEBOUNCE_MS) {
        const key = keyOf(doc);
        clearTimer(key);
        const timer = setTimeout(() => {
            state.timers.delete(key);
            void runCompilerFor(doc);
        }, delay);
        state.timers.set(key, timer);
    }

    /* ---- 事件接线 ---- */

    vscode.workspace.textDocuments.forEach((doc) => {
        refreshLint(doc);
        if (doc.languageId === LANGUAGE && compilerEnabled()) void runCompilerFor(doc);
    });

    context.subscriptions.push(
        vscode.workspace.onDidOpenTextDocument((doc) => {
            refreshLint(doc);
            if (doc.languageId === LANGUAGE && compilerEnabled()) void runCompilerFor(doc);
        }),
        vscode.workspace.onDidChangeTextDocument((event) => {
            const doc = event.document;
            if (doc.languageId !== LANGUAGE) return;
            refreshLint(doc);
            clearCompiler(doc);   /* 旧诊断与当前缓冲区不再对应 */
            if (compilerEnabled() && setting(COMPILER_ON_TYPE, false)) scheduleCompiler(doc);
        }),
        vscode.workspace.onDidSaveTextDocument((doc) => {
            if (doc.languageId !== LANGUAGE) return;
            clearTimer(keyOf(doc));
            refreshLint(doc);
            if (compilerEnabled()) void runCompilerFor(doc);
            void refreshWorkspaceEntryFor(doc);
        }),
        vscode.workspace.onDidCloseTextDocument((doc) => {
            const key = keyOf(doc);
            clearTimer(key);
            state.controllers.get(key)?.abort();
            state.controllers.delete(key);
            state.runs.delete(key);
            state.lint.delete(key);
            state.compiled.delete(key);
            collection?.delete(doc.uri);
            workspaceCollection?.delete(doc.uri);
            workspaceCheckedUris.delete(doc.uri.toString());
            /* 关掉最后一个 Mortise 文件时清空整张表：之后再有诊断应当来自新的工作区检查，
             * 而不是上一轮的残留（问题面板会显示「幽灵」条目） */
            const stillOpen = (vscode.workspace.textDocuments ?? []).some((d) => d.languageId === LANGUAGE && d !== doc);
            if (!stillOpen) resetWorkspaceDiagnostics("所有 Mortise 文件已关闭");
        }),
        /* 工作区根变化：旧根下的诊断不再成立，整体清空 */
        vscode.workspace.onDidChangeWorkspaceFolders
            ? vscode.workspace.onDidChangeWorkspaceFolders(() => resetWorkspaceDiagnostics("工作区文件夹已变化"))
            : { dispose() { /* 老版本 VS Code 无此事件 */ } },
        /* 删除/重命名文件：剪掉对应条目（重命名时旧 URI 的条目失效） */
        vscode.workspace.onDidDeleteFiles
            ? vscode.workspace.onDidDeleteFiles((event) => {
                dropWorkspaceEntries((event?.files ?? []).map((f) => f?.toString?.() ?? String(f)), "文件已删除");
            })
            : { dispose() { /* ignore */ } },
        vscode.workspace.onDidRenameFiles
            ? vscode.workspace.onDidRenameFiles((event) => {
                dropWorkspaceEntries((event?.files ?? []).map((pair) => pair?.oldUri?.toString?.() ?? String(pair?.oldUri ?? "")), "文件已重命名");
            })
            : { dispose() { /* ignore */ } },
        vscode.workspace.onDidChangeConfiguration((event) => {
            if (!event.affectsConfiguration(CONFIG)) return;
            if (event.affectsConfiguration(`${CONFIG}.compiler.path`)) state.missingNotified = false;
            updateStatusBar();
            /* 标准库路径变化：LSP 侧的 stdlib 缓存要重建。配置会经 didChangeConfiguration 转发
             * （lspwiring 已在监听），这里只需让本地的解析缓存失效并重启语言服务器 */
            if (event.affectsConfiguration("mortise.stdlib.path") && lspEnabled) {
                stdlibCache = { key: "", result: null };
                output.appendLine(`[stdlib] 标准库路径已更改为「${setting("mortise.stdlib.path", "") || "(自动)"}」，正在重启语言服务器…`);
                void restartLsp();
                return;
            }
            /* LSP 开关只能在激活时决定（客户端与 provider 都已注册好）→ 明确提示需要重载窗口，
             * 并给一个「立即重载」按钮，避免用户以为设置没生效 */
            if (event.affectsConfiguration(LSP_ENABLED) && setting(LSP_ENABLED, false) !== lspEnabled) {
                const want = setting(LSP_ENABLED, false);
                output.appendLine(`[lsp] mortise.lsp.enabled 已改为 ${want}：需要重载窗口生效（当前会话仍是 ${lspEnabled}）`);
                void vscode.window.showInformationMessage(
                    `Mortise: 需要重载窗口才能${want ? "启用" : "停用"} LSP 客户端`,
                    "立即重载",
                ).then((choice) => {
                    if (choice === "立即重载") {
                        void vscode.commands.executeCommand("workbench.action.reloadWindow");
                    }
                });
                return;   /* 其它设置等重载后再应用，避免半启用状态 */
            }
            if (lspEnabled) return;   /* LSP 适配层自行转发 didChangeConfiguration */
            const enabled = compilerEnabled();
            for (const doc of vscode.workspace.textDocuments) {
                if (doc.languageId !== LANGUAGE) continue;
                refreshLint(doc);
                if (!enabled) {
                    const key = keyOf(doc);
                    clearTimer(key);
                    state.controllers.get(key)?.abort();
                    state.controllers.delete(key);
                    state.compiled.delete(key);
                    publish(doc);
                } else {
                    void runCompilerFor(doc);
                }
            }
        }),
    );

    /* ---- 命令 ---- */

    async function openDocCommand(input) {
        /* command URI 传的是 JSON 数组；也接受对象、JSON 字符串 */
        let target = input;
        if (typeof target === "string") {
            try { target = JSON.parse(target); } catch { target = { file: target, heading: "" }; }
        }
        if (Array.isArray(target)) target = target[0];
        if (!target || typeof target !== "object") return;

        const file = String(target.file ?? "");
        const heading = String(target.heading ?? "");
        const folders = vscode.workspace.workspaceFolders ?? [];
        if (!folders.length) {
            output.appendLine(`[docs] 未打开工作区，无法定位 docs/${file}`);
            return;
        }

        let uri = null;
        for (const folder of folders) {
            const candidate = vscode.Uri.joinPath(folder.uri, "docs", file);
            try {
                await vscode.workspace.fs.stat(candidate);
                uri = candidate;
                break;
            } catch {
                /* 换下一个工作区 */
            }
        }
        if (!uri) {
            output.appendLine(`[docs] 未找到 docs/${file}`);
            output.show(true);
            return;
        }

        try {
            const doc = await vscode.workspace.openTextDocument(uri);
            let line = 0;
            if (heading) {
                for (let i = 0; i < doc.lineCount; i++) {
                    const m = /^#{1,6}\s+(.*)$/.exec(doc.lineAt(i).text);
                    if (m && m[1].trim() === heading) { line = i; break; }
                }
            }
            const lineText = doc.lineAt(line).text;
            const selection = new vscode.Range(line, 0, line, lineText.length);
            await vscode.window.showTextDocument(doc, { selection, preview: false });
            vscode.window.activeTextEditor?.revealRange(selection, vscode.TextEditorRevealType.InCenterIfOutsideViewport);
        } catch (err) {
            output.appendLine(`[docs] 打开 docs/${file} 失败：${err?.message ?? err}`);
            output.show(true);
        }
    }

    /* 代码镜头点击：跳到引用列表（LSP Location[] → editor.action.showReferences） */
    async function showReferencesCommand(targetUri, position, locations) {
        try {
            const declUri = typeof targetUri === "string" ? vscode.Uri.parse(targetUri) : targetUri;
            const pos = new vscode.Position(Number(position?.line) || 0, Number(position?.character) || 0);
            const locs = (Array.isArray(locations) ? locations : []).map((loc) => {
                const u = vscode.Uri.parse(String(loc?.uri ?? ""));
                const r = loc?.range ?? {};
                const start = new vscode.Position(Number(r.start?.line) || 0, Number(r.start?.character) || 0);
                const end = new vscode.Position(Number(r.end?.line) || 0, Number(r.end?.character) || 0);
                return new vscode.Location(u, new vscode.Range(start, end));
            });
            await vscode.commands.executeCommand("editor.action.showReferences", declUri, pos, locs);
        } catch (err) {
            output.appendLine(`[lsp] showReferences 失败：${err?.message ?? err}`);
        }
    }

    async function checkFileCommand() {
        const doc = vscode.window.activeTextEditor?.document;
        if (!doc || doc.languageId !== LANGUAGE) {
            output.appendLine("[check] 当前编辑器不是 Mortise 文件");
            output.show(true);
            return;
        }
        if (lspEnabled) {
            /* 多根：走 router（按文档 URI 归属分派到对应根的客户端）；单根时 router 直通 */
            const client = (runtime && runtime.lsp) || lspClient;
            if (!client) {
                vscode.window.showWarningMessage("Mortise: LSP 客户端尚未就绪（查看输出通道 Mortise）");
                output.show(true);
                return;
            }
            try {
                const res = await client.request("textDocument/diagnostic", { textDocument: { uri: doc.uri.toString() } });
                const count = Array.isArray(res?.items) ? res.items.length : 0;
                if (count === 0) vscode.window.showInformationMessage("Mortise: 编译器检查通过（LSP）");
                else vscode.window.showInformationMessage(`Mortise: ${count} 条诊断（LSP）`);
            } catch (err) {
                output.appendLine(`[lsp] 检查失败：${err?.message ?? err}`);
                output.show(true);
            }
            return;
        }
        refreshLint(doc);
        const result = await runCompilerFor(doc, { ignoreDisabled: true });
        if (!result) {
            output.show(true);
            return;
        }
        const count = result.diagnostics.length;
        if (count === 0) vscode.window.showInformationMessage("Mortise: 编译器检查通过");
        else vscode.window.showInformationMessage(`Mortise: ${count} 条编译器诊断`);
    }

    /* 工作区检查：LSP 模式走 workspace/diagnostic；默认模式用编译器逐个文件 check
     * 结果汇总写到输出通道并弹提示（不在编辑器里刷诊断——避免覆盖已打开文档的实时诊断） */
    async function checkWorkspaceCommand() {
        const folders = vscode.workspace.workspaceFolders ?? [];
        if (!folders.length) {
            vscode.window.showWarningMessage("Mortise: 请先打开工作区");
            return;
        }
        const startedAt = Date.now();
        if (lspEnabled) {
            if (!lspClient) {
                vscode.window.showWarningMessage("Mortise: LSP 客户端尚未就绪（查看输出通道 Mortise）");
                output.show(true);
                return;
            }
            try {
                const lspwiring = require("./lspwiring");
                const clients = (runtime && runtime.lspClients && runtime.lspClients.length)
                    ? runtime.lspClients
                    : (lspClient ? [lspClient] : []);
                let report = { items: [] };
                if (clients.length === 1) {
                    report = await lspwiring.requestWorkspaceDiagnostics(clients[0]);
                } else {
                    /* 多根：每个根一个 LSP 客户端，逐个取报告再合并（同 URI 以先到者为准） */
                    const seen = new Set();
                    const merged = [];
                    for (const c of clients) {
                        const part = await lspwiring.requestWorkspaceDiagnostics(c);
                        for (const item of part.items ?? []) {
                            if (!item?.uri || seen.has(item.uri)) continue;
                            seen.add(item.uri);
                            merged.push(item);
                        }
                    }
                    report = { items: merged };
                }
                const flat = publishWorkspaceDiagnostics(report);
                output.appendLine(`[workspace] LSP 工作区诊断：${workspacediag.summarize(report)}，${Date.now() - startedAt} ms`);
                for (const it of report.items ?? []) {
                    for (const d of it.diagnostics ?? []) {
                        output.appendLine(`  ${it.path}:${d.range.start.line + 1}:${d.range.start.character + 1} ${d.message}`);
                    }
                }
                vscode.window.showInformationMessage(
                    flat.diagnosticCount === 0
                        ? `Mortise: 工作区检查通过（${flat.fileCount} 个文件）`
                        : `Mortise: 工作区 ${flat.diagnosticCount} 条诊断（${flat.filesWithDiagnostics} 个文件）`,
                );
            } catch (err) {
                output.appendLine(`[workspace] LSP 工作区诊断失败：${err?.message ?? err}`);
                output.show(true);
            }
            return;
        }
        const found = locate();
        if (!found) {
            reportMissingCompiler();
            output.show(true);
            return;
        }
        let files = [];
        try {
            files = (await vscode.workspace.findFiles("**/*.mortise", "**/{build,node_modules,dist,out,target}/**", WORKSPACE_CHECK_MAX_FILES))
                .map((uri) => uri.fsPath);
        } catch (err) {
            output.appendLine(`[workspace] 枚举文件失败：${err?.message ?? err}`);
            output.show(true);
            return;
        }
        const reportItems = [];
        let total = 0;
        for (const file of files) {
            const result = await compiler.runCompiler(found.path, file, { extraArgs: compilerArgsFor() });
            const uri = vscode.Uri.file(file).toString();
            const diagnostics = result.diagnostics.map((d) => ({
                range: { start: { line: d.line, character: d.col }, end: { line: d.line, character: d.col + (d.length ?? 1) } },
                severity: d.severity === "warning" ? 1 : 0,
                message: d.message,
                source: "mortisec",
                code: d.code,
            }));
            total += diagnostics.length;
            for (const d of result.diagnostics) {
                output.appendLine(`  ${file}:${d.line + 1}:${d.col + 1} ${d.message}`);
            }
            reportItems.push({ uri, path: file, kind: "full", diagnostics });
        }
        const flat = publishWorkspaceDiagnostics({ items: reportItems });
        output.appendLine(`[workspace] 编译器工作区检查：${flat.fileCount} 个文件、${flat.diagnosticCount} 条诊断，${Date.now() - startedAt} ms（${found.path}）`);
        vscode.window.showInformationMessage(
            flat.diagnosticCount === 0
                ? `Mortise: 工作区检查通过（${flat.fileCount} 个文件）`
                : `Mortise: 工作区 ${flat.diagnosticCount} 条诊断（${flat.filesWithDiagnostics} 个文件）`,
        );
    }

    async function showOutputCommand() {
        output.show(true);
    }

    /* 复制 MCP 客户端配置（mcpServers.mortise）：把扩展目录里的 MCP 服务器入口、
     * 当前工作区根目录与找到的编译器路径写进剪贴板，便于粘贴到 MCP 客户端配置 */
    async function copyMcpConfigCommand() {
        const folders = vscode.workspace.workspaceFolders ?? [];
        if (!folders.length) {
            vscode.window.showWarningMessage("Mortise: 请先打开工作区，再复制 MCP 配置");
            return;
        }
        const found = locate();
        if (!found) reportMissingCompiler();
        const json = mcpconfig.buildMcpConfigJson({
            extensionRoot: context.extensionPath,
            root: folders[0].uri.fsPath,
            compiler: found?.path ?? "",
            nodePath: process.execPath,
        });
        try {
            await vscode.env.clipboard.writeText(json);
            output.appendLine("[mcp] 已复制 MCP 客户端配置（mcpServers.mortise）：");
            output.appendLine(json);
            vscode.window.showInformationMessage("Mortise: 已复制 MCP 客户端配置到剪贴板");
        } catch (err) {
            output.appendLine(`[mcp] 写入剪贴板失败：${err?.message ?? err}`);
            output.show(true);
        }
    }

    /* 状态栏：显示 Mortise 是否可用（能找到 mortisec）：点击打开输出通道 */
    const status = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 100);
    status.command = "mortise.statusMenu";
    function updateStatusBar() {
        const found = locate();
        status.text = found ? "Mortise" : "Mortise ⚠";
        status.tooltip = found
            ? `Mortise 语言支持\n编译器：${found.path}\n点击打开菜单`
            : "Mortise：未找到 mortisec\n设置 mortise.compiler.path 或把 mortisec 放进 PATH\n点击打开菜单";
        status.show();
    }

    /* 状态栏菜单：把高频动作收在一处（不必记命令面板里的名字） */
    const STATUS_MENU = [
        { label: "$(output) 打开输出通道", command: "mortise.showOutput" },
        { label: "$(check) 检查当前文件", command: "mortise.checkFile" },
        { label: "$(list-unordered) 检查整个工作区", command: "mortise.checkWorkspace" },
        { label: "$(sync) 重启语言服务器", command: "mortise.restartLsp", whenLsp: true },
        { label: "$(clippy) 复制 MCP 客户端配置", command: "mortise.copyMcpConfig" },
    ];
    async function statusMenuCommand() {
        const items = STATUS_MENU
            .filter((item) => !item.whenLsp || lspEnabled)
            .map((item) => ({ label: item.label, description: item.command, command: item.command }));
        const picked = await vscode.window.showQuickPick(items, {
            title: "Mortise",
            placeHolder: locate() ? "选择要执行的操作" : "未找到 mortisec（可先设置 mortise.compiler.path）",
        });
        if (!picked?.command) return;
        await vscode.commands.executeCommand(picked.command);
    }
    updateStatusBar();
    /* 启动时明确写出标准库结论：用户报过「本机识别不到标准库」，有这一行就能自查 */
    {
        const stdlib = resolveStdlib();
        output.appendLine(`[stdlib] ${stdlibmod.describeStdlib(stdlib)}`);
    }

    context.subscriptions.push(
        status,
        vscode.commands.registerCommand("mortise.checkFile", checkFileCommand),
        vscode.commands.registerCommand("mortise.openDoc", openDocCommand),
        vscode.commands.registerCommand("mortise.showReferences", showReferencesCommand),
        vscode.commands.registerCommand("mortise.showOutput", showOutputCommand),
        vscode.commands.registerCommand("mortise.copyMcpConfig", copyMcpConfigCommand),
        vscode.commands.registerCommand("mortise.checkWorkspace", checkWorkspaceCommand),
        vscode.commands.registerCommand("mortise.restartLsp", async () => { await restartLsp(); }),
        vscode.commands.registerCommand("mortise.statusMenu", statusMenuCommand),
    );

    /* ---- LSP 客户端（mortise.lsp.enabled，实验性：切换后需重载窗口） ----
     * 多根工作区：**每个文件夹一个 LSP 客户端**（各自 initialize 时只登记自己的 root，
     * 于是工作区索引/诊断/符号都按根隔离，不会互相覆盖）。单个根时行为与之前一致 */
    if (lspEnabled) {
        const lspClients = [];
        let featuresRegistered = false;
        let lspRouter = null;
        let featuresDisposable = null;
        const lspwiring = require("./lspwiring");
        const startLspClient = async (folder) => {
            const serverPath = path.join(context.extensionPath, "src", "lsp", "server.js");
            const client = new LspClient({ serverPath, cwd: folder?.uri.fsPath ?? context.extensionPath });
            client.on("error", (err) => output.appendLine(`[lsp] 启动失败：${err?.message ?? err}`));
            client.on("exit", (code, signal) => output.appendLine(`[lsp] 服务器退出（code=${code}${signal ? `, signal=${signal}` : ""}）`));
            if (setting(LSP_TRACE, false)) client.on("notification", (method) => output.appendLine(`[lsp] ← ${method}`));
            const found = locate();
            const cfg = config();
            try {
                await client.initialize({
                    processId: process.pid,
                    clientInfo: { name: "mortise-vscode", version: context.extension?.packageJSON?.version ?? "0.2.0" },
                    rootUri: folder?.uri.toString() ?? null,
                    workspaceFolders: folder ? [{ uri: folder.uri.toString(), name: folder.name }] : [],
                    capabilities: {
                        textDocument: {
                            synchronization: { dynamicRegistration: false, didSave: true },
                            publishDiagnostics: { relatedInformation: true },
                            hover: { contentFormat: ["markdown", "plaintext"] },
                            completion: { completionItem: { snippetSupport: false, documentationFormat: ["markdown", "plaintext"] } },
                            documentSymbol: { hierarchicalDocumentSymbolSupport: true },
                            rename: { prepareSupport: true },
                        },
                        workspace: { workspaceFolders: true },
                    },
                    initializationOptions: {
                        compilerPath: found?.path ?? "",
                        args: Array.isArray(cfg.get("compiler.args", [])) ? cfg.get("compiler.args", []) : [],
                        /* 标准库：显式传给 LSP，避免它只能从编译器路径猜 */
                        stdlibDir: resolveStdlib().dir ?? "",
                        formatting: {
                            lineWidth: cfg.get("formatting.lineWidth", 0),
                            alignCaseValues: cfg.get("formatting.alignCaseValues", false),
                        },
                        inlayHints: {
                            keywordNames: cfg.get("inlayHints.keywordNames", false),
                            parameterNames: cfg.get("inlayHints.parameterNames", false),
                            referenceCounts: cfg.get("inlayHints.referenceCounts", true),
                        },
                    },
                });
                lspClients.push(client);
                lspClient = lspClients[0] ?? client;
                output.appendLine(`[lsp] 客户端已启动（${folder ? folder.name : "无工作区"}：${serverPath}）`);
                if (!featuresRegistered) {
                    featuresRegistered = true;
                    /* 多根：用路由把 N 个客户端包成同一接口（单根时路由直通）；
                     * 等首批客户端都就绪再注册，避免中途重复注册 provider */
                    const router = lspwiring.createClientRouter({
                        clients: lspClients,
                        roots: lspClients.map((c) => c.cwd ?? ""),
                        log: (m) => output.appendLine(`[lsp] ${m}`),
                    });
                    lspRouter = router;
                    const features = registerLspFeatures({ vscode, client: router, output });
                    featuresDisposable = {
                        dispose() { for (const d of features.disposables) { try { d.dispose(); } catch { /* ignore */ } } },
                    };
                    context.subscriptions.push(featuresDisposable);
                } else if (lspRouter) {
                    /* 后续根陆续就绪：更新路由的客户端列表（同一个 router 对象，provider 不重注册） */
                    lspRouter.update(lspClients.slice(), lspClients.map((c) => c.cwd ?? ""));
                }
                if (runtime && runtime.state === state) {
                    runtime.lsp = lspRouter ?? lspClient;
                    runtime.lspClients = lspClients.slice();
                }
            } catch (err) {
                output.appendLine(`[lsp] initialize 失败：${err?.message ?? err}`);
                client.kill();
            }
        };
        const startAllLspClients = async () => {
            const foldersForLsp = vscode.workspace.workspaceFolders ?? [];
            if (foldersForLsp.length <= 1) {
                await startLspClient(foldersForLsp[0]);
            } else {
                await Promise.all(foldersForLsp.map((folder) => startLspClient(folder)));
            }
        };
        const stopAllLspClients = async () => {
            if (featuresDisposable) {
                try { featuresDisposable.dispose(); } catch { /* ignore */ }
                featuresDisposable = null;
            }
            featuresRegistered = false;
            lspRouter = null;
            const clients = lspClients.splice(0, lspClients.length);
            lspClient = null;
            if (runtime && runtime.state === state) { runtime.lsp = null; runtime.lspClients = []; }
            await Promise.all(clients.map((c) => {
                try { return c.shutdown({ timeoutMs: 1500 }); } catch { return Promise.resolve(-1); }
            }));
        };
        let starting = null;
        const startOrJoin = () => {
            if (!starting) {
                starting = startAllLspClients().finally(() => { starting = null; });
            }
            return starting;
        };
        void startOrJoin();
        /* 重启语言服务器：不需要重载窗口（先 dispose provider，再按当前工作区根重新拉起） */
        restartLsp = async () => {
            output.appendLine("[lsp] 正在重启语言服务器…");
            await stopAllLspClients();
            await startOrJoin();
            output.appendLine("[lsp] 语言服务器已重启");
        };
        context.subscriptions.push({
            dispose() { for (const c of lspClients) { try { void c.shutdown({ timeoutMs: 1500 }); } catch { /* ignore */ } } },
        });
    }

    if (!lspEnabled) {

    /* ---- 悬停 ---- */

    context.subscriptions.push(vscode.languages.registerHoverProvider(LANGUAGE, {
        provideHover(doc, position) {
            const hit = symbolAt(doc.getText(), doc.offsetAt(position));
            if (!hit) return null;
            const md = new vscode.MarkdownString(hoverMarkdown(hit.entry).value);
            md.supportThemeIcons = true;
            md.isTrusted = true;
            return new vscode.Hover(md, new vscode.Range(
                doc.positionAt(hit.start), doc.positionAt(hit.end)));
        },
    }));

    /* ---- 补全：关键字 + 上下文关键字 + 基础类型 ---- */

    function completionItem(vscode, entry, sortPrefix) {
        const kindName = KIND[entry.kind ?? "type"] ?? "Keyword";
        const item = new vscode.CompletionItem(entry.id, vscode.CompletionItemKind[kindName]);
        const width = entry.width ? `（${entry.width} 位）` : "";
        item.detail = `${entry.name}${width}　·　规范 ${entry.spec}`;
        const markdown = new vscode.MarkdownString([
            `$(${entry.icon}) **\`${entry.id}\`** —— ${entry.name}`,
            "",
            entry.doc,
            "",
            `规范 ${entry.spec}　·　[语言文档](${docLinkUri(entry.docs)})`,
        ].join("\n"));
        markdown.supportThemeIcons = true;
        markdown.isTrusted = true;
        item.documentation = markdown;
        item.sortText = `${sortPrefix}${entry.id}`;
        return item;
    }

    /* 工作区命名空间（`package X;` + `namespace/library namespace Y;` → `X.Y`）：import 补全用
     * 用 5 秒缓存，避免每次按键都扫全工作区（`findFiles` 上限 200 个文件） */
    let wsNsCache = { at: 0, list: [] };
    async function workspaceNamespacePaths() {
        if (Date.now() - wsNsCache.at < 5000) return wsNsCache.list;
        const out = [];
        try {
            const files = await vscode.workspace.findFiles("**/*.mortise", "**/{build,node_modules,dist,out,target}/**", 200);
            for (const file of files) {
                let text = "";
                try {
                    const bytes = await vscode.workspace.fs.readFile(file);
                    text = Buffer.from(bytes).toString("utf8");
                } catch {
                    continue;
                }
                const pkg = /^\s*package\s+([A-Za-z0-9_.]+)\s*;/m.exec(text);
                const ns = /^\s*(?:library\s+)?namespace\s+([A-Za-z0-9_]+)\s*;/m.exec(text);
                if (pkg && ns) out.push(`${pkg[1]}.${ns[1]}`);
            }
        } catch {
            /* 工作区不可用（单文件窗口等）：只用标准库表 */
        }
        const seen = new Set();
        wsNsCache = { at: Date.now(), list: out.filter((p) => !seen.has(p) && seen.add(p)) };
        return wsNsCache.list;
    }

    context.subscriptions.push(vscode.languages.registerCompletionItemProvider(LANGUAGE, {
        async provideCompletionItems(document, position) {
            /* `import <部分路径>` 语境：只补命名空间路径（不混入关键字/类型） */
            const lineText = document.lineAt(position.line).text.slice(0, position.character);
            const prefix = importPathPrefix(lineText);
            if (prefix !== null) {
                const candidates = [...STDLIB_NAMESPACES, ...(await workspaceNamespacePaths())];
                return filterNamespaces(candidates, prefix).map((path) => ({
                    label: path,
                    kind: vscode.CompletionItemKind.Module,
                    insertText: path,
                    detail: "import 命名空间路径",
                    sortText: `0_${path}`,
                }));
            }
            return [
                ...KEYWORDS.map((entry) => completionItem(vscode, entry, "1")),
                ...CONTEXTUAL_KEYWORDS.map((entry) => completionItem(vscode, entry, "1")),
                ...TYPES.map((entry) => completionItem(vscode, entry, "2")),
            ];
        },
    }));

    /* ---- 行内提示：形参名（默认关；从编译器 --symbols-json 取函数签名，缓存 2 秒） ---- */
    const paramHintCache = new Map();   /* uriString -> { text, functions } */
    let paramHintLastAt = 0;
    async function symbolsForParameterHints(doc) {
        const key = doc.uri.toString();
        const cached = paramHintCache.get(key);
        if (cached && cached.text === doc.getText()) return cached.functions;
        if (Date.now() - paramHintLastAt < 2000 && !cached) return [];
        paramHintLastAt = Date.now();
        const found = locate();
        if (!found) return [];
        const folder = vscode.workspace.getWorkspaceFolder(doc.uri);
        let result = null;
        try {
            result = await compiler.runSymbolsJson(found.path, doc.uri.fsPath, doc.getText(), {
                cwd: folder?.uri.fsPath,
            });
        } catch {
            return [];
        }
        const functions = [];
        for (const sym of result?.symbols ?? []) {
            if (!sym || !sym.name) continue;
            if (sym.kind !== "function" && sym.kind !== "method" && sym.kind !== "constructor") continue;
            const m = /\(([^)]*)\)/.exec(String(sym.detail ?? ""));
            if (!m || !m[1].trim()) continue;
            const params = m[1].split(",").map((seg) => {
                const words = String(seg).trim().split(/\s+/);
                return words[words.length - 1] || "";
            }).filter((n) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(n));
            if (params.length) functions.push({ name: sym.name, params });
        }
        paramHintCache.set(key, { text: doc.getText(), functions });
        return functions;
    }

    context.subscriptions.push(vscode.languages.registerInlayHintsProvider(LANGUAGE, {
        async provideInlayHints(document, range) {
            if (!setting(INLAY_PARAMS, false)) return [];
            if (!compilerEnabled()) return [];
            const functions = await symbolsForParameterHints(document);
            if (!functions.length) return [];
            const out = [];
            for (const h of parameterHints(document.getText(), functions)) {
                if (h.line < range.start.line || h.line > range.end.line) continue;
                out.push(new vscode.InlayHint(
                    new vscode.Position(h.line, h.character),
                    h.label,
                    vscode.InlayHintKind.Parameter,
                ));
            }
            return out;
        },
    }));

    /* ---- 行内提示：关键字中文名（默认关） ---- */

    context.subscriptions.push(vscode.languages.registerInlayHintsProvider(LANGUAGE, {
        provideInlayHints(doc, range) {
            if (!setting(INLAY_HINTS, false)) return [];
            const hints = [];
            for (let line = range.start.line; line <= range.end.line && line < doc.lineCount; line++) {
                for (const { kw, index } of keywordsInLine(doc.lineAt(line).text)) {
                    hints.push({
                        position: new vscode.Position(line, index + kw.id.length),
                        label: ` ${kw.name}`,
                        kind: vscode.InlayHintKind.Type,
                        paddingLeft: true,
                    });
                }
            }
            return hints;
        },
    }));
    }   /* end if (!lspEnabled) */
}

function deactivate() {
    const current = runtime;
    if (!current) return;
    for (const timer of current.state.timers.values()) clearTimeout(timer);
    current.state.timers.clear();
    for (const controller of current.state.controllers.values()) controller.abort();
    current.state.controllers.clear();
    current.state.runs.clear();
    if (current.workspaceCollection) { try { current.workspaceCollection.dispose(); } catch { /* ignore */ } }
    const clients = Array.isArray(current.lspClients) && current.lspClients.length ? current.lspClients : (current.lsp ? [current.lsp] : []);
    for (const c of clients) { try { void c.shutdown({ timeoutMs: 1500 }); } catch { /* ignore */ } }
    runtime = null;
}

module.exports = {
    activate,
    deactivate,
    keywordAt,
    symbolAt,
    keywordsInLine,
    hoverMarkdown,
    KEYWORDS,
    CONTEXTUAL_KEYWORDS,
    TYPES,
    lintText,
    SETTINGS,
    COMMANDS,
};
