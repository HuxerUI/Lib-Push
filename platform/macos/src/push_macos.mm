#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>
#import <objc/runtime.h>

#include "../../../src/platform_backend.h"

#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace huxerui::push::detail {
namespace {

std::string NsStringToUtf8(NSString* value) {
  if (value == nil) {
    return {};
  }
  const char* utf8 = [value UTF8String];
  return utf8 ? std::string(utf8) : std::string();
}

PlatformPayload ConvertObjcValue(id value) {
  if (value == nil || value == [NSNull null]) {
    return PlatformPayload(nullptr);
  }
  if ([value isKindOfClass:[NSNumber class]]) {
    NSNumber* number = static_cast<NSNumber*>(value);
    if (CFGetTypeID((__bridge CFTypeRef)number) == CFBooleanGetTypeID()) {
      return PlatformPayload(static_cast<bool>([number boolValue]));
    }
    if (CFNumberIsFloatType((__bridge CFNumberRef)number)) {
      return PlatformPayload([number doubleValue]);
    }
    return PlatformPayload(static_cast<std::int64_t>([number longLongValue]));
  }
  if ([value isKindOfClass:[NSString class]]) {
    return PlatformPayload(NsStringToUtf8(static_cast<NSString*>(value)));
  }
  if ([value isKindOfClass:[NSData class]]) {
    NSData* data = static_cast<NSData*>(value);
    const auto* raw = static_cast<const std::byte*>(data.bytes);
    return PlatformPayload(Bytes(raw, raw + data.length));
  }
  if ([value isKindOfClass:[NSArray class]]) {
    PlatformPayload::List list;
    NSArray* array = static_cast<NSArray*>(value);
    list.reserve(array.count);
    for (id element in array) {
      list.push_back(ConvertObjcValue(element));
    }
    return PlatformPayload(std::move(list));
  }
  if ([value isKindOfClass:[NSDictionary class]]) {
    PlatformPayload::Object object;
    NSDictionary* dict = static_cast<NSDictionary*>(value);
    for (id key in dict) {
      if (![key isKindOfClass:[NSString class]]) {
        continue;
      }
      const std::string key_utf8 = NsStringToUtf8(static_cast<NSString*>(key));
      if (!IsValidUtf8WithoutNull(key_utf8)) {
        continue;
      }
      object.emplace(key_utf8, ConvertObjcValue(dict[key]));
    }
    return PlatformPayload(std::move(object));
  }
  return PlatformPayload(NsStringToUtf8([value description]));
}

PermissionStatus MapMacAuthorizationStatus(UNAuthorizationStatus status) noexcept {
  switch (status) {
    case UNAuthorizationStatusNotDetermined: return PermissionStatus::NotDetermined;
    case UNAuthorizationStatusDenied: return PermissionStatus::Denied;
    case UNAuthorizationStatusAuthorized: return PermissionStatus::Granted;
    case UNAuthorizationStatusProvisional: return PermissionStatus::Provisional;
    default: return PermissionStatus::Unavailable;
  }
}

PushEnvironment DetectMacApnsEnvironment() {
  NSString* profile_path = [[NSBundle mainBundle] pathForResource:@"embedded" ofType:@"provisionprofile"];
  if (profile_path == nil) {
    return PushEnvironment::Unknown;
  }
  NSData* raw = [NSData dataWithContentsOfFile:profile_path];
  if (raw == nil || raw.length == 0) {
    return PushEnvironment::Unknown;
  }
  NSString* text = [[NSString alloc] initWithData:raw encoding:NSISOLatin1StringEncoding];
  if (text == nil) {
    return PushEnvironment::Unknown;
  }
  const NSRange key_range = [text rangeOfString:@"<key>com.apple.developer.aps-environment</key>"];
  if (key_range.location == NSNotFound) {
    return PushEnvironment::Unknown;
  }
  NSString* tail = [text substringFromIndex:NSMaxRange(key_range)];
  const NSRange start = [tail rangeOfString:@"<string>"];
  const NSRange end = [tail rangeOfString:@"</string>"];
  if (start.location == NSNotFound || end.location == NSNotFound || end.location <= NSMaxRange(start)) {
    return PushEnvironment::Unknown;
  }
  NSString* env_value = [tail substringWithRange:NSMakeRange(NSMaxRange(start), end.location - NSMaxRange(start))];
  if ([env_value isEqualToString:@"development"]) {
    return PushEnvironment::Sandbox;
  }
  if ([env_value isEqualToString:@"production"]) {
    return PushEnvironment::Production;
  }
  return PushEnvironment::Unknown;
}

PushError MapMacApnsError(NSError* error) {
  if (error == nil) {
    return MakeError(PushErrorCode::ProviderFailure, "APNs registration failed.", std::string(providers::kApns));
  }
  const std::string code_text = std::to_string(static_cast<long long>(error.code));
  const std::string message = NsStringToUtf8(error.localizedDescription);
  PushErrorCode mapped = PushErrorCode::ProviderFailure;
  if ([error.domain isEqualToString:NSCocoaErrorDomain] && error.code == 3000) {
    mapped = PushErrorCode::NotConfigured;
  } else if ([error.domain isEqualToString:NSURLErrorDomain]) {
    mapped = PushErrorCode::NetworkError;
  }
  return MakeError(mapped, message, std::string(providers::kApns), code_text);
}

std::optional<PushNotificationContent> ParseMacApsContent(NSDictionary* aps) {
  if (![aps isKindOfClass:[NSDictionary class]]) {
    return std::nullopt;
  }
  PushNotificationContent content;
  bool has_any = false;
  id alert = aps[@"alert"];
  if ([alert isKindOfClass:[NSString class]]) {
    content.body = NsStringToUtf8(static_cast<NSString*>(alert));
    has_any = true;
  } else if ([alert isKindOfClass:[NSDictionary class]]) {
    NSDictionary* alert_dict = static_cast<NSDictionary*>(alert);
    if ([alert_dict[@"title"] isKindOfClass:[NSString class]]) {
      content.title = NsStringToUtf8(alert_dict[@"title"]);
      has_any = true;
    }
    if ([alert_dict[@"subtitle"] isKindOfClass:[NSString class]]) {
      content.subtitle = NsStringToUtf8(alert_dict[@"subtitle"]);
      has_any = true;
    }
    if ([alert_dict[@"body"] isKindOfClass:[NSString class]]) {
      content.body = NsStringToUtf8(alert_dict[@"body"]);
      has_any = true;
    }
  }
  if ([aps[@"badge"] isKindOfClass:[NSNumber class]]) {
    content.badge = [static_cast<NSNumber*>(aps[@"badge"]) intValue];
    has_any = true;
  }
  id sound = aps[@"sound"];
  if ([sound isKindOfClass:[NSString class]]) {
    content.sound = NsStringToUtf8(static_cast<NSString*>(sound));
    has_any = true;
  } else if ([sound isKindOfClass:[NSDictionary class]] && [sound[@"name"] isKindOfClass:[NSString class]]) {
    content.sound = NsStringToUtf8(sound[@"name"]);
    has_any = true;
  }
  if ([aps[@"category"] isKindOfClass:[NSString class]]) {
    content.category = NsStringToUtf8(aps[@"category"]);
    has_any = true;
  }
  if ([aps[@"thread-id"] isKindOfClass:[NSString class]]) {
    content.channel_id = NsStringToUtf8(aps[@"thread-id"]);
    has_any = true;
  }
  return has_any ? std::optional<PushNotificationContent>(std::move(content)) : std::nullopt;
}

PlatformPayload::Object ExtractMacCustomData(NSDictionary* user_info) {
  PlatformPayload::Object data;
  if (![user_info isKindOfClass:[NSDictionary class]]) {
    return data;
  }
  for (id key in user_info) {
    if (![key isKindOfClass:[NSString class]]) {
      continue;
    }
    NSString* key_str = static_cast<NSString*>(key);
    if ([key_str isEqualToString:@"aps"]) {
      continue;
    }
    const std::string key_utf8 = NsStringToUtf8(key_str);
    if (!IsValidUtf8WithoutNull(key_utf8)) {
      continue;
    }
    data.emplace(key_utf8, ConvertObjcValue(user_info[key]));
  }
  return data;
}

} // namespace

