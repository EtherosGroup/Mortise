# 演示：泛型跨库实例化 —— 现状与缺口

**一句话**：库会把「自己用过 / 导出声明里出现过」的泛型实例**特化成普通类**写进元数据，消费方按 mangle 名直接取用；
**库从没提过的实参**则无法使用 —— 这就是「泛型实例表」要解决的问题。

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
| `app_gap.mortise` | 消费方 B：用 `Holder<u64>` ⇒ **被拒绝**（缺口） |
| `proposed_instance_syntax.mor` | 补充声明 `instance Holder<u64>;` —— **第 527 轮已拍板采纳**，当前解析器仍不认识；文件保留作形态示意 |
| `run.sh` | 依次编译、dump 元数据、跑 A、跑 B、试提议语法 |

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

## 现状（都可复现）

| 事实 | 代码位置 |
| --- | --- |
| 写侧：实例被特化成普通类写进**普通类型表**（`cls`/`fld`/`mth`/`vtb`），名字按实参 mangle | 实例名规则见 `src/sema.c:1104-1125`（`mangle_inst_key`，注释要求与 `codegen.c` 的 `mangle_type_into` 逐字一致） |
| 读侧：先按 mangle 名找库内已预编译实例，找到就直接用 | `src/sema.c:2320-2327` |
| 找不到 ⇒ 报错并指路「改送源码 / 源码更新走 source-priority」 | `src/sema.c:2329-2334` |
| 实例集合 = 库自身用到的 ∪ **导出字段/签名里出现的**（后者实测：库内从不构造也会被特化） | 本演示 + 另一组探针 |
| 嵌套实例同样工作（`Pair<Holder<s32>, s32>` ⇒ `Pair$Holder$s32$s32`） | 探针 |
| 回归测试**已是正向断言**（编译+链接+运行） | `Makefile:265-278`（`test-lib`） |

## 缺口

实例空间**无界**（`Holder<s32>`、`Holder<u64>`、`Holder<应用自有类>`、`Holder<Pair<…>>`…），库端不可能"全部导出"。
能自动穷尽的只有**有限闭包**（已实现）。要覆盖"库没提过的实参"，只有两条路：

1. **显式补充声明**（`proposed_instance_syntax.mor` 的形态）：库作者主动把实例补进产出；
   实现上很轻 —— 强制特化 + 沿用现有 `cls` 记录，**不加新表、不升 ABI**。
2. **元数据携带泛型体**（源码/IR）：消费方按需实例化，任意实参可用；代价是元数据格式与消费方都要改，ABI 需升级。

**决议（第 527 轮）**：用户拍板**路线 1（显式补充声明 `instance X<Args>;`）**；路线 2 否决。
实现清单 待办 1b`（语法/校验/落点/测试/文档联动）。

## 注意

- 本目录**不在** `tests/**` 语料里，`make test` / `check-asan` / fuzz 的计数不受影响。
- `proposed_instance_syntax.mor` 用 `.mor` 扩展名且被 `run.sh` 以 `--check` 调用，只是为了让演示显示"当前被拒绝"。
