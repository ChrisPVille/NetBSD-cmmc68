/*	$NetBSD: pmap.c,v 1.2 2026/12/14 00:00:00 cmmc68 Exp $	*/

/*
 * Copyright (c) 2024 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * pmap module for CMMC68 with its custom MMU (docs/MMU.md).
 *
 * Hardware model
 * --------------
 * The MMU holds a complete 4096 x 16-bit page table for each of 128
 * contexts.  The CPU reaches the table of the current context through
 * the window at CMMC68_MMU_PTW; selecting another context in the
 * write-only control register banks the window over to that table.
 *
 *   context 0      kernel pmap: lwp0 and kernel threads
 *   contexts 1-127 user pmaps, allocated on demand, stolen LRU when
 *                  all are in use (a stolen pmap simply loses its
 *                  non-wired mappings and refaults them)
 *
 * The user PTEs live only in the hardware: there are no software page
 * tables and no per-process PTE memory, so the number of processes is
 * not limited by the pmap.  Reverse mappings are kept in PV lists
 * hanging off struct vm_page_md.
 *
 * Kernel VA (0x700000-0xFFFFFF) must look the same in every context the
 * kernel may run in.  It is split into:
 *
 *   static   [KERNBASE, kernel_static_end) and I/O 0xF00000-0xFFFFFF.
 *            Written into all 128 contexts by the bootloader (MMU off),
 *            never changed.  Kernel text+rodata are read-only mappings
 *            of the MRAM kernel slot; .data/.bss/lwp0 u-area/msgbuf
 *            are SRAM.  pmap_init() reserves this range in kernel_map.
 *   dynamic  [CMMC68_KVA_START, KERNBASE) and [kernel_static_end,
 *            virtual_end).  The authoritative copy is pmap_kshadow[];
 *            every change is broadcast to all live contexts.  A context
 *            that is (re)allocated gets the dynamic range refreshed from
 *            the shadow before first use, up to the highest PTE ever
 *            set in each part (the bootloader cleared the rest in every
 *            context, and kernel_map allocates first fit from the bottom,
 *            so usually only the low part is copied).
 *   scratch  the top PMAP_NSCRATCH*2 pages of KVA, used by
 *            pmap_zero_page/pmap_copy_page and pmap_copy_from_phys.
 *            Per context, never broadcast, always invalid except while
 *            in use.
 *
 * User VA ends at CMMC68_USER_END == CMMC68_KVA_START.
 *
 * Referenced/modified emulation
 * -----------------------------
 * The PTEs have no R/M bits.  A managed page gets PMAP_ATTR_REF when it
 * is entered and is mapped writable only once PMAP_ATTR_MOD is set (by
 * a write access), so the first write faults and pmap_enter records it.
 * pmap_clear_modify write-protects every mapping again;
 * pmap_clear_reference drops the non-wired mappings so the next access
 * refaults and sets PMAP_ATTR_REF.
 *
 * Concurrency: uniprocessor, no kernel preemption.  Interrupt handlers
 * only use pmap_kenter_pa/pmap_kremove (unmanaged, shadow + broadcast)
 * and the scratch slots, so the PV lists need no interrupt protection.
 * Anything that switches the hardware context runs in ctx_subr.s with
 * interrupts masked.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/pool.h>
#include <sys/kmem.h>
#include <sys/msgbuf.h>

#include <uvm/uvm.h>

#include <machine/param.h>
#include <machine/vmparam.h>
#include <machine/mmu.h>
#include <machine/pmap.h>
#include <machine/cpu.h>
#include <machine/cmmc68_mem.h>

#include <m68k/fcode.h>
#include <m68k/m68k.h>
#include <m68k/seglist.h>

/* ------------------------------------------------------------------ */
/* Context helpers (ctx_subr.s) */
extern uint8_t	mmu_ctrl;
void		mmu_set_ctx(u_int);
u_int		mmu_ctx_read_pte(u_int, u_int);
void		mmu_ctx_write_pte(u_int, u_int, u_int);
void		mmu_ctx_copy(u_int, u_int, const uint16_t *, u_int);
void		mmu_ctx_fill(u_int, u_int, u_int, u_int);
void		mmu_bcast_pte(const uint8_t *, u_int, u_int, u_int);

/* Forward declarations of non-MI entry points */
void	pmap_bootstrap1(vaddr_t);
void	pmap_unwire(pmap_t, vaddr_t);
void	pmap_zero_page_area(paddr_t, off_t, size_t);
bool	pmap_pageidlezero(paddr_t);
void	pmap_copy_from_phys(void *, paddr_t, size_t);
void	md_phys_read(void *, paddr_t, size_t);

/* ------------------------------------------------------------------ */

#define	PTW		((volatile uint16_t *)CMMC68_MMU_PTW)
#define	VA_VPN(va)	(((vaddr_t)(va) >> PGSHIFT) & 0xFFF)
#define	PTE_PA(pte)	((paddr_t)((pte) & PTE_PPN) << PGSHIFT)

#define	KVPN0		CMMC68_KVA_VPN			/* 0x700 */
#define	NKPTE		(0x1000 - KVPN0)		/* VPN 0x700-0xFFF */
#define	USER_NPTE	(CMMC68_USER_END >> PGSHIFT)	/* VPN 0x000-0x6FF */
/* Hardware contexts in use; CMMC68_PMAP_NCTX (2..128) lowers it to test stealing */
#ifdef CMMC68_PMAP_NCTX
#define	NCTX		CMMC68_PMAP_NCTX
#else
#define	NCTX		CMMC68_NCONTEXTS
#endif

/* Entries written per masked context switch (bounds IRQ latency) */
#define	PMAP_CTX_CHUNK	64