std::string EncodeMacApnsDeviceToken(NSData* device_token) {
  if (device_token == nil || device_token.length == 0) {
    return {};
  }
  const auto* bytes = static_cast<const unsigned char*>(device_token.bytes);
  std::string hex;
  hex.resize(device_token.length * 2);
  static constexpr char digits[] = "0123456789abcdef";
  for (NSUInteger i = 0; i < device_token.length; ++i) {
    hex[i * 2] = digits[(bytes[i] >> 4) & 0x0F];
    hex[i * 2 + 1] = digits[bytes[i] & 0x0F];
  }
  return hex;
}

UNNotificationPresentationOptions ComputeMacPresentationOptions(ForegroundPresentation presentation) noexcept {
  UNNotificationPresentationOptions options = 0;
  if (presentation.show_banner) {
    options |= UNNotificationPresentationOptionBanner;
  }
  if (presentation.show_in_list) {
    options |= UNNotificationPresentationOptionList;
  }
  if (presentation.play_sound) {
    options |= UNNotificationPresentationOptionSound;
  }
  if (presentation.update_badge) {
    options |= UNNotificationPresentationOptionBadge;
  }
  return options;
}

PushMessage ParseMacApnsMessage(NSDictionary* user_info, std::string message_id, PushDeliveryContext context) {
  PushMessage message;
  message.provider_id = std::string(providers::kApns);
  message.message_id = std::move(message_id);
  message.delivery_context = context;
  message.received_at = std::chrono::system_clock::now();

  NSDictionary* aps = [user_info[@"aps"] isKindOfClass:[NSDictionary class]] ? user_info[@"aps"] : nil;
  message.notification = ParseMacApsContent(aps);
  const bool has_content_available =
      aps != nil && [aps[@"content-available"] isKindOfClass:[NSNumber class]] &&
      [static_cast<NSNumber*>(aps[@"content-available"]) intValue] == 1;
  const bool has_alert = aps != nil && aps[@"alert"] != nil;
  message.is_silent = has_content_available && !has_alert;
  message.data = ExtractMacCustomData(user_info);
  return message;
}

