bits 64
default rel

section .text
global boot_handover

; void __attribute__((noreturn)) boot_handover(const HandoverParams *params)
; MS x64 ABI: rcx = const HandoverParams *params
; HandoverParams layout:
;   [rcx + 0]  = pml4_phys
;   [rcx + 8]  = entry_virt
;   [rcx + 16] = boot_info_virt
;   [rcx + 24] = stack_top_virt
boot_handover:
    ; Carrega todos os campos antes de rdmsr/wrmsr (que sobrescreve rcx/rax/rdx)
    ; e antes de trocar CR3.
    mov r8,  [rcx + 0]
    mov r9,  [rcx + 8]
    mov rdi, [rcx + 16]
    mov r10, [rcx + 24]

    cli

    ; Ativa EFER.NXE (bit 11 do MSR IA32_EFER = 0xC0000080).
    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 11)
    wrmsr

    ; Ativa CR0.WP (bit 16 de CR0).
    mov rax, cr0
    or rax, (1 << 16)
    mov cr0, rax

    ; Troca para a nova PML4 construída pelo bootloader.
    mov cr3, r8

    ; Muda para pilha de transicao em HHDM alinhada em 16 bytes.
    mov rsp, r10
    and rsp, -16
    xor rbp, rbp

    ; Salta para _start do kernel (rdi = boot_info_virt pela System V AMD64 ABI).
    jmp r9

.halt:
    cli
    hlt
    jmp .halt
