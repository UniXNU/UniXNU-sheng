// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of a data request of the dyld pager on a kernel with 4 KiB pages: a 16 KiB fixup page is assembled from the wanted
// page and three neighbours, and the read of a neighbour can fail. scripts/check-dyld-pager-host.py puts dyld_pager_peek() and
// dyld_pager_data_request() of the assembled XNU source into dyld_pager.inc. vm_fault_page() is a stub that follows its lock and
// paging reference rules.
#include <mach/kern_return.h>
#include <mach/message.h>
#include <mach/vm_prot.h>
#include <mach/vm_types.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#undef PAGE_SIZE
#undef PAGE_SHIFT
#undef assert
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);}} while (0)
#define assert(x) CHECK(x)
#define PAGE_SIZE 4096ul
#define PAGE_SHIFT 12
enum { FIXUP_PAGE = 16384, PARTS = 4, WANTED = 1, DST = PARTS, FAILING_READ = 3 };   // read 1 is the wanted page, 2 to 4 its neighbours

// Kernel types and macros, reduced to what the pager uses.
typedef struct vm_object { int locked, paging_in_progress, refs; bool code_signed; } *vm_object_t;
typedef struct vm_page {
    vm_object_t object; unsigned phys; bool vmp_busy, vmp_cs_validated, vmp_cs_tainted, vmp_cs_nx; int vmp_q_state;
} *vm_page_t;
typedef struct upl { uint64_t u_offset; uint32_t u_size; } *kernel_upl_t;
#define upl_t kernel_upl_t                      // user space has another upl_t
typedef struct { int unused; } upl_page_info_t;
typedef uint32_t upl_size_t, memory_object_cluster_size_t, ppnum_t;
typedef uint64_t vm_object_offset_t, memory_object_offset_t, pmap_paddr_t;
typedef void *memory_object_t, *memory_object_control_t;
typedef uintptr_t memory_object_fault_info_t;
struct vm_object_fault_info { int interruptible; uint64_t lo_offset, hi_offset; bool stealth, io_sync, mark_zf_absent, batch_pmap_op; };
struct mwl_info_hdr { uint32_t mwli_page_size; };
typedef struct {
    struct { memory_object_control_t mo_control; } dyld_header; int dyld_ref_count; bool dyld_is_ready, dyld_is_mapped;
    void *dyld_link_info; vm_object_t dyld_backing_object; uint32_t dyld_num_range;
    uint64_t dyld_file_offset[1], dyld_address[1], dyld_size[1];
} *dyld_pager_t;
typedef enum { VM_FAULT_SUCCESS, VM_FAULT_RETRY, VM_FAULT_INTERRUPTED, VM_FAULT_MEMORY_SHORTAGE,
    VM_FAULT_MEMORY_ERROR, VM_FAULT_SUCCESS_NO_VM_PAGE, VM_FAULT_BUSY } vm_fault_return_t;
enum { KDBG_TRIAGE_DYLD_PAGER_NO_UPL, KDBG_TRIAGE_DYLD_PAGER_MEMORY_SHORTAGE, KDBG_TRIAGE_DYLD_PAGER_RANGE_NOT_FOUND,
    KDBG_TRIAGE_DYLD_PAGER_SLIDE_ERROR };
enum { UPL_RET_ONLY_ABSENT, UPL_SET_LITE, UPL_NO_SYNC, UPL_CLEAN_IN_PLACE, UPL_SET_INTERNAL, UPL_COMMIT_CS_VALIDATED,
    UPL_COMMIT_WRITTEN_BY_KERNEL, VM_KERN_MEMORY_SECURITY, Z_WAITOK };
#define OS_FALLTHROUGH __attribute__((fallthrough))
#define VM_PAGE_NULL ((vm_page_t)0)
#define VM_OBJECT_NULL ((vm_object_t)0)
#define VM_PAGE_OBJECT(p) ((p)->object)
#define VM_PAGE_GET_PHYS_PAGE(p) ((p)->phys)
#define VM_PAGE_FREE(p) ((p)->vmp_busy = false)
#define VM_PAGE_ON_SPECULATIVE_Q 1
#define UPL_GET_INTERNAL_PAGE_LIST(u) ((void)(u), &upl_pages)
#define UPL_SET_CS_VALIDATED(l, i, v) ((void)(l), (void)(v))
#define UPL_SET_CS_TAINTED(l, i, v) ((void)(l), (void)(v))
#define UPL_SET_CS_NX(l, i, v) ((void)(l), (void)(v))
#define KDBG_TRIAGE_EVENTID(subsystem, class, code) (code)
#define ktriage_record(thread, event, arg) ((void)(arg), slide_errors += (event) == KDBG_TRIAGE_DYLD_PAGER_SLIDE_ERROR)
#define PAGER_DEBUG(level, args)
#define assertf(x, ...) CHECK(x)
#define panic(...) CHECK(!"panic")
#define page_aligned(x) (((x) & (PAGE_SIZE - 1)) == 0)
#define os_ref_get_count_raw(r) (*(r))

