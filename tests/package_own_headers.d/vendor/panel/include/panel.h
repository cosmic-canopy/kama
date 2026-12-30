#ifndef PANEL_H
#define PANEL_H
#include "panel_conf.h"
int panel_width(void);
// Read in the program's own C, where `panel_width` is read in the package's.
static inline int panel_width_here(void) { return PANEL_W; }
#endif