/* Nesting depth of pmap_zero_page/pmap_copy_page (thread + interrupts) */
#define	PMAP_NSCRATCH	4

/*
 * PTE_EX gates instruction fetches only (MMU rev2), so a mapping gets
 * it only with VM_PROT_EXECUTE.  A fetch from a page without it is a
 * bus error like any other MMU fault; pmap_fault() tells it apart.
 */
#define	PTE_BASE	PTE_M

CTASSERT(USPACE + round_page(MSGBUFSIZE) <= CMMC68_KSTATIC_EXTRA);
CTASSERT(CMMC68_USER_END == VM_MAXUSER_ADDRESS);
CTASSERT(CMMC68_KVA_START == VM_MIN_KERNEL_ADDRESS);
CTASSERT(CMMC68_KVA_START == CMMC68_USER_END);

/* ------------------------------------------------------------------ */

struct pmap kernel_pmap_store;
struct pmap *const kernel_pmap_ptr = &kernel_pmap_store;

/* Repurposed struct pmap (m68k/pmap_motorola.h) fields */
#define	PM_CTX(pm)	((pm)->pm_stfree)	/* MMU context, 0 = none (user) */
#define	PM_STAMP(pm)	((pm)->pm_ptpages)	/* LRU stamp for stealing */

vaddr_t	lwp0uarea;
vaddr_t	virtual_avail;
vaddr_t	virtual_end;

/* Kernel physical placement (from the bootloader's page table) */
paddr_t	kernel_text_pa;		/* PA of KERNBASE (MRAM kernel slot) */
vaddr_t	kernel_data_va;		/* __data_start */
paddr_t	kernel_data_pa;		/* PA of __data_start (SRAM) */
vaddr_t	kernel_static_end;	/* end of the bootloader's static kernel map */

/* VA -> PA inside the static SRAM part of the kernel */
#define	KDATA_VTOP(va)	((paddr_t)((vaddr_t)(va) - kernel_data_va) + \
			    kernel_data_pa)

/* Bootloader handoff (locore.s) */
extern volatile uint32_t cmmc68_image_pa;

/*
 * Lowest and highest physical address managed by UVM.  Nothing in the
 * port reads them, but the shared m68k_machdep.c references the symbols.
 */
paddr_t	avail_start, avail_end;

/* A physical address range [start, end) */
struct pmap_physrange {
	paddr_t	start;
	paddr_t	end;
};
static u_int	pmap_nphysseg;		/* segments given to UVM */

/* Authoritative kernel PTEs for VPN 0x700-0xFFF */
static uint16_t	pmap_kshadow[NKPTE];
static u_int	pmap_kdyn_vpn;		/* first dynamic VPN above the image */
static u_int	pmap_klo_top;		/* 1 + highest low dynamic VPN set */
static u_int	pmap_khi_top;		/* 1 + highest high dynamic VPN set */

/* Contexts */
static struct pmap *pmap_ctx_owner[NCTX];
static uint8_t	pmap_live_ctx[NCTX];	/* broadcast list: 0 + allocated */
static u_int	pmap_nlive;
static u_int	pmap_cur_ctx;		/* context in the control register */
static u_int	pmap_ctx_clock;		/* LRU stamp source */
static u_int	pmap_ctx_steals;

/* Scratch slots (2 pages each) at the top of KVA */
static vaddr_t	pmap_scratch_va;
static volatile u_int pmap_scratch_depth;

/* PV entries */
struct pmap_pv {
	struct pmap_pv	*pv_next;
	struct pmap	*pv_pmap;
	vaddr_t		pv_va;		/* page VA | PV_WIRED */
};
#define	PV_WIRED	0x1
#define	PV_VA(pv)	((pv)->pv_va & ~PAGE_MASK)

static struct pool pmap_pv_pool;
static bool	pmap_initialized;

/* ------------------------------------------------------------------ */
/* Small helpers */

static inline bool
pmap_is_kva(vaddr_t va)
{
	return va >= VM_MIN_KERNEL_ADDRESS && va < VM_MAX_KERNEL_ADDRESS;
}

static inline uint16_t
pmap_mkpte(paddr_t pa, vm_prot_t prot, bool user)
{
	uint16_t pte = PTE_BASE | ((pa >> PGSHIFT) & PTE_PPN);

	if (prot & VM_PROT_WRITE)
		pte |= PTE_RW;
	if (prot & VM_PROT_EXECUTE)
		pte |= PTE_EX;
	if (user)
		pte |= PTE_U;
	return pte;
}

static inline struct vm_page_md *
pmap_pa_to_md(paddr_t pa)
{
	struct vm_page *pg;

	if (!pmap_initialized)
		return NULL;
	pg = PHYS_TO_VM_PAGE(pa);
	return pg != NULL ? VM_PAGE_TO_MD(pg) : NULL;
}

/* Kernel PTEs: shadow + broadcast to every live context */
static inline uint16_t
pmap_kpte_get(vaddr_t va)
{
	return pmap_kshadow[VA_VPN(va) - KVPN0];
}

static void
pmap_kpte_set(vaddr_t va, uint16_t pte)
{
	u_int vpn = VA_VPN(va);

	KASSERT(va >= VM_MIN_KERNEL_ADDRESS && va < virtual_end);
	KASSERT(vpn < CMMC68_KERN_VPN || vpn >= pmap_kdyn_vpn);
	pmap_kshadow[vpn - KVPN0] = pte;
	if (vpn < CMMC68_KERN_VPN) {
		if (vpn >= pmap_klo_top)
			pmap_klo_top = vpn + 1;
	} else if (vpn >= pmap_khi_top)
		pmap_khi_top = vpn + 1;
	mmu_bcast_pte(pmap_live_ctx, pmap_nlive, vpn, pte);
}

