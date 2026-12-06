#ifndef BS_SDL1_LEAPFROG_KEYS_H
#define BS_SDL1_LEAPFROG_KEYS_H
#include <stdbool.h>
#include <stdint.h>
#include "runner_keyboard.h"

// Leapfrog's SDL1 keyboard events are action labels, not PC gameplay keys.
// This translation must be shared by key-down, key-up, and typed characters.
// Unhandled inputs keep the normal SDL -> GML translation below this layer.
static bool leapfrogSDLKey(int sdlKey, bool menuOnModifier, int32_t* gameKey, unsigned* character) {
    *character = 0;
    switch (sdlKey) {
        case 'b': *gameKey = 'Z'; *character = 'z'; return true; // confirm (98)
        case 'a': *gameKey = 'X'; *character = 'x'; return true; // cancel (97)
        case 'p': // modifier (112)
            *gameKey = menuOnModifier ? 'C' : VK_SHIFT;
            *character = menuOnModifier ? 'c' : 0;
            return true;
        case 'h': // manual/help (104)
            *gameKey = menuOnModifier ? VK_SHIFT : 'C';
            *character = menuOnModifier ? 0 : 'c';
            return true;
        case 'x': // backlight (120); not the game's cancel key
        case 'u': // volume up (117)
        case 'd': // volume down (100)
        case 320: // SDL1 power
            *gameKey = -1;
            return true;
        default: return false;
    }
}
#endif
