/* Memory manager interface.
 *
 * Allocation never collects. When the nursery budget is used up the allocator
 * takes more chunks and asks the VM to collect at its next safepoint, so C
 * code can hold raw Values in locals without registering them.
 */
#ifndef QW_GC_H
#define QW_GC_H

#include "value.h"

typedef struct GCStats {
  uint64_t minor, major, promoted_words, evacuated, live_blocks, free_blocks;
  uint64_t alloc_words, remembered, minor_ns, major_ns, verified;
} GCStats;

typedef struct Alloc { /* nursery bump region; the JIT reads it through vm */
  uint8_t *ptr, *end;
} Alloc;

extern GCStats gc_stats;
extern bool gc_stress, gc_verify_always;

void gc_init(size_t nursery_bytes);
void gc_add_root(Value *slot);
Obj *gc_alloc_slow(int type, uint32_t words);
void gc_collect(bool major);
bool gc_pending(void);
void gc_request(bool major); /* collect at the next safepoint */
void gc_remember(Obj *o);
uint64_t gc_epoch(void);
int gc_verify(void);
Value gc_register_finaliser(Value object, Value proc);
Value gc_next_finalised(void);
void gc_track_resource(Value segment_or_port);

/* Implemented by the VM: report roots living in frames and VM registers. */
typedef void (*Visitor)(Value *slot);
void vm_visit_roots(Visitor visit);
void vm_visit_kont(Obj *kont, Visitor visit);
void vm_visit_code(Obj *code, Visitor visit);
void vm_release_segment(Obj *segment);
void port_release(Obj *port);
void vm_sweep_codes(bool major);
bool gc_resolve_weak(Value *slot); /* during a collection: is *slot alive? */

#endif