/* User PTEs: in the pmap's own hardware context */
static inline uint16_t
pmap_upte_get(pmap_t pm, u_int vpn)
{
	u_int ctx = PM_CTX(pm);

	if (ctx == 0)
		return PTE_INVALID;
	if (ctx == pmap_cur_ctx)
		return PTW[vpn];
	return (uint16_t)mmu_ctx_read_pte(ctx, vpn);
}

static inline void
pmap_upte_set(pmap_t pm, u_int vpn, uint16_t pte)
{
	u_int ctx = PM_CTX(pm);

	KASSERT(ctx != 0);
	if (ctx == pmap_cur_ctx)
		PTW[vpn] = pte;
	else
		mmu_ctx_write_pte(ctx, vpn, pte);
}

/* Any pmap */
static inline uint16_t
pmap_pte_get(pmap_t pm, vaddr_t va)
{
	if (pm == pmap_kernel())
		return pmap_kpte_get(va);
	return pmap_upte_get(pm, VA_VPN(va));
}

static inline void
pmap_pte_set(pmap_t pm, vaddr_t va, uint16_t pte)
{
	if (pm == pmap_kernel())
		pmap_kpte_set(va, pte);
	else
		pmap_upte_set(pm, VA_VPN(va), pte);
}

/* ------------------------------------------------------------------ */
/* PV lists */

/* Unlink the PV entry for (pm, va); returns it (or NULL). */
static struct pmap_pv *
pmap_pv_unlink(struct vm_page_md *md, pmap_t pm, vaddr_t va)
{
	struct pmap_pv *pv, **pvp;

	for (pvp = &md->mdpg_pvlist; (pv = *pvp) != NULL; pvp = &pv->pv_next) {
		if (pv->pv_pmap == pm && PV_VA(pv) == va) {
			*pvp = pv->pv_next;
			return pv;
		}
	}
	return NULL;
}

static struct pmap_pv *
pmap_pv_find(struct vm_page_md *md, pmap_t pm, vaddr_t va)
{
	struct pmap_pv *pv;

	for (pv = md->mdpg_pvlist; pv != NULL; pv = pv->pv_next)
		if (pv->pv_pmap == pm && PV_VA(pv) == va)
			return pv;
	return NULL;
}

/*
 * Remove the (valid) mapping pte at va from pm: invalidate the PTE,
 * fix the statistics and free the PV entry of a managed page.
 */
static void
pmap_remove_mapping(pmap_t pm, vaddr_t va, uint16_t pte)
{
	struct vm_page_md *md;
	struct pmap_pv *pv;

	pmap_pte_set(pm, va, PTE_INVALID);
	pm->pm_stats.resident_count--;

	md = pmap_pa_to_md(PTE_PA(pte));
	if (md == NULL)
		return;
	pv = pmap_pv_unlink(md, pm, va);
	if (pv == NULL)
		return;		/* e.g. a pmap_kenter_pa mapping */
	if (pv->pv_va & PV_WIRED)
		pm->pm_stats.wired_count--;
	pool_put(&pmap_pv_pool, pv);
}

/* Clear PTE_RW on every mapping of a managed page. */
static void
pmap_pv_write_protect(struct vm_page_md *md)
{
	struct pmap_pv *pv;
	uint16_t pte;

	for (pv = md->mdpg_pvlist; pv != NULL; pv = pv->pv_next) {
		pte = pmap_pte_get(pv->pv_pmap, PV_VA(pv));
		if ((pte & (PTE_M | PTE_RW)) == (PTE_M | PTE_RW))
			pmap_pte_set(pv->pv_pmap, PV_VA(pv), pte & ~PTE_RW);
	}
}

/*
 * Remove every mapping of a managed page; with keep_wired, wired ones
 * stay.  Returns true if any wired mapping remains.
 */
static bool
pmap_pv_remove_all(struct vm_page_md *md, bool keep_wired)
{
	struct pmap_pv *pv, *next;
	bool wired_left = false;
	uint16_t pte;

	for (pv = md->mdpg_pvlist; pv != NULL; pv = next) {
		next = pv->pv_next;
		if (keep_wired && (pv->pv_va & PV_WIRED)) {
			wired_left = true;
			continue;
		}
		pte = pmap_pte_get(pv->pv_pmap, PV_VA(pv));
		if (pte & PTE_M) {
			/* unlinks and frees pv */
			pmap_remove_mapping(pv->pv_pmap, PV_VA(pv), pte);
		} else {
			/* should not happen; drop the stale entry */
			(void)pmap_pv_unlink(md, pv->pv_pmap, PV_VA(pv));
			pool_put(&pmap_pv_pool, pv);
		}
	}
	return wired_left;
}

/* ------------------------------------------------------------------ */
/* MMU contexts */

static void
pmap_live_add(u_int ctx)
{
	int s = splhigh();

	pmap_live_ctx[pmap_nlive++] = ctx;
	splx(s);
}

static void
pmap_live_del(u_int ctx)
{
	u_int i;
	int s = splhigh();

	for (i = 0; i < pmap_nlive; i++) {
		if (pmap_live_ctx[i] == ctx) {
			pmap_live_ctx[i] = pmap_live_ctx[--pmap_nlive];
			break;
		}
	}
	splx(s);
}

/*
 * Prepare a free context for use: refresh its dynamic kernel VA from
 * the shadow and clear its user half.  The context is already on the
 * broadcast list, so a kernel PTE change made between two chunks
 * reaches it directly and the following chunk copies the updated
 * shadow; each chunk is atomic with respect to interrupts.
 */
static void
pmap_ctx_copy_kva(u_int ctx, u_int vpn, const volatile u_int *topp)
{
	u_int n;

	/* *topp is re-read: it may grow between chunks */
	for (; vpn < *topp; vpn += n) {
		n = MIN(PMAP_CTX_CHUNK, *topp - vpn);
		mmu_ctx_copy(ctx, vpn, &pmap_kshadow[vpn - KVPN0], n);
	}
}

