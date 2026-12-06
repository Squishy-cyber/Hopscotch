/* Opt-in Linux diagnostics, compiled entirely out of quiet executables.
 * Major-stage snapshots use RUSAGE_THREAD; frame endpoints also sample SELF
 * to separate worker faults from main-thread faults. No GPU synchronization,
 * per-draw probes, memory touching or background preloading is introduced. */
#if defined(__linux__) && !defined(BS_PROFILE_COMPILED_OUT)
#include <sys/resource.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifndef BS_STALL_CLOCK
#define BS_STALL_CLOCK nowNanos
#endif
#ifndef BS_STALL_USAGE
#define BS_STALL_USAGE getrusage
#endif
#ifndef BS_STALL_OPEN
#define BS_STALL_OPEN fopen
#endif
#define BS_STALL_EVENTS 4u
#define BS_STALL_MAPS 24u
#define BS_STALL_MAP_PAGES 8192u
typedef struct {uint64_t wall,cpu,minor,major,voluntary,involuntary,inblock,outblock;} BSStallUsage;
typedef struct {
    uint64_t frame,wall,cpu,backgroundCpu,mainMajor,backgroundMajor,voluntary,involuntary,inblock,outblock;
    uint64_t worstWall,worstMajor;int room;unsigned phase;bool shown,mainKnown,processKnown;
} BSStallEvent;
typedef struct {uint64_t rchar,readBytes,syscr;bool known;} BSStallIO;
typedef struct {uint64_t swapKiB,pgmajfault,swapin,swapout;bool statusKnown,vmKnown;} BSStallSystem;
typedef struct {
    uintptr_t start,end;uint64_t offset,inode;unsigned devMajor,devMinor,pages,resident;
    char name[80];bool known;
} BSStallMap;
static struct {
    bool enabled,active,baseline,threadKnown,processKnown,windowThreadKnown,windowProcessKnown;
    unsigned phase,eventCount,mapCount;uint64_t frame,start,phaseStart,frames,shown,wall,cpu;
    uint64_t mainMajor,backgroundMajor,voluntary,involuntary,inblock,outblock,maxWall;
    int room;struct rusage threadStart,processStart,previousThread,windowThread,windowProcess;
    unsigned phaseSamples[BS_STALL_PHASES],phaseUnknown[BS_STALL_PHASES];
    BSStallUsage phases[BS_STALL_PHASES],framePhases[BS_STALL_PHASES];
    BSStallEvent events[BS_STALL_EVENTS];BSStallIO io;BSStallSystem system;
    BSStallMap maps[BS_STALL_MAPS];
} bsStall;
typedef char BSStallDiagnosticBudget[sizeof(bsStall)<=16384?1:-1];
static const char* const bsStallNames[BS_STALL_PHASES]={"input","logic","audio","setup","views","compose","gui","replay","present","room","other"};
static uint64_t bsStallDelta(uint64_t a,uint64_t b){return b>=a?b-a:0;}
static uint64_t bsStallTime(struct timeval t){return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_usec*1000;}
static uint64_t bsStallCpu(const struct rusage* r){return bsStallTime(r->ru_utime)+bsStallTime(r->ru_stime);}
static uint64_t bsStallCount(long a,long b){return a>=0 && b>=a?(uint64_t)(b-a):0;}
static BSStallIO bsStallReadIO(void){
    BSStallIO r={0};FILE* f=BS_STALL_OPEN("/proc/self/io","r");if(!f)return r;
    char line[160];unsigned found=0;
    while(fgets(line,sizeof(line),f)){
        unsigned long long n;
        if(sscanf(line,"rchar: %llu",&n)==1){r.rchar=n;found|=1;}
        else if(sscanf(line,"read_bytes: %llu",&n)==1){r.readBytes=n;found|=2;}
        else if(sscanf(line,"syscr: %llu",&n)==1){r.syscr=n;found|=4;}
    }
    fclose(f);r.known=found==7;return r;
}
static BSStallSystem bsStallReadSystem(void){
    BSStallSystem r={0};char line[160];FILE* f=BS_STALL_OPEN("/proc/self/status","r");
    if(f){while(fgets(line,sizeof(line),f)){unsigned long long n;if(sscanf(line,"VmSwap: %llu kB",&n)==1){r.swapKiB=n;r.statusKnown=true;break;}}fclose(f);}
    f=BS_STALL_OPEN("/proc/vmstat","r");unsigned found=0;
    if(f){while(fgets(line,sizeof(line),f)){unsigned long long n;
        if(sscanf(line,"pgmajfault %llu",&n)==1){r.pgmajfault=n;found|=1;}
        else if(sscanf(line,"pswpin %llu",&n)==1){r.swapin=n;found|=2;}
        else if(sscanf(line,"pswpout %llu",&n)==1){r.swapout=n;found|=4;}}
        fclose(f);r.vmKnown=found==7;}
    return r;
}
/* mincore reports existing residency; it does not fault the mapped contents
 * in. Limit the inventory to24 executable file maps and8192 pages (32MiB on
 * the target). Anonymous, device and large mappings are deliberately omitted. */
