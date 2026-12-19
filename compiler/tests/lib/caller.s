/* 手写调用方 —— 扮演"另一个编译单元"的对照实现（阶段 2 起由编译器从
 * `import demo.lib.libmath::*;` 生成：见 tests/lib/app_libmath.mortise）。
 * 这里按元数据里记录的符号名/签名手工调用，用来验证三件事：
 *   1) 库对象导出的符号与重定位能被 ld 正确解析（链接成功本身即是证据）；
 *   2) 库里的代码真的能跑（返回值由退出码断言）；
 *   3) 库与调用方**共用同一套运行时**：库内 new 出来的对象由调用方 __free（同一个堆）。
 * 入口由 `ld -e start_here` 指定（运行时对象自带的 _start 不使用）。
 * 注：阶段 2 起虚表符号已导出为全局 `<类>$VT`（库单元发射、元数据 `vtb` 行记录）。 */
.intel_syntax noprefix
.global start_here
_start_here_unused:                 /* 占位：避免与运行时对象的 _start 冲突（此标签不导出） */
start_here:
    push rbp
    mov rbp, rsp
    sub rsp, 32
    /* acc = triple(4) = 12 */
    mov edi, 4
    call demo$lib$libmath$triple
    mov [rbp-8], eax
    /* c = makeCounter(30)（库内 new，用的是链接后的同一个 __alloc） */
    mov edi, 30
    call demo$lib$libmath$makeCounter
    mov [rbp-16], rax
    /* acc += c.value() = 30 → 42 */
    mov rdi, [rbp-16]
    call demo$lib$libmath$Counter_value$0
    add [rbp-8], eax
    /* acc += c.bump(8) = 38 → 80 */
    mov rdi, [rbp-16]
    mov esi, 8
    call demo$lib$libmath$Counter_bump$s32
    add [rbp-8], eax
    /* 调析构 + 归还给共享堆 */
    mov rdi, [rbp-16]
    call demo$lib$libmath$Counter_dtor
    mov rdi, [rbp-16]
    call __free
    /* acc += transform(new Counter(7)) = 7 → 87（`s32 t = c;` 的用户定义转换） */
    mov edi, 7
    call demo$lib$libmath$makeCounter
    mov [rbp-16], rax
    mov rdi, [rbp-16]
    call demo$lib$libmath$Counter___transform$s32
    add [rbp-8], eax
    mov rdi, [rbp-16]
    call demo$lib$libmath$Counter_dtor
    mov rdi, [rbp-16]
    call __free
    mov edi, [rbp-8]
    mov eax, 60
    syscall
