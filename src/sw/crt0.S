/* The start of the menu program: the CPU leaves reset at 0 after the ROMs of boot.kg are loaded
   (menu_soc), with .data as loaded. Clear .bss, set the trap vector, then main.
   The audio engine runs from the FPGA's timer interrupt (R_IRQ_CTRL): the screen must never be
   able to starve it, so nothing in the main loop services it. */
    .section .text.start
    .global _start
_start:
    .option push
    .option norelax
    la      gp, __global_pointer$
    .option pop
    la      sp, __stack_top
    la      t0, irq_entry
    csrw    mtvec, t0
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

/* Masks/unmasks the global interrupt (the trap vector is already set): the
   player uses them around a format call that rewrites the engine state. */
    .section .text
    .global irq_lock
irq_lock:
    csrci   mstatus, 8
    ret
    .global irq_unlock
irq_unlock:
    csrsi   mstatus, 8
    ret

/* Machine external interrupt: save the caller-saved registers, run the audio service, return.
   The hardware sets MIE = 0 on the trap, so the service never nests with itself. */
    .align  2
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
    call    audio_irq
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
