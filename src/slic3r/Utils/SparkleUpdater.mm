#import <Foundation/Foundation.h>
#import <Sparkle/Sparkle.h>

#include "SparkleUpdater.hpp"

#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include <boost/log/trivial.hpp>
#include <string>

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

} // namespace

@interface SnapmakerSparkleDelegate : NSObject <SPUUpdaterDelegate>
@end

@implementation SnapmakerSparkleDelegate

- (nullable NSString *)feedURLStringForUpdater:(SPUUpdater *)updater
{
    (void)updater;
    const std::string url = sparkle_feed_url_for_region();
    BOOST_LOG_TRIVIAL(info) << "Sparkle feed URL: " << url;
    return [NSString stringWithUTF8String:url.c_str()];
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
                                                                  userDriverDelegate:nil];
        // Migrate away from any historical -setFeedURL: user-defaults override.
        [g_controller.updater clearFeedURLFromUserDefaults];
        BOOST_LOG_TRIVIAL(info) << "Sparkle updater initialized";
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
