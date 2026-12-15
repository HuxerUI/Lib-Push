#include "../../../src/platform_backend.h"

#include <emscripten.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace huxerui::push::detail {
namespace {

enum WebProbeResult : int {
  ProbeReady = 0,
  ProbeUnsupported = 1,
  ProbeInsecure = 2,
};

enum WebPermissionKind : int {
  WebPermUnavailable = 0,
  WebPermNotDetermined = 1,
  WebPermGranted = 2,
  WebPermDenied = 3,
};

enum WebBridgeError : int {
  WebErrProviderFailure = 1,
  WebErrNotConfigured = 2,
  WebErrServiceUnavailable = 3,
  WebErrPermissionRequired = 4,
  WebErrPermissionDenied = 5,
  WebErrNetwork = 6,
};

PermissionStatus MapWebPermission(int kind) noexcept {
  switch (kind) {
    case WebPermNotDetermined: return PermissionStatus::NotDetermined;
    case WebPermGranted: return PermissionStatus::Granted;
    case WebPermDenied: return PermissionStatus::Denied;
    case WebPermUnavailable:
    default: return PermissionStatus::Unavailable;
  }
}

PushErrorCode MapWebError(int code) noexcept {
  switch (code) {
    case WebErrNotConfigured: return PushErrorCode::NotConfigured;
    case WebErrServiceUnavailable: return PushErrorCode::ServiceUnavailable;
    case WebErrPermissionRequired: return PushErrorCode::PermissionRequired;
    case WebErrPermissionDenied: return PushErrorCode::PermissionDenied;
    case WebErrNetwork: return PushErrorCode::NetworkError;
    case WebErrProviderFailure:
    default: return PushErrorCode::ProviderFailure;
  }
}

EM_JS(int, ProbeWebPushSupport, (), {
  if (!globalThis.isSecureContext) return 2;
  if (!globalThis.navigator || !navigator.serviceWorker || !globalThis.PushManager) return 1;
  return 0;
});

EM_JS(int, ReadWebNotificationPermission, (), {
  if (!globalThis.Notification || typeof Notification.permission !== "string") return 0;
  if (Notification.permission === "granted") return 2;
  if (Notification.permission === "denied") return 3;
  if (Notification.permission === "default") return 1;
  return 0;
});

EM_JS(void, InstallWebPushListeners, (), {
  if (Module.huxeruiPushListenersInstalled) return;
  Module.huxeruiPushListenersInstalled = true;

  const allocStr = (value) => {
    const text = typeof value === "string" ? value : "";
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
  };

  const forwardPayload = (payload) => {
    if (!payload || typeof payload !== "object") return;
    const msgId = typeof payload.message_id === "string" ? payload.message_id : "";
    const title = typeof payload.title === "string" ? payload.title : "";
    const body = typeof payload.body === "string" ? payload.body : "";
    const actionId = typeof payload.action_id === "string" ? payload.action_id : "";
    const dataJson = payload.data && typeof payload.data === "object" ? JSON.stringify(payload.data) : "";

    const pMsgId = allocStr(msgId);
    const pTitle = allocStr(title);
    const pBody = allocStr(body);
    const pAction = allocStr(actionId);
    const pData = allocStr(dataJson);
    try {
      if (payload.type === "huxerui_push_message" && Module._huxerui_web_push_on_message) {
        Module._huxerui_web_push_on_message(pMsgId, payload.silent ? 1 : 0, pTitle, pBody, pData);
      } else if (payload.type === "huxerui_push_open" && Module._huxerui_web_push_on_open) {
        Module._huxerui_web_push_on_open(pMsgId, pAction, payload.cold_start ? 1 : 0, pTitle, pBody, pData);
      }
    } finally {
      _free(pMsgId);
      _free(pTitle);
      _free(pBody);
      _free(pAction);
      _free(pData);
    }
  };

  Module.huxeruiPushForward = forwardPayload;

  if (typeof globalThis.BroadcastChannel === "function") {
    try {
      const channel = new BroadcastChannel("huxerui_push");
      channel.onmessage = (event) => forwardPayload(event ? event.data : null);
      Module.huxeruiPushChannel = channel;
    } catch (_) {}
  }

  if (globalThis.navigator && navigator.serviceWorker && typeof navigator.serviceWorker.addEventListener === "function") {
    try {
      const handler = (event) => forwardPayload(event ? event.data : null);
      navigator.serviceWorker.addEventListener("message", handler);
      Module.huxeruiPushSwListener = handler;
    } catch (_) {}
  }
});

EM_JS(void, RemoveWebPushListeners, (), {
  if (Module.huxeruiPushChannel) {
    try {
      Module.huxeruiPushChannel.close();
    } catch (_) {}
    Module.huxeruiPushChannel = null;
  }
  if (Module.huxeruiPushSwListener && globalThis.navigator && navigator.serviceWorker &&
      typeof navigator.serviceWorker.removeEventListener === "function") {
    try {
      navigator.serviceWorker.removeEventListener("message", Module.huxeruiPushSwListener);
    } catch (_) {}
    Module.huxeruiPushSwListener = null;
  }
  Module.huxeruiPushListenersInstalled = false;
});

EM_JS(void, StartWebPushRegister, (int req_id, const char* vapid_ptr, const char* sw_url_ptr, const char* sw_scope_ptr), {
  const active = Module.huxeruiPushRequests || (Module.huxeruiPushRequests = new Set());
  active.add(req_id);

  const allocStr = (value) => {
    const text = typeof value === "string" ? value : "";
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
  };

  const fail = (code, message) => {
    if (!active.delete(req_id)) return;
    const pMsg = allocStr(message);
    try {
      Module._huxerui_web_push_register_error(req_id, code, pMsg);
    } finally {
      _free(pMsg);
    }
  };

  const succeed = (tokenJson, endpoint, p256dh, auth) => {
    if (!active.delete(req_id)) return;
    const pToken = allocStr(tokenJson);
    const pEndpoint = allocStr(endpoint);
    const pKey = allocStr(p256dh);
    const pAuth = allocStr(auth);
    try {
      Module._huxerui_web_push_register_success(req_id, pToken, pEndpoint, pKey, pAuth);
    } finally {
      _free(pToken);
      _free(pEndpoint);
      _free(pKey);
      _free(pAuth);
    }
  };

  if (!globalThis.isSecureContext) {
    fail(3, "Web Push requires a secure HTTPS context.");
    return;
  }
  if (!globalThis.navigator || !navigator.serviceWorker || !globalThis.PushManager) {
    fail(3, "Browser does not support ServiceWorker or PushManager.");
    return;
  }
  if (globalThis.Notification) {
    if (Notification.permission === "denied") {
      fail(5, "Notification permission is denied in the browser.");
      return;
    }
    if (Notification.permission !== "granted") {
      fail(4, "Notification permission must be granted via HuxerUI Core before registering Web Push.");
      return;
    }
  }

  const vapidKey = UTF8ToString(vapid_ptr);
  const swUrl = UTF8ToString(sw_url_ptr);
  const swScope = UTF8ToString(sw_scope_ptr);
  if (!vapidKey) {
    fail(2, "Web Push requires a Base64URL VAPID public key.");
    return;
  }

  let applicationServerKey;
  try {
    const padding = "=".repeat((4 - (vapidKey.length % 4)) % 4);
    const base64 = (vapidKey + padding).replace(/-/g, "+").replace(/_/g, "/");
    const raw = atob(base64);
    applicationServerKey = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; ++i) {
      applicationServerKey[i] = raw.charCodeAt(i);
    }
  } catch (err) {
    fail(2, "Invalid Base64URL VAPID public key.");
    return;
  }

  const getRegistration = () => {
    if (swUrl) {
      const regOptions = swScope ? { scope: swScope } : undefined;
      return navigator.serviceWorker.register(swUrl, regOptions).then(() => navigator.serviceWorker.ready);
    }
    return navigator.serviceWorker.ready;
  };

  Promise.resolve()
    .then(() => getRegistration())
    .then((registration) => {
      if (!registration || !registration.pushManager) {
        throw { code: 3, message: "Active ServiceWorker registration lacks PushManager." };
      }
      return registration.pushManager.getSubscription().then((existing) => {
        if (existing) return existing;
        return registration.pushManager.subscribe({
          userVisibleOnly: true,
          applicationServerKey: applicationServerKey,
        });
      });
    })
    .then((subscription) => {
      const json = typeof subscription.toJSON === "function" ? subscription.toJSON() : { endpoint: subscription.endpoint };
      const keys = json.keys || {};
      succeed(JSON.stringify(json), json.endpoint || "", keys.p256dh || "", keys.auth || "");
    })
    .catch((err) => {
      if (err && typeof err.code === "number") {
        fail(err.code, err.message || "Web Push registration failed.");
        return;
      }
      const name = err && err.name ? String(err.name) : "";
      const msg = err && err.message ? String(err.message) : "Web Push registration failed.";
      if (name === "NotAllowedError") {
        fail(5, msg);
      } else if (name === "AbortError" || name === "NetworkError") {
        fail(6, msg);
      } else {
        fail(1, msg);
      }
    });
});

