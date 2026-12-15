#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Sparkle/Sparkle.h>

#include "SparkleUpdater.hpp"

#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include <boost/log/trivial.hpp>
#include <string>

#include <wx/window.h>

namespace {

constexpr const char *kFeedURLEN =
    "https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/appcast.xml";
constexpr const char *kFeedURLCN =
    "https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/appcast.xml";

std::string sparkle_feed_url_for_region()
{
    // Align with existing AppConfig region mapping: only CN uses the CN mirror.
    Slic3r::GUI::GUI_App &app = Slic3r::GUI::wxGetApp();
    if (app.app_config && app.app_config->get_country_code() == "CN")
        return kFeedURLCN;
    return kFeedURLEN;
}

void set_main_ui_blocked(bool blocked)
{
    // Critical updates: treat Sparkle's alert as modal by locking the main UI.
    // Do not include MainFrame.hpp here. This .mm already imports AppKit/Sparkle first;
    // AppKit → OpenGL.framework → gltypes.h. MainFrame.hpp eventually pulls glew.h,
    // and GLEW hard-errors if gltypes.h came first (`#error gltypes.h included before
    // glew.h`) plus redefines GLhandleARB differently (unsigned int vs void*).
    wxWindow *top = Slic3r::GUI::wxGetApp().GetTopWindow();
    if (top == nullptr)
        return;

    if (blocked) {
        if (top->IsEnabled())
            top->Disable();
    } else if (!top->IsEnabled()) {
        top->Enable();
    }
}

} // namespace

@interface SnapmakerSparkleDelegate : NSObject <SPUUpdaterDelegate, SPUStandardUserDriverDelegate>
@property (nonatomic, assign) BOOL criticalUpdateSession;
@property (nonatomic, assign) BOOL quitAfterDismiss;
@end

@implementation SnapmakerSparkleDelegate

- (nullable NSString *)feedURLStringForUpdater:(SPUUpdater *)updater
{
    (void)updater;
    const std::string url = sparkle_feed_url_for_region();
    BOOST_LOG_TRIVIAL(info) << "Sparkle feed URL: " << url;
    return [NSString stringWithUTF8String:url.c_str()];
}

- (BOOL)supportsGentleScheduledUpdateReminders
{
    // Required so scheduled critical updates can request immediate focus below.
    return YES;
}

- (BOOL)standardUserDriverShouldHandleShowingScheduledUpdate:(SUAppcastItem *)update
                                        andInImmediateFocus:(BOOL)immediateFocus
{
    (void)immediateFocus;
    // Always let Sparkle show the alert. Critical sessions additionally lock main UI
    // in -standardUserDriverWillHandleShowingUpdate:forUpdate:state:.
    if (update.criticalUpdate) {
        BOOST_LOG_TRIVIAL(info) << "Sparkle: scheduled critical update will be shown";
    }
    return YES;
}

- (void)standardUserDriverWillHandleShowingUpdate:(BOOL)handleShowingUpdate
                                        forUpdate:(SUAppcastItem *)update
                                            state:(SPUUserUpdateState *)state
{
    (void)state;
    if (!handleShowingUpdate)
        return;

    self.criticalUpdateSession = update.criticalUpdate;
    self.quitAfterDismiss      = NO;

    if (update.criticalUpdate) {
        BOOST_LOG_TRIVIAL(info) << "Sparkle: critical update UI — blocking main window";
        set_main_ui_blocked(true);
    } else {
        BOOST_LOG_TRIVIAL(info) << "Sparkle: non-critical update UI — main window stays interactive";
        set_main_ui_blocked(false);
    }
}

- (void)updater:(SPUUpdater *)updater
    userDidMakeChoice:(SPUUserUpdateChoice)choice
            forUpdate:(SUAppcastItem *)updateItem
                state:(SPUUserUpdateState *)state
{
    (void)updater;
    (void)state;

    const bool critical = updateItem.criticalUpdate;
    BOOST_LOG_TRIVIAL(info) << "Sparkle: userDidMakeChoice critical=" << (critical ? "yes" : "no")
                            << " choice=" << static_cast<int>(choice);

    switch (choice) {
    case SPUUserUpdateChoiceInstall:
        // Download / extract / install continue through Sparkle. Keep main UI blocked
        // for critical sessions until the update session finishes or the app relaunches.
        self.quitAfterDismiss = NO;
        if (critical)
            set_main_ui_blocked(true);
        break;

    case SPUUserUpdateChoiceDismiss:
    case SPUUserUpdateChoiceSkip:
        // Official criticalUpdate already hides Skip; Skip is handled defensively.
        if (critical) {
            self.quitAfterDismiss = YES;
            BOOST_LOG_TRIVIAL(info) << "Sparkle: critical update dismissed — will quit after session ends";
        } else {
            self.quitAfterDismiss = NO;
            set_main_ui_blocked(false);
        }
        break;
    }
}

- (void)standardUserDriverWillFinishUpdateSession
{
    const bool should_quit = self.quitAfterDismiss;
    self.quitAfterDismiss      = NO;
    self.criticalUpdateSession = NO;

    if (should_quit) {
        BOOST_LOG_TRIVIAL(info) << "Sparkle: finishing critical dismiss — terminating app";
        // Terminate after Sparkle closes its windows so the alert disappears first.
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSApp terminate:nil];
        });
        return;
    }

    set_main_ui_blocked(false);
}

- (BOOL)standardUserDriverAllowsMinimizableStatusWindow
{
    // Critical flow: keep the download/install status window non-minimizable so the
    // user cannot tuck it away while the main UI is locked.
    return !self.criticalUpdateSession;
}

@end

namespace {

SPUStandardUpdaterController *g_controller = nil;
SnapmakerSparkleDelegate     *g_delegate   = nil;

} // namespace

namespace Slic3r {
namespace GUI {

void sparkle_updater_init()
{
    if (g_controller != nil)
        return;

    @autoreleasepool {
        g_delegate = [SnapmakerSparkleDelegate new];
        // Keep the delegate alive for the process lifetime (controller holds it weakly).
        g_controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:YES
                                                                     updaterDelegate:g_delegate
                                                                  userDriverDelegate:g_delegate];
        // Migrate away from any historical -setFeedURL: user-defaults override.
        [g_controller.updater clearFeedURLFromUserDefaults];
        BOOST_LOG_TRIVIAL(info) << "Sparkle updater initialized (critical-update gate enabled)";
    }
}

void sparkle_check_for_updates(bool user_initiated)
{
    sparkle_updater_init();
    if (g_controller == nil)
        return;

    @autoreleasepool {
        if (user_initiated) {
            if (!g_controller.updater.canCheckForUpdates) {
                BOOST_LOG_TRIVIAL(warning) << "Sparkle: canCheckForUpdates == NO";
                return;
            }
            [g_controller checkForUpdates:nil];
        } else {
            [g_controller.updater checkForUpdatesInBackground];
        }
    }
}

} // namespace GUI
} // namespace Slic3r
