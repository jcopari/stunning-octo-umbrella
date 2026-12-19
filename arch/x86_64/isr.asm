bits 64
default rel

section .text
global arch_load_gdt
global arch_load_tss
global arch_load_idt
global isr_stub_table
extern arch_exception_dispatch

%ifdef KERNEL_TEST_EXIT
extern arch_df_test_armed
global arch_trigger_de_test
global arch_de_test_resume
global arch_probe_guard_read
global arch_probe_guard_resume
%endif

; void arch_load_gdt(const DescTableReg *gdtr)
arch_load_gdt:
    lgdt [rdi]
    push qword 0x08
    lea rax, [rel .reload_cs]
    push rax
    retfq
.reload_cs:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    ret

; void arch_load_tss(uint16_t selector)
arch_load_tss:
    ltr di
    ret

; void arch_load_idt(const DescTableReg *idtr)
arch_load_idt:
    lidt [rdi]
    ret

%ifdef KERNEL_TEST_EXIT
arch_trigger_de_test:
    xor eax, eax
    xor edx, edx
    xor ecx, ecx
    div ecx
arch_de_test_resume:
    ret

arch_probe_guard_read:
    mov rax, [rdi]
arch_probe_guard_resume:
    ret
%endif

%macro ISR_NOERR 1
isr_stub_%1:
    push qword 0
    push qword %1
    jmp isr_common_stub
%endmacro

%macro ISR_ERR 1
isr_stub_%1:
    push qword %1
    jmp isr_common_stub
%endmacro

%assign vec 0
%rep 256
%if vec == 8
isr_stub_8:
%ifdef KERNEL_TEST_EXIT
    ; Em autoteste via software `int 8`, a CPU nao empurra error code.
    cmp qword [rel arch_df_test_armed], 0
    je .df_hw_err
    push qword 0
.df_hw_err:
%endif
    push qword 8
    jmp isr_common_stub
%elif vec == 10 || vec == 11 || vec == 12 || vec == 13 || vec == 14 || vec == 17 || vec == 21 || vec == 29 || vec == 30
    ISR_ERR vec
%else
    ISR_NOERR vec
%endif
%assign vec vec + 1
%endrep

isr_common_stub:
    push rax
    push rbx
    push rcx
    push rdx
    push rbp
    push rdi
    push rsi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    mov rdi, rsp
    cld
    call arch_exception_dispatch

    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rsi
    pop rdi
    pop rbp
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16
    iretq

section .rodata
align 8
isr_stub_table:
%assign vec 0
%rep 256
    dq isr_stub_%+vec
%assign vec vec + 1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