EM_JS(void, StartWebPushUnregister, (int req_id), {
  const active = Module.huxeruiPushRequests || (Module.huxeruiPushRequests = new Set());
  active.add(req_id);

  const done = (ok, code, message) => {
    if (!active.delete(req_id)) return;
    const text = typeof message === "string" ? message : "";
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    try {
      Module._huxerui_web_push_unregister_done(req_id, ok ? 1 : 0, code, ptr);
    } finally {
      _free(ptr);
    }
  };

  if (!globalThis.navigator || !navigator.serviceWorker) {
    done(false, 3, "ServiceWorker is unavailable.");
    return;
  }

  Promise.resolve()
    .then(() => navigator.serviceWorker.ready)
    .then((registration) => {
      if (!registration || !registration.pushManager) return true;
      return registration.pushManager.getSubscription().then((sub) => (sub ? sub.unsubscribe() : true));
    })
    .then(() => done(true, 0, ""))
    .catch((err) => done(false, 1, err && err.message ? String(err.message) : "Web Push unregistration failed."));
});

EM_JS(void, CancelWebPushRequest, (int req_id), {
  if (Module.huxeruiPushRequests) {
    Module.huxeruiPushRequests.delete(req_id);
  }
});

PlatformPayload::Object ParseFlatJsonObject(std::string_view json) {
  PlatformPayload::Object object;
  if (json.size() < 2) {
    return object;
  }
  std::size_t pos = 0;
  auto skip_ws = [&] {
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
      ++pos;
    }
  };
  auto read_string = [&]() -> std::optional<std::string> {
    skip_ws();
    if (pos >= json.size() || json[pos] != '"') {
      return std::nullopt;
    }
    ++pos;
    std::string out;
    while (pos < json.size()) {
      char ch = json[pos++];
      if (ch == '"') {
        return out;
      }
      if (ch == '\\' && pos < json.size()) {
        char esc = json[pos++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          default: out.push_back(esc); break;
        }
      } else {
        out.push_back(ch);
      }
    }
    return std::nullopt;
  };

  skip_ws();
  if (pos >= json.size() || json[pos] != '{') {
    return object;
  }
  ++pos;
  while (pos < json.size()) {
    skip_ws();
    if (pos < json.size() && json[pos] == '}') {
      break;
    }
    auto key = read_string();
    if (!key) {
      break;
    }
    skip_ws();
    if (pos >= json.size() || json[pos] != ':') {
      break;
    }
    ++pos;
    skip_ws();
    if (pos < json.size() && json[pos] == '"') {
      auto val = read_string();
      if (val && IsValidUtf8WithoutNull(*key) && IsValidUtf8WithoutNull(*val)) {
        object.emplace(*key, PlatformPayload(*val));
      }
    } else {
      const std::size_t start = pos;
      while (pos < json.size() && json[pos] != ',' && json[pos] != '}') {
        ++pos;
      }
      std::string raw(json.substr(start, pos - start));
      while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) {
        raw.pop_back();
      }
      if (raw == "true") {
        object.emplace(*key, PlatformPayload(true));
      } else if (raw == "false") {
        object.emplace(*key, PlatformPayload(false));
      } else if (raw == "null") {
        object.emplace(*key, PlatformPayload(nullptr));
      } else if (!raw.empty() && IsValidUtf8WithoutNull(raw)) {
        object.emplace(*key, PlatformPayload(raw));
      }
    }
    skip_ws();
    if (pos < json.size() && json[pos] == ',') {
      ++pos;
    }
  }
  return object;
}

