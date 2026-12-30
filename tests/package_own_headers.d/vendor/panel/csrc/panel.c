#include "panel.h"
#if __has_include("panel/theme.h")
#error "nobody gave a theme"
#endif
int panel_width(void) { return PANEL_W; }
