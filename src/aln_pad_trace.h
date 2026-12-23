#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Changes of the buttons the game read, batched so a long session stays small in the log. */
#define ALN_PAD_TRACE_ENTRIES 24
#define ALN_PAD_TRACE_HOLD_MS 5000
#define ALN_PAD_TRACE_GAP_MS 1000
#define ALN_PAD_TRACE_LINES_PER_WINDOW 6
#define ALN_PAD_TRACE_WINDOW_MS 60000
#define ALN_PAD_TRACE_LINE 1536

typedef struct {
    uint32_t last;
    int count;
    unsigned dropped;
    bool unfocused;
    uint64_t written_ms;
    uint64_t window_ms;
    unsigned recent;
    char device[48];
    struct { uint64_t ms; uint32_t before, after, keys; } entry[ALN_PAD_TRACE_ENTRIES];
} AlnPadTrace;

static inline bool aln_pad_trace_due(const AlnPadTrace *t, uint64_t now_ms, bool unfocused) {
    if (!t->count) return false;
    /* A window allows a few lines: a controller that keeps changing cannot fill the log or the tail of a crash report.
     * Its later changes wait in the batch, which counts what it cannot hold. */
    if (t->recent>=ALN_PAD_TRACE_LINES_PER_WINDOW && now_ms-t->window_ms<ALN_PAD_TRACE_WINDOW_MS) return false;
    if (unfocused!=t->unfocused || now_ms-t->entry[0].ms>=ALN_PAD_TRACE_HOLD_MS) return true;
    return t->count==ALN_PAD_TRACE_ENTRIES && now_ms-t->written_ms>=ALN_PAD_TRACE_GAP_MS;
}

/* keys: the buttons of this read that the keyboard or the mouse holds. */
static inline void aln_pad_trace_add(AlnPadTrace *t, uint64_t now_ms, uint32_t buttons, uint32_t keys,
                                     bool unfocused, const char *device) {
    if (buttons==t->last) return;
    if (t->count==ALN_PAD_TRACE_ENTRIES) ++t->dropped;
    else {
        if (!t->count) { t->unfocused=unfocused; snprintf(t->device,sizeof(t->device),"%s",device); }
        t->entry[t->count].ms=now_ms;
        t->entry[t->count].before=t->last;
        t->entry[t->count].after=buttons;
        t->entry[t->count].keys=keys;
        ++t->count;
    }
    t->last=buttons;
}

static inline void aln_pad_trace_append(char *line, size_t size, size_t *used, const char *text) {
    const size_t length=strlen(text);
    if (*used+length>=size) return;
    memcpy(line+*used,text,length+1);
    *used+=length;
}

/* Writes the pending changes as one line and empties the batch; call only with something pending. */
static inline void aln_pad_trace_line(AlnPadTrace *t, uint64_t now_ms, long process, int player, char *line, size_t size) {
    static const struct { uint32_t bit; const char *name; } names[]={
        {0x2,"l3"},{0x4,"r3"},{0x8,"options"},{0x10,"up"},{0x20,"right"},{0x40,"down"},{0x80,"left"},{0x100,"l2"},
        {0x200,"r2"},{0x400,"l1"},{0x800,"r1"},{0x1000,"triangle"},{0x2000,"circle"},{0x4000,"cross"},
        {0x8000,"square"},{0x100000,"touchpad"}};
    char part[64];
    const uint64_t first=t->entry[0].ms;
    size_t used=0;
    line[0]=0;
    snprintf(part,sizeof(part),"PadTrace: t=%llu ms, pid %ld, player %d, ",(unsigned long long)first,process,player);
    aln_pad_trace_append(line,size,&used,part);
    aln_pad_trace_append(line,size,&used,t->device);
    aln_pad_trace_append(line,size,&used,t->unfocused ? ", window unfocused:" : ", window focused:");
    for (int i=0;i<t->count;++i) {
        if (used+256>size) { t->dropped+=(unsigned)(t->count-i); break; }
        snprintf(part,sizeof(part),"%s +%llu",i ? ";" : "",(unsigned long long)(t->entry[i].ms-first));
        aln_pad_trace_append(line,size,&used,part);
        const uint32_t changed=t->entry[i].before^t->entry[i].after;
        for (size_t b=0;b<sizeof(names)/sizeof(names[0]);++b) {
            if (!(changed&names[b].bit)) continue;
            const bool down=(t->entry[i].after&names[b].bit)!=0;
            snprintf(part,sizeof(part)," %s%s%s",down ? "down " : "up ",names[b].name,
                     down && (t->entry[i].keys&names[b].bit) ? "(key)" : "");
            aln_pad_trace_append(line,size,&used,part);
        }
    }
    if (t->dropped) {
        snprintf(part,sizeof(part),"; %u changes not written",t->dropped);
        aln_pad_trace_append(line,size,&used,part);
    }
    if (now_ms-t->window_ms>=ALN_PAD_TRACE_WINDOW_MS) { t->window_ms=now_ms; t->recent=0; }
    ++t->recent;
    t->count=0;
    t->dropped=0;
    t->written_ms=now_ms;
}
