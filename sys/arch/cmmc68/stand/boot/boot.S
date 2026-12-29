/* NetBSD/cmmc68 MRAM bootloader — 4KB PIC image with metadata header
 *
 * This is the first page of the MRAM image (normally at PA 0).  The ROM
 * monitor (or `sim -boot`) enters at image_base + 0x200 in supervisor
 * mode with the MMU off.  Nothing is copied except the kernel's .data:
 *
 *   MRAM image (offsets from image base, see include/cmmc68_mem.h)
 *     0x000000  this page: header + bootloader
 *     0x001000  kernel slot: netbsd.bin (text+rodata run in place, RO)
 *     0x180000  initrd slot: initrd.fs (static rescue root); shelved,
 *               the slot has no room and the header says no initrd
 *     0x180000  rootfs slot: rootfs.fs (normal root)
 *     0x780000  residual MRAM (given to UVM by the kernel)
 *
 * Boot steps:
 *   1. DUART channel A at 38400 8N1, banner.
 *   2. Validate the NetBSD MRAM descriptor in the header and (if the
 *      builder recorded them) the kernel and initrd checksums.  A bad
 *      kernel stops the boot; a bad initrd is reported.
 *   3. ~1 s prompt: i = initrd root, r = rootfs root, d = root on the
 *      first SCSI disk (also when MRAM holds no root image), s = single user,
 *      t = test (the kernel runs its self-tests, /etc/rc checks the
 *      root file system).
 *   4. Copy the kernel .data image from MRAM to SRAM (CMMC68_KDATA_PA).
 *   5. Write the static part of the map into EVERY MMU context (the MMU
 *      is off, so this is the only time any context can be written
 *      without already being mapped):
 *        kernel text+rodata  -> MRAM kernel slot, supervisor RO, executable
 *        .data/.bss/extra    -> SRAM, supervisor RW
 *        I/O 0xF00000-       -> identity, supervisor RW, except the
 *                               monitor ROM: supervisor RO, executable
 *      and invalidate the dynamic kernel VA (from the image's end up to
 *      the I/O space):
 *      the kernel only refreshes the part of it that it has used when
 *      it allocates a context.  Context 0 is cleared first and also gets
 *      a temporary self-map of this page.  The kernel clears the user
 *      half of every other context when it allocates it.  The root
 *      image is not mapped; the kernel reads it by physical address.
 *   6. Enable the MMU in context 0 and jump to KERNBASE with the handoff
 *      registers described in cmmc68_mem.h.
 *
 * Hardware:
 *   MC68010, 24-bit address bus, custom MMU (docs/MMU.md)
 *   PTE format: EX(15) | RW(14) | U(13) | M(12) | PPN(11:0)
 *
 * NOTE: in m68k gas '|' starts a comment, so constant expressions below
 * combine bits with '+' rather than '|'.
 */

#include "../../include/cmmc68_mem.h"

/*
 * PTE flag combinations.  EX gates instruction fetches only (MMU rev2),
 * so only what is executed gets it: the kernel's text and the monitor
 * ROM, whose MFP interrupt handlers stay in use under the kernel.
 */
#define	PTE_SRX		0x9000		/* EX+M: supervisor read/execute */
#ifdef CMMC68_MMU_REV1
/* HACK: the rev1 MMU's EX gates every access, so everything gets it */
#define	PTE_SRW		0xD000		/* EX+RW+M: supervisor read/write */
#else
#define	PTE_SRW		0x5000		/* RW+M: supervisor read/write */
#endif
#define	MON_ROM_VPN	(CMMC68_MON_ROM_PA >> 12)
#define	MON_SRAM_VPN	(CMMC68_MON_SRAM_PA >> 12)

/* DUART channel A registers (odd bytes) */
#define	DU_MRA		(CMMC68_DUART_PA + 0x01)
#define	DU_SRA		(CMMC68_DUART_PA + 0x03)	/* read: status */
#define	DU_CSRA		(CMMC68_DUART_PA + 0x03)	/* write: clock select */
#define	DU_CRA		(CMMC68_DUART_PA + 0x05)
#define	DU_RHRA		(CMMC68_DUART_PA + 0x07)	/* read: RX holding */
#define	DU_THRA		(CMMC68_DUART_PA + 0x07)	/* write: TX holding */
#define	DU_ACR		(CMMC68_DUART_PA + 0x09)
#define	DU_IMR		(CMMC68_DUART_PA + 0x0B)

