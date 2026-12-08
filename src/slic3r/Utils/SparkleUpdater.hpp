#pragma once

namespace Slic3r {
namespace GUI {

#ifdef __APPLE__
// Initialize the official Sparkle updater (safe to call more than once).
void sparkle_updater_init();
// user_initiated=true: menu "Check for Update" (verbose UI)
// user_initiated=false: startup / scheduled background check
void sparkle_check_for_updates(bool user_initiated);
#else
inline void sparkle_updater_init() {}
inline void sparkle_check_for_updates(bool) {}
#endif

} // namespace GUI
} // namespace Slic3r
