| POM68K — reset code of jit_bench_compute (GPLv3, see LICENSE). Runs in the
| ROM, copies the program to RAM, builds the MMU tables, turns the caches on.
        .text
        .globl  _start
_start: move.w  #0x2700,%sr
        move.l  0x40800008,%d6          | the kernel (a read of the ROM clears the overlay)
        move.l  0x4080000C,%d7          | 1: a 68040
        lea     0x40800400,%a0          | the program ...
        lea     0x10000,%a1
        move.w  #0x3FFF,%d0
1:      move.l  (%a0)+,(%a1)+
        dbra    %d0,1b
        suba.l  %a1,%a1                 | ... the vectors, the mailbox
        lea     stop,%a0
        move.w  #255,%d0
2:      move.l  %a0,(%a1)+
        dbra    %d0,2b
        moveq   #15,%d0
3:      clr.l   (%a1)+
        dbra    %d0,3b
        lea     0x400,%a1
        move.l  %d6,12(%a1)
        move.l  %d7,16(%a1)
        lea     0x60000,%sp
        jsr     tables
        jmp     ram
        .globl  ram
ram:    tst.l   %d7
        bne.s   1f
        .chip   68030
        pmove   0x420,%crp
        pflusha
        pmove   0x428,%tc
        move.l  #0x3919,%d0             | both caches cleared and on, write allocate, bursts
        movec   %d0,%cacr
        bra.s   2f
1:      .chip   68040
        cinva   %bc
        move.l  #0x20000,%d0
        movec   %d0,%urp
        movec   %d0,%srp
        pflusha
        move.w  #0x8000,%d0
        movec   %d0,%tc
        move.l  #0x80008000,%d0
        movec   %d0,%cacr
2:      jmp     work
stop:   move.w  6(%sp),0x40A            | an exception: its frame word, and halt there
        addq.w  #1,0x408
3:      bra.s   3b