/*
 * Scratch variables live at a fixed SRAM address just below the boot
 * stack: this page is in MRAM and must stay pristine, so nothing is
 * ever written to it.  Only used while the MMU is off.
 */
#define	VARS_PA		(CMMC68_RAM_END - 0x1000)	/* 4 KB below top of SRAM */
#define	V_ROOTSZ	0
#define	V_ROOTPA	4
#define	V_KSEND		8
#define	V_TEXTPG	12
#define	V_DATAPG	14
#define	V_KPPN		16

#define	PTW(vpn)	(CMMC68_MMU_PTW + (vpn) * 2)

  .global _start

/* ======================================================================
 * HEADER — 0x000 to 0x1FF (512 bytes)
 * ====================================================================== */
.section .header, "a"
_start:
    /* 0x000: where the body starts (SSP: top of SRAM; PC: code_start,
     * the image at PA 0) */
    .long   CMMC68_RAM_END - 2
    .long   CMMC68_MRAM_PA + MRAM_BOOT_OFF + 0x200

    /* 0x008: Image name (32 bytes, null-padded) */
img_name:
    .ascii  "NetBSD/cmmc68 MRAM\0"
    .space  13                          /* pad to 32 bytes total */

    /* 0x028: Load address of the body: everything behind this header.
     * The image lives in MRAM from PA 0, so in place nothing is moved. */
    .long   CMMC68_MRAM_PA + MRAM_BOOT_OFF + 0x200  /* BH_LOAD */
    /* 0x02C: Body offset and size (the size is patched by mkmram.py) */
    .long   0x200                           /* BH_BODY_OFF */
    .long   0                               /* BH_BODY_SIZE */

    /* 0x034: Card requirement table (32 identifiers, a byte each, 0 =
     * none): what the kernel cannot start without.  The console is on
     * the serial card, which is the clock too when there is no PI/T. */
    .byte   BH_CARD_SERIAL
    .space  31

    /* 0x054: Address range table (8 entries x 8 bytes): memory and the
     * devices that are not cards in slots. */
    .long   CMMC68_MRAM_PA, CMMC68_MRAM_PA + CMMC68_MRAM_SIZE - 1
    .long   CMMC68_SRAM_PA, CMMC68_SRAM_PA + CMMC68_SRAM_SIZE - 1
    .long   0x00FD0000, 0x00FD3FFF          /* MMU */
    .long   0x00FE0000, 0x00FFFFFF          /* ROM/SRAM/MFP */
    .space  32                              /* 4 unused entries */

    /* 0x094: Suggested baud rate, for a loader to show */
    .long   CMMC68_CONS_BAUD                /* BH_BAUD */

    /* 0x098-0x1EF is the body's own.  Ours, patched by mkmram.py: */
    .space  BH_KERN_SIZE - 0x098
    .long   0                               /* BH_KERN_SIZE */
    .long   0                               /* BH_RAMDISK_SIZE */
    .space  BH_MRAM_MAGIC - 0x13C

    /* 0x144: NetBSD MRAM descriptor (patched by mkmram.py) */
    .long   0                               /* BH_MRAM_MAGIC */
    .long   0                               /* BH_DATA_OFF */
    .long   0                               /* BH_KERN_MEMSZ */
    .long   0                               /* BH_INITRD_SIZE */
    .long   0                               /* BH_ROOTFS_SIZE */
    .long   0                               /* BH_FLAGS */
    .long   0                               /* BH_KERN_SUM */
    .long   0                               /* BH_INITRD_SUM */

    /* 0x164-0x1EF: free.  0x1F0-0x1FF: magic, header version and the
     * image and header checksums, written by mkmram.py (BH_MAGIC...) */
    .space  0x200 - 0x164

/* ======================================================================
 * CODE — 0x200 to 0xFFF
 *
 * Register use in the main path:
 *   %a6  image base PA          %d7  boot flags
 *   %a5  scratch variables (VARS_PA, SRAM)
 * ====================================================================== */
