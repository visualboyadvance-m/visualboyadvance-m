#ifndef VBAM_WX_RETRO68_SCRAP_H_
#define VBAM_WX_RETRO68_SCRAP_H_

// The clipboard on classic Mac OS: wxRetro68 has no wxClipboard
// (wxUSE_CLIPBOARD is 0), so text goes to the Scrap Manager directly.

#include <cstddef>

namespace retro68 {

// Replaces the desk scrap with `length` bytes of text ('TEXT', Mac Roman).
// Returns false when the Scrap Manager refuses.
bool CopyTextToScrap(const char* text, std::size_t length);

}  // namespace retro68

#endif  // VBAM_WX_RETRO68_SCRAP_H_
