/* Use the same runtime allocator as SSA analysis. SLJIT still owns the
   W^X implementation. Charge exactly the size requested by the backend. */
#include "quickjs.h"
#include "allocator.h"

#define SLJIT_MALLOC(size, data) js_malloc_rt((data), (size))
#define SLJIT_FREE(ptr, data) js_free_rt((data), (ptr))
#define SLJIT_MALLOC_EXEC(size, data) js_jit_alloc_exec((size), (data))
#include "sljitLir.c"
