#pragma once

/// @file
/// @brief Cross-platform remote push notification registration, message delivery, and pluggable provider bridge.
///
/// Include <huxerui/push.h> and link HuxerUI::Push, or use `import Push;` in an mcpp project. Register Install(),
/// InstallWithOptions(), or MakeInstallHook() once in AppOptions::application_hooks, then acquire a service handle
/// through UsePush() or UseService<PushService>().
///
/// Responsibilities are intentionally separated from HuxerUI Core:
/// - HuxerUI Core owns notification authorization prompts (UseApplication().CheckPermissionAsync(),
///   RequestPermissionAsync(), and OpenPermissionSettingsAsync() with Permission::Notifications) and local
///   notifications (UseApplication().LocalNotifications() and NotificationActivation in ApplicationActivation).
/// - Lib-Push owns remote device tokens, vendor push channels (APNs, optional Android FCM, Android Java PushProvider
///   SPI for Mainland China OEM SDKs without GMS, Web Push, and C++ PushProvider extensions), foreground and silent
///   remote messages, and remote notification tap routing.
///
/// Installing the library or querying capabilities never presents a system permission dialog or initializes
/// third-party vendor push SDKs. Call RegisterAsync() explicitly after application onboarding and user privacy consent.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/app.h>
#include <huxerui/data.h>
#include <huxerui/platform_registry.h>
#include <huxerui/system.h>
#include <huxerui/task.h>

namespace huxerui::push {

/// @brief Well-known canonical provider identifiers.
///
/// Provider identifiers are open-ended lowercase UTF-8 strings so Android OEM adapters and custom C++ providers can
/// participate without modifying this library.
namespace providers {
/// Apple Push Notification service on iOS, iPadOS, and macOS.
inline constexpr std::string_view kApns = "apns";
/// Firebase Cloud Messaging on Android devices with Google Play Services.
inline constexpr std::string_view kFcm = "fcm";
/// W3C Push API with VAPID authentication on Web (Emscripten).
inline constexpr std::string_view kWebPush = "web_push";
/// Conventional identifier for Huawei Mobile Services (HMS) Push adapters on Android.
inline constexpr std::string_view kHms = "hms";
/// Conventional identifier for Xiaomi MiPush adapters on Android.
inline constexpr std::string_view kMiPush = "mipush";
/// Conventional identifier for OPPO Push adapters on Android.
inline constexpr std::string_view kOppo = "oppo";
/// Conventional identifier for vivo Push adapters on Android.
inline constexpr std::string_view kVivo = "vivo";
/// Conventional identifier for Honor Push adapters on Android.
inline constexpr std::string_view kHonor = "honor";
} // namespace providers

/// @brief Overall remote push availability reported by the current host, independent of notification permission.
enum class PushAvailability {
  /// At least one push provider is registered and ready on the current device.
  Available,
  /// The host supports pluggable providers (such as Android), but no registered provider supports this device.
  NoProviderAvailable,
  /// A provider exists, but its required system service or runtime context is currently unavailable.
  ServiceUnavailable,
  /// Required host configuration (entitlements, VAPID public key, or Service Worker) is missing or invalid.
  NotConfigured,
  /// This platform target has no built-in remote push backend and no custom C++ provider is available.
  UnsupportedPlatform,
};

/// @brief Delivery environment associated with a remote push token.
enum class PushEnvironment {
  /// The provider does not distinguish environments or could not determine the active environment.
  Unknown,
  /// Production push gateway (for example, APNs production).
  Production,
  /// Development or sandbox push gateway (for example, APNs sandbox).
  Sandbox,
};

/// @brief Application execution context observed when a remote message arrives.
enum class PushDeliveryContext {
  /// The application was active in the foreground when the message arrived.
  Foreground,
  /// The message arrived as a background silent/data-only wake-up push.
  BackgroundSilent,
  /// The message was delivered to the application while in the background.
  Background,
};

/// @brief Outcome reported to the operating system after handling a background silent push.
enum class BackgroundFetchOutcome {
  /// Background processing fetched or applied new application data.
  NewData,
  /// Background processing succeeded with no new data to store.
  NoData,
  /// Background processing failed before completing its work.
  Failed,
};

/// @brief System presentation policy applied when a remote alert notification arrives while the app is in foreground.
///
/// Primarily controls UNUserNotificationCenter presentation on iOS and macOS and Android providers that inspect the
/// library's foreground presentation setting.
struct ForegroundPresentation {
  /// Whether to show a transient banner or heads-up alert while active.
  bool show_banner = true;
  /// Whether to keep the notification in the system notification center list.
  bool show_in_list = true;
  /// Whether to play the notification sound while active.
  bool play_sound = true;
  /// Whether to apply the badge value carried by the notification while active.
  bool update_badge = true;

