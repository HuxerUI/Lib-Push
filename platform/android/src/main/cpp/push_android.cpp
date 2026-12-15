#include "../../../../../src/platform_backend.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <huxerui/android/jni.h>
#include <huxerui/android/platform_registry.h>

namespace huxerui::push::detail {
namespace {

using android::LocalRef;

constexpr char bridge_class_name[] = "org.huxerui.lib.push.PushBridge";

enum BridgePermission : jint {
  PermNotDetermined = 0,
  PermGranted = 1,
  PermDenied = 2,
  PermUnavailable = 3,
};

enum BridgeError : jint {
  ErrInvalidArgument = 1,
  ErrNoProviderAvailable = 2,
  ErrProviderNotFound = 3,
  ErrServiceUnavailable = 4,
  ErrNotConfigured = 5,
  ErrPermissionRequired = 6,
  ErrPermissionDenied = 7,
  ErrNetworkError = 8,
  ErrProviderFailure = 9,
};

PermissionStatus MapBridgePermission(jint value) noexcept {
  switch (value) {
    case PermNotDetermined: return PermissionStatus::NotDetermined;
    case PermGranted: return PermissionStatus::Granted;
    case PermDenied: return PermissionStatus::Denied;
    case PermUnavailable:
    default: return PermissionStatus::Unavailable;
  }
}

PushErrorCode MapBridgeErrorCode(jint value) noexcept {
  switch (value) {
    case ErrInvalidArgument: return PushErrorCode::InvalidArgument;
    case ErrNoProviderAvailable: return PushErrorCode::NoProviderAvailable;
    case ErrProviderNotFound: return PushErrorCode::ProviderNotFound;
    case ErrServiceUnavailable: return PushErrorCode::ServiceUnavailable;
    case ErrNotConfigured: return PushErrorCode::NotConfigured;
    case ErrPermissionRequired: return PushErrorCode::PermissionRequired;
    case ErrPermissionDenied: return PushErrorCode::PermissionDenied;
    case ErrNetworkError: return PushErrorCode::NetworkError;
    case ErrProviderFailure:
    default: return PushErrorCode::ProviderFailure;
  }
}

PushDeliveryContext MapDeliveryContext(jint value) noexcept {
  switch (value) {
    case 1: return PushDeliveryContext::BackgroundSilent;
    case 2: return PushDeliveryContext::Background;
    case 0:
    default: return PushDeliveryContext::Foreground;
  }
}

class JniAttachment final {
public:
  explicit JniAttachment(JavaVM* vm) : vm_(vm) {
    if (!vm_) {
      return;
    }
    const jint status = vm_->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
      detach_ = vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK;
    }
  }

  ~JniAttachment() {
    if (detach_ && vm_) {
      vm_->DetachCurrentThread();
    }
  }

  JNIEnv* Get() const noexcept {
    return env_;
  }

private:
  JavaVM* vm_ = nullptr;
  JNIEnv* env_ = nullptr;
  bool detach_ = false;
};

bool ClearException(JNIEnv* env) {
  if (!env || !env->ExceptionCheck()) {
    return false;
  }
  env->ExceptionClear();
  return true;
}

std::string ReadOptionalString(JNIEnv* env, jstring value) {
  if (!env || !value) {
    return {};
  }
  return android::JavaStringToUtf8(env, value);
}

std::optional<std::string> ReadNullableString(JNIEnv* env, jstring value) {
  if (!env || !value) {
    return std::nullopt;
  }
  return android::JavaStringToUtf8(env, value);
}

PlatformPayload::Object ReadKeyValuePairs(JNIEnv* env, jobjectArray pairs) {
  PlatformPayload::Object object;
  if (!env || !pairs) {
    return object;
  }
  const jsize count = env->GetArrayLength(pairs);
  for (jsize i = 0; i + 1 < count; i += 2) {
    LocalRef<jstring> key_ref(env, static_cast<jstring>(env->GetObjectArrayElement(pairs, i)));
    LocalRef<jstring> val_ref(env, static_cast<jstring>(env->GetObjectArrayElement(pairs, i + 1)));
    const std::string key = ReadOptionalString(env, key_ref.Get());
    const std::string val = ReadOptionalString(env, val_ref.Get());
    if (IsValidUtf8WithoutNull(key) && IsValidUtf8WithoutNull(val)) {
      object.emplace(key, PlatformPayload(val));
    }
  }
  return object;
}

std::chrono::system_clock::time_point FromEpochMs(jlong epoch_ms) {
  if (epoch_ms <= 0) {
    return std::chrono::system_clock::now();
  }
  return std::chrono::system_clock::time_point(std::chrono::milliseconds(epoch_ms));
}

class AndroidPushBackend;

struct NativeRegistry {
  static NativeRegistry& Shared() {
    static NativeRegistry instance;
    return instance;
  }

