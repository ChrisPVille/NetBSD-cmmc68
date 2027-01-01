/*	$NetBSD: pmap.c,v 1.2 2026/12/14 00:00:00 cmmc68 Exp $	*/

/*
 * Copyright (c) 2024 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * pmap module for CMMC68 with its custom MMU (<machine/mmu.h>).
 *
 * Hardware model
 * --------------
 * The MMU holds a complete table of 4096 entries for each of 128
 * contexts.  A supervisor cycle is translated by context 0 (a data
 * cycle) or context 1 (a program cycle: opcodes, extension words,
 * PC-relative operands) whatever
 * the control register holds; a user cycle, and a "moves" with a user
 * function code, by the register's context.  The CPU reads and writes
 * the table of the register's context through the window at
 * CMMC68_MMU_PTW.
 *
 *   context 0      the kernel: its own 16 MB, of which it uses
 *                  [KERNBASE, VM_MAX_KERNEL_ADDRESS) and the I/O space
 *                  above that, identity mapped by the bootloader
 *   context 1      the kernel's text, at the addresses it is linked
 *                  at, and the monitor's ROM and SRAM: built by the
 *                  bootloader and never changed.  Text is not mapped
 *                  in context 0, so its addresses there are dynamic
 *                  KVA like any other (the kernel must not read its
 *                  text as data: no jump tables, see conf/CMMC68)
 *   contexts 2-127 user pmaps, allocated on demand, stolen LRU when
 *                  all are in use (a stolen pmap simply loses its
 *                  non-wired mappings and refaults them)
 *
 * So the kernel and a process do not share an address space: a
 * kernel address and a user address may be the same number.  The
 * kernel reaches user memory with moves (m68k/m68k/copy.s; SFC and DFC
 * are set to user data once, in pmap_init()), and a fault says whose
 * address it is by its function code (buserr10 in locore.s, and
 * KDFAULT() in the shared trap()).
 *
 * The PTEs live only in the hardware: there are no software page
 * tables and no per-process PTE memory, so the number of processes is
 * not limited by the pmap.  Reverse mappings are kept in PV lists
 * hanging off struct vm_page_md.  The same records are on a second
 * list, that of their pmap: with no table of its own to look at, that
 * is how a pmap knows what it maps without reading 4096 entries
 * through the window (pmap_remove_all(), for exit and exec).
 *
 * The window
 * ----------
 * pmap_window_ctx is the pmap's copy of the control register (the
 * register reads back, but the copy and the order it is written in are
 * what pmap_ctx_load() relies on).  At
 * rest it holds the context of the process that is running, because
 * that is what user cycles and moves use.  Code that wants another
 * table points the register at it and puts it back (pmap_window(),
 * pmap_window_done()), and since the kernel's own cycles do not depend
 * on the register, it does so with interrupts enabled.  An interrupt
 * handler that maps something or looks an address up (pmap_kenter_pa(),
 * pmap_extract(), the scratch slots) does the same and leaves the
 * register as it found it; see pmap_ctx_load() for why that is safe.
 *
 * A context that is free has no valid entry: every mapping of a pmap
 * is removed before its context is given up.  The table of a context
 * that has never been used holds whatever the SRAM held at power-up
 * and is cleared when the context is first allocated.
 *
 * Referenced and modified
 * -----------------------
 * The card has neither bit and never writes an entry.  A page's state
 * is in mdpg_attrs, and comes from faults:
 *
 *  - Modified.  PTE_RW is in an entry only while the page is known to
 *    be modified.  A mapping that may be written while the page is not
 *    has PTE_WANTW in its place: the first write is a bus error, and
 *    pmap_fault() notes Modified, puts PTE_RW there and lets the
 *    instruction run again.  A page entered because of a write (zero
 *    fill, copy on write: nearly all of them) is modified from the
 *    start, and so is one the kernel maps writable for itself.
 *    pmap_clear_modify() turns PTE_RW back into PTE_WANTW.
 *
 *  - Referenced.  A page is referenced when it is entered because of
 *    an access.  pmap_clear_reference() takes PTE_M from its mappings
 *    and leaves PTE_WANTM, the next access is a bus error, and
 *    pmap_fault() puts PTE_M back.  Wired mappings are left alone.  A
 *    mapping entered ahead of any access (fault-ahead) does not make
 *    its page referenced until then.
 *
 * An entry with PTE_WANTM is a mapping like any other to the rest of
 * this file: PTE_PRESENT() is the test, not PTE_M.
 *
 * Concurrency: uniprocessor, no kernel preemption.  Interrupt handlers
 * only use pmap_kenter_pa/pmap_kremove (unmanaged) and the scratch
 * slots, so the PV lists need no interrupt protection.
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

/* Forward declarations of non-MI entry points */
void	pmap_bootstrap1(vaddr_t);
void	pmap_unwire(pmap_t, vaddr_t);
void	pmap_copy_from_phys(void *, paddr_t, size_t);
void	md_phys_read(void *, paddr_t, size_t);

/* ------------------------------------------------------------------ */

