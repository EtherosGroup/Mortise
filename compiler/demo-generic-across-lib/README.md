# 演示：泛型跨库实例化 —— 有限闭包与显式补充

**一句话**：库会把「自己用过 / 导出声明里出现过」的泛型实例**特化成普通类**写进元数据，消费方按 mangle 名直接取用；
**库从没提过的实参**不可用 —— 库作者用 `instance X<Args>;` 主动补充（规范 §9.3）。

## 运行

```sh
cd compiler && make            # 先有 build/mortisec
cd demo-generic-across-lib && ./run.sh          # 保留临时产物，便于看 .o
cd demo-generic-across-lib && ./run.sh --clean  # 跑完清理
```

## 文件

| 文件 | 作用 |
| --- | --- |
| `lib_holder.mortise` | 库单元（`library namespace lholder;`），导出泛型类 `Holder<T>`，**库内只用 `Holder<s32>`** |
| `app_ok.mortise` | 消费方 A：用 `Holder<s32>` ⇒ **成功**（exit 5） |
| `app_gap.mortise` | 消费方 B：用 `Holder<u64>` ⇒ **被拒绝**（库没有该实例） |
| `instance_syntax.mor` | 库单元：用 `instance Holder<u64>;` 显式补充实例（规范 §9.3） |
| `app_inst.mortise` | 消费方 C：只用 `instance_syntax.mor` 编出的库对象用 `Holder<u64>` ⇒ **成功**（exit 10） |
| `run.sh` | 依次编译、dump 元数据、跑 A、跑 B、跑 C |

## 实际输出（节选）

元数据里出现的实例（`readelf -p .mortise lib_holder.o`）：

```
Holder$drop   Holder$s32   Holder$s32$drop   Holder$s32$VT   Holder$s32_ctor   Holder$VT
```

应用 B 的错误（两条：声明处 + `new` 处）：

```
sema error: line 9 col 4: cannot instantiate generic class 'Holder' from library metadata:
  the library was compiled without this instantiation, and its type parameters are not recorded;
  compile the library source instead (pass the .mor as an input, or make the source newer than
  the installed .lib so source priority applies)
```

`instance_syntax.mor` 的元数据（`readelf -p .mortise instance_syntax.o`）—— `Holder$u64` 由 `instance` 声明带出：

```
Holder$drop  Holder$s32  Holder$s32$drop  Holder$s32$VT  Holder$s32_ctor
Holder$u64  Holder$u64$drop  Holder$u64$VT  Holder$u64_ctor  Holder$VT
```

应用 C 运行 **exit 10**（`Holder<u64>` 值为 2^32 + 10）。

## 现状（都可复现）

| 事实 | 代码位置 |
| --- | --- |
| 写侧：实例被特化成普通类写进**普通类型表**（`cls`/`fld`/`mth`/`vtb`），名字按实参 mangle | 实例名规则见 `src/sema.c` 的 `mangle_inst_key`，与 `codegen.c` 的 `mangle_ident_into` 逐字一致 |
| 读侧：先按 mangle 名找库内已预编译实例，找到就直接用 | `src/sema.c` 的 `resolve_type` 泛型分支 |
| 找不到 ⇒ 报错并指路「改送源码 / 源码更新走 source-priority」 | 同上 |
| 实例集合 = 库自身用到的 ∪ **导出字段/签名里出现的** ∪ **`instance` 显式声明的** | `codegen.c` 的 `specialize_generics` / `scan_type`；`sema.c` 的 `check_top`（`MCN_INSTANCE_DECL`） |
| 嵌套实例同样工作（`Pair<Holder<s32>, s32>` ⇒ `Pair$Holder$s32$s32`；`instance` 的嵌套实参也会被递归特化） | 本演示 + `tests/lib/lib_instforce.mortise` |
| 回归测试**已是正向断言**（编译+链接+运行） | `Makefile` 的 `test-lib` |

## 边界

- 显式补充声明**只在库单元**合法（`library namespace`，或无 `main` 的推断库）；普通可执行单元里报
  `'instance' declarations are only valid in library units ('library namespace')`。
- 目标必须是泛型类：非泛型类报 `'Plain' is not a generic class`；缺实参 / 多实参 / 未知类型 / 上界不满足沿用既有泛型诊断。
- 重复声明同一实例是幂等的。
- `instance` 只补充「库预编译哪些实例」，不改变语言其它语义，也不升元数据 ABI。

## 注意

- 本目录**不在** `tests/**` 语料里，`make test` / `check-asan` / fuzz 的计数不受影响。
- `instance_syntax.mor` 用 `.mor` 扩展名，与 `.mortise` 按同一规则编译（扩展名不参与判定）。
