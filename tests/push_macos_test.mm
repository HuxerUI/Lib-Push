#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>

#include "push_test_runtime.h"

#include <huxerui/push.h>

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

namespace huxerui::push::detail {
std::string EncodeMacApnsDeviceToken(NSData* device_token);
UNNotificationPresentationOptions ComputeMacPresentationOptions(ForegroundPresentation presentation) noexcept;
PushMessage ParseMacApnsMessage(NSDictionary* user_info, std::string message_id, PushDeliveryContext context);
} // namespace huxerui::push::detail

namespace {

using namespace huxerui;
using namespace huxerui::push;
using huxerui::push::testing::Check;
using huxerui::push::testing::TestRuntime;

View DummyRoot() {
  return Text("push_macos_tests");
}

void TestMacApnsHelpers() {
  const unsigned char raw[] = {0xDE, 0xAD, 0xBE, 0xEF};
  NSData* data = [NSData dataWithBytes:raw length:sizeof(raw)];
  Check(detail::EncodeMacApnsDeviceToken(data) == "deadbeef", "macOS APNs token must encode as lowercase hex.");

  const ForegroundPresentation quiet{.show_banner = false, .show_in_list = true, .play_sound = false, .update_badge = true};
  const auto flags = detail::ComputeMacPresentationOptions(quiet);
  Check((flags & UNNotificationPresentationOptionBanner) == 0, "Banner flag must be off.");
  Check((flags & UNNotificationPresentationOptionList) != 0, "List flag must be on.");
  Check((flags & UNNotificationPresentationOptionSound) == 0, "Sound flag must be off.");
  Check((flags & UNNotificationPresentationOptionBadge) != 0, "Badge flag must be on.");

  NSDictionary* payload = @{
    @"aps" : @{@"alert" : @"Hello macOS", @"badge" : @1},
    @"room" : @"general",
  };
  const auto msg = detail::ParseMacApnsMessage(payload, "mac-1", PushDeliveryContext::Foreground);
  Check(msg.provider_id == providers::kApns, "macOS provider id must be apns.");
  Check(!msg.is_silent, "String alert must not be silent.");
  Check(msg.notification.has_value() && msg.notification->body == std::optional<std::string>("Hello macOS"),
        "String alert must populate body.");
  Check(msg.data.at("room").AsString() == "general", "Custom payload must be preserved.");
}

void TestMacUnbundledCapabilities() {
  std::optional<PushService> push;
  std::optional<TaskScope> tasks;

  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              Install,
              [&](ApplicationContext&) {
                push = UsePush();
                tasks = UseApplicationTaskScope();
              },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  std::optional<PushCapabilities> caps;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->QueryCapabilitiesAsync();
    Check(res.Succeeded(), "macOS QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();

  Check(caps.has_value(), "Capabilities must resolve.");
  Check(caps->availability == PushAvailability::NotConfigured || caps->availability == PushAvailability::Available,
        "Unbundled test CLI reports NotConfigured and signed app bundles report Available.");
}

} // namespace

int main() {
  @autoreleasepool {
    try {
      TestMacApnsHelpers();
      TestMacUnbundledCapabilities();
      std::cout << "push_macos_tests passed.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << "push_macos_tests failed: " << error.what() << "\n";
      return 1;
    }
  }
}
