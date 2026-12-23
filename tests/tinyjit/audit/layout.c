#include "quickjs.c"
int main(void) {
#define SIZEOF(v) printf("%s %zu\n", #v, sizeof(v))
    SIZEOF(JSValue); SIZEOF(JSRuntime); SIZEOF(JSContext); SIZEOF(JSFunctionBytecode);
#ifdef CONFIG_JIT
    SIZEOF(JITFrame); SIZEOF(JITGraph); SIZEOF(JITEmitter); SIZEOF(JITCode);
    SIZEOF(JITExit); SIZEOF(JITSnapshot); SIZEOF(JITSite); SIZEOF(JITField);
    SIZEOF(JITReceivers);SIZEOF(JITConstructor);
    printf("gp=%d fp=%d spills=%d\n",JIT_REGS,JIT_FREGS,JIT_SPILLS);
#endif
}