static void
pmap_ctx_init(u_int ctx)
{
	u_int vpn, n;

	pmap_ctx_copy_kva(ctx, KVPN0, &pmap_klo_top);
	pmap_ctx_copy_kva(ctx, pmap_kdyn_vpn, &pmap_khi_top);
	for (vpn = 0; vpn < USER_NPTE; vpn += n) {
		n = MIN(PMAP_CTX_CHUNK, USER_NPTE - vpn);
		mmu_ctx_fill(ctx, vpn, PTE_INVALID, n);
	}
}

/*
 * FPU page.  The MC68882's registers are mapped supervisor-only in
 * every context by the static I/O map.  User mode may reach them in at
 * most one context at a time, that of the LWP that owns the 68882
 * (fpu_periph.c): pmap_fpu_grant() sets the user bit there.  All of this runs
 * at splhigh().
 */
static u_int	pmap_fpu_ctx;		/* context with the user bit, or 0 */

void
pmap_fpu_revoke(void)
{
	int s = splhigh();
	u_int ctx = pmap_fpu_ctx;

	if (ctx != 0) {
		if (ctx == pmap_cur_ctx)
			PTW[CMMC68_FPU_VPN] &= ~PTE_U;
		else
			mmu_ctx_write_pte(ctx, CMMC68_FPU_VPN,
			    mmu_ctx_read_pte(ctx, CMMC68_FPU_VPN) & ~PTE_U);
		pmap_fpu_ctx = 0;
	}
	splx(s);
}

/* Let user mode reach the FPU page in the current context only. */
void
pmap_fpu_grant(void)
{
	int s = splhigh();

	KASSERT(pmap_cur_ctx != 0);
	if (pmap_fpu_ctx != pmap_cur_ctx) {
		pmap_fpu_revoke();
		PTW[CMMC68_FPU_VPN] |= PTE_U;
		pmap_fpu_ctx = pmap_cur_ctx;
	}
	splx(s);
}

bool
pmap_fpu_granted(void)
{
	return pmap_fpu_ctx != 0 && pmap_fpu_ctx == pmap_cur_ctx;
}

static void
pmap_ctx_free(pmap_t pm)
{
	u_int ctx = PM_CTX(pm);

	KASSERT(ctx != 0 && pmap_ctx_owner[ctx] == pm);
	if (ctx == pmap_fpu_ctx)
		pmap_fpu_revoke();	/* the owner faults again in its next context */
	if (ctx == pmap_cur_ctx) {
		int s = splhigh();
		pmap_cur_ctx = 0;
		mmu_set_ctx(0);
		splx(s);
	}
	pmap_live_del(ctx);
	pmap_ctx_owner[ctx] = NULL;
	PM_CTX(pm) = 0;
}

/* Take the least recently activated context that can be given up. */
static u_int
pmap_ctx_steal(void)
{
	struct pmap *victim = NULL, *pm;
	u_int ctx, best = 0;

	for (ctx = 1; ctx < NCTX; ctx++) {
		pm = pmap_ctx_owner[ctx];
		if (pm == NULL || ctx == pmap_cur_ctx ||
		    pm->pm_stats.wired_count != 0)
			continue;
		if (victim == NULL ||
		    (int)(PM_STAMP(pm) - PM_STAMP(victim)) < 0) {
			victim = pm;
			best = ctx;
		}
	}
	if (victim == NULL)
		panic("pmap: no MMU context can be stolen");

	pmap_ctx_steals++;
	pmap_remove(victim, VM_MIN_ADDRESS, VM_MAXUSER_ADDRESS);
	pmap_ctx_free(victim);
	return best;
}

static void
pmap_ctx_alloc(pmap_t pm)
{
	u_int ctx;

	KASSERT(pm != pmap_kernel() && PM_CTX(pm) == 0);
	for (ctx = 1; ctx < NCTX; ctx++)
		if (pmap_ctx_owner[ctx] == NULL)
			break;
	if (ctx == NCTX)
		ctx = pmap_ctx_steal();

	pmap_ctx_owner[ctx] = pm;
	PM_CTX(pm) = ctx;
	pmap_live_add(ctx);
	pmap_ctx_init(ctx);
}

/*
 * Temporarily make a live pmap's context current, for bulk work on a
 * pmap that is not active (exit, stealing, fork COW).  Safe because a
 * live context's kernel half is complete, so normal kernel code (and
 * interrupts) can run in it.  Returns the context to go back to.
 */
static u_int
pmap_ctx_borrow(pmap_t pm)
{
	u_int prev = pmap_cur_ctx;
	int s;

	KASSERT(PM_CTX(pm) != 0);
	if (PM_CTX(pm) != prev) {
		s = splhigh();
		pmap_cur_ctx = PM_CTX(pm);
		mmu_set_ctx(pmap_cur_ctx);
		splx(s);
	}
	return prev;
}

static void
pmap_ctx_return(u_int prev)
{
	int s;

	if (prev != pmap_cur_ctx) {
		s = splhigh();
		pmap_cur_ctx = prev;
		mmu_set_ctx(prev);
		splx(s);
	}
}

/* ------------------------------------------------------------------ */
/* Bootstrap */

/*
 * Called from locore.s (MMU on, context 0, BSS cleared) with the end of
 * the kernel image.  Derive the kernel's placement from the page table
 * the bootloader built and carve out the lwp0 u-area.
 */