static unsigned bsStallReadMaps(BSStallMap out[BS_STALL_MAPS]){
    FILE* f=BS_STALL_OPEN("/proc/self/maps","r");if(!f)return 0;
    long pageSize=sysconf(_SC_PAGESIZE);if(pageSize<=0){fclose(f);return 0;}
    unsigned count=0,total=0;char line[512];unsigned char resident[BS_STALL_MAP_PAGES];
    while(count<BS_STALL_MAPS && fgets(line,sizeof(line),f)){
        unsigned long a,b,offset;unsigned major,minor;unsigned long long inode;char perms[8];int used=0;
        if(sscanf(line,"%lx-%lx %7s %lx %x:%x %llu %n",&a,&b,perms,&offset,&major,&minor,&inode,&used)!=7)continue;
        const char* name=line+used;while(*name==' ')++name;
        if(perms[2]!='x' || *name!='/' || !inode || b<=a || !strncmp(name,"/dev/",5))continue;
        uint64_t bytes=(uint64_t)b-a,pages=(bytes+(unsigned long)pageSize-1)/(unsigned long)pageSize;
        if(!pages || pages>BS_STALL_MAP_PAGES-total)continue;
        BSStallMap* m=&out[count++];memset(m,0,sizeof(*m));
        m->start=a;m->end=b;m->offset=offset;m->inode=inode;m->devMajor=major;m->devMinor=minor;m->pages=(unsigned)pages;total+=m->pages;
        const char* base=strrchr(name,'/');base=base?base+1:name;size_t len=strcspn(base,"\r\n");if(len>=sizeof(m->name))len=sizeof(m->name)-1;
        memcpy(m->name,base,len);m->name[len]=0;
        if(mincore((void*)m->start,(size_t)bytes,resident)==0){m->known=true;for(unsigned i=0;i<m->pages;++i)m->resident+=resident[i]&1;}
    }
    fclose(f);return count;
}
/* Free system RAM can be fragmented while a GPU command heap requires a
 * physically contiguous256KiB allocation. Inspect bounded buddy counters at
 * the existing report cadence; never compact, fault in or allocate memory. */
