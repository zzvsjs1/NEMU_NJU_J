#ifndef NANOS_PAGEWALK_H__
#define NANOS_PAGEWALK_H__

#include <stdint.h>

/* Resolve any present mapping, including borrowed kernel mappings, so callers
 * can detect collisions without treating a supervisor mapping as an empty slot.
 */
void *nanos_pagewalk_lookup_page(void *root, uintptr_t vaddr);

/* Return 1 when an aligned page can receive a new user mapping, otherwise 0.
 * An empty leaf beneath an x86 supervisor directory is unavailable because
 * that table belongs to the kernel. The caller must also check its user range.
 */
int nanos_pagewalk_can_map_user_page(void *root, uintptr_t va);

/* The protection bits match AM's MMAP_READ (1) and MMAP_WRITE (2). */
typedef int (*NanosPageVisitor)(uintptr_t va, void *pa, int prot, void *opaque);

/* Visit owned 4 KiB leaves in the aligned, half-open low user interval.
 * x86 supervisor entries are borrowed and skipped, even inside this interval.
 * A non-zero callback result stops the walk and is returned to the caller.
 */
int nanos_pagewalk_visit(void *root, uintptr_t start, uintptr_t end, NanosPageVisitor visitor, void *opaque);

/* Clear one aligned user leaf without releasing its backing or page tables.
 * Refuse x86 supervisor entries at either level, preserving borrowed tables.
 * The caller must synchronise translations before reusing the old backing.
 */
int nanos_pagewalk_unmap(void *root, uintptr_t va);

/* Release a fully mapped, page-aligned range of private user leaves.
 * Drop references to shared data and prune empty page tables, keeping the
 * root alive. The caller flushes translations before reusing any page. */
void nanos_pagewalk_release_range(void *root, uintptr_t start, uintptr_t end, void (*release)(void *));

/* Release user data pages, their private tables, and the root. The interval
 * must cover complete root entries. protect() borrows kernel subtrees outside
 * this interval and x86 supervisor subtrees inside it; leave both untouched.
 * The caller must first stop using this root for translation. release() also
 * handles shared data-page references; clearing a PTE alone does not own them.
 */
void nanos_pagewalk_destroy(void *root, uintptr_t start, uintptr_t end, void (*release)(void *));

#endif