void
pmap_bootstrap1(vaddr_t kend)
{
	extern char __data_start[];
	vaddr_t kend_r = m68k_round_page(kend);

	kernel_text_pa = PTE_PA(PTW[CMMC68_KERN_VPN]);
	kernel_data_va = (vaddr_t)__data_start;
	kernel_data_pa = PTE_PA(PTW[VA_VPN(kernel_data_va)]);
	kernel_static_end = kend_r + CMMC68_KSTATIC_EXTRA;

	/* lwp0 u-area directly after the kernel (static SRAM map) */
	lwp0uarea = kend_r;
	virtual_avail = kend_r + USPACE;

	kernel_pmap_store.pm_count = 1;
	PM_CTX(&kernel_pmap_store) = 0;
}

/*
 * Is there RAM at pa?  Map the page at a scratch VA and read one byte:
 * nothing answers at an unpopulated address, so the read ends in a bus
 * error, which buserr10 (locore.s) hands to badaddr_read() instead of
 * treating it as a page fault because nofault is set.  The page is only
 * read, so the contents of MRAM and of the running kernel are untouched.
 */
static bool
pmap_ram_probe(paddr_t pa)
{
	u_int vpn = VA_VPN(pmap_scratch_va);
	bool bad;

	PTW[vpn] = pmap_mkpte(pa, VM_PROT_READ, false);
	bad = badaddr_read((void *)pmap_scratch_va, 1, NULL);
	PTW[vpn] = PTE_INVALID;
	return !bad;
}

/*
 * Give [start, end) to UVM, less whatever part of it is in one of the
 * reserved ranges.
 */
static void
pmap_physload(paddr_t start, paddr_t end, const struct pmap_physrange *resv,
    u_int nresv)
{
	u_int i;

	for (i = 0; i < nresv; i++) {
		if (resv[i].end <= start || resv[i].start >= end)
			continue;
		if (start < resv[i].start)
			pmap_physload(start, resv[i].start, &resv[i + 1],
			    nresv - i - 1);
		if (resv[i].end < end)
			pmap_physload(resv[i].end, end, &resv[i + 1],
			    nresv - i - 1);
		return;
	}

	if (pmap_nphysseg == VM_PHYSSEG_MAX)
		return;
	pmap_nphysseg++;
	uvm_page_physload(atop(start), atop(end), atop(start), atop(end),
	    VM_FREELIST_DEFAULT);
	physmem += atop(end - start);
	if (avail_end == 0 || start < avail_start)
		avail_start = start;
	if (end > avail_end)
		avail_end = end;
}

/*
 * Find the RAM and give the free part of it to UVM.
 *
 * Neither the bootloader nor the monitor says how much memory there is,
 * so every CMMC68_RAM_PROBE_STEP (256 KB) of the physical address space
 * below the I/O space is probed.  Each run of populated steps becomes
 * an entry of phys_seg_list[] (which is what /dev/mem allows access to,
 * see mm_md_physacc_regular()), and goes to UVM except for:
 *   - the MRAM image slots (the bootloader, the kernel's text and .data
 *     image and the root images), or all of MRAM if the residue past
 *     the slots is not to be used as page memory;
 *   - the SRAM holding the kernel's .data/.bss, the lwp0 u-area and the
 *     message buffer.
 * physmem counts the pages given to UVM.
 */
static void
pmap_ram_init(void)
{
	const struct pmap_physrange resv[] = {
		{ CMMC68_MRAM_PA,
#if CMMC68_MRAM_FREE_TO_UVM
		  cmmc68_image_pa + MRAM_FREE_OFF
#else
		  CMMC68_MRAM_PA + CMMC68_MRAM_SIZE
#endif
		},
		{ kernel_data_pa, KDATA_VTOP(kernel_static_end) },
	};
	paddr_t pa, start = 0;
	bool inrun = false;
	u_int nseg = 0;

	for (pa = 0; pa <= CMMC68_RAM_PROBE_END; pa += CMMC68_RAM_PROBE_STEP) {
		if (pa < CMMC68_RAM_PROBE_END && pmap_ram_probe(pa)) {
			if (!inrun) {
				start = pa;
				inrun = true;
			}
			continue;
		}
		if (!inrun)
			continue;
		inrun = false;
		if (nseg == VM_PHYSSEG_MAX)
			continue;	/* absurdly fragmented: ignore */
		phys_seg_list[nseg].ps_start = start;
		phys_seg_list[nseg].ps_end = pa;
		nseg++;
		pmap_physload(start, pa, resv, __arraycount(resv));
	}
}

/*
 * Second stage, after vec_init.  Sets up the message buffer, the
 * kernel PTE shadow and context 0, and registers physical memory.
 */
void *
pmap_bootstrap2(void)
{
	vaddr_t va;
	u_int i;

	uvmexp.pagesize = NBPG;
	uvm_md_init();

	/* Message buffer, inside the static SRAM map (see CTASSERT) */
	va = virtual_avail;
	virtual_avail += m68k_round_page(MSGBUFSIZE);
	initmsgbuf((void *)va, m68k_round_page(MSGBUFSIZE));

	/*
	 * Everything else in KVA is dynamic.  UVM gets the whole range
	 * from the bottom; pmap_init() takes the static image back out.
	 */
	virtual_avail = VM_MIN_KERNEL_ADDRESS;
	pmap_kdyn_vpn = VA_VPN(kernel_static_end);
	pmap_klo_top = KVPN0;
	pmap_khi_top = pmap_kdyn_vpn;

	/* Scratch slots at the very top of KVA, outside UVM's range */
	virtual_end = VM_MAX_KERNEL_ADDRESS - PMAP_NSCRATCH * 2 * PAGE_SIZE;
	pmap_scratch_va = virtual_end;

	/*
	 * Kernel PTE shadow from context 0.  The bootloader cleared the
	 * dynamic range in every context.
	 */
	for (i = 0; i < NKPTE; i++)
		pmap_kshadow[i] = PTW[KVPN0 + i];

	/* Context 0: drop the bootloader's self-map from the user half */
	for (i = 0; i < USER_NPTE; i++)
		PTW[i] = PTE_INVALID;

	pmap_ctx_owner[0] = pmap_kernel();
	pmap_live_ctx[0] = 0;
	pmap_nlive = 1;
	pmap_cur_ctx = 0;

	/* Physical memory (needs the scratch slots and vec_init) */
	pmap_ram_init();

	/* lwp0 */
	memset((void *)lwp0uarea, 0, USPACE);
	uvm_lwp_setuarea(&lwp0, lwp0uarea);
	curlwp = &lwp0;

	return (void *)lwp0uarea;
}

