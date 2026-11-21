/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LSP 传输层：Content-Length 帧的编码与增量解析（纯 Node，无依赖）
 *
 * LSP 的 stdio 传输格式（规范 base protocol）：
 *   Content-Length: <字节数>\r\n
 *   [其它头]\r\n
 *   \r\n
 *   <JSON-RPC 消息体>
 *
 * 这里只做帧层，不解析 JSON-RPC 语义；字节数一律按 UTF-8 编码后的长度
 * 解析器允许 \r\n\r\n 与 \n\n 两种头结束符（编辑器实现偶有差异）
 */

"use strict";

/* 把一条 JSON-RPC 消息编码成 LSP 帧（Buffer） */
function encodeMessage(message) {
    const body = Buffer.from(JSON.stringify(message), "utf8");
    const header = Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, "ascii");
    return Buffer.concat([header, body]);
}

/* 在字节流里找帧头结束位置：优先 \r\n\r\n，其次 \n\n；返回 { at, skip } 或 null */
function findHeaderEnd(buf) {
    const crlf = buf.indexOf("\r\n\r\n");
    if (crlf >= 0) return { at: crlf, skip: 4 };
    const lf = buf.indexOf("\n\n");
    if (lf >= 0) return { at: lf, skip: 2 };
    return null;
}

/* 增量帧解析：stream 的数据进来后拼到内部缓冲，切出完整帧并回调 onMessage(parsedJson) */
function createMessageReader(stream, onMessage, onError) {
    let buf = Buffer.alloc(0);
    const emit = (body) => {
        let msg;
        try {
            msg = JSON.parse(body.toString("utf8"));
        } catch (err) {
            if (onError) onError(err);
            return;
        }
        onMessage(msg);
    };
    stream.on("data", (chunk) => {
        buf = Buffer.concat([buf, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk)]);
        for (;;) {
            const end = findHeaderEnd(buf);
            if (!end) return;
            const header = buf.slice(0, end.at).toString("ascii");
            const m = /Content-Length:\s*(\d+)/i.exec(header);
            if (!m) {
                /* 头里没有长度：丢弃这段头，避免死循环 */
                buf = buf.slice(end.at + end.skip);
                if (onError) onError(new Error(`missing Content-Length in header: ${header.slice(0, 80)}`));
                continue;
            }
            const length = Number(m[1]);
            const bodyStart = end.at + end.skip;
            if (buf.length < bodyStart + length) return;   /* 消息体未到齐 */
            const body = buf.slice(bodyStart, bodyStart + length);
            buf = buf.slice(bodyStart + length);
            emit(body);
        }
    });
    return {
        /* 测试/嵌入用：把当前缓冲里的未完成帧暴露出来（不参与协议） */
        pending: () => buf.length,
    };
}

module.exports = { encodeMessage, createMessageReader };