PushNotificationOpen ParseMacApnsOpen(UNNotificationResponse* response, bool cold_start) {
  PushNotificationOpen open;
  open.provider_id = std::string(providers::kApns);
  open.is_cold_start = cold_start;
  open.opened_at = std::chrono::system_clock::now();
  if (response != nil) {
    NSString* action = response.actionIdentifier;
    if (action != nil && ![action isEqualToString:UNNotificationDefaultActionIdentifier]) {
      open.action_id = NsStringToUtf8(action);
    }
    UNNotificationRequest* request = response.notification.request;
    open.message_id = NsStringToUtf8(request.identifier);
    NSDictionary* user_info = request.content.userInfo;
    NSDictionary* aps = [user_info[@"aps"] isKindOfClass:[NSDictionary class]] ? user_info[@"aps"] : nil;
    open.notification = ParseMacApsContent(aps);
    open.data = ExtractMacCustomData(user_info);
  }
  return open;
}

struct MacPushHub {
  static MacPushHub& Shared() {
    static MacPushHub hub;
    return hub;
  }

  void ConfigurePresentation(ForegroundPresentation presentation) {
    std::lock_guard lock(mutex);
    foreground_presentation = presentation;
  }

  ForegroundPresentation CurrentPresentation() {
    std::lock_guard lock(mutex);
    return foreground_presentation;
  }

  void AttachBackend(BackendCallbacks next_callbacks) {
    std::deque<PushNotificationOpen> opens;
    std::deque<PushToken> tokens;
    std::deque<PushMessage> messages;
    {
      std::lock_guard lock(mutex);
      callbacks = std::move(next_callbacks);
      backend_attached = true;
      opens = std::move(buffered_opens);
      buffered_opens.clear();
      tokens = std::move(buffered_tokens);
      buffered_tokens.clear();
      messages = std::move(buffered_messages);
      buffered_messages.clear();
    }
    for (auto& token : tokens) {
      if (callbacks.on_token_refreshed) {
        callbacks.on_token_refreshed(std::move(token));
      }
    }
    for (auto& msg : messages) {
      if (callbacks.on_message_received) {
        callbacks.on_message_received(std::move(msg), {});
      }
    }
    for (auto& open : opens) {
      if (callbacks.on_notification_opened) {
        callbacks.on_notification_opened(std::move(open));
      }
    }
  }

  void DetachBackend() {
    std::function<void(PushResult<PushToken>)> pending_reg;
    {
      std::lock_guard lock(mutex);
      backend_attached = false;
      callbacks = {};
      pending_reg = std::move(pending_register);
      pending_register = nullptr;
    }
    if (pending_reg) {
      pending_reg(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
    }
  }

  void BeginRegister(std::function<void(PushResult<PushToken>)> completion) {
    {
      std::lock_guard lock(mutex);
      pending_register = std::move(completion);
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [[NSApplication sharedApplication] registerForRemoteNotifications];
    });
  }

  void CancelRegister() {
    std::lock_guard lock(mutex);
    pending_register = nullptr;
  }