  std::int64_t Register(std::weak_ptr<AndroidPushBackend> backend) {
    std::lock_guard lock(mutex);
    const std::int64_t id = next_id++;
    entries.emplace(id, std::move(backend));
    return id;
  }

  void Unregister(std::int64_t id) {
    std::lock_guard lock(mutex);
    entries.erase(id);
  }

  std::shared_ptr<AndroidPushBackend> Find(std::int64_t id) {
    std::lock_guard lock(mutex);
    const auto it = entries.find(id);
    return it == entries.end() ? nullptr : it->second.lock();
  }

  std::mutex mutex;
  std::int64_t next_id = 1;
  std::map<std::int64_t, std::weak_ptr<AndroidPushBackend>> entries;
};

class AndroidPushBackend final : public PlatformBackend, public std::enable_shared_from_this<AndroidPushBackend> {
public:
  AndroidPushBackend(JNIEnv* env, jobject context) {
    if (!env || !context) {
      throw std::runtime_error("HuxerUI Android Push backend requires a valid JNIEnv and Context");
    }
    if (env->GetJavaVM(&vm_) != JNI_OK || !vm_) {
      throw std::runtime_error("HuxerUI Android Push backend could not acquire JavaVM");
    }
    app_context_ = env->NewGlobalRef(context);
    if (!app_context_) {
      throw std::runtime_error("HuxerUI Android Push backend could not retain application Context");
    }
  }

  ~AndroidPushBackend() override {
    Detach();
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (env && app_context_) {
      env->DeleteGlobalRef(app_context_);
      app_context_ = nullptr;
    }
  }

  void Attach(BackendCallbacks callbacks, const InstallOptions&) override {
    {
      std::lock_guard lock(mutex_);
      callbacks_ = std::move(callbacks);
    }
    EnsureBridge();
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (env && bridge_ && attach_method_) {
      env->CallVoidMethod(bridge_, attach_method_);
      ClearException(env);
    }
  }

