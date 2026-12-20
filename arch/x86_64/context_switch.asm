bits 64
default rel

section .text

global arch_context_switch
global arch_thread_trampoline

extern arch_sched_thread_trampoline_enter
extern arch_sched_thread_exit

; void arch_context_switch(uint64_t *prev_rsp, uint64_t next_rsp,
;                          void *prev_fpu, const void *next_fpu)
; rdi = prev_rsp, rsi = next_rsp, rdx = prev_fpu, rcx = next_fpu
arch_context_switch:
    fxsave64 [rdx]
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    fxrstor64 [rcx]
    ret

; Entra com rsp == stack_top (16B-aligned), r12 = entry, r13 = arg.
arch_thread_trampoline:
    call arch_sched_thread_trampoline_enter
    mov rdi, r13
    call r12
    call arch_sched_thread_exit
.hang:
    cli
    hlt
    jmp .hang

%ifdef KERNEL_TEST_EXIT
; void arch_fpu_write_xmm0(uint64_t lo, uint64_t hi)
global arch_fpu_write_xmm0
arch_fpu_write_xmm0:
    movq xmm0, rdi
    movq xmm1, rsi
    punpcklqdq xmm0, xmm1
    ret

; void arch_fpu_read_xmm0(uint64_t *lo, uint64_t *hi)
global arch_fpu_read_xmm0
arch_fpu_read_xmm0:
    movq [rdi], xmm0
    punpckhqdq xmm0, xmm0
    movq [rsi], xmm0
    ret
%endif

section .note.GNU-stack noalloc noexec nowrite progbits
