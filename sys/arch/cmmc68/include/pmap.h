/*	$NetBSD: pmap.h,v 1.1 2024/01/01 00:00:00 cmmc68 Exp $	*/

#ifndef _CMMC68_PMAP_H_
#define _CMMC68_PMAP_H_

#include <machine/mmu.h>
#include <machine/vmparam.h>

/*
 * struct pmap and the generic m68k pmap declarations come from the
 * Motorola pmap header; the CMMC68 pmap (arch/cmmc68/cmmc68/pmap.c)
 * reuses struct pmap fields for its own bookkeeping (MMU context
 * number and LRU stamp).  There are no software page tables: each user
 * pmap's PTEs live only in its hardware MMU context.
 */
#include <m68k/pmap_motorola.h>

/*
 * Per-page machine-dependent data: the list of mappings of the page
 * (for pmap_page_protect and friends) and the referenced / modified
 * state collected from mappings that are gone (the MMU keeps the two
 * bits in each mapping's entry).
 */
struct pmap_pv;

#define	__HAVE_VM_PAGE_MD
struct vm_page_md {
	struct pmap_pv	*mdpg_pvlist;	/* mappings of this page */
	u_int		mdpg_attrs;	/* PMAP_ATTR_* */
};

#define	PMAP_ATTR_REF	0x01		/* referenced */
#define	PMAP_ATTR_MOD	0x02		/* modified */

#define	VM_MDPAGE_INIT(pg)						\
do {									\
	(pg)->mdpage.mdpg_pvlist = NULL;				\
	(pg)->mdpage.mdpg_attrs = 0;					\
} while (/*CONSTCOND*/0)

#ifdef _KERNEL
/*
 * Page faults go through the pmap, which recognises instruction
 * fetches from pages that are not executable (see pmap.c).
 */
#undef	pmap_fault
int	pmap_fault(struct vm_map *, vaddr_t, vm_prot_t);

/*
 * An address space that exits or execs is taken apart in one call, from
 * the pmap's own list of its mappings (see pmap.c); UVM then leaves out
 * its pmap_remove() of every map entry.
 */
bool	cmmc68_pmap_remove_all(struct pmap *);
#define	pmap_remove_all(pm)	cmmc68_pmap_remove_all(pm)

/*
 * MC68882 peripheral (cmmc68/fpu_periph.c): the FPU card's page is mapped
 * at CMMC68_FPU_UVA only in the context of the LWP that owns the 68882.
 */
struct lwp;
struct frame;
extern struct lwp *fpu_lwp;
extern paddr_t fpu_pa;		/* the FPU card's page (fpu_periph.c) */
void	pmap_fpu_grant(void);
void	pmap_fpu_revoke(void);
bool	pmap_fpu_granted(void);
int	fpu_fault(struct frame *);

/*
 * What m68k/m68k/bus_dma.c asks of a pmap about caches and the TLB.
 * The 68010 has no cache, and this MMU translates from its page table
 * RAM directly: there is nothing to inhibit or to flush.
 */
#define	_pmap_page_is_cacheable(pm, va)		(0)
#define	_pmap_set_page_cacheinhibit(pm, va)	__nothing
#define	_pmap_set_page_cacheable(pm, va)	__nothing
#ifndef TBIAS
#define	TBIAS()					__nothing
#endif
#endif

#endif /* _CMMC68_PMAP_H_ */
