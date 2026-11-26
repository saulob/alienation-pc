/* What a site locator found for each code fingerprint it searched. A located site is a candidate: only the feature's
 * own verify function accepts it. */
#ifndef ALN_SITE_LOCATE_H
#define ALN_SITE_LOCATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ALN_SITE_ANCHORS = 4, ALN_SITE_PARTIAL_BYTES = 12, ALN_SITE_COUNT_LIMIT = 0xffff };

typedef struct {
    const char *name;
    uint32_t matches; /* whole fingerprint, counted up to ALN_SITE_COUNT_LIMIT */
    uint32_t partial; /* its first ALN_SITE_PARTIAL_BYTES bytes, when the whole one has no match */
    uint64_t first;   /* image offset of the first whole match */
} AlnSiteAnchor;

typedef struct {
    AlnSiteAnchor anchors[ALN_SITE_ANCHORS];
    unsigned count;
} AlnSiteScan;

static inline AlnSiteAnchor *aln_site_anchor(AlnSiteScan *scan, const char *name) {
    AlnSiteAnchor *anchor = &scan->anchors[scan->count < ALN_SITE_ANCHORS ? scan->count++ : ALN_SITE_ANCHORS - 1];
    anchor->name = name;
    anchor->matches = anchor->partial = 0;
    anchor->first = 0;
    return anchor;
}

#ifdef __cplusplus
}
#endif

#endif
