/* What mouse aiming takes from the game's world: the mission's camera and where player 1 stands. */
#ifndef ALN_AIM_WORLD_H
#define ALN_AIM_WORLD_H

typedef struct {
    float clip[16];  /* world to clip space: four rows, a point is the row vector (x, y, z, 1) */
    float player[3]; /* player 1's feet; y is up */
} AlnAimWorld;

#endif