void
pmap_init(void)
{
	vaddr_t va;

	/*
	 * SFC/DFC = user data so copyin/copyout can use "moves".
	 */
	setsfc(FC_USERD);
	setdfc(FC_USERD);

	/*
	 * kernel_map spans all of KVA, so take the static kernel image
	 * out of it before anything else is allocated.  So far only the
	 * boot-time page array and the kmem arena have been placed, both
	 * at the bottom; this fails if they reached KERNBASE.
	 */
	va = CMMC68_KERNBASE;
	if (uvm_map(kernel_map, &va, kernel_static_end - CMMC68_KERNBASE,
	    NULL, UVM_UNKNOWN_OFFSET, 0,
	    UVM_MAPFLAG(UVM_PROT_ALL, UVM_PROT_ALL, UVM_INH_NONE,
	    UVM_ADV_RANDOM, UVM_FLAG_FIXED | UVM_FLAG_NOMERGE)) != 0)
		panic("pmap_init: cannot reserve the kernel image in kernel_map");

	pool_init(&pmap_pv_pool, sizeof(struct pmap_pv), 0, 0, 0,
	    "pmappv", NULL, IPL_VM);
	pmap_initialized = true;
}

void
pmap_virtual_space(vaddr_t *startp, vaddr_t *endp)
{
	*startp = virtual_avail;
	*endp = virtual_end;
}

/* ------------------------------------------------------------------ */
/* pmap lifecycle */

pmap_t
pmap_create(void)
{
	struct pmap *pm;

	pm = kmem_zalloc(sizeof(*pm), KM_SLEEP);
	pm->pm_count = 1;
	PM_CTX(pm) = 0;		/* context allocated on first use */
	return pm;
}

void
pmap_destroy(pmap_t pm)
{
	if (--pm->pm_count > 0)
		return;

	KASSERT(pm != pmap_kernel());
	if (PM_CTX(pm) != 0) {
		if (pm->pm_stats.resident_count != 0)
			pmap_remove(pm, VM_MIN_ADDRESS, VM_MAXUSER_ADDRESS);
		pmap_ctx_free(pm);
	}
	kmem_free(pm, sizeof(*pm));
}

void
pmap_reference(pmap_t pm)
{
	pm->pm_count++;
}

void
pmap_activate(struct lwp *l)
{
	struct pmap *pm = l->l_proc->p_vmspace->vm_map.pmap;
	u_int ctx;
	int s;

	if (pm == pmap_kernel()) {
		ctx = 0;
	} else {
		if (PM_CTX(pm) == 0)
			pmap_ctx_alloc(pm);
		ctx = PM_CTX(pm);
		PM_STAMP(pm) = ++pmap_ctx_clock;
	}

	/*
	 * LWPs that share an address space (threads, a vfork child)
	 * share the context too: only the one that owns the 68882 may
	 * run with the FPU page open.
	 */
	if (__predict_false(pmap_fpu_ctx != 0) && ctx == pmap_fpu_ctx &&
	    l != fpu_lwp)
		pmap_fpu_revoke();

	if (ctx != pmap_cur_ctx) {
		s = splhigh();
		pmap_cur_ctx = ctx;
		mmu_set_ctx(ctx);
		splx(s);
	}
}

void
pmap_deactivate(struct lwp *l)
{
	/* Nothing: the context stays loaded until the next activate. */
}

/* ------------------------------------------------------------------ */
/* Mappings */

int
pmap_enter(pmap_t pm, vaddr_t va, paddr_t pa, vm_prot_t prot, u_int flags)
{
	bool kernel = (pm == pmap_kernel());
	bool wired = (flags & PMAP_WIRED) != 0;
	struct vm_page_md *md;
	struct pmap_pv *pv;
	uint16_t opte, npte;

	va = trunc_page(va);
	if (kernel)
		KASSERT(pmap_is_kva(va));
	else
		KASSERT(va < VM_MAXUSER_ADDRESS);

	npte = pmap_mkpte(pa, prot, !kernel);

	md = pmap_pa_to_md(pa);
	if (md != NULL) {
		md->mdpg_attrs |= PMAP_ATTR_REF;
		if (flags & VM_PROT_WRITE)
			md->mdpg_attrs |= PMAP_ATTR_MOD;
		/* Write-detect: writable only once the page is dirty */
		if ((md->mdpg_attrs & PMAP_ATTR_MOD) == 0)
			npte &= ~PTE_RW;
	}

	if (!kernel && PM_CTX(pm) == 0)
		pmap_ctx_alloc(pm);

	opte = pmap_pte_get(pm, va);
	if (opte & PTE_M) {
		if ((opte & PTE_PPN) == (npte & PTE_PPN)) {
			/* Same page: protection and/or wiring change */
			if (md != NULL &&
			    (pv = pmap_pv_find(md, pm, va)) != NULL) {
				if (wired && !(pv->pv_va & PV_WIRED)) {
					pv->pv_va |= PV_WIRED;
					pm->pm_stats.wired_count++;
				}
			}
			pmap_pte_set(pm, va, npte);
			return 0;
		}
		pmap_remove_mapping(pm, va, opte);
	}

	if (md != NULL) {
		pv = pool_get(&pmap_pv_pool, PR_NOWAIT);
		if (pv == NULL) {
			if (flags & PMAP_CANFAIL)
				return ENOMEM;
			panic("pmap_enter: out of PV entries");
		}
		pv->pv_pmap = pm;
		pv->pv_va = va | (wired ? PV_WIRED : 0);
		pv->pv_next = md->mdpg_pvlist;
		md->mdpg_pvlist = pv;
		if (wired)
			pm->pm_stats.wired_count++;
	}
	pm->pm_stats.resident_count++;

	pmap_pte_set(pm, va, npte);
	return 0;
}

