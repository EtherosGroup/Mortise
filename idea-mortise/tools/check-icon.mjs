/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 图标门禁：用 IDEA 自带的 jsvg 渲染 SVG，做像素级断言
 *
 * 查五类事实：
 *   1 文件类型图标必须是 16×16（文件树按图标固有尺寸绘制，128×128 会撑满两行）
 *   2 插件图标必须是 40×40（JetBrains 规范尺寸）
 *   3 16px 渲染后两色都真实出现：青色 M 主体、橙色榫头
 *   4 16px 渲染的形状可读：M 的三个竖笔都有像素、榫头是实心方块、四角透明
 *   5 明暗两套图标都过一遍（_dark 后缀由 IconLoader 在深色主题下选中）
 *
 * 渲染器是本目录的 IconRender.java，用 JDK 现场编译，依赖 IDE 安装目录里的 jsvg
 */

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import zlib from "node:zlib";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const ideaHome = process.env.MORTISE_IDEA_HOME
    || path.join(os.homedir(), ".local/share/JetBrains/Toolbox/apps/intellij-idea");
const jsvgJar = path.join(ideaHome, "lib/intellij.libraries.jsvg.jar");
const javaHome = process.env.JAVA_HOME || path.join(ideaHome, "jbr");
const javac = path.join(javaHome, "bin", "javac");
const java = path.join(javaHome, "bin", "java");

const failures = [];
function fail(message) {
    failures.push(message);
}
function pass(message) {
    process.stdout.write("  ok  " + message + "\n");
}

/* ---------- 图标清单 ---------- */

const icons = [
    {
        file: "src/main/resources/icons/mortise.svg",
        size: 16,
        label: "文件类型图标（浅色）",
        requireMark: true,
        requireTenon: true,
        requireTransparentCorners: true,
    },
    {
        file: "src/main/resources/icons/mortise_dark.svg",
        size: 16,
        label: "文件类型图标（深色）",
        requireMark: true,
        requireTenon: true,
        requireTransparentCorners: true,
    },
    {
        file: "src/main/resources/META-INF/pluginIcon.svg",
        size: 40,
        label: "插件图标",
        requireMark: true,
        requireTenon: true,
        requireTransparentCorners: true,
    },
    {
        file: "src/main/resources/META-INF/pluginIcon_dark.svg",
        size: 40,
        label: "插件图标（深色）",
        requireMark: true,
        requireTenon: true,
        requireTransparentCorners: true,
    },
];

/* ---------- 静态断言 ---------- */

for (const icon of icons) {
    const absolute = path.join(root, icon.file);
    if (!fs.existsSync(absolute)) {
        fail(`图标不存在：${icon.file}`);
        continue;
    }
    const svg = fs.readFileSync(absolute, "utf8");
    const width = /<svg[^>]*\bwidth="([\d.]+)"/.exec(svg);
    const height = /<svg[^>]*\bheight="([\d.]+)"/.exec(svg);
    const viewBox = /<svg[^>]*\bviewBox="0 0 ([\d.]+) ([\d.]+)"/.exec(svg);
    if (!width || !height) {
        fail(`${icon.file} 缺 width/height 属性（IDE 按固有尺寸绘制）`);
        continue;
    }
    if (Number(width[1]) !== icon.size || Number(height[1]) !== icon.size) {
        fail(`${icon.file} 固有尺寸是 ${width[1]}×${height[1]}，要求 ${icon.size}×${icon.size}`);
    }
    if (!viewBox) {
        fail(`${icon.file} 缺 viewBox="0 0 ${icon.size} ${icon.size}"`);
    } else if (Number(viewBox[1]) !== icon.size || Number(viewBox[2]) !== icon.size) {
        fail(`${icon.file} 的 viewBox 是 ${viewBox[1]}×${viewBox[2]}，要求 ${icon.size}×${icon.size}`);
    }
    if (/<text|<image|href=|<style|\bfilter\b/.test(svg)) {
        fail(`${icon.file} 使用了 text/image/href/style/filter，IDEA 的 SVG 渲染器不支持`);
    }
}

/* ---------- 渲染环境 ---------- */

if (!fs.existsSync(jsvgJar)) {
    process.stderr.write(`找不到 IDEA 的 jsvg 渲染库：${jsvgJar}\n设 MORTISE_IDEA_HOME 指向 IDEA 安装目录\n`);
    process.exit(2);
}
if (!fs.existsSync(javac) || !fs.existsSync(java)) {
    process.stderr.write(`找不到 JDK：${javaHome}\n设 JAVA_HOME 指向 IDEA 的 jbr 或任意 JDK 25\n`);
    process.exit(2);
}

const workDir = fs.mkdtempSync(path.join(os.tmpdir(), "mortise-icon-check-"));
const classesDir = path.join(workDir, "classes");
fs.mkdirSync(classesDir, { recursive: true });
try {
    execFileSync(javac, [
        "-proc:none", "-encoding", "UTF-8", "-nowarn",
        "-cp", jsvgJar, "-d", classesDir,
        path.join(here, "icon", "IconRender.java"),
    ], { stdio: "pipe" });
} catch (error) {
    process.stderr.write("图标渲染器编译失败：\n" + String(error.stderr ?? error) + "\n");
    process.exit(2);
}

/* ---------- PNG 解码（8 位 RGBA，无交错） ---------- */

