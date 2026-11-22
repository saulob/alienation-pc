/* The Y PlayStation Store shortcut of the UPGRADES / STATUS menu (the Menu_Player page of build 1.06; 1.00 and KR have
 * none). A Triangle press opens the "commerce_category" system dialog, and a GUIDE box shows its hint. The patch makes the
 * Triangle test never reach the dialog and the hint's localized text nil, which the page already treats as "no hint". */
#ifndef ALN_STORE_SHORTCUT_SCRIPT_H
#define ALN_STORE_SHORTCUT_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t offset;    /* from the code base, of the first byte the patch changes */
    uint8_t lead;       /* bytes of `window` before it */
    const char *window; /* hex, unique in the build's code */
} StoreShortcutSite;

typedef struct {
    const char *build;
    uint32_t code_base, code_size;           /* bytecode header words 5 and 6 */
    uint16_t guide_store, commerce_category; /* constants "GUIDE_STORE" and "commerce_category"; 0: the build has no store shortcut */
    uint16_t system_dialog_new;              /* import index */
    StoreShortcutSite action;                /* `smget input; get triangle; jump-if-true dialog` */
    StoreShortcutSite hint;                  /* `nil; "GUIDE_STORE"; localize call`, then the assignment of its result */
    StoreShortcutSite dialog;                /* the function that opens the dialog */
} StoreShortcutBuild;

typedef enum { STORE_SHORTCUT_FAILED = 0, STORE_SHORTCUT_REMOVED = 1, STORE_SHORTCUT_ABSENT = 2 } StoreShortcutResult;

/* Bytes of the hint's lookup the patch replaces: two constant pushes, the name concatenation, the call and its return address. */
enum { STORE_SHORTCUT_LOOKUP_LENGTH = 29 };

const StoreShortcutBuild *store_shortcut_script_build(const char *build);

/* Verifies the build's bytecode, then removes the shortcut (REMOVED), finds none in a build that has none (ABSENT, nothing
 * written) or refuses (FAILED, `why` set, nothing written). */
int store_shortcut_script_patch(uint8_t *bytecode, size_t size, const char *build, const char **why);

#ifdef __cplusplus
}
#endif

#endif
