# Mortise 编译器构建
CC      ?= gcc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wshadow -Wpointer-arith
LDFLAGS ?=

SRC_DIR  := src
OBJ_DIR  := build/obj
BIN      := build/mortisec

SRCS     := main.c lexer.c ast.c parser.c sema.c codegen.c elf.c lib.c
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

# ---- 代码生成回归：--emit 汇编 → 托管 ELF → 运行比对退出码 ----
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

test: test-lex test-parse test-sema test-codegen test-codegen-elf test-multi test-multi-sema test-bounds test-lib test-lib-consume test-lib-sema

# ---- 库单元回归（规范 15.4）：无 main 的单元 → ET_REL 目标文件 + .mortise 元数据段 ----
# 两条路径都跑：内置汇编器+ELF 写入器（--obj）与 GNU as（--emit + gcc -c），
# 然后用 ld 把「库对象 + 运行时对象 + 手写调用方」链接成可执行文件并断言退出码。
# 断言还检查元数据段存在且内容包含导出的限定符号名（readelf -p .mortise）。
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
	exit $$fail

# ---- 库**消费侧**回归（规范 15.4 阶段 2）：编译器读 `.mortise` 元数据 ----
# `tests/lib/app_libmath.mortise` 是**真正的 Mortise 应用单元**，编译时**不提供库源码**：
# 只靠 `--lib <库对象>` 把元数据当外部声明表（限定符号名 / 签名 / 类布局 / 虚表槽 / 虚表符号）。
# 两条路径都跑：`--obj`（内置汇编器）与 `--emit`+`gcc -c`（GNU as），都与库对象 `ld` 链接后断言退出码。
# 另有断言：元数据 `vtb` 行记录导出虚表符号、`nm` 能看到 `Counter$VT`（跨单元 new / 异常分派的前提）；
# 以及 CLI 负例（缺库 / 无元数据的对象 / `--libdir` 查找）。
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
	$(BIN) --check --lib build/libconsume/nope.o $$base.mortise > /dev/null 2>&1 && { echo "FAIL(lib2): 缺库必须编译期报错"; fail=1; }; \
	$(BIN) --elf --lib build/libconsume/lib_math.o $$base.mortise > /dev/null 2>&1 && { echo "FAIL(lib2): --elf 必须拒绝与库链接（应提示用 --obj + ld）"; fail=1; }; \
	gcc -c tests/lib/caller.s -o build/libconsume/nometa.o 2>/dev/null; \
	$(BIN) --check --lib build/libconsume/nometa.o $$base.mortise 2>&1 | grep -q 'no .mortise metadata section' || { echo "FAIL(lib2): 无元数据的对象应报错"; fail=1; }; \
	cp build/libconsume/lib_math.o build/libconsume/stage2lib.lib; \
	$(BIN) --check --lib stage2lib --libdir build/libconsume $$base.mortise > /dev/null 2>&1 || { echo "FAIL(lib2): --libdir 查找失败"; fail=1; }; \
	echo "PASS(lib2): --libdir 查找 (exit 0)"; \
	exit $$fail

# ---- 库消费侧的语义负例：`--check --lib <库>` 的输出与 `.sema` 逐字比对 ----
# （import 不存在成员 / 错误命名空间 / 跨 .lib 继承未实现 → 都必须编译期明确报错）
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
	exit $$fail

clean:
	rm -rf build

-include $(DEPS)

.PHONY: all test test-lex test-parse test-sema test-codegen test-codegen-elf test-multi test-multi-sema test-bounds test-lib test-lib-consume test-lib-sema clean
