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

## 新发现（2026-10-08，写演示程序时发现；**未修**）

`temp_field_nav.mortise`：**临时拥有对象的数组/类字段不能直接导航** ——
`tb.get().buf[0]`（以及 `f().obj.x`）里，临时对象在成员读取后立即被销毁，它的数组缓冲/子对象随之释放，
后续下标/嵌套访问读到**已释放内存**：实测返回 239（应为 7）。

- **规避写法**（已验证正确）：先绑定到变量 —— `Res r = tb.get(); r.buf[0];` → 7 ✓
- 修法方向（本轮试过并回退，勿重复）：把「成员读取产生的临时对象」改为**语句结束统一释放**（`cg_pendtemp`
  队列 + `gen_stmt` 包装）在本轮实现后 `f().buf[0]` 正确，但三个既有临时对象用例在 10 万轮 OOM
  （队列在某条路径上漏释放），故回退；也可改为**编译期拒绝**该写法（要求先绑定），本轮定位到
  判据应加在「成员读取的对象是临时量」处，但探针走的成员分支与预期不同（调试显示 `objkind` = `MCN_THIS`），
  需要再定位一次。
