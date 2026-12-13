/* boot.S - multiboot1 entry (32-bit) -> long mode -> kmain().  Also the 256 interrupt stubs.
   Works with GRUB ("multiboot /boot/kernel.elf") and with QEMU "-kernel" (after objcopy to elf32-i386, see build.sh). */
.set MB_MAGIC,    0x1BADB002
.ifdef MB_VIDEO
.set MB_FLAGS,    0x00000007            /* page-align modules, memory info, video mode (GRUB sets a 1024x768x32 framebuffer) */
.else
.set MB_FLAGS,    0x00000003            /* page-align modules, memory info (QEMU -kernel rejects the video-mode bit) */
.endif
.set MB_CHECKSUM, -(MB_MAGIC + MB_FLAGS)

.section .multiboot, "a"
.align 4
.long MB_MAGIC
.long MB_FLAGS
.long MB_CHECKSUM
.long 0, 0, 0, 0, 0                     /* address fields (unused: ELF) */
.long 0                                 /* linear graphics mode */
.ifndef MB_W
.set MB_W, 1024
.set MB_H, 768
.endif
.long MB_W, MB_H, 32

.section .bootdata, "aw", @nobits
.align 4096
pml4:  .skip 4096
pdpt:  .skip 4096
pd:    .skip 4096 * 4
.align 16
idt64: .skip 4096
.align 16
.skip 65536
stack_top:
mb_magic: .skip 4
mb_info:  .skip 4

.macro DBG c                            /* boot progress marker on COM1 (clobbers dx, al) */
    mov $0x3F8, %dx
    mov $\c, %al
    out %al, %dx
.endm
.section .text
.code32
.global _start
_start:
    cli
    cld
    mov $stack_top, %esp
    mov %eax, mb_magic
    mov %ebx, mb_info
    DBG '1'
    /* PML4[0] -> PDPT; PDPT[0..3] -> four page directories of 2 MB pages (identity map of the first 4 GB) */
    mov $pdpt, %eax
    or $3, %eax
    mov %eax, pml4
    xor %ecx, %ecx
1:  mov %ecx, %eax
    shl $12, %eax
    add $pd, %eax
    or $3, %eax
    mov %eax, pdpt(,%ecx,8)
    inc %ecx
    cmp $4, %ecx
    jne 1b
    xor %ecx, %ecx
2:  mov %ecx, %eax
    shl $21, %eax
    or $0x83, %eax                      /* present, writable, 2 MB */
    cmp $1536, %ecx                     /* >= 3 GB: device memory, uncached */
    jb 3f
    or $0x18, %eax
3:  mov %eax, pd(,%ecx,8)
    inc %ecx
    cmp $2048, %ecx
    jne 2b
    DBG '2'
    mov %cr4, %eax
    or $0x620, %eax                     /* PAE, OSFXSR, OSXMMEXCPT */
    mov %eax, %cr4
    mov $pml4, %eax
    mov %eax, %cr3
    mov $0xC0000080, %ecx
    rdmsr
    or $0x100, %eax                     /* LME */
    wrmsr
    mov %cr0, %eax
    and $0xFFFFFFFB, %eax               /* clear EM */
    or $0x80000003, %eax                /* PG, MP, PE */
    mov %eax, %cr0
    DBG '3'
    lgdt gdt_ptr
    ljmp $0x08, $long_entry

.code64
long_entry:
    mov $0x3F8, %dx
    mov $'4', %al
    out %al, %dx
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    xor %ax, %ax
    mov %ax, %fs
    mov %ax, %gs
    mov $stack_top, %rsp
    cld
    xor %ebp, %ebp
    /* IDT first, so that any CPU exception from here on is reported on COM1 instead of causing a silent triple fault */
    lea isr_table(%rip), %rsi
    lea idt64(%rip), %rdi
    mov $256, %ecx
6:  mov (%rsi), %rax
    mov %ax, (%rdi)
    movw $0x08, 2(%rdi)
    movb $0, 4(%rdi)
    movb $0x8E, 5(%rdi)
    shr $16, %rax
    mov %ax, 6(%rdi)
    shr $16, %rax
    mov %eax, 8(%rdi)
    movl $0, 12(%rdi)
    add $8, %rsi
    add $16, %rdi
    dec %ecx
    jnz 6b
    lea idt_ptr(%rip), %rax
    lidt (%rax)
    mov $0x3F8, %dx
    mov $'5', %al
    out %al, %dx
    mov mb_info(%rip), %edi             /* kmain(mbi, magic): loaded AFTER the IDT loop, which uses rsi/rdi */
    mov mb_magic(%rip), %esi
    call kmain
4:  cli
    hlt
    jmp 4b

.section .data
.align 8
idt_ptr:
    .word 4095
    .quad idt64
.section .rodata
.align 16
gdt:
    .quad 0
    .quad 0x00AF9A000000FFFF            /* 0x08: 64-bit code */
    .quad 0x00CF92000000FFFF            /* 0x10: data */
gdt_ptr:
    .word 23
    .long gdt

/* ---- interrupt stubs ---- */
.section .text
.code64
.macro ISR_NOERR n
isr_\n:
    pushq $0
    pushq $\n
    jmp isr_common
.endm
.macro ISR_ERR n
isr_\n:
    pushq $\n
    jmp isr_common
.endm
.altmacro
.macro ISR_AUTO n
  .if (\n == 8) || (\n >= 10 && \n <= 14) || (\n == 17) || (\n == 21) || (\n == 29) || (\n == 30)
    ISR_ERR \n
  .else
    ISR_NOERR \n
  .endif
.endm
.set i, 0
.rept 256
    ISR_AUTO %i
    .set i, i + 1
.endr

isr_common:
    push %rax
    push %rcx
    push %rdx
    push %rbx
    push %rbp
    push %rsi
    push %rdi
    push %r8
    push %r9
    push %r10
    push %r11
    push %r12
    push %r13
    push %r14
    push %r15
    mov %rsp, %rbx
    sub $512, %rsp
    and $-16, %rsp
    fxsave (%rsp)
    mov %rbx, %rdi                      /* frame pointer */
    cld
    call isr_dispatch
    fxrstor (%rsp)
    mov %rbx, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rdi
    pop %rsi
    pop %rbp
    pop %rbx
    pop %rdx
    pop %rcx
    pop %rax
    add $16, %rsp
    iretq

.section .rodata
.align 8
.global isr_table
isr_table:
.macro ISR_ENTRY n
    .quad isr_\n
.endm
.set i, 0
.rept 256
    ISR_ENTRY %i
    .set i, i + 1
.endr