typedef struct {unsigned node,neededOrder;uint64_t units,largest;char zone[24];} BSStallBuddy;
static bool bsStallParseBuddy(const char* line,uint64_t pageSize,BSStallBuddy* out){
    if(!line || !pageSize || !out)return false;
    *out=(BSStallBuddy){0};int used=0;
    if(sscanf(line,"Node %u, zone %23s %n",&out->node,out->zone,&used)!=2 || used<=0)return false;
    if(strcmp(out->zone,"DMA") && strcmp(out->zone,"DMA32") && strcmp(out->zone,"Normal"))return false;
    uint64_t minimum=pageSize;
    while(minimum<262144 && out->neededOrder<31){minimum*=2;++out->neededOrder;}
    const char* cursor=line+used;unsigned count=0;
    while(count<32){
        while(*cursor==' ' || *cursor=='\t')++cursor;
        if(!*cursor || *cursor=='\n' || *cursor=='\r')break;
        if(*cursor<'0' || *cursor>'9')return false;
        char* end;uint64_t n=strtoull(cursor,&end,10);if(end==cursor)return false;cursor=end;
        if(n){
            if(pageSize>(UINT64_MAX>>count))return false;
            out->largest=pageSize<<count;
            if(count>=out->neededOrder){unsigned shift=count-out->neededOrder;
                if(n>(UINT64_MAX>>shift) || out->units>UINT64_MAX-(n<<shift))return false;
                out->units+=n<<shift;
            }
        }
        ++count;
    }
    return count>0;
}
static void bsStallReportBuddy(void){
    FILE* f=BS_STALL_OPEN("/proc/buddyinfo","r");long pageSize=sysconf(_SC_PAGESIZE);unsigned reports=0;
    if(f){
        char line[384];
        while(reports<4 && fgets(line,sizeof(line),f)){
            BSStallBuddy b;if(pageSize<=0 || !bsStallParseBuddy(line,(uint64_t)pageSize,&b))continue;
            fprintf(stderr,"STALL buddy known=1 node=%u zone=%s page_KiB=%lu needed_KiB=256 order=%u free_256KiB_units=%llu largest_KiB=%llu\n",
                b.node,b.zone,(unsigned long)pageSize/1024,b.neededOrder,(unsigned long long)b.units,(unsigned long long)b.largest/1024);
            ++reports;
        }
        fclose(f);
    }
    if(!reports)fprintf(stderr,"STALL buddy known=0 needed_KiB=256\n");
}
static bool bsStallSameMap(const BSStallMap* a,const BSStallMap* b){
    return a->start==b->start && a->end==b->end && a->offset==b->offset && a->inode==b->inode && a->devMajor==b->devMajor && a->devMinor==b->devMinor;
}
static void bsStallBaseline(void){
    bsStall.io=bsStallReadIO();bsStall.system=bsStallReadSystem();
    bsStall.mapCount=bsStallReadMaps(bsStall.maps);
    bsStall.windowProcessKnown=BS_STALL_USAGE(RUSAGE_SELF,&bsStall.windowProcess)==0;
    bsStall.windowThreadKnown=BS_STALL_USAGE(RUSAGE_THREAD,&bsStall.windowThread)==0;
    bsStall.baseline=true;
    if(!bsStall.io.known)fprintf(stderr,"STALL: /proc/self/io unavailable; read-byte counters will be marked io_known=0; use fault/block/swap and code-residency evidence\n");
}
void BSStall_init(void){
    memset(&bsStall,0,sizeof(bsStall));const char* value=getenv("BUTTERSCOTCH_PROFILE_STALLS");
    bsStall.enabled=bsProfileEnabled && value && *value && strcmp(value,"0");
    if(bsStall.enabled){
        fprintf(stderr,"STALL: stage fault/CPU/wait attribution enabled; main-thread and background faults are separate; intentional frame pacing is excluded; wait includes descheduling/IO/driver waits, not GPU-only; background_cpu covers other process threads; code residency scans are bounded to24 maps/8192 pages at each performance summary\n");
    }
}
static void bsStallClosePhase(void){
    uint64_t now=BS_STALL_CLOCK();struct rusage r;
    bool known=BS_STALL_USAGE(RUSAGE_THREAD,&r)==0;
    BSStallUsage delta={.wall=bsStallDelta(bsStall.phaseStart,now)};
    ++bsStall.phaseSamples[bsStall.phase];
    if(!known || !bsStall.threadKnown)++bsStall.phaseUnknown[bsStall.phase];
    if(known && bsStall.threadKnown){
        delta.cpu=bsStallDelta(bsStallCpu(&bsStall.previousThread),bsStallCpu(&r));
        delta.minor=bsStallCount(bsStall.previousThread.ru_minflt,r.ru_minflt);delta.major=bsStallCount(bsStall.previousThread.ru_majflt,r.ru_majflt);
        delta.voluntary=bsStallCount(bsStall.previousThread.ru_nvcsw,r.ru_nvcsw);delta.involuntary=bsStallCount(bsStall.previousThread.ru_nivcsw,r.ru_nivcsw);
        delta.inblock=bsStallCount(bsStall.previousThread.ru_inblock,r.ru_inblock);delta.outblock=bsStallCount(bsStall.previousThread.ru_oublock,r.ru_oublock);
    }
    BSStallUsage* sum=&bsStall.phases[bsStall.phase];BSStallUsage* frame=&bsStall.framePhases[bsStall.phase];
#define BS_STALL_ACCUMULATE(field) sum->field+=delta.field;frame->field+=delta.field
    BS_STALL_ACCUMULATE(wall);BS_STALL_ACCUMULATE(cpu);BS_STALL_ACCUMULATE(minor);BS_STALL_ACCUMULATE(major);
    BS_STALL_ACCUMULATE(voluntary);BS_STALL_ACCUMULATE(involuntary);BS_STALL_ACCUMULATE(inblock);BS_STALL_ACCUMULATE(outblock);
#undef BS_STALL_ACCUMULATE
    if(known)bsStall.previousThread=r;bsStall.threadKnown=bsStall.threadKnown && known;bsStall.phaseStart=now;
}
void BSStall_beginFrame(uint64_t frame,int room){
    if(!bsStall.enabled)return;
    if(!bsStall.baseline)bsStallBaseline();
    bsStall.frame=frame;bsStall.room=room;bsStall.phase=BS_STALL_INPUT;bsStall.active=true;
    memset(bsStall.framePhases,0,sizeof(bsStall.framePhases));
    bsStall.processKnown=BS_STALL_USAGE(RUSAGE_SELF,&bsStall.processStart)==0;
    bsStall.threadKnown=BS_STALL_USAGE(RUSAGE_THREAD,&bsStall.threadStart)==0;
    bsStall.previousThread=bsStall.threadStart;bsStall.start=bsStall.phaseStart=BS_STALL_CLOCK();
}
void BSStall_phase(BSStallPhase phase){
    if(!bsStall.enabled || !bsStall.active || (unsigned)phase>=BS_STALL_PHASES || bsStall.phase==(unsigned)phase)return;
    bsStallClosePhase();bsStall.phase=(unsigned)phase;
}
static uint64_t bsStallScore(const BSStallEvent* e){return e->wall+(e->mainMajor+e->backgroundMajor)*UINT64_C(1000000);}
void BSStall_endFrame(bool shown){
    if(!bsStall.enabled || !bsStall.active)return;
    bsStallClosePhase();bsStall.active=false;struct rusage processEnd;
    bool processKnown=bsStall.processKnown && BS_STALL_USAGE(RUSAGE_SELF,&processEnd)==0;
    BSStallEvent event={.frame=bsStall.frame,.room=bsStall.room,.shown=shown,.mainKnown=bsStall.threadKnown,.processKnown=processKnown,
        .wall=bsStallDelta(bsStall.start,bsStall.phaseStart)};
    if(event.mainKnown){event.cpu=bsStallDelta(bsStallCpu(&bsStall.threadStart),bsStallCpu(&bsStall.previousThread));
        event.mainMajor=bsStallCount(bsStall.threadStart.ru_majflt,bsStall.previousThread.ru_majflt);
        event.voluntary=bsStallCount(bsStall.threadStart.ru_nvcsw,bsStall.previousThread.ru_nvcsw);event.involuntary=bsStallCount(bsStall.threadStart.ru_nivcsw,bsStall.previousThread.ru_nivcsw);
        event.inblock=bsStallCount(bsStall.threadStart.ru_inblock,bsStall.previousThread.ru_inblock);event.outblock=bsStallCount(bsStall.threadStart.ru_oublock,bsStall.previousThread.ru_oublock);}
    if(processKnown && event.mainKnown){uint64_t all=bsStallCount(bsStall.processStart.ru_majflt,processEnd.ru_majflt);event.backgroundMajor=all>event.mainMajor?all-event.mainMajor:0;
        uint64_t processCpu=bsStallDelta(bsStallCpu(&bsStall.processStart),bsStallCpu(&processEnd));event.backgroundCpu=processCpu>event.cpu?processCpu-event.cpu:0;}
    for(unsigned i=0;i<BS_STALL_PHASES;++i){BSStallUsage* phase=&bsStall.framePhases[i];
        if(phase->major>event.worstMajor || (phase->major==event.worstMajor && phase->wall>event.worstWall)){
            event.phase=i;event.worstWall=phase->wall;event.worstMajor=phase->major;}}
    ++bsStall.frames;bsStall.shown+=shown;bsStall.wall+=event.wall;bsStall.cpu+=event.cpu;
    bsStall.mainMajor+=event.mainMajor;bsStall.backgroundMajor+=event.backgroundMajor;bsStall.voluntary+=event.voluntary;bsStall.involuntary+=event.involuntary;
    bsStall.inblock+=event.inblock;bsStall.outblock+=event.outblock;if(event.wall>bsStall.maxWall)bsStall.maxWall=event.wall;
    if(event.wall<UINT64_C(50000000) && !event.mainMajor && !event.backgroundMajor)return;
    unsigned slot=bsStall.eventCount;
    if(slot<BS_STALL_EVENTS)++bsStall.eventCount;
    else {slot=0;for(unsigned i=1;i<BS_STALL_EVENTS;++i)if(bsStallScore(&bsStall.events[i])<bsStallScore(&bsStall.events[slot]))slot=i;
        if(bsStallScore(&event)<=bsStallScore(&bsStall.events[slot]))return;}
    bsStall.events[slot]=event;
}
void BSStall_report(void){
    if(!bsStall.enabled || !bsStall.frames)return;
    /* Whole-window counters also cover worker faults while the main thread
     * is intentionally pacing. Those must not disappear between frame-end
     * and the next frame's start, although paced sleep is excluded from work. */
    struct rusage processEnd={0},threadEnd={0};
    bool processNow=BS_STALL_USAGE(RUSAGE_SELF,&processEnd)==0;
    bool threadNow=BS_STALL_USAGE(RUSAGE_THREAD,&threadEnd)==0;
    bool mainKnown=threadNow && bsStall.windowThreadKnown;
    bool processKnown=processNow && bsStall.windowProcessKnown;
    uint64_t mainMajor=mainKnown?bsStallCount(bsStall.windowThread.ru_majflt,threadEnd.ru_majflt):0;
    uint64_t processMajor=processKnown?bsStallCount(bsStall.windowProcess.ru_majflt,processEnd.ru_majflt):0;
    uint64_t backgroundMajor=mainKnown && processKnown && processMajor>mainMajor?processMajor-mainMajor:0;
    uint64_t windowMainCpu=mainKnown?bsStallDelta(bsStallCpu(&bsStall.windowThread),bsStallCpu(&threadEnd)):0;
    uint64_t windowProcessCpu=processKnown?bsStallDelta(bsStallCpu(&bsStall.windowProcess),bsStallCpu(&processEnd)):0;
    uint64_t backgroundCpu=mainKnown && processKnown && windowProcessCpu>windowMainCpu?windowProcessCpu-windowMainCpu:0;
    BSStallIO io=bsStallReadIO();BSStallSystem system=bsStallReadSystem();
    BSStallMap maps[BS_STALL_MAPS];unsigned mapCount=bsStallReadMaps(maps);
    bool ioKnown=io.known && bsStall.io.known,vmKnown=system.vmKnown && bsStall.system.vmKnown;
    fprintf(stderr,"STALL window last_room=%d frames=%llu shown=%llu work_avg_ms=%.2f max_ms=%.2f main_work_cpu_ms=%.2f background_cpu_ms=%.2f wait_ms=%.2f main_known=%u process_known=%u main_major=%llu background_major=%llu work_main_major=%llu work_background_major=%llu switches=%llu/%llu blocks=%llu/%llu io_known=%u read_KiB=%.1f disk_read_KiB=%.1f read_calls=%llu swap_known=%u swap_KiB=%llu vm_known=%u system_major=%llu swapin_pages=%llu swapout_pages=%llu\n",
        bsStall.room,(unsigned long long)bsStall.frames,(unsigned long long)bsStall.shown,bsStall.wall/(bsStall.frames*1e6),bsStall.maxWall/1e6,bsStall.cpu/1e6,backgroundCpu/1e6,bsStallDelta(bsStall.cpu,bsStall.wall)/1e6,
        mainKnown,processKnown,(unsigned long long)mainMajor,(unsigned long long)backgroundMajor,(unsigned long long)bsStall.mainMajor,(unsigned long long)bsStall.backgroundMajor,(unsigned long long)bsStall.voluntary,(unsigned long long)bsStall.involuntary,(unsigned long long)bsStall.inblock,(unsigned long long)bsStall.outblock,
        ioKnown,ioKnown?bsStallDelta(bsStall.io.rchar,io.rchar)/1024.:0,ioKnown?bsStallDelta(bsStall.io.readBytes,io.readBytes)/1024.:0,(unsigned long long)(ioKnown?bsStallDelta(bsStall.io.syscr,io.syscr):0),
        system.statusKnown,(unsigned long long)system.swapKiB,vmKnown,(unsigned long long)(vmKnown?bsStallDelta(bsStall.system.pgmajfault,system.pgmajfault):0),
        (unsigned long long)(vmKnown?bsStallDelta(bsStall.system.swapin,system.swapin):0),(unsigned long long)(vmKnown?bsStallDelta(bsStall.system.swapout,system.swapout):0));
    bool selected[BS_STALL_PHASES]={0};
    for(unsigned rank=0;rank<3;++rank){unsigned best=BS_STALL_PHASES;
        for(unsigned i=0;i<BS_STALL_PHASES;++i)if(!selected[i] && (best==BS_STALL_PHASES || bsStall.phases[i].major>bsStall.phases[best].major ||
           (bsStall.phases[i].major==bsStall.phases[best].major && bsStall.phases[i].wall>bsStall.phases[best].wall)))best=i;
        if(best==BS_STALL_PHASES || (!bsStall.phases[best].major && bsStall.phases[best].wall<UINT64_C(1000000)))break;
        selected[best]=true;BSStallUsage* p=&bsStall.phases[best];
        fprintf(stderr,"STALL phase name=%s avg_ms=%.2f cpu_ms=%.2f wait_ms=%.2f counters_known=%u main_major=%llu main_minor=%llu switches=%llu/%llu blocks=%llu/%llu\n",
            bsStallNames[best],p->wall/(bsStall.frames*1e6),p->cpu/1e6,bsStallDelta(p->cpu,p->wall)/1e6,bsStall.phaseUnknown[best]==0,(unsigned long long)p->major,(unsigned long long)p->minor,
            (unsigned long long)p->voluntary,(unsigned long long)p->involuntary,(unsigned long long)p->inblock,(unsigned long long)p->outblock);
    }
    for(unsigned i=0;i<bsStall.eventCount;++i){BSStallEvent* e=&bsStall.events[i];
        fprintf(stderr,"STALL frame room=%d frame=%llu shown=%u work_ms=%.2f cpu_ms=%.2f background_cpu_ms=%.2f wait_ms=%.2f main_known=%u process_known=%u main_major=%llu background_major=%llu switches=%llu/%llu blocks=%llu/%llu worst=%s phase_ms=%.2f phase_major=%llu\n",
            e->room,(unsigned long long)e->frame,e->shown,e->wall/1e6,e->cpu/1e6,e->backgroundCpu/1e6,bsStallDelta(e->cpu,e->wall)/1e6,e->mainKnown,e->processKnown,(unsigned long long)e->mainMajor,(unsigned long long)e->backgroundMajor,
            (unsigned long long)e->voluntary,(unsigned long long)e->involuntary,(unsigned long long)e->inblock,(unsigned long long)e->outblock,bsStallNames[e->phase],e->worstWall/1e6,(unsigned long long)e->worstMajor);
    }
    /* Only report residency changes when fault counts justify attribution.
     * Match address/extent/device/inode/offset; an unloaded/reused address or
     * newly loaded library is never mistaken for a prior map warming up. */
    if(mainMajor || backgroundMajor){
        unsigned reports=0;bool reported[BS_STALL_MAPS]={0};
        for(unsigned rank=0;rank<3;++rank){int best=-1,previous=-1;unsigned bestGain=0;
            for(unsigned i=0;i<mapCount;++i)if(!reported[i] && maps[i].known){
                for(unsigned j=0;j<bsStall.mapCount;++j)if(bsStall.maps[j].known && bsStallSameMap(&maps[i],&bsStall.maps[j])){
                    unsigned gain=maps[i].resident>bsStall.maps[j].resident?maps[i].resident-bsStall.maps[j].resident:0;
                    if(gain>bestGain){best=(int)i;previous=(int)j;bestGain=gain;}break;}}
            if(best<0)break;reported[best]=true;++reports;
            fprintf(stderr,"STALL code_pages file=%s pages=%u before=%u after=%u gained=%u\n",maps[best].name,maps[best].pages,bsStall.maps[previous].resident,maps[best].resident,bestGain);
        }
        if(!reports)fprintf(stderr,"STALL code_pages no_matched_residency_gain=1 checked_maps=%u (not a complete fault-address trace)\n",mapCount);
    }
    bsStallReportBuddy();
    bsStall.io=io;bsStall.system=system;memcpy(bsStall.maps,maps,mapCount*sizeof(*maps));bsStall.mapCount=mapCount;
    bsStall.windowProcessKnown=processNow;bsStall.windowThreadKnown=threadNow;
    if(processNow)bsStall.windowProcess=processEnd;if(threadNow)bsStall.windowThread=threadEnd;
    bsStall.frames=bsStall.shown=bsStall.wall=bsStall.cpu=bsStall.mainMajor=bsStall.backgroundMajor=0;
    bsStall.voluntary=bsStall.involuntary=bsStall.inblock=bsStall.outblock=bsStall.maxWall=0;bsStall.eventCount=0;
    memset(bsStall.phases,0,sizeof(bsStall.phases));
    memset(bsStall.phaseSamples,0,sizeof(bsStall.phaseSamples));memset(bsStall.phaseUnknown,0,sizeof(bsStall.phaseUnknown));
}
#endif