.section .text, "ax"
code_start:
    move.w  #0x2700, %sr
    move.b  #0x00, CMMC68_MMU_CTRL         /* MMU off, context 0 */

    /*
     * Image base = address of the header page (position independent).
     * If we are executing from a copy outside MRAM (e.g. the simulator
     * maps the boot page as ROM at 0xFE0000), the image is at the MRAM
     * base.
     */
    lea     _start(%pc), %a6
    cmp.l   #CMMC68_MRAM_PA+CMMC68_MRAM_SIZE, %a6
    blo.s   1f
    move.l  #CMMC68_MRAM_PA, %a6
1:
    /*
     * The loader passes the header in %a0.  It is in front of us if the
     * image was found in MRAM; a loader that fetched the image from a
     * disk or the network put only the body in place and has the header
     * somewhere of its own.  Everything below, and the next start from
     * MRAM, wants it at the image base: copy it there.
     */
    cmpa.l  %a6, %a0
    beq.s   2f
    cmp.l   #CMMC68_BOOT_MAGIC, BH_MAGIC(%a0)
    bne.s   2f
    movea.l %a6, %a1
    move.w  #0x200/4-1, %d0
1:  move.l  (%a0)+, (%a1)+
    dbra    %d0, 1b
2:

    /* DUART channel A: 38400 8N1, polled */
    move.b  #0x10, DU_CRA                   /* reset MR pointer */
    move.b  #0x20, DU_CRA                   /* reset receiver */
    move.b  #0x30, DU_CRA                   /* reset transmitter */
    move.b  #0x40, DU_CRA                   /* reset error status */
    move.b  #0x10, DU_CRA                   /* MR pointer -> MR1 */
    move.b  #0x13, DU_MRA                   /* MR1A: 8 bits, no parity */
    move.b  #0x07, DU_MRA                   /* MR2A: 1 stop bit */
    move.b  #CMMC68_DUART_ACR, DU_ACR       /* BRG set */
    move.b  #CMMC68_DUART_CSR, DU_CSRA      /* 38400 */
    move.b  #0x00, DU_IMR                   /* no interrupts */
    move.b  #0x05, DU_CRA                   /* enable TX + RX */

    lea     str_banner(%pc), %a0
    bsr     puts

    /* ---- Validate descriptor ---- */
    cmp.l   #CMMC68_MRAM_MAGIC, BH_MRAM_MAGIC(%a6)
    bne     err_magic
    move.l  BH_KERN_SIZE(%a6), %d0
    beq     err_magic
    cmp.l   #MRAM_KERN_SIZE, %d0
    bhi     err_magic
    move.l  BH_DATA_OFF(%a6), %d1
    move.l  %d1, %d2
    and.l   #0xFFF, %d2
    bne     err_magic                       /* .data must be page aligned */
    cmp.l   %d0, %d1
    bhi     err_magic                       /* data_off <= kern_size */

    /* ---- Kernel checksum (32-bit sum of longwords), if recorded ---- */
    lea     str_sum(%pc), %a0
    bsr     puts
    move.l  BH_KERN_SUM(%a6), %d6
    lea     MRAM_KERN_OFF(%a6), %a0
    move.l  BH_KERN_SIZE(%a6), %d0
    bsr     sum_check
    bne     err_sum

    /*
     * ---- Initrd checksum.  The rescue root is small enough to check
     * on every boot; a mismatch is reported and the boot goes on,
     * because the rootfs may be what is wanted.  (The rootfs is too
     * big for that: /etc/rc checks it on a test boot.) ----
     */
    move.l  BH_INITRD_SIZE(%a6), %d0
    beq.s   .Lno_initrd
    lea     str_isum(%pc), %a0
    bsr     puts
    move.l  BH_INITRD_SUM(%a6), %d6
    move.l  %a6, %a0
    add.l   #MRAM_INITRD_OFF, %a0
    bsr     sum_check
    beq.s   .Lno_initrd
    lea     str_bad(%pc), %a0
    bsr     puts
.Lno_initrd:

    /* ---- Root selection prompt (~1 s) ---- */
    move.l  BH_FLAGS(%a6), %d7
    lea     str_prompt(%pc), %a0
    bsr     puts
    moveq   #5, %d3                         /* outer: ~5 x 65536 polls */
.Lpoll_outer:
    move.w  #0xFFFF, %d2
.Lpoll:
    btst    #0, DU_SRA                      /* RxRDY */
    bne.s   .Lgotkey
    dbra    %d2, .Lpoll
    subq.l  #1, %d3
    bne.s   .Lpoll_outer
    bra.s   .Lpick
