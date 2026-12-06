#ifndef BS_CRASH_DIAGNOSTICS_H
#define BS_CRASH_DIAGNOSTICS_H
/* Fatal-signal output uses fixed storage and async-signal-safe syscalls. */
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#if defined(__linux__)
#include <ucontext.h>
#endif

enum { BS_CRASH_STARTUP, BS_CRASH_INPUT, BS_CRASH_LOGIC, BS_CRASH_AUDIO,
       BS_CRASH_RENDER, BS_CRASH_PRESENT, BS_CRASH_ROOM, BS_CRASH_PACING };
static volatile sig_atomic_t bsCrashRoom=-1,bsCrashFrame,bsCrashPhase;
static union { long double alignment; unsigned char bytes[65536]; } bsCrashStack;
static char* bsCrashText(char* p,const char* text) { while(*text)*p++=*text++; return p; }
static char* bsCrashNumber(char* p,uint64_t value,unsigned base) {
    char digits[32];unsigned n=0;
    do { digits[n++]="0123456789abcdef"[value%base];value/=base; } while(value);
    while(n)*p++=digits[--n];return p;
}
static char* bsCrashSigned(char* p,sig_atomic_t value) {
    if(value<0){*p++='-';return bsCrashNumber(p,0-(uint64_t)(int64_t)value,10);}
    return bsCrashNumber(p,(uint64_t)value,10);
}
static void bsCrashWrite(const char* text,size_t length) {
    while(length) {ssize_t n=write(STDERR_FILENO,text,length);if(n<=0)return;text+=n;length-=(size_t)n;}
}
static void bsCrashPrepareStack(void) {
    stack_t current;
    if(sigaltstack(NULL,&current)==0 && (current.ss_flags&SS_DISABLE)) {
        stack_t stack={0};stack.ss_sp=bsCrashStack.bytes;stack.ss_size=sizeof(bsCrashStack.bytes);
        (void)sigaltstack(&stack,NULL);
    }
}
static void bsCrashReport(int signalNumber,const siginfo_t* info,void* context) {
    uintptr_t pc=0,lr=0,sp=0;
#if defined(__linux__) && defined(__arm__)
    if(context){ucontext_t* c=(ucontext_t*)context;pc=c->uc_mcontext.arm_pc;lr=c->uc_mcontext.arm_lr;sp=c->uc_mcontext.arm_sp;}
#elif defined(__linux__) && defined(__x86_64__) && defined(REG_RIP)
    if(context){ucontext_t* c=(ucontext_t*)context;pc=c->uc_mcontext.gregs[REG_RIP];sp=c->uc_mcontext.gregs[REG_RSP];}
#else
    (void)context;
#endif
    static const char* phases[]={"startup","input","logic","audio","render","present","room","pacing"};
    char line[512];char* p=bsCrashText(line,"CRASH signal=");p=bsCrashNumber(p,(unsigned)signalNumber,10);
    p=bsCrashText(p," address=0x");p=bsCrashNumber(p,info?(uintptr_t)info->si_addr:0,16);
    p=bsCrashText(p," pc=0x");p=bsCrashNumber(p,pc,16);
    p=bsCrashText(p," lr=0x");p=bsCrashNumber(p,lr,16);
    p=bsCrashText(p," sp=0x");p=bsCrashNumber(p,sp,16);
    p=bsCrashText(p," room=");p=bsCrashSigned(p,bsCrashRoom);
    p=bsCrashText(p," frame=");p=bsCrashSigned(p,bsCrashFrame);
    p=bsCrashText(p," phase=");sig_atomic_t phase=bsCrashPhase;
    p=bsCrashText(p,phase>=0 && phase<8?phases[phase]:"unknown");*p++='\n';
    bsCrashWrite(line,(size_t)(p-line));
#ifdef __linux__
    int fd=open("/proc/self/maps",O_RDONLY);
    if(fd>=0) {
        static const char begin[]="CRASH maps begin\n",end[]="CRASH maps end\n";
        bsCrashWrite(begin,sizeof(begin)-1);
        char buffer[2048];size_t total=0;ssize_t count;
        while(total<32768 && (count=read(fd,buffer,sizeof(buffer)))>0){bsCrashWrite(buffer,(size_t)count);total+=(size_t)count;}
        close(fd);bsCrashWrite(end,sizeof(end)-1);
    }
#endif
}
#endif
