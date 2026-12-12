#pragma once

namespace qs::windows {

// Watches the main thread from another one. Whenever it stops answering for a while, it looks at where it is a few
// times until it answers again, and logs the places it was found in most, by name (quickshell.windows.stall).
// Main thread only, once. QS_WINDOWS_STALL_WATCH=0 leaves it off.
void startMainStallWatch();

} // namespace qs::windows
