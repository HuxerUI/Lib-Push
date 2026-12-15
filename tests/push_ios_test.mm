#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>

#include "push_test_runtime.h"

#include <huxerui/push.h>

#include <iostream>
#include <stdexcept>
#include <string>

namespace huxerui::push::detail {
std::string EncodeApnsDeviceToken(NSData* device_token);
UNNotificationPresentationOptions ComputeIosPresentationOptions(ForegroundPresentation presentation) noexcept;
PushMessage ParseApnsMessage(NSDictionary* user_info, std::string message_id, PushDeliveryContext context);
} // namespace huxerui::push::detail

namespace {

using namespace huxerui::push;
using huxerui::push::testing::Check;

void TestApnsTokenEncoding() {
  const unsigned char raw[] = {0x01, 0xAB, 0x00, 0xFF, 0x42};
  NSData* data = [NSData dataWithBytes:raw length:sizeof(raw)];
  const std::string hex = detail::EncodeApnsDeviceToken(data);
  Check(hex == "01ab00ff42", "APNs device token must encode as lowercase hex.");
  Check(detail::EncodeApnsDeviceToken(nil).empty(), "Nil token data must encode to empty string.");
}

void TestIosPresentationOptions() {
  const ForegroundPresentation all{.show_banner = true, .show_in_list = true, .play_sound = true, .update_badge = true};
  const auto flags = detail::ComputeIosPresentationOptions(all);
  Check((flags & UNNotificationPresentationOptionBanner) != 0, "Banner flag must be set.");
  Check((flags & UNNotificationPresentationOptionList) != 0, "List flag must be set.");
  Check((flags & UNNotificationPresentationOptionSound) != 0, "Sound flag must be set.");
  Check((flags & UNNotificationPresentationOptionBadge) != 0, "Badge flag must be set.");

  const ForegroundPresentation none{.show_banner = false, .show_in_list = false, .play_sound = false, .update_badge = false};
  Check(detail::ComputeIosPresentationOptions(none) == 0, "Disabled foreground presentation must produce zero flags.");
}

void TestApnsPayloadParsing() {
  NSDictionary* alert_payload = @{
    @"aps" : @{
      @"alert" : @{@"title" : @"Order Shipped", @"subtitle" : @"Express", @"body" : @"Package #42 is on the way"},
      @"badge" : @3,
      @"sound" : @"default",
      @"category" : @"ORDER_UPDATE",
      @"thread-id" : @"orders",
    },
    @"route" : @"/orders/42",
    @"priority" : @10,
  };
  const auto msg = detail::ParseApnsMessage(alert_payload, "apns-msg-1", PushDeliveryContext::Foreground);
  Check(msg.provider_id == providers::kApns, "Provider id must be apns.");
  Check(msg.message_id == "apns-msg-1", "Message id must be preserved.");
  Check(!msg.is_silent, "Alert notification must not be marked silent.");
  Check(msg.notification.has_value(), "Alert fields must populate notification.");
  Check(msg.notification->title == std::optional<std::string>("Order Shipped"), "Title must match.");
  Check(msg.notification->subtitle == std::optional<std::string>("Express"), "Subtitle must match.");
  Check(msg.notification->body == std::optional<std::string>("Package #42 is on the way"), "Body must match.");
  Check(msg.notification->badge == std::optional<int>(3), "Badge must match.");
  Check(msg.notification->channel_id == std::optional<std::string>("orders"), "thread-id must map to channel_id.");
  Check(msg.data.at("route").AsString() == "/orders/42", "Custom string payload must be preserved.");
  Check(msg.data.at("priority").AsInteger() == 10, "Custom integer payload must be preserved.");

  NSDictionary* silent_payload = @{
    @"aps" : @{@"content-available" : @1},
    @"sync_cursor" : @"cur_88",
  };
  const auto silent = detail::ParseApnsMessage(silent_payload, "apns-silent-1", PushDeliveryContext::BackgroundSilent);
  Check(silent.is_silent, "content-available without alert must be marked silent.");
  Check(silent.delivery_context == PushDeliveryContext::BackgroundSilent, "Silent delivery context must match.");
  Check(silent.data.at("sync_cursor").AsString() == "cur_88", "Silent custom payload must be preserved.");
}

} // namespace

int main() {
  @autoreleasepool {
    try {
      TestApnsTokenEncoding();
      TestIosPresentationOptions();
      TestApnsPayloadParsing();
      std::cout << "push_ios_tests passed.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << "push_ios_tests failed: " << error.what() << "\n";
      return 1;
    }
  }
}