  bool operator==(const ForegroundPresentation&) const = default;
};

/// @brief Descriptor and capability flags for a single push provider.
struct PushProviderInfo {
  /// Non-empty lowercase provider identifier (for example "apns", "fcm", "hms", or "web_push").
  std::string id;
  /// Human-readable display name intended for diagnostics and status screens.
  std::string display_name;
  /// Routing priority used during automatic provider selection; larger values are preferred.
  int priority = 0;
  /// True when this provider is supported in the current device and runtime environment.
  bool available = false;
  /// True when this provider supports silent/data-only background push delivery.
  bool supports_silent_push = false;
  /// True when this provider supports client-initiated token unregistration.
  bool supports_unregister = false;
  /// True when obtaining a token requires Notification permission to be granted first (for example Web Push).
  bool requires_notification_permission_for_token = false;

  bool operator==(const PushProviderInfo&) const = default;
};

/// @brief Read-only snapshot of remote push availability, discovered providers, and notification authorization.
///
/// Obtain through PushService::QueryCapabilitiesAsync(). Modifying a returned copy does not affect the service.
struct PushCapabilities {
  /// High-level availability of remote push on this host.
  PushAvailability availability = PushAvailability::UnsupportedPlatform;
  /// Current read-only notification authorization reported by the host, without triggering a permission prompt.
  PermissionStatus notification_permission = PermissionStatus::Unavailable;
  /// Identifier of the highest-priority available provider that automatic registration will select, if any.
  std::optional<std::string> active_provider_id;
  /// All built-in, platform-SPI, and custom C++ providers discovered on this host, ordered by priority descending.
  std::vector<PushProviderInfo> providers;
  /// True when the active provider supports silent/data-only background messages.
  bool supports_silent_push = false;
  /// True when the host supports applying ForegroundPresentation options.
  bool supports_foreground_presentation_control = false;
  /// True when the active provider supports UnregisterAsync().
  bool supports_unregister = false;

  bool operator==(const PushCapabilities&) const = default;
};

/// @brief Device push registration token returned by RegisterAsync() or delivered by OnTokenRefreshed().
///
/// Always upload both provider_id and token (and environment on Apple platforms) to your application server so it can
/// route pushes through the matching gateway.
struct PushToken {
  /// Identifier of the provider that issued this token (for example "apns", "fcm", "hms", or "web_push").
  std::string provider_id;
  /// Opaque UTF-8 token string (lowercase hex on APNs, registration ID on Android, PushSubscription JSON on Web).
  std::string token;
  /// Active gateway environment when known (Sandbox or Production on APNs; Unknown when not applicable).
  PushEnvironment environment = PushEnvironment::Unknown;
  /// UTC timestamp recorded when the token was obtained or refreshed.
  std::chrono::system_clock::time_point obtained_at{};
  /// Provider-specific supplementary fields (for example Web Push "endpoint", "p256dh", and "auth").
  PlatformPayload::Object metadata;

  bool operator==(const PushToken&) const = default;
};

/// @brief Visible notification display fields attached to a remote push message or tap event.
struct PushNotificationContent {
  /// Notification title text, if supplied by the remote payload.
  std::optional<std::string> title;
  /// Notification subtitle text (primarily Apple platforms), if supplied.
  std::optional<std::string> subtitle;
  /// Notification body text, if supplied.
  std::optional<std::string> body;
  /// Android notification channel identifier or Apple thread identifier, if supplied.
  std::optional<std::string> channel_id;
  /// Notification category or action group identifier, if supplied.
  std::optional<std::string> category;
  /// Requested badge count from the remote payload, if supplied.
  std::optional<int> badge;
  /// Requested sound name from the remote payload, if supplied.
  std::optional<std::string> sound;
  /// Optional remote image URL attached to the notification, if supplied.
  std::optional<std::string> image_url;

