/* LF2000 call adapters for Cinnamon's newer explicit-other runner API. */
#ifndef BS_NATIVE_PORT_COMPAT_H
#define BS_NATIVE_PORT_COMPAT_H
#include "runner.h"
#include "vm.h"
static inline void NativePort_executeEventFromObject(Runner* runner,Instance* self,
        Instance* other,int32_t object,int32_t type,int32_t subtype) {
    VMContext* ctx=runner->vmContext;
    Instance* previous=ctx->otherInstance;int32_t previousId=ctx->otherId;
    ctx->otherInstance=other;ctx->otherId=other?(int32_t)other->instanceId:-1;
    Runner_executeEventFromObject(runner,self,object,type,subtype);
    ctx->otherInstance=previous;ctx->otherId=previousId;
}
#endif
