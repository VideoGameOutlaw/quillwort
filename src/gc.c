/* Generational collector.
 *
 * Young objects live in bump-allocated nursery chunks. A minor collection
 * copies the survivors into the old space, which is an Immix-style mark-region
 * heap: 32 KiB blocks of 128 byte lines, allocated by bumping through runs of
 * free lines. A major collection marks from the roots and evacuates objects
 * out of sparsely occupied blocks. Objects over 1024 words go to a separate
 * large object list and never move.
 */
#include "gc.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

#include "vm.h"

enum { BLOCK_SIZE = 32768, LINE = 128, NLINES = BLOCK_SIZE / LINE, CHUNK = 1 << 18 };

typedef struct Block {
  struct Block *next;
  uint8_t evacuate, used;
  uint16_t live_lines;
  uint8_t mark[NLINES];
} Block;

enum { FIRST_LINE = (sizeof(Block) + LINE - 1) / LINE };

typedef struct Large {
  struct Large *next;
  uint64_t pad;
  Obj o;
} Large;

typedef struct Chunk { struct Chunk *next; uint8_t *data; } Chunk;
typedef struct Vec { Obj **p; size_t n, cap; } Vec;
typedef struct Finaliser { Value object, proc; } Finaliser;

GCStats gc_stats;
bool gc_stress, gc_verify_always;

static Chunk *chunks_used, *chunks_free;
static size_t nursery_budget, nursery_taken;
static Block *blocks, *free_blocks, *alloc_block;
static int alloc_line;                 /* next line to inspect in alloc_block */
static uint8_t *old_ptr, *old_end;     /* current hole */
static Block *overflow_block;
static uint8_t *over_ptr, *over_end;
static Large *large_list;
static size_t old_bytes, large_bytes, major_threshold = 48u << 20;
static uint8_t mark_state = F_MARK;
static bool in_major;
static Vec work, remembered, weaks, ephemerons;
static Value **roots;
static size_t nroots, roots_cap;
static Finaliser *finalisers;
static size_t nfin, fin_cap;
static Value finalised_queue = V_NIL;
static uint64_t epoch = 1;

static void vec_push(Vec *v, Obj *o) {
  if (v->n == v->cap) {
    v->cap = v->cap ? v->cap * 2 : 1024;
    v->p = realloc(v->p, v->cap * sizeof *v->p);
    if (!v->p) abort();
  }
  v->p[v->n++] = o;
}

static Block *block_of(const void *p) {
  return (Block *)((uintptr_t)p & ~(uintptr_t)(BLOCK_SIZE - 1));
}

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

uint64_t gc_epoch(void) { return epoch; }

/* --- nursery --------------------------------------------------------------- */
static void nursery_next_chunk(void) {
  Chunk *c = chunks_free;
  if (c) {
    chunks_free = c->next;
  } else {
    c = malloc(sizeof *c);
    c->data = malloc(CHUNK);
    if (!c->data) abort();
  }
  c->next = chunks_used;
  chunks_used = c;
  nursery_taken += CHUNK;
  vm.alloc.ptr = c->data;
  vm.alloc.end = c->data + CHUNK;
  if (nursery_taken > nursery_budget) vm_request_safepoint();
}

static bool major_requested, minor_requested;

void gc_request(bool major) {
  if (major) major_requested = true;
  else minor_requested = true;
  vm_request_safepoint();
}

bool gc_pending(void) {
  return gc_stress || minor_requested || major_requested || nursery_taken > nursery_budget || large_bytes + old_bytes > major_threshold;
}

static void init_header(Obj *o, int type, uint32_t words, uint8_t flags) {
  o->type = (uint8_t)type;
  o->flags = flags;
  o->aux = 0;
  o->size = words;
}

Obj *gc_alloc_slow(int type, uint32_t words) {
  size_t bytes = 8 + (size_t)words * 8;
  if (words <= 1024) {
    nursery_next_chunk();
    Obj *o = (Obj *)vm.alloc.ptr;
    vm.alloc.ptr += bytes;
    init_header(o, type, words, 0);
    return o;
  }
  Large *l = malloc(sizeof(Large) + bytes);
  if (!l) {
    fprintf(stderr, "quillwort: out of memory\n");
    exit(70);
  }
  l->next = large_list;
  large_list = l;
  large_bytes += bytes;
  init_header(&l->o, type, words, (uint8_t)(F_OLD | F_LARGE | mark_state));
  for (uint32_t i = 0; i < words; i++) l->o.f[i] = 0; /* traceable before init */
  gc_remember(&l->o);
  if (large_bytes + old_bytes > major_threshold) vm_request_safepoint();
  return &l->o;
}