  bool operator==(const PushNotificationContent&) const = default;
};

/// @brief Remote push message delivered while the application is running or woken for background silent fetch.
struct PushMessage {
  /// Identifier of the provider that delivered this message.
  std::string provider_id;
  /// Provider-assigned message identifier, or empty when the channel supplies none.
  std::string message_id;
  /// Application context at the time of delivery.
  PushDeliveryContext delivery_context = PushDeliveryContext::Foreground;
  /// True for silent/data-only pushes (such as APNs content-available without alert or Android data-only messages).
  bool is_silent = false;
  /// Visible notification fields when the remote payload included display content.
  std::optional<PushNotificationContent> notification;
  /// Application-defined business key-value payload preserved as PlatformPayload::Object.
  PlatformPayload::Object data;
  /// Optional collapse or deduplication key (FCM collapse_key or APNs apns-collapse-id).
  std::optional<std::string> collapse_key;
  /// UTC timestamp recorded when the client received the message.
  std::chrono::system_clock::time_point received_at{};

  bool operator==(const PushMessage&) const = default;
};

/// @brief Payload delivered when the user opens the application by tapping a remote notification.
///
/// Cold-start taps are buffered automatically until consumed by TakeInitialNotificationOpen() or delivered to a
/// subscriber registered through OnNotificationOpened().
struct PushNotificationOpen {
  /// Identifier of the provider that originated the tapped notification.
  std::string provider_id;
  /// Provider-assigned message identifier, or empty when unavailable.
  std::string message_id;
  /// Interaction action identifier; empty or "default" indicates primary tap.
  std::string action_id;
  /// True when tapping this notification launched the application process from a terminated condition.
  bool is_cold_start = false;
  /// Visible notification fields associated with the tapped notification, when available.
  std::optional<PushNotificationContent> notification;
  /// Application-defined routing payload (for example route paths or entity IDs).
  PlatformPayload::Object data;
  /// UTC timestamp recorded when the tap event was captured.
  std::chrono::system_clock::time_point opened_at{};

  bool operator==(const PushNotificationOpen&) const = default;
};

/// @brief Portable error categories for push capability queries, registration, unregistration, and subscriptions.
///
/// Canceling an awaiting Task suppresses completion and does not produce a PushErrorCode.
enum class PushErrorCode {
  /// A caller-supplied option, provider identifier, timeout, or callback violated its contract.
  InvalidArgument,
  /// The owning HuxerUI application Runtime has shut down.
  Closed,
  /// This platform target has no built-in remote push implementation and no matching custom provider.
  UnsupportedPlatform,
  /// No registered provider is available on the current device (for example Android without GMS or OEM adapters).
  NoProviderAvailable,
  /// The explicitly requested preferred_provider_id is not registered on this host.
  ProviderNotFound,
  /// The selected provider's system service or browser push context is currently unavailable.
  ServiceUnavailable,
  /// Required host configuration (such as APNs entitlement, VAPID key, or Service Worker) is missing.
  NotConfigured,
  /// Notification authorization has not been granted yet; request Permission::Notifications via HuxerUI Core.
  PermissionRequired,
  /// Notification authorization was denied or restricted by the user or operating system.
  PermissionDenied,
  /// A transient network or gateway failure prevented completing registration or unregistration.
  NetworkError,
  /// The operation did not complete before its configured timeout expired.
  Timeout,
  /// Another registration or unregistration operation is already in flight.
  Busy,
  /// The underlying operating system or vendor SDK returned an error; inspect provider_error_code for details.
  ProviderFailure,
};

/// @brief Operational failure carrying a portable category, human-readable message, and optional vendor diagnostics.
struct PushError {
  /// Stable category suitable for programmatic control flow.
  PushErrorCode code = PushErrorCode::ProviderFailure;
  /// Human-readable diagnostic message for logs; wording may vary across platforms and versions.
  std::string message;
  /// Identifier of the provider that reported the failure, when applicable.
  std::optional<std::string> provider_id;
  /// Raw operating-system or vendor SDK error code as text (such as an APNs NSError code or HMS code), when available.
  std::optional<std::string> provider_error_code;

