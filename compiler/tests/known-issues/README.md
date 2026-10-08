# 复核缺陷复现（历史记录）

这里原本保存第 6 轮独立对抗性复核的 10 处缺陷最小复现。**全部已处理**：

| 编号 | 状态 |
| --- | --- |
| S1 调用方忽略寄存器溢出实参 | 已修（特性 154；根因是内置汇编器两处静默错码，特性 153）→ `tests/codegen/args_spill_*` |
| S2 实参 >32 静默截断 | 已修（特性 149）→ `tests/sema/too_many_args` |
| S3 `foreach` 裸数组字段 0 次 | 已修（特性 148）→ `tests/codegen/bare_array_field_foreach` |
| S4 `catch (...)` 泄漏拥有类异常 | 已修（特性 157）→ `tests/codegen/catch_all_owned` |
| S5 >8 catch 子句被丢弃 | 已修（特性 149/151）→ `tests/sema/too_many_catches`、`tests/codegen/catch_many_clauses` |
| S6 局部变量重赋值不释放旧值 | 已修（特性 155）→ `tests/codegen/own_local_reassign` |
| S7 拥有类自赋值丢 dtor + 泄漏 | 已修（特性 156）→ `tests/codegen/own_self_assign` |
| S8 经 `final T&` 调方法仍可改 | 已修（特性 158）→ `tests/sema/final_ref_method_mutate`、`tests/codegen/final_ref_method_read` |
| S9 CLI 误用静默退化 | 已修（特性 150）→ `make test-cli` |
| S10 混合有无符号比较口径 | 按 **C 语义**保留 + 决策锁定（特性 159）→ `tests/codegen/mixed_sign_cmp_csem` |

另有本轮自查发现的两处（均已修）：`catch` 同名隔离临时表越界（`make check-asan` 抓到，特性 152）、
内置汇编器 `enc_mem` 未掩 ModRM.reg 与 `push imm`（`make test-asm` 抓到，特性 153）。

复现文件已全部转入 `make test`，本目录只留这份记录。
