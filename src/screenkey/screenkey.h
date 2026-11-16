#ifndef CCA_SCREENKEY_H
#define CCA_SCREENKEY_H

#include <stddef.h>
#include <zephyr/devicetree.h>

#define SCREENKEYS_NODE DT_INST(0, cca_screenkeys)

#define SCREENKEY_COUNT_ONE(node) +1
/* Number of ScreenKeys. ScreenKey i shows image slot i. */
#define SCREENKEY_COUNT (0 DT_FOREACH_CHILD_STATUS_OKAY(SCREENKEYS_NODE, SCREENKEY_COUNT_ONE))

#define SCREENKEY_WIDTH 128
#define SCREENKEY_HEIGHT 128

/* Redraw a ScreenKey from its stored image, or the default face. */
void screenkey_redraw(size_t key);

#endif