static const struct {
    const char *name;
    vm_fault_return_t fault;                    // result of the failing read; the reads after it succeed
    bool in_top;                                // every page is resident in the top object itself: vm_fault_page() returns no top page
    bool tainted, memory_freed;
    kern_return_t want;
} cases[] = {
    { "all pages read from the file",       VM_FAULT_SUCCESS,            false, false, false, KERN_SUCCESS },
    { "retry",                              VM_FAULT_RETRY,              false, false, false, KERN_SUCCESS },
    { "memory short, then freed",           VM_FAULT_MEMORY_SHORTAGE,    false, false, true,  KERN_SUCCESS },
    { "interrupted read",                   VM_FAULT_INTERRUPTED,        false, false, false, MACH_SEND_INTERRUPTED },
    { "interrupted wait for memory",        VM_FAULT_MEMORY_SHORTAGE,    false, false, false, MACH_SEND_INTERRUPTED },
    { "busy page, caller must not wait",    VM_FAULT_BUSY,               false, false, false, KERN_ALREADY_WAITING },
    { "I/O error",                          VM_FAULT_MEMORY_ERROR,       false, false, false, KERN_MEMORY_ERROR },
    { "no VM page",                         VM_FAULT_SUCCESS_NO_VM_PAGE, false, false, false, KERN_MEMORY_ERROR },
    { "bad signature",                      VM_FAULT_SUCCESS,            false, true,  false, KERN_CODESIGN_ERROR },
    { "no top page",                        VM_FAULT_SUCCESS,            true,  false, false, KERN_SUCCESS },
    { "no top page, bad signature",         VM_FAULT_SUCCESS,            true,  true,  false, KERN_CODESIGN_ERROR },
}, *now;
static struct vm_object top, file, dst;
static struct vm_page page, placeholder;
static struct upl the_upl;
static upl_page_info_t upl_pages;
static _Alignas(16384) uint8_t ram[PARTS + 1][PAGE_SIZE];       // the file's pages, then the destination page
static int reads, slide_errors, allocations, upls, aborted, committed;
static int panic_on_dyld_issue;
static char peek_line[256];

static void vm_object_lock(vm_object_t o) { CHECK(!o->locked); o->locked = 1; }
static void vm_object_unlock(vm_object_t o) { CHECK(o->locked); o->locked = 0; }
static void vm_object_paging_begin(vm_object_t o) { CHECK(o->locked); o->paging_in_progress++; }
static void vm_object_paging_end(vm_object_t o) { CHECK(o->locked && o->paging_in_progress > 0); o->paging_in_progress--; }
static void vm_object_reference(vm_object_t o) { o->refs++; }
static void vm_object_deallocate(vm_object_t o) { o->refs--; }
static void vm_page_grab_prime(void) {}
static void vm_page_lockspin_queues(void) {}
static void vm_page_unlock_queues(void) {}
static void vm_page_speculate(vm_page_t p, int new) { (void)new; p->vmp_q_state = VM_PAGE_ON_SPECULATIVE_Q; }
static void vm_page_wakeup_done(vm_object_t o, vm_page_t p) { CHECK(o->locked && p->object == o); p->vmp_busy = false; }
static bool vm_page_wait(int interruptible) { (void)interruptible; return now->memory_freed; }
static uintptr_t phystokv(pmap_paddr_t a) { CHECK(a < sizeof(ram)); return (uintptr_t)ram + a; }
static void *kalloc_data(vm_size_t n, int flags) { (void)flags; allocations++; return malloc(n); }
static void kfree_data(void *p, vm_size_t n) { (void)n; allocations--; free(p); }
static void vm_page_validate_cs_mapped(vm_page_t p, vm_size_t size, int off, const void *v)
{
    (void)size; (void)off; (void)v;
    p->vmp_cs_tainted = reads == FAILING_READ && now->tainted;
}
static kern_return_t memory_object_upl_request(memory_object_control_t c, uint64_t offset, upl_size_t size, upl_t *u, void *list,
    void *count, int flags, int tag)
{
    (void)c; (void)list; (void)count; (void)flags; (void)tag;
    the_upl = (struct upl){ offset, size }; *u = &the_upl; upls++;
    return KERN_SUCCESS;
}
static vm_object_t memory_object_control_to_vm_object(memory_object_control_t c) { (void)c; return &dst; }
static bool upl_page_present(upl_page_info_t *l, int i) { (void)l; return i == 0; }
static ppnum_t upl_phys_page(upl_page_info_t *l, int i) { (void)l; (void)i; return DST; }
static void upl_clear_dirty(upl_t u, int value) { (void)u; (void)value; }
static void upl_abort(upl_t u, int error) { (void)u; (void)error; aborted++; }
static void upl_commit_range(upl_t u, int offset, uint32_t size, int flags, upl_page_info_t *l, unsigned count, boolean_t *empty)
{
    (void)u; (void)offset; (void)size; (void)flags; (void)l; (void)count; (void)empty; committed++;
}
static void upl_deallocate(upl_t u) { (void)u; upls--; }
static dyld_pager_t dyld_pager_lookup(memory_object_t m) { return m; }
static kern_return_t fixup_page(vm_offset_t contents, uint64_t va, dyld_pager_t pager)
{
    (void)va; (void)pager;
    CHECK(!memcmp((void *)contents, ram, FIXUP_PAGE));          // all four parts were read, in order
    memset((void *)contents, 0xf0, FIXUP_PAGE);
    return KERN_SUCCESS;
}
static vm_fault_return_t vm_fault_page(vm_object_t o, vm_object_offset_t off, vm_prot_t type, int resident, int lookup,
    vm_prot_t *prot, vm_page_t *result, vm_page_t *top_page, int *fault_type, kern_return_t *error, int no_zero_fill,
    struct vm_object_fault_info *info, void *ctx)
{
    (void)type; (void)resident; (void)lookup; (void)prot; (void)fault_type; (void)error; (void)no_zero_fill; (void)info; (void)ctx;
    CHECK(o == &top && o->locked && o->paging_in_progress == 1 && off < FIXUP_PAGE);
    CHECK(!page.vmp_busy && !file.paging_in_progress);          // a page still held here can deadlock the read
    const vm_fault_return_t r = ++reads == FAILING_READ ? now->fault : VM_FAULT_SUCCESS;
    if (r == VM_FAULT_SUCCESS_NO_VM_PAGE) return r;             // the lock and the paging reference stay with the caller
    if (r != VM_FAULT_SUCCESS) {                                // both are consumed
        vm_object_paging_end(o); vm_object_unlock(o);
        return r;
    }
    if (!now->in_top) {                                         // a busy placeholder keeps the paging reference on the top object
        placeholder = (struct vm_page){ .object = o, .vmp_busy = true };
        vm_object_unlock(o); vm_object_lock(&file); vm_object_paging_begin(&file);
    }
    page = (struct vm_page){ .object = now->in_top ? o : &file, .phys = (unsigned)(off / PAGE_SIZE), .vmp_busy = true };
    *result = &page; *top_page = now->in_top ? VM_PAGE_NULL : &placeholder;
    return r;
}
static __attribute__((format(printf, 1, 2))) void kernel_printf(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format); vsnprintf(line, sizeof(line), format, args); va_end(args);
    if (!strncmp(line, "sheng-peek[0]", 13)) strcpy(peek_line, line);
}
#define printf kernel_printf
#include "dyld_pager.inc"
#undef printf