  void Detach() override {
    std::map<std::uint64_t, std::function<void(PushResult<PushToken>)>> pending_reg;
    std::map<std::uint64_t, std::function<void(PushResult<void>)>> pending_unreg;
    std::int64_t handle = 0;
    {
      std::lock_guard lock(mutex_);
      callbacks_ = {};
      pending_reg = std::move(register_requests_);
      register_requests_.clear();
      pending_unreg = std::move(unregister_requests_);
      unregister_requests_.clear();
      handle = std::exchange(native_handle_, 0);
    }
    if (handle != 0) {
      NativeRegistry::Shared().Unregister(handle);
    }
    for (auto& [id, cb] : pending_reg) {
      if (cb) {
        cb(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
      }
    }
    for (auto& [id, cb] : pending_unreg) {
      if (cb) {
        cb(PushResult<void>::Failure(MakeError(PushErrorCode::Closed)));
      }
    }
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (env && bridge_) {
      if (dispose_method_) {
        env->CallVoidMethod(bridge_, dispose_method_);
        ClearException(env);
      }
      env->DeleteGlobalRef(bridge_);
      bridge_ = nullptr;
    }
    if (env && bridge_class_) {
      env->DeleteGlobalRef(bridge_class_);
      bridge_class_ = nullptr;
    }
  }

  CancelOperation QueryCapabilities(
      const InstallOptions&,
      std::function<void(PushResult<PushCapabilities>)> completion) override {
    EnsureBridge();
    PushCapabilities caps;
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (!env || !bridge_) {
      caps.availability = PushAvailability::ServiceUnavailable;
      completion(PushResult<PushCapabilities>::Success(std::move(caps)));
      return {};
    }

    const jint perm = env->CallIntMethod(bridge_, query_permission_method_);
    if (!ClearException(env)) {
      caps.notification_permission = MapBridgePermission(perm);
    }

    LocalRef<jobjectArray> raw_providers(
        env, static_cast<jobjectArray>(env->CallObjectMethod(bridge_, query_providers_method_)));
    if (!ClearException(env) && raw_providers) {
      const jsize len = env->GetArrayLength(raw_providers.Get());
      for (jsize i = 0; i + 6 < len; i += 7) {
        LocalRef<jstring> id_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i)));
        LocalRef<jstring> name_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 1)));
        LocalRef<jstring> prio_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 2)));
        LocalRef<jstring> avail_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 3)));
        LocalRef<jstring> silent_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 4)));
        LocalRef<jstring> unreg_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 5)));
        LocalRef<jstring> reqp_ref(env, static_cast<jstring>(env->GetObjectArrayElement(raw_providers.Get(), i + 6)));

        PushProviderInfo info;
        info.id = ReadOptionalString(env, id_ref.Get());
        info.display_name = ReadOptionalString(env, name_ref.Get());
        const std::string prio_str = ReadOptionalString(env, prio_ref.Get());
        try {
          info.priority = prio_str.empty() ? 0 : std::stoi(prio_str);
        } catch (...) {
          info.priority = 0;
        }
        info.available = ReadOptionalString(env, avail_ref.Get()) == "1";
        info.supports_silent_push = ReadOptionalString(env, silent_ref.Get()) == "1";
        info.supports_unregister = ReadOptionalString(env, unreg_ref.Get()) == "1";
        info.requires_notification_permission_for_token = ReadOptionalString(env, reqp_ref.Get()) == "1";
        if (IsValidProviderId(info.id)) {
          caps.providers.push_back(std::move(info));
        }
      }
    }

    caps.supports_foreground_presentation_control = true;
    const PushProviderInfo* best = nullptr;
    for (const auto& provider : caps.providers) {
      if (provider.available) {
        best = &provider;
        break;
      }
    }
    if (best) {
      caps.availability = PushAvailability::Available;
      caps.active_provider_id = best->id;
      caps.supports_silent_push = best->supports_silent_push;
      caps.supports_unregister = best->supports_unregister;
    } else {
      caps.availability = PushAvailability::NoProviderAvailable;
    }
    completion(PushResult<PushCapabilities>::Success(std::move(caps)));
    return {};
  }

  CancelOperation Register(
      const RegisterOptions& options,
      const InstallOptions&,
      std::function<void(PushResult<PushToken>)> completion) override {
    EnsureBridge();
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (!env || !bridge_) {
      completion(PushResult<PushToken>::Failure(MakeError(PushErrorCode::ServiceUnavailable)));
      return {};
    }

    const std::uint64_t req_id = next_request_id_.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard lock(mutex_);
      register_requests_[req_id] = std::move(completion);
    }

    LocalRef<jstring> preferred_ref =
        options.preferred_provider_id.has_value()
            ? android::Utf8ToJavaString(env, *options.preferred_provider_id)
            : LocalRef<jstring>();
    env->CallVoidMethod(bridge_, register_method_, static_cast<jlong>(req_id), preferred_ref.Get());
    if (ClearException(env)) {
      CompleteRegisterError(req_id, ErrProviderFailure, options.preferred_provider_id.value_or(""),
                            "JNI call to PushBridge.register failed.", "");
      return {};
    }
    return [weak = weak_from_this(), req_id] {
      if (auto self = weak.lock()) {
        std::lock_guard lock(self->mutex_);
        self->register_requests_.erase(req_id);
      }
    };
  }

  CancelOperation Unregister(
      std::optional<std::string> provider_id,
      std::function<void(PushResult<void>)> completion) override {
    EnsureBridge();
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (!env || !bridge_) {
      completion(PushResult<void>::Failure(MakeError(PushErrorCode::ServiceUnavailable)));
      return {};
    }

    const std::uint64_t req_id = next_request_id_.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard lock(mutex_);
      unregister_requests_[req_id] = std::move(completion);
    }

    LocalRef<jstring> id_ref =
        provider_id.has_value() ? android::Utf8ToJavaString(env, *provider_id) : LocalRef<jstring>();
    env->CallVoidMethod(bridge_, unregister_method_, static_cast<jlong>(req_id), id_ref.Get());
    if (ClearException(env)) {
      CompleteUnregister(req_id, false, ErrProviderFailure, provider_id.value_or(""),
                         "JNI call to PushBridge.unregister failed.", "");
      return {};
    }
    return [weak = weak_from_this(), req_id] {
      if (auto self = weak.lock()) {
        std::lock_guard lock(self->mutex_);
        self->unregister_requests_.erase(req_id);
      }
    };
  }

  void ApplyForegroundPresentation(ForegroundPresentation presentation) override {
    EnsureBridge();
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (env && bridge_ && presentation_method_) {
      env->CallVoidMethod(
          bridge_,
          presentation_method_,
          static_cast<jboolean>(presentation.show_banner),
          static_cast<jboolean>(presentation.show_in_list),
          static_cast<jboolean>(presentation.play_sound),
          static_cast<jboolean>(presentation.update_badge));
      ClearException(env);
    }
  }

  void CompleteRegisterSuccess(
      std::uint64_t req_id, std::string provider_id, std::string token_str, jlong obtained_at_ms,
      PlatformPayload::Object metadata) {
    std::function<void(PushResult<PushToken>)> cb;
    {
      std::lock_guard lock(mutex_);
      const auto it = register_requests_.find(req_id);
      if (it == register_requests_.end()) {
        return;
      }
      cb = std::move(it->second);
      register_requests_.erase(it);
    }
    PushToken token;
    token.provider_id = std::move(provider_id);
    token.token = std::move(token_str);
    token.obtained_at = FromEpochMs(obtained_at_ms);
    token.metadata = std::move(metadata);
    if (cb) {
      cb(PushResult<PushToken>::Success(std::move(token)));
    }
  }

  void CompleteRegisterError(
      std::uint64_t req_id, jint error_code, std::string provider_id, std::string message,
      std::string provider_error_code) {
    std::function<void(PushResult<PushToken>)> cb;
    {
      std::lock_guard lock(mutex_);
      const auto it = register_requests_.find(req_id);
      if (it == register_requests_.end()) {
        return;
      }
      cb = std::move(it->second);
      register_requests_.erase(it);
    }
    if (cb) {
      cb(PushResult<PushToken>::Failure(MakeError(
          MapBridgeErrorCode(error_code),
          std::move(message),
          provider_id.empty() ? std::nullopt : std::optional<std::string>(std::move(provider_id)),
          provider_error_code.empty() ? std::nullopt : std::optional<std::string>(std::move(provider_error_code)))));
    }
  }

  void CompleteUnregister(
      std::uint64_t req_id, bool succeeded, jint error_code, std::string provider_id, std::string message,
      std::string provider_error_code) {
    std::function<void(PushResult<void>)> cb;
    {
      std::lock_guard lock(mutex_);
      const auto it = unregister_requests_.find(req_id);
      if (it == unregister_requests_.end()) {
        return;
      }
      cb = std::move(it->second);
      unregister_requests_.erase(it);
    }
    if (!cb) {
      return;
    }
    if (succeeded) {
      cb(PushResult<void>::Success());
    } else {
      cb(PushResult<void>::Failure(MakeError(
          MapBridgeErrorCode(error_code),
          std::move(message),
          provider_id.empty() ? std::nullopt : std::optional<std::string>(std::move(provider_id)),
          provider_error_code.empty() ? std::nullopt : std::optional<std::string>(std::move(provider_error_code)))));
    }
  }

  void HandleTokenRefreshed(
      std::string provider_id, std::string token_str, jlong obtained_at_ms, PlatformPayload::Object metadata) {
    std::function<void(PushToken)> cb;
    {
      std::lock_guard lock(mutex_);
      cb = callbacks_.on_token_refreshed;
    }
    if (!cb) {
      return;
    }
    PushToken token;
    token.provider_id = std::move(provider_id);
    token.token = std::move(token_str);
    token.obtained_at = FromEpochMs(obtained_at_ms);
    token.metadata = std::move(metadata);
    cb(std::move(token));
  }

  void HandleMessageReceived(PushMessage message) {
    std::function<void(PushMessage, BackgroundFetchCallback)> cb;
    {
      std::lock_guard lock(mutex_);
      cb = callbacks_.on_message_received;
    }
    if (cb) {
      cb(std::move(message), {});
    }
  }

  void HandleNotificationOpened(PushNotificationOpen open) {
    std::function<void(PushNotificationOpen)> cb;
    {
      std::lock_guard lock(mutex_);
      cb = callbacks_.on_notification_opened;
    }
    if (cb) {
      cb(std::move(open));
    }
  }

