#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selfhost-check-diff.py —— --check / --diagnostics-json / --warnings / --warnings-as-errors / --refs-json 逐字节对拍

用法:
  cd compiler
  python3 tests/tools/selfhost-check-diff.py --record
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --diagnostics-json
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --warnings
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --warnings-as-errors
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --refs-json
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema --refs-json --refs-doc-only

选项:
  --record             录制 oracle 输出到 --outdir
  --check              运行自举语义检查原型并与 oracle 比对
  --impl PATH          自举语义检查原型可执行文件（--check 必填）
  --compiler PATH      oracle 编译器（默认 compiler/build/mortisec）
  --outdir DIR         oracle 输出目录（默认 /tmp/selfhost-sema-oracle）
  --oracle DIR         --check 时改读已录制的输出（与 --outdir 同根）
  --diagnostics-json   oracle 与 impl 都使用 --diagnostics-json
  --warnings           oracle 与 impl 都使用 --warnings（oracle 加 --check）
  --warnings-as-errors oracle 与 impl 都使用 --warnings-as-errors（oracle 加 --check；隐含 --warnings）
  --refs-json          oracle 与 impl 都使用 --refs-json（不跑 --check；允许带错误输出已解析部分）
  --refs-doc-only      --refs-json 只导出第一个输入文件的引用（隐含 --refs-json）
  --only GROUPS        逗号分隔的组名 sema / codegen / multi / lib / stdlib
  --limit N            每组最多 N 个文件
  --list-skip          列出子集外文件与原因
  --verbose            逐文件打印结果