int main(int argc, char **argv)
{
    if (argc < 2) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) puts(cases[i].name);
        return 0;
    }
    now = &cases[atoi(argv[1])];
    top.code_signed = file.code_signed = true;
    for (int i = 0; i < PARTS; ++i) memset(ram[i], i + 1, PAGE_SIZE);
    struct mwl_info_hdr hdr = { FIXUP_PAGE };
    __typeof__(*(dyld_pager_t)0) pager = { .dyld_ref_count = 2, .dyld_is_ready = true, .dyld_is_mapped = true, .dyld_link_info = &hdr,
        .dyld_backing_object = &top, .dyld_num_range = 1, .dyld_address = { 0x100000000 }, .dyld_size = { FIXUP_PAGE } };
    struct vm_object_fault_info info = { .hi_offset = FIXUP_PAGE };

    const bool again = now->want == MACH_SEND_INTERRUPTED || now->want == KERN_ALREADY_WAITING;
    for (int attempt = 0; attempt < 1 + again; ++attempt) {     // the second one is the fault taken again
        const kern_return_t want = attempt ? KERN_SUCCESS : now->want;
        aborted = committed = 0;
        const kern_return_t kr = dyld_pager_data_request(&pager, WANTED * PAGE_SIZE, PAGE_SIZE, VM_PROT_READ,
            (memory_object_fault_info_t)&info);
        if (kr != want) {
            fprintf(stderr, "request %d returned 0x%x, expected 0x%x\n", attempt + 1, kr, want);
            return 1;
        }
        CHECK(committed == (kr == KERN_SUCCESS) && aborted == (kr != KERN_SUCCESS) && !upls);
        CHECK(kr != KERN_SUCCESS || (ram[DST][0] == 0xf0 && !memcmp(ram[DST], ram[DST] + 1, PAGE_SIZE - 1)));
        CHECK(slide_errors == (kr != KERN_SUCCESS && !again));  // an interruption is not a slide error
        CHECK(!top.locked && !file.locked && !top.paging_in_progress && !file.paging_in_progress && !top.refs);
        CHECK(!page.vmp_busy && !placeholder.vmp_busy && !allocations);
    }
    if (peek_line[0]) {                                         // the debug line may go away; while it is there it is right
        char want[64];
        snprintf(want, sizeof(want), "page_obj=%p top_obj=%p\n", (void *)(now->in_top ? &top : &file), (void *)(now->in_top ? NULL : &top));
        CHECK(strstr(peek_line, want));
    }
    return 0;
}
