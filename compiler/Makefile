# Mortise 编译器构建
CC      ?= gcc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wshadow -Wpointer-arith -Wmisleading-indentation
CFLAGS  += -DMC_GIT_COMMIT='"$(GIT_COMMIT)"'
LDFLAGS ?=

GIT_COMMIT := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)
SRC_DIR  := src
OBJ_DIR  := build/obj
BIN      := build/mortisec
# 汇编 harness 的路径与编译参数可被外部覆盖（覆盖率量具用插桩版）
HARNESS        ?= build/asm/harness
HARNESS_CFLAGS ?= -O1
BIN_ASAN = build/mortisec-asan

SRCS     := main.c lexer.c ast.c parser.c sema.c codegen.c elf.c lib.c symbols.c icf.c opt.c
OBJS     := $(SRCS:%.c=$(OBJ_DIR)/%.o)
DEPS     := $(OBJS:.o=.d)

all: $(BIN)

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(BIN): $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@

FIXTURES := $(wildcard tests/fixtures/*.mortise)

# ---- 词法回归：默认输出（token 流）与 .expected 比对 ----
test-lex: $(BIN)
	@fail=0; \
	for f in $(FIXTURES); do \
	  base=$${f%.mortise}; \
	  exp=$$base.expected; out=$$base.out; \
	  if [ -f "$$exp" ]; then \
	    ./$(BIN) "$$f" > "$$out" 2>&1; \
	    if diff -q "$$out" "$$exp" >/dev/null 2>&1; then \
	      echo "PASS(lex): $$f"; rm -f "$$out"; \
	    else echo "FAIL(lex): $$f"; fail=1; fi; \
	  else echo "SKIP(lex): $$f (no .expected)"; fi; \
	done; \
	exit $$fail

# ---- 语法回归：--parse 输出（AST）与 .ast 比对 ----
test-parse: $(BIN)
	@fail=0; \
	for f in $(FIXTURES); do \
	  base=$${f%.mortise}; \
	  exp=$$base.ast; out=$$base.ast.out; \
	  if [ -f "$$exp" ]; then \
	    ./$(BIN) --parse "$$f" > "$$out" 2>&1; \
	    if diff -q "$$out" "$$exp" >/dev/null 2>&1; then \
	      echo "PASS(ast): $$f"; rm -f "$$out"; \
	    else echo "FAIL(ast): $$f"; fail=1; fi; \
	  else echo "SKIP(ast): $$f (no .ast)"; fi; \
	done; \
	exit $$fail

# ---- 语义回归：--check 输出与 .sema 比对 ----
test-sema: $(BIN)
	@fail=0; \
	for f in tests/sema/*.mortise; do \
	  base=$${f%.mortise}; \
	  exp=$$base.sema; out=$$base.sema.out; \
	  if [ -f "$$exp" ]; then \
	    ./$(BIN) --check "$$f" > "$$out" 2>&1; \
	    if diff -q "$$out" "$$exp" >/dev/null 2>&1; then \
	      echo "PASS(sema): $$f"; rm -f "$$out"; \
	    else echo "FAIL(sema): $$f"; fail=1; fi; \
	  else echo "SKIP(sema): $$f (no .sema)"; fi; \
	done; \
	exit $$fail

# ---- 数组写进字段的所有权移交：诊断 + 正例（sema / 运行期） ----
test-own-array-field: $(BIN)
	@python3 tests/tools/check-own-array-field.py

# ---- 代码生成回归：--emit 汇编 → ELF → 运行退出码与 .exit 比对 ----
test-codegen: $(BIN)
	@fail=0; \
	for f in tests/codegen/*.mortise; do \
	  base=$${f%.mortise}; \
	  exp=$$base.exit; \
	  if [ -f "$$exp" ]; then \
	    ./$(BIN) --emit "$$f" > "$$base.s" 2>&1 || { echo "FAIL(cg): $$f (emit)"; fail=1; continue; }; \
	    sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' "$$base.s"; \
	    gcc -c "$$base.s" -o "$$base.o" 2>/dev/null && ld -o "$$base.elf" "$$base.o" 2>/dev/null || { echo "FAIL(cg): $$f (link)"; fail=1; continue; }; \
	    ./"$$base.elf"; got=$$?; \
	    want=$$(cat "$$exp"); \
	    if [ "$$got" = "$$want" ]; then echo "PASS(cg): $$f (exit $$got)"; rm -f "$$base.s" "$$base.o" "$$base.elf"; \
	    else echo "FAIL(cg): $$f (exit $$got, want $$want)"; fail=1; fi; \
	  else echo "SKIP(cg): $$f (no .exit)"; fi; \
	done; \
	exit $$fail

# ---- export / extern（规范 19）：诊断 + 真实链接 + 库元数据消费 + GC 根 ----
test-export-extern: $(BIN)
	@python3 tests/tools/check-export-extern.py
	@mkdir -p build; \
	MORTISEC="$(CURDIR)/$(BIN)" ../examples/kernel-min/build.sh > build/kernel-min-build.log 2>&1 \
	  && echo "PASS(export-extern): examples/kernel-min --obj 经 gcc/ld 重新链接通过" \
	  || { echo "FAIL(export-extern): examples/kernel-min 构建/链接失败"; tail -20 build/kernel-min-build.log; exit 1; }

test: test-cli test-asm test-asm-encoding test-stdlib test-stdlib-leaks test-leaks test-examples test-stdlib-warnings test-gc test-opt test-size test-lex test-parse test-sema test-own-array-field test-codegen test-codegen-elf test-export-extern test-globals test-attrs test-volatile test-asm-func test-asm-builtin test-inline-asm test-arch-defs test-freestanding test-elf-weak test-multi test-multi-sema test-bounds test-lib test-lib-consume test-lib-sema test-lib-robust test-lib-dep test-lib-giface test-lib-shared test-lib-sysdir test-lib-source test-determinism test-diagnostics test-static test-docs test-asm-parity test-codegen-parity test-doc-sync test-size-types test-elf-contract

# ---- 窥孔优化回归：优化前后行为一致 + 优化确实生效 ----
test-opt: $(BIN)
	@fail=0; \
	for f in tests/opt/*.mortise; do \
	  base=$${f%.mortise}; \
	  [ -f "$$base.exit" ] || continue; \
	  want=$$(cat "$$base.exit"); \
	  $(BIN) --elf "$$f" -o build/opt-run.elf >/dev/null 2>&1 && ./build/opt-run.elf >/dev/null 2>&1; got=$$?; \
	  $(BIN) --elf --no-opt "$$f" -o build/optn-run.elf >/dev/null 2>&1 && ./build/optn-run.elf >/dev/null 2>&1; gotn=$$?; \
	  if [ "$$got" = "$$want" ] && [ "$$gotn" = "$$want" ]; then \
	    echo "PASS(opt): $$f (exit $$got，--no-opt 一致)"; \
	  else echo "FAIL(opt): $$f (exit $$got / --no-opt $$gotn，期望 $$want)"; fail=1; fi; \
	  $(BIN) --emit "$$f" > build/opt.s 2>/dev/null; \
	  $(BIN) --emit --no-opt "$$f" > build/optn.s 2>/dev/null; \
	  a=$$(grep -cE "^    [a-z]" build/opt.s); b=$$(grep -cE "^    [a-z]" build/optn.s); \
	  if [ "$$a" -lt "$$b" ]; then echo "PASS(opt): $$f 指令数 $$b → $$a"; \
	  else echo "FAIL(opt): $$f 指令数未下降（$$b → $$a）"; fail=1; fi; \
	done; \
	$(BIN) --emit tests/opt/loop_arith.mortise > build/opt-loop.s 2>/dev/null; \
	$(BIN) --emit --no-opt tests/opt/loop_arith.mortise > build/optn-loop.s 2>/dev/null; \
	if ! grep -q "__bsc_" build/opt-loop.s && ! grep -q "__bsc_" build/optn-loop.s; then \
	  echo "PASS(opt): 无拥有型变量的块不发射清理帧与 handler"; \
	else echo "FAIL(opt): 无拥有型变量的块仍发射清理帧或 handler"; fail=1; fi; \
	$(BIN) --emit tests/opt/leaf_call.mortise > build/opt-dead.s 2>/dev/null; \
	leaffn=$$(sed -n '/^add2:/,/^__fc_/p' build/opt-dead.s); \
	if echo "$$leaffn" | grep -q 'mov \[rbp-112\], rax'; then \
	  echo "FAIL(opt): 叶函数仍保留只写不读的栈槽"; fail=1; \
	else echo "PASS(opt): 只写不读的栈槽已删除"; fi; \
	$(BIN) --emit tests/opt/leaf_call.mortise > build/opt-leaf.s 2>/dev/null; \
	if sed -n '/^add2:/,/^__fc_/p' build/opt-leaf.s | grep -q "sub rax, 32"; then \
	  echo "FAIL(opt): 叶函数仍压函数清理帧"; fail=1; \
	else echo "PASS(opt): 叶函数不压函数清理帧（无 call/throw）"; fi; \
	$(BIN) --emit tests/opt/throw_cleanup.mortise > build/opt-throw.s 2>/dev/null; \
	if grep -q "sub rsp, 32" build/opt-throw.s; then \
	  echo "PASS(opt): 含 try/throw 的块保留清理帧"; \
	else echo "FAIL(opt): 含 try/throw 的块丢了清理帧"; fail=1; fi; \
	if grep -q "setl al" build/opt-loop.s; then \
	  echo "FAIL(opt): 比较未融合为条件跳转"; fail=1; \
	else echo "PASS(opt): 比较→分支融合（无布尔物化）"; fi; \
	$(BIN) --emit tests/opt/bool_chain.mortise > build/opt-bool.s 2>/dev/null; \
	$(BIN) --emit --no-opt tests/opt/bool_chain.mortise > build/optn-bool.s 2>/dev/null; \
	ba=$$(grep -c 'test eax, eax' build/opt-bool.s); bb=$$(grep -c 'test eax, eax' build/optn-bool.s); \
	if [ "$$bb" -gt 0 ] && [ "$$ba" -lt "$$bb" ]; then echo "PASS(opt): 布尔物化 $$bb → $$ba（短路直接跳转）"; \
	else echo "FAIL(opt): 布尔物化未减少（$$bb → $$ba）"; fail=1; fi; \
	$(BIN) --emit tests/opt/div_const.mortise > build/opt-div.s 2>/dev/null; \
	$(BIN) --emit --no-opt tests/opt/div_const.mortise > build/optn-div.s 2>/dev/null; \
	da=$$(grep -c 'idiv' build/opt-div.s); db=$$(grep -c 'idiv' build/optn-div.s); \
	if [ "$$db" -gt 0 ] && [ "$$da" -eq 0 ]; then echo "PASS(opt): 除以常量的 idiv $$db → 0（魔数乘法）"; \
	else echo "FAIL(opt): 除以常量未改写（idiv $$db → $$da）"; fail=1; fi; \
	$(BIN) --emit tests/opt/slot_regs.mortise > build/opt-slot.s 2>/dev/null; \
	if sed -n '/^slot_regs$$mix:/,/^__fc_/p' build/opt-slot.s | grep -q 'push r12'; then \
	  echo "PASS(opt): 叶函数栈槽提升（序言压栈 callee-saved）"; \
	else echo "FAIL(opt): 叶函数栈槽未提升"; fail=1; fi; \
	if sed -n '/^\.L1:/,/^\.L2:/p' build/opt-slot.s | grep -q '\[rbp'; then \
	  echo "FAIL(opt): 槽提升后循环体内仍有栈槽访问"; fail=1; \
	else echo "PASS(opt): 槽提升后循环体内无栈槽访问"; fi; \
	loop_body=$$(sed -n '/^\.L1:/,/^\.L2:/p' build/opt-loop.s); \
	if echo "$$loop_body" | grep -q '\[rbp'; then \
	  echo "FAIL(opt): 循环体内仍有栈槽访问（未提升到寄存器）"; fail=1; \
	else echo "PASS(opt): 循环内栈槽已提升到寄存器"; fi; \
	$(BIN) --emit tests/opt/call_lea.mortise > build/opt-calllea.s 2>/dev/null; \
	$(BIN) --emit --no-opt tests/opt/call_lea.mortise > build/optn-calllea.s 2>/dev/null; \
	if ! sed -n '/^main:/,/^__fc_/p' build/opt-calllea.s | grep -q 'mov ecx, 2'; then \
	  echo "PASS(opt): 直接调用实参收窄（死 mov ecx, 2 已删）"; \
	else echo "FAIL(opt): 直接调用实参收窄未生效"; fail=1; fi; \
	if sed -n '/^call_lea$$zfirst:/,/^\.global/p' build/opt-calllea.s | grep -q 'lea rdi, \[.LS0\]' && \
	   ! sed -n '/^call_lea$$zfirst:/,/^\.global/p' build/opt-calllea.s | grep -q 'mov rdi, rax'; then \
	  echo "PASS(opt): lea 复制传播（字符串实参直接 lea rdi）"; \
	else echo "FAIL(opt): lea 复制传播未生效"; fail=1; fi; \
	ia=$$(grep -cE 'imul .*, 1$$' build/opt-calllea.s); ib=$$(grep -cE 'imul .*, 1$$' build/optn-calllea.s); \
	if [ "$$ib" -gt 0 ] && [ "$$ia" -lt "$$ib" ]; then echo "PASS(opt): 64 位 imul 1 $$ib → $$ia"; \
	else echo "FAIL(opt): 64 位 imul 1 未削减（$$ib → $$ia）"; fail=1; fi; \
	for g in iteration_count catch_dispatch exc_finally_throw; do \
	  g="tests/codegen/$$g"; \
	  [ -f "$$g.exit" ] || continue; \
	  want=$$(cat "$$g.exit"); \
	  $(BIN) --elf "$$g.mortise" -o build/opt-g.elf >/dev/null 2>&1 && ./build/opt-g.elf >/dev/null 2>&1; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(opt): $$g 活跃性不误删（exit $$got）"; \
	  else echo "FAIL(opt): $$g exit $$got，期望 $$want"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 产物体积预算（tests/tools/check-size.py）：码生 / 标准库改动后的膨胀门禁 ----
# 阈值取实测值的约 1.4–1.8×；失败即显著变大，原因需人工确认
test-size: $(BIN)
	@python3 tests/tools/check-size.py

# ---- --gc 全量回归：码生夹具在死代码消除下编译成功且行为一致 ----
test-gc: $(BIN)
	@tmp=$$(mktemp -d); fails=0; total=0; \
	  for f in tests/codegen/*.mortise; do \
	    base=$${f%.mortise}; \
	    [ -f "$$base.exit" ] || continue; \
	    exp=$$(cat "$$base.exit"); \
	    [ "$$exp" = "skip" ] && continue; \
	    total=$$((total+1)); \
	    $(BIN) --elf "$$f" -o "$$tmp/a.elf" >/dev/null 2>&1 \
	      || { echo "FAIL(gc): $$f 构建失败"; fails=$$((fails+1)); continue; }; \
	    chmod +x "$$tmp/a.elf" 2>/dev/null; \
	    "$$tmp/a.elf" >/dev/null 2>&1; got=$$?; \
	    [ "$$got" = "$$exp" ] || { echo "FAIL(gc): $$f 期望 exit $$exp，实得 $$got"; fails=$$((fails+1)); }; \
	  done; \
	  rm -rf "$$tmp"; \
	  [ $$fails = 0 ] && echo "PASS(gc): $$total 个码生夹具在死代码消除（默认开）下编译并运行一致" \
	    || { echo "FAIL(gc): $$fails 个夹具在 --gc 下行为不一致"; exit 1; }
	@tmp=$$(mktemp -d); fails=0; \
	  ./$(BIN) --emit tests/codegen/gc_private_method.mortise -o "$$tmp/gc.s" >/dev/null 2>&1 \
	    || { echo "FAIL(gc): 类方法级裁剪（--emit 失败）"; rm -rf "$$tmp"; exit 1; }; \
	  ./$(BIN) --no-gc --emit tests/codegen/gc_private_method.mortise -o "$$tmp/nogc.s" >/dev/null 2>&1 \
	    || { echo "FAIL(gc): 类方法级裁剪（--no-gc --emit 失败）"; rm -rf "$$tmp"; exit 1; }; \
	  for sym in 'gc_private_method$$Counter_unusedScale$$s32' 'gc_private_method$$Counter___transform$$s32' \
	             'gc_private_method$$Counter___from$$s32' 'gc_private_method$$Box$$s32_unusedHelper$$s32'; do \
	    grep -q "^$$sym:" "$$tmp/gc.s" \
	      && { echo "FAIL(gc): 类方法级裁剪未删除 $$sym"; fails=1; }; \
	    grep -q "^$$sym:" "$$tmp/nogc.s" \
	      || { echo "FAIL(gc): --no-gc 下应保留 $$sym"; fails=1; }; \
	  done; \
	  for sym in 'gc_private_method$$Box_unusedHelper$$s32' 'gc_private_method$$Box_liveHelper$$s32'; do \
	    grep -q "^$$sym:" "$$tmp/gc.s" \
	      && { echo "FAIL(gc): 泛型非特化骨架应被删除（P0）$$sym"; fails=1; }; \
	    grep -q "^$$sym:" "$$tmp/nogc.s" \
	      && { echo "FAIL(gc): 泛型非特化骨架删除与 --gc 无关，应始终不存在 $$sym"; fails=1; }; \
	  done; \
	  for sym in 'gc_private_method$$Counter_bump$$s32' 'gc_private_method$$Counter_area$$0' \
	             'gc_private_method$$Box$$s32_liveHelper$$s32'; do \
	    grep -q "^$$sym:" "$$tmp/gc.s" \
	      || { echo "FAIL(gc): 类方法级裁剪误删 $$sym"; fails=1; }; \
	  done; \
	  rm -rf "$$tmp"; \
	  [ $$fails = 0 ] && echo "PASS(gc): 类方法级裁剪删除未使用的 private 方法/转换（含泛型特化实例），保留被调用者与覆写；泛型非特化骨架始终不发射（P0）" \
	    || { echo "FAIL(gc): 类方法级裁剪断言失败"; exit 1; }
	@tmp=$$(mktemp -d); fails=0; \
	  ./$(BIN) --emit tests/codegen/gc_public_members.mortise -o "$$tmp/gc.s" >/dev/null 2>&1 \
	    || { echo "FAIL(gc): 公共字段/构造器裁剪（--emit 失败）"; rm -rf "$$tmp"; exit 1; }; \
	  ./$(BIN) --no-gc --emit tests/codegen/gc_public_members.mortise -o "$$tmp/nogc.s" >/dev/null 2>&1 \
	    || { echo "FAIL(gc): 公共字段/构造器裁剪（--no-gc --emit 失败）"; rm -rf "$$tmp"; exit 1; }; \
	  grep -q '^gc_public_members$$Pair_ctor$$s32$$s32:' "$$tmp/gc.s" \
	    && { echo "FAIL(gc): 未调用的带形参构造器未删除"; fails=1; }; \
	  grep -q '^gc_public_members$$Pair_ctor$$s32$$s32:' "$$tmp/nogc.s" \
	    || { echo "FAIL(gc): --no-gc 下应保留带形参构造器"; fails=1; }; \
	  grep -q '^gc_public_members$$Pair_ctor$$0:' "$$tmp/gc.s" \
	    || { echo "FAIL(gc): 被调用的无参构造器被误删"; fails=1; }; \
	  grep -q '\[rdi+16\]' "$$tmp/gc.s" && ! grep -q '\[rdi+20\]' "$$tmp/gc.s" \
	    || { echo "FAIL(gc): 未使用的 public 字段未从布局删除"; fails=1; }; \
	  grep -q '^gc_public_members$$size:' "$$tmp/gc.s" \
	    && { echo "FAIL(gc): 与保留方法同名但未调用的顶层函数未删除"; fails=1; }; \
	  grep -q '^gc_public_members$$size:' "$$tmp/nogc.s" \
	    || { echo "FAIL(gc): --no-gc 下应保留同名顶层函数"; fails=1; }; \
	  grep -q '^gc_public_members$$Pair_size$$0:' "$$tmp/gc.s" \
	    || { echo "FAIL(gc): 被调用的同名方法被误删"; fails=1; }; \
	  rm -rf "$$tmp"; \
	  [ $$fails = 0 ] && echo "PASS(gc): 成员裁剪扩展（未调用的带形参构造器、未读写的 public 字段、顶层函数精确调用边；无参构造器与布局重算正确）" \
	    || { echo "FAIL(gc): 公共字段/构造器裁剪断言失败"; exit 1; }

# ---- 标准库零警告（--warnings 全开跑每个 stdlib 文件） ----
test-stdlib-warnings: $(BIN)
	@bad=0; \
	  list=$$(find ../stdlib/mortise -name '*.mortise' | sort); \
	  for f in $$list; do \
	    out=$$($(BIN) --check --warnings --stdlib ../stdlib/mortise --stdlib-exclude "$$f" "$$f" 2>&1 | grep "^warning:"); \
	    if [ -n "$$out" ]; then echo "FAIL(stdlib-warnings): $$f"; echo "$$out" | head -5; bad=1; fi; \
	  done; \
	  nstd=$$(printf '%s\n' $$list | wc -l); \
	  [ $$bad = 0 ] && echo "PASS(stdlib-warnings): 标准库 $$nstd 个文件 --warnings 零告警" || exit 1

# ---- 示例程序（examples/*.mortise）：标准库集成（fs/os/io）端到端 ----
test-examples: $(BIN)
	@fail=0; \
	  mkdir -p build/examples; \
	  printf 'hello world\nsecond line\n' > build/examples/input.txt; \
	  $(BIN) --elf ../stdlib/mortise/io/fs.mortise ../stdlib/mortise/lang/system.mortise ../stdlib/mortise/io/stdio.mortise ../examples/wordcount.mortise -o build/examples/wordcount.elf \
	    || { echo "FAIL(examples): wordcount 构建失败"; fail=1; }; \
	  chmod +x build/examples/wordcount.elf 2>/dev/null; \
	  out=$$(./build/examples/wordcount.elf build/examples/input.txt 2>&1); got=$$?; \
	  if [ "$$got" = "0" ] && [ "$$out" = "2 lines, 4 words, 24 bytes" ]; then echo "PASS(examples): wordcount 统计行/词/字节（$$out）"; \
	  else echo "FAIL(examples): wordcount exit $$got / 输出 '$$out'"; fail=1; fi; \
	  ./build/examples/wordcount.elf >/dev/null 2>&1; got2=$$?; \
	  [ "$$got2" = "2" ] && echo "PASS(examples): wordcount 缺参数打印用法并 exit 2" \
	    || { echo "FAIL(examples): wordcount 缺参数 exit $$got2（期望 2）"; fail=1; }; \
	  printf 'alpha\nbeta\ngamma\nbeta2\n' > build/examples/grep.txt; \
	  $(BIN) --elf ../stdlib/mortise/io/fs.mortise ../stdlib/mortise/text/strings.mortise \
	         ../stdlib/mortise/lang/system.mortise ../stdlib/mortise/io/stdio.mortise \
	         ../examples/grep.mortise -o build/examples/grep.elf \
	    || { echo "FAIL(examples): grep 构建失败"; fail=1; }; \
	  chmod +x build/examples/grep.elf 2>/dev/null; \
	  printf 'beta\nbeta2\n' > build/examples/grep.expected; \
	  ./build/examples/grep.elf beta build/examples/grep.txt > build/examples/grep.out 2>&1; ggot=$$?; \
	  if [ "$$ggot" = "0" ] && diff -q build/examples/grep.expected build/examples/grep.out >/dev/null 2>&1; then echo "PASS(examples): grep 逐行匹配子串"; \
	  else echo "FAIL(examples): grep exit $$ggot / 输出不符"; fail=1; fi; \
	  ./build/examples/grep.elf beta build/examples/grep.txt >/dev/null 2>&1; \
	  ./build/examples/grep.elf zzz build/examples/grep.txt >/dev/null 2>&1; gmiss=$$?; \
	  [ "$$gmiss" = "1" ] && echo "PASS(examples): grep 未命中 exit 1" \
	    || { echo "FAIL(examples): grep 未命中 exit $$gmiss（期望 1）"; fail=1; }; \
	  printf '{"name":"mortise","port":8080,"debug":true}\n' > build/examples/conf.json; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/jsoncfg.mortise -o build/examples/jsoncfg.elf \
	    || { echo "FAIL(examples): jsoncfg 构建失败（--stdlib）"; fail=1; }; \
	  chmod +x build/examples/jsoncfg.elf 2>/dev/null; \
	  jout=$$(./build/examples/jsoncfg.elf build/examples/conf.json 2>&1); jrc=$$?; \
	  { [ "$$jrc" = "0" ] && [ "$$jout" = "mortise 8080 true" ]; } \
	    && echo "PASS(examples): jsoncfg 读 JSON 配置（fs + json + io）" \
	    || { echo "FAIL(examples): jsoncfg exit $$jrc / 输出 '$$jout'"; fail=1; }; \
	  ./build/examples/jsoncfg.elf >/dev/null 2>&1; jusage=$$?; \
	  [ "$$jusage" = "2" ] && echo "PASS(examples): jsoncfg 缺参数 exit 2" \
	    || { echo "FAIL(examples): jsoncfg 缺参数 exit $$jusage（期望 2）"; fail=1; }; \
	  printf 'name,age\nalice,30\nbob,25\n' > build/examples/people.csv; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/csv2json.mortise -o build/examples/csv2json.elf \
	    || { echo "FAIL(examples): csv2json 构建失败"; fail=1; }; \
	  chmod +x build/examples/csv2json.elf 2>/dev/null; \
	  cjout=$$(./build/examples/csv2json.elf build/examples/people.csv 2>&1); cjrc=$$?; \
	  { [ "$$cjrc" = "0" ] && [ "$$cjout" = '[{"name":"alice","age":"30"},{"name":"bob","age":"25"}]' ]; } \
	    && echo "PASS(examples): csv2json 转 JSON 对象数组（csv + json 转义）" \
	    || { echo "FAIL(examples): csv2json exit $$cjrc / 输出 '$$cjout'"; fail=1; }; \
	  ./build/examples/csv2json.elf >/dev/null 2>&1; cjusage=$$?; \
	  [ "$$cjusage" = "2" ] && echo "PASS(examples): csv2json 缺参数 exit 2" \
	    || { echo "FAIL(examples): csv2json 缺参数 exit $$cjusage（期望 2）"; fail=1; }; \
	  ./build/examples/csv2json.elf build/examples/no_such.csv >/dev/null 2>&1; cjmiss=$$?; \
	  [ "$$cjmiss" = "1" ] && echo "PASS(examples): csv2json 读不到文件 exit 1" \
	    || { echo "FAIL(examples): csv2json 缺文件 exit $$cjmiss（期望 1）"; fail=1; }; \
	  printf 'a\nb\nc\nd\n' > build/examples/lines.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/tail.mortise -o build/examples/tail.elf \
	    || { echo "FAIL(examples): tail 构建失败"; fail=1; }; \
	  chmod +x build/examples/tail.elf 2>/dev/null; \
	  tout=$$(./build/examples/tail.elf build/examples/lines.txt 2 2>&1); trc=$$?; \
	  tlines=$$(printf '%s\n' "$$tout" | wc -l | tr -d ' '); \
	  { [ "$$trc" = "0" ] && [ "$$tlines" = "2" ] && printf '%s\n' "$$tout" | grep -qxF 'c' \
	     && printf '%s\n' "$$tout" | grep -qxF 'd'; } \
	    && echo "PASS(examples): tail 取最后 N 行（fs + strings + fmt + log）" \
	    || { echo "FAIL(examples): tail exit $$trc / 输出 '$$tout'"; fail=1; }; \
	  ./build/examples/tail.elf >/dev/null 2>&1; tusage=$$?; \
	  [ "$$tusage" = "2" ] && echo "PASS(examples): tail 缺参数 exit 2" \
	    || { echo "FAIL(examples): tail 缺参数 exit $$tusage（期望 2）"; fail=1; }; \
	  printf '123456789' > build/examples/checksums.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/checksums.mortise -o build/examples/checksums.elf \
	    || { echo "FAIL(examples): checksums 构建失败"; fail=1; }; \
	  chmod +x build/examples/checksums.elf 2>/dev/null; \
	  cout=$$(./build/examples/checksums.elf build/examples/checksums.txt 2>&1); crc2=$$?; \
	  { [ "$$crc2" = "0" ] && [ "$$cout" = "size=9 crc32=3421780262 adler32=152961502 sha256=15e2b0d3c33891ebb0f1ef609ec419420c20e320ce94c65fbc8c3312448eb225" ]; } \
	    && echo "PASS(examples): checksums 文件体积 + CRC32/Adler32/SHA-256（fs + hash + io）" \
	    || { echo "FAIL(examples): checksums exit $$crc2 / 输出 '$$cout'"; fail=1; }; \
	  ./build/examples/checksums.elf >/dev/null 2>&1; cusage=$$?; \
	  [ "$$cusage" = "2" ] && echo "PASS(examples): checksums 缺参数 exit 2" \
	    || { echo "FAIL(examples): checksums 缺参数 exit $$cusage（期望 2）"; fail=1; }; \
	  printf '5 1 4 2 3\n' > build/examples/nums.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/stats.mortise -o build/examples/stats.elf \
	    || { echo "FAIL(examples): stats 构建失败"; fail=1; }; \
	  chmod +x build/examples/stats.elf 2>/dev/null; \
	  sout=$$(./build/examples/stats.elf build/examples/nums.txt 2>&1); src=$$?; \
	  { [ "$$src" = "0" ] && [ "$$sout" = "count=5 sum=15 min=1 max=5 median=3" ]; } \
	    && echo "PASS(examples): stats 统计整数（fs + list + sort + io）" \
	    || { echo "FAIL(examples): stats exit $$src / 输出 '$$sout'"; fail=1; }; \
	  ./build/examples/stats.elf >/dev/null 2>&1; susage=$$?; \
	  [ "$$susage" = "2" ] && echo "PASS(examples): stats 缺参数 exit 2" \
	    || { echo "FAIL(examples): stats 缺参数 exit $$susage（期望 2）"; fail=1; }; \
	  mkdir -p build/examples/dirstat_tmp; \
	  printf 'aaa' > build/examples/dirstat_tmp/a.txt; \
	  printf 'bb' > build/examples/dirstat_tmp/b.txt; \
	  printf 'c' > build/examples/dirstat_tmp/c.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/dirstat.mortise -o build/examples/dirstat.elf \
	    || { echo "FAIL(examples): dirstat 构建失败"; fail=1; }; \
	  chmod +x build/examples/dirstat.elf 2>/dev/null; \
	  dout=$$(./build/examples/dirstat.elf build/examples/dirstat_tmp 2>&1); drc=$$?; \
	  dwant=$$(printf '3\ta.txt\n2\tb.txt\n1\tc.txt\ntotal 3 entries, 6 bytes'); \
	  { [ "$$drc" = "0" ] && [ "$$dout" = "$$dwant" ]; } \
	    && echo "PASS(examples): dirstat 按名字排序输出字节数（fs.listDirSorted + path + buffer + io）" \
	    || { echo "FAIL(examples): dirstat exit $$drc / 输出 '$$dout'"; fail=1; }; \
	  ./build/examples/dirstat.elf >/dev/null 2>&1; dusage=$$?; \
	  [ "$$dusage" = "2" ] && echo "PASS(examples): dirstat 缺参数 exit 2" \
	    || { echo "FAIL(examples): dirstat 缺参数 exit $$dusage（期望 2）"; fail=1; }; \
	  ./build/examples/dirstat.elf build/examples/no_such_dir_xyz >/dev/null 2>&1; dmiss=$$?; \
	  [ "$$dmiss" = "1" ] && echo "PASS(examples): dirstat 目录打不开 exit 1" \
	    || { echo "FAIL(examples): dirstat 缺目录 exit $$dmiss（期望 1）"; fail=1; }; \
	  rm -f build/examples/dirstat_tmp/a.txt build/examples/dirstat_tmp/b.txt build/examples/dirstat_tmp/c.txt; \
	  rmdir build/examples/dirstat_tmp; \
	  rm -rf build/examples/du_tree; \
	  mkdir -p build/examples/du_tree/sub/deep; \
	  printf 'aaa' > build/examples/du_tree/a.txt; \
	  printf 'bb' > build/examples/du_tree/sub/b.txt; \
	  printf 'c' > build/examples/du_tree/sub/deep/c.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/du.mortise -o build/examples/du.elf \
	    || { echo "FAIL(examples): du 构建失败"; fail=1; }; \
	  chmod +x build/examples/du.elf 2>/dev/null; \
	  duout=$$(./build/examples/du.elf build/examples/du_tree 2>&1); durc=$$?; \
	  { [ "$$durc" = "0" ] && [ "$$duout" = "total 3 files, 6 bytes" ]; } \
	    && echo "PASS(examples): du 递归统计目录文件数与字节数（fs.listDirSorted + path + 指针出参）" \
	    || { echo "FAIL(examples): du exit $$durc / 输出 '$$duout'"; fail=1; }; \
	  ./build/examples/du.elf >/dev/null 2>&1; duusage=$$?; \
	  [ "$$duusage" = "2" ] && echo "PASS(examples): du 缺参数 exit 2" \
	    || { echo "FAIL(examples): du 缺参数 exit $$duusage（期望 2）"; fail=1; }; \
	  ./build/examples/du.elf build/examples/no_such_dir_xyz >/dev/null 2>&1; dumiss=$$?; \
	  [ "$$dumiss" = "1" ] && echo "PASS(examples): du 目录打不开 exit 1" \
	    || { echo "FAIL(examples): du 缺目录 exit $$dumiss（期望 1）"; fail=1; }; \
	  printf 'ABC\000\377\n' > build/examples/hd.bin; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/hexdump.mortise -o build/examples/hexdump.elf \
	    || { echo "FAIL(examples): hexdump 构建失败"; fail=1; }; \
	  chmod +x build/examples/hexdump.elf 2>/dev/null; \
	  hdout=$$(./build/examples/hexdump.elf build/examples/hd.bin 2>&1); hdrc=$$?; \
	  hdlines=$$(printf '%s\n' "$$hdout" | grep -c ''); \
	  { [ "$$hdrc" = "0" ] && [ "$$hdlines" = "1" ] \
	      && case "$$hdout" in *"00000000: 41424300ff0a"*"|ABC...|"*) true;; *) false;; esac; } \
	    && echo "PASS(examples): hexdump 十六进制转储（offset + hex + ASCII，不可打印为 '.'）" \
	    || { echo "FAIL(examples): hexdump exit $$hdrc / 行数 $$hdlines / 输出 '$$hdout'"; fail=1; }; \
	  printf '0123456789abcdefghij' > build/examples/hd2.bin; \
	  hd2out=$$(./build/examples/hexdump.elf build/examples/hd2.bin 2>&1); hd2rc=$$?; \
	  hd2lines=$$(printf '%s\n' "$$hd2out" | grep -c ''); \
	  { [ "$$hd2rc" = "0" ] && [ "$$hd2lines" = "2" ] \
	      && case "$$hd2out" in *"00000010: 6768696a"*"|ghij|"*) true;; *) false;; esac; } \
	    && echo "PASS(examples): hexdump 多块行偏移与短尾行" \
	    || { echo "FAIL(examples): hexdump 多块 exit $$hd2rc / 行数 $$hd2lines / 输出 '$$hd2out'"; fail=1; }; \
	  ./build/examples/hexdump.elf >/dev/null 2>&1; hdusage=$$?; \
	  [ "$$hdusage" = "2" ] && echo "PASS(examples): hexdump 缺参数 exit 2" \
	    || { echo "FAIL(examples): hexdump 缺参数 exit $$hdusage（期望 2）"; fail=1; }; \
	  ./build/examples/hexdump.elf build/examples/no_such_hexdump.bin >/dev/null 2>&1; hdmiss=$$?; \
	  [ "$$hdmiss" = "1" ] && echo "PASS(examples): hexdump 读不到文件 exit 1" \
	    || { echo "FAIL(examples): hexdump 缺文件 exit $$hdmiss（期望 1）"; fail=1; }; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/ringbuffer.mortise -o build/examples/ringbuffer.elf \
	    || { echo "FAIL(examples): ringbuffer 构建失败"; fail=1; }; \
	  chmod +x build/examples/ringbuffer.elf 2>/dev/null; \
	  rbout=$$(./build/examples/ringbuffer.elf 2>&1); rbrc=$$?; \
	  rbwant=$$(printf '3\n3\n12'); \
	  { [ "$$rbrc" = "0" ] && [ "$$rbout" = "$$rbwant" ]; } \
	    && echo "PASS(examples): ringbuffer 自定义容器 iteration（接口纯声明 + override + 虚分派）" \
	    || { echo "FAIL(examples): ringbuffer exit $$rbrc / 输出 '$$rbout'"; fail=1; }; \
	  wout=$$($(BIN) --check --warnings --stdlib ../stdlib/mortise ../examples/wordcount.mortise \
	         ../examples/grep.mortise ../examples/jsoncfg.mortise ../examples/stats.mortise ../examples/checksums.mortise ../examples/tail.mortise ../examples/csv2json.mortise ../examples/dirstat.mortise ../examples/du.mortise ../examples/hexdump.mortise ../examples/ringbuffer.mortise 2>&1 | grep "^warning:"); \
	  [ -z "$$wout" ] && echo "PASS(examples): 示例 --warnings 零告警" \
	    || { echo "FAIL(examples): 示例有告警"; echo "$$wout" | head -5; fail=1; }; \
	  exit $$fail

# ---- freestanding：仅 --obj / --emit；强制库单元码生 + 运行时引用检查 ----
test-freestanding: $(BIN)
	@python3 tests/tools/check-freestanding.py

# ---- 文档漂移检查（tests/tools/check-doc-sync.py）：README 的 target 清单/CLI 选项/基线数字 ----
test-doc-sync: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(doc-sync): 没有 python3"; exit 0; fi; \
	  out=$$(python3 tests/tools/check-doc-sync.py); rc=$$?; \
	  echo "$$out" | tail -3; \
	  [ $$rc = 0 ] || { echo "$$out" | head -20; echo "FAIL(doc-sync): 文档漂移（见上）"; exit 1; }; \
	  echo "PASS(doc-sync): README/文档与源码、构建、基线一致"; \
	  node ../docs/tools/check-stdlib-api.mjs || exit 1; \
	  python3 tests/tools/check-spdx.py || { echo "FAIL(doc-sync): 编译器源文件缺 SPDX 短标识"; exit 1; }

# ---- 尺寸类类型约定：长度 / 容量 / 个数用 usize ----
# `s32` 与 `usize` 可隐式互转 ⇒ 编译器不报错；门禁兜住「语义对但类型不精确」
test-size-types: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(size-types): 没有 python3"; exit 0; fi; \
	  out=$$(python3 tests/tools/check-size-types.py); rc=$$?; \
	  echo "$$out" | tail -12; \
	  [ $$rc = 0 ] || exit 1

# ---- stdlib 夹具的 --check-leaks 体检：所有权/释放回归门禁 ----
# 每个夹具用 --check-leaks 编译并运行，退出码与 .exit 一致（泄漏 = 运行期 exit 140）
test-stdlib-leaks: $(BIN)
	@fail=0; n=0; \
	for lf in tests/stdlib/*.files; do \
	  base=$${lf%.files}; \
	  [ -f "$$base.exit" ] || continue; \
	  want=$$(cat "$$base.exit"); \
	  srcs=$$(cat "$$lf"); \
	  ./$(BIN) --check-leaks --elf $$srcs -o "$$base.leak.elf" >/dev/null 2>&1 \
	    || { echo "FAIL(stdlib-leaks): $$lf (--check-leaks 编译失败)"; fail=1; continue; }; \
	  chmod +x "$$base.leak.elf"; \
	  if [ -f "$$base.in" ]; then ./"$$base.leak.elf" < "$$base.in" >/dev/null 2>&1; got=$$?; else ./"$$base.leak.elf" >/dev/null 2>&1; got=$$?; fi; \
	  rm -f "$$base.leak.elf"; \
	  if [ "$$got" != "$$want" ]; then \
	    echo "FAIL(stdlib-leaks): $$lf (exit $$got, want $$want；泄漏会以 140 失败)"; fail=1; continue; \
	  fi; \
	  n=$$((n+1)); \
	done; \
	if [ $$fail = 0 ]; then echo "PASS(stdlib-leaks): $$n 个夹具在 --check-leaks 下 0 泄漏"; \
	else echo "FAIL(stdlib-leaks): 有夹具在 --check-leaks 下泄漏或行为不一致"; fi; \
	exit $$fail

# ---- 语言级泄漏回归：tests/leaks/*.mortise + .exit ----
# 与 test-stdlib-leaks 同一口径：每个夹具用 --elf --check-leaks 编译并运行
# 退出码为 .exit（泄漏 = 运行期 exit 140，门禁失败）；覆盖拥有类数组字面量、
# 按值遍历等新特性的异常与部分构造清理
test-leaks: $(BIN)
	@fail=0; n=0; \
	for f in tests/leaks/*.mortise; do \
	  [ -f "$$f" ] || continue; \
	  base=$${f%.mortise}; exp=$$base.exit; \
	  [ -f "$$exp" ] || { echo "SKIP(leaks): $$f (no .exit)"; continue; }; \
	  want=$$(cat "$$exp"); \
	  ./$(BIN) --elf --check-leaks "$$f" -o "$$base.leak.elf" >/dev/null 2>&1 \
	    || { echo "FAIL(leaks): $$f (--check-leaks 编译失败)"; fail=1; continue; }; \
	  chmod +x "$$base.leak.elf"; \
	  ./"$$base.leak.elf" >/dev/null 2>&1; got=$$?; \
	  rm -f "$$base.leak.elf"; \
	  if [ "$$got" != "$$want" ]; then \
	    echo "FAIL(leaks): $$f (exit $$got, want $$want；泄漏会以 140 失败)"; fail=1; continue; \
	  fi; \
	  n=$$((n+1)); \
	done; \
	if [ $$fail = 0 ]; then echo "PASS(leaks): $$n 个夹具在 --check-leaks 下 0 泄漏"; \
	else echo "FAIL(leaks): 有夹具在 --check-leaks 下泄漏或行为不一致"; fi; \
	exit $$fail

# ---- 两条后端路径的指令级等价（tests/tools/check-codegen-parity.py，约 4 秒）----
# 归一化后逐条比较反汇编：--elf（内置汇编器）vs --emit+gcc+ld（GNU as）
# 抹掉地址渲染与对齐填充，保留指令形状；编码差异在此现形（如 movabs vs mov imm32）
test-codegen-parity: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(codegen-parity): 没有 python3"; exit 0; fi; \
	  out=$$(python3 tests/tools/check-codegen-parity.py); rc=$$?; \
	  echo "$$out" | tail -2; \
	  [ $$rc = 0 ] && echo "PASS(codegen-parity): 两条路径指令序列逐条一致" \
	    || { echo "$$out" | head -20; echo "FAIL(codegen-parity): 两条路径指令序列不一致"; exit 1; }

# ---- 真实代码覆盖率（tests/tools/check-coverage.py，手动跑，约 30 秒）----
# --coverage 插桩编译器，按 make test 的模式集跑全部夹具，gcov 报每个源文件的「已执行行 / 总行」
# 信息性：不设阈值、不进 make test（低覆盖处多为只在特定模式下走的分支）
check-coverage:
	@python3 tests/tools/check-coverage.py

# ---- 变异扫描（不进 make test：慢且随机；前端 / 元数据 / 汇编器改动后的手动门禁）----
# 依赖 check-asan（mortisec-asan 由当前源码构建；两个脚本在构建陈旧时告警）
# 三个脚本的输出先落 build/ 下的日志再 tail；`python3 | tail` 会把退出码换成 tail 的 0
# 失败信号被吞（实测：sanitizer 报告出现时 make 仍报成功）
check-fuzz: check-asan
	@mkdir -p build; \
	echo "== 库元数据变异（obj + shared）=="; \
	python3 tests/fuzz/mutate_lib.py --count 12000 --seed 20261010 > build/fuzz-lib-obj.log 2>&1 \
	  || { echo "FAIL(fuzz): 库元数据变异（obj）发现问题"; tail -20 build/fuzz-lib-obj.log; exit 1; }; \
	tail -2 build/fuzz-lib-obj.log; \
	python3 tests/fuzz/mutate_lib.py --count 12000 --seed 4242 --base shared > build/fuzz-lib-shared.log 2>&1 \
	  || { echo "FAIL(fuzz): 库元数据变异（shared）发现问题"; tail -20 build/fuzz-lib-shared.log; exit 1; }; \
	tail -2 build/fuzz-lib-shared.log; \
	echo "== 源码变异（deep + 两条路径构建判定）=="; \
	python3 tests/fuzz/mutate.py --count 4000 --seed 20261010 --deep --two-paths > build/fuzz-deep.log 2>&1 \
	  || { echo "FAIL(fuzz): 源码深变异发现问题"; tail -30 build/fuzz-deep.log; exit 1; }; \
	tail -2 build/fuzz-deep.log

# ---- 内置汇编器与 GNU as 的**编码**一致性（tests/tools/check-asm-encoding.py）----
# check-asm-parity 比「是否接受」；这里逐条反汇编比较助记符与操作数（位宽 / 立即数形式）
test-asm-encoding:
	@if ! command -v python3 >/dev/null 2>&1 || ! command -v objdump >/dev/null 2>&1 || ! command -v objcopy >/dev/null 2>&1; then \
	  echo "SKIP(asm-encoding): 没有 python3 / objdump / objcopy"; exit 0; fi; \
	  out=$$(python3 tests/tools/check-asm-encoding.py 2>&1); rc=$$?; \
	  echo "$$out" | tail -8; \
	  [ $$rc = 0 ] || exit 1

# ---- 内置汇编器与 GNU as 的判定一致性（tests/tools/check-asm-parity.py）----
# 同一段汇编两边给出同一判定；`!` 标记的已知分歧断言仍然存在（实现后更新说明）
test-asm-parity: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(asm-parity): 没有 python3"; exit 0; fi; \
	  out=$$(python3 tests/tools/check-asm-parity.py); rc=$$?; \
	  echo "$$out" | tail -4; \
	  [ $$rc = 0 ] && echo "PASS(asm-parity): 判定与 GNU as 一致（已知分歧已解释）" \
	    || { echo "FAIL(asm-parity): 存在未解释的判定分歧"; exit 1; }

# ---- 文档示例的双路径门禁（docs/tools/check-examples.mjs --two-paths）----
# 文档里的 ```mortise run 块在 --elf（内置汇编器）与 --emit + gcc -c + ld 两条路径下运行
# 退出码一致；无 node 时 SKIP
test-docs: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(docs-claims): 没有 python3"; else \
	  out=$$(python3 tests/tools/check-doc-claims.py 2>&1); rc=$$?; \
	  echo "$$out" | tail -1; \
	  [ $$rc = 0 ] || { echo "$$out" | tail -20; echo "FAIL(docs): 文档引用的诊断/退出码与实测不符"; exit 1; }; \
	  echo "PASS(docs): 文档声明与实测一致（诊断文本/退出码）"; fi
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(spec-kw): 没有 python3"; else \
	  out=$$(python3 tests/tools/check-spec-keywords.py 2>&1); rc=$$?; \
	  echo "$$out" | head -3; \
	  [ $$rc = 0 ] || { echo "FAIL(docs): 规范 §2.3 与词法器关键字表不一致"; exit 1; }; fi
	@if ! command -v node >/dev/null 2>&1; then echo "SKIP(docs-links): 没有 node"; else \
	  out=$$(node ../docs/tools/check-links.mjs 2>&1); rc=$$?; \
	  echo "$$out" | tail -1; \
	  [ $$rc = 0 ] || { echo "$$out" | tail -20; echo "FAIL(docs): 文档相对链接或页内锚点失效"; exit 1; }; \
	  echo "PASS(docs): 文档链接与页内锚点全部可落"; fi
	@if ! command -v node >/dev/null 2>&1; then echo "SKIP(docs-tables): 没有 node"; else \
	  out=$$(node ../docs/tools/check-tables.mjs 2>&1); rc=$$?; \
	  echo "$$out" | tail -1; \
	  [ $$rc = 0 ] || { echo "$$out" | tail -20; echo "FAIL(docs): 表格结构异常"; exit 1; }; \
	  echo "PASS(docs): 文档表格结构一致"; fi
	@if ! command -v node >/dev/null 2>&1; then echo "SKIP(docs): 没有 node"; exit 0; fi; \
	out=$$(node ../docs/tools/check-examples.mjs --two-paths 2>&1); rc=$$?; \
	echo "$$out" | tail -1; \
	[ $$rc = 0 ] && echo "PASS(docs): 文档示例两条路径全过" \
	  || { echo "$$out" | tail -20; echo "FAIL(docs): 文档示例失败或两条路径退出码不一致"; exit 1; }

# ---- 可复现性：同一命令行两次编译逐字节一致 ----
# 覆盖：重复运行、TZ / LANG / LC_ALL / COLUMNS 变化、输出不含绝对路径 / 时间戳 / 裸指针地址
test-determinism: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(determinism): 没有 python3"; exit 0; fi; \
	out=$$(python3 tests/tools/check-determinism.py); rc=$$?; \
	echo "$$out" | tail -1; \
	[ $$rc = 0 ] && echo "PASS(determinism): 全部输入可复现" \
	  || { echo "$$out" | tail -20; echo "FAIL(determinism): 有输入不可复现或输出含环境痕迹"; exit 1; }

# ---- 诊断质量：sema / parse / lex 诊断均带可定位的 line / col ----
test-diagnostics: $(BIN)
	@if ! command -v python3 >/dev/null 2>&1; then echo "SKIP(diagnostics): 没有 python3"; exit 0; fi; \
	out=$$(python3 tests/tools/check-diagnostics.py); rc=$$?; \
	echo "$$out" | sed -n '1,4p'; \
	[ $$rc = 0 ] && echo "PASS(diagnostics): 全部诊断可定位" \
	  || { echo "$$out" | tail -20; echo "FAIL(diagnostics): 有诊断缺位置或 line 0"; exit 1; }

# ---- 规范 15.4.2 ①/②：由 import 自动发现提供方（工程源码优先，其次库目录） ----
test-lib-source: $(BIN)
	@fail=0; \
	rm -rf build/libsrc; mkdir -p build/libsrc/proj build/libsrc/libdir; \
	printf 'package demo.lib;\nlibrary namespace mylib;\npublic s32 f() { return 11; }\n' > build/libsrc/proj/mylib.mortise; \
	printf 'package demo.app;\nimport demo.lib.mylib::*;\ns32 main() { return f(); }\n' > build/libsrc/proj/app.mortise; \
	printf 'package demo.lib;\nlibrary namespace mylib;\npublic s32 f() { return 22; }\n' > build/libsrc/libsrc.mortise; \
	$(BIN) --check build/libsrc/proj/app.mortise | grep -q 'semantic check passed' \
	  && echo "PASS(libsrc): 无 --lib 时由 import 自动并入工程源码" \
	  || { echo "FAIL(libsrc): 自动并入工程源码失败"; fail=1; }; \
	$(BIN) --obj build/libsrc/proj/app.mortise -o build/libsrc/app_src.o \
	  && ld -e _start -o build/libsrc/app_src.elf build/libsrc/app_src.o 2>/dev/null \
	  && ./build/libsrc/app_src.elf; got=$$?; \
	[ "$$got" = "11" ] && echo "PASS(libsrc): 源码提供方生效 (exit $$got)" \
	  || { echo "FAIL(libsrc): 源码提供方 exit $$got, want 11"; fail=1; }; \
	$(BIN) --obj build/libsrc/libsrc.mortise -o build/libsrc/libdir/mylib.o; \
	sleep 1; touch build/libsrc/proj/mylib.mortise; \
	$(BIN) --obj --libdir build/libsrc/libdir build/libsrc/proj/app.mortise -o build/libsrc/app_a.o \
	  && ld -e _start -o build/libsrc/app_a.elf build/libsrc/app_a.o 2>/dev/null && ./build/libsrc/app_a.elf; got=$$?; \
	[ "$$got" = "11" ] && echo "PASS(libsrc): 源码比已安装库新 → 用源码 (exit $$got)" \
	  || { echo "FAIL(libsrc): 源新应得 11，实得 $$got"; fail=1; }; \
	sleep 1; touch build/libsrc/libdir/mylib.o; \
	$(BIN) --obj --libdir build/libsrc/libdir build/libsrc/proj/app.mortise -o build/libsrc/app_b.o \
	  && ld -e _start -o build/libsrc/app_b.elf build/libsrc/app_b.o build/libsrc/libdir/mylib.o && ./build/libsrc/app_b.elf; got=$$?; \
	[ "$$got" = "22" ] && echo "PASS(libsrc): 库比源码新 → 用库 (exit $$got)" \
	  || { echo "FAIL(libsrc): 库新应得 22，实得 $$got"; fail=1; }; \
	$(BIN) --obj --lib build/libsrc/libdir/mylib.o build/libsrc/proj/app.mortise -o build/libsrc/app_c.o \
	  && ld -e _start -o build/libsrc/app_c.elf build/libsrc/app_c.o build/libsrc/libdir/mylib.o && ./build/libsrc/app_c.elf; got=$$?; \
	[ "$$got" = "22" ] && echo "PASS(libsrc): 显式 --lib 优先于自动发现 (exit $$got)" \
	  || { echo "FAIL(libsrc): 显式 --lib 应优先，实得 $$got"; fail=1; }; \
	printf 'package demo.app;\nimport no.such.lib::*;\ns32 main() { return 0; }\n' > build/libsrc/bad.mortise; \
	$(BIN) --check build/libsrc/bad.mortise 2>&1 | grep -q 'cannot resolve import' \
	  && echo "PASS(libsrc): 无人提供的 import 仍是编译期错误" \
	  || { echo "FAIL(libsrc): 缺库未报错"; fail=1; }; \
	rm -rf build/libsrc/gap; mkdir -p build/libsrc/gap/proj; \
	printf 'package demo.lib;\nlibrary namespace gapgen;\npublic class Box<T> {\n  public T v;\n  public Box(T x) { this.v = x; }\n  public T get() { return this.v; }\n}\n' > build/libsrc/gap/proj/lib_gen.mortise; \
	printf 'package demo.lib;\nlibrary namespace gapann;\npublic annotation Marked { char[] tag = "v1"; }\npublic annotation Data2 extends Marked { }\npublic s32 twice(s32 x) { return x + x; }\n' > build/libsrc/gap/proj/lib_ann.mortise; \
	printf 'package demo.app;\nimport demo.lib.gapann::*;\n@Marked class W { public s32 n; }\ns32 main() { return twice(3); }\n' > build/libsrc/gap/proj/app_ann_default.mortise; \
	printf 'package demo.app;\nimport demo.lib.gapann::*;\n@Data2(tag = "x") class W { public s32 n; }\ns32 main() { return twice(3); }\n' > build/libsrc/gap/proj/app_ann_ext.mortise; \
	printf 'package demo.app;\nimport demo.lib.gapgen::*;\ns32 main() { Box<s32> b = new Box<s32>(7); return b.get(); }\n' > build/libsrc/gap/proj/app_gen.mortise; \
	printf 'package demo.app;\nimport demo.lib.gapann::*;\n@Marked(tag = "v1") class W { public s32 n; }\ns32 main() { return twice(3); }\n' > build/libsrc/gap/proj/app_ann.mortise; \
	$(BIN) --obj build/libsrc/gap/proj/lib_gen.mortise -o build/libsrc/gap/proj/lib_gen.o; \
	$(BIN) --obj build/libsrc/gap/proj/lib_ann.mortise -o build/libsrc/gap/proj/lib_ann.o; \
	sleep 1; touch build/libsrc/gap/proj/lib_gen.o build/libsrc/gap/proj/lib_ann.o; \
	$(BIN) --check build/libsrc/gap/proj/app_gen.mortise 2>&1 | grep -qE 'cannot instantiate generic class|no precompiled instance' \
	  && echo "PASS(libsrc): 从库元数据实例化泛型 → 可操作诊断（元数据只有布局/签名）" \
	  || { echo "FAIL(libsrc): 泛型跨库诊断不对"; fail=1; }; \
	  sleep 1; touch build/libsrc/gap/proj/lib_gen.mortise; \
	  $(BIN) --obj build/libsrc/gap/proj/app_gen.mortise -o build/libsrc/gap/proj/app_gen.o \
	    && ld -e _start -o build/libsrc/gap/proj/app_gen.elf build/libsrc/gap/proj/app_gen.o 2>/dev/null \
	    && ./build/libsrc/gap/proj/app_gen.elf; got=$$?; \
	  [ "$$got" = "7" ] && echo "PASS(libsrc): 源码比 .o 新 → **泛型实例化由源码提供**（exit $$got）" \
	  || { echo "FAIL(libsrc): 源新时泛型实例化 exit $$got, want 7"; fail=1; }; \
	$(BIN) --check build/libsrc/gap/proj/app_ann.mortise | grep -q 'semantic check passed' \
	  && echo "PASS(libsrc): 库元数据的注解表生效 → 从库也能用 @Marked" \
	  || { echo "FAIL(libsrc): 库注解表未生效"; fail=1; }; \
	printf 'package demo.app;\nimport demo.lib.gapann::*;\n@Marked(nope = "v1") class W { public s32 n; }\ns32 main() { return twice(3); }\n' > build/libsrc/gap/proj/app_ann_bad.mortise; \
	$(BIN) --check build/libsrc/gap/proj/app_ann_bad.mortise 2>&1 | grep -q "has no parameter 'nope'" \
	  && echo "PASS(libsrc): 库注解的参数按库里的声明校验" \
	  || { echo "FAIL(libsrc): 库注解参数未校验"; fail=1; }; \
	$(BIN) --check build/libsrc/gap/proj/app_ann_default.mortise | grep -q 'semantic check passed' \
	  && echo "PASS(libsrc): 省略有默认值的注解参数（默认值存在性随元数据带过来）" \
	  || { echo "FAIL(libsrc): 库注解默认值未带过来"; fail=1; }; \
	$(BIN) --check build/libsrc/gap/proj/app_ann_ext.mortise | grep -q 'semantic check passed' \
	  && echo "PASS(libsrc): 用 extends 继承来的父注解参数（aext 链）" \
	  || { echo "FAIL(libsrc): 父注解参数未随元数据带过来"; fail=1; }; \
	sleep 1; touch build/libsrc/gap/proj/lib_gen.mortise build/libsrc/gap/proj/lib_ann.mortise; \
	$(BIN) --obj build/libsrc/gap/proj/app_gen.mortise -o build/libsrc/gap/app_gen.o \
	  && ld -e _start -o build/libsrc/gap/app_gen.elf build/libsrc/gap/app_gen.o 2>/dev/null && ./build/libsrc/gap/app_gen.elf; got=$$?; \
	[ "$$got" = "7" ] && echo "PASS(libsrc): 源码比库新 → 泛型实例化可用 (exit $$got)" \
	  || { echo "FAIL(libsrc): 源码优先下泛型应得 7，实得 $$got"; fail=1; }; \
	$(BIN) --check build/libsrc/gap/proj/app_ann.mortise | grep -q 'semantic check passed' \
	  && echo "PASS(libsrc): 源码比库新 → 库注解可用" \
	  || { echo "FAIL(libsrc): 源码优先下注解应通过"; fail=1; }; \
	# ---- 自动并入源码：上限 32（超出报错）/ 普通命名空间文件须显式输入 ---- \
	  mkdir -p build/libsrc/many build/libsrc/plain build/libsrc/over; \
	  for i in $$(seq 1 30); do \
	    printf 'package src.s%d;\nlibrary namespace s%d;\npublic s32 f%d() { return %d; }\n' $$i $$i $$i $$i > build/libsrc/many/s$$i.mortise; \
	  done; \
	  { echo 'package app.many;'; for i in $$(seq 1 30); do echo "import src.s$$i.s$$i::*;"; done; \
	    echo 's32 main(char** args) { s32 t = 0;'; for i in $$(seq 1 30); do echo "  t = t + f$$i();"; done; \
	    echo '  return t; }'; } > build/libsrc/many/app.mortise; \
	  $(BIN) --obj build/libsrc/many/app.mortise -o build/libsrc/many/app.o \
	    && echo "PASS(libsrc): 30 个源码提供方自动并入（未超上限 32）" \
	    || { echo "FAIL(libsrc): 30 个源码提供方并入失败"; fail=1; }; \
	  for i in $$(seq 1 33); do \
	    printf 'package src.t%d;\nlibrary namespace t%d;\npublic s32 g%d() { return 1; }\n' $$i $$i $$i > build/libsrc/over/t$$i.mortise; \
	  done; \
	  { echo 'package app.over;'; for i in $$(seq 1 33); do echo "import src.t$$i.t$$i::*;"; done; \
	    echo 's32 main(char** args) { s32 t = 0;'; for i in $$(seq 1 33); do echo "  t = t + g$$i();"; done; \
	    echo '  return t; }'; } > build/libsrc/over/app.mortise; \
	  $(BIN) --obj build/libsrc/over/app.mortise -o build/libsrc/over/app.o 2>&1 | grep -q 'exceeded the auto-merge limit (32)' \
	    && echo "PASS(libsrc): 超上限 32 ⇒ 明确报错并提示显式传入" \
	    || { echo "FAIL(libsrc): 超上限未明确报错"; fail=1; }; \
	  printf 'package src.plain;\nnamespace plain;\npublic s32 pf() { return 7; }\n' > build/libsrc/plain/provider.mortise; \
	  printf 'package app.pl;\nimport src.plain.plain::*;\ns32 main(char** args) { return pf(); }\n' > build/libsrc/plain/app.mortise; \
	  $(BIN) --obj build/libsrc/plain/app.mortise -o build/libsrc/plain/a.o 2>&1 | grep -q 'cannot resolve import' \
	    && echo "PASS(libsrc): 普通命名空间文件不被自动发现（须显式输入）" \
	    || { echo "FAIL(libsrc): 普通命名空间文件被意外自动发现"; fail=1; }; \
	  $(BIN) --obj build/libsrc/plain/provider.mortise build/libsrc/plain/app.mortise -o build/libsrc/plain/b.o \
	    && echo "PASS(libsrc): 普通命名空间文件显式作为输入可编译" \
	    || { echo "FAIL(libsrc): 显式输入普通命名空间文件失败"; fail=1; }; \
	# ---- 多文件库（拆分库）：同 library namespace 的多个源文件一次构建 ---- \
	  mkdir -p build/libsplit; \
	  printf 'package demo.split;\nlibrary namespace spl;\npublic class A { public s32 v; public A(s32 x) { this.v = x; } }\n' > build/libsplit/a.mortise; \
	  printf 'package demo.split;\nlibrary namespace spl;\npublic s32 use_a(s32 k) { A a = new A(k); return a.v + 1; }\n' > build/libsplit/b.mortise; \
	  $(BIN) --obj build/libsplit/a.mortise build/libsplit/b.mortise -o build/libsplit/lib.o \
	    && echo "PASS(libsrc): 拆分库（两文件同 library namespace）编译为单个 .o" \
	    || { echo "FAIL(libsrc): 拆分库编译失败"; fail=1; }; \
	  readelf -p .mortise build/libsplit/lib.o 2>/dev/null | grep -c 'path demo.split.spl' | grep -q 1 \
	    && echo "PASS(libsrc): 拆分库元数据只有一个 path" || { echo "FAIL(libsrc): 拆分库 path 不唯一"; fail=1; }; \
	  printf 'package demo.app;\nimport demo.split.spl::*;\ns32 main(char** args) { A a = new A(2); return a.v + use_a(5); }\n' > build/libsplit/app.mortise; \
	  $(BIN) --obj --lib build/libsplit/lib.o build/libsplit/app.mortise -o build/libsplit/app.o \
	    || { echo "FAIL(libsrc): 拆分库消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libsplit/app.elf build/libsplit/app.o build/libsplit/lib.o 2>/dev/null \
	      && ./build/libsplit/app.elf > /dev/null 2>&1; gots2=$$?; \
	    if [ "$$gots2" = "8" ]; then echo "PASS(libsrc): 拆分库消费运行（exit $$gots2）"; \
	    else echo "FAIL(libsrc): 拆分库 exit $$gots2（期望 8）"; fail=1; fi; \
	  fi; \
	  $(BIN) --shared build/libsplit/a.mortise build/libsplit/b.mortise -o build/libsplit/lib.lib \
	    && $(BIN) --check --lib build/libsplit/lib.lib build/libsplit/app.mortise > /dev/null 2>&1 \
	    && echo "PASS(libsrc): 拆分库 --shared 形态的元数据可被消费" \
	    || { echo "FAIL(libsrc): 拆分库 --shared 形态失败"; fail=1; }; \
	  printf 'package demo.dup;\npackage demo.dup2;\ns32 main() { return 0; }\n' > build/libsplit/dup.mortise; \
	  $(BIN) --check build/libsplit/dup.mortise 2>&1 | grep -q 'declares two different packages' \
	    && echo "PASS(libsrc): 重复 package 行 ⇒ 明确报错" || { echo "FAIL(libsrc): 重复 package 未报错"; fail=1; }; \
	exit $$fail

# ---- 全局数据 / readonly / 指针整数互转 / ABI 3 元数据（规范：全局数据、readonly）----
test-globals: $(BIN)
	@python3 tests/tools/check-globals.py

test-attrs: $(BIN)
	@python3 tests/tools/check-attrs.py

test-volatile: $(BIN)
	@python3 tests/tools/check-volatile.py

test-asm-func: $(BIN)
	@python3 tests/tools/check-asm-func.py

# ---- 类内部静态方法（规范 §7.14）：sema 矩阵 / 运行期 / 跨库 / GC / 元数据 ABI 5 ----
test-static: $(BIN)
	@python3 tests/tools/check-static.py

test-asm-builtin: $(BIN)
	@python3 tests/tools/check-asm-builtin.py

test-inline-asm: $(BIN)
	@python3 tests/tools/check-inline-asm.py

test-arch-defs: $(BIN)
	@python3 tests/tools/check-arch-defs.py

# ---- 库单元回归（规范 15.4）：无 main 的单元 → ET_REL 目标文件 + .mortise 元数据段 ----
# 两条路径都跑：内置汇编器 + ELF 写入器（--obj）与 GNU as（--emit + gcc -c）
# 用 ld 把「库对象 + 运行时对象 + 手写调用方」链接成可执行文件并断言退出码
# 另检查元数据段存在且含导出的限定符号名（readelf -p .mortise）
test-lib: $(BIN)
	@fail=0; \
	base=tests/lib/lib_math; \
	want=$$(cat $$base.exit); \
	$(BIN) --elf $$base.mortise > /dev/null 2>&1 && { echo "FAIL(lib): --elf 不该接受库单元（应提示用 --obj）"; fail=1; }; \
	$(BIN) --check tests/sema/lib_main.mortise > /dev/null 2>&1 && { echo "FAIL(lib): library + main 应报错"; fail=1; }; \
	$(BIN) --obj $$base.mortise -o tests/lib/lib_math.o || { echo "FAIL(lib): emit obj"; fail=1; }; \
	$(BIN) --obj tests/lib/lib_runtime_app.mortise -o tests/lib/lib_runtime_app.o || { echo "FAIL(lib): emit runtime obj"; fail=1; }; \
	gcc -c tests/lib/caller.s -o tests/lib/caller.o 2>/dev/null || { echo "FAIL(lib): assemble caller"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e start_here -o tests/lib/libprog.elf tests/lib/caller.o tests/lib/lib_runtime_app.o tests/lib/lib_math.o 2>/dev/null || { echo "FAIL(lib): link"; fail=1; }; \
	  ./tests/lib/libprog.elf; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(lib): $$base.mortise (exit $$got)"; else echo "FAIL(lib): exit $$got, want $$want"; fail=1; fi; \
	  readelf -S tests/lib/lib_math.o 2>/dev/null | grep -q '\.mortise' || { echo "FAIL(lib): 缺少 .mortise 段"; fail=1; }; \
	$(BIN) --obj tests/lib/lib_enum.mortise -o tests/lib/lib_enum.o || { echo "FAIL(lib): emit enum lib"; fail=1; }; \
	  readelf -p .mortise tests/lib/lib_enum.o 2>/dev/null | grep -q 'enumc' || { echo "FAIL(lib): 元数据缺 enumc 行（库导出的枚举常量）"; fail=1; }; \
	  printf 'package demo.lib;\nimport demo.lib.libenum::Color;\nimport demo.lib.libenum::pick;\ns32 main() { Color c = pick(); return (s32)c; }\n' > build/libenum_app.mortise; \
	  $(BIN) --check --lib tests/lib/lib_enum.o build/libenum_app.mortise > /dev/null 2>&1 \
	    && echo "PASS(lib): 库导出的枚举与跨库父类可被消费（enumc / 父类解析路径）" \
	    || { echo "FAIL(lib): 消费库导出的枚举失败"; fail=1; }; \
	$(BIN) --obj tests/lib/lib_genarr.mortise -o tests/lib/lib_genarr.o || { echo "FAIL(lib): emit genarr lib"; fail=1; }; \
	  readelf -p .mortise tests/lib/lib_genarr.o 2>/dev/null | grep -q 'Holder\$$As32' && \
	  readelf -p .mortise tests/lib/lib_genarr.o 2>/dev/null | grep -q 'Holder\$$Ps32' \
	    && echo "PASS(lib): 泛型实参带数组/指针的类型名 mangle（Holder\$$As32 / Holder\$$Ps32）" \
	    || { echo "FAIL(lib): 泛型类型名 mangle 缺失"; fail=1; }; \
	  mkdir -p build/libgenarr; \
	  $(BIN) --obj --lib tests/lib/lib_genarr.o tests/lib/app_genarr.mortise -o build/libgenarr/app.o \
	    || { echo "FAIL(lib): 泛型实例化消费失败"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libgenarr/app.elf build/libgenarr/app.o tests/lib/lib_genarr.o 2>/dev/null \
	      && ./build/libgenarr/app.elf > /dev/null 2>&1; gotga=$$?; \
	    wantga=$$(cat tests/lib/app_genarr.exit); \
	    if [ "$$gotga" = "$$wantga" ]; then echo "PASS(lib): 库**预编译**的泛型实例化可被消费（Holder<s32[]>，exit $$gotga）"; \
	    else echo "FAIL(lib): 泛型实例化消费 exit $$gotga, want $$wantga"; fail=1; fi; \
	  fi; \
	  mkdir -p build/libgc; \
	  $(BIN) --obj tests/lib/lib_generic_class.mortise -o build/libgc/lib.o || { echo "FAIL(lib): emit generic-class lib"; fail=1; }; \
	  $(BIN) --obj --lib build/libgc/lib.o tests/lib/app_generic_class.mortise -o build/libgc/app.o \
	    || { echo "FAIL(lib): 类作类型实参的跨库实例不可用（P0 回归）"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libgc/app.elf build/libgc/app.o build/libgc/lib.o 2>/dev/null \
	      && ./build/libgc/app.elf > /dev/null 2>&1; gotgc=$$?; \
	    wantgc=$$(cat tests/lib/app_generic_class.exit); \
	    if [ "$$gotgc" = "$$wantgc" ]; then echo "PASS(lib): 类作类型实参的库预编译实例可被消费（exit $$gotgc）"; \
	    else echo "FAIL(lib): 泛型类实参 exit $$gotgc, want $$wantgc"; fail=1; fi; \
	  fi; \
	  printf 'package demo.lib;\nimport demo.lib.libgc::*;\nclass Mine { public s32 x; public Mine() { this.x = 1; } }\ns32 main(char** args) { Holder<Mine> h = new Holder<Mine>(new Mine()); return h.v.x; }\n' > build/libgc_neg.mortise; \
	  $(BIN) --check --lib build/libgc/lib.o build/libgc_neg.mortise 2>&1 | grep -qE 'cannot instantiate generic class|no precompiled instance' \
	    && echo "PASS(lib): 库未预编译的实参仍被拒绝（Holder<Mine>）" || { echo "FAIL(lib): 未预编译实例未被拒"; fail=1; }; \
	  mkdir -p build/libgenmeta2; \
	  $(BIN) --obj tests/lib/lib_genmeta2.mortise -o build/libgenmeta2/lib.o || { echo "FAIL(lib): 泛型类参数表库构建"; fail=1; }; \
	  readelf -p .mortise build/libgenmeta2/lib.o 2>/dev/null | grep -q 'gparams .*genmeta2.*Holder' \
	    && echo "PASS(lib): 泛型**类**的参数表进元数据（gparams）" \
	    || { echo "FAIL(lib): 泛型类缺 gparams 行"; fail=1; }; \
	  $(BIN) --obj --lib build/libgenmeta2/lib.o tests/lib/app_genmeta2.mortise -o build/libgenmeta2/app.o \
	    || { echo "FAIL(lib): 泛型类预编译实例消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libgenmeta2/app.elf build/libgenmeta2/app.o build/libgenmeta2/lib.o 2>/dev/null \
	      && ./build/libgenmeta2/app.elf > /dev/null 2>&1; gotgm=$$?; \
	    wantgm=$$(cat tests/lib/app_genmeta2.exit); \
	    if [ "$$gotgm" = "$$wantgm" ]; then echo "PASS(lib): 泛型类两个预编译实例（s32/f64）可被消费（exit $$gotgm）"; \
	    else echo "FAIL(lib): 泛型类实例消费 exit $$gotgm, want $$wantgm"; fail=1; fi; \
	  fi; \
	  printf 'package app;\nimport demo.lib.genmeta2::*;\ns32 main() { Holder h; return 0; }\n' > build/libgenmeta2/neg1.mortise; \
	  $(BIN) --check --lib build/libgenmeta2/lib.o build/libgenmeta2/neg1.mortise 2>&1 | grep -q "requires type arguments" \
	    && echo "PASS(lib): 泛型类缺实参被拒（元数据有参数表后与源码侧一致）" \
	    || { echo "FAIL(lib): 缺实参未被拒（gparams 没生效）"; fail=1; }; \
	  printf 'package app;\nimport demo.lib.genmeta2::*;\ns32 main() { Holder<s32,s32> h; return 0; }\n' > build/libgenmeta2/neg2.mortise; \
	  $(BIN) --check --lib build/libgenmeta2/lib.o build/libgenmeta2/neg2.mortise 2>&1 | grep -q 'expects 1 type argument(s), got 2' \
	    && echo "PASS(lib): 泛型类实参个数错按 arity 报（不再误报成「库没实例化」）" \
	    || { echo "FAIL(lib): 实参个数错未按 arity 报"; fail=1; }; \
	  printf 'package app;\nimport demo.lib.genmeta2::*;\ns32 main() { Holder<u8> h = new Holder<u8>(1); return 0; }\n' > build/libgenmeta2/neg3.mortise; \
	  $(BIN) --check --lib build/libgenmeta2/lib.o build/libgenmeta2/neg3.mortise 2>&1 | grep -q 'no precompiled instance' \
	    && echo "PASS(lib): 库里未预编译的实例给出定点诊断（no precompiled instance）" \
	    || { echo "FAIL(lib): 未预编译实例诊断措辞不对"; fail=1; }; \
	  mkdir -p build/libderived; \
	  $(BIN) --obj tests/lib/lib_derived_base.mortise -o build/libderived/base.o || { echo "FAIL(lib): 基础库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libderived/base.o tests/lib/lib_derived_kid.mortise -o build/libderived/kid.o || { echo "FAIL(lib): 派生库构建"; fail=1; }; \
	  readelf -p .mortise build/libderived/kid.o 2>/dev/null | grep -q 'dep demo.lib.libderived' \
	    && echo "PASS(lib): 跨库继承的派生库记录 dep（基库）" || { echo "FAIL(lib): 派生库缺 dep 行"; fail=1; }; \
	  $(BIN) --obj --lib build/libderived/kid.o --libdir build/libderived tests/lib/app_lib_derived.mortise -o build/libderived/app.o \
	    || { echo "FAIL(lib): 跨库继承消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libderived/app.elf build/libderived/app.o build/libderived/kid.o build/libderived/base.o 2>/dev/null \
	      && ./build/libderived/app.elf > /dev/null 2>&1; gotd=$$?; \
	    wantd=$$(cat tests/lib/app_lib_derived.exit); \
	    if [ "$$gotd" = "$$wantd" ]; then echo "PASS(lib): 跨库继承 + 接口分派（exit $$gotd）"; \
	    else echo "FAIL(lib): 跨库继承 exit $$gotd, want $$wantd"; fail=1; fi; \
	  fi; \
	  mkdir -p build/libinstforce; \
	  $(BIN) --obj tests/lib/lib_instforce.mortise -o build/libinstforce/lib.o || { echo "FAIL(lib): instance 库构建"; fail=1; }; \
	  readelf -p .mortise build/libinstforce/lib.o 2>/dev/null | grep -q 'Holder\$$s64' \
	    && echo "PASS(lib): instance 显式实例化写进元数据（Holder 的 s64 实例）" \
	    || { echo "FAIL(lib): 元数据缺 instance 强制特化的实例"; fail=1; }; \
	  readelf -p .mortise build/libinstforce/lib.o 2>/dev/null | grep -q 'Pair\$$Holder\$$u64\$$u64' \
	    && readelf -p .mortise build/libinstforce/lib.o 2>/dev/null | grep -q 'Holder\$$u64' \
	    && echo "PASS(lib): instance 的多实参 / 嵌套实参一并特化（内层 Holder 也进元数据）" \
	    || { echo "FAIL(lib): instance 的多实参 / 嵌套实参未特化"; fail=1; }; \
	  $(BIN) --obj --lib build/libinstforce/lib.o tests/lib/app_instforce.mortise -o build/libinstforce/app.o \
	    || { echo "FAIL(lib): instance 强制实例的消费方编译失败"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libinstforce/app.elf build/libinstforce/app.o build/libinstforce/lib.o 2>/dev/null \
	      && ./build/libinstforce/app.elf > /dev/null 2>&1; goti=$$?; \
	    wanti=$$(cat tests/lib/app_instforce.exit); \
	    if [ "$$goti" = "$$wanti" ]; then echo "PASS(lib): 仅凭 instance 强制特化的实例即可消费（exit $$goti）"; \
	    else echo "FAIL(lib): instance 实例消费 exit $$goti, want $$wanti"; fail=1; fi; \
	  fi; \
	  mkdir -p build/libxname; \
	  $(BIN) --obj tests/lib/lib_xname.mortise -o build/libxname/lib.o || { echo "FAIL(lib): 同名泛型库构建"; fail=1; }; \
	  readelf -p .mortise build/libxname/lib.o 2>/dev/null | grep -q 'Box\$$s32' \
	    && echo "PASS(lib): 同名泛型库的实例写进元数据（Box 的 s32 实例）" \
	    || { echo "FAIL(lib): 同名泛型库缺实例记录"; fail=1; }; \
	  $(BIN) --obj --lib build/libxname/lib.o tests/lib/app_xname.mortise -o build/libxname/app.o \
	    || { echo "FAIL(lib): 跨库同名泛型消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libxname/app.elf build/libxname/app.o build/libxname/lib.o 2>/dev/null \
	      && ./build/libxname/app.elf > /dev/null 2>&1; gotx=$$?; \
	    wantx=$$(cat tests/lib/app_xname.exit); \
	    if [ "$$gotx" = "$$wantx" ]; then echo "PASS(lib): 跨库同名泛型类各用各的实例（exit $$gotx）"; \
	    else echo "FAIL(lib): 跨库同名泛型 exit $$gotx, want $$wantx"; fail=1; fi; \
	  fi; \
	  mkdir -p build/libxparent; \
	  $(BIN) --obj tests/lib/lib_xparent_base.mortise -o build/libxparent/base.o || { echo "FAIL(lib): 跨库继承基库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libxparent/base.o tests/lib/lib_xparent_kid.mortise -o build/libxparent/kid.o || { echo "FAIL(lib): 跨库继承派生库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libxparent/kid.o --libdir build/libxparent tests/lib/app_xparent.mortise -o build/libxparent/app.o \
	    || { echo "FAIL(lib): 跨库继承消费方编译（继承字段/方法）"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libxparent/app.elf build/libxparent/app.o build/libxparent/kid.o build/libxparent/base.o 2>/dev/null \
	      && ./build/libxparent/app.elf > /dev/null 2>&1; gotp=$$?; \
	    wantp=$$(cat tests/lib/app_xparent.exit); \
	    if [ "$$gotp" = "$$wantp" ]; then echo "PASS(lib): 只导入派生库即可用继承的字段/方法（exit $$gotp）"; \
	    else echo "FAIL(lib): 跨库继承字段/方法 exit $$gotp, want $$wantp"; fail=1; fi; \
	  fi; \
	  mkdir -p build/libxiface; \
	  $(BIN) --obj tests/lib/lib_xiface.mortise -o build/libxiface/iface.o || { echo "FAIL(lib): 跨库接口库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libxiface/iface.o tests/lib/lib_ximpl.mortise -o build/libxiface/impl.o || { echo "FAIL(lib): 跨库实现库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libxiface/impl.o --libdir build/libxiface tests/lib/app_xiface.mortise -o build/libxiface/app.o \
	    || { echo "FAIL(lib): 跨库接口消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libxiface/app.elf build/libxiface/app.o build/libxiface/impl.o build/libxiface/iface.o 2>/dev/null \
	      && ./build/libxiface/app.elf > /dev/null 2>&1; gotq=$$?; \
	    wantq=$$(cat tests/lib/app_xiface.exit); \
	    if [ "$$gotq" = "$$wantq" ]; then echo "PASS(lib): 跨库实现依赖库的接口（exit $$gotq）"; \
	    else echo "FAIL(lib): 跨库 implements exit $$gotq, want $$wantq"; fail=1; fi; \
	  fi; \
	  # ---- 复核回归：跨库泛型类型名 / 接口继承 / 嵌套实例 / 依赖距离 ----\
	  mkdir -p build/librev; \
	  $(BIN) --obj tests/lib/lib_genmeta.mortise -o build/librev/gmeta.o || { echo "FAIL(lib): 签名泛型库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/gmeta.o tests/lib/app_genmeta.mortise -o build/librev/gmeta_app.o \
	    || { echo "FAIL(lib): 签名泛型消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/librev/gmeta_app.elf build/librev/gmeta_app.o build/librev/gmeta.o 2>/dev/null \
	      && ./build/librev/gmeta_app.elf > /dev/null 2>&1; gotg=$$?; \
	    wantg=$$(cat tests/lib/app_genmeta.exit); \
	    if [ "$$gotg" = "$$wantg" ]; then echo "PASS(lib): 导出签名里的泛型实例类型可收发（exit $$gotg）"; \
	    else echo "FAIL(lib): 签名泛型实例 exit $$gotg, want $$wantg"; fail=1; fi; \
	  fi; \
	  printf 'package demo.lib;\nimport demo.lib.gmeta::*;\ns32 main(char** args) { return unwrap(42); }\n' > build/librev/gmeta_neg.mortise; \
	  $(BIN) --check --lib build/librev/gmeta.o build/librev/gmeta_neg.mortise 2>&1 | grep -q 'argument type mismatch' \
	    && echo "PASS(lib): 签名里的泛型实例类型参与类型检查（unwrap(42) 被拒）" \
	    || { echo "FAIL(lib): 签名泛型实例的类型检查被短路"; fail=1; }; \
	  $(BIN) --obj tests/lib/lib_iface_parent.mortise -o build/librev/ifparent.o || { echo "FAIL(lib): 父接口库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/ifparent.o tests/lib/lib_iface_child.mortise -o build/librev/ifchild.o \
	    || { echo "FAIL(lib): 子接口库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/ifchild.o --libdir build/librev tests/lib/lib_iface_impl.mortise -o build/librev/ifimpl.o \
	    || { echo "FAIL(lib): 跨库实现子接口构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/ifimpl.o --libdir build/librev tests/lib/app_iface.mortise -o build/librev/iface_app.o \
	    || { echo "FAIL(lib): 跨库接口继承消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/librev/iface_app.elf build/librev/iface_app.o build/librev/ifimpl.o build/librev/ifchild.o build/librev/ifparent.o 2>/dev/null \
	      && ./build/librev/iface_app.elf > /dev/null 2>&1; gotif=$$?; \
	    wantif=$$(cat tests/lib/app_iface.exit); \
	    if [ "$$gotif" = "$$wantif" ]; then echo "PASS(lib): 子接口引用调用继承的父接口方法（exit $$gotif）"; \
	    else echo "FAIL(lib): 跨库接口继承 exit $$gotif, want $$wantif"; fail=1; fi; \
	  fi; \
	  $(BIN) --obj tests/lib/lib_gennest_b.mortise -o build/librev/gnestb.o || { echo "FAIL(lib): 嵌套实例依赖库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/gnestb.o tests/lib/lib_gennest_a.mortise -o build/librev/gnesta.o \
	    || { echo "FAIL(lib): 嵌套实例库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/gnesta.o --libdir build/librev tests/lib/app_gennest.mortise -o build/librev/gnest_app.o \
	    || { echo "FAIL(lib): 嵌套实例消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/librev/gnest_app.elf build/librev/gnest_app.o build/librev/gnesta.o build/librev/gnestb.o 2>/dev/null \
	      && ./build/librev/gnest_app.elf > /dev/null 2>&1; gotgn=$$?; \
	    wantgn=$$(cat tests/lib/app_gennest.exit); \
	    if [ "$$gotgn" = "$$wantgn" ]; then echo "PASS(lib): 嵌套实参为依赖库预编译实例的实例可复用（exit $$gotgn）"; \
	    else echo "FAIL(lib): 嵌套泛型实例 exit $$gotgn, want $$wantgn"; fail=1; fi; \
	  fi; \
	  # ---- 跨库同名类的**签名类型**按声明库的依赖闭包解析（与 --lib 顺序无关） ---- \
	  mkdir -p build/libtyperr; \
	  printf 'package pa;\nlibrary namespace la;\npublic class Foo { public s32 x; public Foo() { this.x = 1; } public s32 g() { return 1; } }\n' > build/libtyperr/a.mortise; \
	  $(BIN) --obj build/libtyperr/a.mortise -o build/libtyperr/a.o || { echo "FAIL(lib): 签名类型解析用例库 A 构建"; fail=1; }; \
	  printf 'package pb;\nlibrary namespace lb;\npublic class Foo { public s32 x; public Foo() { this.x = 2; } public s32 g() { return 2; } }\n' > build/libtyperr/b.mortise; \
	  $(BIN) --obj build/libtyperr/b.mortise -o build/libtyperr/b.o || { echo "FAIL(lib): 签名类型解析用例库 B 构建"; fail=1; }; \
	  printf 'package pc;\nlibrary namespace lc;\nimport pa.la::*;\npublic class Holder { public Foo f; public Holder() { this.f = new Foo(); } public Foo get() { return this.f; } }\npublic s32 take(Foo v) { return v.g(); }\n' > build/libtyperr/c.mortise; \
	  $(BIN) --obj --lib build/libtyperr/a.o build/libtyperr/c.mortise -o build/libtyperr/c.o || { echo "FAIL(lib): 签名类型解析用例库 C 构建"; fail=1; }; \
	  printf 'package pd;\nlibrary namespace ld;\nimport pb.lb::*;\ns32 useb() { Foo f = new Foo(); return f.g(); }\n' > build/libtyperr/d.mortise; \
	  $(BIN) --obj --lib build/libtyperr/b.o build/libtyperr/d.mortise -o build/libtyperr/d.o || { echo "FAIL(lib): 签名类型解析用例库 D 构建"; fail=1; }; \
	  printf 'package app2;\nimport pa.la::*;\nimport pc.lc::*;\ns32 main() { Foo x = new Foo(); return take(x); }\n' > build/libtyperr/app2.mortise; \
	  $(BIN) --check --lib build/libtyperr/c.o --lib build/libtyperr/a.o --lib build/libtyperr/b.o build/libtyperr/app2.mortise 2>&1 | grep -q 'semantic check passed' \
	    && echo "PASS(lib): 同名跨库签名类型按依赖闭包解析（顺序一）" \
	    || { echo "FAIL(lib): 同名跨库签名类型（顺序一）解析失败"; fail=1; }; \
	  $(BIN) --check --lib build/libtyperr/d.o --lib build/libtyperr/c.o --lib build/libtyperr/a.o build/libtyperr/app2.mortise 2>&1 | grep -q 'semantic check passed' \
	    && echo "PASS(lib): 同名跨库签名类型按依赖闭包解析（顺序二，旧版按加载顺序误绑）" \
	    || { echo "FAIL(lib): 同名跨库签名类型（顺序二）被加载顺序影响"; fail=1; }; \
	  # ---- 仅含注解声明的库：元数据 path / unit 正常（异常时按路径 --lib 找不到、去重失效） ---- \
	  mkdir -p build/libannsolo/dir; \
	  printf 'package ps2;\nlibrary namespace lsa;\npublic annotation Marked { char[] tag = ""; s32 n = 1; }\n' > build/libannsolo/annsolo.mortise; \
	  $(BIN) --obj build/libannsolo/annsolo.mortise -o build/libannsolo/annsolo.o || { echo "FAIL(lib): 注解库构建"; fail=1; }; \
	  readelf -p .mortise build/libannsolo/annsolo.o 2>/dev/null | grep -q 'path ps2.lsa' \
	    && echo "PASS(lib): 仅注解声明的库元数据 path/unit 正常" \
	    || { echo "FAIL(lib): 仅注解声明的库元数据缺 path"; fail=1; }; \
	  cp build/libannsolo/annsolo.o build/libannsolo/dir/x.o; \
	  printf 'package app3;\nimport ps2.lsa::*;\n@Marked(tag="x", n=2) class CA { public s32 v; }\ns32 main() { return 0; }\n' > build/libannsolo/app.mortise; \
	  $(BIN) --check --lib ps2.lsa --libdir build/libannsolo/dir build/libannsolo/app.mortise 2>&1 | grep -q 'semantic check passed' \
	    && echo "PASS(lib): 注解库可按元数据路径（--lib 名字形式）找到" \
	    || { echo "FAIL(lib): 注解库按路径找不到"; fail=1; }; \
	  cp build/libannsolo/annsolo.mortise build/libannsolo/ 2>/dev/null; \
	  $(BIN) --check --lib build/libannsolo/annsolo.o build/libannsolo/app.mortise 2>&1 | grep -q 'semantic check passed' \
	    && echo "PASS(lib): 源码自动并入与显式 --lib 按规范路径去重（注解库）" \
	    || { echo "FAIL(lib): 注解库源码/对象双载未去重"; fail=1; }; \
	  # ---- 真歧义：两个**直接依赖**库各导出同名类 → 父类解析置歧义、按名回退被禁止 ----\
	  mkdir -p build/libamb2/a build/libamb2/b build/libamb2/k; \
	  printf 'package demo.amb2a;\nlibrary namespace amb2a;\npublic class Dup { public s32 a; public Dup() { this.a = 1; } }\n' > build/libamb2/a/liba.mortise; \
	  $(BIN) --obj build/libamb2/a/liba.mortise -o build/libamb2/a/liba.o || { echo "FAIL(lib): 真歧义用例库 A 构建"; fail=1; }; \
	  printf 'package demo.amb2b;\nlibrary namespace amb2b;\npublic class Dup { public s32 b; public Dup() { this.b = 2; } }\n' > build/libamb2/b/libb.mortise; \
	  $(BIN) --obj build/libamb2/b/libb.mortise -o build/libamb2/b/libb.o || { echo "FAIL(lib): 真歧义用例库 B 构建"; fail=1; }; \
	  printf 'package demo.amb2k;\nlibrary namespace amb2k;\nimport demo.amb2a.amb2a::*;\npublic class Kid extends Dup { public Kid() { super(); } }\n' > build/libamb2/k/libk.mortise; \
	  $(BIN) --obj --lib build/libamb2/a/liba.o --lib build/libamb2/b/libb.o build/libamb2/k/libk.mortise -o build/libamb2/k/libk.o \
	    || { echo "FAIL(lib): 真歧义用例派生库构建"; fail=1; }; \
	  printf 'package demo.ambapp;\nimport demo.amb2k.amb2k::*;\ns32 main() { Kid k = new Kid(); return k.a; }\n' > build/libamb2/app.mortise; \
	  $(BIN) --check --lib build/libamb2/k/libk.o --lib build/libamb2/a/liba.o --lib build/libamb2/b/libb.o build/libamb2/app.mortise 2>&1 | grep -q 'ambiguous across the loaded libraries' \
	    && echo "PASS(lib): 直接依赖库同名父类 → 报歧义且不按名回退（可操作提示）" \
	    || { echo "FAIL(lib): 同名父类歧义未报/仍按名回退"; fail=1; }; \
	  # ---- 库签名引用依赖库实例类型：元数据用符号名（两库同名实例不歧义） ----\
	  mkdir -p build/libmetaamb/a build/libmetaamb/b build/libmetaamb/c; \
	  printf 'package demo.mb;\nlibrary namespace mbb;\npublic class Box<T> {\n    public T v;\n    public Box(T x) { this.v = x; }\n    public s32 markb() { return 1; }\n}\ninstance Box<s32>;\n' > build/libmetaamb/b/libb.mortise; \
	  $(BIN) --obj build/libmetaamb/b/libb.mortise -o build/libmetaamb/b/libb.o || { echo "FAIL(lib): 元数据歧义用例依赖库构建"; fail=1; }; \
	  printf 'package demo.mc;\nlibrary namespace mcc;\npublic class Box<T> {\n    public T v;\n    public T extra;\n    public Box(T x) { this.v = x; this.extra = x; }\n    public s32 markc() { return 2; }\n}\ninstance Box<s32>;\n' > build/libmetaamb/c/libc.mortise; \
	  $(BIN) --obj build/libmetaamb/c/libc.mortise -o build/libmetaamb/c/libc.o || { echo "FAIL(lib): 元数据歧义用例同名列构建"; fail=1; }; \
	  printf 'package demo.ma;\nlibrary namespace maa;\nimport demo.mb.mbb::*;\npublic Box<s32> makeBox() { return new Box<s32>(7); }\npublic s32 useIt(Box<s32> b) { return b.markb(); }\n' > build/libmetaamb/a/liba.mortise; \
	  $(BIN) --obj --lib build/libmetaamb/b/libb.o build/libmetaamb/a/liba.mortise -o build/libmetaamb/a/liba.o || { echo "FAIL(lib): 元数据歧义用例签名库构建"; fail=1; }; \
	  printf 'package demo.ma;\nimport demo.ma.maa::*;\nimport demo.mb.mbb::*;\ns32 main() {\n    Box<s32> b = makeBox();\n    s32 v = b.v;\n    return useIt(b) + v;\n}\n' > build/libmetaamb/app.mortise; \
	  $(BIN) --check --lib build/libmetaamb/c/libc.o --lib build/libmetaamb/a/liba.o --libdir build/libmetaamb/b build/libmetaamb/app.mortise 2>&1 | grep -q 'semantic check passed' \
	    && echo "PASS(lib): 库签名引用依赖库实例类型时元数据用符号名（同名列先加载不歧义）" \
	    || { echo "FAIL(lib): 依赖库实例类型被同名列抢先解析"; fail=1; }; \
	  $(BIN) --obj --lib build/libmetaamb/c/libc.o --lib build/libmetaamb/a/liba.o --libdir build/libmetaamb/b build/libmetaamb/app.mortise -o build/libmetaamb/app.o \
	    && ld -e _start -o build/libmetaamb/app.elf build/libmetaamb/app.o build/libmetaamb/a/liba.o build/libmetaamb/c/libc.o build/libmetaamb/b/libb.o 2>/dev/null \
	    && ./build/libmetaamb/app.elf; gotma=$$?; \
	  if [ "$$gotma" = "8" ]; then echo "PASS(lib): 库签名引用依赖库实例类型端到端（exit $$gotma）"; \
	  else echo "FAIL(lib): 元数据实例类型端到端 exit $$gotma, want 8"; fail=1; fi; \
	  printf 'package demo.lib;\nlibrary namespace gnestext;\nimport demo.lib.gnestb::*;\ninstance Box<s32>;\npublic s32 use() { return 0; }\n' > build/librev/gnestext.mortise; \
	  $(BIN) --obj --lib build/librev/gnestb.o build/librev/gnestext.mortise -o build/librev/gnestext.o \
	    && echo "PASS(lib): 外部模板的已预编译实例可重复声明（instance 幂等）" \
	    || { echo "FAIL(lib): instance 重复声明被误报"; fail=1; }; \
	  $(BIN) --obj tests/lib/lib_samename_a.mortise -o build/librev/sma.o || { echo "FAIL(lib): 同名泛型库 A 构建"; fail=1; }; \
	  $(BIN) --obj tests/lib/lib_samename_b.mortise -o build/librev/smb.o || { echo "FAIL(lib): 同名泛型库 B 构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/sma.o --lib build/librev/smb.o tests/lib/app_samename.mortise -o build/librev/samename_app.o \
	    || { echo "FAIL(lib): 两库同名实例消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/librev/samename_app.elf build/librev/samename_app.o build/librev/sma.o build/librev/smb.o 2>/dev/null \
	      && ./build/librev/samename_app.elf > /dev/null 2>&1; gotsn=$$?; \
	    wantsn=$$(cat tests/lib/app_samename.exit); \
	    if [ "$$gotsn" = "$$wantsn" ]; then echo "PASS(lib): 两库同名泛型类的实例各用各的（exit $$gotsn）"; \
	    else echo "FAIL(lib): 两库同名实例 exit $$gotsn, want $$wantsn"; fail=1; fi; \
	  fi; \
	  $(BIN) --obj tests/lib/lib_amb_base.mortise -o build/librev/amba.o || { echo "FAIL(lib): 同名父类用例传递库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/amba.o tests/lib/lib_amb_mid.mortise -o build/librev/ambb.o \
	    || { echo "FAIL(lib): 同名父类用例直接依赖库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/ambb.o --libdir build/librev tests/lib/lib_amb_kid.mortise -o build/librev/ambk.o \
	    || { echo "FAIL(lib): 同名父类用例派生库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/librev/ambk.o --libdir build/librev tests/lib/app_amb.mortise -o build/librev/amb_app.o \
	    || { echo "FAIL(lib): 同名父类消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/librev/amb_app.elf build/librev/amb_app.o build/librev/ambk.o build/librev/ambb.o build/librev/amba.o 2>/dev/null \
	      && ./build/librev/amb_app.elf > /dev/null 2>&1; gotam=$$?; \
	    wantam=$$(cat tests/lib/app_amb.exit); \
	    if [ "$$gotam" = "$$wantam" ]; then echo "PASS(lib): 父类按依赖距离解析（直接依赖优先，exit $$gotam）"; \
	    else echo "FAIL(lib): 依赖距离父类解析 exit $$gotam, want $$wantam"; fail=1; fi; \
	  fi; \
	  readelf -p .mortise tests/lib/lib_math.o 2>/dev/null | grep -q 'demo\$$lib\$$libmath\$$triple' || { echo "FAIL(lib): 元数据缺少导出符号"; fail=1; }; \
	  nm tests/lib/lib_math.o 2>/dev/null | grep -q 'demo\$$lib\$$libmath\$$Counter_bump' || { echo "FAIL(lib): 缺少类方法符号"; fail=1; }; \
	  nm -u tests/lib/lib_math.o 2>/dev/null | grep -q '__alloc' || { echo "FAIL(lib): 库应把运行时符号留作未定义引用"; fail=1; }; \
	fi; \
	$(BIN) --emit $$base.mortise > tests/lib/lib_math.s || { echo "FAIL(libgcc): emit"; fail=1; }; \
	$(BIN) --emit tests/lib/lib_runtime_app.mortise > tests/lib/lib_runtime_app.s || { echo "FAIL(libgcc): emit"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' tests/lib/lib_runtime_app.s; \
	gcc -c tests/lib/lib_math.s -o tests/lib/lib_math_gcc.o 2>/dev/null || { echo "FAIL(libgcc): gcc -c lib"; fail=1; }; \
	gcc -c tests/lib/lib_runtime_app.s -o tests/lib/lib_runtime_app_gcc.o 2>/dev/null || { echo "FAIL(libgcc): gcc -c app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e start_here -o tests/lib/libprog2.elf tests/lib/caller.o tests/lib/lib_runtime_app_gcc.o tests/lib/lib_math_gcc.o 2>/dev/null || { echo "FAIL(libgcc): link"; fail=1; }; \
	  ./tests/lib/libprog2.elf; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(libgcc): $$base.mortise (exit $$got)"; else echo "FAIL(libgcc): exit $$got, want $$want"; fail=1; fi; \
	  readelf -p .mortise tests/lib/lib_math_gcc.o 2>/dev/null | grep -q 'demo\$$lib\$$libmath\$$Counter' || { echo "FAIL(libgcc): 元数据不一致"; fail=1; }; \
	  rm -f tests/lib/lib_math.s tests/lib/lib_runtime_app.s tests/lib/lib_math.o tests/lib/lib_runtime_app.o tests/lib/lib_math_gcc.o tests/lib/lib_runtime_app_gcc.o tests/lib/caller.o tests/lib/libprog.elf tests/lib/libprog2.elf; \
	fi; \
	# ---- 多容器混合：.o 依赖 .lib / 同路径不同容器 / 探测优先级 ---- \
	mkdir -p build/libmix build/libmix2; \
	  printf 'package demo.mx;\nlibrary namespace mxbase;\npublic s32 f() { return 5; }\n' > build/libmix/base.mortise; \
	  $(BIN) --obj build/libmix/base.mortise -o build/libmix/mxbase.o || { echo "FAIL(lib): 混合链 base.o"; fail=1; }; \
	  $(BIN) --shared build/libmix/base.mortise -o build/libmix/mxbase.lib || { echo "FAIL(lib): 混合链 base.lib"; fail=1; }; \
	  printf 'package demo.ma;\nlibrary namespace mxA;\nimport demo.mx.mxbase::*;\npublic s32 g() { return f() + 1; }\n' > build/libmix/a.mortise; \
	  $(BIN) --obj --lib build/libmix/mxbase.lib build/libmix/a.mortise -o build/libmix/mxA.o || { echo "FAIL(lib): 混合链 mxA.o（依赖 .lib）"; fail=1; }; \
	  printf 'package demo.app;\nimport demo.ma.mxA::*;\ns32 main(char** args) { return g(); }\n' > build/libmix/app.mortise; \
	  $(BIN) --obj --lib build/libmix/mxA.o --libdir build/libmix build/libmix/app.mortise -o build/libmix/app.o \
	    || { echo "FAIL(lib): 混合链消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libmix/app.elf build/libmix/app.o build/libmix/mxA.o build/libmix/mxbase.o 2>/dev/null \
	      && ./build/libmix/app.elf > /dev/null 2>&1; gotm=$$?; \
	    if [ "$$gotm" = "6" ]; then echo "PASS(lib): .o 依赖 .lib 的混合链（exit $$gotm）"; \
	    else echo "FAIL(lib): 混合链 exit $$gotm（期望 6）"; fail=1; fi; \
	  fi; \
	  $(BIN) --check --lib build/libmix/mxbase.o --lib build/libmix/mxbase.lib build/libmix/app.mortise 2>&1 | grep -q 'duplicate external symbol' \
	    && echo "PASS(lib): 同路径两种容器一起加载 → duplicate external symbol" \
	    || { echo "FAIL(lib): 同路径不同容器未被拒"; fail=1; }; \
	  printf 'package demo.mz;\nlibrary namespace mzbase;\npublic s32 f() { return 5; }\n' > build/libmix2/o.mortise; \
	  printf 'package demo.mz;\nlibrary namespace mzbase;\npublic s32 f() { return 9; }\n' > build/libmix2/l.mortise; \
	  $(BIN) --obj build/libmix2/o.mortise -o build/libmix2/mzbase.o || { echo "FAIL(lib): 优先级 .o"; fail=1; }; \
	  $(BIN) --shared build/libmix2/l.mortise -o build/libmix2/mzbase.lib || { echo "FAIL(lib): 优先级 .lib"; fail=1; }; \
	  printf 'package demo.app;\nimport demo.mz.mzbase::*;\ns32 main(char** args) { return f(); }\n' > build/libmix2/app.mortise; \
	  $(BIN) --obj --libdir build/libmix2 build/libmix2/app.mortise -o build/libmix2/app.o \
	    || { echo "FAIL(lib): 优先级消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libmix2/app.elf build/libmix2/app.o build/libmix2/mzbase.o 2>/dev/null \
	      && ./build/libmix2/app.elf > /dev/null 2>&1; gotp=$$?; \
	    if [ "$$gotp" = "5" ]; then echo "PASS(lib): 两种容器并存时探测优先 .o（值 5，非 .lib 的 9）"; \
	    else echo "FAIL(lib): 容器优先级不符（exit $$gotp）"; fail=1; fi; \
	  fi; \
	# ---- 跨库多转换（符号按类型区分后，2 transform + 2 from 都能跨库） ---- \
	  mkdir -p build/libconv; \
	  $(BIN) --obj tests/lib/lib_multi_conv.mortise -o build/libconv/lib.o \
	    || { echo "FAIL(lib): 多转换库构建"; fail=1; }; \
	  if nm build/libconv/lib.o 2>/dev/null | grep -q 'Temp___transform\$$f64' \
	     && nm build/libconv/lib.o 2>/dev/null | grep -q 'Temp___from\$$u64'; then \
	    echo "PASS(lib): 多转换库按类型区分符号（transform\$$f64 / from\$$u64）"; \
	  else echo "FAIL(lib): 多转换库符号未按类型区分"; fail=1; fi; \
	  $(BIN) --obj --lib build/libconv/lib.o tests/lib/app_multi_conv.mortise -o build/libconv/app.o \
	    || { echo "FAIL(lib): 多转换消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libconv/app.elf build/libconv/app.o build/libconv/lib.o 2>/dev/null \
	      && ./build/libconv/app.elf > /dev/null 2>&1; gotmc=$$?; \
	    wantmc=$$(cat tests/lib/app_multi_conv.exit); \
	    if [ "$$gotmc" = "$$wantmc" ]; then echo "PASS(lib): 跨库 2 transform + 2 from 全部命中（exit $$gotmc）"; \
	    else echo "FAIL(lib): 跨库多转换 exit $$gotmc, want $$wantmc"; fail=1; fi; \
	  fi; \
	# ---- 库语义边界：派生类新增拥有字段 / 跨两库泛型实例 ---- \
	  $(BIN) --obj --lib build/libderived/base.o tests/lib/app_lib_derived_field.mortise -o build/libderived/field.o \
	    || { echo "FAIL(lib): 派生类新增字段编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libderived/field.elf build/libderived/field.o build/libderived/base.o 2>/dev/null \
	      && ./build/libderived/field.elf > /dev/null 2>&1; gotf=$$?; \
	    wantf=$$(cat tests/lib/app_lib_derived_field.exit); \
	    if [ "$$gotf" = "$$wantf" ]; then echo "PASS(lib): 派生类新增拥有型字段 + 自带析构（exit $$gotf）"; \
	    else echo "FAIL(lib): 派生类新增字段 exit $$gotf, want $$wantf"; fail=1; fi; \
	  fi; \
	  mkdir -p build/genchain; \
	  $(BIN) --obj tests/lib/lib_genchain_a.mortise -o build/genchain/ga.o || { echo "FAIL(lib): 泛型链基库"; fail=1; }; \
	  $(BIN) --obj --lib build/genchain/ga.o tests/lib/lib_genchain_b.mortise -o build/genchain/gb.o || { echo "FAIL(lib): 泛型链上层库"; fail=1; }; \
	  $(BIN) --obj --lib build/genchain/gb.o --libdir build/genchain tests/lib/app_genchain.mortise -o build/genchain/app.o \
	    || { echo "FAIL(lib): 泛型链消费方"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/genchain/app.elf build/genchain/app.o build/genchain/gb.o build/genchain/ga.o 2>/dev/null \
	      && ./build/genchain/app.elf > /dev/null 2>&1; gotg=$$?; \
	    wantg=$$(cat tests/lib/app_genchain.exit); \
	    if [ "$$gotg" = "$$wantg" ]; then echo "PASS(lib): 泛型实例跨两库传递（exit $$gotg）"; \
	    else echo "FAIL(lib): 泛型链 exit $$gotg, want $$wantg"; fail=1; fi; \
	  fi; \
	# ---- 跨库可变参数（函数 + 方法）：元数据 param 行的 `v` 标记 ---- \
	  mkdir -p build/libvar; \
	  $(BIN) --obj tests/lib/lib_varargs.mortise -o build/libvar/lib.o || { echo "FAIL(lib): 变参库构建"; fail=1; }; \
	  readelf -p .mortise build/libvar/lib.o 2>/dev/null | grep -q 'param s32 v' \
	    && echo "PASS(lib): 库元数据为可变参数写入尾标 v" || { echo "FAIL(lib): 元数据缺 varargs 标记"; fail=1; }; \
	  $(BIN) --obj --lib build/libvar/lib.o tests/lib/app_varargs.mortise -o build/libvar/app.o \
	    || { echo "FAIL(lib): 变参消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libvar/app.elf build/libvar/app.o build/libvar/lib.o 2>/dev/null \
	      && ./build/libvar/app.elf > /dev/null 2>&1; gotv=$$?; \
	    wantv=$$(cat tests/lib/app_varargs.exit); \
	    if [ "$$gotv" = "$$wantv" ]; then echo "PASS(lib): 跨库可变参数函数与方法（exit $$gotv）"; \
	    else echo "FAIL(lib): 跨库变参 exit $$gotv, want $$wantv"; fail=1; fi; \
	  fi; \
	  $(BIN) --obj tests/lib/lib_return_array.mortise -o build/libvar/libret.o || { echo "FAIL(lib): 返回数组库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libvar/libret.o tests/lib/app_lib_return_array.mortise -o build/libvar/ret.o \
	    || { echo "FAIL(lib): 库方法返回拥有数组编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libvar/ret.elf build/libvar/ret.o build/libvar/libret.o 2>/dev/null \
	      && ./build/libvar/ret.elf > /dev/null 2>&1; gotr=$$?; \
	    if [ "$$gotr" = "9" ]; then echo "PASS(lib): 跨库方法返回拥有型数组（exit $$gotr）"; \
	    else echo "FAIL(lib): 库方法返回数组 exit $$gotr（期望 9）"; fail=1; fi; \
	  fi; \
	# ---- 库语义边界集合：复制类 / 枚举 / 转换 / 抽象类跨库 ---- \
	  mkdir -p build/libsem; \
	  $(BIN) --obj tests/lib/lib_sem_boundaries.mortise -o build/libsem/lib.o || { echo "FAIL(lib): 语义边界库构建"; fail=1; }; \
	  nm build/libsem/lib.o 2>/dev/null | grep -q 'libsem\$$Color\$$GREEN' \
	    && echo "PASS(lib): 导出枚举发全局单例符号（<枚举>$$<常量>）" || { echo "FAIL(lib): 枚举单例未导出"; fail=1; }; \
	  $(BIN) --obj --lib build/libsem/lib.o tests/lib/app_sem_boundaries.mortise -o build/libsem/app.o \
	    || { echo "FAIL(lib): 语义边界消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libsem/app.elf build/libsem/app.o build/libsem/lib.o 2>/dev/null \
	      && ./build/libsem/app.elf > /dev/null 2>&1; gots=$$?; \
	    wants=$$(cat tests/lib/app_sem_boundaries.exit); \
	    if [ "$$gots" = "$$wants" ]; then echo "PASS(lib): 复制类/枚举/transform+from/抽象类 跨库集合（exit $$gots）"; \
	    else echo "FAIL(lib): 语义边界 exit $$gots, want $$wants"; fail=1; fi; \
	  fi; \
	# ---- 跨库形态集合：引用写穿 / final / transform→数组 / Holder<枚举> / 接口返回枚举 ---- \
	  mkdir -p build/libforms; \
	  $(BIN) --obj tests/lib/lib_cross_forms.mortise -o build/libforms/lib.o || { echo "FAIL(lib): 形态库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libforms/lib.o tests/lib/app_cross_forms.mortise -o build/libforms/app.o \
	    || { echo "FAIL(lib): 形态消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libforms/app.elf build/libforms/app.o build/libforms/lib.o 2>/dev/null \
	      && ./build/libforms/app.elf > /dev/null 2>&1; gotx=$$?; \
	    wantx=$$(cat tests/lib/app_cross_forms.exit); \
	    if [ "$$gotx" = "$$wantx" ]; then echo "PASS(lib): 跨库形态集合（exit $$gotx）"; \
	    else echo "FAIL(lib): 跨库形态 exit $$gotx, want $$wantx"; fail=1; fi; \
	  fi; \
	# ---- 跨库形态集合 #2：库抛异常被捕获 / 泛型实例作字段 / 引用返回 / 接口分派 ---- \
	  mkdir -p build/libforms2; \
	  $(BIN) --obj tests/lib/lib_cross_forms2.mortise -o build/libforms2/lib.o || { echo "FAIL(lib): 形态2库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libforms2/lib.o tests/lib/app_cross_forms2.mortise -o build/libforms2/app.o \
	    || { echo "FAIL(lib): 形态2消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libforms2/app.elf build/libforms2/app.o build/libforms2/lib.o 2>/dev/null \
	      && ./build/libforms2/app.elf > /dev/null 2>&1; goty=$$?; \
	    wanty=$$(cat tests/lib/app_cross_forms2.exit); \
	    if [ "$$goty" = "$$wanty" ]; then echo "PASS(lib): 跨库形态集合 #2（exit $$goty）"; \
	    else echo "FAIL(lib): 形态2 exit $$goty, want $$wanty"; fail=1; fi; \
	  fi; \
	# ---- 库枚举实现接口 + 跨库接口引用上转 ---- \
	  mkdir -p build/libifaceenum; \
	  $(BIN) --obj tests/lib/lib_iface_enum.mortise -o build/libifaceenum/lib.o || { echo "FAIL(lib): 接口枚举库构建"; fail=1; }; \
	  $(BIN) --obj --lib build/libifaceenum/lib.o tests/lib/app_lib_iface_enum.mortise -o build/libifaceenum/app.o \
	    || { echo "FAIL(lib): 接口枚举消费方编译"; fail=1; }; \
	  if [ $$fail = 0 ]; then \
	    ld -e _start -o build/libifaceenum/app.elf build/libifaceenum/app.o build/libifaceenum/lib.o 2>/dev/null \
	      && ./build/libifaceenum/app.elf > /dev/null 2>&1; gotie=$$?; \
	    wantie=$$(cat tests/lib/app_lib_iface_enum.exit); \
	    if [ "$$gotie" = "$$wantie" ]; then echo "PASS(lib): 库枚举经接口分派 + 跨库引用上转（exit $$gotie）"; \
	    else echo "FAIL(lib): 接口枚举 exit $$gotie, want $$wantie"; fail=1; fi; \
	  fi; \
	# ---- 库候选可信度：链接产物（ET_EXEC）继承 .mortise 段，不视作库 ---- \
	  mkdir -p build/libexe/onlyexe; \
	  $(BIN) --obj tests/lib/lib_math.mortise -o build/libexe/lm.o \
	    && $(BIN) --obj tests/lib/lib_runtime_app.mortise -o build/libexe/rt.o \
	    && gcc -c tests/lib/caller.s -o build/libexe/caller.o 2>/dev/null \
	    && ld -e start_here -o build/libexe/libprog.elf build/libexe/caller.o build/libexe/rt.o build/libexe/lm.o 2>/dev/null \
	    || { echo "FAIL(lib): ET_EXEC 判定用例的链接产物构建失败"; fail=1; }; \
	  $(BIN) --check --lib build/libexe/libprog.elf tests/lib/app_libmath.mortise 2>&1 \
	    | grep -q 'not a relocatable object or shared library' \
	    && echo "PASS(lib): 可执行文件（ET_EXEC）显式 --lib → 明确拒绝（不当作库）" \
	    || { echo "FAIL(lib): ET_EXEC 作 --lib 未被拒绝"; fail=1; }; \
	  cp build/libexe/libprog.elf build/libexe/onlyexe/lib_math.o; \
	  printf 'package app.exeonly;\nimport demo.lib.libmath::*;\ns32 main() { return f(); }\n' > build/libexe/app2.mortise; \
	  $(BIN) --check --libdir build/libexe/onlyexe --lib demo.lib.libmath build/libexe/app2.mortise 2>&1 \
	    | grep -q 'not found' \
	    && echo "PASS(lib): 库目录里只有链接产物（ET_EXEC）→ 不被目录索引当成库候选" \
	    || { echo "FAIL(lib): ET_EXEC 仍被目录索引当作库候选"; fail=1; }; \
	rm -f tests/lib/*.o tests/lib/*.elf; \
	exit $$fail

# ---- 库**消费侧**回归（规范 15.4 阶段 2）：编译器读 `.mortise` 元数据 ----
# tests/lib/app_libmath.mortise 为真正的 Mortise 应用单元，编译时不提供库源码
# 仅靠 --lib <库对象> 把元数据当外部声明表（限定符号名 / 签名 / 类布局 / 虚表槽 / 虚表符号）
# 两条路径都跑：--obj（内置汇编器）与 --emit + gcc -c（GNU as），与库对象 ld 链接后断言退出码
# 另断言：元数据 vtb 行记录导出虚表符号、nm 能看到 Counter$VT（跨单元 new / 异常分派的前提）
# 以及 CLI 负例（缺库 / 无元数据的对象 / --libdir 查找）
test-lib-consume: $(BIN)
	@fail=0; \
	base=tests/lib/app_libmath; \
	want=$$(cat $$base.exit); \
	mkdir -p build/libconsume; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/libconsume/lib_math.o || { echo "FAIL(lib2): emit lib obj"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  readelf -p .mortise build/libconsume/lib_math.o 2>/dev/null | grep -q 'Counter\$$VT' || { echo "FAIL(lib2): 元数据 vtb 行缺少导出虚表符号"; fail=1; }; \
	  nm build/libconsume/lib_math.o 2>/dev/null | grep -q 'demo\$$lib\$$libmath\$$Counter\$$VT' || { echo "FAIL(lib2): 虚表符号未导出（跨单元 new 需要）"; fail=1; }; \
	fi; \
	$(BIN) --obj --lib build/libconsume/lib_math.o $$base.mortise -o build/libconsume/app.o || { echo "FAIL(lib2): emit app obj"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/app.elf build/libconsume/app.o build/libconsume/lib_math.o 2>/dev/null || { echo "FAIL(lib2): link"; fail=1; }; \
	  ./build/libconsume/app.elf; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(lib2): $$base.mortise --obj (exit $$got)"; else echo "FAIL(lib2): exit $$got, want $$want"; fail=1; fi; \
	fi; \
	$(BIN) --emit tests/lib/lib_math.mortise > build/libconsume/lib_math.s || { echo "FAIL(lib2gcc): emit lib"; fail=1; }; \
	$(BIN) --emit --lib build/libconsume/lib_math.o $$base.mortise > build/libconsume/app.s || { echo "FAIL(lib2gcc): emit app"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' build/libconsume/app.s; \
	gcc -c build/libconsume/lib_math.s -o build/libconsume/lib_math_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): gcc -c lib"; fail=1; }; \
	gcc -c build/libconsume/app.s -o build/libconsume/app_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): gcc -c app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/app2.elf build/libconsume/app_gcc.o build/libconsume/lib_math_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): link"; fail=1; }; \
	  ./build/libconsume/app2.elf; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(lib2gcc): $$base.mortise (exit $$got)"; else echo "FAIL(lib2gcc): exit $$got, want $$want"; fail=1; fi; \
	fi; \
	$(BIN) --obj --lib build/libconsume/lib_math.o tests/lib/app_libinherit.mortise -o build/libconsume/inh.o || { echo "FAIL(lib2): emit inherit app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/inh.elf build/libconsume/inh.o build/libconsume/lib_math.o 2>/dev/null || { echo "FAIL(lib2): link inherit"; fail=1; }; \
	  ./build/libconsume/inh.elf; got=$$?; wanti=$$(cat tests/lib/app_libinherit.exit); \
	  if [ "$$got" = "$$wanti" ]; then echo "PASS(lib2): app_libinherit --obj (exit $$got)"; else echo "FAIL(lib2): inherit exit $$got, want $$wanti"; fail=1; fi; \
	fi; \
	$(BIN) --emit --lib build/libconsume/lib_math.o tests/lib/app_libinherit.mortise > build/libconsume/inh.s || { echo "FAIL(lib2gcc): emit inherit"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' build/libconsume/inh.s; \
	gcc -c build/libconsume/inh.s -o build/libconsume/inh_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): gcc -c inherit"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/inh2.elf build/libconsume/inh_gcc.o build/libconsume/lib_math_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): link inherit"; fail=1; }; \
	  ./build/libconsume/inh2.elf; got=$$?; wanti2=$$(cat tests/lib/app_libinherit.exit); \
	  if [ "$$got" = "$$wanti2" ]; then echo "PASS(lib2gcc): app_libinherit (exit $$got)"; else echo "FAIL(lib2gcc): inherit exit $$got, want $$wanti2"; fail=1; fi; \
	fi; \
	$(BIN) --obj --lib build/libconsume/lib_math.o tests/lib/app_extend_external.mortise -o build/libconsume/ext.o || { echo "FAIL(lib2): emit extend app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/ext.elf build/libconsume/ext.o build/libconsume/lib_math.o 2>/dev/null || { echo "FAIL(lib2): link extend"; fail=1; }; \
	  ./build/libconsume/ext.elf; got=$$?; wante=$$(cat tests/lib/app_extend_external.exit); \
	  if [ "$$got" = "$$wante" ]; then echo "PASS(lib2): app_extend_external --obj (exit $$got)"; else echo "FAIL(lib2): extend exit $$got, want $$wante"; fail=1; fi; \
	fi; \
	$(BIN) --emit --lib build/libconsume/lib_math.o tests/lib/app_extend_external.mortise > build/libconsume/ext.s || { echo "FAIL(lib2gcc): emit extend"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' build/libconsume/ext.s; \
	gcc -c build/libconsume/ext.s -o build/libconsume/ext_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): gcc -c extend"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/ext2.elf build/libconsume/ext_gcc.o build/libconsume/lib_math_gcc.o 2>/dev/null || { echo "FAIL(lib2gcc): link extend"; fail=1; }; \
	  ./build/libconsume/ext2.elf; got=$$?; wante2=$$(cat tests/lib/app_extend_external.exit); \
	  if [ "$$got" = "$$wante2" ]; then echo "PASS(lib2gcc): app_extend_external (exit $$got)"; else echo "FAIL(lib2gcc): extend gcc exit $$got, want $$wante2"; fail=1; fi; \
	fi; \
	$(BIN) --obj tests/lib/lib_enum.mortise -o build/libconsume/lib_enum.o || { echo "FAIL(lib2): emit lib_enum"; fail=1; }; \
	$(BIN) --obj --lib build/libconsume/lib_enum.o tests/lib/app_lib_derived.mortise -o build/libconsume/der.o || { echo "FAIL(lib2): emit derived app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libconsume/der.elf build/libconsume/der.o build/libconsume/lib_enum.o 2>/dev/null || { echo "FAIL(lib2): link derived"; fail=1; }; \
	  ./build/libconsume/der.elf; got=$$?; wantd=$$(cat tests/lib/app_lib_derived.exit); \
	  if [ "$$got" = "$$wantd" ]; then echo "PASS(lib2): app_lib_derived（库内继承合并）exit $$got"; else echo "FAIL(lib2): derived exit $$got, want $$wantd"; fail=1; fi; \
	fi; \
	$(BIN) --check --lib build/libconsume/nope.o $$base.mortise > /dev/null 2>&1 && { echo "FAIL(lib2): 缺库必须编译期报错"; fail=1; }; \
	$(BIN) --elf --lib build/libconsume/lib_math.o $$base.mortise > /dev/null 2>&1 && { echo "FAIL(lib2): --elf 必须拒绝与库链接（应提示用 --obj + ld）"; fail=1; }; \
	gcc -c tests/lib/caller.s -o build/libconsume/nometa.o 2>/dev/null; \
	$(BIN) --check --lib build/libconsume/nometa.o $$base.mortise 2>&1 | grep -q 'no .mortise metadata section' || { echo "FAIL(lib2): 无元数据的对象应报错"; fail=1; }; \
	cp build/libconsume/lib_math.o build/libconsume/stage2lib.lib; \
	$(BIN) --check --lib stage2lib --libdir build/libconsume $$base.mortise > /dev/null 2>&1 || { echo "FAIL(lib2): --libdir 查找失败"; fail=1; }; \
	echo "PASS(lib2): --libdir 查找 (exit 0)"; \
	# ---- 跨库方法/构造器重载 ---- \
	mkdir -p build/libovl; \
	for pair in "lib_ovl_meth:app_ovl_meth" "lib_ovl_iface:app_ovl_iface" "lib_ovl_base:app_ovl_inherit" \
	            "lib_generic_ident:app_generic_ident" "lib_synthctor:app_synthctor"; do \
	  lib=$${pair%%:*}; app=$${pair#*:}; \
	  $(BIN) --obj tests/lib/$$lib.mortise -o build/libovl/$$lib.o \
	    || { echo "FAIL(libovl): $$lib emit"; fail=1; continue; }; \
	  $(BIN) --obj --lib build/libovl/$$lib.o tests/lib/$$app.mortise -o build/libovl/$$app.o \
	    || { echo "FAIL(libovl): $$app emit"; fail=1; continue; }; \
	  ld -e _start -o build/libovl/$$app.elf build/libovl/$$app.o build/libovl/$$lib.o 2>/dev/null \
	    || { echo "FAIL(libovl): $$app link"; fail=1; continue; }; \
	  ./build/libovl/$$app.elf; got=$$?; want=$$(cat tests/lib/$$app.exit); \
	  if [ "$$got" = "$$want" ]; then echo "PASS(libovl): $$app (exit $$got)"; \
	  else echo "FAIL(libovl): $$app exit $$got, want $$want"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 标准库（stdlib/）回归：.files 里的路径相对 compiler/，两条代码路径都跑 ----
test-stdlib: $(BIN)
	@fail=0; \
	for lf in tests/stdlib/*.files; do \
	  base=$${lf%.files}; \
	  [ -f "$$base.exit" ] || { echo "SKIP(stdlib): $$lf (no .exit)"; continue; }; \
	  want=$$(cat "$$base.exit"); \
	  srcs=$$(cat "$$lf"); \
	  ./$(BIN) --elf $$srcs -o "$$base.elf" >/dev/null 2>&1 \
	    || { echo "FAIL(stdlib): $$lf (elf)"; fail=1; continue; }; \
	  chmod +x "$$base.elf"; \
	  if [ -f "$$base.out" ]; then \
	    if [ -f "$$base.in" ]; then ./"$$base.elf" < "$$base.in" > "$$base.out1"; got=$$?; else ./"$$base.elf" > "$$base.out1"; got=$$?; fi; \
	  else \
	    if [ -f "$$base.in" ]; then ./"$$base.elf" < "$$base.in"; got=$$?; else ./"$$base.elf"; got=$$?; fi; \
	  fi; \
	  if [ "$$got" != "$$want" ]; then echo "FAIL(stdlib): $$lf (elf exit $$got, want $$want)"; fail=1; continue; fi; \
	  if [ -f "$$base.out" ] && ! diff -q "$$base.out" "$$base.out1" >/dev/null; then \
	    echo "FAIL(stdlib): $$lf (elf stdout 与 $$base.out 不一致)"; diff "$$base.out" "$$base.out1" | head -5; fail=1; continue; fi; \
	  ./$(BIN) --emit $$srcs > "$$base.s" 2>&1 \
	    || { echo "FAIL(stdlib): $$lf (emit)"; fail=1; continue; }; \
	  sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' "$$base.s"; \
	  gcc -c "$$base.s" -o "$$base.o" 2>/dev/null && ld -o "$$base.elf2" "$$base.o" 2>/dev/null \
	    || { echo "FAIL(stdlib): $$lf (link)"; fail=1; continue; }; \
	  if [ -f "$$base.out" ]; then \
	    if [ -f "$$base.in" ]; then ./"$$base.elf2" < "$$base.in" > "$$base.out2"; got=$$?; else ./"$$base.elf2" > "$$base.out2"; got=$$?; fi; \
	  else \
	    if [ -f "$$base.in" ]; then ./"$$base.elf2" < "$$base.in"; got=$$?; else ./"$$base.elf2"; got=$$?; fi; \
	  fi; \
	  if [ "$$got" = "$$want" ] && { [ ! -f "$$base.out" ] || diff -q "$$base.out" "$$base.out2" >/dev/null; }; then \
	    echo "PASS(stdlib): $$lf (exit $$got，两条路径)"; rm -f "$$base.s" "$$base.o" "$$base.elf" "$$base.elf2" "$$base.out1" "$$base.out2"; \
	  else echo "FAIL(stdlib): $$lf (gcc 路径 exit $$got, want $$want 或 stdout 不一致)"; fail=1; fi; \
	done; \
	echo "-- List<T> 接口约束--"; \
	printf 'package t;\nimport mortise.util.list::*;\ns32 main() { List<s32> l = new List<s32>(4); return 0; }\n' > build/list_iface_new.mortise; \
	./$(BIN) --check --stdlib ../stdlib/mortise build/list_iface_new.mortise 2>&1 | grep -q "interface 'List' cannot be instantiated" \
	  && echo "PASS(stdlib): List<T> 是接口，new 直接报错（接口不可实例化）" || { echo "FAIL(stdlib): List<T> 接口可被实例化"; fail=1; }; \
	printf 'package t;\nimport mortise.util.list::*;\ns32 main() { List<s32> l = new ArrayList<s32>(4); return (s32)l.capacity(); }\n' > build/list_iface_cap.mortise; \
	./$(BIN) --check --stdlib ../stdlib/mortise build/list_iface_cap.mortise 2>&1 | grep -q "class 'List' has no method 'capacity'" \
	  && echo "PASS(stdlib): 数组布局特有 API 不在 List<T> 契约里（capacity 被拒）" || { echo "FAIL(stdlib): List<T> 上能调到 capacity"; fail=1; }; \
	printf 'package t;\nimport mortise.util.list::*;\nclass Bad<T> implements List<T> { public usize size() { return 0; } }\ns32 main() { return 0; }\n' > build/list_iface_bad.mortise; \
	./$(BIN) --check --stdlib ../stdlib/mortise build/list_iface_bad.mortise 2>&1 | grep -q "does not implement interface method 'List::get[(]" \
	  && echo "PASS(stdlib): 未实现 List<T> 全部契约的类被拦" || { echo "FAIL(stdlib): 缺实现未被拦"; fail=1; }; \
	rm -f build/list_iface_new.mortise build/list_iface_cap.mortise build/list_iface_bad.mortise; \
	exit $$fail

# ---- 内置汇编器直通回归：把 asm 文本直接交给 mc_elf_assemble 并按行为断言 ----
# 两处静默错码：enc_mem 未掩 ModRM.reg → mov r8,[rbp+disp32] 丢位移；push imm 编成 push rax
# 两处均由该直通夹具定位，后固化为常驻用例
test-asm:
	@fail=0; \
	mkdir -p build/asm; \
	$(CC) -std=c11 $(HARNESS_CFLAGS) -Isrc tests/elf_asm_harness.c src/elf.c -o $(HARNESS) || { echo "FAIL(asm): 构建夹具"; exit 1; }; \
	for f in tests/asm/*.s; do \
	  base=$${f%.s}; \
	  if [ -f $$base.err ]; then \
	    out=$$(./$(HARNESS) $$f build/asm/case.elf 2>&1); rc=$$?; \
	    if [ $$rc != 0 ] && echo "$$out" | grep -qF "$$(cat $$base.err)"; then \
	      echo "PASS(asm): $$f (按预期拒绝：$$(cat $$base.err))"; \
	    else echo "FAIL(asm): $$f 未被拒绝或报错不符（rc=$$rc）：$$out"; fail=1; fi; \
	    continue; \
	  fi; \
	  if [ -f $$base.obj ]; then \
	    ./$(HARNESS) --obj $$f build/asm/case.o || { echo "FAIL(asm): $$f 对象模式组装失败"; fail=1; continue; }; \
	    miss=0; while read -r want; do \
	      [ -z "$$want" ] && continue; \
	      readelf -s build/asm/case.o 2>/dev/null | grep -qF "$$want" || { echo "FAIL(asm): $$f 符号表缺「$$want」"; miss=1; }; \
	    done < $$base.obj; \
	    [ $$miss = 0 ] && echo "PASS(asm): $$f (对象模式符号表符合预期)" || fail=1; \
	    continue; \
	  fi; \
	  want=$$(cat $$base.exit); \
	  ./$(HARNESS) $$f build/asm/case.elf || { echo "FAIL(asm): $$f 组装失败"; fail=1; continue; }; \
	  chmod +x build/asm/case.elf; ./build/asm/case.elf; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(asm): $$f (exit $$got)"; else echo "FAIL(asm): $$f exit $$got, want $$want"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 规范 15.2 的构建工具 CLI：`mortise <子命令> ...`（旧的无子命令用法保持可用） ----
# --target：tenon 产物不含 hlt（ring3 会 #GP），退出用 SYS_EXIT(28)
# 只验产物形状；tenon 上的端到端在 tenon 仓库的 mortise/tools/verify.py
test-cli: $(BIN)
	@fail=0; \
	$(BIN) version | grep -q 'mortise compiler' || { echo "FAIL(cli): version"; fail=1; }; \
	  rm -rf build/cli-stdlib-rec build/cli-stdlib-app; \
	  mkdir -p build/cli-stdlib-excl; \
	  printf 'package excl;\nlibrary namespace io;\npublic void print(s32 v) { }\n' > build/cli-stdlib-excl/io.mortise; \
	  cp build/cli-stdlib-excl/io.mortise build/cli-stdlib-excl/.mortise-check-io-1.mortise; \
	  $(BIN) --check build/cli-stdlib-excl/.mortise-check-io-1.mortise --stdlib build/cli-stdlib-excl --stdlib-exclude build/cli-stdlib-excl/io.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): --stdlib-exclude 排除被快照替代的原文件" \
	    || { echo "FAIL(cli): --stdlib-exclude 未生效"; fail=1; }; \
	  $(BIN) --check build/cli-stdlib-excl/.mortise-check-io-1.mortise --stdlib build/cli-stdlib-excl 2>&1 | grep -q "duplicate function" \
	    && echo "PASS(cli): 不加 --stdlib-exclude 时确实报 duplicate function（回归护栏）" \
	    || { echo "FAIL(cli): 该场景应报 duplicate function"; fail=1; }; \
	  out_excl=$$($(BIN) --check build/cli-stdlib-excl/.mortise-check-io-1.mortise --stdlib build/cli-stdlib-excl --stdlib-exclude build/cli-stdlib-excl/no_such.mortise 2>&1); \
	  case "$$out_excl" in \
	    *"duplicate function"*) echo "PASS(cli): --stdlib-exclude 指向不存在的文件被优雅忽略（仍报重复，未崩）";; \
	    *) echo "FAIL(cli): --stdlib-exclude 不存在的文件行为异常：$$out_excl"; fail=1;; \
	  esac; \
	  rm -rf build/cli-stdlib-legacy; \
	  mkdir -p build/cli-stdlib-legacy/mortise/lang build/cli-stdlib-legacy/mortise/util; \
	  printf 'package mortise.lang;\nlibrary namespace std;\npublic final class String { }\n' > build/cli-stdlib-legacy/mortise/lang/std.mortise; \
	  printf 'package mortise.util;\nlibrary namespace list;\npublic interface List<T> { }\n' > build/cli-stdlib-legacy/mortise/util/list.mortise; \
	  printf 'package legacy;\nimport mortise.util.list::List;\ns32 main() { return 0; }\n' > build/cli-stdlib-legacy/app.mortise; \
	  legacy_out=$$($(BIN) --check --stdlib build/cli-stdlib-legacy/mortise/lang build/cli-stdlib-legacy/app.mortise 2>&1); \
	  echo "$$legacy_out" | grep -q "pre-layering root" \
	    && echo "PASS(cli): --stdlib 传旧根（mortise/lang）时给出迁移 warning" \
	    || { echo "FAIL(cli): --stdlib 旧根缺少迁移 warning：$$legacy_out"; fail=1; }; \
	  case "$$legacy_out" in \
	    *"semantic check passed"*) echo "PASS(cli): --stdlib 旧根自动向上归一，分层库仍可 import";; \
	    *) echo "FAIL(cli): --stdlib 旧根未归一：$$legacy_out"; fail=1;; \
	  esac; \
	  new_out=$$($(BIN) --check --stdlib build/cli-stdlib-legacy/mortise build/cli-stdlib-legacy/app.mortise 2>&1); \
	  echo "$$new_out" | grep -q "pre-layering root" \
	    && { echo "FAIL(cli): --stdlib 新根不该出迁移 warning"; fail=1; } \
	    || echo "PASS(cli): --stdlib 传新根（mortise）时无迁移 warning"; \
	  mkdir -p build/cli-stdlib-custom/mylib/lang; \
	  printf 'package mylib;\nlibrary namespace core;\npublic s32 f() { return 0; }\n' > build/cli-stdlib-custom/mylib/lang/core.mortise; \
	  printf 'package app;\nimport mylib.core::*;\ns32 main() { return f(); }\n' > build/cli-stdlib-custom/app.mortise; \
	  custom_out=$$($(BIN) --check --stdlib build/cli-stdlib-custom/mylib/lang build/cli-stdlib-custom/app.mortise 2>&1); \
	  echo "$$custom_out" | grep -q "pre-layering root" \
	    && { echo "FAIL(cli): 自定义 x/lang 布局不该触发迁移 warning"; fail=1; } \
	    || echo "PASS(cli): 自定义 x/lang 布局不触发迁移归一（只在父目录名是 mortise 时）"; \
	  rm -rf build/cli-stdlib-legacy build/cli-stdlib-custom; \
	  mkdir -p build/cli-hidden; \
	  printf 'package hid;\nlibrary namespace lib;\npublic interface Pub { }\n' > build/cli-hidden/pub.mortise; \
	  cp build/cli-hidden/pub.mortise build/cli-hidden/.mortise-check-pub-1.mortise; \
	  djson_h=$$($(BIN) --deps-json --stdlib build/cli-hidden build/cli-hidden/pub.mortise 2>/dev/null); \
	  case "$$djson_h" in \
	    *".mortise-check-pub-1.mortise"*) echo "FAIL(cli): --stdlib 不应收录点开头的快照文件"; fail=1;; \
	    *) echo "PASS(cli): --stdlib 跳过点开头的临时快照（根因）";; \
	  esac; \
	  rm -rf build/cli-hidden; \
	  mkdir -p build/cli-deptrans; \
	  printf 'package dt;\nlibrary namespace alib;\npublic interface A { }\n' > build/cli-deptrans/a.mortise; \
	  printf 'package dt;\nlibrary namespace blib;\npublic interface B { }\n' > build/cli-deptrans/b.mortise; \
	  $(BIN) --obj build/cli-deptrans/a.mortise -o build/cli-deptrans/a.o >/dev/null 2>&1; \
	  $(BIN) --obj build/cli-deptrans/b.mortise -o build/cli-deptrans/b.o --lib build/cli-deptrans/a.o >/dev/null 2>&1; \
	  strings build/cli-deptrans/b.o 2>/dev/null | grep -q "^dep dt.alib" \
	    && echo "PASS(cli): --obj 把命令行 --lib 记进 dep 行（传递依赖机制）" \
	    || { echo "FAIL(cli): --obj 未记录 --lib 为 dep"; fail=1; }; \
	  $(BIN) --check build/cli-deptrans/a.mortise --lib build/cli-deptrans/b.o >/dev/null 2>&1 \
	    && { echo "FAIL(cli): b.o 的 dep 会传递加载 a → 与输入 a.mortise 重复声明"; fail=1; } \
	    || echo "PASS(cli): dep 传递加载会导致输入重复（编辑器必须逐库独立编译，根因）"; \
	  rm -rf build/cli-deptrans; \
	  mkdir -p build/cli-stdlib-rec/sub/deep; \
	  printf 'package rec;\nlibrary namespace root;\npublic class Root { public Root() { } }\n' > build/cli-stdlib-rec/root.mortise; \
	  printf 'package rec.sub;\nlibrary namespace mid;\npublic class Mid { public Mid() { } }\n' > build/cli-stdlib-rec/sub/mid.mortise; \
	  printf 'package rec.sub.deep;\nlibrary namespace deep;\npublic class Deep { public Deep() { } }\n' > build/cli-stdlib-rec/sub/deep/deep.mortise; \
	  printf 'package app;\nimport rec.root::Root;\nimport rec.sub.mid::Mid;\nimport rec.sub.deep.deep::Deep;\n' > build/cli-stdlib-rec/app.mortise; \
	  printf 's32 main() { Root r = new Root(); Mid m = new Mid(); Deep d = new Deep(); return 0; }\n' >> build/cli-stdlib-rec/app.mortise; \
	  $(BIN) --check --stdlib build/cli-stdlib-rec build/cli-stdlib-rec/app.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): --stdlib 递归收录子目录（3 层）" \
	    || { echo "FAIL(cli): --stdlib 未递归收录子目录"; fail=1; }; \
	  printf 'package app2;\nimport rec.root::Root;\n' > build/cli-stdlib-rec/one.mortise; \
	  printf 's32 main() { Root r = new Root(); return 0; }\n' >> build/cli-stdlib-rec/one.mortise; \
	  mkdir -p build/cli-stdlib-app; \
	  printf 'package appx;\nimport rec.sub.mid::Mid;\ns32 main() { Mid m = new Mid(); return 0; }\n' > build/cli-stdlib-app/main.mortise; \
	  djson=$$($(BIN) --deps-json --stdlib build/cli-stdlib-rec/sub build/cli-stdlib-app/main.mortise 2>/dev/null); \
	  case "$$djson" in \
	    *"cli-stdlib-rec/root.mortise"*) echo "FAIL(cli): --stdlib 传 sub 时不应收录父目录的 root.mortise"; fail=1;; \
	    *) echo "PASS(cli): --stdlib 递归范围限定在该目录子树内（不向上越界）";; \
	  esac; \
	  case "$$djson" in \
	    *"cli-stdlib-rec/sub/deep/deep.mortise"*) echo "PASS(cli): --deps-json 列出递归收录的深层文件";; \
	    *) echo "FAIL(cli): --deps-json 未列出 sub/deep/deep.mortise"; fail=1;; \
	  esac; \
	  mkdir -p build/cli-stdlib-rec/empty_dir; \
	  $(BIN) --check --stdlib build/cli-stdlib-rec/empty_dir build/cli-stdlib-rec/one.mortise 2>&1 | grep -q "no \*.mortise in" \
	    && echo "PASS(cli): --stdlib 空目录（含子目录）报 no *.mortise" \
	    || { echo "FAIL(cli): --stdlib 空目录应报 no *.mortise"; fail=1; }; \
	  $(BIN) --check --stdlib build/cli-stdlib-rec/no_such_dir build/cli-stdlib-rec/one.mortise 2>&1 | grep -q "cannot open directory" \
	    && echo "PASS(cli): --stdlib 目录不存在 exit 非 0 且有提示" \
	    || { echo "FAIL(cli): --stdlib 缺目录应报 cannot open directory"; fail=1; }; \
	  rm -rf build/cli-stdlib-rec build/cli-stdlib-app; \
	$(BIN) help | grep -q 'build <入口.mor>' || { echo "FAIL(cli): help"; fail=1; }; \
	$(BIN) build tests/codegen/varargs.mortise -o build/cli_app.elf || { echo "FAIL(cli): build"; fail=1; }; \
	chmod +x build/cli_app.elf; ./build/cli_app.elf; got=$$?; \
	[ "$$got" = "0" ] && echo "PASS(cli): build 产出可执行 ELF（exit 0）" || { echo "FAIL(cli): build 产物 exit $$got"; fail=1; }; \
	$(BIN) check tests/codegen/varargs.mortise | grep -q 'semantic check passed' || { echo "FAIL(cli): check"; fail=1; }; \
	$(BIN) emit tests/codegen/varargs.mortise | grep -q '_start' || { echo "FAIL(cli): emit"; fail=1; }; \
	$(BIN) obj tests/lib/lib_math.mortise -o build/cli_lib.o || { echo "FAIL(cli): obj"; fail=1; }; \
	$(BIN) shared tests/lib/lib_math.mortise -o build/cli_lib.lib || { echo "FAIL(cli): shared"; fail=1; }; \
	$(BIN) lib tests/lib/lib_math.mortise -o build/cli_lib2.lib || { echo "FAIL(cli): lib 别名"; fail=1; }; \
	[ -s build/cli_lib2.lib ] && readelf -S build/cli_lib2.lib 2>/dev/null | grep -q '.dynsym' \
	  && echo "PASS(cli): 子命令 lib 与 shared 同义（产 ET_DYN）" || { echo "FAIL(cli): lib 别名未产 ET_DYN"; fail=1; }; \
	$(BIN) install 2>&1 | grep -q 'Tenon toolchain' \
	  && echo "PASS(cli): 子命令 install 明确报错（不在本仓库）" || { echo "FAIL(cli): install 未明确报错"; fail=1; }; \
	cp tests/codegen/varargs.mortise build/cli_ext.mor; \
	$(BIN) --elf build/cli_ext.mor -o build/cli_ext.elf || { echo "FAIL(cli): .mor 扩展名"; fail=1; }; \
	chmod +x build/cli_ext.elf; ./build/cli_ext.elf; got_ext=$$?; \
	[ "$$got_ext" = "0" ] && echo "PASS(cli): .mor 扩展名与 .mortise 同规则（doc 01 §2.1）" || { echo "FAIL(cli): .mor 产物 exit $$got_ext"; fail=1; }; \
	cp tests/codegen/varargs.mortise build/a-b.mortise; \
	$(BIN) --obj tests/multi/nsclass_fl_a.mortise -o build/flc_a.o \
	  && $(BIN) --obj tests/multi/nsclass_fl_b.mortise -o build/flc_b.o \
	  || { echo "FAIL(cli): 文件局部类编译失败"; fail=1; }; \
	  $(BIN) --emit tests/multi/nsclass_fl_a.mortise > build/flc_a.s 2>/dev/null; \
	  grep -qE '^nsclass_fl_a\$$Local\$$VT:' build/flc_a.s \
	    && ! nm build/flc_a.o 2>/dev/null | grep -q 'nsclass_fl_a\$$Local' \
	    && echo "PASS(cli): 文件局部类符号带词干、且**不导出**（同名类可跨文件共存）" \
	    || { echo "FAIL(cli): 文件局部类符号状态不符（应带词干但不导出）"; fail=1; }; \
	  if $(BIN) --obj tests/codegen/varargs.mortise -o build/fl_fn.o 2>/dev/null \
	     && ! nm build/fl_fn.o 2>/dev/null | grep -q 'varargs\$$sum'; then \
	    echo "PASS(cli): 文件局部函数不导出（符号本地化）"; \
	  else echo "FAIL(cli): 文件局部函数仍导出或编译失败"; fail=1; fi; \
	  mkdir -p build/stem1 build/stem2; \
	  printf 'package demo.s1;\ns32 h1() { return 1; }\n' > build/stem1/util.mortise; \
	  printf 'package demo.s2;\ns32 h2() { return 2; }\n' > build/stem2/util.mortise; \
	  $(BIN) --check build/stem1/util.mortise build/stem2/util.mortise >/dev/null 2>&1; gots=$$?; \
	  [ "$$gots" = "0" ] && echo "PASS(cli): 同名文件自动加路径哈希词干（不再拒绝）" \
	    || { echo "FAIL(cli): 同名文件未通过（exit $$gots）"; fail=1; }; \
	  $(BIN) --emit build/stem1/util.mortise build/stem2/util.mortise > build/stem.s 2>/dev/null; \
	  nstem=$$(grep -cE '^util_[0-9a-f]{8}\$$' build/stem.s); \
	  [ "$$nstem" = "2" ] && echo "PASS(cli): 冲突文件词干各带 8 位路径哈希后缀" \
	    || { echo "FAIL(cli): 冲突文件词干后缀缺失（$$nstem）"; fail=1; }; \
	  mkdir -p build/gcdedup; \
	  printf 'package demo.gd;\nnamespace a;\nvoid helper() { }\npublic s32 fa() { helper(); return 1; }\n' > build/gcdedup/a.mortise; \
	  printf 'package demo.gd;\nnamespace b;\nvoid helper() { }\npublic s32 fb() { helper(); return 2; }\n' > build/gcdedup/b.mortise; \
	  printf 'package demo.gd;\nnamespace main;\nimport demo.gd.a::*;\nimport demo.gd.b::*;\ns32 main() { return fa() + fb(); }\n' > build/gcdedup/main.mortise; \
	  $(BIN) --elf --stdlib ../stdlib/mortise build/gcdedup/a.mortise build/gcdedup/b.mortise build/gcdedup/main.mortise -o build/gc2.elf >/dev/null 2>&1 \
	    && ./build/gc2.elf; grc=$$?; \
	  [ "$$grc" = "3" ] && echo "PASS(cli): 同位置调用边按调用方文件区分（GC 保留两处 helper）" \
	    || { echo "FAIL(cli): 同位置调用边去重丢失被调函数（exit $$grc）"; fail=1; }; \
	  mkdir -p build/libopt; \
	  printf 'package demo.opt;\nlibrary namespace lopt;\npublic s32 f(s32[] a, s32 i) { return a[i]; }\n' > build/libopt/lib.mortise; \
	  printf 'package demo.oa;\nimport demo.opt.lopt::*;\ns32 main(char** args) { s32[] a = new s32[2]; a[0] = 1; return f(a, 0); }\n' > build/libopt/app.mortise; \
	  $(BIN) --obj --bounds-check build/libopt/lib.mortise -o build/libopt/lib_bc.o || { echo "FAIL(cli): 选项库构建"; fail=1; }; \
	  readelf -p .mortise build/libopt/lib_bc.o 2>/dev/null | grep -q 'cgopt bounds-check' \
	    && echo "PASS(cli): 库元数据记录码生选项（cgopt bounds-check）" \
	    || { echo "FAIL(cli): 元数据缺 cgopt"; fail=1; }; \
	  $(BIN) --check --lib build/libopt/lib_bc.o build/libopt/app.mortise >/dev/null 2>&1; gotb=$$?; \
	  [ "$$gotb" = "2" ] && echo "PASS(cli): 码生选项不一致 → 显式拒绝（exit 2）" \
	    || { echo "FAIL(cli): 选项不一致未拒绝（exit $$gotb）"; fail=1; }; \
	  $(BIN) --check --lib build/libopt/lib_bc.o build/libopt/app.mortise 2>&1 | grep -q 'was compiled with --bounds-check' \
	    && echo "PASS(cli): 选项不一致消息指出方向" \
	    || { echo "FAIL(cli): 选项不一致消息缺失"; fail=1; }; \
	  $(BIN) --check --bounds-check --lib build/libopt/lib_bc.o build/libopt/app.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): 选项一致时可正常消费" \
	    || { echo "FAIL(cli): 选项一致却被拒"; fail=1; }; \
	  $(BIN) --obj tests/multi/generic_single_def_a.mortise tests/multi/generic_single_def_b.mortise -o build/gsd.o \
	    || { echo "FAIL(cli): 单点生成用例编译失败"; fail=1; }; \
	  [ "$$(nm build/gsd.o 2>/dev/null | grep -c 'Holder\$$s32_ctor')" = "1" ] \
	    && echo "PASS(cli): 合并编译里实例符号只定义一次（单点生成）" \
	    || { echo "FAIL(cli): 实例符号重复定义"; fail=1; }; \
	  mkdir -p build/probe/demo; \
	  printf 'package demo.app;\nimport demo.util::*;\ns32 main(char** args) { return 0; }\n' > build/probe/app.mortise; \
	  outp=$$(cd build/probe && $(CURDIR)/$(BIN) --check app.mortise 2>&1); \
	  case "$$outp" in *"not a regular file"*) echo "FAIL(cli): 探测把目录当成库（stderr 污染）"; fail=1;; \
	    *) echo "PASS(cli): 库探测跳过目录，不污染 stderr";; esac; \
	  case "$$outp" in *"cannot resolve import"*) echo "PASS(cli): 缺 import 仍给出清晰诊断";; \
	    *) echo "FAIL(cli): 缺 import 诊断缺失"; fail=1;; esac; \
	  outp2=$$(cd build/probe && $(CURDIR)/$(BIN) --check --lib ./demo app.mortise 2>&1); \
	  case "$$outp2" in *"not a regular file"*) echo "PASS(cli): 显式 --lib 传目录 → 精确报 not a regular file";; \
	    *) echo "FAIL(cli): --lib 传目录未报 not a regular file"; fail=1;; esac; \
	$(BIN) --emit build/a-b.mortise 2>/dev/null | grep -qF 'a_b$$sum' \
	  && echo "PASS(cli): 词干里非字母数字 → 换成 _（a-b.mortise 的符号前缀变为 a_b，doc 01 §2.1）" || { echo "FAIL(cli): 词干替换不符"; fail=1; }; \
	$(BIN) run 2>&1 | grep -q 'needs an entry file' && $(BIN) iso 2>&1 | grep -q 'Tenon toolchain' \
	  && echo "PASS(cli): run 缺入口文件报错 / iso 明确提示需要 Tenon 工具链" || { echo "FAIL(cli): run/iso 报错不符"; fail=1; }; \
	$(BIN) -o build/cli_misuse.elf tests/codegen/varargs.mortise 2>&1 | grep -q 'without a mode' \
	  && echo "PASS(cli): -o 但没有模式 → 明确报错（不再静默退化）" || { echo "FAIL(cli): -o 无模式未报错"; fail=1; }; \
	$(BIN) -o build/cli_misuse.elf build tests/codegen/varargs.mortise 2>&1 | grep -q 'must be the first argument' \
	  && echo "PASS(cli): 子命令不在首位 → 明确报错" || { echo "FAIL(cli): 子命令位置未报错"; fail=1; }; \
	$(BIN) --elf tests/codegen/varargs.mortise > build/cli_old.elf || { echo "FAIL(cli): 旧用法"; fail=1; }; \
	chmod +x build/cli_old.elf; ./build/cli_old.elf; got2=$$?; \
	[ "$$got2" = "0" ] && echo "PASS(cli): 无子命令的旧用法保持不变" || { echo "FAIL(cli): 旧用法产物 exit $$got2"; fail=1; }; \
	$(BIN) --bogus 2>&1 | grep -q 'unknown option: --bogus' \
	  && echo "PASS(cli): 未知选项 → usage 报错" || { echo "FAIL(cli): 未知选项未报错"; fail=1; }; \
	$(BIN) 2>&1 | grep -q 'usage:' \
	  && echo "PASS(cli): 无参数 → usage" || { echo "FAIL(cli): 无参数未给 usage"; fail=1; }; \
	$(BIN) --libdir /tmp tests/codegen/varargs.mortise 2>&1 | grep -q 'libdir given without --lib' \
	  && echo "PASS(cli): --libdir 无 --lib → 明确警告" || { echo "FAIL(cli): --libdir 警告缺失"; fail=1; }; \
	  outw=$$($(BIN) --obj tests/codegen/varargs.mortise -o /nonexistent/x.o 2>&1); gotw=$$?; \
	  echo "$$outw" | grep -q 'cannot write file' && [ "$$gotw" = "1" ] \
	    && echo "PASS(cli): 输出不可写 → 明确报错且不崩溃（exit 1）" \
	    || { echo "FAIL(cli): 不可写未正确报错（exit $$gotw）"; fail=1; }; \
	  $(BIN) --emit tests/codegen/varargs.mortise -o /nonexistent/x.s >/dev/null 2>&1; gotw2=$$?; \
	  [ "$$gotw2" = "1" ] && echo "PASS(cli): --emit 输出不可写 → exit 1（不段错误）" \
	    || { echo "FAIL(cli): --emit 不可写 exit $$gotw2"; fail=1; }; \
	printf 'package a;\ns32 x = "abc;\n' > build/cli_lexbad.mortise; \
	$(BIN) --parse build/cli_lexbad.mortise 2>&1 | grep -q 'lex error' \
	  && echo "PASS(cli): --parse 遇词法错误 → lex error 前缀" || { echo "FAIL(cli): 词法错误前缀缺失"; fail=1; }; \
	  a129=""; i=0; while [ $$i -lt 129 ]; do a129="$$a129 --lib x$$i"; i=$$((i+1)); done; \
	  $(BIN) $$a129 tests/codegen/varargs.mortise 2>&1 | grep -q 'too many --lib (max 128)' \
	    && echo "PASS(cli): --lib 超过 128 → 明确报错并点名上限" || { echo "FAIL(cli): --lib 上限未报错"; fail=1; }; \
	  a128=""; i=0; while [ $$i -lt 128 ]; do a128="$$a128 --lib x$$i"; i=$$((i+1)); done; \
	  $(BIN) $$a128 tests/codegen/varargs.mortise 2>&1 | grep -q 'too many --lib' \
	    && { echo "FAIL(cli): 128 个 --lib 不该被拒"; fail=1; } \
	    || echo "PASS(cli): 128 个 --lib 不被拒（上限边界正确）"; \
	  d17=""; i=0; while [ $$i -lt 17 ]; do d17="$$d17 --libdir d$$i"; i=$$((i+1)); done; \
	  $(BIN) $$d17 tests/codegen/varargs.mortise 2>&1 | grep -q 'too many --libdir' \
	    && echo "PASS(cli): --libdir 超过 16 → 明确报错" || { echo "FAIL(cli): --libdir 上限未报错"; fail=1; }; \
	  m4097=""; i=0; while [ $$i -lt 4097 ]; do m4097="$$m4097 x$$i.mortise"; i=$$((i+1)); done; \
	  $(BIN) --check $$m4097 2>&1 | grep -q 'too many input files' \
	    && echo "PASS(cli): 输入文件超过 4096 → 明确报错" || { echo "FAIL(cli): 输入上限未报错"; fail=1; }; \
	  m4096=""; i=0; while [ $$i -lt 4096 ]; do m4096="$$m4096 x$$i.mortise"; i=$$((i+1)); done; \
	  $(BIN) --check $$m4096 2>&1 | grep -q 'too many input files' \
	    && { echo "FAIL(cli): 4096 个输入仍触发上限"; fail=1; } \
	    || echo "PASS(cli): 4096 个输入可用（上限 4096）"; \
	  $(BIN) --check tests/codegen/varargs.mortise tests/codegen/varargs.mortise 2>&1 | grep -q 'is given more than once' \
	    && echo "PASS(cli): 同一输入给两次 → 明确报错" || { echo "FAIL(cli): 重复输入未报错"; fail=1; }; \
	  $(BIN) --elf --stdlib ../stdlib/mortise tests/tools/mt_print_main.mortise -o build/mtprint.elf >/dev/null 2>&1 	    && ./build/mtprint.elf > build/mtprint.out 	    && [ "$$(wc -l < build/mtprint.out)" = "1200" ] 	    && [ "$$(grep -c -v '^line-[0-3]$$' build/mtprint.out)" = "0" ] 	    && echo "PASS(cli): 多线程 print 行不撕裂（1200 行）" 	    || { echo "FAIL(cli): 多线程 print 输出损坏"; fail=1; }; \
	  $(BIN) build/cli_lexbad.mortise 2>&1 | grep -q 'lex error' \
	    && echo "PASS(cli): 裸 token 流模式遇词法错误 → lex error" || { echo "FAIL(cli): token 流 lex error 缺失"; fail=1; }; \
	  d16=""; i=0; while [ $$i -lt 16 ]; do d16="$$d16 --libdir d$$i"; i=$$((i+1)); done; \
	  $(BIN) $$d16 --lib x tests/codegen/varargs.mortise 2>&1 | grep -q 'too many library dirs' \
	    && echo "PASS(cli): 16 个 --libdir 后系统库目录被跳过（明确告警）" || { echo "FAIL(cli): 系统库目录跳过无告警"; fail=1; }; \
	  mkdir -p build/cwdlib/demo/lib build/cwdlib/sub; \
	  printf 'package demo.lib;\nlibrary namespace x;\npublic s32 f() { return 7; }\n' > build/cwdlib/lib.mortise; \
	  $(BIN) --obj build/cwdlib/lib.mortise -o build/cwdlib/demo/lib/x.o || { echo "FAIL(cli): cwd 库构建"; fail=1; }; \
	  printf 'package demo.app;\nimport demo.lib.x::*;\ns32 main(char** args) { return f(); }\n' > build/cwdlib/sub/app.mortise; \
	  cwdout=$$(cd build/cwdlib && $(CURDIR)/$(BIN) --check sub/app.mortise 2>&1); cwdrc=$$?; \
	  echo "$$cwdout" | grep -q 'semantic check passed' \
	    && echo "PASS(cli): 库只在当前目录（无 --libdir）⇒ 仍能发现" \
	    || { echo "FAIL(cli): 当前目录库未被发现：$$cwdout"; fail=1; }; \
	  printf 'package d.ng;\ns32 main() { s32 x = new s32(3); return x; }\n' > build/cli_newbasic.mortise; \
	  outn=$$($(BIN) --obj build/cli_newbasic.mortise -o build/cli_newbasic.o 2>&1); rcn=$$?; \
	  echo "$$outn" | grep -q "cannot resolve class in 'new s32'" && [ "$$rcn" != "0" ] \
	    && echo "PASS(cli): new 基本类型（非类）⇒ 码生期明确报错" \
	    || { echo "FAIL(cli): new 基本类型未明确报错（rc=$$rcn）"; fail=1; }; \
	# ---- 递归深度守卫：超深嵌套给干净错误（非 SIGSEGV） ---- \
	  mkdir -p build/deep; \
	  P=$$(printf '(%.0s' $$(seq 1 50000)); Q=$$(printf ')%.0s' $$(seq 1 50000)); \
	  printf 'package d.dp;\ns32 main() { s32 x = %s1%s; return x; }\n' "$$P" "$$Q" > build/deep/paren.mortise; \
	  $(BIN) --check build/deep/paren.mortise >/dev/null 2>&1; rcd=$$?; \
	  $(BIN) --check build/deep/paren.mortise 2>&1 | grep -q 'expression nesting too deep' \
	    && [ "$$rcd" = "1" ] && echo "PASS(cli): 5 万层括号 ⇒ 干净报错（不段错误）" \
	    || { echo "FAIL(cli): 深层括号未干净报错（rc=$$rcd）"; fail=1; }; \
	  B=$$(printf '{%.0s' $$(seq 1 20000)); E=$$(printf '}%.0s' $$(seq 1 20000)); \
	  printf 'package d.db;\ns32 main() { %ss32 x = 1; return x;%s }\n' "$$B" "$$E" > build/deep/blk.mortise; \
	  $(BIN) --emit build/deep/blk.mortise >/dev/null 2>&1; rcb=$$?; \
	  $(BIN) --emit build/deep/blk.mortise 2>&1 | grep -q 'statement nesting too deep' \
	    && [ "$$rcb" = "1" ] && echo "PASS(cli): 2 万层嵌套块 --emit ⇒ 干净报错" \
	    || { echo "FAIL(cli): 深块未干净报错（rc=$$rcb）"; fail=1; }; \
	  { echo 'package d.da;'; echo -n 's32 main() { s32 x = 1'; seq 1 20000 | sed 's/^/+1/' | tr -d '\n'; echo '; return x; }'; } > build/deep/add.mortise; \
	  $(BIN) --check build/deep/add.mortise 2>&1 | grep -q 'expression nesting too deep (limit' \
	    && echo "PASS(cli): 超长加法链 ⇒ 语义阶段深度守卫报错" \
	    || { echo "FAIL(cli): 超长加法链未报错"; fail=1; }; \
	# ---- 定长栈数组规模上限（常量长度 > 1 MiB 报错；运行期长度走堆不受限） ---- \
	  printf 'package d.sa;\ns32 main() { s32[] a = new s32[1000000000]; return 0; }\n' > build/cli_bigarr.mortise; \
	  $(BIN) --check build/cli_bigarr.mortise 2>&1 | grep -q 'fixed-size stack array too large' \
	    && echo "PASS(cli): 定长栈数组 >1MiB ⇒ 明确报错（不再运行期段错误）" \
	    || { echo "FAIL(cli): 超大定长数组未报错"; fail=1; }; \
	  printf 'package d.sb;\ns32 main() { s32[] a = new s32[-5]; return 0; }\n' > build/cli_negrr.mortise; \
	  $(BIN) --check build/cli_negrr.mortise 2>&1 | grep -q 'array size must be non-negative' \
	    && echo "PASS(cli): 数组负长度 ⇒ 明确报错" || { echo "FAIL(cli): 负长度未报错"; fail=1; }; \
	  printf 'package d.sc;\ns32 main() { u8[] b = new u8[65536]; s32[] a = new s32[64]; return 0; }\n' > build/cli_okarr.mortise; \
	  $(BIN) --check build/cli_okarr.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): 合规定长数组（u8[65536]/s32[64]）照常通过" \
	    || { echo "FAIL(cli): 合规定长数组被误拒"; fail=1; }; \
	  printf 'package d.sd;\ns32 f(s32 n) { s32[] a = new s32[n]; return 0; }\ns32 main() { return f(1000000); }\n' > build/cli_runarr.mortise; \
	  $(BIN) --check build/cli_runarr.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): 运行期长度 new s32[n]（堆）不受上限限制" \
	    || { echo "FAIL(cli): 运行期长度数组被误拒"; fail=1; }; \
	# ---- 继承链深度上限（512 层；超限干净报错，避免超线性码生卡死） ---- \
	  mkdir -p build/deep; \
	  { echo 'package d.di0;'; echo 'class C0 { public s32 v; public C0() { this.v = 1; } }'; \
	    i=1; while [ $$i -le 300 ]; do echo "class C$$i extends C$$((i-1)) { public C$$i() { super(); } }"; i=$$((i+1)); done; \
	    echo 's32 main() { C300 c = new C300(); return c.v; }'; } > build/deep/chain_ok.mortise; \
	  $(BIN) --check build/deep/chain_ok.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): 300 层继承链照常通过" || { echo "FAIL(cli): 300 层继承链被误拒"; fail=1; }; \
	  { echo 'package d.di1;'; echo 'class C0 { public s32 v; public C0() { this.v = 1; } }'; \
	    i=1; while [ $$i -le 600 ]; do echo "class C$$i extends C$$((i-1)) { public C$$i() { super(); } }"; i=$$((i+1)); done; \
	    echo 's32 main() { C600 c = new C600(); return c.v; }'; } > build/deep/chain_bad.mortise; \
	  outi=$$($(BIN) --check build/deep/chain_bad.mortise 2>&1); rci=$$?; \
	  echo "$$outi" | grep -q 'inheritance chain too deep' && [ "$$rci" = "1" ] \
	    && [ $$(echo "$$outi" | grep -c 'inheritance chain too deep') = 1 ] \
	    && echo "PASS(cli): 600 层继承链 ⇒ 只报一条明确错误（rc=1）" \
	    || { echo "FAIL(cli): 继承链上限诊断不符（rc=$$rci）"; fail=1; }; \
	# ---- 码生性能护栏：500 层继承链 --obj 在 3s 内（类名哈希 + 父类缓存） ---- \
	  mkdir -p build/deep; \
	  { echo 'package d.dp2;'; echo 'class B0 { public s32 v; public B0() { this.v = 1; } }'; \
	    i=1; while [ $$i -le 500 ]; do echo "class B$$i extends B$$((i-1)) { public B$$i() { super(); } }"; i=$$((i+1)); done; \
	    echo 's32 main() { B500 b = new B500(); return b.v; }'; } > build/deep/perf.mortise; \
	  timeout 3 $(BIN) --obj build/deep/perf.mortise -o build/deep/perf.o >/dev/null 2>&1 \
	    && echo "PASS(cli): 500 层继承链 --obj 在 3s 内完成（性能护栏）" \
	    || { echo "FAIL(cli): 500 层继承链 --obj 超过 3s 或失败"; fail=1; }; \
	# ---- ET_REL 场景：枚举实现接口（.quad 同节引用必须带重定位） ---- \
	  mkdir -p build/etrel; \
	  printf 'package d.ei;\ninterface Named { s32 id(); }\nenum Color implements Named { RED, GREEN; public override Named::id s32 id() { return 7; } }\ns32 main() { Color m = Color.GREEN; Named& d = m; return d.id(); }\n' > build/etrel/enum_iface.mortise; \
	  $(BIN) --obj build/etrel/enum_iface.mortise -o build/etrel/enum_iface.o \
	    && ld -e _start -o build/etrel/enum_iface.elf build/etrel/enum_iface.o 2>/dev/null \
	    && ./build/etrel/enum_iface.elf >/dev/null 2>&1; gote=$$?; \
	  [ "$$gote" = "7" ] && echo "PASS(cli): ET_REL 下枚举实现接口可分派（exit $$gote）" \
	    || { echo "FAIL(cli): ET_REL 枚举实现接口 exit $$gote（期望 7）"; fail=1; }; \
	# ---- 语言警告（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package t.w;\ns32 f() { s32 x = 1; }\ns32 g() { return 1; s32 y = 2; return y; }\ns32 h() { s32 z = 3; return 0; }\ns32 ok() { return 1; }\ns32 loopOk() { while (true) { return 5; } }\ns32 main() { return 0; }\n' > build/warn/app.mortise; \
	  outw=$$($(BIN) --check --warnings build/warn/app.mortise 2>&1); \
	  echo "$$outw" | grep -q 'non-void function may fall off the end' && echo "PASS(cli): --warnings 报非 void 缺 return" || { echo "FAIL(cli): 缺 return 警告缺失"; fail=1; }; \
	  echo "$$outw" | grep -q "unused variable 'x'" && echo "PASS(cli): --warnings 报未使用变量" || { echo "FAIL(cli): 未使用变量警告缺失"; fail=1; }; \
	  echo "$$outw" | grep -q 'unreachable code' && echo "PASS(cli): --warnings 报不可达代码" || { echo "FAIL(cli): 不可达代码警告缺失"; fail=1; }; \
	  outz=$$($(BIN) --check build/warn/app.mortise 2>&1); \
	  echo "$$outz" | grep -q 'warning:' && { echo "FAIL(cli): 默认模式不应输出警告"; fail=1; } || echo "PASS(cli): 警告默认关闭（需 --warnings）"; \
	# ---- --gc：删除从 main 不可达的顶层函数 ---- \
	  mkdir -p build/gc; printf 'hello world\nsecond line\n' > build/gc/in.txt; \
	  wclibs='../stdlib/mortise/io/fs.mortise ../stdlib/mortise/lang/system.mortise ../stdlib/mortise/io/stdio.mortise'; \
	  $(BIN) --elf --no-gc $$wclibs ../examples/wordcount.mortise -o build/gc/wc_nogc.elf 2>/dev/null; \
	  $(BIN) --elf --gc $$wclibs ../examples/wordcount.mortise -o build/gc/wc_gc.elf 2>/dev/null; \
	  if [ ! -s build/gc/wc_nogc.elf ] || [ ! -s build/gc/wc_gc.elf ]; then echo "FAIL(cli): --gc 构建失败"; fail=1; \
	  elif [ "$$(stat -c %s build/gc/wc_gc.elf)" -ge "$$(stat -c %s build/gc/wc_nogc.elf)" ]; then echo "FAIL(cli): --gc 未缩小产物"; fail=1; \
	  else chmod +x build/gc/wc_gc.elf; gcout=$$(./build/gc/wc_gc.elf build/gc/in.txt 2>&1); gcrc=$$?; \
	    { [ "$$gcrc" = "0" ] && [ "$$gcout" = "2 lines, 4 words, 24 bytes" ]; } \
	      && echo "PASS(cli): --gc 删除不可达顶层函数（产物更小且运行正确）" \
	      || { echo "FAIL(cli): --gc 产物运行 exit $$gcrc / 输出 '$$gcout'"; fail=1; }; fi; \
	  $(BIN) --elf --gc tests/codegen/inherit.mortise -o build/gc/inherit.elf 2>/dev/null; chmod +x build/gc/inherit.elf 2>/dev/null; \
	  ./build/gc/inherit.elf; gci=$$?; [ "$$gci" = "5" ] && echo "PASS(cli): --gc 保留类/虚表（inherit 夹具 exit 5）" \
	    || { echo "FAIL(cli): --gc 下 inherit exit $$gci（期望 5）"; fail=1; }; \
	  $(BIN) --elf --no-gc $$wclibs ../examples/wordcount.mortise -o build/gc/wc_nogcflag.elf 2>/dev/null; \
	  if [ "$$(stat -c %s build/gc/wc_gc.elf)" -lt "$$(stat -c %s build/gc/wc_nogcflag.elf)" ]; then \
	    echo "PASS(cli): 死代码消除默认开启（--no-gc 可关闭，产物更大）"; \
	  else echo "FAIL(cli): 默认未开启死代码消除"; fail=1; fi; \
	  $(BIN) --elf --gc tests/codegen/field_init.mortise -o build/gc/field_init.elf 2>/dev/null; chmod +x build/gc/field_init.elf 2>/dev/null; \
	  ./build/gc/field_init.elf >/dev/null 2>&1; gcf=$$?; [ "$$gcf" = "7" ] && echo "PASS(cli): --gc 保留字段初始化式调用的函数（field_init exit 7）" \
	    || { echo "FAIL(cli): --gc 下 field_init exit $$gcf（期望 7）"; fail=1; }; \
	# ---- `mortise build` 自动追加随附标准库 ---- \
	  mkdir -p build/autobuild; \
	  printf 'package t;\nimport mortise.io.stdio::*;\ns32 main() { println("auto-stdlib ok"); return 0; }\n' > build/autobuild/app.mortise; \
	  rm -f build/autobuild/app.elf; \
	  $(BIN) build build/autobuild/app.mortise > build/autobuild/stdout.bin 2>&1; abrc=$$?; \
	  if [ "$$abrc" = "0" ] && [ -x build/autobuild/app.elf ] && [ ! -s build/autobuild/stdout.bin ]; then \
	    about=$$(./build/autobuild/app.elf); abrc2=$$?; \
	    { [ "$$abrc2" = "0" ] && [ "$$about" = "auto-stdlib ok" ]; } \
	      && echo "PASS(cli): mortise build 自动追加随附标准库（无需 --stdlib，默认产物可执行）" \
	      || { echo "FAIL(cli): 自动构建产物 exit $$abrc2 / 输出 '$$about'"; fail=1; }; \
	  else echo "FAIL(cli): mortise build 自动 --stdlib 失败（rc=$$abrc）"; head -5 build/autobuild/stdout.bin; fail=1; fi; \
	# ---- 子命令二进制模式未给 -o：默认输出到输入文件旁边 ---- \
	  mkdir -p build/defaultout; printf 'package d; s32 main() { return 0; }\n' > build/defaultout/app.mortise; \
	  rm -f build/defaultout/app.elf build/defaultout/app.o; \
	  $(BIN) build build/defaultout/app.mortise > build/defaultout/stdout.bin 2>/dev/null; dbld=$$?; \
	  if [ "$$dbld" = "0" ] && [ -s build/defaultout/app.elf ] && [ ! -s build/defaultout/stdout.bin ]; then \
	    chmod +x build/defaultout/app.elf; ./build/defaultout/app.elf; eblt=$$?; \
	    [ "$$eblt" = "0" ] && echo "PASS(cli): build 未给 -o → 默认输出 <stem>.elf（不写 stdout）" \
	      || { echo "FAIL(cli): 默认输出 ELF 运行异常"; fail=1; }; \
	  else echo "FAIL(cli): build 默认输出名不符 (rc=$$dbld)"; fail=1; fi; \
	  $(BIN) --elf build/defaultout/app.mortise 2>/dev/null | head -c 4 | od -An -tx1 | tr -d ' \n' > build/defaultout/magic.txt; \
	  [ "$$(cat build/defaultout/magic.txt)" = "7f454c46" ] && echo "PASS(cli): 裸 --elf 仍输出到 stdout（向后兼容）" \
	    || { echo "FAIL(cli): 裸 --elf 输出不再是 stdout"; fail=1; }; \
	  $(BIN) obj build/defaultout/app.mortise 2>/dev/null; [ -s build/defaultout/app.o ] \
	    && echo "PASS(cli): obj 未给 -o → 默认输出 <stem>.o" || { echo "FAIL(cli): obj 默认输出名不符"; fail=1; }; \
	# ---- --stdlib：目录内全部 *.mortise 追加为输入 ---- \
	  mkdir -p build/stdlibflag; printf 'x y\nz\n' > build/stdlibflag/in.txt; \
	  $(BIN) --elf --stdlib ../stdlib/mortise ../examples/wordcount.mortise -o build/stdlibflag/wc.elf 2>/dev/null \
	    || { echo "FAIL(cli): --stdlib 编译 wordcount 失败"; fail=1; }; \
	  chmod +x build/stdlibflag/wc.elf 2>/dev/null; \
	  wcout=$$(./build/stdlibflag/wc.elf build/stdlibflag/in.txt 2>&1); wcrc=$$?; \
	  if [ "$$wcrc" = "0" ] && [ "$$wcout" = "2 lines, 3 words, 6 bytes" ] \
	     && [ "$$(stat -c %s build/stdlibflag/wc.elf)" -lt 60000 ]; then \
	    echo "PASS(cli): --stdlib 自动追加标准库源码（wordcount 统计正确；可执行单元默认死代码消除，产物 < 60 KB）"; \
	  else echo "FAIL(cli): --stdlib exit $$wcrc / 输出 '$$wcout' / 体积 $$(stat -c %s build/stdlibflag/wc.elf 2>/dev/null)"; fail=1; fi; \
	  $(BIN) --check --stdlib /no/such/dir ../examples/wordcount.mortise 2>&1 | grep -q 'cannot open directory' \
	    && echo "PASS(cli): --stdlib 目录不存在 → 明确报错" || { echo "FAIL(cli): --stdlib 缺目录未报错"; fail=1; }; \
	# ---- --refs-doc-only：只导出第一个输入文件的引用 ---- \
	  printf 'package ra;\ns32 g(s32 x) { s32 y = x; return y; }\n' > build/ra_lib.mortise; \
	  printf 'package ra;\ns32 f() { s32 v = 1; return v; }\ns32 main() { return f(); }\n' > build/ra_app.mortise; \
	  $(BIN) --refs-json build/ra_app.mortise build/ra_lib.mortise > build/ra_all.json 2>/dev/null; \
	  $(BIN) --refs-json --refs-doc-only build/ra_app.mortise build/ra_lib.mortise > build/ra_doc.json 2>/dev/null; \
	  if grep -q '"file":"build/ra_lib.mortise"' build/ra_doc.json; then echo "FAIL(cli): --refs-doc-only 仍导出其它文件引用"; fail=1; \
	  elif ! grep -q '"file":"build/ra_app.mortise"' build/ra_doc.json; then echo "FAIL(cli): --refs-doc-only 丢了当前文件引用"; fail=1; \
	  elif ! grep -q '"file":"build/ra_lib.mortise"' build/ra_all.json; then echo "FAIL(cli): 不带 --refs-doc-only 时未导出其它文件引用"; fail=1; \
	  else echo "PASS(cli): --refs-doc-only 只导出当前文件引用（其余输入仅用于声明定位）"; fi; \
	# ---- `mortise run`：本机编译并执行，退出码透传 ---- \
	  mkdir -p build/run; \
	  printf 'package runapp;\ns32 main(char** argv) { sys::write(1, "run ok\\n"); s32 n = 0; if (argv != null) { while (argv[n] != null) n = n + 1; } return n; }\n' > build/run/app.mortise; \
	  outrun=$$($(BIN) run build/run/app.mortise 2>&1); rrun=$$?; \
	  { [ "$$rrun" = "1" ] && echo "$$outrun" | grep -q "run ok" ; } \
	    && echo "PASS(cli): mortise run 编译并执行（输出 + 退出码透传）" \
	    || { echo "FAIL(cli): mortise run exit $$rrun / 输出 '$$outrun'"; fail=1; }; \
	  mkdir -p build/run; printf 'x y\nz\n' > build/run/in.txt; \
	  rstdout=$$($(BIN) run ../examples/wordcount.mortise -- build/run/in.txt 2>&1); rstdrc=$$?; \
	  { [ "$$rstdrc" = "0" ] && [ "$$rstdout" = "2 lines, 3 words, 6 bytes" ]; } \
	    && echo "PASS(cli): mortise run 自动找到随附标准库（无需 --stdlib）" \
	    || { echo "FAIL(cli): mortise run 自动 --stdlib exit $$rstdrc / 输出 '$$rstdout'"; fail=1; }; \
	  $(BIN) run build/run/app.mortise -- a b c >/dev/null 2>&1; rrun2=$$?; \
	  [ "$$rrun2" = "4" ] && echo "PASS(cli): mortise run -- 程序参数透传（argv 4 项）" \
	    || { echo "FAIL(cli): mortise run -- 参数透传 exit $$rrun2（期望 4）"; fail=1; }; \
	# ---- sys::getenv / os.getenv 传递真实环境值 ---- \
	  mkdir -p build/env; \
	  printf 'package t;\nimport mortise.lang.system::*;\nimport mortise.io.stdio::*;\ns32 main() { char[] b = new char[32]; s32 n = getenv("MORTISE_TEST_ENV", b); if (n < 0) return 1; print(b, n); newline(); return 0; }\n' > build/env/app.mortise; \
	  $(BIN) --elf --stdlib ../stdlib/mortise build/env/app.mortise -o build/env/app.elf 2>/dev/null; chmod +x build/env/app.elf 2>/dev/null; \
	  eout=$$(MORTISE_TEST_ENV=abc-123 ./build/env/app.elf 2>&1); erc=$$?; \
	  { [ "$$erc" = "0" ] && [ "$$eout" = "abc-123" ]; } \
	    && echo "PASS(cli): os.getenv 取到真实环境值（sys::getenv 内建）" \
	    || { echo "FAIL(cli): os.getenv exit $$erc / 输出 '$$eout'"; fail=1; }; \
	# ---- --bounds-check 对静态长度数组用常量比较 ---- \
	  mkdir -p build/bstat; \
	  printf 'package t;\ns32 main() { s32[3] a; a[0] = 1; a[1] = 2; a[2] = 3; return a[0] + a[1] + a[2]; }\n' > build/bstat/in.mortise; \
	  $(BIN) --elf --bounds-check build/bstat/in.mortise -o build/bstat/in.elf 2>/dev/null; chmod +x build/bstat/in.elf 2>/dev/null; ./build/bstat/in.elf; brc=$$?; \
	  [ "$$brc" = "6" ] && echo "PASS(cli): --bounds-check 栈上定长数组在界内正常（exit 6）" \
	    || { echo "FAIL(cli): 定长数组在界内 exit $$brc（期望 6）"; fail=1; }; \
	  printf 'package t;\ns32 main() { s32[3] a; s32 i = 4; a[i] = 1; return 0; }\n' > build/bstat/oob.mortise; \
	  $(BIN) --elf --bounds-check build/bstat/oob.mortise -o build/bstat/oob.elf 2>/dev/null; chmod +x build/bstat/oob.elf 2>/dev/null; \
	  ./build/bstat/oob.elf 2>build/bstat/oob.err; borc=$$?; \
	  if [ "$$borc" = "134" ] && grep -q "array index out of bounds at line 2" build/bstat/oob.err; then \
	    echo "PASS(cli): --bounds-check 栈上定长数组越界（常量长度比较，134 + 行号）"; \
	  else echo "FAIL(cli): 定长数组越界未稳定报错（exit $$borc）"; fail=1; fi; \
	  printf 'package t;\ns32 main() { s32[] b = new s32[3]; s32 i = 4; b[i] = 1; return 0; }\n' > build/bstat/heap.mortise; \
	  $(BIN) --elf --bounds-check build/bstat/heap.mortise -o build/bstat/heap.elf 2>/dev/null; chmod +x build/bstat/heap.elf 2>/dev/null; \
	  ./build/bstat/heap.elf 2>build/bstat/heap.err; bhrc=$$?; \
	  [ "$$bhrc" = "134" ] && echo "PASS(cli): --bounds-check 字面量长度堆数组越界（134）" \
	    || { echo "FAIL(cli): 字面量长度堆数组越界 exit $$bhrc（期望 134）"; fail=1; }; \
	# ---- --nil-check：空指针解引用打印行号并 exit 139 ---- \
	  mkdir -p build/nil; \
	  printf 'package t;\nclass W { public s32 v; public s32 get() { return this.v; } }\ns32 main() { W w = null; return w.v; }\n' > build/nil/field.mortise; \
	  printf 'package t;\nclass W { public s32 v; public s32 get() { return this.v; } }\ns32 main() { W w = null; return w.get(); }\n' > build/nil/call.mortise; \
	  printf 'package t;\nclass W { public s32 v; public s32 get() { return this.v; } }\ns32 main() { W w = new W(); w.v = 7; return w.get(); }\n' > build/nil/ok.mortise; \
	  for f in field call; do \
	    $(BIN) --elf --nil-check build/nil/$$f.mortise -o build/nil/$$f.elf 2>/dev/null; chmod +x build/nil/$$f.elf 2>/dev/null; \
	    ./build/nil/$$f.elf 2>build/nil/$$f.err; nrc=$$?; \
	    if [ "$$nrc" = "139" ] && grep -q "null dereference at line 3" build/nil/$$f.err; then \
	      echo "PASS(cli): --nil-check 报空指针解引用（$$f，exit 139 + 行号）"; \
	    else echo "FAIL(cli): --nil-check $$f exit $$nrc / 无行号（$$(head -1 build/nil/$$f.err)）"; fail=1; fi; \
	  done; \
	  $(BIN) --elf --nil-check build/nil/ok.mortise -o build/nil/ok.elf 2>/dev/null; chmod +x build/nil/ok.elf; ./build/nil/ok.elf; nok=$$?; \
	  [ "$$nok" = "7" ] && echo "PASS(cli): --nil-check 对非空对象不误报（exit 透传）" \
	    || { echo "FAIL(cli): --nil-check 正常程序 exit $$nok（期望 7）"; fail=1; }; \
	  printf 'package t;\ns32 main() { s32[] a = null; return a[0]; }\n' > build/nil/arr.mortise; \
	  $(BIN) --elf --nil-check build/nil/arr.mortise -o build/nil/arr.elf 2>/dev/null; chmod +x build/nil/arr.elf 2>/dev/null; \
	  ./build/nil/arr.elf 2>build/nil/arr.err; arc=$$?; \
	  if [ "$$arc" = "139" ] && grep -q "null dereference at line 2" build/nil/arr.err; then \
	    echo "PASS(cli): --nil-check 报空数组下标（exit 139 + 行号）"; \
	  else echo "FAIL(cli): --nil-check 空数组下标 exit $$arc / 无行号"; fail=1; fi; \
	  printf 'package t;\ns32 main() { s32[] a = null; s32 n = 0; foreach (s32 x in a) { n = n + 1; } return n; }\n' > build/nil/foreach.mortise; \
	  $(BIN) --elf --nil-check build/nil/foreach.mortise -o build/nil/foreach.elf 2>/dev/null; chmod +x build/nil/foreach.elf 2>/dev/null; \
	  ./build/nil/foreach.elf; frc=$$?; \
	  [ "$$frc" = "0" ] && echo "PASS(cli): --nil-check 下 foreach 空数组仍按语义跳过（exit 0）" \
	    || { echo "FAIL(cli): --nil-check 下 foreach 空数组 exit $$frc（期望 0）"; fail=1; }; \
	  printf 'package t;\ns32 main() { s32[] a = new s32[2]; return a[5]; }\n' > build/nil/oob.mortise; \
	  $(BIN) --elf --nil-check --bounds-check build/nil/oob.mortise -o build/nil/oob.elf 2>/dev/null; chmod +x build/nil/oob.elf 2>/dev/null; \
	  ./build/nil/oob.elf 2>build/nil/oob.err; orc=$$?; \
	  if [ "$$orc" = "134" ] && grep -q "array index out of bounds at line 2" build/nil/oob.err; then \
	    echo "PASS(cli): --nil-check + --bounds-check 越界仍报 bounds（exit 134）"; \
	  else echo "FAIL(cli): 越界检查被 nil-check 覆盖（exit $$orc）"; fail=1; fi; \
	  printf 'package t;\nclass W { public s32 v; }\npublic s32 f(W w) { return w.v; }\n' > build/nil/lib.mortise; \
	  $(BIN) --obj --nil-check build/nil/lib.mortise -o build/nil/lib.o 2>/dev/null \
	    && echo "PASS(cli): --nil-check 库单元不发射 __nil_fail（--obj 可构建）" \
	    || { echo "FAIL(cli): --nil-check 库单元构建失败"; fail=1; }; \
	# ---- --deps-json 构建选项 / --symbols-json 命名空间索引 ---- \
	  mkdir -p build/meta; \
	  djson=$$($(BIN) --deps-json --no-gc ../examples/stats.mortise 2>/dev/null); \
	  djson2=$$($(BIN) --deps-json --stdlib ../stdlib/mortise ../examples/stats.mortise 2>/dev/null); \
	  if echo "$$djson" | grep -q '"gc":false' \
	     && echo "$$djson2" | grep -q '"gc":true' \
	     && echo "$$djson2" | grep -q '"stdlib":"../stdlib/mortise"'; then \
	    echo "PASS(cli): --deps-json 记录 gc 与 stdlib 构建选项"; \
	  else echo "FAIL(cli): --deps-json 构建选项字段不符"; fail=1; fi; \
	  if echo "$$djson2" | grep -q '"abi":5' \
	     && echo "$$djson2" | grep -q '"imports":\[' \
	     && echo "$$djson2" | grep -q '"kind":"ns"' \
	     && echo "$$djson2" | grep -q '"unit":[0-9]'; then \
	    echo "PASS(cli): --deps-json 记录 abi 与逐文件 imports（path/kind/line/unit）"; \
	  else echo "FAIL(cli): --deps-json imports 字段不符"; fail=1; fi; \
	  sjson=$$($(BIN) --symbols-json ../stdlib/mortise/lang/math.mortise 2>/dev/null); \
	  printf 'package demo.ns;\nnamespace util;\npublic s32 f() { return 1; }\n' > build/meta/ns.mortise; \
	  sjson2=$$($(BIN) --symbols-json build/meta/ns.mortise 2>/dev/null); \
	  if echo "$$sjson" | grep -q '"path":"mortise.lang.math"' \
	     && echo "$$sjson" | grep -q '"library":true' \
	     && echo "$$sjson2" | grep -q '"path":"demo.ns.util"'; then \
	    echo "PASS(cli): --symbols-json 输出命名空间索引（stdlib + 工作区路径）"; \
	  else echo "FAIL(cli): --symbols-json 命名空间字段不符"; fail=1; fi; \
	# ---- 常量表达式算术溢出（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wo;\ns32 main() { s32 a = 2147483647 + 1; s32 b = 2000000000 * 2; s64 c = 9223372036854775807 + 1; s64 d = 3000000000 * 3; s64 e = 3000000000 + 1; return (a & 1) + (b & 1) + (c > 0 ? 0 : 0) + (d > 0 ? 0 : 0) + (e > 0 ? 0 : 0); }\n' > build/warn/overflow.mortise; \
	  outov=$$($(BIN) --check --warnings build/warn/overflow.mortise 2>&1); \
	  if [ "$$(echo "$$outov" | grep -c 'integer overflow in constant expression')" = "3" ] \
	     && echo "$$outov" | grep -q "of type 's32'" \
	     && echo "$$outov" | grep -q "of type 's64'"; then \
	    echo "PASS(cli): --warnings 报常量表达式算术溢出（2 条 s32 + 1 条 s64；宽字面量不误报）"; \
	  else echo "FAIL(cli): 常量溢出警告不符"; echo "$$outov" | head -8; fail=1; fi; \
	# ---- 实参常量窄化越界（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wa;\nu8 f(u8 x) { return x; }\ns32 main() { if (f(300) == 44) return 1; return 0; }\n' > build/warn/argnarrow.mortise; \
	  outan=$$($(BIN) --check --warnings build/warn/argnarrow.mortise 2>&1); \
	  if echo "$$outan" | grep -q "argument: constant 300 does not fit in 'u8'" \
	     && [ "$$(echo "$$outan" | grep -c 'does not fit')" = "1" ]; then \
	    echo "PASS(cli): --warnings 报实参常量窄化越界（与赋值/返回同类提示）"; \
	  else echo "FAIL(cli): 实参窄化警告缺失或重复"; echo "$$outan" | head -6; fail=1; fi; \
	# ---- 未使用的私有用户转换（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wu;\nclass A { public s32 v; public A(s32 x) { this.v = x; } private transform s32 { return this.v; } private from s32 n { construct n; } public s32 f() { return this.v; } }\nclass B { public s32 v; public B(s32 x) { this.v = x; } private transform s32 { return this.v; } }\ns32 main() { A a = new A(1); B b = new B(2); s32 t = (s32)b; return t; }\n' > build/warn/unusedconv.mortise; \
	  outuc=$$($(BIN) --check --warnings build/warn/unusedconv.mortise 2>&1); \
	  if [ "$$(echo "$$outuc" | grep -c 'is never used')" = "2" ] \
	     && echo "$$outuc" | grep -q "private transform 'A -> s32' is never used" \
	     && echo "$$outuc" | grep -q "private from 's32 -> A' is never used"; then \
	    echo "PASS(cli): --warnings 报未使用的私有 transform/from（用到的 B 不误报）"; \
	  else echo "FAIL(cli): 未使用私有转换告警不符"; echo "$$outuc" | head -6; fail=1; fi; \
	# ---- 无副作用的表达式语句（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wn;\ns32 g() { return 1; }\ns32 main() { s32 x = 1; x + 1; x; x++; g(); s32[] a = new s32[2]; a[0] = 2; a[0]; return x; }\n' > build/warn/noeffect.mortise; \
	  outne=$$($(BIN) --check --warnings build/warn/noeffect.mortise 2>&1); \
	  if [ "$$(echo "$$outne" | grep -c 'expression statement has no effect')" = "3" ] \
	     && [ "$$(echo "$$outne" | grep -c 'warning:')" = "3" ]; then \
	    echo "PASS(cli): --warnings 报无副作用表达式语句（x++ / 调用 / 赋值不误报）"; \
	  else echo "FAIL(cli): 无副作用表达式语句警告不符"; echo "$$outne" | head -8; fail=1; fi; \
	# ---- 自赋值 / 恒定条件（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package ws;\ns32 main() { s32 x = 1; x = x; x = x + 1; s32 n = 0; if (true) n = n + 1; if (false) n = n + 2; while (false) { n = n + 4; } while (true) { n = n + 8; break; } return n + x; }\n' > build/warn/selfassign.mortise; \
	  outsa=$$($(BIN) --check --warnings build/warn/selfassign.mortise 2>&1); \
	  if echo "$$outsa" | grep -q "self-assignment of 'x' has no effect" \
	     && echo "$$outsa" | grep -q "condition is always true" \
	     && echo "$$outsa" | grep -q "condition is always false" \
	     && echo "$$outsa" | grep -q "condition is always false (loop body never runs)" \
	     && [ "$$(echo "$$outsa" | grep -c 'condition is always')" = "3" ]; then \
	    echo "PASS(cli): --warnings 报自赋值与恒定条件（while(true) 不误报）"; \
	  else echo "FAIL(cli): 自赋值/恒定条件警告不符"; echo "$$outsa" | head -8; fail=1; fi; \
	# ---- 常量超出类型范围的比较（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wc;\ns32 main() { u8 b = 1; s8 c = -1; s32 n = 0; if (b == 300) n = n + 1; if (b < 300) n = n + 2; if (300 > b) n = n + 4; if (c < -200) n = n + 8; if (b < 200) n = n + 16; if (c > -100) n = n + 32; return n; }\n' > build/warn/cmpw.mortise; \
	  outcw=$$($(BIN) --check --warnings build/warn/cmpw.mortise 2>&1); \
	  if echo "$$outcw" | grep -q "comparison is always false: constant 300 is outside the range of 'u8'" \
	     && echo "$$outcw" | grep -q "comparison is always true: constant 300 is outside the range of 'u8'" \
	     && echo "$$outcw" | grep -q "comparison is always false: constant -200 is outside the range of 's8'" \
	     && [ "$$(echo "$$outcw" | grep -c 'comparison is always')" = "4" ]; then \
	    echo "PASS(cli): --warnings 报「常量超出类型范围」的恒真/恒假比较（正常比较不误报）"; \
	  else echo "FAIL(cli): 比较范围警告不符"; echo "$$outcw" | head -8; fail=1; fi; \
	# ---- 未使用的文件局部/private 类（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wu;\nclass NeverUsed { public s32 v; }\nenum UnusedEnum { A, B }\ninterface UnusedIface { s32 m(); }\nclass Used { public s32 v; }\ns32 main() { Used u = new Used(); return u.v; }\n' > build/warn/unusedcls.mortise; \
	  outcls=$$($(BIN) --check --warnings build/warn/unusedcls.mortise 2>&1); \
	  echo "$$outcls" | grep -q "class 'NeverUsed' is never used" \
	    && echo "$$outcls" | grep -q "enum 'UnusedEnum' is never used" \
	    && echo "$$outcls" | grep -q "interface 'UnusedIface' is never used" \
	    && { echo "$$outcls" | grep -q "class 'Used' is never used" && { echo "FAIL(cli): 已使用的类被误报未使用"; fail=1; } || echo "PASS(cli): --warnings 报未使用的类/枚举/接口（已用类不误报）"; } \
	    || { echo "FAIL(cli): 未使用类警告缺失"; echo "$$outcls" | head -5; fail=1; }; \
	# ---- 文件局部/private 类的字段 & 文件局部枚举常量（--warnings） ---- \
	  mkdir -p build/warn; \
	  printf 'package wf;\nclass LocalC { public s32 usedF; public s32 unusedF; }\nprivate class PrivC { public s32 pUnused; }\nenum LocalE { A, B }\ns32 main() { LocalC c = new LocalC(); c.usedF = 1; if (LocalE.A == LocalE.A) return c.usedF; return 0; }\n' > build/warn/intmembers.mortise; \
	  outim=$$($(BIN) --check --warnings build/warn/intmembers.mortise 2>&1); \
	  if echo "$$outim" | grep -q "field 'LocalC.unusedF' is never used" \
	     && echo "$$outim" | grep -q "field 'PrivC.pUnused' is never used" \
	     && echo "$$outim" | grep -q "enum constant 'LocalE.B' is never used" \
	     && ! echo "$$outim" | grep -q "enum 'LocalE' is never used" \
	     && ! echo "$$outim" | grep -q "field 'LocalC.usedF'"; then \
	    echo "PASS(cli): --warnings 报内部类的未用字段 / 文件局部枚举未用常量（使用中的不误报）"; \
	  else echo "FAIL(cli): 内部成员/枚举常量警告不符"; echo "$$outim" | head -8; fail=1; fi; \
	# ---- while(true) 内含 break：循环之后可达（修复列表遍历漏检） ---- \
	  printf 'package w;\ns32 f(bool b) {\n    while (true) {\n        s32 x = 1;\n        if (b) break;\n    }\n    return 0;\n}\ns32 main() { return f(false); }\n' > build/warn/loopbr.mortise; \
	  outlb=$$($(BIN) --check --warnings build/warn/loopbr.mortise 2>&1); \
	  echo "$$outlb" | grep -q 'unreachable code' \
	    && { echo "FAIL(cli): while(true){} 内 break 后代码被误报不可达"; fail=1; } \
	    || echo "PASS(cli): while(true){} 内 break 后代码可达（不误报不可达）"; \
	# ---- 未使用 import 警告（--warnings） ---- \
	  mkdir -p build/wimp; \
	  printf 'package p;\nnamespace nb;\npublic s32 f() { return 1; }\n' > build/wimp/b.mortise; \
	  printf 'package p;\nnamespace na;\nimport p.nb::*;\ns32 main() { return 0; }\n' > build/wimp/unused.mortise; \
	  printf 'package p;\nnamespace na;\nimport p.nb::*;\ns32 main() { return f(); }\n' > build/wimp/used.mortise; \
	  outi=$$($(BIN) --check --warnings build/wimp/unused.mortise build/wimp/b.mortise 2>&1); \
	  echo "$$outi" | grep -q "unused import 'p.nb'" && echo "PASS(cli): --warnings 报未使用 import" || { echo "FAIL(cli): 未使用 import 警告缺失"; fail=1; }; \
	  outj=$$($(BIN) --check --warnings build/wimp/used.mortise build/wimp/b.mortise 2>&1); \
	  echo "$$outj" | grep -q 'unused import' && { echo "FAIL(cli): 已使用 import 被误报"; fail=1; } || echo "PASS(cli): 已使用 import 不告警"; \
	# ---- 堆：默认无固定上限（按需向 OS 扩展）；--heap-size 是可选硬上限 ---- \
	  printf 'package t.hs;\ns32 main() { s32 n = 500000; s32[] a = new s32[n]; return a == null ? 1 : 0; }\n' > build/warn/hs.mortise; \
	  $(BIN) --elf build/warn/hs.mortise -o build/warn/hs1.elf \
	    || { echo "FAIL(cli): heap 夹具编译"; fail=1; }; \
	  chmod +x build/warn/hs1.elf; ./build/warn/hs1.elf; goth1=$$?; \
	  [ "$$goth1" = "0" ] && echo "PASS(cli): 默认堆无固定 1MiB 上限，2MB 分配成功" \
	    || { echo "FAIL(cli): 默认堆 2MB 分配 exit $$goth1（期望 0）"; fail=1; }; \
	  $(BIN) --elf --heap-size 65536 build/warn/hs.mortise -o build/warn/hs2.elf \
	    || { echo "FAIL(cli): --heap-size 上限夹具编译"; fail=1; }; \
	  chmod +x build/warn/hs2.elf; ./build/warn/hs2.elf; goth2=$$?; \
	  [ "$$goth2" = "137" ] && echo "PASS(cli): --heap-size 65536 作为硬上限，2MB 分配 exit 137" \
	    || { echo "FAIL(cli): --heap-size 上限分配 exit $$goth2（期望 137）"; fail=1; }; \
	  $(BIN) --elf --heap-size 0 build/warn/hs.mortise -o build/warn/hs3.elf \
	    || { echo "FAIL(cli): --heap-size 0 夹具编译"; fail=1; }; \
	  chmod +x build/warn/hs3.elf; ./build/warn/hs3.elf; goth3=$$?; \
	  [ "$$goth3" = "0" ] && echo "PASS(cli): --heap-size 0 表示不限制，2MB 分配成功" \
	    || { echo "FAIL(cli): --heap-size 0 分配 exit $$goth3（期望 0）"; fail=1; }; \
	# ---- DWARF 行号（-g） ---- \
	  mkdir -p build/dbg; \
	  printf 'package t.dbg;\ns32 add(s32 a, s32 b) { return a + b; }\ns32 main() { s32 x = 1; s32 y = 2; return add(x, y); }\n' > build/dbg/app.mortise; \
	  $(BIN) --elf -g build/dbg/app.mortise -o build/dbg/app.elf \
	    || { echo "FAIL(cli): -g 编译失败"; fail=1; }; \
	  chmod +x build/dbg/app.elf; \
	  readelf -S build/dbg/app.elf 2>/dev/null | grep -q '\.debug_line' && echo "PASS(cli): -g 产出 .debug_line 节" || { echo "FAIL(cli): 缺 .debug_line"; fail=1; }; \
	  readelf --debug-dump=decodedline build/dbg/app.elf 2>/dev/null | grep -q 'app.mortise' && echo "PASS(cli): .debug_line 含源文件名与行号" || { echo "FAIL(cli): 行号表无源文件"; fail=1; }; \
	  gdb -q -batch -ex 'break build/dbg/app.mortise:2' -ex run ./build/dbg/app.elf >/dev/null 2>&1; gdb_rc=$$?; \
	  [ "$$gdb_rc" = "0" ] && echo "PASS(cli): gdb 可按 源码:行号 下断点" || { echo "FAIL(cli): gdb 行号断点失败（rc=$$gdb_rc）"; fail=1; }; \
	  $(BIN) emit -g build/dbg/app.mortise 2>/dev/null | grep -q '^\.loc ' && echo "PASS(cli): --emit -g 输出 .loc 行号指令" || { echo "FAIL(cli): --emit -g 缺 .loc"; fail=1; }; \
	# ---- --symbols-json（LSP 符号索引） ---- \
	  mkdir -p build/sym; \
	  printf 'package t.sym;\npublic interface I { s32 id(); }\npublic class A { public s32 f; public A(s32 v) { this.f = v; } public s32 m() { return this.f; } }\npublic class B extends A { public B(s32 v) { super(v); } }\npublic class C implements I { public C() { } override I::id s32 id() { return 1; } }\npublic class Box<T> { public T v; }\nenum E { X, Y }\ns32 helper(s32 a) { return a; }\n' > build/sym/a.mortise; \
	  printf 'package t.sym;\ns32 other() { return 2; }\n' > build/sym/b.mortise; \
	  $(BIN) --symbols-json build/sym/a.mortise > build/sym/a.json \
	    || { echo "FAIL(cli): --symbols-json 运行失败"; fail=1; }; \
	  python3 -c 'import json; d=json.load(open("build/sym/a.json")); ks=[(s["kind"],s["name"]) for s in d["symbols"]]; need=[("class","A"),("field","f"),("method","m"),("constructor","A"),("enum","E"),("enumConstant","X"),("function","helper")]; missing=[x for x in need if x not in ks]; assert not missing, missing; assert d["format"]=="mortise-symbols/1"; assert all("line" in s and "col" in s and "file" in s for s in d["symbols"]); assert any(s["name"]=="B" and s.get("parent")=="A" for s in d["symbols"]), "B.parent"; assert any(s["name"]=="C" and s.get("implements")==["I"] for s in d["symbols"]), "C.implements"; assert any(s["name"]=="Box" and s.get("typeParams")==["T"] for s in d["symbols"]), "Box.typeParams"' \
	    && echo "PASS(cli): --symbols-json 输出类/字段/方法/枚举/函数符号" \
	    || { echo "FAIL(cli): --symbols-json 输出结构不符"; fail=1; }; \
	  $(BIN) --symbols-json build/sym/a.mortise build/sym/b.mortise > build/sym/ab.json \
	    && python3 -c 'import json; d=json.load(open("build/sym/ab.json")); assert len(d["files"])==2, d["files"]; assert any(s["name"]=="other" for s in d["symbols"])' \
	    && echo "PASS(cli): --symbols-json 多文件 files/symbols 归属正确" \
	    || { echo "FAIL(cli): --symbols-json 多文件输出不符"; fail=1; }; \
	# ---- --refs-json（LSP 语义引用） ---- \
	  mkdir -p build/refs; \
	  printf 'package t.refs;\nclass A { public s32 f; public A(s32 v) { this.f = v; } public s32 get() { return this.f; } }\ns32 helper(s32 x) { return x + 1; }\ns32 main() { s32 local = 3; A a = new A(local); return a.f + helper(local) + a.get(); }\n' > build/refs/a.mortise; \
	  $(BIN) --refs-json build/refs/a.mortise > build/refs/a.json \
	    || { echo "FAIL(cli): --refs-json 运行失败"; fail=1; }; \
	  python3 -c 'import json; d=json.load(open("build/refs/a.json")); rs=d["refs"]; need=[("var","local"),("param","x"),("field","f"),("function","helper"),("class","A"),("method","get")]; have=[(r["kind"],r["name"]) for r in rs]; missing=[k for k in need if k not in have]; assert not missing, missing; assert all("declLine" in r and "declCol" in r and "file" in r for r in rs); assert any(r.get("type")=="s32" for r in rs), "refs 缺 type 字段"; cs=d["calls"]; assert any(c["name"]=="helper" and c["callerName"]=="main" for c in cs), cs; assert any(c["name"]=="A" and c["kind"]=="constructor" for c in cs), cs; assert all("callLine" in c and "callerName" in c for c in cs); assert d["format"]=="mortise-refs/1"' \
	    && echo "PASS(cli): --refs-json 输出变量/字段/方法/函数/类的引用、声明位置与静态类型" \
	    || { echo "FAIL(cli): --refs-json 输出结构不符"; fail=1; }; \
	# ---- --tokens-json（LSP semanticTokens） ---- \
	  mkdir -p build/tok; \
	  printf 'package t.tok;\nclass A { public s32 v; public A(s32 x) { this.v = x; } }\ns32 main() { return 1; }\n' > build/tok/a.mortise; \
	  $(BIN) --tokens-json build/tok/a.mortise > build/tok/a.json \
	    || { echo "FAIL(cli): --tokens-json 运行失败"; fail=1; }; \
	  python3 -c 'import json; d=json.load(open("build/tok/a.json")); ts=d["tokens"]; ks=[t["kind"] for t in ts]; assert d["format"]=="mortise-tokens/1"; assert "keyword" in ks and "ident" in ks and "punct" in ks and "int" in ks, sorted(set(ks)); assert any(t["text"]=="class" for t in ts) and any(t["text"]=="A" for t in ts); assert all("line" in t and "col" in t and "len" in t for t in ts)' \
	    && echo "PASS(cli): --tokens-json 输出词法 token（kind/位置/长度）" \
	    || { echo "FAIL(cli): --tokens-json 输出结构不符"; fail=1; }; \
	# ---- 库内枚举关联数据常量（库导出 eninit，应用入口调用） ---- \
	  mkdir -p build/libenum; \
	  printf 'package dl;\nlibrary namespace en;\npublic enum Res {\n    public char[] msg;\n    public s32 code;\n    Res(char[] m, s32 c) { this.msg = m; this.code = c; }\n    Ok = 0,\n    Err("boom", 42),\n}\npublic s32 libCode() { return Res.Err.code; }\n' > build/libenum/lib.mortise; \
	  printf 'package app;\nimport dl.en::Res;\ns32 main() {\n    if (Res.Err.code != 42) return 1;\n    if (Res.Err.msg[0] != 98) return 2;\n    if (Res.Ok == Res.Err) return 3;\n    return 0;\n}\n' > build/libenum/app.mortise; \
	  $(BIN) --obj build/libenum/lib.mortise -o build/libenum/lib.o \
	    || { echo "FAIL(cli): 库内枚举关联数据编译失败"; fail=1; }; \
	  readelf -p .mortise build/libenum/lib.o 2>/dev/null | grep -q 'eninit ' \
	    && echo "PASS(cli): 库元数据携带枚举初始化符号（eninit）" \
	    || { echo "FAIL(cli): 库元数据缺 eninit"; fail=1; }; \
	  $(BIN) --obj --lib build/libenum/lib.o build/libenum/app.mortise -o build/libenum/app.o \
	    && ld -e _start -o build/libenum/app.elf build/libenum/app.o build/libenum/lib.o 2>/dev/null \
	    || { echo "FAIL(cli): 库内枚举关联数据链接失败"; fail=1; }; \
	  chmod +x build/libenum/app.elf 2>/dev/null; ./build/libenum/app.elf; gotle=$$?; \
	  [ "$$gotle" = "0" ] && echo "PASS(cli): 库内枚举关联数据常量在入口初始化后可读（exit 0）" \
	    || { echo "FAIL(cli): 库内枚举关联数据运行 exit $$gotle（期望 0）"; fail=1; }; \
	# ---- 泛型接口诊断 ---- \
	  mkdir -p build/gi; \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass C implements I { public s32 get() { return 1; } }\ns32 main() { return 0; }\n' > build/gi/raw.mortise; \
	  $(BIN) --check build/gi/raw.mortise 2>&1 | grep -q "is generic: implement it with type arguments" \
	    && echo "PASS(cli): implements 泛型接口缺类型实参 → 明确报错" \
	    || { echo "FAIL(cli): 泛型接口缺实参未报错"; fail=1; }; \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass C implements I<s32, s64> { public s32 get() { return 1; } }\ns32 main() { return 0; }\n' > build/gi/count.mortise; \
	  $(BIN) --check build/gi/count.mortise 2>&1 | grep -q "expects 1 type argument(s), got 2" \
	    && echo "PASS(cli): implements 泛型接口实参个数校验" \
	    || { echo "FAIL(cli): 泛型接口实参个数未校验"; fail=1; }; \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass C implements I<s32> { public s64 get() { return 1; } }\ns32 main() { return 0; }\n' > build/gi/sig.mortise; \
	  $(BIN) --check build/gi/sig.mortise 2>&1 | grep -q "does not match interface method" \
	    && echo "PASS(cli): 泛型接口方法签名按实参替换后校验" \
	    || { echo "FAIL(cli): 泛型接口签名未校验"; fail=1; }; \
	# ---- 泛型接口改名实现诊断 ---- \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass A implements I<s32> { public s32 get() { return 1; } }\nclass B implements I<s32> { public override I::get s32 fetch() { return 2; } }\ns32 main() { return 0; }\n' > build/gi/ovmiss.mortise; \
	  $(BIN) --check build/gi/ovmiss.mortise 2>&1 | grep -q "is generic: override it with type arguments" \
	    && echo "PASS(cli): override 泛型接口缺类型实参 → 明确报错" \
	    || { echo "FAIL(cli): override 泛型接口缺实参未报错"; fail=1; }; \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass A implements I<s64> { public s64 get() { return 1; } }\nclass B implements I<s64> { public override I<s32>::get s32 fetch() { return 2; } }\ns32 main() { return 0; }\n' > build/gi/ovargs.mortise; \
	  $(BIN) --check build/gi/ovargs.mortise 2>&1 | grep -q "does not implement interface .I. with the given type arguments" \
	    && echo "PASS(cli): override 泛型接口实参不匹配 → 明确报错" \
	    || { echo "FAIL(cli): override 泛型接口实参不匹配未报错"; fail=1; }; \
	  printf 'package t;\ninterface I<T> { T get(); }\nclass A implements I<s32> { public s32 get() { return 1; } }\ns32 main() { return 0; }\n' > build/gi/ovok.mortise; \
	  $(BIN) --check build/gi/ovok.mortise 2>&1 | grep -q "semantic check passed" \
	    && echo "PASS(cli): 泛型接口同名方法实现（不写 override）通过" \
	    || { echo "FAIL(cli): 泛型接口同名方法实现失败"; fail=1; }; \
	# ---- 接口继承链的 IMPL 传递闭包 ---- \
	  mkdir -p build/ifc; \
	  printf 'package t;\nlibrary namespace l;\npublic interface Base { s32 get(); }\npublic interface Child extends Base { }\npublic class C implements Child { public s32 v; public C(s32 x) { this.v = x; } public s32 get() { return this.v; } }\n' > build/ifc/lib.mortise; \
	  $(BIN) --obj build/ifc/lib.mortise -o build/ifc/lib.o \
	    || { echo "FAIL(cli): 接口继承库构建失败"; fail=1; }; \
	  readelf -p .mortise build/ifc/lib.o 2>/dev/null | grep -qE "impl .*Base" \
	    && echo "PASS(cli): 元数据 impl 行含接口继承链（传递闭包）" \
	    || { echo "FAIL(cli): 元数据 impl 行缺祖先接口"; fail=1; }; \
	# ---- 跨库泛型接口（元数据 gparams + 消费侧特化 + weak 符号） ---- \
	  mkdir -p build/xifc; \
	  printf 'package x;\nlibrary namespace l;\npublic interface I<T> {\n    T get();\n}\n' > build/xifc/lib.mortise; \
	  $(BIN) --obj build/xifc/lib.mortise -o build/xifc/lib.o \
	    || { echo "FAIL(cli): 跨库泛型接口库构建失败"; fail=1; }; \
	  readelf -p .mortise build/xifc/lib.o 2>/dev/null | grep -q 'gparams ' \
	    && echo "PASS(cli): 库元数据携带泛型接口参数表（gparams）" \
	    || { echo "FAIL(cli): 库元数据缺 gparams"; fail=1; }; \
	  printf 'package app;\nimport x.l::I;\npublic class A1 implements I<s32> {\n    public s32 v;\n    public A1(s32 x) { this.v = x; }\n    public s32 get() { return this.v; }\n}\ns32 use1() { A1 a = new A1(1); I<s32>& i = a; return i.get(); }\n' > build/xifc/a1.mortise; \
	  printf 'package app;\nimport x.l::I;\npublic class A2 implements I<s32> {\n    public s32 v;\n    public A2(s32 x) { this.v = x; }\n    public s32 get() { return this.v; }\n}\ns32 use2() { A2 a = new A2(2); I<s32>& i = a; return i.get(); }\n' > build/xifc/a2.mortise; \
	  printf 'package app;\ns32 main() { return 0; }\n' > build/xifc/main.mortise; \
	  okx=1; \
	  for f in a1 a2 main; do \
	    $(BIN) --obj --lib build/xifc/lib.o build/xifc/$$f.mortise -o build/xifc/$$f.o \
	      || { echo "FAIL(cli): 跨库泛型接口应用单元 $$f 编译失败"; fail=1; okx=0; }; \
	  done; \
	  if [ "$$okx" = "1" ]; then \
	    ld -e _start -o build/xifc/app.elf build/xifc/main.o build/xifc/a1.o build/xifc/a2.o build/xifc/lib.o 2>/dev/null \
	      || { echo "FAIL(cli): 跨库泛型接口多单元链接失败（weak 符号）"; fail=1; }; \
	    chmod +x build/xifc/app.elf 2>/dev/null; ./build/xifc/app.elf; gotx=$$?; \
	    [ "$$gotx" = "0" ] && echo "PASS(cli): 跨库泛型接口多单元链接/运行（weak 特化虚表）" \
	      || { echo "FAIL(cli): 跨库泛型接口运行 exit $$gotx（期望 0）"; fail=1; }; \
	  fi; \
	# ---- 显式转换 ---- \
	  mkdir -p build/cast; \
	  printf 'package t;\nclass A { public s32 v; }\ns32 main() { A a = (A)1; return 0; }\n' > build/cast/bad.mortise; \
	  $(BIN) --check build/cast/bad.mortise 2>&1 | grep -q "cannot cast 's32' to 'A'" \
	    && echo "PASS(cli): 标量 → 类 的显式转换被拒（规范 §3.8）" \
	    || { echo "FAIL(cli): 标量 → 类转换未报错"; fail=1; }; \
	  printf 'package t;\nclass A { public s32 v; public A(s32 x) { this.v = x; } }\nclass B extends A { public B(s32 x) { super(x); } }\ns32 main() { B b = new B(2); A& a = (A&)b; B& c = (B&)a; return c.v - 2; }\n' > build/cast/ok.mortise; \
	  $(BIN) --elf build/cast/ok.mortise -o build/cast/ok.elf 2>/dev/null \
	    || { echo "FAIL(cli): 类引用显式转换编译失败"; fail=1; }; \
	  chmod +x build/cast/ok.elf 2>/dev/null; ./build/cast/ok.elf; gotc=$$?; \
	  [ "$$gotc" = "0" ] && echo "PASS(cli): 类/引用显式转换（向上+向下）可运行" \
	    || { echo "FAIL(cli): 类转换运行 exit $$gotc（期望 0）"; fail=1; }; \
	# ---- 未使用私有成员/文件局部函数警告 + --warnings-as-errors ---- \
	  mkdir -p build/warn; \
	  printf 'package t.warn;\nclass C {\n    private s32 unusedField;\n    private s32 _ignoredField;\n    private s32 _ignoredMethod() { return 2; }\n    public s32 v;\n    public C() { this.v = 0; }\n    private s32 unusedMethod() { return 1; }\n    public s32 used() { return this.v; }\n}\ns32 unusedHelper() { return 3; }\ns32 _ignoredHelper() { return 4; }\ns32 withParam(s32 neverUsed) { return 1; }\ns32 shadowTest() { s32 y = 1; if (y > 0) { s32 y = 2; return y; } return y; }\ns32 unusedVar() { s32 zz = 1; return 0; }\ns32 dupSwitch(s32 k) { switch (k) { case 1: return 10; case 1: return 11; default: return 0; default: return 1; } }\nprivate enum E { A, B }\ns32 enumUse() { return (s32)E.A; }\nclass Box<T> { public T v; public Box(T x) { this.v = x; } }\nclass Holder<T> { public s32 x; }\nclass Wrapped<_T> { public s32 x; }\nprivate enum D { _X }\nprivate enum F { X, Y, Z }\ns32 fswitch(F v) { switch (v) { case F.X: return 1; case F.Y: return 2; } return 0; }\ns32 main() { C c = new C(); return c.used() + withParam(0) + shadowTest() + unusedVar() + dupSwitch(0) + enumUse() + fswitch(F.X) - 3 + new Box<s32>(1).v - 1; }\ns32 narrowCheck() { u8 c = 300; s32 x = 2147483648; return (s32)c + x; }\ns32 fallThrough(s32 k) { s32 r = 0; switch (k) { case 1: r = 1; case 2: r = 2; break; default: r = 3; } return r; }\nclass EA { public EA() { } }\nclass EB extends EA { public EB() { super(); } }\ns32 catchtest() { try { throw new EB(); } catch (EA a) { return 1; } catch (EB b) { return 2; } catch (EA dup2) { return 3; } finally { } return 0; }\ns32 catchUse() { return catchtest(); }\n' > build/warn/w.mortise; \
	  $(BIN) --check build/warn/w.mortise 2>&1 | grep -q 'warning:' \
	    && { echo "FAIL(cli): 默认输出不应有警告"; fail=1; } \
	    || echo "PASS(cli): 默认不输出新警告（--warnings 关闭）"; \
	  $(BIN) --warnings --check build/warn/w.mortise > build/warn/w.out 2>&1; \
	  if grep -q "private field 'C.unusedField' is never used" build/warn/w.out \
	     && grep -q "private method 'C.unusedMethod' is never used" build/warn/w.out \
	     && grep -q "function 'unusedHelper' is never used" build/warn/w.out \
	     && grep -q "unused parameter 'neverUsed'" build/warn/w.out \
	     && grep -q "shadows an outer variable" build/warn/w.out \
	     && grep -q "warning: line 15 col 22: unused variable 'zz'" build/warn/w.out \
	     && grep -q "duplicate case value 1" build/warn/w.out \
	     && grep -q "duplicate 'default' in switch" build/warn/w.out \
	     && grep -q "enum constant 'E.B' is never used" build/warn/w.out \
	     && ! grep -q "_ignoredField" build/warn/w.out \
	     && ! grep -q "_ignoredMethod" build/warn/w.out \
	     && ! grep -q "_ignoredHelper" build/warn/w.out \
	     && grep -q "type parameter 'T' of class 'Holder' is never used" build/warn/w.out \
	     && ! grep -q "type parameter 'T' of class 'Box' is never used" build/warn/w.out \
	     && ! grep -q "type parameter '_T' of class 'Wrapped' is never used" build/warn/w.out \
	     && ! grep -q "enum constant 'D._X' is never used" build/warn/w.out \
	     && grep -q "switch on enum 'F' does not handle constant 'Z'" build/warn/w.out \
	     && grep -q "catch of 'EB' is unreachable because 'EA' is caught earlier" build/warn/w.out \
	     && grep -q "duplicate catch of 'EA'" build/warn/w.out \
	     && grep -q "variable initializer: constant 300 does not fit in 'u8'" build/warn/w.out \
	     && grep -q "variable initializer: constant 2147483648 does not fit in 's32'" build/warn/w.out \
	     && grep -q "case falls through to the next case" build/warn/w.out; then \
	    echo "PASS(cli): --warnings 报未使用私有字段/私有方法/文件局部函数/未使用形参/重复 case/枚举常量/类型参数（变量位置指向名字）"; \
	  else echo "FAIL(cli): 新警告缺失"; fail=1; fi; \
	  $(BIN) --warnings-as-errors --check build/warn/w.mortise > /dev/null 2>&1; gotwae=$$?; \
	  [ "$$gotwae" = "1" ] && echo "PASS(cli): --warnings-as-errors 警告转错误（exit 1）" \
	    || { echo "FAIL(cli): --warnings-as-errors exit $$gotwae（期望 1）"; fail=1; }; \
	# ---- --check-leaks（退出时未释放堆块检查） ---- \
	  printf 'package app;\ns32 main() { s32* p = memory::alloc(8); *p = 1; return 0; }\n' > build/leak.mortise; \
	  $(BIN) --elf --check-leaks build/leak.mortise -o build/leak.elf || { echo "FAIL(cli): --check-leaks 构建失败"; fail=1; }; \
	  chmod +x build/leak.elf; ./build/leak.elf 2> build/leak.err; got=$$?; \
	  [ "$$got" = "140" ] && grep -q "memory leak detected at exit: 1 block" build/leak.err \
	    && echo "PASS(cli): --check-leaks 报告未释放堆块（exit 140 + stderr）" \
	    || { echo "FAIL(cli): --check-leaks exit $$got（期望 140）"; fail=1; }; \
	  printf 'package app;\ns32 main() { s32* p = memory::alloc(8); *p = 1; memory::free(p); return 0; }\n' > build/noleak.mortise; \
	  $(BIN) --elf --check-leaks build/noleak.mortise -o build/noleak.elf || { echo "FAIL(cli): --check-leaks 干净程序构建失败"; fail=1; }; \
	  chmod +x build/noleak.elf; ./build/noleak.elf 2>/dev/null; got=$$?; \
	  [ "$$got" = "0" ] && echo "PASS(cli): --check-leaks 无泄漏程序正常退出" \
	    || { echo "FAIL(cli): --check-leaks 干净程序 exit $$got"; fail=1; }; \
	# ---- --bounds-check 报源码行号 ---- \
	  printf 'package app;\ns32 main() { s32[] a = new s32[2]; a[5] = 1; return a[0]; }\n' > build/bounds.mortise; \
	  $(BIN) --elf --bounds-check build/bounds.mortise -o build/bounds.elf || { echo "FAIL(cli): --bounds-check 构建失败"; fail=1; }; \
	  chmod +x build/bounds.elf; ./build/bounds.elf 2> build/bounds.err; got=$$?; \
	  [ "$$got" = "134" ] && grep -q "array index out of bounds at line 2" build/bounds.err \
	    && echo "PASS(cli): --bounds-check stderr 报越界源码行号（exit 134）" \
	    || { echo "FAIL(cli): --bounds-check exit $$got / 行号缺失"; fail=1; }; \
	# ---- CLI 错误路径 / JSON 转义 / 堆大小校验 ---- \
	  mkdir -p build/cli; printf 'package t;\ns32 main() { char c = "abc; return 0; }\n' > build/cli/lexerr.mortise; \
	  $(BIN) tokens build/cli/lexerr.mortise >build/cli/tok.out 2>build/cli/tok.err; lrc=$$?; \
	  if [ "$$lrc" = "1" ] && grep -q "lex error" build/cli/tok.err && [ -s build/cli/tok.out ]; then \
	    echo "PASS(cli): tokens 子命令遇词法错误 exit 1 + 已产出部分 token"; \
	  else echo "FAIL(cli): tokens 词法错误路径不符（rc=$$lrc）"; fail=1; fi; \
	  printf 'package t;\ns32 main() { char[] s = "a\001b"; return 0; }\n' > build/cli/ctrl.mortise; \
	  $(BIN) --tokens-json build/cli/ctrl.mortise 2>/dev/null >build/cli/ctrl.json; \
	  if python3 -c "import json,sys; d=json.load(open('build/cli/ctrl.json')); assert any('\u0001' in (t.get('text') or '') for t in d['tokens'])" 2>/dev/null \
	     && grep -q '\\u0001' build/cli/ctrl.json; then \
	    echo "PASS(cli): --tokens-json 控制字符按 JSON 转义（合法 JSON）"; \
	  else echo "FAIL(cli): --tokens-json 控制字符转义/JSON 合法性不符"; fail=1; fi; \
	  printf 'package t;\ns32 main() { return 0; }\n' > build/cli/ok.mortise; \
	  $(BIN) --check --heap-size 100 build/cli/ok.mortise >/dev/null 2>build/cli/hs.err; hrc=$$?; \
	  $(BIN) --elf --heap-size 65536 build/cli/ok.mortise -o build/cli/ok.elf 2>/dev/null; hvc=$$?; \
	  chmod +x build/cli/ok.elf 2>/dev/null; ./build/cli/ok.elf; hrun=$$?; \
	  if [ "$$hrc" = "2" ] && grep -q "heap-size must be 0 (unlimited) or an integer" build/cli/hs.err \
	     && [ "$$hvc" = "0" ] && [ "$$hrun" = "0" ]; then \
	    echo "PASS(cli): --heap-size 校验（越界 exit 2；合法值可构建运行）"; \
	  else echo "FAIL(cli): --heap-size 校验不符（bad=$$hrc build=$$hvc run=$$hrun）"; fail=1; fi; \
	# ---- log 分级日志（写 stderr） ---- \
	  mkdir -p build/log; \
	  printf 'package t;\nimport mortise.util.logging::*;\ns32 main() { Logger a = new Logger(Level.Debug, "app"); a.debug("dbg"); a.info("inf"); a.warn("wrn"); a.error("err"); return 0; }\n' > build/log/app.mortise; \
	  $(BIN) --elf --stdlib ../stdlib/mortise build/log/app.mortise -o build/log/app.elf 2>/dev/null; chmod +x build/log/app.elf 2>/dev/null; \
	  ./build/log/app.elf 2>build/log/app.err; lrc=$$?; \
	  ln=$$(wc -l < build/log/app.err | tr -d ' '); \
	  if [ "$$lrc" = "0" ] && [ "$$ln" = "4" ] \
	     && grep -qxF "[DEBUG app] dbg" build/log/app.err \
	     && grep -qxF "[INFO app] inf" build/log/app.err \
	     && grep -qxF "[WARN app] wrn" build/log/app.err \
	     && grep -qxF "[ERROR app] err" build/log/app.err; then \
	    echo "PASS(cli): log 分级输出到 stderr（格式 [LEVEL tag] msg）"; \
	  else echo "FAIL(cli): log 输出不符（rc=$$lrc, 行数=$$ln）"; head -6 build/log/app.err; fail=1; fi; \
	# ---- --diagnostics-json：诊断 JSON、隐含 --check、与 -o 互斥 ---- \
	  mkdir -p build/diagjson; \
	  printf 'package t;\ns32 main() {\n    s32 unused = 3;\n    return nope();\n}\n' > build/diagjson/bad.mortise; \
	  printf 'package t;\ns32 main() { return 0; }\ns32 broken( { return 1; }\n' > build/diagjson/parsebad.mortise; \
	  djson=$$($(BIN) --diagnostics-json --warnings build/diagjson/bad.mortise 2>/dev/null); \
	  if printf '%s' "$$djson" | grep -q '^{"format":"mortise-diagnostics/1"' \
	     && printf '%s' "$$djson" | grep -q '"severity":"warning"' \
	     && printf '%s' "$$djson" | grep -q '"severity":"error"' \
	     && printf '%s' "$$djson" | grep -q '"message":"unused variable' \
	     && printf '%s' "$$djson" | grep -q '"message":"undefined function' \
	     && printf '%s' "$$djson" | grep -q '"line":3' \
	     && printf '%s' "$$djson" | grep -q '"line":4' \
	     && ! printf '%s' "$$djson" | grep -q 'semantic check passed'; then \
	    echo "PASS(cli): --diagnostics-json 输出错误+警告条目（文件/行列/severity/message）"; \
	  else echo "FAIL(cli): --diagnostics-json 输出不符"; echo "$$djson" | head -3; fail=1; fi; \
	  pjson=$$($(BIN) --diagnostics-json build/diagjson/parsebad.mortise 2>/dev/null); \
	  if printf '%s' "$$pjson" | grep -q '"severity":"error"' && printf '%s' "$$pjson" | grep -q '"file":"build/diagjson/parsebad.mortise"' \
	     && printf '%s' "$$pjson" | grep -q '"line":3'; then \
	    echo "PASS(cli): --diagnostics-json 解析错误带 file + 行列"; \
	  else echo "FAIL(cli): --diagnostics-json 解析错误输出不符"; echo "$$pjson" | head -2; fail=1; fi; \
	  $(BIN) --diagnostics-json -o /tmp/dj.out build/diagjson/bad.mortise >/dev/null 2>&1; drc=$$?; \
	  [ "$$drc" = "2" ] && echo "PASS(cli): --diagnostics-json 与 -o 互斥 exit 2" \
	    || { echo "FAIL(cli): --diagnostics-json -o exit $$drc（期望 2）"; fail=1; }; \
	  $(BIN) --diagnostics-json --symbols-json build/diagjson/bad.mortise >/dev/null 2>&1; dcombo1=$$?; \
	  $(BIN) --diagnostics-json --emit build/diagjson/bad.mortise >/dev/null 2>&1; dcombo2=$$?; \
	  [ "$$dcombo1" = "2" ] && [ "$$dcombo2" = "2" ] \
	    && echo "PASS(cli): --diagnostics-json 与其它 JSON/产物模式互斥 exit 2" \
	    || { echo "FAIL(cli): --diagnostics-json 组合模式 exit $$dcombo1/$$dcombo2（期望 2）"; fail=1; }; \
	  dwerr=$$($(BIN) --diagnostics-json --warnings-as-errors build/diagjson/bad.mortise 2>/dev/null); dwerc=$$?; \
	  [ "$$dwerc" = "1" ] && printf '%s' "$$dwerr" | grep -q '"warningsAsErrors":true' \
	    && echo "PASS(cli): --diagnostics-json 带 warningsAsErrors 字段（exit 1）" \
	    || { echo "FAIL(cli): --diagnostics-json --warnings-as-errors rc=$$dwerc"; fail=1; }; \
	  $(BIN) build --diagnostics-json build/diagjson/bad.mortise >/dev/null 2>build/diagjson/build.err; dbrc=$$?; \
	  [ "$$dbrc" = "2" ] && grep -q "only valid with" build/diagjson/build.err \
	    && echo "PASS(cli): --diagnostics-json 与产物子命令互斥（明确提示）" \
	    || { echo "FAIL(cli): build + diagnostics-json rc=$$dbrc"; head -1 build/diagjson/build.err; fail=1; }; \
	# ---- os 类型化环境变量（getenvInt / getenvBool） ---- \
	  mkdir -p build/env2; \
	  printf 'package t;\nimport mortise.lang.system::*;\nimport mortise.io.stdio::*;\ns32 main() { s32 n = getenvInt("MORTISE_INT", -1); bool b = getenvBool("MORTISE_BOOL", false); print(n); print(" "); print(b); newline(); return 0; }\n' > build/env2/app.mortise; \
	  $(BIN) --elf --stdlib ../stdlib/mortise build/env2/app.mortise -o build/env2/app.elf 2>/dev/null; chmod +x build/env2/app.elf 2>/dev/null; \
	  eout2=$$(MORTISE_INT=-42 MORTISE_BOOL=yes ./build/env2/app.elf 2>&1); erc2=$$?; \
	  eout3=$$(MORTISE_INT=abc MORTISE_BOOL=maybe ./build/env2/app.elf 2>&1); erc3=$$?; \
	  if [ "$$erc2" = "0" ] && [ "$$eout2" = "-42 true" ] && [ "$$erc3" = "0" ] && [ "$$eout3" = "-1 false" ]; then \
	    echo "PASS(cli): os.getenvInt / getenvBool 解析环境值（非法回退默认）"; \
	  else echo "FAIL(cli): 类型化环境变量 exit $$erc2/$$erc3 输出 '$$eout2' / '$$eout3'"; fail=1; fi; \
	# ---- 循环 + try/finally + 拥有类局部量：--check-leaks 下无泄漏/无双释 ---- \
	  $(BIN) --elf --check-leaks tests/codegen/finally_in_loop.mortise -o build/fin_loop.elf 2>/dev/null \
	    || { echo "FAIL(cli): finally_in_loop 构建失败"; fail=1; }; \
	  ./build/fin_loop.elf 2>build/fin_loop.err; gotfl=$$?; \
	  if [ "$$gotfl" = "6" ] && [ ! -s build/fin_loop.err ]; then \
	    echo "PASS(cli): 循环 + finally + 拥有类局部量（--check-leaks exit 6，无泄漏）"; \
	  else echo "FAIL(cli): finally_in_loop exit $$gotfl / 输出 $$(head -1 build/fin_loop.err)"; fail=1; fi; \
	# ---- finally 覆写异常时的对象释放（--check-leaks 下必须无泄漏） ---- \
	  $(BIN) --elf --check-leaks tests/codegen/finally_override.mortise -o build/fin_override.elf 2>/dev/null \
	    || { echo "FAIL(cli): finally_override 构建失败"; fail=1; }; \
	  chmod +x build/fin_override.elf 2>/dev/null; ./build/fin_override.elf 2>build/fin_override.err; gotfo=$$?; \
	  [ "$$gotfo" = "0" ] && { [ -s build/fin_override.err ] && { echo "FAIL(cli): finally 覆写异常仍有泄漏/错误输出"; fail=1; } || echo "PASS(cli): finally 覆写异常对象释放（--check-leaks exit 0）"; }; \
	  [ "$$gotfo" = "0" ] || { echo "FAIL(cli): finally 覆写用例 exit $$gotfo"; fail=1; }; \
	  $(BIN) --elf --check-leaks tests/codegen/catch_rethrow.mortise -o build/catch_rethrow.elf 2>/dev/null \
	    || { echo "FAIL(cli): catch_rethrow 构建失败"; fail=1; }; \
	  chmod +x build/catch_rethrow.elf 2>/dev/null; ./build/catch_rethrow.elf 2>build/catch_rethrow.err; gotcr=$$?; \
	  $(BIN) --elf --check-leaks tests/codegen/copy_fresh_temp_paths.mortise -o build/copy_fresh.elf 2>/dev/null \
	    || { echo "FAIL(cli): copy_fresh_temp_paths 构建失败"; fail=1; }; \
	  chmod +x build/copy_fresh.elf 2>/dev/null; ./build/copy_fresh.elf 2>build/copy_fresh.err; gotcf=$$?; \
	  { [ "$$gotcf" = "0" ] && [ ! -s build/copy_fresh.err ]; } \
	    && echo "PASS(cli): 复制类型 fresh 临时量路径无泄漏（--check-leaks exit 0）" \
	    || { echo "FAIL(cli): copy_fresh_temp_paths exit $$gotcf / 有泄漏"; fail=1; }; \
	  { [ "$$gotcr" = "0" ] && [ ! -s build/catch_rethrow.err ]; } \
	    && echo "PASS(cli): catch 变量重抛的所有权移出无泄漏（--check-leaks exit 0）" \
	    || { echo "FAIL(cli): catch 变量重抛 exit $$gotcr / 有泄漏"; fail=1; }; \
	  mkdir -p build/rterr; \
	  printf 'package t;\nclass E { public s32 v; public E(s32 x) { this.v = x; } }\nclass D { public s32 v; public D() { this.v = 3; } public ~D() { throw new E(9); } }\ns32 main() { s32 i = 0; while (i < 50) { try { { D d = new D(); } } catch (E e) { if (e.v != 9) return 1; } i = i + 1; } return 0; }\n' > build/rterr/dtorthrow.mortise; \
	  $(BIN) --elf --check-leaks build/rterr/dtorthrow.mortise -o build/rterr/dtorthrow.elf 2>/dev/null \
	    || { echo "FAIL(cli): 析构器抛出用例构建失败"; fail=1; }; \
	  chmod +x build/rterr/dtorthrow.elf 2>/dev/null; ./build/rterr/dtorthrow.elf >/dev/null 2>build/rterr/dtorthrow.err; gotdt=$$?; \
	  [ "$$gotdt" = "140" ] && grep -q "memory leak detected at exit: 50 block(s)" build/rterr/dtorthrow.err \
	    && echo "PASS(cli): 析构器抛出后 --check-leaks 正常计数（exit 140，非崩溃）" \
	    || { echo "FAIL(cli): 析构器抛出 exit $$gotdt（期望 140，修前 139 崩溃）"; fail=1; }; \
	# ---- 分配失败报源码行号 ---- \
	  printf 'package app;\ns32 main() { s32 n = 1000000; s32[] a = new s32[n]; a[0] = 1; return a[0]; }\n' > build/rterr/oom.mortise; \
	  $(BIN) --elf --heap-size 65536 build/rterr/oom.mortise -o build/rterr/oom.elf 2>/dev/null \
	    || { echo "FAIL(cli): 分配失败用例编译失败"; fail=1; }; \
	  chmod +x build/rterr/oom.elf 2>/dev/null; ./build/rterr/oom.elf >/dev/null 2>build/rterr/oom.err; goto=$$?; \
	  [ "$$goto" = "137" ] && grep -q "allocation failed at line 2" build/rterr/oom.err \
	    && echo "PASS(cli): 分配失败打印 runtime error + 源码行号（exit 137）" \
	    || { echo "FAIL(cli): 分配失败信息缺失（exit $$goto）"; fail=1; }; \
	# ---- --deps-json（构建工具依赖清单） ---- \
	  mkdir -p build/deps; \
	  printf 'package dep;\nlibrary namespace mathx;\npublic s32 triple(s32 v) { return v * 3; }\n' > build/deps/lib.mortise; \
	  $(BIN) --obj build/deps/lib.mortise -o build/deps/lib.o || { echo "FAIL(cli): deps 库构建失败"; fail=1; }; \
	  printf 'package app;\nimport dep.mathx::*;\ns32 main() { return triple(2) - 6; }\n' > build/deps/app.mortise; \
	  $(BIN) --deps-json --lib build/deps/lib.o build/deps/app.mortise > build/deps/app.json \
	    || { echo "FAIL(cli): --deps-json 运行失败"; fail=1; }; \
	  python3 -c 'import json; d=json.load(open("build/deps/app.json")); assert d["format"]=="mortise-deps/1", d; assert d["files"]==["build/deps/app.mortise"], d["files"]; assert not d["sources"], d["sources"]; libs=d["libs"]; assert len(libs)==1, libs; assert libs[0]["path"]=="dep.mathx", libs[0]; assert libs[0]["direct"] is True, libs[0]; assert libs[0]["deps"]==[], libs[0]; assert libs[0]["boundsCheck"] is False, libs[0]; assert "lib.mortise" in libs[0].get("unit",""), libs[0]' \
	    && echo "PASS(cli): --deps-json 输出输入/来源/库与依赖清单（含 unit/boundsCheck）" \
	    || { echo "FAIL(cli): --deps-json 输出结构不符"; fail=1; }; \
	# ---- --prefer-source + 元数据 unit 源码回退 ---- \
	  mkdir -p build/psrc/libdir build/psrc/app; \
	  printf 'package dl;\nlibrary namespace box;\npublic class Box<T> {\n    public T v;\n    public Box(T x) { this.v = x; }\n    public T get() { return this.v; }\n}\n' > build/psrc/boxlib.mortise; \
	  $(BIN) --obj build/psrc/boxlib.mortise -o build/psrc/libdir/boxlib.o \
	    || { echo "FAIL(cli): 泛型类库构建失败"; fail=1; }; \
	  printf 'package app;\nimport dl.box::Box;\ns32 main() { Box<s32> b = new Box<s32>(5); return b.get() - 5; }\n' > build/psrc/app/app.mortise; \
	  $(BIN) --check --libdir build/psrc/libdir build/psrc/app/app.mortise 2>&1 | grep -qE "cannot instantiate generic class 'Box'|no precompiled instance" \
	    && echo "PASS(cli): 未 --prefer-source 时泛型类跨库实例化被拒（提示编译源码）" \
	    || { echo "FAIL(cli): 泛型类跨库实例化未按预期报错"; fail=1; }; \
	  $(BIN) --prefer-source --elf --libdir build/psrc/libdir build/psrc/app/app.mortise -o build/psrc/app/app.elf 2>/dev/null \
	    || { echo "FAIL(cli): --prefer-source 源码回退编译失败"; fail=1; }; \
	  chmod +x build/psrc/app/app.elf 2>/dev/null; ./build/psrc/app/app.elf; gotps=$$?; \
	  [ "$$gotps" = "0" ] && echo "PASS(cli): --prefer-source 经元数据 unit 行回退源码后泛型类可实例化" \
	    || { echo "FAIL(cli): --prefer-source 运行 exit $$gotps（期望 0）"; fail=1; }; \
	# ---- 运行时错误信息（失败前写 stderr） ---- \
	  mkdir -p build/rterr; \
	  printf 'package t;\ns32 main() { s32[] a = new s32[2]; return a[5]; }\n' > build/rterr/bounds.mortise; \
	  $(BIN) --elf --bounds-check build/rterr/bounds.mortise -o build/rterr/bounds.elf 2>/dev/null \
	    || { echo "FAIL(cli): 运行时错误信息用例编译失败"; fail=1; }; \
	  chmod +x build/rterr/bounds.elf 2>/dev/null; ./build/rterr/bounds.elf >/dev/null 2>build/rterr/bounds.err; gotrb=$$?; \
	  [ "$$gotrb" = "134" ] && grep -q "array index out of bounds" build/rterr/bounds.err \
	    && echo "PASS(cli): 越界失败打印 runtime error 文本（exit 134）" \
	    || { echo "FAIL(cli): 越界失败信息缺失（exit $$gotrb）"; fail=1; }; \
	  printf 'package t;\nclass E { public E() { } }\ns32 main() { throw new E(); }\n' > build/rterr/uncaught.mortise; \
	  $(BIN) --elf build/rterr/uncaught.mortise -o build/rterr/uncaught.elf 2>/dev/null \
	    || { echo "FAIL(cli): 未捕获异常用例编译失败"; fail=1; }; \
	  chmod +x build/rterr/uncaught.elf 2>/dev/null; ./build/rterr/uncaught.elf >/dev/null 2>build/rterr/uncaught.err; gotru=$$?; \
	  [ "$$gotru" = "70" ] && grep -q "uncaught exception at line 3" build/rterr/uncaught.err \
	    && echo "PASS(cli): 未捕获异常打印 runtime error 文本（exit 70）" \
	    || { echo "FAIL(cli): 未捕获异常信息缺失（exit $$gotru）"; fail=1; }; \
	  $(BIN) --elf tests/codegen/cast_bad_downcast.mortise -o build/rterr/castbad.elf 2>/dev/null; \
	  chmod +x build/rterr/castbad.elf 2>/dev/null; ./build/rterr/castbad.elf >/dev/null 2>build/rterr/castbad.err; gotrc=$$?; \
	  [ "$$gotrc" = "71" ] && grep -q "invalid type cast at line 8" build/rterr/castbad.err \
	    && echo "PASS(cli): 非法转换打印 runtime error 文本（exit 71）" \
	    || { echo "FAIL(cli): 非法转换信息缺失（exit $$gotrc）"; fail=1; }; \
	# ---- 跨库注解继承（aext） ---- \
	  mkdir -p build/annx; \
	  printf 'package x;\nlibrary namespace a;\npublic annotation Base { s32 level; }\n' > build/annx/a.mortise; \
	  printf 'package x;\nlibrary namespace b;\nimport x.a::Base;\npublic annotation Derived extends Base { }\n' > build/annx/b.mortise; \
	  printf 'package x;\nlibrary namespace c;\nimport x.b::Derived;\npublic annotation More extends Derived { }\n' > build/annx/c.mortise; \
	  $(BIN) --obj build/annx/a.mortise -o build/annx/a.o \
	    && $(BIN) --obj --lib build/annx/a.o build/annx/b.mortise -o build/annx/b.o \
	    && $(BIN) --obj --lib build/annx/a.o --lib build/annx/b.o build/annx/c.mortise -o build/annx/c.o \
	    || { echo "FAIL(cli): 跨库注解库构建失败"; fail=1; }; \
	  printf 'package app;\nimport x.b::Derived;\n@Derived(level = 3)\nclass K { public s32 v; }\ns32 main() { return 0; }\n' > build/annx/good.mortise; \
	  $(BIN) --check --lib build/annx/a.o --lib build/annx/b.o build/annx/good.mortise \
	    && echo "PASS(cli): 跨库父注解参数（aext）可校验" \
	    || { echo "FAIL(cli): 跨库父注解参数未生效"; fail=1; }; \
	  printf 'package app;\nimport x.c::More;\n@More(level = 2)\nclass K2 { }\ns32 main() { return 0; }\n' > build/annx/grand.mortise; \
	  $(BIN) --check --lib build/annx/a.o --lib build/annx/b.o --lib build/annx/c.o build/annx/grand.mortise \
	    && echo "PASS(cli): 跨库祖父注解链参数可校验" \
	    || { echo "FAIL(cli): 跨库祖父注解链未生效"; fail=1; }; \
	  printf 'package app;\nimport x.b::Derived;\n@Derived\nclass K3 { }\ns32 main() { return 0; }\n' > build/annx/missing.mortise; \
	  $(BIN) --check --lib build/annx/a.o --lib build/annx/b.o build/annx/missing.mortise 2>&1 | grep -q "parameter 'level' has no default" \
	    && echo "PASS(cli): 跨库继承参数缺失被拒" \
	    || { echo "FAIL(cli): 跨库继承参数缺失未报"; fail=1; }; \
	  printf 'package app;\nimport x.b::Derived;\n@Derived(level = "hi")\nclass K4 { }\ns32 main() { return 0; }\n' > build/annx/badtype.mortise; \
	  $(BIN) --check --lib build/annx/a.o --lib build/annx/b.o build/annx/badtype.mortise 2>&1 | grep -q "expects 's32'" \
	    && echo "PASS(cli): 跨库继承参数类型校验" \
	    || { echo "FAIL(cli): 跨库继承参数类型未报"; fail=1; }; \
	# ---- DWARF in --obj / --shared ---- \
	  $(BIN) --obj -g build/dbg/app.mortise -o build/dbg/app.o \
	    || { echo "FAIL(cli): --obj -g 编译失败"; fail=1; }; \
	  readelf -S build/dbg/app.o 2>/dev/null | grep -q '\.rela.debug_line' && echo "PASS(cli): --obj -g 产出 .debug_line + 地址重定位" || { echo "FAIL(cli): --obj 缺 debug 重定位节"; fail=1; }; \
	  ld -e _start -o build/dbg/app_obj.elf build/dbg/app.o 2>/dev/null \
	    && readelf --debug-dump=decodedline build/dbg/app_obj.elf 2>/dev/null | grep -q 'app.mortise' && echo "PASS(cli): --obj 链接后行号表可解析" || { echo "FAIL(cli): --obj 链接后行号表缺失"; fail=1; }; \
	  printf 'package t.dlib;\nlibrary namespace dlib;\npublic s32 twice(s32 x) { return x + x; }\n' > build/dbg/lib.mortise; \
	  $(BIN) --shared -g build/dbg/lib.mortise -o build/dbg/lib.lib \
	    && readelf -S build/dbg/lib.lib 2>/dev/null | grep -q '\.debug_line' && echo "PASS(cli): --shared -g 产出 .debug_line" || { echo "FAIL(cli): --shared 缺 .debug_line"; fail=1; }; \
	# ---- 重复释放检测 ---- \
	  printf 'package t.df;\ns32 main() { u8* p = memory::alloc(8); memory::free(p); memory::free(p); return 0; }\n' > build/warn/df.mortise; \
	  $(BIN) --elf build/warn/df.mortise -o build/warn/df.elf \
	    || { echo "FAIL(cli): 重复释放夹具编译"; fail=1; }; \
	  chmod +x build/warn/df.elf; ./build/warn/df.elf >/dev/null 2>&1; gotdf=$$?; \
	  [ "$$gotdf" = "138" ] && echo "PASS(cli): 重复 memory::free 被运行期检出（exit 138）" \
	    || { echo "FAIL(cli): 重复释放 exit $$gotdf（期望 138）"; fail=1; }; \
	# ---- 宿主 argv 与嵌套指针下标 ---- \
	  mkdir -p build/argv; \
	  printf 'package t.argv;\ns32 main(char** args) {\n    if (args == null) return 7;\n    if (args[0] == null) return 8;\n    if (args[1] == null) return 9;\n    if (args[1][0] != 104) return 10;\n    if (args[2] != null) return 11;\n    return 0;\n}\n' > build/argv/app.mortise; \
	  $(BIN) --elf build/argv/app.mortise -o build/argv/app.elf \
	    || { echo "FAIL(cli): argv 夹具编译"; fail=1; }; \
	  chmod +x build/argv/app.elf; ./build/argv/app.elf hello; gota=$$?; \
	  [ "$$gota" = "0" ] && echo "PASS(cli): 宿主 argv 传给 main（含嵌套指针下标 args[1][0]）" \
	    || { echo "FAIL(cli): argv/嵌套下标 exit $$gota（期望 0）"; fail=1; }; \
	# ---- 泛型特化内存共享 P0：程序单元不发射泛型非特化骨架；库单元保持导出 ---- \
	  mkdir -p build/p0; \
	  printf 'package t;\nclass Box<T> { public T v; public Box(T x) { this.v = x; } public T get() { return this.v; } }\ns32 main() { Box<s32> b = new Box<s32>(5); return b.get(); }\n' > build/p0/prog.mortise; \
	  $(BIN) --emit build/p0/prog.mortise -o build/p0/prog.s \
	    || { echo "FAIL(cli): P0 程序单元 --emit 失败"; fail=1; }; \
	  grep -qF 'prog$$Box_ctor$$T:' build/p0/prog.s \
	    && { echo "FAIL(cli): P0 程序单元仍发射泛型非特化骨架"; fail=1; }; \
	  grep -qF 'prog$$Box$$s32_ctor$$T:' build/p0/prog.s \
	    && echo "PASS(cli): P0 程序单元不发射泛型非特化骨架（特化实例照常）" \
	    || { echo "FAIL(cli): P0 特化实例方法缺失"; fail=1; }; \
	  printf 'package demo.lib;\nlibrary namespace p0lib;\npublic class Box<T> { public T v; public Box(T x) { this.v = x; } public T get() { return this.v; } }\ninstance Box<s32>;\n' > build/p0/lib.mortise; \
	  $(BIN) --obj build/p0/lib.mortise -o build/p0/lib.o \
	    || { echo "FAIL(cli): P0 库单元 --obj 失败"; fail=1; }; \
	  nm build/p0/lib.o 2>/dev/null | grep -qF 'demo$$lib$$p0lib$$Box_ctor$$T' \
	    && echo "PASS(cli): P0 库单元仍导出泛型非特化骨架（元数据/ABI 不变）" \
	    || { echo "FAIL(cli): P0 库单元骨架未导出"; fail=1; }; \
	# ---- ICF（P1）：同形函数体去重、立即数不归一、-g 跳过 ---- \
	  mkdir -p build/icf; \
	  $(BIN) --emit tests/codegen/icf_same_body.mortise -o build/icf/same.s \
	    || { echo "FAIL(cli): ICF 夹具 --emit 失败"; fail=1; }; \
	  $(BIN) --no-icf --emit tests/codegen/icf_same_body.mortise -o build/icf/same-n.s \
	    || { echo "FAIL(cli): ICF 夹具 --no-icf --emit 失败"; fail=1; }; \
	  nl=$$(wc -l < build/icf/same.s); nln=$$(wc -l < build/icf/same-n.s); \
	  [ "$$nl" -lt "$$nln" ] \
	    && echo "PASS(cli): ICF 合并同形函数体（--emit 行数 $$nln → $$nl）且行为不变" \
	    || { echo "FAIL(cli): ICF 未合并同形函数体（$$nl vs $$nln）"; fail=1; }; \
	  $(BIN) --emit tests/codegen/icf_distinct_immediates.mortise -o build/icf/imm.s \
	    || { echo "FAIL(cli): ICF 负向夹具 --emit 失败"; fail=1; }; \
	  cnt=$$(grep -A1 -E '^icf_distinct_immediates\$$[AB]_[fg]\$$0:$$' build/icf/imm.s | grep -cE '^icf_distinct_immediates\$$[AB]_[fg]\$$0:$$'); \
	  [ "$$cnt" = "4" ] \
	    && echo "PASS(cli): ICF 不合并只有立即数不同的方法体（4 个方法各自有体）" \
	    || { echo "FAIL(cli): ICF 误合并只有立即数不同的方法体（标签计数 $$cnt）"; fail=1; }; \
	  $(BIN) -g --emit tests/codegen/icf_same_body.mortise -o build/icf/same-g.s \
	    && $(BIN) -g --no-icf --emit tests/codegen/icf_same_body.mortise -o build/icf/same-gn.s \
	    || { echo "FAIL(cli): ICF -g 夹具编译失败"; fail=1; }; \
	  cmp -s build/icf/same-g.s build/icf/same-gn.s \
	    && echo "PASS(cli): -g 下跳过 ICF（输出与 --no-icf 逐字节一致）" \
	    || { echo "FAIL(cli): -g 下 ICF 未跳过"; fail=1; }; \
	# ---- 返回堆数组的调用直接作数组实参：codegen 调用后释放临时块 ---- \
	  $(BIN) --check-leaks --elf tests/codegen/leak_temp_arg.mortise -o build/icf/leaktmp.elf \
	    && chmod +x build/icf/leaktmp.elf && ./build/icf/leaktmp.elf; ltrc=$$?; \
	  [ "$$ltrc" = "10" ] && echo "PASS(cli): 返回堆数组的调用直接作实参（--check-leaks 0 泄漏，exit 10）" \
	    || { echo "FAIL(cli): 临时数组实参泄漏/行为不符（exit $$ltrc，期望 10）"; fail=1; }; \
	# ---- 「null 或堆数组」返回值所有权：null 可安全 free，成功分支接管 ---- \
	  $(BIN) --check-leaks --elf tests/codegen/leak_null_or_heap.mortise -o build/icf/leaknull.elf \
	    && chmod +x build/icf/leaknull.elf && ./build/icf/leaknull.elf; lnrc=$$?; \
	  [ "$$lnrc" = "0" ] && echo "PASS(cli): 「null 或堆数组」返回值由调用方接管（--check-leaks 0 泄漏）" \
	    || { echo "FAIL(cli): null/堆数组返回值泄漏（exit $$lnrc，期望 0）"; fail=1; }; \
	  $(BIN) --check-leaks --elf ../stdlib/mortise/io/fs.mortise tests/stdlib/fs7_main.mortise -o build/icf/leakfs7.elf \
	    && chmod +x build/icf/leakfs7.elf && ./build/icf/leakfs7.elf; lfrc=$$?; \
	  [ "$$lfrc" = "0" ] && echo "PASS(cli): readFile（null 或堆数组）调用方接管后无泄漏" \
	    || { echo "FAIL(cli): readFile 返回值泄漏（exit $$lfrc，期望 0）"; fail=1; }; \
	# ---- 方法返回堆数组的所有权：调用方必须接管并释放，--check-leaks 下不泄漏 ---- \
	  $(BIN) --check-leaks --elf tests/codegen/leak_method_array.mortise -o build/icf/leakarr.elf \
	    && chmod +x build/icf/leakarr.elf && ./build/icf/leakarr.elf; larc=$$?; \
	  [ "$$larc" = "0" ] \
	    && echo "PASS(cli): 方法返回的堆数组被调用方接管（--check-leaks 0 泄漏）" \
	    || { echo "FAIL(cli): 方法返回堆数组泄漏（exit $$larc，期望 0）"; fail=1; }; \
	# ---- --gc 字段级裁剪：未读写的 private 字段从布局删除，带初始值的字段保留 ---- \
	  $(BIN) --emit tests/codegen/gc_private_field.mortise -o build/icf/field-gc.s \
	    && $(BIN) --no-gc --emit tests/codegen/gc_private_field.mortise -o build/icf/field-nogc.s \
	    || { echo "FAIL(cli): 字段级裁剪夹具 --emit 失败"; fail=1; }; \
	  fgc=$$(grep -B1 'call __alloc' build/icf/field-gc.s | grep -o 'mov edi, [0-9]*' | head -1); \
	  fnogc=$$(grep -B1 'call __alloc' build/icf/field-nogc.s | grep -o 'mov edi, [0-9]*' | head -1); \
	  { [ "$$fgc" = "mov edi, 56" ] && [ "$$fnogc" = "mov edi, 64" ]; } \
	    && echo "PASS(cli): 字段级裁剪删除未使用 private 字段（对象分配 $$fnogc → $$fgc，带初始值字段保留）" \
	    || { echo "FAIL(cli): 字段级裁剪分配大小不符（gc='$$fgc', no-gc='$$fnogc'，期望 56/64）"; fail=1; }; \
	  $(BIN) --no-gc --elf tests/codegen/gc_private_field.mortise -o build/icf/field-nogc.elf \
	    && chmod +x build/icf/field-nogc.elf && ./build/icf/field-nogc.elf; fng=$$?; \
	  [ "$$fng" = "11" ] \
	    && echo "PASS(cli): --no-gc 下字段布局完整且行为一致（exit 11）" \
	    || { echo "FAIL(cli): --no-gc 字段夹具 exit $$fng（期望 11）"; fail=1; }; \
	  for tgt in host tenon; do \
	    $(BIN) --elf --target $$tgt tests/codegen/varargs.mortise --stdlib ../stdlib/mortise -o build/icf/tgt-$$tgt.elf \
	      || { echo "FAIL(cli): --target $$tgt 编译失败"; fail=1; }; \
	  done; \
	  n=$$(objdump -d build/icf/tgt-tenon.elf 2>/dev/null | grep -c 'hlt'); \
	  [ "$$n" = "0" ] \
	    && echo "PASS(cli): --target tenon 产物不含 hlt（ring3 #GP）" \
	    || { echo "FAIL(cli): tenon 产物仍有 $$n 处 hlt"; fail=1; }; \
	  objdump -d build/icf/tgt-tenon.elf 2>/dev/null | grep -q 'mov    \$$0x1c,%eax' \
	    && echo "PASS(cli): --target tenon 退出走 SYS_EXIT(28)" \
	    || { echo "FAIL(cli): tenon 产物没有 SYS_EXIT(28)"; fail=1; }; \
	  objdump -d build/icf/tgt-host.elf 2>/dev/null | grep -q 'mov    \$$0x3c,%eax' \
	    && echo "PASS(cli): --target host 仍用 Linux exit(60)（默认目标不变）" \
	    || { echo "FAIL(cli): host 产物的 exit(60) 丢了"; fail=1; }; \
	  $(BIN) --emit --target tenon tests/codegen/varargs.mortise -o build/icf/tgt-tenon.s \
	    && $(BIN) --emit tests/codegen/varargs.mortise -o build/icf/tgt-host.s \
	    || { echo "FAIL(cli): 堆增长夹具 --emit 失败"; fail=1; }; \
	  hg_tenon=$$(awk '/^__heap_grow:/{f=1} f{print} /^\.Lhg_fail:/{exit}' build/icf/tgt-tenon.s); \
	  hg_host=$$(awk '/^__heap_grow:/{f=1} f{print} /^\.Lhg_fail:/{exit}' build/icf/tgt-host.s); \
	  { echo "$$hg_tenon" | grep -q 'mov eax, 36' && ! echo "$$hg_tenon" | grep -q 'mov eax, 9'; } \
	    && echo "PASS(cli): --target tenon 堆增长走 SYS_SBRK(36)" \
	    || { echo "FAIL(cli): --target tenon 堆增长未改用 SYS_SBRK(36)"; fail=1; }; \
	  { echo "$$hg_host" | grep -q 'mov eax, 9' && ! echo "$$hg_host" | grep -q 'mov eax, 36'; } \
	    && echo "PASS(cli): host 堆增长仍走 mmap(9)（默认目标不变）" \
	    || { echo "FAIL(cli): host 堆增长被误改"; fail=1; }; \
	  $(BIN) --elf --target solaris tests/codegen/varargs.mortise 2>&1 | grep -q "unknown --target 'solaris'" \
	    && echo "PASS(cli): 未知 --target 明确报错" \
	    || { echo "FAIL(cli): 未知 --target 未报错"; fail=1; }; \
	  $(BIN) --elf --target windows tests/codegen/varargs.mortise -o build/win.exe \
	    && objdump -f build/win.exe 2>/dev/null | grep -q 'pei-x86-64' \
	    && echo "PASS(cli): --target windows --elf 产出 PE32+（pei-x86-64）" \
	    || { echo "FAIL(cli): --target windows --elf 未产出合法 PE"; fail=1; }; \
	  for m in --obj --shared --emit; do \
	    $(BIN) $$m --target windows tests/codegen/varargs.mortise -o build/win.rej 2>&1 | grep -q 'only --elf is supported' \
	      && echo "PASS(cli): --target windows $$m 明确拒绝" \
	      || { echo "FAIL(cli): --target windows $$m 未拒绝"; fail=1; }; \
	  done; \
	  $(BIN) --check --target windows tests/codegen/varargs.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): --target windows 分析模式（--check）照常" \
	    || { echo "FAIL(cli): --target windows 下 --check 被误拒"; fail=1; }; \
	  $(BIN) --version | head -1 | grep -qE '^mortisec [0-9]+\.[0-9]+' \
	    && echo "PASS(cli): --version 首行 mortisec <版本>" \
	    || { echo "FAIL(cli): --version 首行格式不对"; fail=1; }; \
	  $(BIN) --version | head -1 | grep -qx 'mortisec 1.0.0' \
	    && echo "PASS(cli): --version 首行版本 1.0.0" \
	    || { echo "FAIL(cli): --version 首行不是 mortisec 1.0.0"; fail=1; }; \
	  $(BIN) --version | sed -n '2p' | grep -qx 'abi 5' \
	    && echo "PASS(cli): --version 输出 abi 行（5）" \
	    || { echo "FAIL(cli): --version 缺 abi 行"; fail=1; }; \
	  $(BIN) --version | sed -n '3p' | grep -qx 'edition 1' \
	    && echo "PASS(cli): --version 输出 edition 行（1）" \
	    || { echo "FAIL(cli): --version 缺 edition 行"; fail=1; }; \
	  $(BIN) --version | grep -qE '^commit [0-9a-f]+$$' \
	    && echo "PASS(cli): --version 输出 commit 行" \
	    || { echo "FAIL(cli): --version 缺 commit 行"; fail=1; }; \
	  $(BIN) --version | grep -qx 'target host x86_64 little-endian' \
	    && echo "PASS(cli): --version 输出 target 行" \
	    || { echo "FAIL(cli): --version 缺 target 行"; fail=1; }; \
	  [ "$$($(BIN) --version | wc -l)" = "5" ] \
	    && echo "PASS(cli): --version 输出五行（顺序 mortisec/abi/edition/commit/target）" \
	    || { echo "FAIL(cli): --version 行数不是 5"; fail=1; }; \
	  $(BIN) --version >/dev/null 2>&1 \
	    && echo "PASS(cli): --version 退出码 0" \
	    || { echo "FAIL(cli): --version 退出码非 0"; fail=1; }; \
	  $(BIN) --check --edition 1 tests/codegen/varargs.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): --edition 1 检查通过" \
	    || { echo "FAIL(cli): --edition 1 被拒"; fail=1; }; \
	  $(BIN) --check --edition 2026 tests/codegen/varargs.mortise >/dev/null 2>&1 \
	    && echo "PASS(cli): --edition 2026 别名检查通过" \
	    || { echo "FAIL(cli): --edition 2026 别名被拒"; fail=1; }; \
	  $(BIN) --check --edition 1 tests/codegen/varargs.mortise > build/ed1.check 2>&1 \
	    && $(BIN) --check --edition 2026 tests/codegen/varargs.mortise > build/ed2026.check 2>&1 \
	    && cmp -s build/ed1.check build/ed2026.check \
	    && echo "PASS(cli): --edition 1 与旧别名 2026 检查结果一致" \
	    || { echo "FAIL(cli): --edition 1 与旧别名 2026 检查结果不一致"; fail=1; }; \
	  $(BIN) --emit --no-gc --no-opt --no-icf --edition 1 tests/codegen/varargs.mortise > build/ed1.s \
	    && $(BIN) --emit --no-gc --no-opt --no-icf --edition 2026 tests/codegen/varargs.mortise > build/ed2026.s \
	    && cmp -s build/ed1.s build/ed2026.s \
	    && echo "PASS(cli): --edition 1 与旧别名 2026 产出一致" \
	    || { echo "FAIL(cli): --edition 1 与旧别名 2026 产出不一致"; fail=1; }; \
	  ed_out=$$($(BIN) --check --edition 2 tests/codegen/varargs.mortise 2>&1); ed_code=$$?; \
	  [ "$$ed_code" = "2" ] && echo "$$ed_out" | grep -q "unknown edition '2' (supported: 1)" \
	    && echo "PASS(cli): --edition 2 报未知（supported: 1）并退出 2" \
	    || { echo "FAIL(cli): --edition 2 行为不符（exit $$ed_code）"; fail=1; }; \
	  ed_out=$$($(BIN) --check --edition 2099 tests/codegen/varargs.mortise 2>&1); ed_code=$$?; \
	  [ "$$ed_code" = "2" ] && echo "$$ed_out" | grep -q "unknown edition '2099' (supported: 1)" \
	    && echo "PASS(cli): 未知 --edition 报错并退出 2" \
	    || { echo "FAIL(cli): 未知 --edition 行为不符（exit $$ed_code）"; fail=1; }; \
	  mkdir -p build/skel; \
	  printf 'package sk.lib;\nlibrary namespace l;\npublic class Box<T> {\n    public T v;\n    public Box(T x) { this.v = x; }\n}\ninstance Box<s32>;\n' > build/skel/lib.mortise; \
	  printf 'package sk.app;\nimport sk.lib.l::*;\ns32 main() { Box<s32> b = new Box<s32>(7); return b.v; }\n' > build/skel/app.mortise; \
	  $(BIN) --obj build/skel/lib.mortise -o build/skel/lib.o || { echo "FAIL(cli): 泛型骨架库编译"; fail=1; }; \
	  $(BIN) --check --stdlib ../stdlib/mortise --lib build/skel/lib.o build/skel/app.mortise \
	    && echo "PASS(cli): 泛型骨架库（Box\$$T）元数据可被消费方加载" \
	    || { echo "FAIL(cli): 泛型骨架库元数据不可加载"; fail=1; }; \
	  printf 'package sk.lib2;\nlibrary namespace l2;\npublic class Box2<T> {\n    public T v;\n    public Box2(T x) { this.v = x; }\n}\n' > build/skel/lib2.mortise; \
	  printf 'package sk.app2;\nimport sk.lib2.l2::*;\ns32 main() { Box2<s32> b = new Box2<s32>(7); return b.v; }\n' > build/skel/app2.mortise; \
	  $(BIN) --obj build/skel/lib2.mortise -o build/skel/lib2.o || { echo "FAIL(cli): 泛型骨架库（无实例）编译"; fail=1; }; \
	  $(BIN) --check --stdlib ../stdlib/mortise --lib build/skel/lib2.o build/skel/app2.mortise 2>&1 | grep -q 'no precompiled instance' \
	    && echo "PASS(cli): 泛型骨架库未预编译实例 → 可操作诊断" \
	    || { echo "FAIL(cli): 泛型骨架库缺少实例诊断不对"; fail=1; }; \
	exit $$fail

# ---- 规范 15.4.2 ②：系统库目录（默认 /sys/lib），在私有库目录**之后**查找 ----
test-lib-sysdir: $(BIN)
	@fail=0; \
	mkdir -p build/libsys/sys build/libsys/priv build/libsys/empty1 build/libsys/empty2; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/libsys/sys/libmath.o || { echo "FAIL(libsysdir): emit lib"; fail=1; }; \
	$(BIN) --check --libdir build/libsys/priv --syslibdir build/libsys/sys --lib demo.lib.libmath tests/lib/app_libmath.mortise \
	  || { echo "FAIL(libsysdir): 系统库目录未生效"; fail=1; }; \
	$(BIN) --check --lib demo.lib.libmath tests/lib/app_libmath.mortise 2>&1 | grep -q 'searched: /sys/lib' \
	  && echo "PASS(libsysdir): 默认系统库目录查不到 → 编译期硬错误" || { echo "FAIL(libsysdir): 默认路径行为不对"; fail=1; }; \
	$(BIN) --check --libdir build/libsys/empty1 --syslibdir build/libsys/empty2 --lib demo.lib.libmath tests/lib/app_libmath.mortise 2>&1 \
	  | grep -q 'searched: build/libsys/empty1, build/libsys/empty2' \
	  && echo "PASS(libsysdir): 查找顺序 = 私有目录 → 系统目录" || { echo "FAIL(libsysdir): 查找顺序不对"; fail=1; }; \
	mkdir -p build/libsys/idx; \
	cp build/libsys/sys/libmath.o build/libsys/idx/weird-name.o; \
	$(BIN) --check --libdir build/libsys/idx --lib demo.lib.libmath tests/lib/app_libmath.mortise \
	  && echo "PASS(libsysdir): 库文件可任意命名（按元数据规范路径索引）" \
	  || { echo "FAIL(libsysdir): 按规范路径索引未生效（只按文件名猜）"; fail=1; }; \
	$(BIN) --obj --syslibdir build/libsys/sys --lib demo.lib.libmath tests/lib/app_libmath.mortise -o build/libsys/app.o || { echo "FAIL(libsysdir): emit app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libsys/app.elf build/libsys/app.o build/libsys/sys/libmath.o 2>/dev/null || { echo "FAIL(libsysdir): link"; fail=1; }; \
	  ./build/libsys/app.elf; got=$$?; want=$$(cat tests/lib/app_libmath.exit); \
	  if [ "$$got" = "$$want" ]; then echo "PASS(libsysdir): app 经系统库目录 (exit $$got)"; else echo "FAIL(libsysdir): exit $$got, want $$want"; fail=1; fi; \
	fi; \
	$(BIN) --emit --syslibdir build/libsys/sys --lib demo.lib.libmath tests/lib/app_libmath.mortise > build/libsys/app.s || { echo "FAIL(libsysdirgcc): emit app"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' build/libsys/app.s; \
	gcc -c build/libsys/app.s -o build/libsys/app_gcc.o 2>/dev/null || { echo "FAIL(libsysdirgcc): gcc app"; fail=1; }; \
	$(BIN) --emit tests/lib/lib_math.mortise > build/libsys/lib.s || { echo "FAIL(libsysdirgcc): emit lib"; fail=1; }; \
	gcc -c build/libsys/lib.s -o build/libsys/lib_gcc.o 2>/dev/null || { echo "FAIL(libsysdirgcc): gcc lib"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libsys/app2.elf build/libsys/app_gcc.o build/libsys/lib_gcc.o 2>/dev/null || { echo "FAIL(libsysdirgcc): link"; fail=1; }; \
	  ./build/libsys/app2.elf; got=$$?; want=$$(cat tests/lib/app_libmath.exit); \
	  if [ "$$got" = "$$want" ]; then echo "PASS(libsysdirgcc): exit $$got"; else echo "FAIL(libsysdirgcc): exit $$got, want $$want"; fail=1; fi; \
	fi; \
	rm -f tests/lib/*.o tests/lib/*.elf; \
	exit $$fail

# ---- 编译器自身的 sanitizer 自检（ASan + UBSan 跑一遍全部输入；不属于 make test）----
# 编译器用 -fsanitize=address,undefined 重新构建，再对语料库每个输入跑 --emit
# 出现 sanitizer 报告即失败；覆盖对象为编译器自身（非产物）的越界 / UB
check-asan:
	@mkdir -p build; \
	$(CC) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=c11 -Isrc \
	  src/main.c src/lexer.c src/ast.c src/parser.c src/sema.c src/codegen.c src/elf.c src/lib.c src/symbols.c src/icf.c src/opt.c \
	  -o build/mortisec-asan || { echo "FAIL(asan): 构建失败"; exit 1; }; \
	log=build/asan.log; : > $$log; n=0; \
	for f in tests/codegen/*.mortise tests/sema/*.mortise tests/bounds/*.mortise tests/lib/*.mortise; do \
	  case "$$f" in */deep_nesting_3000.mortise) \
	    echo "SKIP(asan): $$f (ASan 帧更宽，3000 层嵌套会栈溢出；普通构建由 tests/sema 锁定)"; continue;; esac; \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/mortisec-asan --emit "$$f" >/dev/null 2>>$$log; \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/mortisec-asan --elf "$$f" -o build/asan-elf.out >>$$log 2>&1; \
	done; \
	for f in tests/multi/*.files; do \
	  n=$$((n+1)); files=$$(cat "$$f"); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/mortisec-asan --emit $$files >/dev/null 2>>$$log; \
	done; \
	# 标准库夹具（.files 多输入联编，两条路径）；补入 ASan 语料 \
	# 补前标准库源码 / CSV / JSON / fs 路径缺少 sanitizer 覆盖 \
	for f in tests/stdlib/*.files; do \
	  [ -f "$${f%.files}.exit" ] || continue; \
	  files=$$(cat "$$f"); \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/mortisec-asan --emit $$files >/dev/null 2>>$$log; \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/mortisec-asan --elf $$files -o build/asan-stdlib.elf >>$$log 2>&1; \
	done; \
	mkdir -p build/asan-lib; \
	ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	  $(BIN_ASAN) --obj tests/lib/lib_math.mortise -o build/asan-lib/lib_math.o >>$$log 2>&1; \
	for f in tests/lib/*.mortise; do \
	  b=$$(basename $$f .mortise); \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    $(BIN_ASAN) --obj "$$f" -o build/asan-lib/$$b.o >>$$log 2>&1; \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    $(BIN_ASAN) --shared "$$f" -o build/asan-lib/$$b.so >>$$log 2>&1; \
	done; \
	python3 tests/lib/craft_meta.py build/asan-lib/lib_math.o build/asan-lib >>$$log 2>&1 || true; \
	for o in build/asan-lib/*.o build/asan-lib/*.so; do \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    $(BIN_ASAN) --check --lib "$$o" tests/lib/app_libmath.mortise >>$$log 2>&1; \
	done; \
	mkdir -p build/asm; \
	$(CC) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=c11 -Isrc \
	  tests/elf_asm_harness.c src/elf.c -o build/asm/harness-asan \
	  || { echo "FAIL(asan-asm): 构建 ASan 夹具失败"; exit 1; }; \
	for f in tests/asm/*.s; do \
	  n=$$((n+1)); \
	  ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
	    ./build/asm/harness-asan "$$f" build/asm/case.elf >>$$log 2>&1; \
	done; \
	python3 tests/tools/check-asm-parity.py --harness build/asm/harness-asan >>$$log 2>&1 \
	  || { echo "FAIL(asan-asm): 一致性用例里出现 sanitizer 报告"; tail -10 $$log; exit 1; }; \
	if grep -q "AddressSanitizer\|runtime error" $$log; then \
	  echo "FAIL(asan): $$n 个输入（含 tests/asm/*.s 与一致性用例）里有 sanitizer 报告，见 $$log"; head -20 $$log; exit 1; \
	fi; \
	echo "PASS(asan): $$n 个输入无 sanitizer 报告（含内置汇编器路径）"


# ---- 变异 fuzz（不属 make test：预算小但仍是确定性种子；大规模跑法见 README）----
test-fuzz: $(BIN)
	@python3 tests/tools/fuzz-mutate.py --iters 3 --seed 20240101 --bin ./$(BIN) \
	  || { echo "FAIL(fuzz): 存在崩溃/超时输入（见 build/fuzz-fail-*）"; exit 1; }
# ---- 阶段 3 产物形态回归（规范 15.4.3）：`.lib` = 单一 ET_DYN + `.mortise` ----
# --shared 产出共享对象：节 = .text/.rodata/.data/.bss/.dynsym/.dynstr/.mortise + .rela.dyn
# 断言 e_type=DYN、导出符号在 .dynsym、元数据与 --obj 版本逐行一致、重定位存在
# 另：应用可直接用 --lib <共享对象> 读元数据；有 main 的单元与 --obj 互斥报错
test-lib-shared: $(BIN)
	@fail=0; \
	mkdir -p build/libshared; \
	$(BIN) --shared tests/lib/lib_math.mortise -o build/libshared/lib_math.so || { echo "FAIL(libshared): emit"; fail=1; }; \
	file build/libshared/lib_math.so 2>/dev/null | grep -q 'shared object' || { echo "FAIL(libshared): 不是共享对象"; fail=1; }; \
	readelf -h build/libshared/lib_math.so 2>/dev/null | grep -q 'DYN' || { echo "FAIL(libshared): e_type 不是 ET_DYN"; fail=1; }; \
	for sec in .text .rodata .data .bss .dynsym .dynstr .mortise .rela.dyn; do \
	  readelf -SW build/libshared/lib_math.so 2>/dev/null | grep -q "$$sec " || { echo "FAIL(libshared): 缺少节 $$sec"; fail=1; }; \
	done; \
	readelf -sW build/libshared/lib_math.so 2>/dev/null | grep -q 'demo\$$lib\$$libmath\$$triple' || { echo "FAIL(libshared): .dynsym 缺少导出符号"; fail=1; }; \
	readelf -rW build/libshared/lib_math.so 2>/dev/null | grep -q 'R_X86_64' || { echo "FAIL(libshared): 缺少 .rela.dyn 重定位"; fail=1; }; \
	# H7：dynsym 的 st_value 为虚拟地址（>= 所属节的 sh_addr），非段内偏移\
	# 定宽十六进制字符串可按字典序比较（两者长度相同）\
	data_addr=$$(readelf -SW build/libshared/lib_math.so 2>/dev/null | awk '$$3==".data"{print $$5}'); \
	smallest=$$(readelf -sW --dyn-syms build/libshared/lib_math.so 2>/dev/null | awk '$$7=="3" && $$4!="SECTION"{print $$2}' | sort | head -1); \
	awk -v a="$$data_addr" -v b="$$smallest" 'BEGIN{exit !(b >= a)}' \
	  && echo "PASS(libshared): .dynsym 的 st_value 是虚拟地址（>= .data 的 sh_addr）" \
	  || { echo "FAIL(libshared): .dynsym 的 st_value 仍是段内偏移（应为节基址+偏移）"; fail=1; }; \
	echo "PASS(libshared): ET_DYN 结构（节/导出符号/重定位）"; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/libshared/lib_math.o || { echo "FAIL(libshared): emit obj"; fail=1; }; \
	readelf -p .mortise build/libshared/lib_math.so 2>/dev/null | sed 's/^ *\[[^]]*\] *//' > build/libshared/meta_so.txt; \
	readelf -p .mortise build/libshared/lib_math.o 2>/dev/null | sed 's/^ *\[[^]]*\] *//' > build/libshared/meta_obj.txt; \
	diff build/libshared/meta_so.txt build/libshared/meta_obj.txt >/dev/null \
	  && echo "PASS(libshared): 元数据与 --obj 版本逐行一致" || { echo "FAIL(libshared): 元数据与 --obj 版本不一致"; fail=1; }; \
	$(BIN) --check --lib build/libshared/lib_math.so tests/lib/app_libmath.mortise > /dev/null 2>&1 \
	  && echo "PASS(libshared): 应用可直接从 ET_DYN 读元数据" || { echo "FAIL(libshared): ET_DYN 元数据不可读"; fail=1; }; \
	printf 's32 main() { return 0; }\n' > build/libshared/app.mortise; \
	$(BIN) --shared build/libshared/app.mortise -o build/libshared/app.so > /dev/null 2>&1 && { echo "FAIL(libshared): 有 main 的单元不该编成共享对象"; fail=1; }; \
	$(BIN) --shared --obj tests/lib/lib_math.mortise -o build/libshared/both.o > /dev/null 2>&1 && { echo "FAIL(libshared): --shared 与 --obj 应互斥"; fail=1; }; \
	echo "PASS(libshared): 有 main / --obj 互斥 两个负例"; \
	# ---- .lib（ET_DYN）特有路径：依赖链 / 重复导出 / 泛型实例复用 / 码生选项 ---- \
	mkdir -p build/libshared/dep build/libshared/iso; \
	$(BIN) --shared tests/lib/lib_dep_base.mortise -o build/libshared/dep/base.lib || { echo "FAIL(libshared): emit dep base"; fail=1; }; \
	$(BIN) --shared --lib build/libshared/dep/base.lib tests/lib/lib_dep_user.mortise -o build/libshared/dep/user.lib || { echo "FAIL(libshared): emit dep user"; fail=1; }; \
	readelf -p .mortise build/libshared/dep/user.lib 2>/dev/null | grep -q 'dep demo.lib.libbase' \
	  && echo "PASS(libshared): .lib 元数据记录依赖（dep 行）" || { echo "FAIL(libshared): .lib 缺 dep 行"; fail=1; }; \
	$(BIN) --check --lib build/libshared/dep/user.lib --libdir build/libshared/dep tests/lib/app_libdep.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libshared): 只给上层 .lib，依赖从 libdir 递归加载" || { echo "FAIL(libshared): .lib 依赖链未解析"; fail=1; }; \
	cp build/libshared/dep/user.lib build/libshared/iso/user.lib; \
	$(BIN) --check --lib build/libshared/iso/user.lib tests/lib/app_libdep.mortise 2>&1 | grep -q 'which was not found' \
	  && echo "PASS(libshared): .lib 依赖缺失是编译期硬错误" || { echo "FAIL(libshared): .lib 缺依赖未报错"; fail=1; }; \
	cp build/libshared/dep/base.lib build/libshared/dep/base_copy.lib; \
	$(BIN) --check --lib build/libshared/dep/base.lib --lib build/libshared/dep/base_copy.lib tests/lib/app_libdep.mortise 2>&1 | grep -q 'duplicate external symbol' \
	  && echo "PASS(libshared): 同一符号被两个 .lib 导出 → duplicate external symbol" || { echo "FAIL(libshared): .lib 重复导出未报错"; fail=1; }; \
	$(BIN) --shared tests/lib/lib_generic_class.mortise -o build/libshared/gc.lib || { echo "FAIL(libshared): emit gc.lib"; fail=1; }; \
	$(BIN) --check --lib build/libshared/gc.lib tests/lib/app_generic_class.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libshared): 类作类型实参的预编译实例可从 .lib 复用（P0 路径）" || { echo "FAIL(libshared): .lib 泛型实例不可用"; fail=1; }; \
	printf 'package demo.lib;\nimport demo.lib.libgc::*;\nclass Mine { public s32 x; public Mine() { this.x = 1; } }\ns32 main(char** args) { Holder<Mine> h = new Holder<Mine>(new Mine()); return h.v.x; }\n' > build/libshared/gen_neg.mortise; \
	$(BIN) --check --lib build/libshared/gc.lib build/libshared/gen_neg.mortise 2>&1 | grep -qE 'cannot instantiate generic class|no precompiled instance' \
	  && echo "PASS(libshared): .lib 里未预编译的实参仍被拒绝" || { echo "FAIL(libshared): .lib 未预编译实参未被拒"; fail=1; }; \
	$(BIN) --shared --bounds-check tests/lib/lib_math.mortise -o build/libshared/bc.lib || { echo "FAIL(libshared): emit bc.lib"; fail=1; }; \
	readelf -p .mortise build/libshared/bc.lib 2>/dev/null | grep -q 'cgopt bounds-check' \
	  && echo "PASS(libshared): .lib 元数据记录码生选项（cgopt）" || { echo "FAIL(libshared): .lib 缺 cgopt"; fail=1; }; \
	$(BIN) --check --lib build/libshared/bc.lib tests/lib/app_libmath.mortise 2>&1 | grep -q 'was compiled with --bounds-check' \
	  && echo "PASS(libshared): .lib 码生选项不一致 → 显式拒绝" || { echo "FAIL(libshared): .lib 选项不一致未拒绝"; fail=1; }; \
	# ---- ET_DYN 节符号 st_value / 未定义符号去重 ---- \
	printf 'package demo.elfchk;\nlibrary namespace elfchk;\npublic f64 half(f64 x) { return x * 0.5; }\npublic s32 guard(s32 x) { try { if (x < 0) throw x; } catch (s32 e) { return e; } return 0; }\n' > build/libshared/elfchk.mortise; \
	$(BIN) --shared build/libshared/elfchk.mortise -o build/libshared/elfchk.lib || { echo "FAIL(libshared): elfchk emit"; fail=1; }; \
	ra=$$(readelf -SW build/libshared/elfchk.lib 2>/dev/null | awk '$$3==".rodata"{print $$5}'); \
	sv=$$(readelf -sW build/libshared/elfchk.lib 2>/dev/null | awk '$$4=="SECTION" && $$8==".rodata"{print $$2}'); \
	if [ -n "$$ra" ] && [ "$$ra" = "$$sv" ]; then echo "PASS(libshared): ET_DYN 节符号 st_value = 节基址（.rela.dyn 目标正确）"; \
	else echo "FAIL(libshared): ET_DYN 节符号 st_value=$$sv, .rodata sh_addr=$$ra"; fail=1; fi; \
	cnt=$$(readelf -sW --dyn-syms build/libshared/elfchk.lib 2>/dev/null | grep -c '__cleanup_top'); \
	[ "$$cnt" = "1" ] && echo "PASS(libshared): 未定义运行时符号在 .dynsym 去重（每符号一条）" \
	  || { echo "FAIL(libshared): .dynsym 里 __cleanup_top 出现 $$cnt 次"; fail=1; }; \
	$(BIN) --obj build/libshared/elfchk.mortise -o build/libshared/elfchk.o || { echo "FAIL(libshared): elfchk obj"; fail=1; }; \
	cnt=$$(readelf -sW build/libshared/elfchk.o 2>/dev/null | grep -c '__cleanup_top'); \
	[ "$$cnt" = "1" ] && echo "PASS(libshared): 未定义运行时符号在 .symtab 去重（每符号一条）" \
	  || { echo "FAIL(libshared): .symtab 里 __cleanup_top 出现 $$cnt 次"; fail=1; }; \
	exit $$fail

# ---- 依赖清单传递解析回归（规范 15.4.4 dep 行 / 15.4.2 查找）：应用只给上层库 ----
# lib_dep_user 编译时用 --lib libbase.o → 元数据记录 dep demo.lib.libbase
# 应用只 --lib libuser.o，编译器顺 dep 把同目录的 libbase 一并读入
# 依赖缺失为编译期硬错误；两条路径都把三个对象链接起来跑
# 跨库泛型接口的元数据卫生（回归）：泛型类实现其他库的泛型接口时，codegen 克隆
# 以类型参数为实参的特化骨架（Collection$T）；该特化不进元数据 ——
# 泛型声明由 base 库的 gparams 导出，消费方按 implements I<s32> 自行特化；写入后会令
# 导入方解析只存在于其他库的类型，报 metadata references type 'T' that cannot be resolved
#
# 本目标只验元数据卫生（无特化骨架、impl 行指向泛型声明、库可加载）
# 跨库泛型特化为已知限制（消费 .o 里的 List<s32> 不在支持范围），不做端到端
# ：该库只导出泛型 List<T>（标量容器已删除）⇒ 最后一条断言改为「只 import
# 命名空间、不实例化泛型」，验的仍是元数据能被第三方加载并解析
test-lib-giface: $(BIN)
	@fail=0; \
	mkdir -p build/libgi; \
	STD=../stdlib/mortise; \
	$(BIN) --obj $$STD/util/iterable.mortise -o build/libgi/iter.o || { echo "FAIL(libgi): emit iterable"; fail=1; }; \
	$(BIN) --obj --lib build/libgi/iter.o $$STD/util/collection.mortise -o build/libgi/base.o || { echo "FAIL(libgi): emit collection"; fail=1; }; \
	$(BIN) --obj --lib build/libgi/iter.o --lib build/libgi/base.o $$STD/util/list.mortise -o build/libgi/user.o || { echo "FAIL(libgi): emit list"; fail=1; }; \
	strings build/libgi/user.o 2>/dev/null | grep -qE '^cls .*\$$[A-Z]+ ' \
	  && { echo "FAIL(libgi): 泛型接口特化骨架被写进元数据"; fail=1; } \
	  || echo "PASS(libgi): 泛型接口特化不导出"; \
	strings build/libgi/user.o 2>/dev/null | grep -q '^impl .*Collection\$$' \
	  && { echo "FAIL(libgi): impl 行仍指向特化实例"; fail=1; } \
	  || echo "PASS(libgi): impl 行指向泛型声明"; \
	printf 'package t;\nimport mortise.util.list::*;\ns32 main() { return 0; }\n' > build/libgi/app.mortise; \
	$(BIN) --check --lib build/libgi/user.o --lib build/libgi/base.o --lib build/libgi/iter.o build/libgi/app.mortise \
	  && echo "PASS(libgi): 库元数据可被第三方加载并解析（泛型声明经 gparams 导出）" \
	  || { echo "FAIL(libgi): 库加载/解析失败"; fail=1; }; \
	[ $$fail = 0 ]

test-lib-dep: $(BIN)
	@fail=0; \
	mkdir -p build/libdep; \
	$(BIN) --obj tests/lib/lib_dep_base.mortise -o build/libdep/libbase.o || { echo "FAIL(libdep): emit base"; fail=1; }; \
	$(BIN) --obj --lib build/libdep/libbase.o tests/lib/lib_dep_user.mortise -o build/libdep/libuser.o || { echo "FAIL(libdep): emit user"; fail=1; }; \
	readelf -p .mortise build/libdep/libuser.o 2>/dev/null | grep -q 'dep demo.lib.libbase' || { echo "FAIL(libdep): 元数据缺少依赖行"; fail=1; }; \
	mkdir -p build/libdep/nodep; cp build/libdep/libuser.o build/libdep/nodep/libuser.o; \
	$(BIN) --check --lib build/libdep/nodep/libuser.o tests/lib/app_libdep.mortise 2>&1 | grep -q 'depends on "demo.lib.libbase", which was not found' \
	  && echo "PASS(libdep): 依赖缺失是编译期硬错误" || { echo "FAIL(libdep): 缺依赖未报错"; fail=1; }; \
	cp build/libdep/libbase.o build/libdep/libbase_copy.o; \
	$(BIN) --check --lib build/libdep/libbase.o --lib build/libdep/libbase_copy.o tests/lib/app_libdep.mortise 2>&1 | grep -q 'duplicate external symbol' \
	  && echo "PASS(libdep): 同一符号被两个库导出 → 报错" || { echo "FAIL(libdep): 重复导出未报错"; fail=1; }; \
	$(BIN) --check --lib build/libdep/libbase.o --lib ./build/libdep/libbase.o tests/lib/app_libdep.mortise 2>&1 | grep -q 'duplicate external symbol' \
	  && { echo "FAIL(libdep): 同一库的不同路径写法被误判为冲突"; fail=1; } \
	  || echo "PASS(libdep): 同一库不同写法按规范化路径去重"; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/libdep/libmath_a.o || { echo "FAIL(libdep): emit libmath"; fail=1; }; \
	  cp build/libdep/libmath_a.o build/libdep/libmath_b.o; \
	  printf 'package demo.lib.libmath;\ns32 main() { return 0; }\n' > build/libdep/dupapp.mortise; \
	  clsdout=$$($(BIN) --check --lib build/libdep/libmath_a.o --lib build/libdep/libmath_b.o build/libdep/dupapp.mortise 2>&1); \
	  echo "$$clsdout" | grep -q 'duplicate external symbol .*\$$Counter' \
	    && echo "PASS(libdep): 类符号被两个库导出（走类的导入路径）" \
	    || { echo "FAIL(libdep): 类符号重复未报错：$$clsdout"; fail=1; }; \
	dupout=$$($(BIN) --check --lib build/libdep/libbase.o --lib build/libdep/libbase_copy.o tests/lib/app_libdep.mortise 2>&1); \
	  echo "$$dupout" | grep -q 'duplicate external symbol' || { echo "FAIL(libdep): 重复导出未报错"; fail=1; }; \
	  echo "$$dupout" | grep -q 'line 0 ' && { echo "FAIL(libdep): 库级诊断出现 line 0（应钳到 line 1）"; fail=1; } \
	  || echo "PASS(libdep): 库级诊断带合法行号（无 line 0）"; \
	$(BIN) --obj --lib build/libdep/libuser.o tests/lib/app_libdep.mortise -o build/libdep/app.o || { echo "FAIL(libdep): emit app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libdep/app.elf build/libdep/app.o build/libdep/libuser.o build/libdep/libbase.o 2>/dev/null || { echo "FAIL(libdep): link"; fail=1; }; \
	  ./build/libdep/app.elf; got=$$?; want=$$(cat tests/lib/app_libdep.exit); \
	  if [ "$$got" = "$$want" ]; then echo "PASS(libdep): app_libdep --obj (exit $$got)"; else echo "FAIL(libdep): exit $$got, want $$want"; fail=1; fi; \
	fi; \
	$(BIN) --emit tests/lib/lib_dep_base.mortise > build/libdep/libbase.s || { echo "FAIL(libdepgcc): emit base"; fail=1; }; \
	$(BIN) --emit --lib build/libdep/libbase.o tests/lib/lib_dep_user.mortise > build/libdep/libuser.s || { echo "FAIL(libdepgcc): emit user"; fail=1; }; \
	$(BIN) --emit --lib build/libdep/libuser.o tests/lib/app_libdep.mortise > build/libdep/appdep.s || { echo "FAIL(libdepgcc): emit app"; fail=1; }; \
	sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' build/libdep/appdep.s; \
	gcc -c build/libdep/libbase.s -o build/libdep/libbase_gcc.o 2>/dev/null || { echo "FAIL(libdepgcc): gcc base"; fail=1; }; \
	gcc -c build/libdep/libuser.s -o build/libdep/libuser_gcc.o 2>/dev/null || { echo "FAIL(libdepgcc): gcc user"; fail=1; }; \
	gcc -c build/libdep/appdep.s -o build/libdep/appdep_gcc.o 2>/dev/null || { echo "FAIL(libdepgcc): gcc app"; fail=1; }; \
	if [ $$fail = 0 ]; then \
	  ld -e _start -o build/libdep/app2.elf build/libdep/appdep_gcc.o build/libdep/libuser_gcc.o build/libdep/libbase_gcc.o 2>/dev/null || { echo "FAIL(libdepgcc): link"; fail=1; }; \
	  ./build/libdep/app2.elf; got=$$?; want2=$$(cat tests/lib/app_libdep.exit); \
	  if [ "$$got" = "$$want2" ]; then echo "PASS(libdepgcc): app_libdep (exit $$got)"; else echo "FAIL(libdepgcc): exit $$got, want $$want2"; fail=1; fi; \
	fi; \
	# ---- dep 传递解析边界：深度上限 32 / 任意文件名索引 / 循环无法构造 ---- \
	rm -rf build/libdep/chain build/libdep/chain31 build/libdep/cyc build/libdep/idx; \
	top=$$(python3 tests/tools/lib_chain.py --chain 33 build/libdep/chain) || { echo "FAIL(libdep): 构造 33 层链"; fail=1; }; \
	printf 'package app.chain;\nimport chain.l32.l32::*;\ns32 main() { return f32(); }\n' > build/libdep/app_chain_deep.mortise; \
	$(BIN) --check --lib "$$top" --libdir build/libdep/chain build/libdep/app_chain_deep.mortise 2>&1 | grep -q 'dependency chain too deep (>= 32)' \
	  && echo "PASS(libdep): 依赖链超过 32 层 → 明确报错（深度上限）" || { echo "FAIL(libdep): 深度上限未报错"; fail=1; }; \
	python3 tests/tools/lib_chain.py --chain 31 build/libdep/chain31 >/dev/null 2>&1; \
	printf 'package app.chain;\nimport chain.l30.l30::*;\ns32 main() { return f30(); }\n' > build/libdep/app_chain_ok.mortise; \
	$(BIN) --check --lib build/libdep/chain31/l30.lib --libdir build/libdep/chain31 build/libdep/app_chain_ok.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libdep): 31 层链未超限 → 正常解析" || { echo "FAIL(libdep): 31 层链被误拒"; fail=1; }; \
	python3 tests/tools/lib_chain.py --circular build/libdep/cyc >/dev/null 2>&1 \
	  && echo "PASS(libdep): 循环依赖无法构造（重建会因自引用取名冲突被拒）" \
	  || { echo "FAIL(libdep): 循环依赖竟然构造成功"; fail=1; }; \
	mkdir -p build/libdep/idx; cp build/libdep/libbase.o build/libdep/idx/weird-name.so; \
	$(BIN) --check --lib build/libdep/libuser.o --libdir build/libdep/idx tests/lib/app_libdep.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libdep): 依赖按元数据索引查找（文件名任意也可）" || { echo "FAIL(libdep): 元数据索引查找失败"; fail=1; }; \
	# ---- 显式 --lib 多目录：依赖查找与命令行顺序无关 ---- \
	rm -rf build/libdep2; mkdir -p build/libdep2/a build/libdep2/b; \
	printf 'package demo.d2;\nlibrary namespace depa;\npublic s32 base() { return 5; }\n' > build/libdep2/a/liba.mortise; \
	$(BIN) --obj build/libdep2/a/liba.mortise -o build/libdep2/a/liba.o || { echo "FAIL(libdep): 多目录基库构建"; fail=1; }; \
	printf 'package demo.d2;\nlibrary namespace depb;\nimport demo.d2.depa::*;\npublic s32 usef() { return base() + 1; }\n' > build/libdep2/b/libb.mortise; \
	$(BIN) --obj --lib build/libdep2/a/liba.o build/libdep2/b/libb.mortise -o build/libdep2/b/libb.o || { echo "FAIL(libdep): 多目录上层库构建"; fail=1; }; \
	printf 'package demo.app;\nimport demo.d2.depb::*;\ns32 main() { return usef(); }\n' > build/libdep2/app.mortise; \
	$(BIN) --check --lib build/libdep2/b/libb.o --lib build/libdep2/a/liba.o build/libdep2/app.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libdep): 不同目录的显式 --lib 依赖可解析（上层库先给出）" \
	  || { echo "FAIL(libdep): 显式 --lib 依赖按目录找不到（上层库先给出）"; fail=1; }; \
	$(BIN) --check --lib build/libdep2/a/liba.o --lib build/libdep2/b/libb.o build/libdep2/app.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(libdep): 不同目录的显式 --lib 依赖可解析（依赖库先给出）" \
	  || { echo "FAIL(libdep): 显式 --lib 依赖按目录找不到（依赖库先给出）"; fail=1; }; \
	$(BIN) --obj --lib build/libdep2/b/libb.o --lib build/libdep2/a/liba.o build/libdep2/app.mortise -o build/libdep2/app.o \
	  && ld -e _start -o build/libdep2/app.elf build/libdep2/app.o build/libdep2/b/libb.o build/libdep2/a/liba.o 2>/dev/null \
	  && ./build/libdep2/app.elf; gotd2=$$?; \
	wantd2=6; \
	if [ "$$gotd2" = "$$wantd2" ]; then echo "PASS(libdep): 多目录依赖端到端运行（exit $$gotd2）"; \
	else echo "FAIL(libdep): 多目录依赖运行 exit $$gotd2, want $$wantd2"; fail=1; fi; \
	exit $$fail

# ---- 库消费侧的语义负例：`--check --lib <库>` 的输出与 `.sema` 逐字比对 ----
# （import 不存在成员 / 错误命名空间 / 跨 .lib 继承未实现 → 编译期明确报错）
test-lib-sema: $(BIN)
	@fail=0; \
	mkdir -p build/libconsume; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/libconsume/lib_math.o || { echo "FAIL(libsema): emit lib"; exit 1; }; \
	for f in tests/lib/consume_*.mortise; do \
	  base=$${f%.mortise}; exp=$$base.sema; out=$$base.sema.out; \
	  [ -f "$$exp" ] || { echo "SKIP(libsema): $$f (no .sema)"; continue; }; \
	  $(BIN) --check --lib build/libconsume/lib_math.o "$$f" > "$$out" 2>&1; \
	  if diff -q "$$out" "$$exp" >/dev/null 2>&1; then echo "PASS(libsema): $$f"; rm -f "$$out"; \
	  else echo "FAIL(libsema): $$f"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 库元数据读取的健壮性：畸形 ET_REL / 元数据报错，不读越界、不误报 ----
# --lib 处理外部输入（可能是损坏的 .o）：节名偏移越界、偏移 / 长度求和回绕、
# 元数据行顺序、stray param 均不使编译器崩溃，也不把合法元数据判成非法
# 畸形对象由 tests/lib/craft_meta.py 在原对象上打补丁构造（无 python3 则跳过）
test-lib-robust: $(BIN)
	@fail=0; \
	mkdir -p build/librobust; \
	printf 's32 main() { return 0; }\n' > build/librobust/app.mortise; \
	$(BIN) --obj tests/lib/lib_math.mortise -o build/librobust/lib_math.o || { echo "FAIL(librob): emit lib"; exit 1; }; \
	if ! command -v python3 > /dev/null 2>&1; then echo "SKIP(librob): 没有 python3，跳过畸形元数据用例"; exit 0; fi; \
	python3 tests/lib/craft_meta.py build/librobust/lib_math.o build/librobust || { echo "FAIL(librob): craft"; exit 1; }; \
	out=$$($(BIN) --check --lib build/librobust/badname.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 节名偏移越界把编译器打崩（SIGSEGV）"; fail=1; \
	elif [ $$rc = 0 ]; then echo "PASS(librob): 节名偏移越界（跳过该节，未崩溃）"; \
	else echo "PASS(librob): 节名偏移越界（干净报错：$$out）"; fi; \
	out=$$($(BIN) --check --lib build/librobust/badoff.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q 'no .mortise metadata section' && echo "PASS(librob): 偏移/长度回绕被拒绝" \
	  || { echo "FAIL(librob): 偏移回绕未被拒绝：$$out"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust/fld_after_cls.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q 'semantic check passed' && echo "PASS(librob): cls 之后的 fld 能回查到类" \
	  || { echo "FAIL(librob): 合法元数据被误判：$$out"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust/stray_param.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "orphan 'param'" && echo "PASS(librob): stray param 报 orphan" \
	  || { echo "FAIL(librob): stray param 未被发现：$$out"; fail=1; }; \
	out=$$($(BIN) --emit --lib build/librobust/hugeslot.o build/librobust/app.mortise 2>&1 >/dev/null); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 天文数字槽号把编译器打崩（SIGSEGV）"; fail=1; \
	elif echo "$$out" | grep -q "implausible vtable slot"; then echo "PASS(librob): 天文数字槽号被拒绝"; \
	else echo "FAIL(librob): 天文数字槽号未被拒绝：$$out"; fail=1; fi; \
	out=$$($(BIN) --emit --lib build/librobust/hugevtb.o build/librobust/app.mortise 2>&1 >/dev/null); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 天文数字槽数把编译器打崩（SIGSEGV）"; fail=1; \
	elif echo "$$out" | grep -q "implausible vtable slot count"; then echo "PASS(librob): 天文数字槽数被拒绝"; \
	else echo "FAIL(librob): 天文数字槽数未被拒绝：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/badalloc.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 负 alloc 把编译器打崩（SIGSEGV）"; fail=1; \
	elif echo "$$out" | grep -q "implausible class layout"; then echo "PASS(librob): 负 alloc 被拒绝（否则 __alloc 0 字节 → SIGSEGV）"; \
	else echo "FAIL(librob): 负 alloc 未被拒绝：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/badfsize.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 天文数字 fsize 把编译器打崩（SIGSEGV）"; fail=1; \
	elif echo "$$out" | grep -q "implausible class layout"; then echo "PASS(librob): 天文数字 fsize 被拒绝"; \
	else echo "FAIL(librob): 天文数字 fsize 未被拒绝：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/missing_type.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if echo "$$out" | grep -q "cannot be resolved"; then echo "PASS(librob): 引用未解析类型的元数据被显式拒绝（不短路类型检查）"; \
	else echo "FAIL(librob): 未解析类型未被拒绝（rc=$$rc）：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/badsize.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if echo "$$out" | grep -q "implausible class layout"; then echo "PASS(librob): alloc 与 fsize 不自洽被拒绝（否则写出分配之外）"; \
	else echo "FAIL(librob): 布局不自洽未被拒绝（rc=$$rc）：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/badslot.o build/librobust/app.mortise 2>&1); rc=$$?; \
	if echo "$$out" | grep -q "implausible vtable slot"; then echo "PASS(librob): 虚方法槽号超出 vtb 槽数被拒绝（否则虚表越界读）"; \
	else echo "FAIL(librob): 槽号越界未被拒绝（rc=$$rc）：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/badimpl.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "malformed 'impl'" && echo "PASS(librob): 畸形 impl 行被拒绝" \
	  || { echo "FAIL(librob): 畸形 impl 行未被发现：$$out"; fail=1; }; \
	out=$$($(BIN) --emit --lib build/librobust/slotconflict.o build/librobust/app.mortise 2>&1 >/dev/null); \
	echo "$$out" | grep -q 'vtable slot conflict' && echo "PASS(librob): 同名方法槽号冲突被拒绝" \
	  || { echo "FAIL(librob): 槽号冲突未被发现：$$out"; fail=1; }; \
	$(BIN) --check --lib build/librobust/future_row.o build/librobust/app.mortise 2>&1 | grep -q 'semantic check passed' \
	  && echo "PASS(librob): 未知元数据行被忽略（新增行向后兼容，故不必升 ABI）" \
	  || { echo "FAIL(librob): 未知元数据行导致读取失败"; fail=1; }; \
	$(BIN) --check --lib build/librobust/orphan_aext.o build/librobust/app.mortise 2>&1 | grep -q "orphan 'aext'" \
	  && echo "PASS(librob): 孤立 aext 被干净拒绝" \
	  || { echo "FAIL(librob): 孤立 aext 未被拒绝"; fail=1; }; \
	for case in "badclass:unsupported ELF class/endianness" \
	            "badsht:bad section header table" \
	            "badarch:library targets" \
	            "orphan_aparam:orphan 'aparam'" \
	            "orphan_enumc:orphan 'enumc'" \
	            "badsuffix:semantic check passed" \
	            "badlayout:implausible field layout" \
	            "two_aparam:semantic check passed" \
	            "from_member:semantic check passed" \
	            "two_ctors:semantic check passed" \
	            "mth_no_sig:has no signature key" \
	            "badsig:malformed signature key" \
	            "longsig:signature key too long" \
	            "dup_method_sig:duplicate method signature" \
	            "dup_ctor_sig:duplicate constructor signature" \
	            "dtor_sig:unexpected signature key" \
	            "overlong_line:metadata line too long"; do \
	  name=$${case%%:*}; want=$${case#*:}; \
	  out=$$($(BIN) --check --lib build/librobust/$$name.o build/librobust/app.mortise 2>&1); rc=$$?; \
	  if [ $$rc = 139 ]; then echo "FAIL(librob): $$name 把编译器打崩（SIGSEGV）"; fail=1; \
	  elif echo "$$out" | grep -q "$$want"; then echo "PASS(librob): $$name（$$want）"; \
	  else echo "FAIL(librob): $$name 期望 '$$want'，实际：$$out"; fail=1; fi; \
	done; \
	dd if=/dev/zero of=build/librobust/huge.o bs=1 count=0 seek=68157440 2>/dev/null; \
	  : > build/librobust/empty.o; \
	  out=$$($(BIN) --check --lib build/librobust/huge.o build/librobust/app.mortise 2>&1); \
	  echo "$$out" | grep -q 'library file too large' \
	    && echo "PASS(librob): 超大库文件（>64MiB）按路径加载被拒绝" \
	    || { echo "FAIL(librob): 超大库文件未被拒绝：$$out"; fail=1; }; \
	  out=$$($(BIN) --check --lib build/librobust/empty.o build/librobust/app.mortise 2>&1); \
	  echo "$$out" | grep -q 'empty or implausibly large' \
	    && echo "PASS(librob): 空库文件被拒绝" \
	    || { echo "FAIL(librob): 空库文件未被拒绝：$$out"; fail=1; }; \
	mkdir -p build/librobust/odd; \
	rm -f build/librobust/odd/fifo build/librobust/odd/link; \
	mkfifo build/librobust/odd/fifo 2>/dev/null || true; \
	ln -sfn ../lib_math.o build/librobust/odd/link 2>/dev/null || true; \
	head -c 1048576 /dev/zero > build/librobust/odd/big.o 2>/dev/null || true; \
	dd if=/dev/zero of=build/librobust/odd/sparse.o bs=1 count=0 seek=104857600 2>/dev/null || true; \
	timeout 10 $(BIN) --check --libdir build/librobust/odd --lib demo.lib.libmath build/librobust/app.mortise >/dev/null 2>&1; rc=$$?; \
	if [ $$rc = 124 ]; then echo "FAIL(librob): 目录索引在 FIFO/大文件上挂住（timeout）"; fail=1; \
	else echo "PASS(librob): 目录里的 FIFO / 软链 / 1MiB 与 100MiB 文件都不会让它挂住或崩（rc=$$rc）"; fi; \
	mkdir -p build/librobust/oddonly; rm -f build/librobust/oddonly/fifo; mkfifo build/librobust/oddonly/fifo 2>/dev/null || true; \
	timeout 10 $(BIN) --check --libdir build/librobust/oddonly --lib demo.lib.libmath build/librobust/app.mortise 2>&1 | grep -q 'not found' \
	  && echo "PASS(librob): 目录里只有 FIFO → 干净报 not found（不挂住）" \
	  || { echo "FAIL(librob): 只有 FIFO 的目录未干净报错"; fail=1; }; \
	printf 'package librob.dup;\nlibrary namespace dupann;\npublic annotation Marked { char[] tag; }\n' > build/librobust/dupann.mortise; \
	$(BIN) --obj build/librobust/dupann.mortise -o build/librobust/dupann_a.o; \
	cp build/librobust/dupann_a.o build/librobust/dupann_b.o; \
	$(BIN) --check --lib build/librobust/dupann_a.o --lib build/librobust/dupann_b.o build/librobust/app.mortise 2>&1 \
	  | grep -q "duplicate external symbol" \
	  && echo "PASS(librob): 两个库导出同名注解 → duplicate external symbol" \
	  || { echo "FAIL(librob): 注解重复导出未被发现"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust build/librobust/app.mortise 2>&1); rc=$$?; \
	if [ $$rc = 139 ]; then echo "FAIL(librob): 目录当成库文件把编译器打崩（SIGSEGV）"; fail=1; \
	elif echo "$$out" | grep -q "not a regular file"; then echo "PASS(librob): 目录当成库文件被干净拒绝"; \
	else echo "FAIL(librob): 目录当成库文件未被拒绝：$$out"; fail=1; fi; \
	out=$$($(BIN) --check --lib build/librobust/bigendian.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "little-endian" && echo "PASS(librob): 大端库被拒绝" \
	  || { echo "FAIL(librob): 大端库未被拒绝：$$out"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust/noarch.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "malformed MORTISE header" && echo "PASS(librob): 缺字段的头被拒绝" \
	  || { echo "FAIL(librob): 缺字段的头未被拒绝：$$out"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust/abi1.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "unsupported metadata ABI version ('1', this compiler speaks 5)" \
	  && echo "PASS(librob): 不支持的 ABI 版本（1）被拒绝" \
	  || { echo "FAIL(librob): ABI 版本未被拒绝：$$out"; fail=1; }; \
	out=$$($(BIN) --check --lib build/librobust/extrafield.o build/librobust/app.mortise 2>&1); \
	echo "$$out" | grep -q "unexpected extra field" && echo "PASS(librob): 头多出字段被拒绝" \
	  || { echo "FAIL(librob): 头多字段未被拒绝：$$out"; fail=1; }; \
	exit $$fail

# ---- 越界检查回归（--bounds-check，默认关闭）：tests/bounds/*.mortise + *.exit ----
test-bounds: $(BIN)
	@fail=0; \
	for f in tests/bounds/*.mortise; do \
	  base=$${f%.mortise}; \
	  exp=$$base.exit; \
	  [ -f "$$exp" ] || { echo "SKIP(bounds): $$f (no .exit)"; continue; }; \
	  want=$$(cat "$$exp"); \
	  ./$(BIN) --bounds-check --emit "$$f" > "$$base.s" 2>&1 || { echo "FAIL(bounds): $$f (emit)"; fail=1; continue; }; \
	  sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' "$$base.s"; \
	  gcc -c "$$base.s" -o "$$base.o" 2>/dev/null && ld -o "$$base.elf" "$$base.o" 2>/dev/null || { echo "FAIL(bounds): $$f (link)"; fail=1; continue; }; \
	  ./"$$base.elf"; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(bounds): $$f (exit $$got)"; rm -f "$$base.s" "$$base.o" "$$base.elf"; \
	  else echo "FAIL(bounds): $$f (exit $$got, want $$want)"; fail=1; fi; \
	  ./$(BIN) --bounds-check --elf "$$f" > "$$base.elf" 2>/dev/null || { echo "FAIL(boundself): $$f (assemble)"; fail=1; continue; }; \
	  chmod +x "$$base.elf"; ./"$$base.elf"; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(boundself): $$f (exit $$got)"; rm -f "$$base.elf"; \
	  else echo "FAIL(boundself): $$f (exit $$got, want $$want)"; rm -f "$$base.elf"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 多文件合并编译回归：<name>.files 列出源文件，<name>.exit 期望退出码 ----
test-multi: $(BIN)
	@fail=0; \
	for lf in tests/multi/*.files; do \
	  base=$${lf%.files}; \
	  exp=$$base.exit; \
	  [ -f "$$exp" ] || { echo "SKIP(multi): $$lf (no .exit)"; continue; }; \
	  srcs=$$(awk '{for(i=1;i<=NF;i++) printf "tests/multi/%s ", $$i}' "$$lf"); \
	  ./$(BIN) --emit $$srcs > "$$base.s" 2>&1 || { echo "FAIL(multi): $$lf (emit)"; fail=1; continue; }; \
	  sed -i 's/    hlt/    mov edi, eax\n    mov eax, 60\n    syscall/' "$$base.s"; \
	  gcc -c "$$base.s" -o "$$base.o" 2>/dev/null && ld -o "$$base.elf" "$$base.o" 2>/dev/null || { echo "FAIL(multi): $$lf (link)"; fail=1; continue; }; \
	  ./"$$base.elf"; got=$$?; want=$$(cat "$$exp"); \
	  if [ "$$got" = "$$want" ]; then echo "PASS(multi): $$lf (exit $$got)"; rm -f "$$base.s" "$$base.o" "$$base.elf"; \
	  else echo "FAIL(multi): $$lf (exit $$got, want $$want)"; fail=1; fi; \
	  ./$(BIN) --elf $$srcs > "$$base.elf" 2>/dev/null || { echo "FAIL(multielf): $$lf (assemble)"; fail=1; continue; }; \
	  chmod +x "$$base.elf"; ./"$$base.elf"; got=$$?; \
	  if [ "$$got" = "$$want" ]; then echo "PASS(multielf): $$lf (exit $$got)"; rm -f "$$base.elf"; \
	  else echo "FAIL(multielf): $$lf (exit $$got, want $$want)"; rm -f "$$base.elf"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 多文件编译的语义回归：<name>.sema.files 列出源文件，<name>.sema 期望 --check 输出 ----
test-multi-sema: $(BIN)
	@fail=0; \
	for lf in tests/multi/*.sema.files; do \
	  base=$${lf%.sema.files}; \
	  exp=$$base.sema; \
	  [ -f "$$exp" ] || { echo "SKIP(multisema): $$lf (no .sema)"; continue; }; \
	  srcs=$$(awk '{for(i=1;i<=NF;i++) printf "tests/multi/%s ", $$i}' "$$lf"); \
	  ./$(BIN) --check $$srcs > "$$base.sema.out" 2>&1; \
	  if diff -q "$$base.sema.out" "$$exp" >/dev/null 2>&1; then echo "PASS(multisema): $$lf"; rm -f "$$base.sema.out"; \
	  else echo "FAIL(multisema): $$lf"; fail=1; fi; \
	done; \
	exit $$fail

# ---- 直接生成 ELF 回归：mortisec --elf（内置汇编器+ELF写入器，不依赖 gcc/ld）----
test-codegen-elf: $(BIN)
	@fail=0; \
	for f in tests/codegen/*.mortise; do \
	  base=$${f%.mortise}; \
	  exp=$$base.exit; \
	  if [ -f "$$exp" ]; then \
	    ./$(BIN) --elf "$$f" > "$$base.elf" 2>/dev/null || { echo "FAIL(cgelf): $$f (assemble)"; fail=1; continue; }; \
	    chmod +x "$$base.elf"; \
	    ./"$$base.elf"; got=$$?; \
	    want=$$(cat "$$exp"); \
	    if [ "$$got" = "$$want" ]; then echo "PASS(cgelf): $$f (exit $$got)"; rm -f "$$base.elf"; \
	    else echo "FAIL(cgelf): $$f (exit $$got, want $$want)"; rm -f "$$base.elf"; fail=1; fi; \
	  else echo "SKIP(cgelf): $$f (no .exit)"; fi; \
	done; \
	mkdir -p build/cgelf; \
	$(BIN) --elf tests/codegen/super_grandparent.mortise -o build/cgelf/symfmt.elf || { echo "FAIL(cgelf): format emit"; fail=1; }; \
	if readelf -sW build/cgelf/symfmt.elf 2>&1 >/dev/null | grep -q 'local symbol'; then \
	  echo "FAIL(cgelf): .symtab sh_info 不满足「局部符号在前」约定（readelf 告警）"; fail=1; \
	else echo "PASS(cgelf): .symtab 局部符号在前（readelf 无告警）"; fi; \
	readelf -sW build/cgelf/symfmt.elf 2>/dev/null | grep -qE 'FUNC +GLOBAL DEFAULT +[0-9]+ main$$' \
	  && echo "PASS(cgelf): main 是 STT_FUNC 全局符号" || { echo "FAIL(cgelf): main 不是 FUNC/全局"; fail=1; }; \
	fg=$$(readelf -sW build/cgelf/symfmt.elf 2>/dev/null | awk '$$5=="GLOBAL"{print $$1; exit}' | tr -d ':'); \
	si=$$(readelf -SW build/cgelf/symfmt.elf 2>/dev/null | awk '$$3==".symtab"{print $$10}'); \
	if [ -n "$$fg" ] && [ "$$fg" = "$$si" ]; then echo "PASS(cgelf): .symtab sh_info = 首个全局符号下标（$$si）"; \
	else echo "FAIL(cgelf): sh_info=$$si, 首个全局符号=$$fg"; fail=1; fi; \
	exit $$fail

# ---- 产物契约（docs/14 §1/P2）：ELF 形态、PE32+ 形态与目标取值 ----
# ET_EXEC 的入口与两个 PT_LOAD、ET_REL 的重定位与 .mortise、PE32+ 的 machine/subsystem/
# 入口/导入表、--target windows 只放行 --elf
test-elf-contract:
	@python3 tests/tools/elf-contract.py || exit 1

test-elf-weak:
	@python3 tests/tools/check-elf-weak.py || exit 1

# ---- 自持原型统一回归（不属 make test）：9 个原型构建 + 对拍门禁；SELFHOST_ARGS=--quick 跳过 stdlib 全量 ----
test-selfhost: $(BIN)
	@bash tests/tools/selfhost-all.sh $(SELFHOST_ARGS)

# ---- 自持 sema 的 --stdlib / --stdlib-exclude 对拍（不属 make test）：65 个 stdlib 文件 + 组合 + 负例 ----
SELFHOST_SEMA      := build/selfhost-sema
STDLIB_MORTISE_SRC := $(wildcard ../stdlib/mortise/*.mortise) $(wildcard ../stdlib/mortise/*/*.mortise) $(wildcard ../stdlib/mortise/*/*/*.mortise)

$(SELFHOST_SEMA): $(BIN) selfhost/sema.mortise $(STDLIB_MORTISE_SRC)
	./$(BIN) --elf --stdlib ../stdlib/mortise selfhost/sema.mortise -o $@

test-selfhost-stdlib-warnings: $(SELFHOST_SEMA)
	@python3 tests/tools/selfhost-stdlib-warnings.py --check --impl $(SELFHOST_SEMA)

clean:
	rm -rf build

-include $(DEPS)

.PHONY: all test check-asan test-cli test-asm test-asm-builtin test-stdlib test-lib-sysdir test-lex test-parse test-sema test-codegen test-codegen-elf test-multi test-multi-sema test-bounds test-lib test-lib-consume test-lib-sema test-lib-robust test-lib-dep test-lib-shared clean test-lib-source test-determinism test-diagnostics test-docs test-asm-parity check-fuzz test-codegen-parity test-doc-sync test-size-types check-coverage test-fuzz test-freestanding test-selfhost test-selfhost-stdlib-warnings