  bool operator==(const PushError&) const = default;
};

/// @brief Owned outcome of a push operation holding either a success payload or a PushError.
/// @tparam T Owned success value type, or void when success carries no payload.
template <class T> using PushResult = huxerui::Result<T, PushError>;

/// @brief Optional cancellation closure returned by custom PushProvider asynchronous operations.
using CancelOperation = std::function<void()>;

/// @brief Callback invoked once when a background silent push completes its native OS completion handler.
using BackgroundFetchCallback = std::function<void(BackgroundFetchOutcome)>;

namespace detail {
class DeliveryCompletionImpl;
class ProviderHostImpl;
class Service;
} // namespace detail

/// @brief Move-only completion handle for acknowledging background silent push processing.
///
/// On iOS, silent pushes (`content-available: 1`) grant a limited background execution window backed by a system
/// completion handler. Capture this handle into a TaskScope coroutine and call Finish() once background work completes.
/// Destroying an unfinished handle automatically finishes with BackgroundFetchOutcome::NoData. For foreground messages
/// where the host requires no acknowledgement, IsPending() returns false and Finish() is a no-op.
///
/// @code{.cpp}
/// auto sub = push.OnMessageReceived([tasks](const PushMessage& msg, PushDeliveryCompletion completion) {
///   if (!msg.is_silent) {
///     return;
///   }
///   tasks.Launch([msg, done = std::move(completion)]() mutable -> Task<void> {
///     const bool updated = co_await SyncInboxAsync(msg.data);
///     done.Finish(updated ? BackgroundFetchOutcome::NewData : BackgroundFetchOutcome::NoData);
///   });
/// });
/// @endcode
class PushDeliveryCompletion final {
public:
  PushDeliveryCompletion() noexcept = default;
  ~PushDeliveryCompletion();
  PushDeliveryCompletion(PushDeliveryCompletion&& other) noexcept;
  PushDeliveryCompletion& operator=(PushDeliveryCompletion&& other) noexcept;
  PushDeliveryCompletion(const PushDeliveryCompletion&) = delete;
  PushDeliveryCompletion& operator=(const PushDeliveryCompletion&) = delete;

  /// @brief Reports whether this handle still owns an uncompleted native background fetch acknowledgement.
  /// @return True if Finish() has not yet been invoked on an active background completion, otherwise false.
  bool IsPending() const noexcept;

  /// @brief Completes the underlying background push acknowledgement at most once.
  /// @param outcome Result reported back to the operating system scheduler.
  /// Safe to call from any thread or repeatedly; calls after the first completion are ignored.
  void Finish(BackgroundFetchOutcome outcome = BackgroundFetchOutcome::NewData) noexcept;

private:
  explicit PushDeliveryCompletion(std::shared_ptr<detail::DeliveryCompletionImpl> impl) noexcept;

  std::shared_ptr<detail::DeliveryCompletionImpl> impl_;
  friend class detail::Service;
};

/// @brief Thread-safe event sink passed to a custom C++ PushProvider when attached to PushService.
///
/// A custom provider may invoke these methods from any thread; PushService marshals delivery onto the owning
/// application thread and silently ignores notifications arriving after Runtime retirement.
class PushProviderHost final {
public:
  PushProviderHost() = default;

  /// @brief Reports whether the owning PushService is still live.
  /// @return True while the attached Runtime is active, false after detachment or shutdown.
  bool IsAttached() const noexcept;

  /// @brief Publishes a refreshed device token from the custom provider.
  /// @param token Updated token carrying a non-empty provider_id and token string.
  void NotifyTokenRefreshed(PushToken token) const;

  /// @brief Publishes an incoming foreground or silent push message from the custom provider.
  /// @param message Received message payload.
  /// @param completion Optional acknowledgement callback invoked once after application handling finishes.
  void NotifyMessageReceived(PushMessage message, BackgroundFetchCallback completion = {}) const;