#define	PTW		((volatile uint32_t *)CMMC68_MMU_PTW)
#define	MMU_CTRL	(*(volatile uint8_t *)CMMC68_MMU_CTRL)
#define	NPTE		0x1000			/* entries in a context */
#define	VA_VPN(va)	(((vaddr_t)(va) >> PGSHIFT) & 0xFFF)
#define	PTE_PA(pte)	((paddr_t)((pte) & PTE_PPN) << PGSHIFT)

/* Hardware contexts in use; CMMC68_PMAP_NCTX (2..128) lowers it to test stealing */
#ifdef CMMC68_PMAP_NCTX
#define	NCTX		CMMC68_PMAP_NCTX
#else
#define	NCTX		CMMC68_NCONTEXTS
#endif

/* Nesting depth of pmap_zero_page/pmap_copy_page (thread + interrupts) */
#define	PMAP_NSCRATCH	4

CTASSERT(USPACE + round_page(MSGBUFSIZE) <= CMMC68_KSTATIC_EXTRA);
CTASSERT(CMMC68_USER_END == VM_MAXUSER_ADDRESS);
CTASSERT(CMMC68_KVA_START == VM_MIN_KERNEL_ADDRESS);
CTASSERT(CMMC68_KVA_START == CMMC68_KERNBASE);
CTASSERT(CMMC68_FPU_UVA >= VM_MAXUSER_ADDRESS);

/* ------------------------------------------------------------------ */

struct pmap kernel_pmap_store;
struct pmap *const kernel_pmap_ptr = &kernel_pmap_store;

/* Repurposed struct pmap (m68k/pmap_motorola.h) fields */
#define	PM_CTX(pm)	((pm)->pm_stfree)	/* MMU context, 0 = none (user) */
#define	PM_STAMP(pm)	((pm)->pm_ptpages)	/* LRU stamp for stealing */
#define	PM_PVLIST(pm)	(*(struct pmap_pv **)&(pm)->pm_ptab) /* its PV entries */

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

extern char etext[];

/* Bootloader handoff (locore.s) */
extern volatile uint32_t cmmc68_image_pa;
extern volatile uint32_t cmmc68_boot_flags;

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

/* Contexts */
static struct pmap *pmap_ctx_owner[NCTX];
static uint8_t	pmap_ctx_clean[NCTX];	/* its table has been cleared */
static u_int	pmap_cur_ctx;		/* context of the running process */
static volatile u_int pmap_window_ctx;	/* context in the control register */
static u_int	pmap_ctx_clock;		/* LRU stamp source */
static u_int	pmap_ctx_steals;
u_int		pmap_soft_faults;	/* see pmap_fault(); test/mmutest.c reads it */

#define	PTE_PRESENT(pte)	(((pte) & (PTE_M | PTE_WANTM)) != 0)

/* Scratch slots (2 pages each) at the top of KVA */
static vaddr_t	pmap_scratch_va;
static volatile u_int pmap_scratch_depth;

/* PV entries */
struct pmap_pv {
	struct pmap_pv	*pv_next;	/* of the page */
	struct pmap	*pv_pmap;
	vaddr_t		pv_va;		/* page VA | PV_WIRED */
	struct pmap_pv	*pv_pnext;	/* of the pmap */
	struct pmap_pv	**pv_pprev;
	struct vm_page_md *pv_md;
};
#define	PV_WIRED	0x1
#define	PV_VA(pv)	((pv)->pv_va & ~PAGE_MASK)

static struct pool pmap_pv_pool;
static bool	pmap_initialized;

/* ------------------------------------------------------------------ */
/* The table window */

/*
 * Load the context register: the mirror first, then the register, and
 * the register always, also when the mirror already has the value.
 * That is what makes the pairs below safe against interrupts without
 * masking them.  A handler that comes between the two stores finds
 * the new value in the mirror while the register still has the old
 * one; because it writes the register even for a value the mirror
 * already holds, it works on the table it asked for, and when it puts
 * the mirror's value back the register has what the interrupted code
 * was about to write.  (If the write were skipped when the mirror
 * already matched, a handler in that gap would read the page table of
 * the running process for the kernel's.)  The mirror is volatile so
 * that the compiler keeps both stores and their order.
 */
static inline void
pmap_ctx_load(u_int ctx)
{
	pmap_window_ctx = ctx;
	MMU_CTRL = CMMC68_MMU_ENABLE | ctx;
}

/*
 * Point the window at a context's table; returns what to give
 * pmap_window_done().  The pairs nest, also from interrupt handlers:
 * each leaves the register as it found it.
 */
static inline u_int
pmap_window(u_int ctx)
{
	u_int prev = pmap_window_ctx;

	pmap_ctx_load(ctx);
	return prev;
}

static inline void
pmap_window_done(u_int prev)
{
	pmap_ctx_load(prev);
}

static inline uint32_t
pmap_ctx_pte_get(u_int ctx, u_int vpn)
{
	u_int prev = pmap_window(ctx);
	uint32_t pte = PTW[vpn];

	pmap_window_done(prev);
	return pte;
}

/*
 * Replace an entry: the new one is (old & keep) | set, or exactly
 * `set' with keep 0.  Returns the old one.  Nothing else writes the
 * entry in between: the card never does, and an interrupt handler has
 * entries of its own (pmap_kenter_pa(), the scratch slots).
 */