.Lgotkey:
    move.b  DU_RHRA, %d0
    or.b    #0x20, %d0                      /* to lower case */
    cmp.b   #0x69, %d0                      /* 'i' */
    bne.s   1f
    or.l    #CMMC68_BOOT_ROOT_INITRD, %d7
1:  cmp.b   #0x72, %d0                      /* 'r' */
    bne.s   2f
    and.l   #~CMMC68_BOOT_ROOT_INITRD, %d7
2:  cmp.b   #0x73, %d0                      /* 's' */
    bne.s   3f
    or.l    #CMMC68_BOOT_SINGLE, %d7
3:  cmp.b   #0x64, %d0                      /* 'd' */
    bne.s   4f
    or.l    #CMMC68_BOOT_ROOT_DISK, %d7
4:  cmp.b   #0x74, %d0                      /* 't' */
    bne.s   .Lpick
    or.l    #CMMC68_BOOT_SELFTEST, %d7

    /* d3 = root size, d5 = root PA (both 0 if no image) */
.Lpick:
    move.l  BH_INITRD_SIZE(%a6), %d0
    move.l  BH_ROOTFS_SIZE(%a6), %d1
    btst    #3, %d7                         /* CMMC68_BOOT_ROOT_DISK */
    bne.s   .Luse_disk
    btst    #0, %d7                         /* CMMC68_BOOT_ROOT_INITRD */
    beq.s   .Ltry_rootfs
    tst.l   %d0
    bne.s   .Luse_initrd
.Ltry_rootfs:
    tst.l   %d1
    bne.s   .Luse_rootfs
    tst.l   %d0
    bne.s   .Luse_initrd
    /*
     * The root is a disk: asked for, or there is no root image.  With
     * no image in MRAM at all, the kernel is told that their slots
     * are free memory.
     */
.Luse_disk:
    or.l    #CMMC68_BOOT_ROOT_DISK, %d7
    or.l    %d1, %d0
    bne.s   1f
    or.l    #CMMC68_BOOT_NO_IMAGE, %d7
1:  moveq   #0, %d3
    moveq   #0, %d5
    lea     str_disk(%pc), %a0
    bra.s   .Lpicked
.Luse_initrd:
    or.l    #CMMC68_BOOT_ROOT_INITRD, %d7
    move.l  %d0, %d3
    cmp.l   #MRAM_INITRD_SIZE, %d3
    bhi     err_magic
    move.l  %a6, %d5
    add.l   #MRAM_INITRD_OFF, %d5
    lea     str_initrd(%pc), %a0
    bra.s   .Lpicked
.Luse_rootfs:
    and.l   #~CMMC68_BOOT_ROOT_INITRD, %d7
    move.l  %d1, %d3
    cmp.l   #MRAM_ROOTFS_SIZE, %d3
    bhi     err_magic
    move.l  %a6, %d5
    add.l   #MRAM_ROOTFS_OFF, %d5
    lea     str_rootfs(%pc), %a0
.Lpicked:
    bsr     puts

    /* Save selection in the scratch block for the context loop */
    move.l  #VARS_PA, %a5
    move.l  %d3, V_ROOTSZ(%a5)
    move.l  %d5, V_ROOTPA(%a5)

    /* ---- Copy kernel .data image MRAM -> SRAM ---- */
    lea     str_load(%pc), %a0
    bsr     puts
    lea     MRAM_KERN_OFF(%a6), %a0
    add.l   BH_DATA_OFF(%a6), %a0           /* src: .data in kernel image */
    move.l  #CMMC68_KDATA_PA, %a1           /* dst */
    move.l  BH_KERN_SIZE(%a6), %d0
    sub.l   BH_DATA_OFF(%a6), %d0
    addq.l  #3, %d0
    lsr.l   #2, %d0                         /* longwords */
    beq.s   .Lcopy_done
.Lcopy:
    move.l  (%a0)+, (%a1)+
    subq.l  #1, %d0
    bne.s   .Lcopy