  /// @brief Publishes a remote notification tap event from the custom provider.
  /// @param open Tap event carrying provider_id and routing payload.
  void NotifyNotificationOpened(PushNotificationOpen open) const;

private:
  explicit PushProviderHost(std::weak_ptr<detail::ProviderHostImpl> impl) noexcept;

  std::weak_ptr<detail::ProviderHostImpl> impl_;
  friend class detail::Service;
};

/// @brief Configuration for Web Push (Emscripten) VAPID authentication and Service Worker registration.
///
/// Ignored on non-Web platforms.
struct WebPushOptions {
  /// Base64URL-encoded VAPID application server public key (uncompressed 65-byte P-256 key).
  std::string vapid_public_key;
  /// Optional Service Worker script URL to register when no active registration controls the page.
  std::optional<std::string> service_worker_url;
  /// Optional Service Worker registration scope (for example "/").
  std::optional<std::string> service_worker_scope;

  bool operator==(const WebPushOptions&) const = default;
};

/// @brief Options controlling a single PushService::RegisterAsync() invocation.
struct RegisterOptions {
  /// Optional provider identifier overriding InstallOptions::preferred_provider_id for this registration.
  std::optional<std::string> preferred_provider_id;
  /// Optional Base64URL VAPID public key overriding InstallOptions::web on Web platforms.
  std::optional<std::string> web_vapid_public_key;
  /// Positive safety timeout measured from Task execution start. Zero or negative values fail with InvalidArgument.
  std::chrono::milliseconds timeout{30000};

  bool operator==(const RegisterOptions&) const = default;
};

/// @brief Extension interface for registering custom C++ push providers alongside built-in platform providers.
///
/// Use this interface to integrate desktop self-hosted gateways (such as WebSocket or UnifiedPush), custom enterprise
/// transports, or deterministic test providers. Register instances through InstallOptions::custom_providers or
/// PushService::RegisterProvider().
///
/// @code{.cpp}
/// class DemoPushProvider final : public huxerui::push::PushProvider {
/// public:
///   huxerui::push::PushProviderInfo Describe() const override {
///     return {
///         .id = "custom_gateway",
///         .display_name = "Custom Gateway",
///         .priority = 100,
///         .available = true,
///         .supports_silent_push = true,
///         .supports_unregister = true,
///     };
///   }
///
///   huxerui::push::CancelOperation Register(
///       const huxerui::push::RegisterOptions&,
///       std::function<void(huxerui::push::PushResult<huxerui::push::PushToken>)> completion) override {
///     completion(huxerui::push::PushResult<huxerui::push::PushToken>::Success({
///         .provider_id = "custom_gateway",
///         .token = "tok_demo_001",
///     }));
///     return {};
///   }
///
///   huxerui::push::CancelOperation Unregister(
///       std::function<void(huxerui::push::PushResult<void>)> completion) override {
///     completion(huxerui::push::PushResult<void>::Success());
///     return {};
///   }
/// };
/// @endcode
class PushProvider {
public:
  virtual ~PushProvider() = default;

  /// @brief Returns this provider's identity, routing priority, current availability, and feature flags.
  /// @return Provider descriptor. Must supply a non-empty valid UTF-8 id without null bytes.
  /// Implementations must not show permission prompts or perform blocking network I/O here.
  virtual PushProviderInfo Describe() const = 0;

  /// @brief Attaches the provider to PushService's event sink before any registration or message dispatch occurs.
  /// @param host Thread-safe sink used to publish token refreshes, messages, and tap events.
  virtual void Attach(PushProviderHost) {}

  /// @brief Detaches the provider when PushService shuts down with its owning Runtime.
  virtual void Detach() {}

  /// @brief Starts asynchronous registration to obtain a device push token.
  /// @param options Registration options including optional provider override and timeout.
  /// @param completion Callback that must be invoked at most once (from any thread) with a PushToken or PushError.
  /// @return Optional cancellation closure invoked on the application thread if the awaiting Task is canceled or times out.
  virtual CancelOperation Register(
      const RegisterOptions& options,
      std::function<void(PushResult<PushToken>)> completion) = 0;