private:
  void EnsureBridge() {
    if (bridge_) {
      return;
    }
    JniAttachment attach(vm_);
    JNIEnv* env = attach.Get();
    if (!env || !app_context_) {
      return;
    }

    LocalRef<jclass> context_cls(env, env->GetObjectClass(app_context_));
    if (ClearException(env) || !context_cls) {
      return;
    }
    jmethodID get_class_loader = env->GetMethodID(context_cls.Get(), "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (ClearException(env) || !get_class_loader) {
      return;
    }
    LocalRef<jobject> loader(env, env->CallObjectMethod(app_context_, get_class_loader));
    if (ClearException(env) || !loader) {
      return;
    }
    LocalRef<jclass> loader_cls(env, env->GetObjectClass(loader.Get()));
    jmethodID load_class = env->GetMethodID(loader_cls.Get(), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (ClearException(env) || !load_class) {
      return;
    }
    LocalRef<jstring> class_name_str = android::Utf8ToJavaString(env, bridge_class_name);
    LocalRef<jclass> loaded_cls(
        env, static_cast<jclass>(env->CallObjectMethod(loader.Get(), load_class, class_name_str.Get())));
    if (ClearException(env) || !loaded_cls) {
      return;
    }

    bridge_class_ = static_cast<jclass>(env->NewGlobalRef(loaded_cls.Get()));
    jmethodID ctor = env->GetMethodID(bridge_class_, "<init>", "(Landroid/content/Context;J)V");
    attach_method_ = env->GetMethodID(bridge_class_, "attach", "()V");
    dispose_method_ = env->GetMethodID(bridge_class_, "dispose", "()V");
    query_permission_method_ = env->GetMethodID(bridge_class_, "queryNotificationPermission", "()I");
    query_providers_method_ = env->GetMethodID(bridge_class_, "queryProviders", "()[Ljava/lang/String;");
    register_method_ = env->GetMethodID(bridge_class_, "register", "(JLjava/lang/String;)V");
    unregister_method_ = env->GetMethodID(bridge_class_, "unregister", "(JLjava/lang/String;)V");
    presentation_method_ = env->GetMethodID(bridge_class_, "applyForegroundPresentation", "(ZZZZ)V");
    if (ClearException(env) || !ctor || !attach_method_ || !dispose_method_ || !query_permission_method_ ||
        !query_providers_method_ || !register_method_ || !unregister_method_ || !presentation_method_) {
      return;
    }

    native_handle_ = NativeRegistry::Shared().Register(weak_from_this());
    LocalRef<jobject> instance(env, env->NewObject(bridge_class_, ctor, app_context_, static_cast<jlong>(native_handle_)));
    if (ClearException(env) || !instance) {
      NativeRegistry::Shared().Unregister(native_handle_);
      native_handle_ = 0;
      return;
    }
    bridge_ = env->NewGlobalRef(instance.Get());
  }

  JavaVM* vm_ = nullptr;
  jobject app_context_ = nullptr;
  jclass bridge_class_ = nullptr;
  jobject bridge_ = nullptr;
  jmethodID attach_method_ = nullptr;
  jmethodID dispose_method_ = nullptr;
  jmethodID query_permission_method_ = nullptr;
  jmethodID query_providers_method_ = nullptr;
  jmethodID register_method_ = nullptr;
  jmethodID unregister_method_ = nullptr;
  jmethodID presentation_method_ = nullptr;
  std::int64_t native_handle_ = 0;
  std::atomic<std::uint64_t> next_request_id_{1};
  std::mutex mutex_;
  BackendCallbacks callbacks_{};
  std::map<std::uint64_t, std::function<void(PushResult<PushToken>)>> register_requests_;
  std::map<std::uint64_t, std::function<void(PushResult<void>)>> unregister_requests_;
};

} // namespace