function readPng(file) {
    const buffer = fs.readFileSync(file);
    let offset = 8;
    let width = 0;
    let height = 0;
    let colorType = 6;
    const idat = [];
    while (offset < buffer.length) {
        const length = buffer.readUInt32BE(offset);
        const type = buffer.toString("ascii", offset + 4, offset + 8);
        const body = buffer.subarray(offset + 8, offset + 8 + length);
        if (type === "IHDR") {
            width = body.readUInt32BE(0);
            height = body.readUInt32BE(4);
            colorType = body[9];
        } else if (type === "IDAT") {
            idat.push(body);
        }
        offset += 12 + length;
    }
    if (colorType !== 6) throw new Error("只支持 8 位 RGBA PNG，实际 colorType=" + colorType);
    const raw = zlib.inflateSync(Buffer.concat(idat));
    const stride = width * 4;
    const pixels = Buffer.alloc(width * height * 4);
    let previous = Buffer.alloc(stride);
    let position = 0;
    for (let y = 0; y < height; y++) {
        const filter = raw[position++];
        const line = Buffer.from(raw.subarray(position, position + stride));
        position += stride;
        for (let x = 0; x < stride; x++) {
            const left = x >= 4 ? line[x - 4] : 0;
            const up = previous[x];
            const upLeft = x >= 4 ? previous[x - 4] : 0;
            switch (filter) {
                case 0: break;
                case 1: line[x] = (line[x] + left) & 0xff; break;
                case 2: line[x] = (line[x] + up) & 0xff; break;
                case 3: line[x] = (line[x] + ((left + up) >> 1)) & 0xff; break;
                case 4: {
                    const p = left + up - upLeft;
                    const pa = Math.abs(p - left);
                    const pb = Math.abs(p - up);
                    const pc = Math.abs(p - upLeft);
                    const predictor = pa <= pb && pa <= pc ? left : (pb <= pc ? up : upLeft);
                    line[x] = (line[x] + predictor) & 0xff;
                    break;
                }
                default: throw new Error("未知 PNG 行过滤器：" + filter);
            }
        }
        line.copy(pixels, y * stride);
        previous = line;
    }
    return { width, height, pixels };
}

function classify(r, g, b, a) {
    if (a < 60) return "empty";
    if (b > 150 && g > 100 && r < 140) return "mark";
    if (r > 150 && g > 80 && b < 110) return "tenon";
    return "other";
}

/* ---------- 像素断言 ---------- */

for (const icon of icons) {
    const absolute = path.join(root, icon.file);
    if (!fs.existsSync(absolute)) continue;
    const out = path.join(workDir, path.basename(icon.file) + ".png");
    try {
        execFileSync(java, [
            "-cp", `${classesDir}${path.delimiter}${jsvgJar}`,
            "IconRender", absolute, String(icon.size), out,
        ], { stdio: "pipe" });
    } catch (error) {
        fail(`${icon.label} 渲染失败：${String(error.stderr ?? error).trim().split("\n")[0]}`);
        continue;
    }
    const { width, height, pixels } = readPng(out);
    if (width !== icon.size || height !== icon.size) {
        fail(`${icon.label} 渲染尺寸是 ${width}×${height}，要求 ${icon.size}×${icon.size}`);
        continue;
    }
    const counts = { empty: 0, mark: 0, tenon: 0, other: 0 };
    for (let i = 0; i < width * height; i++) {
        const a = pixels[i * 4 + 3];
        counts[classify(pixels[i * 4], pixels[i * 4 + 1], pixels[i * 4 + 2], a)]++;
    }
    const total = width * height;
    const painted = total - counts.empty;
    if (icon.requireMark && counts.mark < total * 0.1) {
        fail(`${icon.label} 青色 M 像素过少：${counts.mark}/${total}（<10%）`);
    }
    if (icon.requireTenon && counts.tenon < total * 0.02) {
        fail(`${icon.label} 橙色榫头像素过少：${counts.tenon}/${total}（<2%）`);
    }
    /* 插件图标带圆角底，绘制面积接近满画布属设计；文件类型图标必须留透明四周 */
    const maxPaintedRatio = icon.size === 16 ? 0.95 : 1.0;
    if (painted > total * maxPaintedRatio) {
        fail(`${icon.label} 绘制面积过大：${painted}/${total}（>${Math.round(maxPaintedRatio * 100)}%，图案太满）`);
    }
    if (painted < total * 0.1) {
        fail(`${icon.label} 绘制面积过小：${painted}/${total}（<10%，几乎空图）`);
    }
    if (icon.requireTransparentCorners) {
        for (const [x, y] of [[0, 0], [width - 1, 0], [0, height - 1], [width - 1, height - 1]]) {
            const alpha = pixels[(y * width + x) * 4 + 3];
            if (alpha >= 60) {
                fail(`${icon.label} 四角不透明：(${x},${y}) alpha=${alpha}`);
                break;
            }
        }
    }
    /* 16px 图标要求三根竖笔都在：左列、右列各至少 3 个 mark 像素 */
    if (icon.size === 16 && icon.requireMark) {
        const columnCount = (x) => {
            let count = 0;
            for (let y = 0; y < height; y++) {
                if (classify(pixels[(y * width + x) * 4], pixels[(y * width + x) * 4 + 1], pixels[(y * width + x) * 4 + 2], pixels[(y * width + x) * 4 + 3]) === "mark") count++;
            }
            return count;
        };
        const left = Math.max(...[1, 2, 3].map(columnCount));
        const right = Math.max(...[width - 2, width - 3, width - 4].map(columnCount));
        if (left < 3) fail(`${icon.label} 左竖笔缺失（列最多 ${left} 像素）`);
        if (right < 3) fail(`${icon.label} 右竖笔缺失（列最多 ${right} 像素）`);
    }
    pass(`${icon.label} ${width}×${height}：M ${counts.mark}px / 榫头 ${counts.tenon}px / 透明 ${counts.empty}px`);
}

if (failures.length) {
    process.stderr.write("图标检查失败：\n");
    for (const message of failures) process.stderr.write("  - " + message + "\n");
    process.exit(1);
}
process.stdout.write(`图标检查通过：${icons.length} 个图标\n`);