class WebPushBackend;

struct WebPushRegistry {
  static WebPushRegistry& Shared() {
    static WebPushRegistry instance;
    return instance;
  }

  WebPushBackend* active = nullptr;
  int next_id = 1;
  std::map<int, std::function<void(PushResult<PushToken>)>> register_cbs;
  std::map<int, std::function<void(PushResult<void>)>> unregister_cbs;
};

class WebPushBackend final : public PlatformBackend {
public:
  void Attach(BackendCallbacks callbacks, const InstallOptions&) override {
    callbacks_ = std::move(callbacks);
    WebPushRegistry::Shared().active = this;
    InstallWebPushListeners();
  }

  void Detach() override {
    if (WebPushRegistry::Shared().active == this) {
      WebPushRegistry::Shared().active = nullptr;
    }
    RemoveWebPushListeners();
    callbacks_ = {};
    auto regs = std::move(WebPushRegistry::Shared().register_cbs);
    WebPushRegistry::Shared().register_cbs.clear();
    for (auto& [id, cb] : regs) {
      CancelWebPushRequest(id);
      if (cb) {
        cb(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
      }
    }
    auto unregs = std::move(WebPushRegistry::Shared().unregister_cbs);
    WebPushRegistry::Shared().unregister_cbs.clear();
    for (auto& [id, cb] : unregs) {
      CancelWebPushRequest(id);
      if (cb) {
        cb(PushResult<void>::Failure(MakeError(PushErrorCode::Closed)));
      }
    }
  }

  CancelOperation QueryCapabilities(
      const InstallOptions& options,
      std::function<void(PushResult<PushCapabilities>)> completion) override {
    PushCapabilities caps;
    caps.notification_permission = MapWebPermission(ReadWebNotificationPermission());

    const int probe = ProbeWebPushSupport();
    const bool has_vapid = options.web.has_value() && !options.web->vapid_public_key.empty();
    if (probe == ProbeUnsupported) {
      caps.availability = PushAvailability::UnsupportedPlatform;
    } else if (probe == ProbeInsecure) {
      caps.availability = PushAvailability::ServiceUnavailable;
    } else {
      PushProviderInfo info;
      info.id = std::string(providers::kWebPush);
      info.display_name = "Web Push (W3C Push API)";
      info.priority = 100;
      info.available = has_vapid;
      info.supports_silent_push = false;
      info.supports_unregister = true;
      info.requires_notification_permission_for_token = true;
      caps.providers.push_back(info);

      if (has_vapid) {
        caps.availability = PushAvailability::Available;
        caps.active_provider_id = std::string(providers::kWebPush);
        caps.supports_unregister = true;
      } else {
        caps.availability = PushAvailability::NotConfigured;
      }
    }
    completion(PushResult<PushCapabilities>::Success(std::move(caps)));
    return {};
  }

  CancelOperation Register(
      const RegisterOptions& options,
      const InstallOptions& install_options,
      std::function<void(PushResult<PushToken>)> completion) override {
    std::string vapid = options.web_vapid_public_key.value_or(
        install_options.web.has_value() ? install_options.web->vapid_public_key : std::string());
    if (vapid.empty()) {
      completion(PushResult<PushToken>::Failure(MakeError(
          PushErrorCode::NotConfigured,
          "Web Push requires InstallOptions::web::vapid_public_key or RegisterOptions::web_vapid_public_key.",
          std::string(providers::kWebPush))));
      return {};
    }
    const std::string sw_url =
        (install_options.web.has_value() && install_options.web->service_worker_url.has_value())
            ? *install_options.web->service_worker_url
            : std::string();
    const std::string sw_scope =
        (install_options.web.has_value() && install_options.web->service_worker_scope.has_value())
            ? *install_options.web->service_worker_scope
            : std::string();

    const int req_id = WebPushRegistry::Shared().next_id++;
    WebPushRegistry::Shared().register_cbs[req_id] = std::move(completion);
    StartWebPushRegister(req_id, vapid.c_str(), sw_url.c_str(), sw_scope.c_str());
    return [req_id] {
      WebPushRegistry::Shared().register_cbs.erase(req_id);
      CancelWebPushRequest(req_id);
    };
  }

  CancelOperation Unregister(
      std::optional<std::string>,
      std::function<void(PushResult<void>)> completion) override {
    const int req_id = WebPushRegistry::Shared().next_id++;
    WebPushRegistry::Shared().unregister_cbs[req_id] = std::move(completion);
    StartWebPushUnregister(req_id);
    return [req_id] {
      WebPushRegistry::Shared().unregister_cbs.erase(req_id);
      CancelWebPushRequest(req_id);
    };
  }

  void ApplyForegroundPresentation(ForegroundPresentation) override {}

  void EmitMessage(const char* message_id, bool silent, const char* title, const char* body, const char* data_json) {
    if (!callbacks_.on_message_received) {
      return;
    }
    PushMessage msg;
    msg.provider_id = std::string(providers::kWebPush);
    msg.message_id = message_id ? std::string(message_id) : std::string();
    msg.delivery_context = silent ? PushDeliveryContext::BackgroundSilent : PushDeliveryContext::Foreground;
    msg.is_silent = silent;
    msg.received_at = std::chrono::system_clock::now();
    if ((title && title[0] != '\0') || (body && body[0] != '\0')) {
      PushNotificationContent content;
      if (title && title[0] != '\0') {
        content.title = std::string(title);
      }
      if (body && body[0] != '\0') {
        content.body = std::string(body);
      }
      msg.notification = std::move(content);
    }
    if (data_json && data_json[0] != '\0') {
      msg.data = ParseFlatJsonObject(data_json);
    }
    callbacks_.on_message_received(std::move(msg), {});
  }

  void EmitOpen(
      const char* message_id, const char* action_id, bool cold_start, const char* title, const char* body,
      const char* data_json) {
    if (!callbacks_.on_notification_opened) {
      return;
    }
    PushNotificationOpen open;
    open.provider_id = std::string(providers::kWebPush);
    open.message_id = message_id ? std::string(message_id) : std::string();
    open.action_id = action_id ? std::string(action_id) : std::string();
    open.is_cold_start = cold_start;
    open.opened_at = std::chrono::system_clock::now();
    if ((title && title[0] != '\0') || (body && body[0] != '\0')) {
      PushNotificationContent content;
      if (title && title[0] != '\0') {
        content.title = std::string(title);
      }
      if (body && body[0] != '\0') {
        content.body = std::string(body);
      }
      open.notification = std::move(content);
    }
    if (data_json && data_json[0] != '\0') {
      open.data = ParseFlatJsonObject(data_json);
    }
    callbacks_.on_notification_opened(std::move(open));
  }

private:
  BackendCallbacks callbacks_{};
};

} // namespace