void
pmap_remove(pmap_t pm, vaddr_t sva, vaddr_t eva)
{
	vaddr_t va;
	uint16_t pte;
	u_int prev;

	sva = trunc_page(sva);
	if (pm == pmap_kernel()) {
		KASSERT(pmap_is_kva(sva));
		for (va = sva; va < eva; va += PAGE_SIZE) {
			pte = pmap_kpte_get(va);
			if (pte & PTE_M)
				pmap_remove_mapping(pm, va, pte);
		}
		return;
	}

	if (PM_CTX(pm) == 0)
		return;		/* nothing is mapped */
	if (eva > VM_MAXUSER_ADDRESS)
		eva = VM_MAXUSER_ADDRESS;
	prev = pmap_ctx_borrow(pm);
	for (va = sva; va < eva && pm->pm_stats.resident_count > 0;
	    va += PAGE_SIZE) {
		pte = PTW[VA_VPN(va)];
		if (pte & PTE_M)
			pmap_remove_mapping(pm, va, pte);
	}
	pmap_ctx_return(prev);
}

void
pmap_protect(pmap_t pm, vaddr_t sva, vaddr_t eva, vm_prot_t prot)
{
	vaddr_t va;
	uint16_t pte, keep = ~0;
	u_int prev;

	if ((prot & VM_PROT_READ) == 0) {
		pmap_remove(pm, sva, eva);
		return;
	}
	/*
	 * Only ever takes permissions away: what is added comes with the
	 * next fault (a write needs the modified-bit emulation, and a
	 * fetch gets PTE_EX through pmap_fault()).
	 */
	if ((prot & VM_PROT_WRITE) == 0)
		keep &= ~PTE_RW;
	if ((prot & VM_PROT_EXECUTE) == 0)
		keep &= ~PTE_EX;
	if (keep == (uint16_t)~0)
		return;

	if (pm == pmap_kernel()) {
		for (va = trunc_page(sva); va < eva; va += PAGE_SIZE) {
			pte = pmap_kpte_get(va);
			if ((pte & PTE_M) != 0 && (pte & keep) != pte)
				pmap_kpte_set(va, pte & keep);
		}
		return;
	}

	if (PM_CTX(pm) == 0)
		return;
	if (eva > VM_MAXUSER_ADDRESS)
		eva = VM_MAXUSER_ADDRESS;
	prev = pmap_ctx_borrow(pm);
	for (va = trunc_page(sva); va < eva; va += PAGE_SIZE) {
		pte = PTW[VA_VPN(va)];
		if ((pte & PTE_M) != 0 && (pte & keep) != pte)
			PTW[VA_VPN(va)] = pte & keep;
	}
	pmap_ctx_return(prev);
}

/*
 * Page fault, from trap().  The shared trap code only knows read and
 * write faults, and the MMU does not say why it refused an access.  But
 * a read fault on a page that is mapped can only be an instruction
 * fetch from a page without PTE_EX: tell UVM so.  It then either
 * refuses (the map entry is not executable: SIGSEGV) or enters the page
 * again with VM_PROT_EXECUTE (the entry became executable after the
 * page was mapped).  Without this the fault would be "resolved" by
 * entering the same mapping, and taken again, forever.
 */
int
pmap_fault(struct vm_map *map, vaddr_t va, vm_prot_t ftype)
{
	uint16_t pte;

	if (ftype == VM_PROT_READ &&
	    (map != kernel_map || va >= VM_MIN_KERNEL_ADDRESS)) {
		pte = pmap_pte_get(vm_map_pmap(map), va);
		if ((pte & (PTE_M | PTE_EX)) == PTE_M)
			ftype = VM_PROT_EXECUTE;
	}
	return uvm_fault(map, va, ftype);
}

bool
pmap_extract(pmap_t pm, vaddr_t va, paddr_t *pap)
{
	uint16_t pte;

	if (pm == pmap_kernel()) {
		if (va < VM_MIN_KERNEL_ADDRESS)
			return false;
		pte = pmap_kpte_get(va);		/* kernel VA and I/O */
	} else {
		if (va >= VM_MAXUSER_ADDRESS)
			return false;
		pte = pmap_upte_get(pm, VA_VPN(va));
	}
	if ((pte & PTE_M) == 0)
		return false;
	if (pap != NULL)
		*pap = PTE_PA(pte) | (va & PAGE_MASK);
	return true;
}

void
pmap_unwire(pmap_t pm, vaddr_t va)
{
	struct vm_page_md *md;
	struct pmap_pv *pv;
	uint16_t pte;

	pte = pmap_pte_get(pm, trunc_page(va));
	if ((pte & PTE_M) == 0)
		return;
	md = pmap_pa_to_md(PTE_PA(pte));
	if (md == NULL)
		return;
	pv = pmap_pv_find(md, pm, trunc_page(va));
	if (pv != NULL && (pv->pv_va & PV_WIRED)) {
		pv->pv_va &= ~PV_WIRED;
		pm->pm_stats.wired_count--;
	}
}

/*
 * Every PTE change is written straight to the MMU, so there is nothing
 * to flush.
 */