void PreparePlatformHooks(const InstallOptions&) {}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime& runtime) {
  const android::PlatformEnv env = android::GetPlatformEnv(runtime);
  return std::make_shared<AndroidPushBackend>(env.jni, env.context);
}

} // namespace huxerui::push::detail

extern "C" {

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnRegisterSuccess(
    JNIEnv* env, jobject, jlong handle, jlong request_id, jstring provider_id, jstring token,
    jlong obtained_at_ms, jobjectArray metadata) {
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    backend->CompleteRegisterSuccess(
        static_cast<std::uint64_t>(request_id),
        ReadOptionalString(env, provider_id),
        ReadOptionalString(env, token),
        obtained_at_ms,
        ReadKeyValuePairs(env, metadata));
  }
}

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnRegisterError(
    JNIEnv* env, jobject, jlong handle, jlong request_id, jint error_code, jstring provider_id,
    jstring message, jstring provider_error_code) {
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    backend->CompleteRegisterError(
        static_cast<std::uint64_t>(request_id),
        error_code,
        ReadOptionalString(env, provider_id),
        ReadOptionalString(env, message),
        ReadOptionalString(env, provider_error_code));
  }
}

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnUnregisterResult(
    JNIEnv* env, jobject, jlong handle, jlong request_id, jboolean succeeded, jint error_code,
    jstring provider_id, jstring message, jstring provider_error_code) {
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    backend->CompleteUnregister(
        static_cast<std::uint64_t>(request_id),
        succeeded != JNI_FALSE,
        error_code,
        ReadOptionalString(env, provider_id),
        ReadOptionalString(env, message),
        ReadOptionalString(env, provider_error_code));
  }
}

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnTokenRefreshed(
    JNIEnv* env, jobject, jlong handle, jstring provider_id, jstring token, jlong obtained_at_ms,
    jobjectArray metadata) {
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    backend->HandleTokenRefreshed(
        ReadOptionalString(env, provider_id),
        ReadOptionalString(env, token),
        obtained_at_ms,
        ReadKeyValuePairs(env, metadata));
  }
}

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnMessageReceived(
    JNIEnv* env, jobject, jlong handle, jstring provider_id, jstring message_id, jint delivery_context,
    jboolean silent, jstring title, jstring body, jstring channel_id, jstring image_url, jstring collapse_key,
    jlong received_at_ms, jobjectArray data) {
  using namespace huxerui::push;
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    PushMessage message;
    message.provider_id = ReadOptionalString(env, provider_id);
    message.message_id = ReadOptionalString(env, message_id);
    message.delivery_context = MapDeliveryContext(delivery_context);
    message.is_silent = silent != JNI_FALSE;
    message.collapse_key = ReadNullableString(env, collapse_key);
    message.received_at = FromEpochMs(received_at_ms);
    message.data = ReadKeyValuePairs(env, data);

    PushNotificationContent content;
    content.title = ReadNullableString(env, title);
    content.body = ReadNullableString(env, body);
    content.channel_id = ReadNullableString(env, channel_id);
    content.image_url = ReadNullableString(env, image_url);
    if (content.title || content.body || content.channel_id || content.image_url) {
      message.notification = std::move(content);
    }
    backend->HandleMessageReceived(std::move(message));
  }
}

JNIEXPORT void JNICALL Java_org_huxerui_lib_push_PushBridge_nativeOnNotificationOpened(
    JNIEnv* env, jobject, jlong handle, jstring provider_id, jstring message_id, jstring action_id,
    jboolean cold_start, jstring title, jstring body, jlong opened_at_ms, jobjectArray data) {
  using namespace huxerui::push;
  using namespace huxerui::push::detail;
  if (auto backend = NativeRegistry::Shared().Find(handle)) {
    PushNotificationOpen open;
    open.provider_id = ReadOptionalString(env, provider_id);
    open.message_id = ReadOptionalString(env, message_id);
    open.action_id = ReadOptionalString(env, action_id);
    open.is_cold_start = cold_start != JNI_FALSE;
    open.opened_at = FromEpochMs(opened_at_ms);
    open.data = ReadKeyValuePairs(env, data);

    PushNotificationContent content;
    content.title = ReadNullableString(env, title);
    content.body = ReadNullableString(env, body);
    if (content.title || content.body) {
      open.notification = std::move(content);
    }
    backend->HandleNotificationOpened(std::move(open));
  }
}

} // extern "C"