对照口径:
  oracle = <compiler> --check <file>（或 --diagnostics-json / --warnings / --warnings-as-errors /
           --refs-json [--refs-doc-only]）
  impl   = <impl> <file>（或 <impl> --diagnostics-json / --warnings / --warnings-as-errors /
           --refs-json [--refs-doc-only]）
  对照项 = stdout 字节 + stderr 字节 + 退出码，三项全同才算通过
  工作目录 = compiler 目录；文件参数为 tests/... 相对路径，与 .sema 期望里的路径一致
  语料:
    sema     tests/sema/*.mortise（每个夹具配套 .sema 期望）
    codegen  tests/codegen/*.mortise（正例，--check 无诊断）
    lib      tests/lib/*.mortise（78 个：31 个 app_* 消费侧、6 个 consume_*、41 个库单元，
             其中 10 个库单元与 31 个消费侧用例带 --lib）
    multi    tests/multi/*.files（多输入单元）
    stdlib   tests/stdlib/*.files（标准库多输入单元）
  覆盖子集：
    sema     SEMA_COVERED 列出的 354 个夹具（四类诊断 30、无诊断 17、阶段 A 解析/词法错误 21、
             注解声明与泛型要求 5、成员解析 15、注解使用点 18、类型相容与实参 65、
             接口实现与覆写 36、实例化约束 1、copy 析构 1、移动/借用/未初始化 47、
             泛型实参与声明要求 31、命名空间/库/导入 9、copy 析构 construct 5、
             构造器与 super 5、final 字段与只读引用 9、枚举构造器 1、
             栈数组与临时数组 7、动态线程参数 5、iteration 契约 5、继承与接口环 4、
             枚举 3、控制流 4、临时对象字段悬空 3、其余零散 7）
    codegen  全部 466 个正例
  SKIP：显式清单（当前为空）与自动归类（四类诊断之外）
  其余 sema 夹具由首条 .sema 诊断自动归类为子集外，原因见 --list-skip
  覆盖子集内 100% 一致才算通过；子集外不运行 impl，只计入跳过数
  lib 组的库对象由本脚本用 oracle 编译器构建到 build/selfhost-libobjs，
  文件名取 .mortise 的 path 行（依赖查找按规范路径命中同目录文件）
  录制模式对每个输入跑两遍 oracle，两遍不一致按环境错误处理
  sema 组在 --record 与实时 oracle 的 --check 模式下校验 .sema 期望与 oracle 输出一致
  首个差异按行号、行内列与字节偏移报告，附差异两侧的字节窗口

验收:
  cd compiler && ../compiler/build/mortisec --elf --stdlib ../stdlib/mortise selfhost/sema.mortise -o build/selfhost-sema
  python3 tests/tools/selfhost-check-diff.py --check --impl build/selfhost-sema

退出码:
  0 覆盖子集内全部通过
  1 存在差异
  2 用法或环境错误
"""

import argparse
import json
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

COMPILER = Path(__file__).resolve().parents[2]

GROUPS = [
    ("sema", "tests/sema"),
    ("codegen", "tests/codegen"),
    ("multi", "tests/multi"),
    ("lib", "tests/lib"),
    ("stdlib", "tests/stdlib"),
]

# 库对象构建：每个库源码 -> 它构建时直接给的库（依赖闭包按顺序构建）
LIB_DEPS = {
    "lib_math": [],
    "lib_enum": [],
    "lib_dep_base": [],
    "lib_dep_user": ["lib_dep_base"],
    "lib_derived_base": [],
    "lib_derived_kid": ["lib_derived_base"],
    "lib_genarr": [],
    "lib_generic_class": [],
    "lib_generic_ident": [],
    "lib_genmeta": [],
    "lib_genmeta2": [],
    "lib_instforce": [],
    "lib_xname": [],
    "lib_xparent_base": [],
    "lib_xparent_kid": ["lib_xparent_base"],
    "lib_xiface": [],
    "lib_ximpl": ["lib_xiface"],
    "lib_gennest_b": [],
    "lib_gennest_a": ["lib_gennest_b"],
    "lib_iface_parent": [],
    "lib_iface_child": ["lib_iface_parent"],
    "lib_iface_impl": ["lib_iface_child"],
    "lib_samename_a": [],
    "lib_samename_b": [],
    "lib_amb_base": [],
    "lib_amb_mid": ["lib_amb_base"],
    "lib_amb_kid": ["lib_amb_mid"],
    "lib_multi_conv": [],
    "lib_genchain_a": [],
    "lib_genchain_b": ["lib_genchain_a"],
    "lib_varargs": [],
    "lib_return_array": [],
    "lib_sem_boundaries": [],
    "lib_cross_forms": [],
    "lib_cross_forms2": [],
    "lib_iface_enum": [],
    "lib_synthctor": [],
    "lib_ovl_base": [],
    "lib_ovl_iface": [],
    "lib_ovl_meth": [],
}

# 用例 -> 命令行直接给的库（其余由 .mortise 的 dep 行传递加载）
LIB_CASE_LIBS = {
    "app_amb": ["lib_amb_kid"],
    "app_cross_forms": ["lib_cross_forms"],
    "app_cross_forms2": ["lib_cross_forms2"],
    "app_extend_external": ["lib_math"],
    "app_genarr": ["lib_genarr"],
    "app_genchain": ["lib_genchain_b"],
    "app_generic_class": ["lib_generic_class"],
    "app_generic_ident": ["lib_generic_ident"],
    "app_genmeta": ["lib_genmeta"],
    "app_genmeta2": ["lib_genmeta2"],
    "app_gennest": ["lib_gennest_a"],
    "app_iface": ["lib_iface_impl"],
    "app_instforce": ["lib_instforce"],
    "app_libdep": ["lib_dep_user"],
    "app_lib_derived": ["lib_derived_kid"],
    "app_lib_derived_field": ["lib_derived_base"],
    "app_lib_iface_enum": ["lib_iface_enum"],
    "app_libinherit": ["lib_math"],
    "app_libmath": ["lib_math"],
    "app_lib_return_array": ["lib_return_array"],
    "app_multi_conv": ["lib_multi_conv"],
    "app_ovl_iface": ["lib_ovl_iface"],
    "app_ovl_inherit": ["lib_ovl_base"],
    "app_ovl_meth": ["lib_ovl_meth"],
    "app_samename": ["lib_samename_a", "lib_samename_b"],
    "app_sem_boundaries": ["lib_sem_boundaries"],
    "app_synthctor": ["lib_synthctor"],
    "app_varargs": ["lib_varargs"],
    "app_xiface": ["lib_ximpl"],
    "app_xname": ["lib_xname"],
    "app_xparent": ["lib_xparent_kid"],
    "lib_amb_kid": ["lib_amb_mid"],
    "lib_amb_mid": ["lib_amb_base"],
    "lib_dep_user": ["lib_dep_base"],
    "lib_derived_kid": ["lib_derived_base"],
    "lib_genchain_b": ["lib_genchain_a"],
    "lib_gennest_a": ["lib_gennest_b"],
    "lib_iface_child": ["lib_iface_parent"],
    "lib_iface_impl": ["lib_iface_child"],
    "lib_ximpl": ["lib_xiface"],
    "lib_xparent_kid": ["lib_xparent_base"],
}

# 库对象路径（ensure_lib_objects 填充）：库名 -> Path
_LIB_OBJS = {}

# sema 组覆盖子集内的夹具（四类诊断 30、无诊断 17、阶段 A 解析/词法错误 21、
# 注解声明与泛型要求 5、成员解析 15、注解使用点 18、类型相容与实参 65、
# 接口实现与覆写 36、实例化约束 1、copy 析构 1、移动/借用/未初始化 47、
# 泛型实参与声明要求 31、命名空间/库/导入 9、copy 析构 construct 5、
# 构造器与 super 5、final 字段与只读引用 9、枚举构造器 1、
# 栈数组与临时数组 7、动态线程参数 5、iteration 契约 5、继承与接口环 4、
# 枚举 3、控制流 4、临时对象字段悬空 3、其余零散 7）
SEMA_COVERED = {
    # 四类诊断：未定义标识符 / 未定义函数 / 未知类型 / 重复声明
    "dup_annot_after_class",
    "dup_class_after_func",
    "dup_class_decl",
    "dup_ctor",
    "dup_field",
    "dup_func",
    "dup_func_after_class",
    "dup_func_in_ns",
    "duplicate_annotation",
    "duplicate_from",
    "duplicate_transform",
    "duplicate_type_param",
    "enum_dup_const",
    "for_scope",
    "foreach_scope",
    "function_dup_sig",
    "generic_fn_duplicate_type_param",
    "generic_fn_unknown_type",
    "lvalue_undefined_identifier",
    "overload_ctor_dup",
    "overload_field_method",
    "overload_method_dup",
    "turbofish_unknown_type",
    "typo_hint",
    "undefined",
    "undefined_identifier",
    "unknown_type_member_single_error",
    "unknown_type_once",
    # 无诊断
    "arr_empty",
    "arr_fixed",
    "arr_size_var",
    "class",
    "deep_nesting_3000",
    "gen_basic",
    "gen_constraint",
    "libns",
    "manyparams",
    "ok",
    "overload_toplevel_func",
    "own_borrow_immut",
    "own_copy",
    "switch_move_break_ok",
    "uninit_ok",
    # 阶段 A 解析/词法错误
    "bad_generic_list",
    "class_static_member_rejected",
    "cstyle_type_param",
    "cstyle_type_rejected",
    "float_leading_dot_rejected",
    "float_suffix_rejected",
    "float_trailing_dot_rejected",
    "iface_implements_rejected",
    "instance_annot",
    "int_literal_range",
    "int_literal_range_hex",
    "keyword_as_identifier",
    "lex_unexpected_char",
    "lex_unterminated_char",
    "nested_block_comment_trailing",
    "override_final",
    "override_private",
    "require_old_extends",
    "switch_expected_case",
    "toplevel_copy_fn",
    "toplevel_final_fn",
    # 注解展开：@Getter / @Setter / @Data 合成成员、注解声明父链
    "annot_data",
    "annot_extends_unknown",
    "annot_getter_collision",
    "annot_getter_setter",
    # 泛型要求：要求列表保存、重复 / 未知 / 非名义 / 类型参数 / 多非接口要求
    "gen_unknown_bound",
    "generic_multibound",
    "require_duplicate",
    "require_pointer",
    "require_type_param",
    # 成员解析：字段/方法/枚举常量存在性、类名作值、类型参数成员
    "assign_to_method_name",
    "class_static_dot",
    "class_static_ns",
    "enum_const_typo_hint",
    "enum_no_such_constant",
    "generic_unbounded_member",
    "lvalue_enum_no_constant",
    "lvalue_missing_member",
    "member_not_function",
    "member_on_non_class",
    "member_read_on_non_class",
    "member_typo_hint",
    "member_write_on_non_class",
    "method_as_field_read",
    "no_such_field",
    # 注解使用点与声明参数：未知注解、未导入内置注解、参数名/类型/默认值、无参注解带实参
    "annot_default_type",
    "annot_missing",
    "annot_missing_param",
    "annot_name_typo_hint",
    "annot_no_setter_final",
    "annot_not_imported",
    "annot_param_type",
    "annot_setter_final",
    "annot_unknown",
    "annot_unknown_param",
    "annotation_builtin_no_params",
    "annotation_local_no_params",
    "annotation_param_positional",
    "annotation_param_type",
    "final_field_setter",
    "not_an_annotation",
    "old_copy_annotation",
    "unknown_annotation",
    # 类型相容与实参：赋值/初始化/返回/实参类型、重载筛选、内建实参、数值操作数
    "alloc_size_not_int",
    "alloc_voidptr_to_int_type",
    "arg_type_mismatch",
    "argcount",
    "arr_size_nonint",
    "array_size_ref",
    "assign_through_non_pointer",
    "binary_non_numeric",
    "bitwise_float_operand_rejected",
    "builtin_memory_args",
    "builtin_sys_args",
    "builtin_sys_getenv_args",
    "ctor_argcount",
    "deref_non_pointer",
    "division_by_zero",
    "division_overflow",
    "expression_not_assignable",
    "field_init_mismatch",
    "foreach_elem_mismatch",
    "free_not_pointer",
    "function_ambiguous",
    "function_no_match",
    "if_cond",
    "iface_parent_subst_badarg",
    "increment_non_numeric",
    "logical_not_operand_bool",
    "logical_operand_bool",
    "memory_alloc_arity",
    "nonnumeric_plus_pointer",
    "overload_ambiguous",
    "overload_ctor_no_match",
    "overload_no_match",
    "pointer_plus_nonnumeric",
    "pointer_plus_pointer",
    "pointer_type_message",
    "ptr_compound_assign",
    "return_type",
    "return_value_required",
    "shift_constant_range",
    "shift_float_rejected",
    "ternary_incompatible",
    "tilde_float_rejected",
    "tilde_non_numeric",
    "too_many_args",
    "type_mismatch",
    "unary_assign_target",
    "unary_minus_non_numeric",
    "varargs_count",
    "varargs_type",
    "void_return_value",
    # 类型相容与实参（补充）：数组维数/下标、枚举关联数据、final 引用写、super 构造、非法调用名、裸字段取址
    "array_index_oob",
    "assign_borrowed_to_owning",
    "assign_through_reference",
    "bare_field_addr_taken",
    "enum_arg_type",
    "enum_data_arity",
    "enum_data_not_literal",
    "final_ref_field_write",
    "init_from_borrowed",
    "invalid_callee",
    "invalid_callee_expr",
    "multidim_arr",
    "multidim_field",
    "ref_final_write",
    "super_no_matching_ctor",
    # 接口实现约定、覆写与抽象方法：实现齐全性、签名覆写、抽象未实现与实例化约束
    "abstract_in_concrete_class",
    "abstract_method_body",
    "abstract_missing",
    "class_extends_interface",
    "enum_iface_missing",
    "final_abstract",
    "final_method_override_form",
    "final_copy_enum",
    "generic_iface_implements",
    "generic_interface_method",
    "generic_method_interface_rejected",
    "iface_generic_override_argc",
    "iface_generic_override_args",
    "iface_impl",
    "iface_method_modifiers",
    "iface_mismatch_param",
    "iface_mismatch_return",
    "iface_multi_missing",
    "iface_multi_typeargs",
    "iface_not_generic",
    "iface_ret_conflict",
    "iface_ret_conflict_order",
    "iface_ret_conflict_plain",
    "interface_body_impl_required",
    "interface_chain_missing_impl",
    "order_abstract",
    "order_abstract2",
    "overload_slot_conflict",
    "override_concrete_ancestor_ret",
    "override_dup",
    "override_final_method",
    "override_generic_param",
    "override_iface_twice",
    "override_missing_target",
    "override_return_type",
    "override_sig",
    "override_sig_mismatch",
    "instantiate_rules",
    # 移动 / 借用 / 未初始化：移出与重初始化、借用冲突与生命周期、未初始化标量与拥有数组、
    # 条件分支/循环/switch/try 汇合、getter 字段消费、数组字面量拥有元素
    "arr_move_use_after",
    "array_literal_own_use_moved",
    "borrow_after_move",
    "borrow_conflict_double_mut",
    "borrow_conflict_mutable",
    "borrow_expr_conflict",
    "borrow_move_while_borrowed",
    "borrow_moved_arg",
    "cannot_move_while_borrowed",
    "foreach_borrow_move_out",
    "foreach_move_nonarray",
    "foreach_move_use_after",
    "getter_moved_twice",
    "getter_moved_twice_annot",
    "loop_move_field_reuse",
    "loop_move_reuse",
    "move_array_while_borrowed",
    "move_bare_field",
    "move_field_while_borrowed",
    "move_while_borrowed",
    "move_while_borrowed_assign",
    "mut_borrow_after_immut_expr",
    "own_borrow_mut",
    "own_move",
    "own_move_borrowed",
    "own_param",
    "owning_arr_read_other_elem",
    "owning_arr_read_uninit_decl",
    "owning_arr_read_uninit_new",
    "owning_arr_read_uninit_rt",
    "place_move_alias",
    "place_move_ref_root",
    "place_move_this",
    "place_move_uninit",
    "place_move_use_after",
    "ref_borrow",
    "uninit_class",
    "uninit_if_join",
    "uninit_loop",
    "uninit_scalar",
    "uninit_switch",
    "uninit_try",
    "use_after_move_getter",
    "use_moved_field",
    "use_moved_field_root",
    "use_moved_value_read",
    "use_moved_value_twice",
    # 泛型实参与声明要求：require 实参约束、实参个数与嵌套、泛型调用推断/显式实参、
    # 泛型方法接收者与类型参数遮蔽、泛型基类、instance 声明、泛型枚举与 copy 实例化
    "bound_unsatisfied",
    "copy_generic_owning",
    "enum_generic",
    "gen_argcount",
    "generic_base_argcount",
    "generic_base_bound",
    "generic_base_bound_param",
    "generic_base_class",
    "generic_base_not_generic",
    "generic_base_unknown_arg",
    "generic_fn_active_type_param",
    "generic_fn_bound_unsatisfied",
    "generic_fn_cannot_infer",
    "generic_instance_types",
    "generic_main",
    "generic_method_in_generic_class",
    "generic_method_turbofish_count",
    "generic_method_type_param_shadow",
    "generic_method_uninstantiated_field",
    "generic_nest_deep",
    "instance_missing_args",
    "instance_non_generic",
    "raw_generic_type",
    "require_multi_owner_ambiguity",
    "require_unsatisfied_basic",
    "require_unsatisfied_class",
    "turbofish_active_type_param",
    "turbofish_argcount",
    "turbofish_bound",
    "turbofish_non_generic",
    "instance_non_library",
    # 命名空间 / 库 / 导入：重复命名空间与包、库单元入口、导入路径与成员解析
    "lib_main",
    "libns_conflict",
    "libns_conflict2",
    "ns_import_bad",
    "ns_import_bad2",
    "ns_import_bad3",
    "ns_qual_hidden",
    "ns_two",
    "two_packages",
    # copy / 析构 / construct：copy 类字段、析构签名与唯一性、construct 上下文与实参
    "construct_arg_unknown",
    "construct_outside_from",
    "copy_class_field",
    "destructor_params",
    "dup_dtor",
    # 构造器与 super：父构造器缺省链、super 位置、父类缺失、显式 super 实参
    "no_default_super",
    "super_in_method",
    "super_no_default",
    "super_not_first",
    "super_order",
    # final 字段与只读引用：final 变量/字段写入、final 字段初始化、final 引用方法调用
    "final_assign",
    "final_field_assign",
    "final_field_controlflow",
    "final_field_uninit",
    "final_ref_body_kinds",
    "final_ref_expr_kinds",
    "final_ref_expr_stmts",
    "final_ref_method_call",
    "final_ref_method_mutate",
    # 枚举构造器
    "overload_enum_ctor",
    # 栈数组与临时数组：定长栈数组返回/传参/存字段、升序填充
    "arr_ret_stack",
    "arr_ret_stack_local",
    "arr_ret_stack_local2",
    "arr_temp_arg",
    "stack_arr_field",
    "array_literal_fill_bad",
    "array_literal_fill_order",
    # 动态线程参数：spawnThreadArg/joinThreadArg 入口、引用与 ThreadSafe 约束
    "join_thread_arg_bad",
    "spawn_thread_arg_bad_arg",
    "spawn_thread_arg_bad_entry",
    "spawn_thread_arg_by_value",
    "spawn_thread_arg_not_threadsafe",
    # iteration 契约：foreach 迭代借用、类实现体、接口纯声明、多声明与接口实现检查
    "iteration_borrow",
    "iteration_class_no_body",
    "iteration_iface_body",
    "iteration_multi",
    "iteration_unimpl",
    # 继承与接口环：自环与互环
    "inheritance_cycle",
    "inheritance_self_cycle",
    "interface_cycle",
    "interface_self_cycle",
    # 枚举：常量表达式、extends 目标、枚举值移入拥有型目标
    "enum_const_expr",
    "enum_extend_nonenum",
    "enum_move_to_iface",
    # 控制流：break/continue 位置范围与 catch 子句上限
    "break_outside_loop",
    "continue_in_switch",
    "continue_outside_loop",
    "too_many_catches",
    # 临时对象字段悬空：读/写链式字段
    "lvalue_temp_field_dangle",
    "temp_class_field_dangle",
    "temp_field_nav",
    # 其余零散：类指针写、裸字段赋值、显式转换、类名作值、未知父类、变参位置
    "assign_class_ptr",
    "bare_field_assign",
    "cast_no_transform",
    "cast_ptr_narrow",
    "type_as_value",
    "unknown_base_single_error",
    "varargs_not_last",
}

# 相对 compiler 目录的路径 -> 跳过原因
# 当前为空：注解展开、泛型要求、成员解析与注解使用点夹具已进入覆盖子集，其余跳过项由首条诊断自动归类
SKIP = {
    # export / extern 修饰符：原型词法与语法都不认识
    "tests/sema/export_extern_ok.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/export_generic.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/export_main.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/export_on_class.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/export_on_method.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/export_overload.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/extern_conflict.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/extern_duplicate.mortise": "export/extern 修饰符原型未实现",
    "tests/sema/extern_on_method.mortise": "export/extern 修饰符原型未实现",
    "tests/multi/export_dup.sema": "export/extern 修饰符原型未实现",
    # 全局数据 / readonly / 指针整数互转：原型词法与语法都不认识
    "tests/sema/globals_ok.mortise": "全局数据/readonly 原型未实现",
    "tests/sema/globals_readonly_errors.mortise": "全局数据/readonly 原型未实现",
    "tests/codegen/globals_runtime.mortise": "全局数据/readonly 原型未实现",
    "tests/codegen/globals_casts.mortise": "全局数据/readonly 原型未实现",
    # volatile 类型前缀：原型词法与语法都不认识
    "tests/sema/volatile_ok.mortise": "volatile 类型限定原型未实现",
    "tests/sema/volatile_errors.mortise": "volatile 类型限定原型未实现",
    "tests/codegen/volatile_runtime.mortise": "volatile 类型限定原型未实现",
    # 编译器属性 #align / #section：原型词法与语法都不认识
    "tests/sema/attrs_errors.mortise": "编译器属性 #align/#section 原型未实现",
    "tests/codegen/attrs_layout_section.mortise": "编译器属性 #align/#section 原型未实现",
    # #asm 裸汇编函数：原型词法与语法都不认识
    "tests/sema/asm_ok.mortise": "编译器属性 #asm 原型未实现",
    "tests/sema/asm_errors.mortise": "编译器属性 #asm 原型未实现",
    "tests/codegen/asm_func_runtime.mortise": "编译器属性 #asm 原型未实现",
    # asm()/asmVoid() 编译器内建与 mortise.arch.x86_64：原型未实现
    "tests/stdlib/asm_builtin": "编译器内建 asm()/asmVoid() 原型未实现",
    # 内联汇编语句 asm { ... }：原型词法与语法都不认识
    "tests/sema/inline_asm_ok.mortise": "内联汇编语句 asm { } 原型未实现",
    "tests/sema/inline_asm_errors.mortise": "内联汇编语句 asm { } 原型未实现",
    "tests/codegen/inline_asm_runtime.mortise": "内联汇编语句 asm { } 原型未实现",
}

# --refs-json / --refs-doc-only 的显式跳过：原型无泛型单态化实例体检查，
# 这些夹具的引用/调用边来自调用点单态化出的实例体（calls 名字带 $ 实参后缀）
REFS_SKIP = {
    # 泛型函数/方法：mortisec 按调用点单态化后检查实例体，引用与调用边来自实例体
    "tests/codegen/generic_class_method_nested.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_class_method_tu.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_array.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_bound.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_classarg.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_nested.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_ownership.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_recursive.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_fn_scalar.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_inherit_iface.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_inherit_override.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_method.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_method_recursive.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_nested_instances.mortise": "泛型单态化实例体未检查",
    "tests/codegen/generic_overload.mortise": "泛型单态化实例体未检查",
    "tests/codegen/turbofish_explicit_s64.mortise": "泛型单态化实例体未检查",
    "tests/codegen/turbofish_method.mortise": "泛型单态化实例体未检查",
    "tests/codegen/turbofish_mixed.mortise": "泛型单态化实例体未检查",
    "tests/codegen/turbofish_nested.mortise": "泛型单态化实例体未检查",
    "tests/codegen/turbofish_return_type.mortise": "泛型单态化实例体未检查",
    # 继承成员/接口视图：mortisec 用类视图克隆，声明位置取自视图节点
    "tests/multi/memvis_superctor.sema": "继承成员视图声明位置未对齐",
    "tests/multi/nsdeep": "继承成员视图声明位置未对齐",
    "tests/multi/nsqual": "继承成员视图声明位置未对齐",
    "tests/stdlib/collection_list": "继承成员视图声明位置未对齐",
    "tests/stdlib/containerdtor": "继承成员视图声明位置未对齐",
    "tests/stdlib/list5": "继承成员视图声明位置未对齐",
    "tests/stdlib/list6": "继承成员视图声明位置未对齐",
    # 外部库类实例/视图：类实例名（$ 实参后缀）、外部成员声明位置与视图克隆
    "tests/lib/app_amb.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_cross_forms.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_cross_forms2.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_extend_external.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_genchain.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_generic_class.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_genmeta2.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_gennest.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_iface.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_instforce.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_lib_derived_field.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_libinherit.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_ovl_inherit.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_samename.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_sem_boundaries.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_xname.mortise": "外部库类实例视图未对齐",
    "tests/lib/app_xparent.mortise": "外部库类实例视图未对齐",
    "tests/lib/lib_amb_kid.mortise": "外部库类实例视图未对齐",
    "tests/lib/lib_derived_kid.mortise": "外部库类实例视图未对齐",
    "tests/lib/lib_genchain_b.mortise": "外部库类实例视图未对齐",
    "tests/lib/consume_extend_external.mortise": "外部库类实例视图未对齐",
}

# --refs-doc-only 只导出第一个输入文件的引用，视图相关夹具在文档内不触发差异
REFS_SKIP_DOC = {k: v for k, v in REFS_SKIP.items() if k not in (
    "tests/multi/memvis_superctor.sema",
    "tests/stdlib/collection_list",
    "tests/stdlib/containerdtor",
    "tests/stdlib/list5",
    "tests/stdlib/list6",
)}

# 四类诊断的消息前缀
FOUR_CLASS_PREFIXES = (
    "undefined identifier '",
    "undefined function '",
    "unknown type '",
    "duplicate ",
)


def die(message, code=2):
    sys.stderr.write(message + "\n")
    raise SystemExit(code)


def resolve_exe(value, default=None):
    raw = value if value else default
    if not raw:
        return None
    q = Path(raw)
    candidates = [q] if q.is_absolute() else [Path.cwd() / q, COMPILER / q]
    for c in candidates:
        if c.is_file():
            return c.resolve()
    return None


def sema_file(rel):
    return COMPILER / rel


def expected_sema(rel):
    p = sema_file(rel).with_suffix(".sema")
    return p.read_bytes() if p.is_file() else None


def first_sema_message(rel):
    exp = expected_sema(rel)
    if exp is None:
        return "缺少 .sema 期望"
    for raw in exp.decode("utf-8", "replace").splitlines():
        if raw.startswith("semantic check passed"):
            return "无诊断"
        if raw.startswith("sema error: "):
            body = raw[len("sema error: "):]
            k = body.find(": ")
            return body[k + 2:] if k >= 0 else body
    return "无诊断"


def skip_reason(group, rel, mode=None):
    if rel in SKIP:
        return SKIP[rel]
    if mode == "refs" and rel in REFS_SKIP:
        return REFS_SKIP[rel]
    if mode == "refs-doc-only" and rel in REFS_SKIP_DOC:
        return REFS_SKIP_DOC[rel]
    if group == "sema":
        if Path(rel).stem in SEMA_COVERED:
            return None
        msg = first_sema_message(rel)
        if msg == "无诊断":
            return "无诊断夹具；注解/导入类未实现构造"
        if any(msg.startswith(p) for p in FOUR_CLASS_PREFIXES):
            return "四类诊断内但原型未覆盖：" + msg
        return "首条诊断超出四类：" + msg
    return None


def read_tokens(path):
    out = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines():
        if line.strip().startswith("#"):
            continue
        out.extend(line.split())
    return out


def make_case(group, rel, inputs, expect_sema=None, libs=None):
    return {
        "group": group,
        "rel": rel,
        "inputs": inputs,
        "expect_sema": expect_sema,
        "libs": libs or [],
    }


def lib_cases():
    # 库单元源码检查、消费侧 --lib 元数据检查与 .sema 期望
    cases = []
    d = COMPILER / "tests/lib"
    for p in sorted(d.glob("*.mortise")):
        rel = p.relative_to(COMPILER).as_posix()
        if p.stem.startswith("consume_"):
            continue
        libs = [str(_LIB_OBJS[x]) for x in LIB_CASE_LIBS.get(p.stem, []) if x in _LIB_OBJS]
        cases.append(make_case("lib", rel, [rel], None, libs))
    for p in sorted(d.glob("consume_*.mortise")):
        rel = p.relative_to(COMPILER).as_posix()
        libs = [str(_LIB_OBJS["lib_math"])] if "lib_math" in _LIB_OBJS else []
        exp = p.with_suffix(".sema")
        exp_rel = exp.relative_to(COMPILER).as_posix() if exp.is_file() else None
        cases.append(make_case("lib", rel, [rel], exp_rel, libs))
    return cases


def init_lib_skips():
    # 库组全部进入覆盖：app_* / consume_* / 跨库库单元都由 --lib 元数据驱动
    return


def collect_cases(only, limit, apply_skip=True, mode=None):
    names = set(only) if only else {g for g, _ in GROUPS}
    unknown = names - {g for g, _ in GROUPS}
    if unknown:
        die("未知组: " + ", ".join(sorted(unknown)))
    cases = []
    for group, rel_dir in GROUPS:
        if group not in names:
            continue
        d = COMPILER / rel_dir
        if not d.is_dir():
            die("语料目录不存在: " + str(d))
        if group in ("sema", "codegen"):
            for p in sorted(d.glob("*.mortise")):
                rel = p.relative_to(COMPILER).as_posix()
                exp = None
                if group == "sema":
                    exp = p.with_suffix(".sema").relative_to(COMPILER).as_posix()
                    if not (COMPILER / exp).is_file():
                        die("缺少 .sema 期望: " + rel)
                cases.append(make_case(group, rel, [rel], exp))
        elif group == "multi":
            items = []
            for lf in sorted(d.glob("*.sema.files")):
                base = lf.name[:-len(".sema.files")]
                toks = read_tokens(lf)
                inputs = ["tests/multi/" + t for t in toks]
                rel = "tests/multi/" + base + ".sema"
                exp = "tests/multi/" + base + ".sema"
                if not (COMPILER / exp).is_file():
                    exp = None
                items.append(make_case(group, rel, inputs, exp))
            for lf in sorted(d.glob("*.files")):
                if lf.name.endswith(".sema.files"):
                    continue
                base = lf.name[:-len(".files")]
                toks = read_tokens(lf)
                inputs = ["tests/multi/" + t for t in toks]
                items.append(make_case(group, "tests/multi/" + base, inputs))
            items.sort(key=lambda c: c["rel"])
            cases.extend(items)
        elif group == "stdlib":
            for lf in sorted(d.glob("*.files")):
                base = lf.name[:-len(".files")]
                toks = read_tokens(lf)
                inputs = [os.path.normpath(t) for t in toks]
                cases.append(make_case(group, "tests/stdlib/" + base, inputs))
        elif group == "lib":
            cases.extend(lib_cases())
    if apply_skip:
        cases = [c for c in cases if skip_reason(c["group"], c["rel"], mode) is None]
    if limit and limit > 0:
        out = []
        for group, _ in GROUPS:
            picked = [c for c in cases if c["group"] == group]
            out.extend(picked[:limit])
        cases = out
    return cases


def run_cmd(cmd, cwd, timeout=120):
    try:
        p = subprocess.run(
            cmd,
            cwd=str(cwd),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return p.returncode, p.stdout, p.stderr
    except FileNotFoundError:
        die("找不到可执行文件: " + cmd[0])
    except subprocess.TimeoutExpired:
        return "timeout", b"", "超时".encode("utf-8")


def lib_build_order():
    order = []
    seen = set()

    def visit(name):
        if name in seen:
            return
        seen.add(name)
        for dep in LIB_DEPS.get(name, []):
            visit(dep)
        order.append(name)

    for name in LIB_DEPS:
        visit(name)
    return order


def meta_path_of(obj):
    # ELF64 小端：取 .mortise 段的 path 行
    raw = Path(obj).read_bytes()
    if len(raw) < 64 or raw[:4] != b"\x7fELF" or raw[4] != 2 or raw[5] != 1:
        return None
    shoff = struct.unpack_from("<Q", raw, 40)[0]
    shent = struct.unpack_from("<H", raw, 58)[0]
    shnum = struct.unpack_from("<H", raw, 60)[0]
    shstrndx = struct.unpack_from("<H", raw, 62)[0]
    if shoff == 0 or shnum == 0 or shent < 64 or shoff > len(raw):
        return None
    if shent * shnum > len(raw) - shoff or shstrndx >= shnum:
        return None

    def sh(i):
        o = shoff + shent * i
        name, _typ = struct.unpack_from("<II", raw, o)
        off, size = struct.unpack_from("<QQ", raw, o + 24)
        return name, off, size

    _, soff, ssz = sh(shstrndx)
    if soff > len(raw) or ssz > len(raw) - soff:
        return None
    for i in range(shnum):
        nm, off, size = sh(i)
        start = soff + nm
        if start >= soff + ssz:
            continue
        end = raw.find(b"\0", start, soff + ssz)
        if end < 0:
            continue
        if raw[start:end] != b".mortise":
            continue
        if off > len(raw) or size > len(raw) - off:
            return None
        for line in raw[off:off + size].split(b"\0"):
            if line.startswith(b"path "):
                return line[5:].decode("utf-8", "replace")
        return None
    return None


def ensure_lib_objects(exe):
    # 库对象按元数据 path 命名：依赖查找按规范路径命中同目录文件
    global _LIB_OBJS
    d = COMPILER / "build" / "selfhost-libobjs"
    d.mkdir(parents=True, exist_ok=True)
    idx_path = d / "index.json"
    index = {}
    if idx_path.is_file():
        try:
            index = json.loads(idx_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            index = {}
    built = {}
    changed = False
    for name in lib_build_order():
        src = COMPILER / "tests/lib" / (name + ".mortise")
        if not src.is_file():
            continue
        depobjs = [built[x] for x in LIB_DEPS.get(name, []) if x in built]
        path = index.get(name)
        final = d / (path + ".o") if path else None
        need = final is None or not final.is_file() or final.stat().st_mtime < src.stat().st_mtime
        if not need:
            for dep in depobjs:
                if dep.stat().st_mtime > final.stat().st_mtime:
                    need = True
                    break
        if need:
            tmp = d / ("tmp-" + name + ".o")
            argv = [str(exe), "--obj", src.relative_to(COMPILER).as_posix(), "-o", str(tmp)]
            for dep in depobjs:
                argv += ["--lib", str(dep)]
            rc, out, err = run_cmd(argv, COMPILER)
            if rc != 0:
                die("构建库对象失败: " + name + "\n" + decode(err) + decode(out))
            path = meta_path_of(tmp)
            if not path:
                die("库对象缺少元数据 path 行: " + name)
            final = d / (path + ".o")
            os.replace(tmp, final)
            index[name] = path
            changed = True
        built[name] = final
    if changed:
        idx_path.write_text(json.dumps(index, ensure_ascii=False, indent=1), encoding="utf-8")
    _LIB_OBJS = built


def selected_groups(only):
    return set(only) if only else {g for g, _ in GROUPS}


def maybe_build_libs(only, compiler):
    if "lib" not in selected_groups(only):
        return
    exe = resolve_exe(compiler, "build/mortisec")
    if exe is None:
        die("找不到 oracle 编译器: " + (compiler or "build/mortisec"))
    ensure_lib_objects(exe)


def case_argv(case, mode, is_oracle):
    argv = []
    if mode == "json":
        argv.append("--diagnostics-json")
    elif mode == "warnings":
        if is_oracle:
            argv.append("--check")
        argv.append("--warnings")
    elif mode == "warnings-as-errors":
        if is_oracle:
            argv.append("--check")
        argv.append("--warnings-as-errors")
    elif mode == "refs":
        argv.append("--refs-json")
    elif mode == "refs-doc-only":
        argv.append("--refs-json")
        argv.append("--refs-doc-only")
    elif is_oracle:
        argv.append("--check")
    i = 0
    while i < len(case["libs"]):
        argv.append("--lib")
        argv.append(case["libs"][i])
        i = i + 1
    argv.extend(case["inputs"])
    return argv


def run_oracle(exe, case, mode):
    return run_cmd([str(exe)] + case_argv(case, mode, True), COMPILER)


def run_impl(exe, case, mode):
    return run_cmd([str(exe)] + case_argv(case, mode, False), COMPILER)


def record_paths(outdir, mode, group, rel):
    if group in ("sema", "codegen"):
        stem = Path(rel).stem
    else:
        stem = rel.replace("/", "_").replace("..", "up")
    base = Path(outdir) / mode / group / stem
    return base.with_suffix(".out"), base.with_suffix(".err"), base.with_suffix(".rc")


def read_recorded(outdir, mode, group, rel):
    out_p, err_p, rc_p = record_paths(outdir, mode, group, rel)
    if not (out_p.is_file() and err_p.is_file() and rc_p.is_file()):
        die("录制文件缺失: " + str(out_p))
    return (
        int(rc_p.read_text().strip()),
        out_p.read_bytes(),
        err_p.read_bytes(),
    )


def write_recorded(outdir, mode, group, rel, rc, out, err):
    out_p, err_p, rc_p = record_paths(outdir, mode, group, rel)
    out_p.parent.mkdir(parents=True, exist_ok=True)
    out_p.write_bytes(out)
    err_p.write_bytes(err)
    rc_p.write_text(str(rc) + "\n")


def first_diff(a, b):
    n = min(len(a), len(b))
    i = 0
    while i < n and a[i] == b[i]:
        i += 1
    line = a.count(b"\n", 0, i) + 1
    line_start = a.rfind(b"\n", 0, i) + 1
    return i, line, i - line_start


def decode(data):
    return data.decode("utf-8", "replace")


def line_bounds(data, line):
    lines = data.split(b"\n")
    if line < 1:
        line = 1
    if line > len(lines):
        line = len(lines)
    start = 0
    for k in range(line - 1):
        start += len(lines[k]) + 1
    end = start + len(lines[line - 1])
    return start, end


def clip_window(data, start, end, at, radius=60, limit=400):
    lo = max(start, at - radius)
    hi = min(end, at + radius)
    text = decode(data[lo:hi])
    head = "..." if lo > start else ""
    tail = "..." if hi < end else ""
    if len(text) > limit:
        text = text[:limit]
        tail = tail or "..."
    return head + text + tail


def report_stream(label, oracle, impl):
    if oracle == impl:
        return
    off, line, col = first_diff(oracle, impl)
    print("  " + label + " 首个差异: 第 " + str(line) + " 行 行内列 " + str(col) + " 字节 " + str(off))
    o_start, o_end = line_bounds(oracle, line)
    i_start, i_end = line_bounds(impl, line)
    print("  oracle: " + clip_window(oracle, o_start, o_end, off))
    if i_start <= off <= i_end:
        print("  impl:   " + clip_window(impl, i_start, i_end, off))
    else:
        print("  impl:   " + clip_window(impl, i_start, i_end, i_start))
    if len(oracle) > len(impl) and oracle[: len(impl)] == impl:
        print("  oracle 更长: 多出 " + str(len(oracle) - len(impl)) + " 字节")
    elif len(impl) > len(oracle) and impl[: len(oracle)] == oracle:
        print("  impl 更长: 多出 " + str(len(impl) - len(oracle)) + " 字节")


def report_file(rel, oracle, impl):
    o_rc, o_out, o_err = oracle
    i_rc, i_out, i_err = impl
    print("差异  " + rel)
    if o_rc != i_rc:
        print("  退出码 oracle=" + str(o_rc) + " impl=" + str(i_rc))
    report_stream("stdout", o_out, i_out)
    report_stream("stderr", o_err, i_err)


def check_expected(case, oracle, mode):
    if mode != "check":
        return True
    exp_rel = case.get("expect_sema")
    if not exp_rel:
        return True
    p = COMPILER / exp_rel
    if not p.is_file():
        return True
    exp = p.read_bytes()
    got = oracle[1] + oracle[2]
    if got == exp:
        return True
    print("oracle 输出与 .sema 期望不一致: " + exp_rel)
    report_stream("期望", exp, got)
    return False


def group_totals(names, mode=None):
    totals = {}
    for group, _ in GROUPS:
        if group not in names:
            continue
        totals[group] = len(collect_cases([group], 0, False, mode))
    return totals


def print_skip_list(names, mode=None):
    count = 0
    for group, rel_dir in GROUPS:
        if group not in names:
            continue
        if group in ("sema", "codegen"):
            for p in sorted((COMPILER / rel_dir).glob("*.mortise")):
                rel = p.relative_to(COMPILER).as_posix()
                reason = skip_reason(group, rel, mode)
                if reason is None:
                    continue
                count += 1
                print("跳过  " + rel + " 原因: " + reason)
        else:
            for c in collect_cases([group], 0, False, mode):
                reason = SKIP.get(c["rel"])
                if reason is None and mode == "refs":
                    reason = REFS_SKIP.get(c["rel"])
                if reason is None and mode == "refs-doc-only":
                    reason = REFS_SKIP_DOC.get(c["rel"])
                if reason is None:
                    continue
                count += 1
                print("跳过  " + c["rel"] + " 原因: " + reason)
    print("子集外合计: " + str(count))


def cmd_record(args):
    exe = resolve_exe(args.compiler, "build/mortisec")
    if exe is None:
        die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    maybe_build_libs(args.only, args.compiler)
    files = collect_cases(args.only, args.limit, mode=args.mode)
    if not files:
        die("覆盖子集为空")
    outdir = Path(args.outdir)
    started = time.time()
    for case in files:
        group = case["group"]
        rel = case["rel"]
        one = run_oracle(exe, case, args.mode)
        if not check_expected(case, one, args.mode):
            return 2
        two = run_oracle(exe, case, args.mode)
        if one != two:
            print("oracle 输出不确定: " + rel)
            return 2
        write_recorded(outdir, args.mode, group, rel, one[0], one[1], one[2])
        if args.verbose:
            print("记录  " + rel)
    elapsed = time.time() - started
    names = set(args.only) if args.only else {g for g, _ in GROUPS}
    totals = group_totals(names, args.mode)
    skipped = sum(totals.values()) - len(files)
    print(
        "录制完成: "
        + str(len(files))
        + " 个文件 -> "
        + str(outdir / args.mode)
        + " 子集外跳过 "
        + str(skipped)
        + " 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for group, _ in GROUPS:
        if group not in names:
            continue
        covered = len([x for x in files if x["group"] == group])
        print("  " + group + ": 覆盖 " + str(covered) + " / 总 " + str(totals[group]) +
              " 跳过 " + str(totals[group] - covered))
    return 0


def cmd_check(args):
    if not args.impl:
        die("--check 需要 --impl")
    impl = resolve_exe(args.impl)
    if impl is None:
        die("找不到自举语义检查原型: " + args.impl)
    oracle_exe = None
    oracle_dir = None
    if args.oracle:
        oracle_dir = Path(args.oracle)
        if not oracle_dir.is_dir():
            die("录制的 oracle 目录不存在: " + str(oracle_dir))
    else:
        oracle_exe = resolve_exe(args.compiler, "build/mortisec")
        if oracle_exe is None:
            die("找不到 oracle 编译器: " + (args.compiler or "build/mortisec"))
    maybe_build_libs(args.only, args.compiler)
    files = collect_cases(args.only, args.limit, mode=args.mode)
    if not files:
        die("覆盖子集为空")
    started = time.time()
    passed = 0
    diffs = 0
    passed_by_group = {}
    diffs_by_group = {}
    for group, _ in GROUPS:
        passed_by_group[group] = 0
        diffs_by_group[group] = 0
    for case in files:
        group = case["group"]
        rel = case["rel"]
        if oracle_dir is not None:
            oracle = read_recorded(oracle_dir, args.mode, group, rel)
        else:
            oracle = run_oracle(oracle_exe, case, args.mode)
            if not check_expected(case, oracle, args.mode):
                return 2
        got = run_impl(impl, case, args.mode)
        if oracle == got:
            passed += 1
            passed_by_group[group] += 1
            if args.verbose:
                print("通过  " + rel)
        else:
            diffs += 1
            diffs_by_group[group] += 1
            report_file(rel, oracle, got)
    elapsed = time.time() - started
    names = set(args.only) if args.only else {g for g, _ in GROUPS}
    totals = group_totals(names, args.mode)
    total_covered = len(files)
    total_skip = sum(totals.values()) - total_covered
    rate = (passed * 100.0 / total_covered) if total_covered else 0.0
    print(
        "比对结果("
        + args.mode
        + "): 覆盖子集内通过 "
        + str(passed)
        + " / "
        + str(total_covered)
        + " 差异 "
        + str(diffs)
        + " 子集外跳过 "
        + str(total_skip)
        + " 匹配率 "
        + f"{rate:.1f}"
        + "% 耗时 "
        + f"{elapsed:.2f}"
        + " s"
    )
    for group, _ in GROUPS:
        if group not in names:
            continue
        covered = len([x for x in files if x["group"] == group])
        print(
            "  " + group + ": 覆盖 " + str(covered) + " / 总 " + str(totals[group]) +
            " 通过 " + str(passed_by_group[group]) +
            " 差异 " + str(diffs_by_group[group]) +
            " 子集外跳过 " + str(totals[group] - covered)
        )
    if total_skip:
        print("  子集外清单: --list-skip")
    return 0 if diffs == 0 else 1


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    mode = parser.add_mutually_exclusive_group(required=False)
    mode.add_argument("--record", action="store_true")
    mode.add_argument("--check", action="store_true")
    parser.add_argument("--impl", default=None)
    parser.add_argument("--compiler", default=None)
    parser.add_argument("--outdir", default="/tmp/selfhost-sema-oracle")
    parser.add_argument("--oracle", default=None)
    parser.add_argument("--only", default=None)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--diagnostics-json", action="store_true")
    parser.add_argument("--warnings", action="store_true")
    parser.add_argument("--warnings-as-errors", action="store_true")
    parser.add_argument("--refs-json", action="store_true")
    parser.add_argument("--refs-doc-only", action="store_true")
    parser.add_argument("--list-skip", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)
    if args.diagnostics_json and (args.warnings or args.warnings_as_errors):
        die("--diagnostics-json 不能与 --warnings / --warnings-as-errors 同用")
    if args.refs_json and (args.warnings or args.warnings_as_errors or args.diagnostics_json):
        die("--refs-json 不能与 --warnings / --warnings-as-errors / --diagnostics-json 同用")
    if args.refs_doc_only and (args.warnings or args.warnings_as_errors or args.diagnostics_json):
        die("--refs-doc-only 不能与 --warnings / --warnings-as-errors / --diagnostics-json 同用")
    if args.warnings_as_errors:
        args.mode = "warnings-as-errors"
    elif args.warnings:
        args.mode = "warnings"
    elif args.diagnostics_json:
        args.mode = "json"
    elif args.refs_json or args.refs_doc_only:
        if args.refs_doc_only:
            args.mode = "refs-doc-only"
        else:
            args.mode = "refs"
    else:
        args.mode = "check"
    names = None
    if args.only:
        names = [s.strip() for s in args.only.split(",") if s.strip()]
        unknown = set(names) - {g for g, _ in GROUPS}
        if unknown:
            die("未知组: " + ", ".join(sorted(unknown)))
        args.only = names
    init_lib_skips()
    if args.list_skip:
        print_skip_list(set(names) if names else {g for g, _ in GROUPS}, args.mode)
        return 0
    if not args.record and not args.check:
        die("--record / --check / --list-skip 需要其一")
    if args.record:
        return cmd_record(args)
    return cmd_check(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
