/* A system call that a signal interrupts is made again, but not for ever. */
#pragma once
#include <errno.h>

#define INTERRUPTIONS_MAX 100

/* After a call that failed; errno stays EINTR when the calls in a row are too many. */
static inline int interrupted_again(int *in_a_row) { return errno==EINTR && ++*in_a_row<INTERRUPTIONS_MAX; }
