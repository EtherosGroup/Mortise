/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 最小 LSP 客户端（stdio + Content-Length 帧），零依赖、不依赖 vscode
 *
 * 用途：给 VS Code 扩展（后续轮次）和 headless 自检提供与 src/lsp/server.js 通信的能力
 * 只实现客户端需要的最小协议面：initialize / initialized / didOpen / didChange / didClose /
 * 任意 request/notify、publishDiagnostics 等通知事件、shutdown / exit
 *
 * 设计：纯 Node（EventEmitter + child_process），vscode 相关适配不放在这里，便于
 * tools/check-lspclient.mjs 在无 VS Code 环境里跑真实端到端
 */

const { spawn } = require("node:child_process");
const { EventEmitter } = require("node:events");

const HEADER_END = Buffer.from("\r\n\r\n", "ascii");

/* 编码一条 LSP 消息（Content-Length 头 + JSON 体） */
function encodeMessage(message) {
    const body = Buffer.from(JSON.stringify(message), "utf8");
    return Buffer.concat([Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, "ascii"), body]);
}

/* 增量帧解析器：push(chunk) → 返回本次解析出的消息数组（跨 chunk 的半包留在内部） */
class MessageParser {
    constructor() { this.buffer = Buffer.alloc(0); }
    push(chunk) {
        this.buffer = Buffer.concat([this.buffer, chunk]);
        const out = [];
        for (;;) {
            const headerEnd = this.buffer.indexOf(HEADER_END);
            if (headerEnd < 0) break;
            const header = this.buffer.slice(0, headerEnd).toString("ascii");
            const m = /content-length:\s*(\d+)/i.exec(header);
            if (!m) {
                /* 头非法：丢掉这段头，避免死循环 */
                this.buffer = this.buffer.slice(headerEnd + HEADER_END.length);
                continue;
            }
            const length = Number(m[1]);
            const bodyStart = headerEnd + HEADER_END.length;
            if (this.buffer.length < bodyStart + length) break;
            const body = this.buffer.slice(bodyStart, bodyStart + length).toString("utf8");
            this.buffer = this.buffer.slice(bodyStart + length);
            try {
                out.push(JSON.parse(body));
            } catch (err) {
                /* 非法 JSON 交给调用方通过 onError 报；这里跳过该帧 */
                out.push({ __parseError: String(err?.message ?? err) });
            }
        }
        return out;
    }
}

class LspClient extends EventEmitter {
    /**
     * @param {object} opts
     * @param {string} opts.serverPath  LSP 服务器入口（node 脚本）
     * @param {string[]} [opts.serverArgs]
     * @param {string} [opts.cwd]
     * @param {object} [opts.env]
     * @param {string} [opts.nodePath]  默认 process.execPath
     * @param {number} [opts.requestTimeoutMs] 默认 20000
     */
    constructor(opts = {}) {
        super();
        if (!opts.serverPath) throw new Error("LspClient: 缺少 serverPath");
        this.serverPath = opts.serverPath;
        this.serverArgs = Array.isArray(opts.serverArgs) ? opts.serverArgs.map(String) : [];
        this.cwd = opts.cwd || process.cwd();
        this.env = opts.env || process.env;
        this.nodePath = opts.nodePath || process.execPath;
        this.requestTimeoutMs = Number(opts.requestTimeoutMs) > 0 ? Number(opts.requestTimeoutMs) : 20000;
        this.child = null;
        this.parser = new MessageParser();
        this.nextId = 1;
        this.pending = new Map();
        this.exited = false;
        this.exitCode = null;
        this.stderr = "";
        this._started = false;
    }

