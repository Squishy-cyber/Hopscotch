#ifndef BS_ADAPTIVE_FRAME_PACER_H
#define BS_ADAPTIVE_FRAME_PACER_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Native game-step deadlines, independent of profiling. Only display work is
 * skipped; neither the game's requested speed nor its event order changes. */
typedef struct {
    uint64_t period,deadline,fullWork,logicWork,skipWork,cooldown,lastShownEnd;
    unsigned samples,slow,fast,consecutive,overload;
    int room;
    bool active;
} BSAdaptivePacer;
static void BSAdaptivePacer_reset(BSAdaptivePacer* p,uint64_t now,uint64_t period,int room){
    memset(p,0,sizeof(*p));p->period=period;p->room=room;p->deadline=now+period;p->lastShownEnd=now;
}
static uint64_t BSAdaptivePacer_average(uint64_t old,uint64_t value){return old?old-(old>>3)+(value>>3):value;}
static bool BSAdaptivePacer_begin(BSAdaptivePacer* p,uint64_t now,uint64_t period,int room,bool allowed){
    if(!period || p->period!=period || p->room!=room || !allowed){BSAdaptivePacer_reset(p,now,period,room);return false;}
    if(!p->active && now>p->deadline+period*8){p->deadline=now+period;p->consecutive=0;}
    uint64_t cheap=p->skipWork?p->skipWork:p->logicWork*2;
    bool eligible=p->samples>=8 && p->fullWork>period+period/10 && p->fullWork<=UINT64_C(1000000000) &&
        cheap<p->fullWork*4/5 && now>=p->cooldown;
    if(!eligible){p->active=false;p->slow=0;}
    else if(p->slow>=6)p->active=true;
    // Keep the normal100ms display budget, but account for an unavoidable
    // slow full render. A fixed100ms cap forbids ALL hidden updates whenever
    // fullWork itself exceeds100ms, even when cheap logic can catch up safely.
    // Add one native period for ordinary overload, or at most100ms for
    // sustained severe renders,
    // with the existing five-update cap and runtime dependency guards intact.
    uint64_t extra=p->fullWork>=period*8?UINT64_C(100000000):period;
    uint64_t displayBudget=p->fullWork+extra;
    if(displayBudget<UINT64_C(100000000))displayBudget=UINT64_C(100000000);
    bool gap=now+p->fullWork>=p->lastShownEnd+displayBudget;
    // Hide a display only when its measured cheap update can repay accumulated
    // debt. A fixed 1/8-period threshold over-skipped mildly slow 30 Hz games.
    bool late=now+cheap>p->deadline;
    bool skip=p->active && p->consecutive<5 && !gap && late;
    p->consecutive=skip?p->consecutive+1:0;return skip;
}
static uint64_t BSAdaptivePacer_end(BSAdaptivePacer* p,uint64_t start,uint64_t end,uint64_t logic,bool skipped){
    uint64_t period=p->period,work=end>=start?end-start:0;
    if(!period)return end;
    p->logicWork=BSAdaptivePacer_average(p->logicWork,logic);
    bool severe=work>period*8 && work>UINT64_C(250000000);
    if(!skipped){if(severe){if(p->overload<4)++p->overload;}else p->overload=0;}
    // An occasional upload spike during established rendering overload must
    // not erase its whole warm-up. Large loading stalls and costly hidden
    // updates still reset pacing; only spikes within2xknown full work qualify.
    bool established=p->samples>=8 && p->fullWork>period+period/10 && work<=p->fullWork*2;
    if(severe && (skipped || (p->overload<4 && !established) || work>UINT64_C(1000000000))){
        p->active=false;p->slow=p->samples=0;p->deadline=end;p->cooldown=end+period*8;
        if(skipped)p->overload=0;
    }else if(skipped){
        p->skipWork=BSAdaptivePacer_average(p->skipWork,work);
        if(p->skipWork>=p->fullWork*4/5){p->active=false;p->slow=0;p->cooldown=end+UINT64_C(1000000000);}
    }else{
        p->lastShownEnd=end;p->consecutive=0;
        p->fullWork=BSAdaptivePacer_average(p->fullWork,work);if(p->samples<32)++p->samples;
        if(p->fullWork>period+period/10 && p->fullWork<=UINT64_C(1000000000)){if(p->slow<32)++p->slow;p->fast=0;}
        else {p->slow=0;if(++p->fast>=4)p->active=false;}
    }
    uint64_t wake=p->deadline>end?p->deadline:end;
    p->deadline+=period;
    // Bound catch-up debt after overload, without hiding loading stalls in a
    // long burst of steps or discarding steady-state render measurements.
    if(end>p->deadline+period*8)p->deadline=p->active?end-period*5:end+period;
    return wake;
}
#endif
