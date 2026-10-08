# 已知缺陷复现（**不属于 `make test`**）

第 6 轮独立对抗性复核发现 10 处缺陷，这里是复核者与本轮给出的最小复现，
用来在修好后直接转成回归用例。运行方式：`./build/mortisec --elf <文件> > /tmp/x.elf && chmod +x /tmp/x.elf && /tmp/x.elf`

状态：

- **已修**：S2（`sum(1..40)` 静默截断）、S3（裸数组字段 foreach）、S5（>8 catch 子句）、S9（CLI 误用静默退化）。
- **S1（严重）—— 已修（第 8 轮）**：调用方忽略**寄存器溢出**的实参。第 7 轮实现 SysV 修复后在 gcc 路径通过、
  但 `--elf` 路径 SIGILL；第 8 轮定位到**内置汇编器**的两个缺陷并用直通夹具（把 asm 文本直接交给
  `mc_elf_assemble` 与 GNU as 对比字节）验证：
  * `enc_mem` 未把 ModRM.reg 掩到 3 位 → `mov r8/r9…, [rbp+disp32]` 的 mod 被写成 11、位移丢失；
  * `push imm` 被当成寄存器 → 一律编成 `push rax`。
  修好这两处后 S1 修复在**两条路径**都通过，复现已转入 `make test`（`tests/codegen/args_spill_*.mortise`）。
- **S6/S7 —— 已修（第 9 轮）**：局部变量重复赋值不释放旧值、拥有类自赋值当移动；
  复现已转入 `make test`（`tests/codegen/own_local_reassign.mortise`、`own_self_assign.mortise`）。
- **S4 —— 已修（第 10 轮）**：`catch (...)` 不释放拥有类异常；复现已转入 `make test`
  （`tests/codegen/catch_all_owned.mortise`）。
- **S8 —— 已修（第 11 轮）**：经 `final T&` 调**可能修改接收者**的方法被拒（轻量过程间分析）；
  只读方法仍允许。复现已转入 `make test`（`tests/sema/final_ref_method_mutate.mortise`、
  `tests/codegen/final_ref_method_read.mortise`）。
- **S10（口径决策）**：`sptr(-1) < usize(5)` 保持 C 语义（false）—— 规范对混合有无符号比较未作规定，
  按 C 语义并**文档化 + 用例锁定**；若改按 Rust 语义拒绝 的说明。