  void HandleDeviceToken(NSData* token_data) {
    const std::string hex = EncodeMacApnsDeviceToken(token_data);
    if (hex.empty()) {
      HandleRegisterError(nil);
      return;
    }
    PushToken token;
    token.provider_id = std::string(providers::kApns);
    token.token = hex;
    token.environment = DetectMacApnsEnvironment();
    token.obtained_at = std::chrono::system_clock::now();
    NSString* bundle_id = [[NSBundle mainBundle] bundleIdentifier];
    if (bundle_id != nil) {
      token.metadata.emplace("bundle_id", PlatformPayload(NsStringToUtf8(bundle_id)));
    }

    std::function<void(PushResult<PushToken>)> reg_completion;
    std::function<void(PushToken)> refresh_cb;
    {
      std::lock_guard lock(mutex);
      reg_completion = std::move(pending_register);
      pending_register = nullptr;
      if (!reg_completion) {
        if (backend_attached) {
          refresh_cb = callbacks.on_token_refreshed;
        } else {
          buffered_tokens.push_back(token);
        }
      }
    }
    if (reg_completion) {
      reg_completion(PushResult<PushToken>::Success(std::move(token)));
    } else if (refresh_cb) {
      refresh_cb(std::move(token));
    }
  }

  void HandleRegisterError(NSError* error) {
    std::function<void(PushResult<PushToken>)> reg_completion;
    {
      std::lock_guard lock(mutex);
      reg_completion = std::move(pending_register);
      pending_register = nullptr;
    }
    if (reg_completion) {
      reg_completion(PushResult<PushToken>::Failure(MapMacApnsError(error)));
    }
  }

  void HandleRemoteMessage(PushMessage message) {
    std::function<void(PushMessage, BackgroundFetchCallback)> msg_cb;
    {
      std::lock_guard lock(mutex);
      if (backend_attached) {
        msg_cb = callbacks.on_message_received;
      } else {
        buffered_messages.push_back(std::move(message));
        return;
      }
    }
    if (msg_cb) {
      msg_cb(std::move(message), {});
    }
  }

  void HandleRemoteOpen(UNNotificationResponse* response) {
    std::function<void(PushNotificationOpen)> open_cb;
    {
      std::lock_guard lock(mutex);
      const bool cold_start = !observed_first_launch_open && !backend_attached;
      observed_first_launch_open = true;
      PushNotificationOpen open = ParseMacApnsOpen(response, cold_start);
      if (backend_attached) {
        open_cb = callbacks.on_notification_opened;
      } else {
        buffered_opens.push_back(std::move(open));
        return;
      }
      if (open_cb) {
        open_cb(std::move(open));
      }
    }
  }

  std::mutex mutex;
  ForegroundPresentation foreground_presentation{};
  BackendCallbacks callbacks{};
  bool backend_attached = false;
  bool observed_first_launch_open = false;
  std::function<void(PushResult<PushToken>)> pending_register;
  std::deque<PushNotificationOpen> buffered_opens;
  std::deque<PushToken> buffered_tokens;
  std::deque<PushMessage> buffered_messages;
};

} // namespace huxerui::push::detail

@interface HuxerUIPushMacNotificationProxy : NSObject <UNUserNotificationCenterDelegate>
@property(nonatomic, weak) id<UNUserNotificationCenterDelegate> previousDelegate;
@end

@implementation HuxerUIPushMacNotificationProxy

- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions options))completionHandler {
  if ([notification.request.trigger isKindOfClass:[UNPushNotificationTrigger class]]) {
    auto& hub = huxerui::push::detail::MacPushHub::Shared();
    const auto message_id = huxerui::push::detail::NsStringToUtf8(notification.request.identifier);
    auto msg = huxerui::push::detail::ParseMacApnsMessage(
        notification.request.content.userInfo, message_id, huxerui::push::PushDeliveryContext::Foreground);
    hub.HandleRemoteMessage(std::move(msg));
    completionHandler(huxerui::push::detail::ComputeMacPresentationOptions(hub.CurrentPresentation()));
    return;
  }
  id<UNUserNotificationCenterDelegate> prev = self.previousDelegate;
  if (prev != nil && [prev respondsToSelector:@selector(userNotificationCenter:willPresentNotification:withCompletionHandler:)]) {
    [prev userNotificationCenter:center willPresentNotification:notification withCompletionHandler:completionHandler];
  } else {
    completionHandler(0);
  }
}

- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
  if ([response.notification.request.trigger isKindOfClass:[UNPushNotificationTrigger class]]) {
    huxerui::push::detail::MacPushHub::Shared().HandleRemoteOpen(response);
    completionHandler();
    return;
  }
  id<UNUserNotificationCenterDelegate> prev = self.previousDelegate;
  if (prev != nil && [prev respondsToSelector:@selector(userNotificationCenter:didReceiveNotificationResponse:withCompletionHandler:)]) {
    [prev userNotificationCenter:center didReceiveNotificationResponse:response withCompletionHandler:completionHandler];
  } else {
    completionHandler();
  }
}

@end

namespace huxerui::push::detail {
namespace {

static HuxerUIPushMacNotificationProxy* g_mac_notification_proxy = nil;
static IMP g_mac_prev_did_register_imp = nullptr;
static IMP g_mac_prev_did_fail_imp = nullptr;
static IMP g_mac_prev_did_receive_remote_imp = nullptr;
static bool g_mac_hooks_installed = false;

void HookMacDidRegister(id self, SEL cmd, NSApplication* application, NSData* device_token) {
  MacPushHub::Shared().HandleDeviceToken(device_token);
  if (g_mac_prev_did_register_imp != nullptr) {
    reinterpret_cast<void (*)(id, SEL, NSApplication*, NSData*)>(g_mac_prev_did_register_imp)(
        self, cmd, application, device_token);
  }
}

void HookMacDidFailToRegister(id self, SEL cmd, NSApplication* application, NSError* error) {
  MacPushHub::Shared().HandleRegisterError(error);
  if (g_mac_prev_did_fail_imp != nullptr) {
    reinterpret_cast<void (*)(id, SEL, NSApplication*, NSError*)>(g_mac_prev_did_fail_imp)(
        self, cmd, application, error);
  }
}

void HookMacDidReceiveRemoteNotification(id self, SEL cmd, NSApplication* application, NSDictionary* user_info) {
  const bool active = application.active;
  auto message = ParseMacApnsMessage(
      user_info, {}, active ? PushDeliveryContext::Foreground : PushDeliveryContext::BackgroundSilent);
  MacPushHub::Shared().HandleRemoteMessage(std::move(message));
  if (g_mac_prev_did_receive_remote_imp != nullptr) {
    reinterpret_cast<void (*)(id, SEL, NSApplication*, NSDictionary*)>(g_mac_prev_did_receive_remote_imp)(
        self, cmd, application, user_info);
  }
}

bool HasBundleIdentifier() {
  NSString* bundle_id = [[NSBundle mainBundle] bundleIdentifier];
  return bundle_id != nil && bundle_id.length > 0;
}

void InstallMacDelegateHooks() {
  if (g_mac_hooks_installed) {
    return;
  }
  g_mac_hooks_installed = true;

  if (HasBundleIdentifier()) {
    @try {
      UNUserNotificationCenter* center = UNUserNotificationCenter.currentNotificationCenter;
      if (center != nil && ![center.delegate isKindOfClass:[HuxerUIPushMacNotificationProxy class]]) {
        g_mac_notification_proxy = [[HuxerUIPushMacNotificationProxy alloc] init];
        g_mac_notification_proxy.previousDelegate = center.delegate;
        center.delegate = g_mac_notification_proxy;
      }
    } @catch (NSException*) {
    }
  }

  id<NSApplicationDelegate> delegate = NSApplication.sharedApplication.delegate;
  if (delegate == nil) {
    return;
  }
  Class delegate_class = object_getClass(delegate);

  SEL register_sel = @selector(application:didRegisterForRemoteNotificationsWithDeviceToken:);
  if (Method existing = class_getInstanceMethod(delegate_class, register_sel)) {
    g_mac_prev_did_register_imp = method_setImplementation(existing, reinterpret_cast<IMP>(HookMacDidRegister));
  } else {
    class_addMethod(delegate_class, register_sel, reinterpret_cast<IMP>(HookMacDidRegister), "v@:@@");
  }

  SEL fail_sel = @selector(application:didFailToRegisterForRemoteNotificationsWithError:);
  if (Method existing = class_getInstanceMethod(delegate_class, fail_sel)) {
    g_mac_prev_did_fail_imp = method_setImplementation(existing, reinterpret_cast<IMP>(HookMacDidFailToRegister));
  } else {
    class_addMethod(delegate_class, fail_sel, reinterpret_cast<IMP>(HookMacDidFailToRegister), "v@:@@");
  }

  SEL receive_sel = @selector(application:didReceiveRemoteNotification:);
  if (Method existing = class_getInstanceMethod(delegate_class, receive_sel)) {
    g_mac_prev_did_receive_remote_imp =
        method_setImplementation(existing, reinterpret_cast<IMP>(HookMacDidReceiveRemoteNotification));
  } else {
    class_addMethod(delegate_class, receive_sel, reinterpret_cast<IMP>(HookMacDidReceiveRemoteNotification), "v@:@@");
  }

  NSApplication.sharedApplication.delegate = nil;
  NSApplication.sharedApplication.delegate = delegate;
}

class MacPushBackend final : public PlatformBackend {
public:
  void Attach(BackendCallbacks callbacks, const InstallOptions& options) override {
    InstallMacDelegateHooks();
    MacPushHub::Shared().ConfigurePresentation(options.foreground_presentation);
    MacPushHub::Shared().AttachBackend(std::move(callbacks));
  }

