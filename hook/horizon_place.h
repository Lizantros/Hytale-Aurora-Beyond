// Horizons: which world the player is in, read from the log Hytale writes while it runs.
#pragma once

typedef struct {
    int known;      // the log was found and tells
    int ready;      // in a world, not on the way to one
    int vague;      // the dimension has no name here (servers) or a passing one (instances)
    unsigned visit; // changes with every world joined
    char name[160]; // a folder name of its own for the world
} HpPlace;

void hp_open(const char *path); // a log to follow instead of the game's; for tests
const HpPlace *hp_poll(void);   // reads what is new; call once a frame
