#ifndef QW_EMBEDDED_H
#define QW_EMBEDDED_H
#include <stddef.h>
typedef struct Embedded { const char *name, *text; size_t size; } Embedded;
extern const Embedded embedded[];
#endif
