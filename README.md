# Lib-Push

Lib-Push is a cross-platform C++20 remote push notification and pluggable provider bridge for [HuxerUI](https://github.com/HuxerUI/HuxerUI). It provides a unified abstraction for provider discovery, asynchronous device token registration and unregistration, token rotation callbacks, foreground and background silent push delivery, and cold-start-safe notification tap routing across iOS, macOS, Android, Web, Windows, and Linux.

Link `HuxerUI::Push` and include [`<huxerui/push.h>`](include/huxerui/push.h), or use `import Push;` in an mcpp project. All public types live in `huxerui::push`.

## Ecosystem boundaries

Lib-Push is intentionally scoped to **remote push channels** and composes cleanly with HuxerUI Core without duplicating Core services:

- **Notification permissions (HuxerUI Core)**: Query, prompt, and open system settings through `UseApplication().CheckPermissionAsync()`, `RequestPermissionAsync()`, and `OpenPermissionSettingsAsync()` with `Permission::Notifications`. `PushService::QueryCapabilitiesAsync()` exposes a read-only `PermissionStatus` snapshot and never displays a permission prompt.
- **Local notifications (HuxerUI Core)**: Display, schedule, replace, and cancel device-local notifications through `UseApplication().LocalNotifications()`. Core's `NotificationActivation` in `ApplicationActivation` remains dedicated to Core local notifications and is never hijacked by remote push.
- **Remote push channels (Lib-Push)**: Manages `{provider_id, token}` registration, token rotation, foreground/silent remote push messages, foreground presentation policy, and remote notification tap routing (`TakeInitialNotificationOpen()` / `OnNotificationOpened()`).
- **App icon badges and server-side topics**: App icon badge management belongs to HuxerUI Core (independent of whether remote push is used), while `PushNotificationContent::badge` surfaces any badge value carried in an incoming remote payload. Topic/group fan-out belongs on your application server because APNs and Web Push have no client-side topic API.

## Integration

Use the [HuxerUI SDK](https://github.com/HuxerUI/HuxerUI) and its toolchain for your target platform. The CMake integration requires CMake 3.20 or newer and C++20. The mcpp package targets C++23.

### CMake

Add **one** `huxerui_use_library` declaration after creating your application target (`my_app`). Pass the repository HTTPS URL and exactly one revision selector (`TAG` or `COMMIT`).

#### Git tag

Set `LIB_PUSH_TAG` to a published [Lib-Push Git tag](https://github.com/HuxerUI/Lib-Push/tags) (such as `v0.1.0`) at configure time via `-DLIB_PUSH_TAG=...`.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Push
    URL "https://github.com/HuxerUI/Lib-Push.git"
    TAG "${LIB_PUSH_TAG}"
)
```

#### Git commit

Pin the full 40-character hexadecimal SHA of a published commit via `-DLIB_PUSH_COMMIT=...` for reproducible builds.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Push
    URL "https://github.com/HuxerUI/Lib-Push.git"
    COMMIT "${LIB_PUSH_COMMIT}"
)
```

`huxerui_use_library` links the library privately by default; add `PUBLIC` if your application exposes `huxerui::push` types in its own public headers.

### mcpp

Declare `Push` in your application's `mcpp.toml` and import the module from C++23 sources:

```toml
[dependencies]
Push = { git = "https://github.com/HuxerUI/Lib-Push.git", tag = "v0.1.0" }
```

```cpp
import Push;
```

## Quick start

Register `huxerui::push::Install` (or `MakeInstallHook(...)`) once in `AppOptions::application_hooks`. Acquire the service either by value with `UsePush()` or via `UseService<PushService>()`.

```cpp
#include <huxerui/huxerui.h>
#include <huxerui/push.h>

#include <memory>
#include <string>
#include <vector>

using namespace huxerui;
using namespace huxerui::push;

View App() {
  const auto push = UsePush();
  const auto app = UseApplication();
  const auto tasks = UseApplicationTaskScope();
  const auto status = UseState(std::string{"Ready"});

  Lifecycle([push, tasks, status] {
    auto subs = std::make_shared<std::vector<Subscription>>();

    if (auto open_sub = push.OnNotificationOpened([status](const PushNotificationOpen& open) {
          if (auto it = open.data.find("route"); it != open.data.end()) {
            status = "Navigate to: " + std::string(it->second.AsString());
          }
        });
        open_sub.Succeeded()) {
      subs->push_back(std::move(open_sub).Value());
    }

    if (auto token_sub = push.OnTokenRefreshed([status](const PushToken& token) {
          status = "Refreshed [" + token.provider_id + "]: " + token.token;
        });
        token_sub.Succeeded()) {
      subs->push_back(std::move(token_sub).Value());
    }

    if (auto msg_sub = push.OnMessageReceived([tasks, status](const PushMessage& msg, PushDeliveryCompletion done) {
          if (!msg.is_silent) {
            status = "Foreground push: " + msg.message_id;
            return;
          }
          tasks.Launch([done = std::move(done)]() mutable -> Task<void> {
            // Perform background sync here, then acknowledge the OS budget.
            done.Finish(BackgroundFetchOutcome::NewData);
            co_return;
          });
        });
        msg_sub.Succeeded()) {
      subs->push_back(std::move(msg_sub).Value());
    }

    return [subs] {
      for (auto& sub : *subs) {
        sub.Stop();
      }
    };
  });

  return Column {
    Row {
      Button("Allow Notifications").OnClick([app, tasks, status] {
        tasks.Launch([app, status]() -> Task<void> {
          const auto grant = co_await app.RequestPermissionAsync(Permission::Notifications);
          status = grant == PermissionStatus::Granted ? "Permission granted" : "Permission not granted";
        });
      }),
      Button("Register Push").OnClick([push, tasks, status] {
        tasks.Launch([push, status]() -> Task<void> {
          const auto reg = co_await push.RegisterAsync();
          if (!reg.Succeeded()) {
            status = reg.Error().message;
            co_return;
          }
          status = reg->provider_id + ": " + reg->token;
        });
      }),
    }.With(Spacing(12.0F)),
    Text(status),
  }.With(
      Padding(16.0F),
      Spacing(12.0F)
  );
}

const Application application{
    App,
    {.application_hooks = {huxerui::push::Install}},
};
```

## API and contracts

| Operation | Description |
| --- | --- |
| `QueryCapabilitiesAsync()` | Lazy `Task` returning overall `PushAvailability`, read-only `PermissionStatus`, discovered `PushProviderInfo` entries ordered by priority, and feature flags without prompting or initializing vendor SDKs. |
| `RegisterAsync(options)` | Lazy, cancellable `Task` registering with the highest-priority supported provider (or `preferred_provider_id`) and returning `{provider_id, token, environment, metadata}`. Enforces single-flight execution (`Busy` on overlap) and `options.timeout`. |
| `UnregisterAsync()` | Lazy `Task` unregistering from the active provider and clearing `CurrentToken()`. |
| `CurrentToken()` | Synchronously reads the most recent `PushToken` obtained or refreshed in this Runtime session. |
| `SetForegroundPresentation(options)` | Configures how incoming remote notifications are presented while the application is active. |
| `RegisterProvider(provider)` | Dynamically registers a custom C++ `PushProvider` on the live service (or supply statically via `InstallOptions::custom_providers`). |
| `TakeInitialNotificationOpen()` | Atomically consumes a buffered cold-start remote notification tap event. |
| `OnTokenRefreshed(callback)` | Subscribes to asynchronous device token refreshes on the application thread. Returns a move-only RAII `Subscription`. |
| `OnMessageReceived(callback)` | Subscribes to foreground and background silent messages with a `PushDeliveryCompletion` acknowledgement handle. |
| `OnNotificationOpened(callback, options)` | Subscribes to remote notification tap events; replays unconsumed cold-start taps FIFO by default (`deliver_pending = true`). |

## Platform architecture and pluggable providers

| Platform | Built-in provider | Provider ID | Notes |
| --- | --- | --- | --- |
| iOS 15+ | Apple APNs | `apns` | Chains onto `UNUserNotificationCenter.delegate` so Core `LocalNotification` keeps working untouched; bridges `didReceiveRemoteNotification:fetchCompletionHandler:` to `PushDeliveryCompletion`. |
| macOS 12+ | Apple APNs | `apns` | Chains onto `UNUserNotificationCenter.delegate` and `NSApplicationDelegate`; requires a signed app bundle with push entitlement. |
| Android API 23+ | Pluggable Java SPI + optional `provider-fcm` | `fcm` / `hms` / `mipush` / `oppo` / `vivo` / `honor` / custom | Base `org.huxerui.lib.push` has **zero** third-party or GMS dependencies. Add `provider-fcm` for overseas GMS builds or plug in OEM adapters on the Gradle side. |
| Web (Emscripten) | W3C Push API (VAPID) | `web_push` | Requires HTTPS, a Service Worker (reference bridge in `platform/web/huxerui-push-sw.js`), VAPID public key, and granted `Permission::Notifications`. |
| Windows / Linux | None built-in (`UnsupportedPlatform`) | Custom C++ `PushProvider` | Cleanly degrades to `UnsupportedPlatform` by default; supports plugging in custom C++ providers (such as UnifiedPush or an enterprise WebSocket gateway). |

### Apple (iOS and macOS) setup

- Enable the **Push Notifications** capability (`aps-environment` entitlement) in your Xcode target.
- On iOS, enable **Background Modes -> Remote notifications** when using silent background pushes (`content-available: 1`).
- Lib-Push attaches its `UNUserNotificationCenterDelegate` proxy during `Install()` and forwards all non-push (local) notifications back to HuxerUI Core's delegate.

### Android: GMS-free core and Mainland China OEM providers

The base Android library (`org.huxerui.lib.push`) intentionally contains **no Google Play Services, Firebase, or proprietary OEM SDKs** so Mainland China and privacy-strict builds incur zero unwanted dependencies or pre-consent SDK initialization.

1. **Overseas Android (FCM)**: Add the optional sibling Gradle module `provider-fcm` (`org.huxerui.lib.push.fcm`) and your `google-services.json`. `FcmPushProvider` is discovered via `ServiceLoader` with priority `50`, checks GMS availability non-invasively, and only calls `FirebaseMessaging.getInstance().getToken()` when C++ invokes `RegisterAsync()`.
2. **Mainland China Android (HMS / MiPush / OPPO / vivo / Honor / aggregators)**: Add your chosen vendor SDKs in your app's `build.gradle`, implement `org.huxerui.lib.push.PushProvider`, and register them with `PushProviderRegistry.registerProvider(...)` (recommended priority `100` for OEM system channels so they outrank `fcm(50)`):

```java
public final class HmsPushProvider implements PushProvider {
    @Override public String getProviderId() { return "hms"; }
    @Override public String getDisplayName() { return "Huawei HMS Push"; }
    @Override public int getPriority() { return 100; }
    @Override public PushProviderCapabilities getCapabilities() {
        return PushProviderCapabilities.defaults();
    }

    @Override public boolean isSupported(Context appContext) {
        // Non-invasive HMS Core availability check only; do not initialize SDK here.
        return HuaweiApiAvailability.getInstance()
                .isHuaweiMobileServicesAvailable(appContext) == ConnectionResult.SUCCESS;
    }

    @Override public void register(Context appContext, Map<String, String> options, TokenCallback callback) {
        // Triggered only after user privacy consent when C++ calls RegisterAsync().
        new Thread(() -> {
            try {
                String token = HmsInstanceId.getInstance(appContext).getToken(appId, "HCM");
                callback.onSuccess(new PushTokenResult("hms", token, Collections.emptyMap()));
            } catch (Exception e) {
                callback.onError(PushProviderRegistry.ERR_PROVIDER_FAILURE, e.getMessage(), "");
            }
        }).start();
    }

    @Override public void unregister(Context appContext, CompletionCallback callback) {
        // Delete HMS token and notify callback.
    }

    @Override public PushOpenEvent parseLaunchIntent(Intent intent) {
        // Parse HMS custom click intent extras if present; otherwise return null.
        return null;
    }
}
```

3. **Warm-start notification taps**: `PushBridge` automatically inspects cold-start Activity launch intents via `Application.ActivityLifecycleCallbacks`. For `singleTop`/`singleTask` Activities, forward `onNewIntent` with one line:

```java
@Override
protected void onNewIntent(Intent intent) {
    super.onNewIntent(intent);
    PushBridge.handleNewIntent(this, intent);
}
```

4. **Privacy compliance (PIPL)**: `Install()` and `QueryCapabilitiesAsync()` never initialize vendor push SDKs. Call `RegisterAsync()` only after the user accepts your privacy policy.

### Web Push setup

Copy or import [`platform/web/huxerui-push-sw.js`](platform/web/huxerui-push-sw.js) in your web shell and pass your Base64URL VAPID public key via `MakeInstallHook`:

```cpp
const Application application{
    App,
    {.application_hooks = {huxerui::push::MakeInstallHook({
         .web = huxerui::push::WebPushOptions{
             .vapid_public_key = "<BASE64URL_VAPID_PUBLIC_KEY>",
             .service_worker_url = "/huxerui-push-sw.js",
         },
     })}},
};
```

Request `Permission::Notifications` through HuxerUI Core before calling `RegisterAsync()`. On success, `PushToken::token` contains the canonical `PushSubscription` JSON and `PushToken::metadata` exposes `"endpoint"`, `"p256dh"`, and `"auth"`.

### Custom C++ PushProvider

Desktop or specialized applications can register custom C++ providers via `InstallOptions::custom_providers` or `PushService::RegisterProvider()`. Custom providers participate in the exact same priority resolution, `preferred_provider_id` routing, token caching, and lifecycle shutdown guarantees as built-in platform backends.

## Preview and automated tests

Run the preview application from a library checkout:

```sh
cd examples/preview
huxerui run windows
```

Build and run the C++ contract and platform tests with the installed HuxerUI SDK:

```sh
cmake -S . -B build/tests -G Ninja \
    -DHUXERUI_PUSH_BUILD_TESTS=ON \
    -DCMAKE_BUILD_TYPE=Debug
cmake --build build/tests
ctest --test-dir build/tests --output-on-failure
```

Run the Android Java SPI and optional FCM provider unit tests:

```sh
cd platform/android
./gradlew testDebugUnitTest
```