  /// @brief Starts asynchronous unregistration to invalidate the active device token.
  /// @param completion Callback that must be invoked at most once (from any thread) with success or PushError.
  /// @return Optional cancellation closure invoked if the awaiting Task is canceled.
  virtual CancelOperation Unregister(std::function<void(PushResult<void>)> completion) = 0;

  /// @brief Updates the desired foreground presentation policy when applicable to this provider.
  /// @param presentation New foreground notification presentation options.
  virtual void ApplyForegroundPresentation(ForegroundPresentation) {}
};

/// @brief Installation options supplied to InstallWithOptions() or MakeInstallHook().
struct InstallOptions {
  /// Optional default provider identifier to prefer during RegisterAsync() when RegisterOptions leaves it unset.
  std::optional<std::string> preferred_provider_id;
  /// Initial foreground presentation policy for incoming remote notifications.
  ForegroundPresentation foreground_presentation{};
  /// Optional Web Push VAPID and Service Worker configuration (ignored on non-Web platforms).
  std::optional<WebPushOptions> web;
  /// Optional custom C++ PushProvider instances installed alongside built-in platform providers.
  std::vector<std::shared_ptr<PushProvider>> custom_providers;
};

/// @brief Options controlling PushService::OnNotificationOpened() subscription behavior.
struct OpenSubscriptionOptions {
  /// When true, any unconsumed cold-start or earlier tap events are queued immediately to the new subscriber in FIFO order.
  bool deliver_pending = true;

  bool operator==(const OpenSubscriptionOptions&) const = default;
};

/// @brief Callback invoked on the application thread when a provider publishes a refreshed device token.
using TokenCallback = std::function<void(const PushToken&)>;

/// @brief Callback invoked on the application thread when a foreground or background silent message arrives.
using MessageCallback = std::function<void(const PushMessage&, PushDeliveryCompletion)>;

/// @brief Callback invoked on the application thread when the user taps a remote notification to open the app.
using NotificationOpenCallback = std::function<void(const PushNotificationOpen&)>;

/// @brief Move-only RAII handle owning a single event subscription on PushService.
///
/// Destruction, move assignment, or calling Stop() immediately ends delivery and suppresses any callbacks already queued
/// for dispatch on the application thread. Manage live handles on the application thread.
class Subscription final {
public:
  Subscription() = default;
  ~Subscription();
  Subscription(Subscription&& other) noexcept;
  Subscription& operator=(Subscription&& other) noexcept;
  Subscription(const Subscription&) = delete;
  Subscription& operator=(const Subscription&) = delete;

  /// @brief Stops delivery immediately and releases this subscription.
  ///
  /// Idempotent and safe to call on an empty handle or from within the subscription's own callback.
  /// @pre Must be called on the application thread while the owning Runtime is still live.
  void Stop() noexcept;

  /// @brief Reports whether this handle currently references a live subscription.
  /// @return True if active and not yet stopped or retired by Runtime shutdown, otherwise false.
  bool IsActive() const noexcept;

private:
  Subscription(std::weak_ptr<detail::Service> service, std::uint64_t id) noexcept;

  std::weak_ptr<detail::Service> service_;
  std::uint64_t id_ = 0;
  friend class detail::Service;
};

/// @brief Lightweight application-thread handle to the installed remote push service.
///
/// Acquire either by value via UsePush() or as a shared pointer via UseService<PushService>() after registering
/// Install(), InstallWithOptions(), or MakeInstallHook() in AppOptions::application_hooks. Handles hold a weak
/// reference to the application service so lingering handles safely fail with PushErrorCode::Closed after Runtime
/// shutdown. Invoke service methods on the application thread outside composition.
///
/// @code{.cpp}
/// using namespace huxerui;
/// using namespace huxerui::push;
///
/// auto push = UsePush();
/// auto tasks = UseApplicationTaskScope();
/// tasks.Launch([push]() -> Task<void> {
///   const auto caps = co_await push.QueryCapabilitiesAsync();
///   if (!caps.Succeeded() || caps->availability != PushAvailability::Available) {
///     co_return;
///   }
///   const auto reg = co_await push.RegisterAsync();
///   if (reg.Succeeded()) {
///     // Upload reg->provider_id and reg->token to your backend server.
///   }
/// });
/// @endcode
class PushService final {
public:
  /// @brief Queries host remote push availability, discovered providers, and read-only notification authorization.
  ///
  /// Never presents a permission prompt or initializes third-party vendor SDKs. Unsupported platforms succeed with
  /// PushAvailability::UnsupportedPlatform rather than failing.
  /// @return Lazy Task resolving on the application thread to PushCapabilities or a PushError (such as Closed).
  /// @pre Create and await on the application thread outside composition.
  /// @throws std::logic_error If executed off the application thread.
  Task<PushResult<PushCapabilities>> QueryCapabilitiesAsync() const;

