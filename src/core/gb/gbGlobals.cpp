#include "core/gb/gbGlobals.h"
#include <stdlib.h>

int gbFrameSkip = 0;
uint32_t gbEmulatorType = 0;
uint32_t gbPaletteOption = 0;
bool gbBorderAutomatic = false;
bool gbBorderOn = false;
gb_effects_config_t gb_effects_config = { false, 0.20f, 0.15f, false };