    start() {
        if (this._started) return this;
        this._started = true;
        this.child = spawn(this.nodePath, [this.serverPath, ...this.serverArgs], {
            cwd: this.cwd,
            env: this.env,
            stdio: ["pipe", "pipe", "pipe"],
        });
        this.child.stdout.on("data", (chunk) => {
            for (const msg of this.parser.push(chunk)) this._handleMessage(msg);
        });
        this.child.stderr.on("data", (chunk) => { this.stderr += chunk.toString("utf8"); });
        this.child.on("error", (err) => this.emit("error", err));
        this.child.on("exit", (code, signal) => {
            this.exited = true;
            this.exitCode = code;
            for (const p of this.pending.values()) {
                clearTimeout(p.timer);
                p.reject(new Error(`LSP 服务器已退出（code=${code}${signal ? `, signal=${signal}` : ""}）`));
            }
            this.pending.clear();
            this.emit("exit", code, signal);
        });
        return this;
    }

    get started() { return this._started; }

    _write(message) {
        if (!this.child || !this.child.stdin.writable) throw new Error("LSP 连接未建立");
        this.child.stdin.write(encodeMessage(message));
    }

    _handleMessage(msg) {
        if (!msg || typeof msg !== "object") return;
        if (msg.__parseError) { this.emit("protocolError", msg.__parseError); return; }
        if (msg.id !== undefined && msg.id !== null && (msg.result !== undefined || msg.error !== undefined)) {
            const p = this.pending.get(msg.id);
            if (!p) return;
            this.pending.delete(msg.id);
            clearTimeout(p.timer);
            if (msg.error) p.reject(Object.assign(new Error(msg.error.message || "LSP 请求失败"), { code: msg.error.code, data: msg.error.data }));
            else p.resolve(msg.result);
            return;
        }
        if (typeof msg.method === "string") this.emit("notification", msg.method, msg.params);
    }

    request(method, params, { timeoutMs } = {}) {
        this.start();
        const id = this.nextId++;
        const tmo = Number(timeoutMs) > 0 ? Number(timeoutMs) : this.requestTimeoutMs;
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                this.pending.delete(id);
                reject(new Error(`LSP 请求超时：${method}`));
            }, tmo);
            this.pending.set(id, { resolve, reject, timer });
            try {
                this._write({ jsonrpc: "2.0", id, method, params });
            } catch (err) {
                this.pending.delete(id);
                clearTimeout(timer);
                reject(err);
            }
        });
    }

    notify(method, params) {
        this.start();
        this._write({ jsonrpc: "2.0", method, params });
    }

    /* initialize 握手（成功后发送 initialized 通知），返回服务器 capabilities 等原始结果 */
    async initialize(params = {}) {
        const result = await this.request("initialize", params);
        this.serverCapabilities = result?.capabilities ?? {};
        this.serverInfo = result?.serverInfo ?? null;
        this.notify("initialized", {});
        return result;
    }

    /* 优雅关闭：shutdown 请求 → exit 通知 → 等待进程退出（超时则 kill） */
    async shutdown({ timeoutMs = 5000 } = {}) {
        if (!this._started || this.exited) return this.exitCode;
        try { await this.request("shutdown", null, { timeoutMs }); } catch { /* 服务器可能已退出 */ }
        try { this.notify("exit", null); } catch { /* ignore */ }
        await new Promise((resolve) => {
            if (this.exited) return resolve();
            const timer = setTimeout(() => {
                try { this.child.kill("SIGKILL"); } catch { /* ignore */ }
                resolve();
            }, timeoutMs);
            this.once("exit", () => { clearTimeout(timer); resolve(); });
        });
        return this.exitCode;
    }

    /* 强制结束（测试清理用） */
    kill() {
        if (this.child && !this.exited) {
            try { this.child.kill("SIGKILL"); } catch { /* ignore */ }
        }
    }

    /* 把文件路径转 file:// URI（POSIX；Windows 盘符也做基本处理） */
    static pathToUri(path) {
        const p = String(path ?? "").replace(/\\/g, "/");
        if (/^[A-Za-z]:\//.test(p)) return `file:///${p}`;
        return `file://${p.startsWith("/") ? "" : "/"}${p}`;
    }
}

module.exports = { LspClient, MessageParser, encodeMessage, HEADER_END };