void gc_remember(Obj *o) {
  o->flags |= F_REMEMBERED;
  vec_push(&remembered, o);
}

void gc_add_root(Value *slot) {
  if (nroots == roots_cap) {
    roots_cap = roots_cap ? roots_cap * 2 : 64;
    roots = realloc(roots, roots_cap * sizeof *roots);
  }
  roots[nroots++] = slot;
}

/* --- old space ------------------------------------------------------------- */
static Block *take_block(void) {
  Block *b = free_blocks;
  if (b) {
    free_blocks = b->next;
  } else {
    /* map 32 blocks at once, aligned by over-allocating one block */
    size_t n = 32 * (size_t)BLOCK_SIZE;
    uint8_t *raw = mmap(NULL, n + BLOCK_SIZE, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) {
      fprintf(stderr, "quillwort: out of memory\n");
      exit(70);
    }
    uint8_t *base = (uint8_t *)(((uintptr_t)raw + BLOCK_SIZE - 1) & ~(uintptr_t)(BLOCK_SIZE - 1));
    for (int i = 31; i > 0; i--) {
      Block *x = (Block *)(base + (size_t)i * BLOCK_SIZE);
      x->next = free_blocks;
      free_blocks = x;
    }
    b = (Block *)base;
  }
  memset(b, 0, sizeof *b);
  b->used = 1;
  return b;
}

/* Find the next run of free lines; line marks are conservative and current. */
static void next_hole(void) {
  for (;;) {
    if (alloc_block) {
      Block *b = alloc_block;
      int i = alloc_line;
      while (i < NLINES && b->mark[i]) i++;
      if (i < NLINES) {
        int j = i;
        while (j < NLINES && !b->mark[j]) j++;
        alloc_line = j;
        old_ptr = (uint8_t *)b + (size_t)i * LINE;
        old_end = (uint8_t *)b + (size_t)j * LINE;
        return;
      }
      do alloc_block = alloc_block->next;
      while (alloc_block && (alloc_block->evacuate || alloc_block->live_lines > NLINES - 8));
      alloc_line = FIRST_LINE;
      if (alloc_block) continue;
    }
    /* A fresh block goes to the head of the list and is consumed whole. */
    Block *b = take_block();
    b->next = blocks;
    blocks = b;
    old_ptr = (uint8_t *)b + (size_t)FIRST_LINE * LINE;
    old_end = (uint8_t *)b + BLOCK_SIZE;
    b->live_lines = NLINES;
    memset(b->mark, 1, NLINES);
    return;
  }
}

static void mark_lines(Obj *o) {
  Block *b = block_of(o);
  size_t bytes = 8 + (size_t)o->size * 8;
  size_t first = ((uint8_t *)o - (uint8_t *)b) / LINE;
  size_t last = ((uint8_t *)o + bytes - 1 - (uint8_t *)b) / LINE;
  for (size_t i = first; i <= last; i++) b->mark[i] = 1;
}

static Obj *old_alloc(size_t bytes) {
  if (bytes > (size_t)(old_end - old_ptr) && bytes > LINE) {
    /* Medium objects use a dedicated fresh block instead of wasting holes. */
    if (bytes > (size_t)(over_end - over_ptr)) {
      overflow_block = take_block();
      overflow_block->next = blocks;
      blocks = overflow_block;
      overflow_block->live_lines = NLINES;
      memset(overflow_block->mark, 1, NLINES);
      over_ptr = (uint8_t *)overflow_block + (size_t)FIRST_LINE * LINE;
      over_end = (uint8_t *)overflow_block + BLOCK_SIZE;
    }
    Obj *o = (Obj *)over_ptr;
    over_ptr += bytes;
    return o;
  }
  while (bytes > (size_t)(old_end - old_ptr)) next_hole();
  Obj *o = (Obj *)old_ptr;
  old_ptr += bytes;
  return o;
}

static bool is_raw(int type) {
  return type == T_FLONUM || type == T_BIGNUM || type == T_BYTES || type == T_PRIM ||
         type == T_SEGMENT || type == T_PORT;
}

