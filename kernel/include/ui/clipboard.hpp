#pragma once
#include <ui/clipboard_store.hpp>

// The desktop's clipboard (clipboard_store.hpp): the owner is the session's
// current user at the time of the copy and of the paste.
namespace kos::ui::clipboard {

// False without a logged-in user. `sensitive` texts expire after kSensitiveMs.
bool Copy(const char* text, uint32_t length, bool sensitive);
// The text for the current user, NUL-terminated; 0 when there is none.
uint32_t Paste(char* out, uint32_t cap);
void Clear();

}  // namespace kos::ui::clipboard