  /// @brief Registers with the selected provider and asynchronously obtains a device push token.
  ///
  /// Call after application onboarding and user privacy consent. Only one RegisterAsync() or UnregisterAsync() may run
  /// at a time; overlapping calls fail with PushErrorCode::Busy. On success, CurrentToken() is updated to the returned
  /// PushToken.
  /// @param options Optional provider selection override, Web VAPID public key override, and positive timeout.
  /// @return Lazy Task resolving on the application thread to PushToken or a PushError (such as InvalidArgument,
  /// Closed, UnsupportedPlatform, NoProviderAvailable, ProviderNotFound, NotConfigured, PermissionRequired,
  /// PermissionDenied, Timeout, Busy, or ProviderFailure).
  /// @pre Create and await on the application thread outside composition.
  /// @throws std::logic_error If executed off the application thread.
  Task<PushResult<PushToken>> RegisterAsync(RegisterOptions options = {}) const;

  /// @brief Unregisters from the currently active push provider and clears CurrentToken().
  ///
  /// Useful when signing out of a user account so the device stops receiving messages for the previous user.
  /// @return Lazy Task resolving on the application thread to success or a PushError (such as Closed, Busy,
  /// UnsupportedPlatform, NoProviderAvailable, or ProviderFailure).
  /// @pre Create and await on the application thread outside composition.
  /// @throws std::logic_error If executed off the application thread.
  Task<PushResult<void>> UnregisterAsync() const;

  /// @brief Returns the most recent device token obtained or refreshed during this Runtime session.
  /// @return The cached PushToken, or std::nullopt if not yet registered, unregistered, or after Runtime shutdown.
  /// @pre Call on the application thread.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  std::optional<PushToken> CurrentToken() const;

  /// @brief Updates the system presentation policy for remote notifications arriving while the app is active.
  /// @param presentation Desired banner, list, sound, and badge presentation flags.
  /// @return Success, or PushErrorCode::Closed if the owning Runtime has retired.
  /// @pre Call on the application thread outside composition.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  PushResult<void> SetForegroundPresentation(ForegroundPresentation presentation) const;

  /// @brief Reads the currently configured foreground presentation policy.
  /// @return Active ForegroundPresentation snapshot, or default values after Runtime shutdown.
  /// @pre Call on the application thread.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  ForegroundPresentation GetForegroundPresentation() const;

  /// @brief Dynamically registers a custom C++ PushProvider on the live PushService.
  ///
  /// Enables deferred registration after privacy consent or runtime plugin initialization. Provider identifiers must be
  /// non-empty valid UTF-8 strings without null bytes and must not duplicate an already registered custom provider.
  /// @param provider Non-null custom PushProvider implementation retained until Runtime shutdown.
  /// @return Success, or PushError (InvalidArgument or Closed).
  /// @pre Call on the application thread outside composition.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  PushResult<void> RegisterProvider(std::shared_ptr<PushProvider> provider) const;

  /// @brief Atomically consumes and returns the cold-start remote notification tap event, if one was captured.
  ///
  /// Subsequent calls return std::nullopt, and the consumed event will not be replayed to OnNotificationOpened().
  /// @return Captured cold-start PushNotificationOpen, or std::nullopt when absent or after Runtime shutdown.
  /// @pre Call on the application thread.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  std::optional<PushNotificationOpen> TakeInitialNotificationOpen() const;

