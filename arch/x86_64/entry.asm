bits 64
default rel

section .text.boot
global _start
global stack_bottom
global stack_top
extern kmain
extern arch_early_init
extern arch_post_kmain_check

; Ponto de entrada do kernel higher-half (System V AMD64 ABI).
; Entrada: rdi = const BootInfo *info
_start:
    cli

    ; Configura stack propria do kernel alinhada em 16 bytes.
    lea rsp, [stack_top]
    and rsp, -16
    xor rbp, rbp

    ; Preserva BootInfo * (rdi) em registrador callee-saved durante init early.
    mov rbx, rdi
    call arch_early_init

    ; kmain recebe const BootInfo *info em rdi.
    mov rdi, rbx
    call kmain

    ; Passa BootInfoError (edi) e const BootInfo *info (rsi) para checagem pos-kmain.
    mov edi, eax
    mov rsi, rbx
    call arch_post_kmain_check

.halt:
    cli
    hlt
    jmp .halt

section .bss
align 16
stack_bottom:
    resb 16384
stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
