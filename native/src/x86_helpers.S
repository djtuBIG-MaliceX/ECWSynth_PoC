.intel_syntax noprefix
.text
.globl _ecw_call_vxd_ctrl
_ecw_call_vxd_ctrl:
    push ebp
    push ebx
    push esi
    push edi
    push 0x202
    popfd
    mov eax, 0x1b
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    call dword ptr [esp + 20]
    cld
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

.globl _ecw_call_vxd_main
_ecw_call_vxd_main:
    push ebp
    push ebx
    push esi
    push edi
    mov ecx, dword ptr [esp + 24]
    push 0x202
    popfd
    xor eax, eax
    xor ebx, ebx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    call dword ptr [esp + 20]
    cld
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