static uint32_t
pmap_ctx_pte_update(u_int ctx, u_int vpn, uint32_t keep, uint32_t set)
{
	uint32_t pte;
	u_int prev;

	prev = pmap_window(ctx);
	pte = PTW[vpn];
	PTW[vpn] = (pte & keep) | set;
	pmap_window_done(prev);
	return pte;
}

/* ------------------------------------------------------------------ */
/* Small helpers */

static inline bool
pmap_is_kva(vaddr_t va)
{
	return va >= VM_MIN_KERNEL_ADDRESS && va < VM_MAX_KERNEL_ADDRESS;
}

/* True if pm has a table: the kernel, or a user pmap with a context */
static inline bool
pmap_has_ctx(pmap_t pm)
{
	return pm == pmap_kernel() || PM_CTX(pm) != 0;
}

static inline uint32_t
pmap_mkpte(paddr_t pa, vm_prot_t prot, bool user)
{
	uint32_t pte = PTE_M | ((pa >> PGSHIFT) & PTE_PPN);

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

/* The entry for va in pm; PTE_INVALID if pm has no context */
static inline uint32_t
pmap_pte_get(pmap_t pm, vaddr_t va)
{
	if (!pmap_has_ctx(pm))
		return PTE_INVALID;
	return pmap_ctx_pte_get(PM_CTX(pm), VA_VPN(va));
}

/*
 * An access to the page of an entry: what PTE_WANTM and PTE_WANTW were
 * waiting for is done, and the page's state noted.  Returns the entry
 * as it is afterwards, changed or not.
 */
static uint32_t
pmap_pte_touch(u_int ctx, u_int vpn, uint32_t pte, bool write)
{
	struct vm_page_md *md;
	uint32_t clr = 0, set = 0;

	if (pte & PTE_WANTM) {
		clr |= PTE_WANTM;
		set |= PTE_M;
	}
	if (write && (pte & PTE_WANTW)) {
		clr |= PTE_WANTW;
		set |= PTE_RW;
	}
	if (set == 0)
		return pte;
	if ((md = pmap_pa_to_md(PTE_PA(pte))) != NULL)
		md->mdpg_attrs |= PMAP_ATTR_REF |
		    ((set & PTE_RW) ? PMAP_ATTR_MOD : 0);
	(void)pmap_ctx_pte_update(ctx, vpn, ~clr, set);
	pmap_soft_faults++;
	return (pte & ~clr) | set;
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

/* Off its pmap's list, and back to the pool. */
static void
pmap_pv_free(struct pmap_pv *pv)
{
	if ((*pv->pv_pprev = pv->pv_pnext) != NULL)
		pv->pv_pnext->pv_pprev = pv->pv_pprev;
	pool_put(&pmap_pv_pool, pv);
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
 * Remove the mapping at va from pm, if there is one: invalidate the
 * entry, fix the statistics, and for a managed page free the PV
 * entry.
 */
static void
pmap_remove_mapping(pmap_t pm, vaddr_t va)
{
	struct vm_page_md *md;
	struct pmap_pv *pv;
	uint32_t pte;

	if (!pmap_has_ctx(pm))
		return;
	pte = pmap_ctx_pte_update(PM_CTX(pm), VA_VPN(va), 0, PTE_INVALID);
	if (!PTE_PRESENT(pte))
		return;
	pm->pm_stats.resident_count--;

	md = pmap_pa_to_md(PTE_PA(pte));
	if (md == NULL)
		return;
	pv = pmap_pv_unlink(md, pm, va);
	if (pv == NULL)
		return;		/* e.g. a pmap_kenter_pa mapping */
	if (pv->pv_va & PV_WIRED)
		pm->pm_stats.wired_count--;
	pmap_pv_free(pv);
}

/*
 * In every mapping of a managed page that has one of the flags `test':
 * take `clr' away and put `set' there.  Wired mappings are passed over
 * if asked.
 */
static void
pmap_pv_change(struct vm_page_md *md, uint32_t test, uint32_t clr,
    uint32_t set, bool skip_wired)
{
	struct pmap_pv *pv;

	for (pv = md->mdpg_pvlist; pv != NULL; pv = pv->pv_next) {
		if (!pmap_has_ctx(pv->pv_pmap) ||
		    (skip_wired && (pv->pv_va & PV_WIRED)))
			continue;
		if (pmap_ctx_pte_get(PM_CTX(pv->pv_pmap),
		    VA_VPN(pv->pv_va)) & test)
			(void)pmap_ctx_pte_update(PM_CTX(pv->pv_pmap),
			    VA_VPN(pv->pv_va), ~clr, set);
	}
}

/* Remove every mapping of a managed page. */
static void
pmap_pv_remove_all(struct vm_page_md *md)
{
	struct pmap_pv *pv;

	while ((pv = md->mdpg_pvlist) != NULL) {
		/* unlinks and frees pv if the entry is valid */
		pmap_remove_mapping(pv->pv_pmap, PV_VA(pv));
		if (md->mdpg_pvlist == pv) {
			/* should not happen; drop the stale entry */
			md->mdpg_pvlist = pv->pv_next;
			pmap_pv_free(pv);
		}
	}
}

/* ------------------------------------------------------------------ */
/* MMU contexts */

/*
 * FPU page.  The MC68882's registers are in the kernel's I/O space
 * like every device.  A process sees them at CMMC68_FPU_UVA, the page
 * above its own address space, and at most one context has that entry
 * at a time: that of the LWP that owns the 68882 (fpu_periph.c).  All
 * of this runs at splhigh().
 */
static u_int	pmap_fpu_ctx;		/* context with the entry, or 0 */

void
pmap_fpu_revoke(void)
{
	int s = splhigh();

	if (pmap_fpu_ctx != 0) {
		(void)pmap_ctx_pte_update(pmap_fpu_ctx, CMMC68_FPU_UVPN, 0,
		    PTE_INVALID);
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
		(void)pmap_ctx_pte_update(pmap_cur_ctx, CMMC68_FPU_UVPN, 0,
		    pmap_mkpte(fpu_pa, VM_PROT_READ | VM_PROT_WRITE,
		    true));
		pmap_fpu_ctx = pmap_cur_ctx;
	}
	splx(s);
}

bool
pmap_fpu_granted(void)
{
	return pmap_fpu_ctx != 0 && pmap_fpu_ctx == pmap_cur_ctx;
}

/* Give up pm's context.  Nothing is mapped in it any more. */
static void
pmap_ctx_free(pmap_t pm)
{
	u_int ctx = PM_CTX(pm);

	KASSERT(ctx != 0 && pmap_ctx_owner[ctx] == pm);
	KASSERT(pm->pm_stats.resident_count == 0);
	if (ctx == pmap_fpu_ctx)
		pmap_fpu_revoke();	/* the owner faults again in its next context */
	if (ctx == pmap_cur_ctx) {
		/* user cycles now fault: context 0 has no user page */
		pmap_cur_ctx = 0;
		pmap_ctx_load(0);
	}
	pmap_ctx_owner[ctx] = NULL;
	PM_CTX(pm) = 0;
}

/* Take the least recently activated context that can be given up. */
static u_int
pmap_ctx_steal(void)
{
	struct pmap *victim = NULL, *pm;
	u_int ctx, best = 0;

	for (ctx = CMMC68_CTX_USER; ctx < NCTX; ctx++) {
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
	(void)cmmc68_pmap_remove_all(victim);
	pmap_ctx_free(victim);
	return best;
}

static void
pmap_ctx_alloc(pmap_t pm)
{
	u_int ctx, vpn, prev;

	KASSERT(pm != pmap_kernel() && PM_CTX(pm) == 0);
	for (ctx = CMMC68_CTX_USER; ctx < NCTX; ctx++)
		if (pmap_ctx_owner[ctx] == NULL)
			break;
	if (ctx == NCTX)
		ctx = pmap_ctx_steal();

	if (!pmap_ctx_clean[ctx]) {
		/* first use since power-up: whatever the SRAM came up with */
		prev = pmap_window(ctx);
		for (vpn = 0; vpn < NPTE; vpn++)
			PTW[vpn] = PTE_INVALID;
		pmap_window_done(prev);
		pmap_ctx_clean[ctx] = 1;
	}
	pmap_ctx_owner[ctx] = pm;
	PM_CTX(pm) = ctx;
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

	CTASSERT(NCTX > CMMC68_CTX_USER);

	/* the bootloader left the control register at context 0, where
	 * text is still mapped (pmap_bootstrap2() takes it out) */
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
 * so every CMMC68_RAM_PROBE_STEP (256 KB) of the 256 MB physical
 * address space is probed, less the I/O space at the top of the first
 * 16 MB.  Each run of populated steps becomes an entry of
 * phys_seg_list[] (which is what /dev/mem allows access to, see
 * mm_md_physacc_regular()), and goes to UVM except for:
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
		  /* with no root image in MRAM, their slots are free too */
		  cmmc68_image_pa +
		  ((cmmc68_boot_flags & CMMC68_BOOT_NO_IMAGE) ?
		  MRAM_KERN_OFF + MRAM_KERN_SIZE : MRAM_FREE_OFF)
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
		if (pa < CMMC68_RAM_PROBE_END &&
		    (pa < CMMC68_IO_PA || pa >= CMMC68_IO_PA_END) &&
		    pmap_ram_probe(pa)) {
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
 * Second stage, after vec_init.  Sets up the message buffer and the
 * kernel's context, and registers physical memory.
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
	 * Everything above the static image is dynamic and goes to UVM,
	 * which reserves [VM_MIN_KERNEL_ADDRESS, virtual_avail), the
	 * image, in kernel_map (uvm_km_bootstrap()).  The bootloader left
	 * it all invalid.
	 */
	virtual_avail = kernel_static_end;

	/* Scratch slots at the very top of KVA, outside UVM's range */
	virtual_end = VM_MAX_KERNEL_ADDRESS - PMAP_NSCRATCH * 2 * PAGE_SIZE;
	pmap_scratch_va = virtual_end;

	/*
	 * The bootloader mapped text and rodata in both of the kernel's
	 * contexts, not knowing where one ends.  Text is fetched and
	 * never read: it stays in context 1 only, and its addresses in
	 * context 0 are free (cpu_startup() gives them to kernel_map).
	 * Rodata is read and never fetched.  The bootloader's map of
	 * itself, below the kernel, goes from both.
	 */
	for (i = 0; i < VA_VPN(etext); i++)
		PTW[i] = PTE_INVALID;
	pmap_ctx_load(CMMC68_CTX_KTEXT);
	for (i = 0; i < CMMC68_KERN_VPN; i++)
		PTW[i] = PTE_INVALID;
	for (i = VA_VPN(etext); i < VA_VPN(kernel_static_end); i++)
		PTW[i] = PTE_INVALID;

	pmap_ctx_owner[CMMC68_CTX_KDATA] = pmap_kernel();
	pmap_ctx_clean[CMMC68_CTX_KDATA] = 1;
	pmap_ctx_owner[CMMC68_CTX_KTEXT] = pmap_kernel();	/* never given out */
	pmap_ctx_clean[CMMC68_CTX_KTEXT] = 1;
	pmap_cur_ctx = 0;
	pmap_ctx_load(0);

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
	/*
	 * SFC/DFC = user data: copyin, copyout and the rest of
	 * m68k/m68k/copy.s reach the process's address space with
	 * "moves".  Nothing else changes the two registers.
	 */
	setsfc(FC_USERD);
	setdfc(FC_USERD);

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
			(void)cmmc68_pmap_remove_all(pm);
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

	/*
	 * This is not a use of the window that nests: the register's
	 * resting value changes.  A switch never happens inside one.
	 */
	pmap_cur_ctx = ctx;
	pmap_ctx_load(ctx);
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
	uint32_t opte, npte;
	u_int ctx, vpn = VA_VPN(va);

	va = trunc_page(va);
	if (kernel)
		KASSERT(pmap_is_kva(va));
	else
		KASSERT(va < VM_MAXUSER_ADDRESS);

	npte = pmap_mkpte(pa, prot, !kernel);

	/*
	 * `flags' has the access that brought us here, if any, and that
	 * is where Referenced and Modified come from (the top of this
	 * file).  A page wired for I/O (uvm_vslock()) is then written
	 * through another mapping or by the DMA card, which no entry
	 * sees: the write in `flags' is all there is.  The kernel's own
	 * writable mappings make the page modified at once: a write of
	 * the kernel's can come from anywhere, an interrupt included,
	 * and is not made to fault first.  Otherwise a page that is not
	 * yet modified gets PTE_WANTW for PTE_RW.
	 */
	md = pmap_pa_to_md(pa);
	if (md != NULL) {
		if ((flags & VM_PROT_WRITE) || (kernel && (npte & PTE_RW)))
			md->mdpg_attrs |= PMAP_ATTR_MOD | PMAP_ATTR_REF;
		else if (flags & VM_PROT_ALL)
			md->mdpg_attrs |= PMAP_ATTR_REF;
		if ((npte & PTE_RW) && !(md->mdpg_attrs & PMAP_ATTR_MOD))
			npte = (npte & ~PTE_RW) | PTE_WANTW;
	}

	if (!kernel && PM_CTX(pm) == 0)
		pmap_ctx_alloc(pm);
	ctx = PM_CTX(pm);

	opte = pmap_ctx_pte_get(ctx, vpn);
	if (PTE_PRESENT(opte)) {
		if ((opte & PTE_PPN) == (npte & PTE_PPN)) {
			/* Same page: protection and/or wiring change */
			if (md != NULL &&
			    (pv = pmap_pv_find(md, pm, va)) != NULL) {
				if (wired && !(pv->pv_va & PV_WIRED)) {
					pv->pv_va |= PV_WIRED;
					pm->pm_stats.wired_count++;
				}
			}
			(void)pmap_ctx_pte_update(ctx, vpn, 0, npte);
			return 0;
		}
		pmap_remove_mapping(pm, va);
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
		pv->pv_md = md;
		if ((pv->pv_pnext = PM_PVLIST(pm)) != NULL)
			pv->pv_pnext->pv_pprev = &pv->pv_pnext;
		pv->pv_pprev = &PM_PVLIST(pm);
		PM_PVLIST(pm) = pv;
		if (wired)
			pm->pm_stats.wired_count++;
	}
	pm->pm_stats.resident_count++;

	(void)pmap_ctx_pte_update(ctx, vpn, 0, npte);
	return 0;
}

/*
 * Everything a user pmap maps, from its list of PV entries: an entry
 * of the table is written for each page that is mapped and none is
 * read.  A walk of the table, 4096 reads through the window when the
 * last mapping is high (the stack is), is left for the pmap that maps
 * something with no PV entry, device memory.  The FPU's page is not
 * the pmap's mapping and stays (pmap_ctx_free() takes it).
 */
bool
cmmc68_pmap_remove_all(pmap_t pm)
{
	struct pmap_pv *pv, *next;
	u_int prev;

	if (pm == pmap_kernel())
		return false;
	if (PM_CTX(pm) == 0) {
		KASSERT(PM_PVLIST(pm) == NULL);
		return true;		/* nothing is mapped */
	}
	prev = pmap_window(PM_CTX(pm));
	for (pv = PM_PVLIST(pm); pv != NULL; pv = next) {
		next = pv->pv_pnext;
		PTW[VA_VPN(pv->pv_va)] = PTE_INVALID;
		(void)pmap_pv_unlink(pv->pv_md, pm, PV_VA(pv));
		pool_put(&pmap_pv_pool, pv);
		pm->pm_stats.resident_count--;
	}
	pmap_window_done(prev);
	PM_PVLIST(pm) = NULL;
	pm->pm_stats.wired_count = 0;
	if (pm->pm_stats.resident_count != 0)
		pmap_remove(pm, VM_MIN_ADDRESS, VM_MAXUSER_ADDRESS);
	return true;
}

void
pmap_remove(pmap_t pm, vaddr_t sva, vaddr_t eva)
{
	bool kernel = (pm == pmap_kernel());
	vaddr_t va;
	u_int prev;

	sva = trunc_page(sva);
	if (kernel) {
		KASSERT(pmap_is_kva(sva));
	} else {
		if (PM_CTX(pm) == 0)
			return;		/* nothing is mapped */
		if (eva > VM_MAXUSER_ADDRESS)
			eva = VM_MAXUSER_ADDRESS;
	}

	/*
	 * The window stays on pm's table for the whole range.  A user
	 * pmap counts every one of its mappings, so the walk can stop
	 * when none is left (exit removes all 16 MB); the kernel's count
	 * leaves out those of pmap_kenter_pa().
	 */
	prev = pmap_window(PM_CTX(pm));
	for (va = sva; va < eva; va += PAGE_SIZE) {
		if (!kernel && pm->pm_stats.resident_count == 0)
			break;
		if (PTE_PRESENT(PTW[VA_VPN(va)]))
			pmap_remove_mapping(pm, va);
	}
	pmap_window_done(prev);
}

void
pmap_protect(pmap_t pm, vaddr_t sva, vaddr_t eva, vm_prot_t prot)
{
	vaddr_t va;
	uint32_t pte, take = 0;
	u_int prev;

	if ((prot & VM_PROT_READ) == 0) {
		pmap_remove(pm, sva, eva);
		return;
	}
	/*
	 * Only ever takes permissions away: what is added comes with the
	 * next fault.
	 */
	if ((prot & VM_PROT_WRITE) == 0)
		take |= PTE_RW | PTE_WANTW;
	if ((prot & VM_PROT_EXECUTE) == 0)
		take |= PTE_EX;
	if (take == 0)
		return;

	if (pm != pmap_kernel()) {
		if (PM_CTX(pm) == 0)
			return;
		if (eva > VM_MAXUSER_ADDRESS)
			eva = VM_MAXUSER_ADDRESS;
	}
	prev = pmap_window(PM_CTX(pm));
	for (va = trunc_page(sva); va < eva; va += PAGE_SIZE) {
		pte = PTW[VA_VPN(va)];
		if (PTE_PRESENT(pte) && (pte & take) != 0)
			(void)pmap_ctx_pte_update(PM_CTX(pm), VA_VPN(va),
			    ~take, 0);
	}
	pmap_window_done(prev);
}

/*
 * Page fault, from trap().  The card has no fault register: a refused
 * cycle is a bus error and the reason is in the entry.  Three cases
 * are settled here, the rest is UVM's:
 *
 *   - The entry was waiting for this access: PTE_WANTM for any, or
 *     PTE_WANTW for a write (Referenced and Modified, the top of this
 *     file).  Note it, give the entry its flag and run the cycle
 *     again.
 *
 *   - A read fault on a page that is mapped but has no PTE_EX can
 *     only be an instruction fetch (or a PC-relative read, which is a
 *     cycle in program space as well).  The shared trap code knows
 *     only read and write faults: tell UVM, which either refuses (the
 *     map entry is not executable: SIGSEGV) or enters the page again
 *     with VM_PROT_EXECUTE (the entry became executable after the
 *     page was mapped).
 *
 *   - Anything else the entry allows was not the card's doing:
 *     nothing answered at the physical address (a device page that a
 *     process has mapped, with no device behind it).  Entering the
 *     mapping again would fault again, forever.
 */
int
pmap_fault(struct vm_map *map, vaddr_t va, vm_prot_t ftype)
{
	pmap_t pm = vm_map_pmap(map);
	uint32_t pte;

	if (pm == pmap_kernel() ? pmap_is_kva(va) :
	    (PM_CTX(pm) != 0 && va < VM_MAXUSER_ADDRESS)) {
		uint32_t was;

		was = pmap_ctx_pte_get(PM_CTX(pm), VA_VPN(va));
		pte = pmap_pte_touch(PM_CTX(pm), VA_VPN(va), was,
		    (ftype & VM_PROT_WRITE) != 0);
		if ((pte & PTE_M) == 0)
			;
		else if (ftype & VM_PROT_WRITE) {
			if (pte & PTE_RW)
				return pte != was ? 0 : EFAULT;
		} else if (pte != was)
			/*
			 * It was waiting for an access.  If this one is
			 * a fetch from a page without PTE_EX, it faults
			 * once more and is then told apart below.
			 */
			return 0;
		else if ((pte & PTE_EX) == 0)
			ftype = VM_PROT_EXECUTE;
		else
			return EFAULT;
	}
	return uvm_fault(map, va, ftype);
}

bool
pmap_extract(pmap_t pm, vaddr_t va, paddr_t *pap)
{
	uint32_t pte;

	if (pm == pmap_kernel()) {
		if (va < VM_MIN_KERNEL_ADDRESS)
			return false;
	} else {
		if (va >= VM_MAXUSER_ADDRESS)
			return false;
	}
	pte = pmap_pte_get(pm, va);		/* kernel: its VA and the I/O space */
	if (!PTE_PRESENT(pte))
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
	uint32_t pte;

	pte = pmap_pte_get(pm, trunc_page(va));
	if (!PTE_PRESENT(pte))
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
	(void)pmap_ctx_pte_update(0, VA_VPN(va), 0,
	    pmap_mkpte(pa, prot, false));
}

void
pmap_kremove(vaddr_t va, vsize_t size)
{
	vaddr_t end = va + size;
	u_int prev;

	KASSERT(pmap_is_kva(va));
	prev = pmap_window(0);
	for (va = trunc_page(va); va < end; va += PAGE_SIZE)
		PTW[VA_VPN(va)] = PTE_INVALID;
	pmap_window_done(prev);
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
		pmap_pv_change(md, PTE_RW | PTE_WANTW, PTE_RW | PTE_WANTW, 0,
		    false);
	else
		pmap_pv_remove_all(md);
}

bool
pmap_clear_modify(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);
	u_int attrs = md->mdpg_attrs;

	/* the next write through any of its mappings is to be seen */
	pmap_pv_change(md, PTE_RW, PTE_RW, PTE_WANTW, false);
	md->mdpg_attrs = attrs & ~PMAP_ATTR_MOD;
	return (attrs & PMAP_ATTR_MOD) != 0;
}

bool
pmap_clear_reference(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);
	u_int attrs = md->mdpg_attrs;

	/* and so is the next access, except through a wired mapping */
	pmap_pv_change(md, PTE_M, PTE_M, PTE_WANTM, true);
	md->mdpg_attrs = attrs & ~PMAP_ATTR_REF;
	return (attrs & PMAP_ATTR_REF) != 0;
}

bool
pmap_is_modified(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);

	return (md->mdpg_attrs & PMAP_ATTR_MOD) != 0;
}

bool
pmap_is_referenced(struct vm_page *pg)
{
	struct vm_page_md *md = VM_PAGE_TO_MD(pg);

	return (md->mdpg_attrs & PMAP_ATTR_REF) != 0;
}

/*
 * Scratch mappings for page zero/copy.  Slots nest LIFO (thread level,
 * then interrupts), so a simple depth counter suffices.
 */
static vaddr_t
pmap_scratch_get(paddr_t dst, paddr_t src)
{
	vaddr_t va;
	u_int d, prev;
	int s;

	s = splhigh();
	d = pmap_scratch_depth++;
	splx(s);
	KASSERT(d < PMAP_NSCRATCH);

	va = pmap_scratch_va + d * 2 * PAGE_SIZE;
	prev = pmap_window(0);
	if (dst != (paddr_t)-1)
		PTW[VA_VPN(va)] = pmap_mkpte(dst, VM_PROT_READ | VM_PROT_WRITE,
		    false);
	if (src != (paddr_t)-1)
		PTW[VA_VPN(va) + 1] = pmap_mkpte(src, VM_PROT_READ, false);
	pmap_window_done(prev);
	return va;
}

static void
pmap_scratch_put(vaddr_t va)
{
	u_int prev;
	int s;

	prev = pmap_window(0);
	PTW[VA_VPN(va)] = PTE_INVALID;
	PTW[VA_VPN(va) + 1] = PTE_INVALID;
	pmap_window_done(prev);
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

/* ------------------------------------------------------------------ */
/* copyin and copyout */

/*
 * A process's memory is in a table that the kernel's own cycles never go
 * through (a supervisor data cycle uses context 0), so the shared m68k
 * copyin() and copyout() reach it with moves: a long word into a data
 * register and out of it again, about twice the cycles of the block
 * copy of memcpy().  Those two are still here, as copyin_moves()
 * and copyout_moves() (conf/Makefile.cmmc68 renames them where copy.s is
 * assembled), and they still do everything that can fault.
 *
 * What can be seen not to fault is done another way: the page of the
 * process is borrowed into a scratch slot of context 0, as a page is
 * for clearing, and copied with memcpy().  For that
 *
 *  - the process's entry must allow what moves would have done there:
 *    mapped, user, and writable for copyout (a copy-on-write page is
 *    entered read-only, so it is not);
 *  - the kernel's end must be mapped too, writable for copyin.  It can
 *    be pageable memory, and a fault on it could sleep, after which the
 *    borrowed page may be somebody else's;
 *  - an entry of the process's that is waiting for this access
 *    (PTE_WANTM, PTE_WANTW) is given it here, as its fault would.
 *
 * Nothing between the look at the two tables and the end of the copy
 * sleeps, and nothing that runs from an interrupt changes a process's
 * table or pages kernel memory out, so what was seen stays true.  A
 * piece under PMAP_UCOPY_MIN bytes of its page goes to the moves
 * routine.  So do the first PMAP_UCOPY_HEAD bytes of a piece that
 * fails any of the above: their faults bring in whichever page was
 * missing, or return EFAULT, and the rest of the piece is tried again.
 * (The kernel's end of a read is a window on the file's pages that
 * nothing is mapped in until its first fault, ubc_fault(): without
 * the second try the first page of every 8 KB of a file went through
 * moves.)  A piece that fails twice goes to moves whole.  The context
 * is the one in the register, pmap_cur_ctx: the memory moves would
 * have reached.
 */
int	copyin_moves(const void *, void *, size_t);
int	copyout_moves(const void *, void *, size_t);

#define	PMAP_UCOPY_MIN	256
#define	PMAP_UCOPY_HEAD	16

static bool
pmap_kva_present(vaddr_t va, size_t len, bool write)
{
	const uint32_t need = PTE_M | (write ? PTE_RW : 0);
	u_int vpn = VA_VPN(va), last = VA_VPN(va + len - 1), prev;
	bool ok;

	prev = pmap_window(CMMC68_CTX_KDATA);
	ok = (PTW[vpn] & need) == need && (PTW[last] & need) == need;
	pmap_window_done(prev);
	return ok;			/* len is a page at most: two entries */
}

/* Copy from the start for as long as no fault is possible; how far that was */
static size_t
pmap_ucopy(vaddr_t uva, vaddr_t kva, size_t len, bool out)
{
	const uint32_t need = PTE_M | PTE_U | (out ? PTE_RW : 0);
	const u_int ctx = pmap_cur_ctx;
	size_t done = 0, off, n;
	uint32_t pte;
	vaddr_t va;

	if (ctx < CMMC68_CTX_USER || uva + len < uva ||
	    uva + len > VM_MAXUSER_ADDRESS || kva + len < kva ||
	    kva + len > VM_MAX_KERNEL_ADDRESS)
		return 0;
	while (len > 0) {
		off = uva & PAGE_MASK;
		n = MIN(len, PAGE_SIZE - off);
		if (n < PMAP_UCOPY_MIN)
			break;
		pte = pmap_ctx_pte_get(ctx, VA_VPN(uva));
		if (pte & PTE_U)
			pte = pmap_pte_touch(ctx, VA_VPN(uva), pte, out);
		if ((pte & need) != need || !pmap_kva_present(kva, n, !out))
			break;
		if (out) {
			va = pmap_scratch_get(PTE_PA(pte), (paddr_t)-1);
			memcpy((char *)va + off, (const void *)kva, n);
		} else {
			va = pmap_scratch_get((paddr_t)-1, PTE_PA(pte));
			memcpy((void *)kva, (const char *)va + PAGE_SIZE + off, n);
		}
		pmap_scratch_put(va);
		uva += n;
		kva += n;
		len -= n;
		done += n;
	}
	return done;
}

static int
pmap_ucopy_all(vaddr_t uva, vaddr_t kva, size_t len, bool out)
{
	size_t n;
	int error;
	bool again = false;

	while (len >= PMAP_UCOPY_MIN) {
		n = pmap_ucopy(uva, kva, len, out);
		uva += n;
		kva += n;
		len -= n;
		if (len == 0)
			return 0;
		if (n != 0)
			again = false;
		/*
		 * What stopped it: a few bytes with moves and then once
		 * more, or to the end of that page with moves.
		 */
		n = MIN(len, PAGE_SIZE - (uva & PAGE_MASK));
		if (!again && n >= PMAP_UCOPY_MIN + PMAP_UCOPY_HEAD) {
			n = PMAP_UCOPY_HEAD;
			again = true;
		} else
			again = false;
		error = out ? copyout_moves((const void *)kva, (void *)uva, n) :
		    copyin_moves((const void *)uva, (void *)kva, n);
		if (error)
			return error;
		uva += n;
		kva += n;
		len -= n;
	}
	if (len == 0)
		return 0;
	return out ? copyout_moves((const void *)kva, (void *)uva, len) :
	    copyin_moves((const void *)uva, (void *)kva, len);
}

int
copyin(const void *uaddr, void *kaddr, size_t len)
{
	if (len < PMAP_UCOPY_MIN)
		return copyin_moves(uaddr, kaddr, len);
	return pmap_ucopy_all((vaddr_t)uaddr, (vaddr_t)kaddr, len, false);
}

int
copyout(const void *kaddr, void *uaddr, size_t len)
{
	if (len < PMAP_UCOPY_MIN)
		return copyout_moves(kaddr, uaddr, len);
	return pmap_ucopy_all((vaddr_t)uaddr, (vaddr_t)kaddr, len, true);
}

/*
 * Device mmap cookie (page frame number) to physical address.
 */
paddr_t
pmap_phys_address(paddr_t cookie)
{
	return m68k_ptob(cookie);
}
