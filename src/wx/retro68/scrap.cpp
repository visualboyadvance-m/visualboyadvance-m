#include "wx/retro68/scrap.h"

// (Multiversal's one header has the Scrap Manager; there is no Scrap.h.)
#include <MacTypes.h>
#include <Quickdraw.h>

namespace retro68 {

bool CopyTextToScrap(const char* text, std::size_t length)
{
    if (ZeroScrap() != noErr)
        return false;
    return PutScrap((long)length, 'TEXT', (Ptr)text) == noErr;
}

}  // namespace retro68
