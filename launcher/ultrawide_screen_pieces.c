#include <string.h>

#include "ultrawide_screen.h"

static const AlnMenuScreenPiece kPieces[] = {
    {"CUSA00062-1.00", 0x1ad7b680u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA00062-1.00", 0x1ad79480u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA00062-1.00", 0x1ad61a00u, 179, 568, 4, 0xae142dc0u, 0x40},
    {"CUSA00062-1.06", 0x1c03c8c0u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA00062-1.06", 0x1c03a6c0u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA00062-1.06", 0x1c022c40u, 179, 568, 4, 0xae142dc0u, 0x40},
    {"CUSA04430-1.00", 0x1bad0780u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA04430-1.00", 0x1bace580u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA04430-1.00", 0x1bab6b00u, 179, 568, 4, 0xae142dc0u, 0x40},
};

const AlnMenuScreenPiece *aln_menu_screen_pieces(const char *build) {
    for (size_t i = 0; build && i + ALN_MENU_SCREEN_PIECES <= sizeof(kPieces) / sizeof(*kPieces); i += ALN_MENU_SCREEN_PIECES)
        if (!strcmp(kPieces[i].build, build)) return &kPieces[i];
    return NULL;
}