.Lcopy_done:

    /* ---- Compute map parameters into the scratch block ---- */
    move.l  BH_DATA_OFF(%a6), %d0
    lsr.l   #8, %d0
    lsr.l   #4, %d0
    move.w  %d0, V_TEXTPG(%a5)              /* text+rodata pages */
    move.l  BH_KERN_MEMSZ(%a6), %d1
    add.l   #0xFFF, %d1
    lsr.l   #8, %d1
    lsr.l   #4, %d1                         /* pages to _end */
    sub.l   %d0, %d1
    add.l   #CMMC68_KSTATIC_EXTRA >> 12, %d1
    move.w  %d1, V_DATAPG(%a5)              /* .data/.bss/extra pages */
    add.l   %d1, %d0                        /* total static kernel pages */
    lsl.l   #8, %d0
    lsl.l   #4, %d0
    add.l   #CMMC68_KERNBASE, %d0
    move.l  %d0, V_KSEND(%a5)               /* kstatic end VA (new SP) */
    cmp.l   #CMMC68_KVA_END, %d0
    bhi     err_magic
    lea     MRAM_KERN_OFF(%a6), %a0
    move.l  %a0, %d0
    lsr.l   #8, %d0
    lsr.l   #4, %d0
    move.w  %d0, V_KPPN(%a5)                /* kernel slot first PPN */

    /* ---- Static map in contexts 127..1, then 0 ---- */
    moveq   #CMMC68_NCONTEXTS - 1, %d6
.Lctx:
    move.b  %d6, CMMC68_MMU_CTRL            /* select ctx, MMU still off */
    bsr     map_ctx
    subq.b  #1, %d6
    bne.s   .Lctx

    /* Context 0: clear everything, then map */
    move.b  #0x00, CMMC68_MMU_CTRL
    move.l  #CMMC68_MMU_PTW, %a0
    move.w  #2047, %d2
.Lclr0:
    clr.l   (%a0)+
    dbra    %d2, .Lclr0
    bsr     map_ctx

    /* Temporary self-map of this page (VA == PA) for the MMU switch */
    move.l  %a6, %d0
    lsr.l   #8, %d0
    lsr.l   #4, %d0                         /* VPN == PPN of this page */
    move.l  %d0, %d1
    add.l   %d1, %d1
    add.l   #CMMC68_MMU_PTW, %d1
    move.l  %d1, %a0
    add.w   #PTE_SRX, %d0
    move.w  %d0, (%a0)

    lea     str_mmu(%pc), %a0
    bsr     puts

    /* ---- Handoff registers (see cmmc68_mem.h).  Load everything now:
     * VARS_PA is not mapped once the MMU is on. ---- */
    move.l  V_KSEND(%a5), %d0               /* new SP: kstatic end VA */
    move.l  %a6, %d1                        /* image base */
    move.l  %d7, %d2                        /* boot flags */
    move.l  V_ROOTSZ(%a5), %d3              /* root size */
    move.l  V_ROOTPA(%a5), %d5              /* root PA */
    moveq   #0, %d4                         /* reserved */
    /* ---- Enable MMU (context 0); stack moves into kernel static VA ---- */
    move.b  #CMMC68_MMU_ENABLE, CMMC68_MMU_CTRL
    move.l  %d0, %sp

    lea     str_boot(%pc), %a0
    bsr     puts                            /* preserves %d0-%d7 */
    jmp     CMMC68_KERNBASE

/* ----------------------------------------------------------------------
 * map_ctx — write the static PTEs into the currently selected context.
 * In: %a5 = vars.  Clobbers %d0-%d2, %a0.
 * ---------------------------------------------------------------------- */
map_ctx:
    move.l  #PTW(CMMC68_KERN_VPN), %a0
    /* kernel text+rodata: VPN 0xA00.. -> MRAM kernel slot, RO+EX */
    move.w  V_KPPN(%a5), %d1
    add.w   #PTE_SRX, %d1
    move.w  V_TEXTPG(%a5), %d2
    bsr.s   fill_seq
    /* .data/.bss/extra: following VPNs -> SRAM, RW */
    move.w  #(CMMC68_KDATA_PA >> 12) + PTE_SRW, %d1
    move.w  V_DATAPG(%a5), %d2
    bsr.s   fill_seq
    /* dynamic KVA above the image: invalid up to the I/O space */
    bra.s   2f
