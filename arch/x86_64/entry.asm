bits 64
default rel

section .text.boot
global _start
extern kmain
extern arch_post_kmain_check

; Ponto de entrada do kernel higher-half (System V AMD64 ABI).
; Entrada: rdi = const BootInfo *info
_start:
    cli

    ; Configura stack propria do kernel alinhada em 16 bytes.
    lea rsp, [stack_top]
    and rsp, -16
    xor rbp, rbp

    ; kmain recebe const BootInfo *info em rdi.
    call kmain

    ; Passa BootInfoError (eax) para checagem arquitetural pos-kmain.
    mov edi, eax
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