void
pmap_update(pmap_t pm __unused)
{
}

void
pmap_copy(pmap_t dst_pmap, pmap_t src_pmap, vaddr_t dst_addr, vsize_t len,
    vaddr_t src_addr)
{
	/* Optional; fork relies on COW faults instead. */
}

/* ------------------------------------------------------------------ */
/* Unmanaged kernel mappings */

void
pmap_kenter_pa(vaddr_t va, paddr_t pa, vm_prot_t prot, u_int flags)
{
	KASSERT(pmap_is_kva(va));
	pmap_kpte_set(trunc_page(va), pmap_mkpte(pa, prot, false));
}

void
pmap_kremove(vaddr_t va, vsize_t size)
{
	vaddr_t end = va + size;

	KASSERT(pmap_is_kva(va));
	for (va = trunc_page(va); va < end; va += PAGE_SIZE)
		pmap_kpte_set(va, PTE_INVALID);
}

/* ------------------------------------------------------------------ */
/* Page-level operations */

void
pmap_page_protect(struct vm_page *pg, vm_prot_t prot)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);

	if (prot & VM_PROT_WRITE)
		return;
	if (prot & (VM_PROT_READ | VM_PROT_EXECUTE))
		pmap_pv_write_protect(md);
	else
		(void)pmap_pv_remove_all(md, false);
}

bool
pmap_clear_modify(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);
	bool rv = (md->mdpg_attrs & PMAP_ATTR_MOD) != 0;

	md->mdpg_attrs &= ~PMAP_ATTR_MOD;
	if (rv)
		pmap_pv_write_protect(md);	/* next write faults */
	return rv;
}

bool
pmap_clear_reference(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);
	bool rv = (md->mdpg_attrs & PMAP_ATTR_REF) != 0;

	if (!rv)
		return false;
	md->mdpg_attrs &= ~PMAP_ATTR_REF;
	/*
	 * Drop the non-wired mappings so the next access refaults and
	 * sets PMAP_ATTR_REF again.  A page with wired mappings is in
	 * use by definition.
	 */
	if (pmap_pv_remove_all(md, true))
		md->mdpg_attrs |= PMAP_ATTR_REF;
	return rv;
}

bool
pmap_is_modified(struct vm_page *pg)
{
	return (VM_PAGE_TO_MD(pg)->mdpg_attrs & PMAP_ATTR_MOD) != 0;
}

bool
pmap_is_referenced(struct vm_page *pg)
{
	return (VM_PAGE_TO_MD(pg)->mdpg_attrs & PMAP_ATTR_REF) != 0;
}

/*
 * Scratch mappings for page zero/copy.  Slots nest LIFO (thread level,
 * then interrupts), so a simple depth counter suffices.  The PTEs are
 * written only in the current context: no context switch can happen
 * while a slot is in use.
 */
static vaddr_t
pmap_scratch_get(paddr_t dst, paddr_t src)
{
	vaddr_t va;
	u_int d;
	int s;

	s = splhigh();
	d = pmap_scratch_depth++;
	splx(s);
	KASSERT(d < PMAP_NSCRATCH);

	va = pmap_scratch_va + d * 2 * PAGE_SIZE;
	if (dst != (paddr_t)-1)
		PTW[VA_VPN(va)] = pmap_mkpte(dst, VM_PROT_READ | VM_PROT_WRITE,
		    false);
	if (src != (paddr_t)-1)
		PTW[VA_VPN(va) + 1] = pmap_mkpte(src, VM_PROT_READ, false);
	return va;
}

static void
pmap_scratch_put(vaddr_t va)
{
	int s;

	PTW[VA_VPN(va)] = PTE_INVALID;
	PTW[VA_VPN(va) + 1] = PTE_INVALID;
	s = splhigh();
	pmap_scratch_depth--;
	splx(s);
}

void
pmap_zero_page(paddr_t pa)
{
	vaddr_t va = pmap_scratch_get(pa, (paddr_t)-1);

	memset((void *)va, 0, PAGE_SIZE);
	pmap_scratch_put(va);
}

void
pmap_zero_page_area(paddr_t pa, off_t off, size_t size)
{
	vaddr_t va = pmap_scratch_get(pa, (paddr_t)-1);

	memset((char *)va + off, 0, size);
	pmap_scratch_put(va);
}

bool
pmap_pageidlezero(paddr_t pa)
{
	pmap_zero_page(pa);
	return true;
}

void
pmap_copy_page(paddr_t src, paddr_t dst)
{
	vaddr_t va = pmap_scratch_get(dst, src);

	memcpy((void *)va, (void *)(va + PAGE_SIZE), PAGE_SIZE);
	pmap_scratch_put(va);
}

/*
 * Copy from physical memory to kernel VA a page at a time through a
 * scratch slot.  md(4) reads the root image in MRAM this way
 * (MEMORY_DISK_PHYS), so the image needs no permanent KVA.
 */
void
pmap_copy_from_phys(void *dst, paddr_t src, size_t len)
{
	char *d = dst;
	vaddr_t va;
	size_t off, n;

	while (len > 0) {
		off = src & PAGE_MASK;
		n = MIN(len, PAGE_SIZE - off);
		va = pmap_scratch_get((paddr_t)-1, trunc_page(src));
		memcpy(d, (char *)va + PAGE_SIZE + off, n);
		pmap_scratch_put(va);
		d += n;
		src += n;
		len -= n;
	}
}

void
md_phys_read(void *dst, paddr_t src, size_t len)
{
	pmap_copy_from_phys(dst, src, len);
}

/*
 * Device mmap cookie (page frame number) to physical address.
 */
paddr_t
pmap_phys_address(paddr_t cookie)
{
	return m68k_ptob(cookie);
}