1:  clr.w   (%a0)+
2:  cmp.l   #PTW(CMMC68_IO_VPN), %a0
    blo.s   1b
    /* I/O: identity, supervisor RW; the monitor ROM RO+EX */
    move.l  #PTW(CMMC68_IO_VPN), %a0
    move.w  #CMMC68_IO_VPN + PTE_SRW, %d1
    move.w  #MON_ROM_VPN - CMMC68_IO_VPN, %d2
    bsr.s   fill_seq
    move.w  #MON_ROM_VPN + PTE_SRX, %d1
    move.w  #MON_SRAM_VPN - MON_ROM_VPN, %d2
    bsr.s   fill_seq
    move.w  #MON_SRAM_VPN + PTE_SRW, %d1
    move.w  #0x1000 - MON_SRAM_VPN, %d2
    /* FALLTHROUGH */

/* fill_seq — write %d2 PTEs (%d2 may be 0) at (%a0)+, PPN incrementing
 * from %d1.  Clobbers %d1, %d2, advances %a0. */
fill_seq:
    bra.s   2f
1:  move.w  %d1, (%a0)+
    addq.w  #1, %d1
2:  dbra    %d2, 1b
    rts

/* ----------------------------------------------------------------------
 * sum_check — compare the 32-bit sum of the longwords at (%a0), %d0
 * bytes (the builder pads to 16), with %d6.  Prints "ok", or "not
 * recorded" when %d6 is 0, and returns with Z set; on a mismatch prints
 * nothing and returns with Z clear.  Clobbers %d0, %d1, %a0.
 * ---------------------------------------------------------------------- */
sum_check:
    tst.l   %d6
    beq.s   3f
    add.l   #15, %d0
    lsr.l   #4, %d0                         /* 16-byte blocks */
    moveq   #0, %d1
1:  add.l   (%a0)+, %d1
    add.l   (%a0)+, %d1
    add.l   (%a0)+, %d1
    add.l   (%a0)+, %d1
    subq.l  #1, %d0
    bne.s   1b
    sub.l   %d6, %d1
    bne.s   4f
    lea     str_ok(%pc), %a0
    bra.s   2f
3:  lea     str_nosum(%pc), %a0
2:  bsr.s   puts
    moveq   #0, %d1
4:  rts

/* ----------------------------------------------------------------------
 * Errors: report and stay put (power-cycle or reset into the monitor
 * and re-download the image).
 * ---------------------------------------------------------------------- */
err_magic:
    lea     str_emagic(%pc), %a0
    bra.s   err_stop
err_sum:
    lea     str_esum(%pc), %a0
err_stop:
    bsr.s   puts
.Lspin:
    bra.s   .Lspin

/* ----------------------------------------------------------------------
 * puts — print NUL-terminated string at (%a0).  Clobbers %a0.
 * ---------------------------------------------------------------------- */
puts:
    move.l  %d0, -(%sp)
.Lp_next:
    move.b  (%a0)+, %d0
    beq.s   .Lp_done
.Lp_wait:
    btst    #2, DU_SRA                      /* TxRDY */
    beq.s   .Lp_wait
    move.b  %d0, DU_THRA
    bra.s   .Lp_next
.Lp_done:
    move.l  (%sp)+, %d0
    rts

/* ----------------------------------------------------------------------
 * Strings
 * ---------------------------------------------------------------------- */
str_banner:
#ifdef CMMC68_MMU_REV1
    .ascii  "\r\nCMMC-68 MRAM Bootloader v0.9 (MMU rev 1)\r\n\0"
#else
    .ascii  "\r\nCMMC-68 MRAM Bootloader v0.9\r\n\0"
#endif
str_sum:
    .ascii  "Kernel: checksum \0"
str_ok:
    .ascii  "ok\r\n\0"
str_nosum:
    .ascii  "not recorded\r\n\0"
str_isum:
    .ascii  "Initrd: checksum \0"
str_bad:
    .ascii  "MISMATCH\r\n\0"
str_load:
    .ascii  "Kernel: copying data, page tables\0"
str_prompt:
    .ascii  "Root [i]nitrd [r]ootfs [d]isk [s]ingle [t]est: \0"
str_initrd:
    .ascii  "initrd\r\n\0"
str_rootfs:
    .ascii  "rootfs\r\n\0"
str_disk:
    .ascii  "disk\r\n\0"
str_mmu:
    .ascii  ", MMU \0"
str_boot:
    .ascii  "on, starting\r\n\0"
str_emagic:
    .ascii  "\r\nBad MRAM image header; re-download the image\r\n\0"
str_esum:
    .ascii  "\r\nKernel slot checksum mismatch; re-download the kernel\r\n\0"