  /// @brief Subscribes to asynchronous device token refreshes published after initial registration.
  ///
  /// Multiple subscribers may coexist. All callbacks execute on the application thread in FIFO order.
  /// @param callback Non-empty callback receiving each refreshed PushToken.
  /// @return Owned RAII Subscription on success, or PushError (InvalidArgument or Closed).
  /// @pre Call on the application thread outside composition.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  PushResult<Subscription> OnTokenRefreshed(TokenCallback callback) const;

  /// @brief Subscribes to incoming foreground messages and background silent pushes.
  ///
  /// Multiple subscribers may coexist. When multiple subscribers observe a silent push with a native completion handle,
  /// the native acknowledgement completes once every subscriber's PushDeliveryCompletion has finished or been destroyed.
  /// @param callback Non-empty callback receiving the message and its PushDeliveryCompletion handle.
  /// @return Owned RAII Subscription on success, or PushError (InvalidArgument or Closed).
  /// @pre Call on the application thread outside composition.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  PushResult<Subscription> OnMessageReceived(MessageCallback callback) const;

  /// @brief Subscribes to remote notification tap events carrying routing payloads.
  ///
  /// When options.deliver_pending is true (default), any unconsumed buffered open events (including a cold-start tap
  /// not previously consumed via TakeInitialNotificationOpen()) are queued to this subscriber in FIFO order on the
  /// application thread.
  /// @param callback Non-empty callback receiving each PushNotificationOpen payload.
  /// @param options Delivery options controlling buffered cold-start replay.
  /// @return Owned RAII Subscription on success, or PushError (InvalidArgument or Closed).
  /// @pre Call on the application thread outside composition.
  /// @throws std::logic_error If called off the application thread while the Runtime is live.
  PushResult<Subscription> OnNotificationOpened(
      NotificationOpenCallback callback, OpenSubscriptionOptions options = {}) const;

private:
  explicit PushService(std::weak_ptr<detail::Service> service) noexcept : service_(std::move(service)) {}

  std::weak_ptr<detail::Service> service_;
  friend PushService UsePush();
  friend void InstallWithOptions(ApplicationContext& context, InstallOptions options);
  friend class detail::Service;
};

/// @brief Installs the remote push service with default options into the current application Runtime.
///
/// Register once in AppOptions::application_hooks. Installing never prompts for notification permission or initializes
/// third-party vendor SDKs.
/// @param context Borrowed application installation context; not retained after this call returns.
/// @pre Register once in AppOptions::application_hooks before calling UsePush() or UseService<PushService>().
/// @code{.cpp}
/// const huxerui::Application application{
///     App,
///     {.application_hooks = {huxerui::push::Install}},
/// };
/// @endcode
void Install(ApplicationContext& context);

/// @brief Installs the remote push service with explicit provider, presentation, Web Push, and custom provider options.
/// @param context Borrowed application installation context; not retained after this call returns.
/// @param options Initial preferred provider, foreground presentation policy, Web Push settings, and custom providers.
/// @throws std::invalid_argument If options contain invalid UTF-8, null bytes, duplicate/null custom providers, or
/// an invalid provider identifier.
/// @pre Call once during AppOptions::application_hooks.
void InstallWithOptions(ApplicationContext& context, InstallOptions options);

/// @brief Creates an ApplicationHook that installs the remote push service with explicit options.
/// @param options Configuration retained by the returned hook until application installation runs.
/// @return An ApplicationHook suitable for AppOptions::application_hooks.
/// @code{.cpp}
/// const huxerui::Application application{
///     App,
///     {.application_hooks = {huxerui::push::MakeInstallHook({
///          .foreground_presentation = {.show_banner = true, .play_sound = true},
///      })}},
/// };
/// @endcode
ApplicationHook MakeInstallHook(InstallOptions options);

/// @brief Acquires a lightweight value handle to the installed remote push service.
///
/// Callable during composition or from application-thread handlers. Equivalent to dereferencing
/// UseService<PushService>(), returning a copyable weak handle that safely reports PushErrorCode::Closed after Runtime
/// shutdown.
/// @return A PushService handle bound weakly to the current Runtime's push service.
/// @pre Install(), InstallWithOptions(), or MakeInstallHook() must have been registered in AppOptions::application_hooks.
/// @throws std::logic_error If the push service was not installed or no active application context exists.
PushService UsePush();

} // namespace huxerui::push