static bool is_forwarded(Obj *o) { return o->type == T_FORWARD; }
static Obj *forward_target(Obj *o) { return (Obj *)(*(uint64_t *)o >> 8); }

static Obj *copy_to_old(Obj *o) {
  size_t bytes = 8 + (size_t)o->size * 8;
  Obj *n = old_alloc(bytes);
  memcpy(n, o, bytes);
  n->flags = (uint8_t)((o->flags & F_IMMUTABLE) | F_OLD | mark_state);
  mark_lines(n);
  old_bytes += bytes;
  gc_stats.promoted_words += bytes / 8;
  *(uint64_t *)o = ((uint64_t)(uintptr_t)n << 8) | T_FORWARD;
  if (!is_raw(n->type)) vec_push(&work, n);
  return n;
}

static void visit(Value *slot) {
  Value v = *slot;
  if (!is_ptr(v)) return;
  Obj *o = obj(v);
  if (is_forwarded(o)) {
    *slot = mkptr(forward_target(o));
    return;
  }
  if (!(o->flags & F_OLD)) {
    *slot = mkptr(copy_to_old(o));
    return;
  }
  if (!in_major || (o->flags & F_MARK) == mark_state) return;
  if (!(o->flags & F_LARGE)) {
    if (block_of(o)->evacuate) {
      gc_stats.evacuated++;
      *slot = mkptr(copy_to_old(o));
      return;
    }
    mark_lines(o);
    old_bytes += 8 + (size_t)o->size * 8;
  }
  o->flags = (uint8_t)((o->flags & ~F_MARK) | mark_state);
  if (!is_raw(o->type)) vec_push(&work, o);
}

static void trace(Obj *o) {
  if (is_raw(o->type)) return;
  switch (o->type) {
    case T_WEAK:
      vec_push(&weaks, o);
      visit(&o->f[1]);
      return;
    case T_EPHEMERON: vec_push(&ephemerons, o); return;
    case T_KONT: vm_visit_kont(o, visit); return;
    case T_CODE: vm_visit_code(o, visit); return;
    default:
      for (uint32_t i = 0; i < o->size; i++) visit(&o->f[i]);
  }
}

/* Has the collection in progress reached the object in *slot? Updates it. */
bool gc_resolve_weak(Value *slot) {
  if (!is_ptr(*slot)) return true;
  Obj *o = obj(*slot);
  if (is_forwarded(o)) {
    *slot = mkptr(forward_target(o));
    return true;
  }
  if (!(o->flags & F_OLD)) return false;
  return !in_major || (o->flags & F_MARK) == mark_state;
}

static void drain(void) {
  for (;;) {
    while (work.n) trace(work.p[--work.n]);
    /* ephemerons: the value is reachable only once the key is */
    size_t kept = 0;
    bool progress = false;
    for (size_t i = 0; i < ephemerons.n; i++) {
      Obj *e = ephemerons.p[i];
      if (gc_resolve_weak(&e->f[0])) {
        visit(&e->f[1]);
        progress = true;
      } else {
        ephemerons.p[kept++] = e;
      }
    }
    ephemerons.n = kept;
    if (!progress && !work.n) return;
  }
}

static void process_finalisers(void) {
  size_t kept = 0, n = nfin;
  for (size_t i = 0; i < n; i++) {
    Finaliser f = finalisers[i];
    if (gc_resolve_weak(&f.object)) {
      visit(&f.proc);
      finalisers[kept++] = f;
    } else {
      visit(&f.object);
      visit(&f.proc);
      if (!vm.alloc.ptr) nursery_next_chunk();
      Obj *a = alloc(T_PAIR, 2); /* promoted by the visit below */
      a->f[0] = f.object;
      a->f[1] = f.proc;
      Obj *b = alloc(T_PAIR, 2);
      b->f[0] = mkptr(a);
      b->f[1] = finalised_queue;
      finalised_queue = mkptr(b);
      visit(&finalised_queue);
      vm_request_safepoint();
    }
  }
  nfin = kept;
}

Value gc_register_finaliser(Value object, Value proc) {
  if (!is_ptr(object)) return V_FALSE;
  if (nfin == fin_cap) {
    fin_cap = fin_cap ? fin_cap * 2 : 64;
    finalisers = realloc(finalisers, fin_cap * sizeof *finalisers);
  }
  finalisers[nfin++] = (Finaliser){object, proc};
  return V_TRUE;
}

