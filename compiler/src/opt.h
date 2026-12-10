/* SPDX-License-Identifier: Apache-2.0 */
/* opt.h — 汇编文本层的窥孔优化
 *
 * 输入是 codegen 产出的完整汇编文本（`.intel_syntax` 那一份），输出同语义文本。
 * 只在 `.text` 段内、以标签/未知指令切出的基本块上工作：
 *  - 复制传播：`mov A, X` 后紧跟只读 A 的指令时把 X 代进去，A 因此死掉则删掉 `mov`
 *  - 存储→装载转发：`mov [M], A` 后紧跟 `mov B, [M]` 时直接用 A
 *  - push/pop 折叠：`push R ... pop R` 且中间不读不写 R、不动 rsp 时删除这一对
 *  - 死定义删除：mov/lea 写入的寄存器在块内被完整覆盖前没有读
 *  - `jmp` 到下一条标签、无条件转移后的不可达指令
 * 每条规则都保持指令序列语义；不跨基本块搬动指令，不动标签、指令指针与 r14
 */
#ifndef MORTISE_OPT_H
#define MORTISE_OPT_H

/* 对整份汇编文本做一次窥孔优化；返回新分配的文本（调用方 free）
 * 任何无法识别的行原样保留；无法安全优化时返回 src 的副本 */
char *mc_opt_apply(const char *src);

#endif