void PreparePlatformHooks(const InstallOptions&) {}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime&) {
  return std::make_shared<WebPushBackend>();
}

} // namespace huxerui::push::detail

extern "C" {

EMSCRIPTEN_KEEPALIVE void huxerui_web_push_register_success(
    int req_id, const char* token_json, const char* endpoint, const char* p256dh, const char* auth) {
  using namespace huxerui::push;
  using namespace huxerui::push::detail;
  auto& map = WebPushRegistry::Shared().register_cbs;
  const auto it = map.find(req_id);
  if (it == map.end()) {
    return;
  }
  auto cb = std::move(it->second);
  map.erase(it);
  PushToken token;
  token.provider_id = std::string(providers::kWebPush);
  token.token = token_json ? std::string(token_json) : std::string();
  token.obtained_at = std::chrono::system_clock::now();
  if (endpoint && endpoint[0] != '\0') {
    token.metadata.emplace("endpoint", huxerui::PlatformPayload(std::string(endpoint)));
  }
  if (p256dh && p256dh[0] != '\0') {
    token.metadata.emplace("p256dh", huxerui::PlatformPayload(std::string(p256dh)));
  }
  if (auth && auth[0] != '\0') {
    token.metadata.emplace("auth", huxerui::PlatformPayload(std::string(auth)));
  }
  cb(PushResult<PushToken>::Success(std::move(token)));
}

EMSCRIPTEN_KEEPALIVE void huxerui_web_push_register_error(int req_id, int error_code, const char* message) {
  using namespace huxerui::push;
  using namespace huxerui::push::detail;
  auto& map = WebPushRegistry::Shared().register_cbs;
  const auto it = map.find(req_id);
  if (it == map.end()) {
    return;
  }
  auto cb = std::move(it->second);
  map.erase(it);
  cb(PushResult<PushToken>::Failure(MakeError(
      MapWebError(error_code),
      message ? std::string(message) : std::string(),
      std::string(providers::kWebPush))));
}

EMSCRIPTEN_KEEPALIVE void huxerui_web_push_unregister_done(
    int req_id, int succeeded, int error_code, const char* message) {
  using namespace huxerui::push;
  using namespace huxerui::push::detail;
  auto& map = WebPushRegistry::Shared().unregister_cbs;
  const auto it = map.find(req_id);
  if (it == map.end()) {
    return;
  }
  auto cb = std::move(it->second);
  map.erase(it);
  if (succeeded) {
    cb(PushResult<void>::Success());
  } else {
    cb(PushResult<void>::Failure(MakeError(
        MapWebError(error_code),
        message ? std::string(message) : std::string(),
        std::string(providers::kWebPush))));
  }
}

EMSCRIPTEN_KEEPALIVE void huxerui_web_push_on_message(
    const char* message_id, int silent, const char* title, const char* body, const char* data_json) {
  using namespace huxerui::push::detail;
  if (auto* active = WebPushRegistry::Shared().active) {
    active->EmitMessage(message_id, silent != 0, title, body, data_json);
  }
}

EMSCRIPTEN_KEEPALIVE void huxerui_web_push_on_open(
    const char* message_id, const char* action_id, int cold_start, const char* title, const char* body,
    const char* data_json) {
  using namespace huxerui::push::detail;
  if (auto* active = WebPushRegistry::Shared().active) {
    active->EmitOpen(message_id, action_id, cold_start != 0, title, body, data_json);
  }
}

} // extern "C"