Value gc_next_finalised(void) {
  if (finalised_queue == V_NIL) return V_FALSE;
  Value r = car(finalised_queue);
  finalised_queue = cdr(finalised_queue);
  return r;
}

/* --- sweeping -------------------------------------------------------------- */
static void prepare_major(void) {
  mark_state ^= F_MARK;
  old_bytes = 0;
  for (Block *b = blocks; b; b = b->next) {
    memset(b->mark, 0, NLINES);
    b->live_lines = NLINES;
  }
  /* allocate survivors into fresh blocks while marks are being rebuilt */
  alloc_block = NULL;
  old_ptr = old_end = over_ptr = over_end = NULL;
}

static void sweep_major(void) {
  Block *keep = NULL, *next;
  size_t sparse = 0;
  gc_stats.live_blocks = gc_stats.free_blocks = 0;
  for (Block *b = blocks; b; b = next) {
    next = b->next;
    int live = 0;
    for (int i = FIRST_LINE; i < NLINES; i++) live += b->mark[i];
    if (live == 0 || b->evacuate) {
      b->used = 0;
      b->next = free_blocks;
      free_blocks = b;
      gc_stats.free_blocks++;
    } else {
      b->live_lines = (uint16_t)live;
      /* the emptiest blocks stay closed until the next major collection moves
       * their contents out; at most a third of the heap at a time */
      b->evacuate = live < (NLINES - FIRST_LINE) / 4 && sparse * 2 <= gc_stats.live_blocks;
      sparse += b->evacuate;
      b->next = keep;
      keep = b;
      gc_stats.live_blocks++;
    }
  }
  blocks = keep;
  Large **pp = &large_list;
  while (*pp) {
    Large *l = *pp;
    if ((l->o.flags & F_MARK) != mark_state) {
      *pp = l->next;
      large_bytes -= 8 + (size_t)l->o.size * 8;
      free(l);
    } else {
      pp = &l->next;
    }
  }
  old_ptr = old_end = over_ptr = over_end = NULL;
  alloc_block = blocks;
  alloc_line = FIRST_LINE;
  while (alloc_block && (alloc_block->evacuate || alloc_block->live_lines > NLINES - 8))
    alloc_block = alloc_block->next;
  size_t live = old_bytes + large_bytes;
  major_threshold = live * 2 > (48u << 20) ? live * 2 : 48u << 20;
}

/* Stack segments and ports own malloc memory; free it when they die. */
static Vec resources;

static void release_dead_resources(void) {
  size_t kept = 0;
  for (size_t i = 0; i < resources.n; i++) {
    Value v = mkptr(resources.p[i]);
    if (gc_resolve_weak(&v)) resources.p[kept++] = obj(v);
    else if (resources.p[i]->type == T_PORT) port_release(resources.p[i]);
    else vm_release_segment(resources.p[i]);
  }
  resources.n = kept;
}

void gc_track_resource(Value v) { vec_push(&resources, obj(v)); }

/* --- collection ------------------------------------------------------------ */
void gc_collect(bool major) {
  uint64_t start = now_ns();
  if (large_bytes + old_bytes > major_threshold || major_requested) major = true;
  major_requested = minor_requested = false;
  in_major = major;
  if (gc_stress && epoch % 1024 == 0) in_major = major = true;
  if (major) prepare_major();

  Chunk *from = chunks_used;
  chunks_used = NULL;
  vm.alloc.ptr = vm.alloc.end = NULL;
  for (Chunk *c = from; c; c = c->next) gc_stats.alloc_words += CHUNK / 8;
  nursery_taken = 0;

  for (size_t i = 0; i < nroots; i++) visit(roots[i]);
  visit(&finalised_queue);
  vm_visit_roots(visit);
  gc_stats.remembered += remembered.n;
  for (size_t i = 0; i < remembered.n; i++) {
    Obj *o = remembered.p[i];
    if (is_forwarded(o)) continue; /* evacuated during this major collection */
    o->flags &= (uint8_t)~F_REMEMBERED;
    if (!major) trace(o);
  }
  remembered.n = 0;
  drain();
  process_finalisers();
  drain();
  for (size_t i = 0; i < weaks.n; i++)
    if (!gc_resolve_weak(&weaks.p[i]->f[0])) weaks.p[i]->f[0] = V_FALSE;
  for (size_t i = 0; i < ephemerons.n; i++)
    ephemerons.p[i]->f[0] = ephemerons.p[i]->f[1] = V_FALSE;
  weaks.n = ephemerons.n = 0;
  release_dead_resources();
  vm_sweep_codes(major);
  if (major) sweep_major();

  while (from) {
    Chunk *next = from->next;
    if (gc_verify_always || gc_stress) memset(from->data, 0x5d, CHUNK);
    from->next = chunks_free;
    chunks_free = from;
    from = next;
  }
  if (!vm.alloc.ptr) nursery_next_chunk();
  epoch++;
  in_major = false;
  if (major) gc_stats.major++, gc_stats.major_ns += now_ns() - start;
  else gc_stats.minor++, gc_stats.minor_ns += now_ns() - start;
  /* the verifier walks the whole heap; under stress sample it */
  if (gc_verify_always && (!gc_stress || epoch % 256 == 0)) gc_verify();
}

