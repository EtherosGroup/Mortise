# Mortise 编译器构建
CC      ?= gcc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wshadow -Wpointer-arith
LDFLAGS ?=

SRC_DIR  := src
OBJ_DIR  := build/obj
BIN      := build/mortisec

SRCS     := main.c lexer.c ast.c parser.c sema.c codegen.c elf.c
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

test: test-lex test-parse test-sema test-codegen test-codegen-elf test-multi test-multi-sema test-bounds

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

.PHONY: all test test-lex test-parse test-sema test-codegen test-codegen-elf test-multi test-multi-sema test-bounds clean