  void Detach() override {
    MacPushHub::Shared().DetachBackend();
  }

  CancelOperation QueryCapabilities(
      const InstallOptions&,
      std::function<void(PushResult<PushCapabilities>)> completion) override {
    if (!HasBundleIdentifier()) {
      PushCapabilities caps;
      caps.availability = PushAvailability::NotConfigured;
      caps.notification_permission = PermissionStatus::Unavailable;
      completion(PushResult<PushCapabilities>::Success(std::move(caps)));
      return {};
    }
    auto shared_completion = std::make_shared<std::function<void(PushResult<PushCapabilities>)>>(std::move(completion));
    @try {
      UNUserNotificationCenter* center = UNUserNotificationCenter.currentNotificationCenter;
      if (center == nil) {
        PushCapabilities caps;
        caps.availability = PushAvailability::ServiceUnavailable;
        caps.notification_permission = PermissionStatus::Unavailable;
        (*shared_completion)(PushResult<PushCapabilities>::Success(std::move(caps)));
        return {};
      }
      [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings* settings) {
        PushCapabilities caps;
        caps.availability = PushAvailability::Available;
        caps.notification_permission = settings == nil ? PermissionStatus::Unavailable
                                                       : MapMacAuthorizationStatus(settings.authorizationStatus);
        caps.active_provider_id = std::string(providers::kApns);
        caps.supports_silent_push = true;
        caps.supports_foreground_presentation_control = true;
        caps.supports_unregister = true;
        caps.providers.push_back(PushProviderInfo{
            .id = std::string(providers::kApns),
            .display_name = "Apple Push Notification service",
            .priority = 100,
            .available = true,
            .supports_silent_push = true,
            .supports_unregister = true,
            .requires_notification_permission_for_token = false,
        });
        (*shared_completion)(PushResult<PushCapabilities>::Success(std::move(caps)));
      }];
    } @catch (NSException*) {
      PushCapabilities caps;
      caps.availability = PushAvailability::NotConfigured;
      caps.notification_permission = PermissionStatus::Unavailable;
      (*shared_completion)(PushResult<PushCapabilities>::Success(std::move(caps)));
    }
    return {};
  }

  CancelOperation Register(
      const RegisterOptions&,
      const InstallOptions&,
      std::function<void(PushResult<PushToken>)> completion) override {
    if (!HasBundleIdentifier()) {
      completion(PushResult<PushToken>::Failure(MakeError(
          PushErrorCode::NotConfigured,
          "macOS APNs registration requires a signed app bundle with a bundle identifier.",
          std::string(providers::kApns))));
      return {};
    }
    InstallMacDelegateHooks();
    MacPushHub::Shared().BeginRegister(std::move(completion));
    return [] { MacPushHub::Shared().CancelRegister(); };
  }

  CancelOperation Unregister(
      std::optional<std::string>,
      std::function<void(PushResult<void>)> completion) override {
    auto shared_completion = std::make_shared<std::function<void(PushResult<void>)>>(std::move(completion));
    dispatch_async(dispatch_get_main_queue(), ^{
      [[NSApplication sharedApplication] unregisterForRemoteNotifications];
      (*shared_completion)(PushResult<void>::Success());
    });
    return {};
  }

  void ApplyForegroundPresentation(ForegroundPresentation presentation) override {
    MacPushHub::Shared().ConfigurePresentation(presentation);
  }
};

} // namespace

void PreparePlatformHooks(const InstallOptions& options) {
  MacPushHub::Shared().ConfigurePresentation(options.foreground_presentation);
  InstallMacDelegateHooks();
}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime&) {
  return std::make_shared<MacPushBackend>();
}

} // namespace huxerui::push::detail