void gc_init(size_t nursery_bytes) {
  nursery_budget = nursery_bytes;
  nursery_next_chunk();
}

/* --- verifier --------------------------------------------------------------
 * Walks everything reachable and checks each pointer lands in a known space,
 * headers are plausible, and old objects holding young pointers are remembered.
 */
typedef struct Seen { Obj **slot; size_t n, cap; } Seen;
static Seen seen;
static Obj *verify_holder;

static void verify_fail(const char *why, Value v) {
  fprintf(stderr, "heap verifier: %s: %#llx", why, (unsigned long long)v);
  if (verify_holder)
    fprintf(stderr, " held by type %d size %u", verify_holder->type, verify_holder->size);
  fprintf(stderr, "\n");
  abort();
}

static bool seen_add(Obj *o) {
  if ((seen.n + 1) * 2 > seen.cap) {
    Seen old = seen;
    seen.cap = old.cap ? old.cap * 2 : 1 << 16;
    seen.slot = calloc(seen.cap, sizeof *seen.slot);
    seen.n = 0;
    for (size_t i = 0; i < old.cap; i++)
      if (old.slot[i]) seen_add(old.slot[i]);
    free(old.slot);
  }
  size_t h = ((uintptr_t)o >> 3) * 0x9e3779b97f4a7c15u >> 20 & (seen.cap - 1);
  while (seen.slot[h]) {
    if (seen.slot[h] == o) return false;
    h = (h + 1) & (seen.cap - 1);
  }
  seen.slot[h] = o;
  seen.n++;
  return true;
}

static bool in_nursery(Obj *o) {
  for (Chunk *c = chunks_used; c; c = c->next)
    if ((uint8_t *)o >= c->data && (uint8_t *)o < c->data + CHUNK) return true;
  return false;
}

static void verify_visit(Value *slot) {
  Value v = *slot;
  if (!is_ptr(v)) {
    if ((v & 1) && (v & 7) != 3) verify_fail("bad tag", v);
    return;
  }
  Obj *o = obj(v);
  if (!(o->flags & F_OLD) && !in_nursery(o)) verify_fail("pointer outside the heap", v);
  if (o->type == T_FREE || o->type >= T_LIMIT) verify_fail("bad object type", v);
  if ((o->flags & F_OLD) && !(o->flags & F_LARGE) && !block_of(o)->used)
    verify_fail("pointer into a free block", v);
  if (verify_holder && (verify_holder->flags & F_OLD) && !(o->flags & F_OLD) &&
      !(verify_holder->flags & F_REMEMBERED))
    verify_fail("unremembered old to young pointer", v);
  if (seen_add(o)) vec_push(&work, o);
}

int gc_verify(void) {
  verify_holder = NULL;
  for (size_t i = 0; i < nroots; i++) verify_visit(roots[i]);
  verify_visit(&finalised_queue);
  vm_visit_roots(verify_visit);
  while (work.n) {
    Obj *o = work.p[--work.n];
    verify_holder = o;
    if (is_raw(o->type)) continue;
    if (o->type == T_KONT) vm_visit_kont(o, verify_visit);
    else if (o->type == T_CODE) vm_visit_code(o, verify_visit);
    else
      for (uint32_t i = 0; i < o->size; i++) verify_visit(&o->f[i]);
  }
  verify_holder = NULL;
  int n = (int)seen.n;
  free(seen.slot);
  seen = (Seen){0};
  gc_stats.verified++;
  return n;
}
