section .rodata
align 16
global ap_trampoline_start
global ap_trampoline_end
global ap_pm32
global ap_lm64

; Mailbox no offset 0x0F00 da pagina fisica do trampoline (zero relocacoes aqui).
bits 16
ap_trampoline_start:
    cli
    cld
    mov ax, cs
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor sp, sp
    movzx ebx, ax
    shl ebx, 4              ; ebx = tramp_phys

    o32 lgdt [0x0F20]

    mov eax, cr0
    or eax, 1               ; CR0.PE
    mov cr0, eax

    o32 jmp far [0x0F28]

bits 32
ap_pm32:
    mov ax, 0x10            ; data32 selector
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov fs, ax
    mov gs, ax

    mov eax, cr4
    or eax, 0x20            ; CR4.PAE
    mov cr4, eax

    mov eax, [ebx + 0x0F00] ; cr3_phys
    mov cr3, eax

    mov ecx, 0xC0000080     ; IA32_EFER
    rdmsr
    or eax, 0x00000900      ; EFER.LME | EFER.NXE
    wrmsr

    mov eax, cr0
    or eax, 0x80010001      ; CR0.PG | CR0.WP | CR0.PE
    mov cr0, eax

    jmp far [ebx + 0x0F50]

bits 64
ap_lm64:
    mov ebx, ebx            ; zero-extend ebx -> rbx
    mov ax, 0x10            ; data selector
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax

    mov rsp, [rbx + 0x0F08] ; stack_top
    and rsp, -16
    xor rbp, rbp
    mov rdi, [rbx + 0x0F18] ; cpu_id
    mov rax, [rbx + 0x0F10] ; &arch_ap_entry
    call rax

.ap_halt:
    cli
    hlt
    jmp .ap_halt

ap_trampoline_end:

section .note.GNU-stack noalloc noexec nowrite progbits
