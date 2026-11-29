/* The start of the menu program: the CPU leaves reset at 0 after the ROMs of boot.kg are loaded
   (menu_soc), with .data as loaded.
   The audio engine runs from the FPGA's timer interrupt (R_IRQ_CTRL): the screen must never be
   able to starve it, so nothing in the main loop services it.
   This VexRiscv has its trap vector hard-wired to 0x08 (CsrPlugin_mtvec_base = 8 in
   vexriscv/VexRiscv.v), so 0x00 is a jump over the interrupt entry and the entry itself sits at
   0x08. */
    .section .text.start
    .global _start
_start:
    j       init                /* 0x00: reset */
    nop
    .org    0x08                /* the hardware trap vector of this VexRiscv */

/* Machine external interrupt at the hardware vector (0x08): keep the interrupted registers,
   check that it is an interrupt (not an exception), run the audio/key service, return.
   The hardware clears mstatus.MIE on the trap, so the service never nests with itself. */
irq_entry:
    addi    sp, sp, -80
    sw      ra,  0(sp)
    sw      t0,  4(sp)
    sw      t1,  8(sp)
    sw      t2, 12(sp)
    sw      t3, 16(sp)
    sw      t4, 20(sp)
    sw      t5, 24(sp)
    sw      t6, 28(sp)
    sw      a0, 32(sp)
    sw      a1, 36(sp)
    sw      a2, 40(sp)
    sw      a3, 44(sp)
    sw      a4, 48(sp)
    sw      a5, 52(sp)
    sw      a6, 56(sp)
    sw      a7, 60(sp)
    csrr    t0, mcause
    bltz    t0, 1f              /* bit 31: an interrupt */
2:  j       2b                  /* an exception (a bug): stop instead of corrupting the state */
1:  call    audio_irq
    lw      ra,  0(sp)
    lw      t0,  4(sp)
    lw      t1,  8(sp)
    lw      t2, 12(sp)
    lw      t3, 16(sp)
    lw      t4, 20(sp)
    lw      t5, 24(sp)
    lw      t6, 28(sp)
    lw      a0, 32(sp)
    lw      a1, 36(sp)
    lw      a2, 40(sp)
    lw      a3, 44(sp)
    lw      a4, 48(sp)
    lw      a5, 52(sp)
    lw      a6, 56(sp)
    lw      a7, 60(sp)
    addi    sp, sp, 80
    mret

/* Masks/unmasks the global interrupt (the vector is fixed): the player uses them around a
   format call that rewrites the engine state the interrupt is mixing from. */
    .global irq_lock
irq_lock:
    csrci   mstatus, 8
    ret
    .global irq_unlock
irq_unlock:
    csrsi   mstatus, 8
    ret

init:
    .option push
    .option norelax
    la      gp, __global_pointer$
    .option pop
    la      sp, __stack_top
    la      a0, __bss_start
    la      a1, __bss_end
1:  bgeu    a0, a1, 2f
    sw      zero, 0(a0)
    addi    a0, a0, 4
    j       1b
2:  li      t0, 0x800
    csrs    mie, t0             /* machine external interrupt enable */
    csrs    mstatus, 8          /* global interrupt enable            */
    call    main
3:  j       3b
