#include "platform_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <huxerui/platform_registry.h>

namespace huxerui::push::detail {

namespace {

constexpr char platform_module[] = "push/Platform";
constexpr std::size_t max_buffered_opens = 32;

const char* DefaultErrorMessage(PushErrorCode code) noexcept {
  switch (code) {
    case PushErrorCode::InvalidArgument: return "HuxerUI Push received an invalid argument.";
    case PushErrorCode::Closed: return "HuxerUI Push service is closed because the application Runtime retired.";
    case PushErrorCode::UnsupportedPlatform: return "HuxerUI Push is not supported on this platform.";
    case PushErrorCode::NoProviderAvailable: return "HuxerUI Push has no available push provider on this device.";
    case PushErrorCode::ProviderNotFound: return "HuxerUI Push could not find the requested provider.";
    case PushErrorCode::ServiceUnavailable: return "HuxerUI Push service is currently unavailable.";
    case PushErrorCode::NotConfigured: return "HuxerUI Push host configuration is incomplete.";
    case PushErrorCode::PermissionRequired: return "HuxerUI Push requires notification permission before registering.";
    case PushErrorCode::PermissionDenied: return "HuxerUI Push notification permission was denied.";
    case PushErrorCode::NetworkError: return "HuxerUI Push encountered a network failure.";
    case PushErrorCode::Timeout: return "HuxerUI Push operation timed out.";
    case PushErrorCode::Busy: return "HuxerUI Push already has an active registration or unregistration in flight.";
    case PushErrorCode::ProviderFailure:
    default: return "HuxerUI Push provider failed to complete the operation.";
  }
}

PushErrorCode AvailabilityToErrorCode(PushAvailability availability) noexcept {
  switch (availability) {
    case PushAvailability::Available: return PushErrorCode::ProviderFailure;
    case PushAvailability::NoProviderAvailable: return PushErrorCode::NoProviderAvailable;
    case PushAvailability::ServiceUnavailable: return PushErrorCode::ServiceUnavailable;
    case PushAvailability::NotConfigured: return PushErrorCode::NotConfigured;
    case PushAvailability::UnsupportedPlatform: return PushErrorCode::UnsupportedPlatform;
  }
  return PushErrorCode::UnsupportedPlatform;
}

BackgroundFetchOutcome MergeOutcome(BackgroundFetchOutcome current, BackgroundFetchOutcome next) noexcept {
  if (current == BackgroundFetchOutcome::NewData || next == BackgroundFetchOutcome::NewData) {
    return BackgroundFetchOutcome::NewData;
  }
  if (current == BackgroundFetchOutcome::Failed || next == BackgroundFetchOutcome::Failed) {
    return BackgroundFetchOutcome::Failed;
  }
  return BackgroundFetchOutcome::NoData;
}

void ValidateInstallOptions(const InstallOptions& options) {
  if (options.preferred_provider_id.has_value() && !IsValidProviderId(*options.preferred_provider_id)) {
    throw std::invalid_argument("HuxerUI Push InstallOptions::preferred_provider_id is invalid");
  }
  if (options.web.has_value()) {
    if (!IsValidUtf8WithoutNull(options.web->vapid_public_key)) {
      throw std::invalid_argument("HuxerUI Push WebPushOptions::vapid_public_key is invalid");
    }
    if (options.web->service_worker_url.has_value() && !IsValidUtf8WithoutNull(*options.web->service_worker_url)) {
      throw std::invalid_argument("HuxerUI Push WebPushOptions::service_worker_url is invalid");
    }
    if (options.web->service_worker_scope.has_value() &&
        !IsValidUtf8WithoutNull(*options.web->service_worker_scope)) {
      throw std::invalid_argument("HuxerUI Push WebPushOptions::service_worker_scope is invalid");
    }
  }
  std::vector<std::string> seen_ids;
  seen_ids.reserve(options.custom_providers.size());
  for (const auto& provider : options.custom_providers) {
    if (!provider) {
      throw std::invalid_argument("HuxerUI Push InstallOptions::custom_providers must not contain null");
    }
    const auto info = provider->Describe();
    if (!IsValidProviderId(info.id)) {
      throw std::invalid_argument("HuxerUI Push custom provider id is invalid");
    }
    if (!IsValidUtf8WithoutNull(info.display_name)) {
      throw std::invalid_argument("HuxerUI Push custom provider display_name is invalid");
    }
    if (std::find(seen_ids.begin(), seen_ids.end(), info.id) != seen_ids.end()) {
      throw std::invalid_argument("HuxerUI Push duplicate custom provider id");
    }
    seen_ids.push_back(info.id);
  }
}

struct CompletionBarrier {
  explicit CompletionBarrier(std::size_t count, BackgroundFetchCallback done)
      : remaining(count), callback(std::move(done)) {}

  void CompleteOne(BackgroundFetchOutcome outcome) noexcept {
    BackgroundFetchCallback to_invoke;
    BackgroundFetchOutcome final_outcome = BackgroundFetchOutcome::NoData;
    {
      std::lock_guard lock(mutex);
      merged = MergeOutcome(merged, outcome);
      if (remaining > 0) {
        --remaining;
      }
      if (remaining == 0 && !invoked) {
        invoked = true;
        final_outcome = merged;
        to_invoke = std::move(callback);
      }
    }
    if (to_invoke) {
      to_invoke(final_outcome);
    }
  }

  std::mutex mutex;
  std::size_t remaining = 0;
  BackgroundFetchOutcome merged = BackgroundFetchOutcome::NoData;
  bool invoked = false;
  BackgroundFetchCallback callback;
};

} // namespace

PushError MakeError(PushErrorCode code) {
  return PushError{
      .code = code,
      .message = DefaultErrorMessage(code),
  };
}

PushError MakeError(PushErrorCode code, std::string message, std::optional<std::string> provider_id,
                    std::optional<std::string> provider_error_code) {
  return PushError{
      .code = code,
      .message = message.empty() ? std::string(DefaultErrorMessage(code)) : std::move(message),
      .provider_id = std::move(provider_id),
      .provider_error_code = std::move(provider_error_code),
  };
}

bool IsValidUtf8WithoutNull(std::string_view value) noexcept {
  std::size_t index = 0;
  while (index < value.size()) {
    const unsigned char byte = static_cast<unsigned char>(value[index]);
    if (byte == 0) {
      return false;
    }
    if (byte < 0x80) {
      ++index;
      continue;
    }
    std::size_t length = 0;
    std::uint32_t codepoint = 0;
    if ((byte & 0xE0) == 0xC0) {
      length = 2;
      codepoint = byte & 0x1F;
    } else if ((byte & 0xF0) == 0xE0) {
      length = 3;
      codepoint = byte & 0x0F;
    } else if ((byte & 0xF8) == 0xF0) {
      length = 4;
      codepoint = byte & 0x07;
    } else {
      return false;
    }
    if (index + length > value.size()) {
      return false;
    }
    for (std::size_t offset = 1; offset < length; ++offset) {
      const unsigned char continuation = static_cast<unsigned char>(value[index + offset]);
      if ((continuation & 0xC0) != 0x80) {
        return false;
      }
      codepoint = (codepoint << 6) | (continuation & 0x3F);
    }
    if ((length == 2 && codepoint < 0x80) || (length == 3 && codepoint < 0x800) ||
        (length == 4 && (codepoint < 0x10000 || codepoint > 0x10FFFF)) ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    index += length;
  }
  return true;
}

bool IsValidProviderId(std::string_view id) noexcept {
  if (id.empty() || id.size() > 64 || !IsValidUtf8WithoutNull(id)) {
    return false;
  }
  for (char ch : id) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

class DeliveryCompletionImpl final {
public:
  explicit DeliveryCompletionImpl(std::shared_ptr<CompletionBarrier> barrier) noexcept : barrier_(std::move(barrier)) {}

  ~DeliveryCompletionImpl() {
    Finish(BackgroundFetchOutcome::NoData);
  }

  bool IsPending() const noexcept {
    return barrier_ && !finished_.load(std::memory_order_acquire);
  }

  void Finish(BackgroundFetchOutcome outcome) noexcept {
    if (!barrier_) {
      return;
    }
    if (finished_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    barrier_->CompleteOne(outcome);
  }

private:
  std::shared_ptr<CompletionBarrier> barrier_;
  std::atomic<bool> finished_{false};
};

class ProviderHostImpl final {
public:
  explicit ProviderHostImpl(std::weak_ptr<Service> service) noexcept : service_(std::move(service)) {}

  bool IsAttached() const noexcept {
    return attached_.load(std::memory_order_acquire) && !service_.expired();
  }

  void Detach() noexcept {
    attached_.store(false, std::memory_order_release);
  }

  std::shared_ptr<Service> LockService() const noexcept {
    if (!attached_.load(std::memory_order_acquire)) {
      return nullptr;
    }
    return service_.lock();
  }

private:
  std::weak_ptr<Service> service_;
  std::atomic<bool> attached_{true};
};

class Service final : public std::enable_shared_from_this<Service> {
public:
  Service(TaskScope tasks, InstallOptions options)
      : tasks_(std::move(tasks)),
        thread_(std::this_thread::get_id()),
        options_(std::move(options)),
        foreground_presentation_(options_.foreground_presentation) {}

  ~Service() {
    if (provider_host_) {
      provider_host_->Detach();
    }
    for (auto& [id, provider] : custom_providers_) {
      if (provider) {
        provider->Detach();
      }
    }
    custom_providers_.clear();
    if (backend_) {
      backend_->Detach();
      backend_.reset();
    }
    for (auto& [req_id, cancel] : in_flight_operations_) {
      if (cancel) {
        cancel();
      }
    }
    in_flight_operations_.clear();
    token_subscribers_.clear();
    message_subscribers_.clear();
    open_subscribers_.clear();
  }

  static std::shared_ptr<PushService> MakeFacade(std::weak_ptr<Service> service) {
    return std::shared_ptr<PushService>(new PushService(std::move(service)));
  }

  void Initialize() {
    provider_host_ = std::make_shared<ProviderHostImpl>(weak_from_this());
    for (auto& provider : options_.custom_providers) {
      const auto info = provider->Describe();
      provider->ApplyForegroundPresentation(foreground_presentation_);
      provider->Attach(PushProviderHost(provider_host_));
      custom_providers_.emplace(info.id, provider);
    }
    tasks_.Post([weak = weak_from_this()] {
      if (auto self = weak.lock()) {
        self->EnsureBackend();
      }
    });
  }

  void RequireThread() const {
    if (std::this_thread::get_id() != thread_) {
      throw std::logic_error("HuxerUI Push service operations require the application thread");
    }
  }

  void RemoveSubscription(std::uint64_t id) {
    RequireThread();
    token_subscribers_.erase(id);
    message_subscribers_.erase(id);
    open_subscribers_.erase(id);
  }

  bool HasSubscription(std::uint64_t id) const {
    RequireThread();
    return token_subscribers_.contains(id) || message_subscribers_.contains(id) || open_subscribers_.contains(id);
  }

  std::optional<PushToken> CurrentToken() const {
    RequireThread();
    return current_token_;
  }

  PushResult<void> SetForegroundPresentation(ForegroundPresentation presentation) {
    RequireThread();
    foreground_presentation_ = presentation;
    options_.foreground_presentation = presentation;
    if (backend_) {
      backend_->ApplyForegroundPresentation(presentation);
    }
    for (auto& [id, provider] : custom_providers_) {
      if (provider) {
        provider->ApplyForegroundPresentation(presentation);
      }
    }
    return PushResult<void>::Success();
  }

  ForegroundPresentation GetForegroundPresentation() const {
    RequireThread();
    return foreground_presentation_;
  }

  PushResult<void> RegisterCustomProvider(std::shared_ptr<PushProvider> provider) {
    RequireThread();
    if (!provider) {
      return PushResult<void>::Failure(MakeError(PushErrorCode::InvalidArgument, "Custom PushProvider must not be null."));
    }
    const auto info = provider->Describe();
    if (!IsValidProviderId(info.id) || !IsValidUtf8WithoutNull(info.display_name)) {
      return PushResult<void>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "Custom PushProvider returned an invalid id or display_name."));
    }
    if (custom_providers_.contains(info.id)) {
      return PushResult<void>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "A custom PushProvider with this id is already registered.", info.id));
    }
    provider->ApplyForegroundPresentation(foreground_presentation_);
    provider->Attach(PushProviderHost(provider_host_));
    custom_providers_.emplace(info.id, std::move(provider));
    return PushResult<void>::Success();
  }

  std::optional<PushNotificationOpen> TakeInitialNotificationOpen() {
    RequireThread();
    if (initial_open_consumed_) {
      return std::nullopt;
    }
    for (auto it = pending_opens_.begin(); it != pending_opens_.end(); ++it) {
      if (it->is_cold_start) {
        PushNotificationOpen result = std::move(*it);
        pending_opens_.erase(it);
        initial_open_consumed_ = true;
        return result;
      }
    }
    return std::nullopt;
  }

  PushResult<Subscription> SubscribeToken(TokenCallback callback) {
    RequireThread();
    if (!callback) {
      return PushResult<Subscription>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "TokenCallback must not be empty."));
    }
    const auto id = next_subscription_id_++;
    token_subscribers_.emplace(id, std::make_shared<TokenCallback>(std::move(callback)));
    return PushResult<Subscription>::Success(Subscription(weak_from_this(), id));
  }

  PushResult<Subscription> SubscribeMessage(MessageCallback callback) {
    RequireThread();
    if (!callback) {
      return PushResult<Subscription>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "MessageCallback must not be empty."));
    }
    const auto id = next_subscription_id_++;
    message_subscribers_.emplace(id, std::make_shared<MessageCallback>(std::move(callback)));
    return PushResult<Subscription>::Success(Subscription(weak_from_this(), id));
  }

  PushResult<Subscription> SubscribeOpen(NotificationOpenCallback callback, OpenSubscriptionOptions options) {
    RequireThread();
    if (!callback) {
      return PushResult<Subscription>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "NotificationOpenCallback must not be empty."));
    }
    const auto id = next_subscription_id_++;
    open_subscribers_.emplace(id, std::make_shared<NotificationOpenCallback>(std::move(callback)));
    if (options.deliver_pending && !pending_opens_.empty()) {
      auto buffered = std::move(pending_opens_);
      pending_opens_.clear();
      for (const auto& item : buffered) {
        if (item.is_cold_start) {
          initial_open_consumed_ = true;
        }
      }
      tasks_.Post([weak = weak_from_this(), id, buffered = std::move(buffered)]() mutable {
        auto self = weak.lock();
        if (!self) {
          return;
        }
        for (const auto& open : buffered) {
          const auto found = self->open_subscribers_.find(id);
          if (found == self->open_subscribers_.end()) {
            break;
          }
          auto subscriber = found->second;
          (*subscriber)(open);
        }
      });
    }
    return PushResult<Subscription>::Success(Subscription(weak_from_this(), id));
  }

  CancelOperation StartQueryCapabilities(std::function<void(PushResult<PushCapabilities>)> completion) {
    RequireThread();
    EnsureBackend();
    if (!backend_) {
      completion(PushResult<PushCapabilities>::Success(MergeCapabilities(PushCapabilities{})));
      return {};
    }

    const auto req_id = next_operation_id_++;
    auto settled = std::make_shared<std::atomic<bool>>(false);
    auto weak = weak_from_this();

    auto finish = [weak, req_id, settled, completion = std::move(completion)](
                      PushResult<PushCapabilities> platform_result) mutable {
      if (settled->exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      auto self = weak.lock();
      if (!self) {
        completion(PushResult<PushCapabilities>::Failure(MakeError(PushErrorCode::Closed)));
        return;
      }
      self->tasks_.Post([weak, req_id, platform_result = std::move(platform_result),
                         completion = std::move(completion)]() mutable {
        auto current = weak.lock();
        if (!current) {
          completion(PushResult<PushCapabilities>::Failure(MakeError(PushErrorCode::Closed)));
          return;
        }
        current->in_flight_operations_.erase(req_id);
        if (!platform_result.Succeeded()) {
          if (!current->custom_providers_.empty()) {
            completion(PushResult<PushCapabilities>::Success(current->MergeCapabilities(PushCapabilities{})));
          } else {
            completion(std::move(platform_result));
          }
          return;
        }
        completion(PushResult<PushCapabilities>::Success(current->MergeCapabilities(platform_result.Value())));
      });
    };

    auto cancel = backend_->QueryCapabilities(options_, std::move(finish));
    if (!settled->load(std::memory_order_acquire)) {
      in_flight_operations_[req_id] = std::move(cancel);
    }
    return [weak, req_id, settled] {
      if (settled->exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      if (auto self = weak.lock()) {
        self->CancelOperationById(req_id);
      }
    };
  }

  CancelOperation StartRegister(RegisterOptions options, std::function<void(PushResult<PushToken>)> completion) {
    RequireThread();
    if (options.timeout.count() <= 0) {
      completion(PushResult<PushToken>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "RegisterOptions::timeout must be positive.")));
      return {};
    }
    if (options.preferred_provider_id.has_value() && !IsValidProviderId(*options.preferred_provider_id)) {
      completion(PushResult<PushToken>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "RegisterOptions::preferred_provider_id is invalid.")));
      return {};
    }
    if (options.web_vapid_public_key.has_value() && !IsValidUtf8WithoutNull(*options.web_vapid_public_key)) {
      completion(PushResult<PushToken>::Failure(
          MakeError(PushErrorCode::InvalidArgument, "RegisterOptions::web_vapid_public_key is invalid.")));
      return {};
    }
    if (registration_busy_) {
      completion(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Busy)));
      return {};
    }
    EnsureBackend();

    const std::optional<std::string> preferred =
        options.preferred_provider_id.has_value() ? options.preferred_provider_id : options_.preferred_provider_id;
    if (preferred.has_value()) {
      options.preferred_provider_id = preferred;
    }

    registration_busy_ = true;
    const auto req_id = next_operation_id_++;

    struct PendingRegister {
      std::atomic<bool> settled{false};
      TaskHandle timeout_timer;
    };
    auto slot = std::make_shared<PendingRegister>();
    auto weak = weak_from_this();

    auto complete_once = [weak, req_id, slot, completion = std::move(completion)](PushResult<PushToken> result) mutable {
      if (slot->settled.exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      auto deliver = [weak, req_id, slot, result = std::move(result), completion = std::move(completion)]() mutable {
        slot->timeout_timer.Cancel();
        auto self = weak.lock();
        if (!self) {
          completion(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
          return;
        }
        self->registration_busy_ = false;
        self->in_flight_operations_.erase(req_id);
        if (result.Succeeded()) {
          auto token = std::move(result).Value();
          if (!IsValidProviderId(token.provider_id) || token.token.empty() || !IsValidUtf8WithoutNull(token.token)) {
            completion(PushResult<PushToken>::Failure(
                MakeError(PushErrorCode::ProviderFailure, "Push provider returned an invalid token payload.")));
            return;
          }
          if (token.obtained_at == std::chrono::system_clock::time_point{}) {
            token.obtained_at = std::chrono::system_clock::now();
          }
          self->current_token_ = token;
          self->active_registered_provider_id_ = token.provider_id;
          completion(PushResult<PushToken>::Success(std::move(token)));
          return;
        }
        completion(std::move(result));
      };

      if (auto self = weak.lock()) {
        if (std::this_thread::get_id() == self->thread_) {
          deliver();
        } else {
          self->tasks_.Post(std::move(deliver));
        }
      } else {
        completion(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
      }
    };

    slot->timeout_timer =
        tasks_.Launch([weak, req_id, slot, timeout = options.timeout, complete_once]() mutable -> Task<void> {
          co_await Delay(timeout);
          if (slot->settled.load(std::memory_order_acquire)) {
            co_return;
          }
          if (auto self = weak.lock()) {
            self->CancelOperationById(req_id);
          }
          complete_once(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Timeout)));
        });

    auto dispatched = std::make_shared<bool>(false);

    auto dispatch_with_caps = [weak, req_id, slot, dispatched, options, preferred, complete_once](
                                  PushResult<PushCapabilities> caps_result) mutable {
      *dispatched = true;
      if (slot->settled.load(std::memory_order_acquire)) {
        return;
      }
      auto self = weak.lock();
      if (!self) {
        complete_once(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
        return;
      }

      const PushCapabilities platform_caps =
          caps_result.Succeeded() ? caps_result.Value() : PushCapabilities{};

      std::shared_ptr<PushProvider> chosen_custom;
      bool use_platform = false;
      std::string chosen_provider_id;

      if (preferred.has_value()) {
        if (auto it = self->custom_providers_.find(*preferred); it != self->custom_providers_.end()) {
          const auto info = it->second->Describe();
          if (!info.available) {
            complete_once(PushResult<PushToken>::Failure(
                MakeError(PushErrorCode::ServiceUnavailable, "Requested custom push provider is unavailable.", info.id)));
            return;
          }
          chosen_custom = it->second;
          chosen_provider_id = info.id;
        } else {
          const auto platform_it = std::find_if(
              platform_caps.providers.begin(), platform_caps.providers.end(),
              [&](const PushProviderInfo& entry) { return entry.id == *preferred; });
          if (platform_it == platform_caps.providers.end()) {
            complete_once(PushResult<PushToken>::Failure(
                MakeError(PushErrorCode::ProviderNotFound, "Requested push provider is not registered.", *preferred)));
            return;
          }
          use_platform = true;
          chosen_provider_id = *preferred;
        }
      } else {
        const auto merged = self->MergeCapabilities(platform_caps);
        if (!merged.active_provider_id.has_value()) {
          complete_once(
              PushResult<PushToken>::Failure(MakeError(AvailabilityToErrorCode(merged.availability))));
          return;
        }
        chosen_provider_id = *merged.active_provider_id;
        if (auto it = self->custom_providers_.find(chosen_provider_id); it != self->custom_providers_.end()) {
          chosen_custom = it->second;
        } else {
          use_platform = true;
        }
      }

      try {
        CancelOperation cancel;
        if (chosen_custom) {
          cancel = chosen_custom->Register(options, complete_once);
        } else if (use_platform && self->backend_) {
          RegisterOptions resolved = options;
          resolved.preferred_provider_id = chosen_provider_id;
          cancel = self->backend_->Register(resolved, self->options_, complete_once);
        } else {
          complete_once(PushResult<PushToken>::Failure(MakeError(PushErrorCode::UnsupportedPlatform)));
          return;
        }
        if (!slot->settled.load(std::memory_order_acquire)) {
          self->in_flight_operations_[req_id] = std::move(cancel);
        }
      } catch (const std::exception& failure) {
        complete_once(PushResult<PushToken>::Failure(
            MakeError(PushErrorCode::ProviderFailure, failure.what(), chosen_provider_id)));
      }
    };

    if (backend_) {
      auto cap_cancel = backend_->QueryCapabilities(
          options_, [weak, slot, dispatch_with_caps = std::move(dispatch_with_caps)](
                        PushResult<PushCapabilities> caps_result) mutable {
            if (slot->settled.load(std::memory_order_acquire)) {
              return;
            }
            if (auto self = weak.lock()) {
              if (std::this_thread::get_id() == self->thread_) {
                dispatch_with_caps(std::move(caps_result));
              } else {
                self->tasks_.Post([dispatch_with_caps = std::move(dispatch_with_caps),
                                   caps_result = std::move(caps_result)]() mutable {
                  dispatch_with_caps(std::move(caps_result));
                });
              }
            }
          });
      if (!*dispatched && !slot->settled.load(std::memory_order_acquire)) {
        in_flight_operations_[req_id] = std::move(cap_cancel);
      }
    } else {
      dispatch_with_caps(PushResult<PushCapabilities>::Success(PushCapabilities{}));
    }

    return [weak, req_id, slot] {
      if (slot->settled.exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      if (auto self = weak.lock()) {
        auto cancel_on_app = [weak, req_id, slot] {
          slot->timeout_timer.Cancel();
          if (auto current = weak.lock()) {
            current->registration_busy_ = false;
            current->CancelOperationById(req_id);
          }
        };
        if (std::this_thread::get_id() == self->thread_) {
          cancel_on_app();
        } else {
          self->tasks_.Post(std::move(cancel_on_app));
        }
      }
    };
  }

  CancelOperation StartUnregister(std::function<void(PushResult<void>)> completion) {
    RequireThread();
    if (registration_busy_) {
      completion(PushResult<void>::Failure(MakeError(PushErrorCode::Busy)));
      return {};
    }
    EnsureBackend();

    std::optional<std::string> target_id = active_registered_provider_id_;
    if (!target_id.has_value() && current_token_.has_value()) {
      target_id = current_token_->provider_id;
    }

    std::shared_ptr<PushProvider> target_custom;
    if (target_id.has_value()) {
      if (auto it = custom_providers_.find(*target_id); it != custom_providers_.end()) {
        target_custom = it->second;
      }
    }

    registration_busy_ = true;
    const auto req_id = next_operation_id_++;
    auto settled = std::make_shared<std::atomic<bool>>(false);
    auto weak = weak_from_this();

    auto complete_once = [weak, req_id, settled, completion = std::move(completion)](PushResult<void> result) mutable {
      if (settled->exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      auto deliver = [weak, req_id, result = std::move(result), completion = std::move(completion)]() mutable {
        auto self = weak.lock();
        if (!self) {
          completion(PushResult<void>::Failure(MakeError(PushErrorCode::Closed)));
          return;
        }
        self->registration_busy_ = false;
        self->in_flight_operations_.erase(req_id);
        if (result.Succeeded()) {
          self->current_token_.reset();
          self->active_registered_provider_id_.reset();
        }
        completion(std::move(result));
      };
      if (auto self = weak.lock()) {
        if (std::this_thread::get_id() == self->thread_) {
          deliver();
        } else {
          self->tasks_.Post(std::move(deliver));
        }
      } else {
        completion(PushResult<void>::Failure(MakeError(PushErrorCode::Closed)));
      }
    };

    try {
      CancelOperation cancel;
      if (target_custom) {
        cancel = target_custom->Unregister(complete_once);
      } else if (backend_) {
        cancel = backend_->Unregister(target_id, complete_once);
      } else {
        complete_once(PushResult<void>::Failure(MakeError(PushErrorCode::UnsupportedPlatform)));
        return {};
      }
      if (!settled->load(std::memory_order_acquire)) {
        in_flight_operations_[req_id] = std::move(cancel);
      }
    } catch (const std::exception& failure) {
      complete_once(PushResult<void>::Failure(MakeError(PushErrorCode::ProviderFailure, failure.what(), target_id)));
      return {};
    }

    return [weak, req_id, settled] {
      if (settled->exchange(true, std::memory_order_acq_rel)) {
        return;
      }
      if (auto self = weak.lock()) {
        auto cancel_on_app = [weak, req_id] {
          if (auto current = weak.lock()) {
            current->registration_busy_ = false;
            current->CancelOperationById(req_id);
          }
        };
        if (std::this_thread::get_id() == self->thread_) {
          cancel_on_app();
        } else {
          self->tasks_.Post(std::move(cancel_on_app));
        }
      }
    };
  }

  void EnqueueTokenRefreshed(PushToken token) {
    if (!IsValidProviderId(token.provider_id) || token.token.empty() || !IsValidUtf8WithoutNull(token.token)) {
      return;
    }
    if (token.obtained_at == std::chrono::system_clock::time_point{}) {
      token.obtained_at = std::chrono::system_clock::now();
    }
    tasks_.Post([weak = weak_from_this(), token = std::move(token)]() mutable {
      auto self = weak.lock();
      if (!self) {
        return;
      }
      self->current_token_ = token;
      self->active_registered_provider_id_ = token.provider_id;
      std::vector<std::pair<std::uint64_t, std::shared_ptr<TokenCallback>>> snapshot;
      snapshot.reserve(self->token_subscribers_.size());
      for (const auto& [id, cb] : self->token_subscribers_) {
        snapshot.emplace_back(id, cb);
      }
      for (const auto& [id, cb] : snapshot) {
        if (!self->token_subscribers_.contains(id)) {
          continue;
        }
        (*cb)(token);
      }
    });
  }

  void EnqueueMessageReceived(PushMessage message, BackgroundFetchCallback completion) {
    if (message.received_at == std::chrono::system_clock::time_point{}) {
      message.received_at = std::chrono::system_clock::now();
    }
    auto completion_holder = std::make_shared<BackgroundFetchCallback>(std::move(completion));
    tasks_.Post([weak = weak_from_this(), message = std::move(message), completion_holder]() mutable {
      auto self = weak.lock();
      if (!self) {
        if (*completion_holder) {
          (*completion_holder)(BackgroundFetchOutcome::NoData);
        }
        return;
      }
      std::vector<std::pair<std::uint64_t, std::shared_ptr<MessageCallback>>> snapshot;
      snapshot.reserve(self->message_subscribers_.size());
      for (const auto& [id, cb] : self->message_subscribers_) {
        snapshot.emplace_back(id, cb);
      }
      if (snapshot.empty()) {
        if (*completion_holder) {
          (*completion_holder)(BackgroundFetchOutcome::NoData);
        }
        return;
      }
      std::shared_ptr<CompletionBarrier> barrier;
      if (*completion_holder) {
        barrier = std::make_shared<CompletionBarrier>(snapshot.size(), std::move(*completion_holder));
      }
      for (const auto& [id, cb] : snapshot) {
        if (!self->message_subscribers_.contains(id)) {
          if (barrier) {
            barrier->CompleteOne(BackgroundFetchOutcome::NoData);
          }
          continue;
        }
        PushDeliveryCompletion handle(barrier ? std::make_shared<DeliveryCompletionImpl>(barrier) : nullptr);
        (*cb)(message, std::move(handle));
      }
    });
  }

  void EnqueueNotificationOpened(PushNotificationOpen open) {
    if (open.opened_at == std::chrono::system_clock::time_point{}) {
      open.opened_at = std::chrono::system_clock::now();
    }
    tasks_.Post([weak = weak_from_this(), open = std::move(open)]() mutable {
      auto self = weak.lock();
      if (!self) {
        return;
      }
      if (self->open_subscribers_.empty()) {
        if (self->pending_opens_.size() >= max_buffered_opens) {
          self->pending_opens_.pop_front();
        }
        self->pending_opens_.push_back(std::move(open));
        return;
      }
      if (open.is_cold_start) {
        self->initial_open_consumed_ = true;
      }
      std::vector<std::pair<std::uint64_t, std::shared_ptr<NotificationOpenCallback>>> snapshot;
      snapshot.reserve(self->open_subscribers_.size());
      for (const auto& [id, cb] : self->open_subscribers_) {
        snapshot.emplace_back(id, cb);
      }
      for (const auto& [id, cb] : snapshot) {
        if (!self->open_subscribers_.contains(id)) {
          continue;
        }
        (*cb)(open);
      }
    });
  }

private:
  void EnsureBackend() {
    if (backend_) {
      return;
    }
    backend_ = OpenPlatformModule<std::shared_ptr<PlatformBackend>>(platform_module);
    if (!backend_) {
      return;
    }
    BackendCallbacks callbacks{
        .on_token_refreshed =
            [weak = weak_from_this()](PushToken token) {
              if (auto self = weak.lock()) {
                self->EnqueueTokenRefreshed(std::move(token));
              }
            },
        .on_message_received =
            [weak = weak_from_this()](PushMessage message, BackgroundFetchCallback completion) {
              if (auto self = weak.lock()) {
                self->EnqueueMessageReceived(std::move(message), std::move(completion));
              } else if (completion) {
                completion(BackgroundFetchOutcome::NoData);
              }
            },
        .on_notification_opened =
            [weak = weak_from_this()](PushNotificationOpen open) {
              if (auto self = weak.lock()) {
                self->EnqueueNotificationOpened(std::move(open));
              }
            },
    };
    backend_->Attach(std::move(callbacks), options_);
    backend_->ApplyForegroundPresentation(foreground_presentation_);
  }

  void CancelOperationById(std::uint64_t req_id) {
    auto entry = in_flight_operations_.extract(req_id);
    if (!entry.empty() && entry.mapped()) {
      entry.mapped()();
    }
  }

  PushCapabilities MergeCapabilities(PushCapabilities platform_caps) const {
    PushCapabilities merged = std::move(platform_caps);
    for (const auto& [id, provider] : custom_providers_) {
      if (!provider) {
        continue;
      }
      auto info = provider->Describe();
      const auto existing = std::find_if(
          merged.providers.begin(), merged.providers.end(),
          [&](const PushProviderInfo& entry) { return entry.id == info.id; });
      if (existing != merged.providers.end()) {
        *existing = std::move(info);
      } else {
        merged.providers.push_back(std::move(info));
      }
    }

    std::stable_sort(
        merged.providers.begin(), merged.providers.end(),
        [](const PushProviderInfo& left, const PushProviderInfo& right) {
          if (left.priority != right.priority) {
            return left.priority > right.priority;
          }
          return left.id < right.id;
        });

    const PushProviderInfo* active = nullptr;
    if (options_.preferred_provider_id.has_value()) {
      for (const auto& info : merged.providers) {
        if (info.id == *options_.preferred_provider_id && info.available) {
          active = &info;
          break;
        }
      }
    }
    if (!active) {
      for (const auto& info : merged.providers) {
        if (info.available) {
          active = &info;
          break;
        }
      }
    }

    if (active) {
      merged.availability = PushAvailability::Available;
      merged.active_provider_id = active->id;
      merged.supports_silent_push = active->supports_silent_push;
      merged.supports_unregister = active->supports_unregister;
    } else {
      merged.active_provider_id.reset();
      if (merged.availability == PushAvailability::Available) {
        merged.availability =
            merged.providers.empty() ? PushAvailability::UnsupportedPlatform : PushAvailability::NoProviderAvailable;
      }
    }
    return merged;
  }

  TaskScope tasks_;
  std::thread::id thread_;
  InstallOptions options_;
  ForegroundPresentation foreground_presentation_{};
  std::shared_ptr<ProviderHostImpl> provider_host_;
  std::shared_ptr<PlatformBackend> backend_;
  std::map<std::string, std::shared_ptr<PushProvider>> custom_providers_;
  std::optional<PushToken> current_token_;
  std::optional<std::string> active_registered_provider_id_;
  std::deque<PushNotificationOpen> pending_opens_;
  bool initial_open_consumed_ = false;
  bool registration_busy_ = false;
  std::map<std::uint64_t, std::shared_ptr<TokenCallback>> token_subscribers_;
  std::map<std::uint64_t, std::shared_ptr<MessageCallback>> message_subscribers_;
  std::map<std::uint64_t, std::shared_ptr<NotificationOpenCallback>> open_subscribers_;
  std::map<std::uint64_t, CancelOperation> in_flight_operations_;
  std::uint64_t next_subscription_id_ = 1;
  std::uint64_t next_operation_id_ = 1;
};

namespace {

Task<PushResult<PushCapabilities>> RunQueryCapabilities(std::weak_ptr<Service> weak) {
  co_return co_await AwaitCallback<PushResult<PushCapabilities>>(
      [weak](auto completion) -> CancelOperation {
        if (auto service = weak.lock()) {
          return service->StartQueryCapabilities([completion](auto result) { completion.Complete(std::move(result)); });
        }
        completion.Complete(PushResult<PushCapabilities>::Failure(MakeError(PushErrorCode::Closed)));
        return {};
      });
}

Task<PushResult<PushToken>> RunRegister(std::weak_ptr<Service> weak, RegisterOptions options) {
  co_return co_await AwaitCallback<PushResult<PushToken>>(
      [weak, options = std::move(options)](auto completion) -> CancelOperation {
        if (auto service = weak.lock()) {
          return service->StartRegister(options, [completion](auto result) { completion.Complete(std::move(result)); });
        }
        completion.Complete(PushResult<PushToken>::Failure(MakeError(PushErrorCode::Closed)));
        return {};
      });
}

Task<PushResult<void>> RunUnregister(std::weak_ptr<Service> weak) {
  co_return co_await AwaitCallback<PushResult<void>>(
      [weak](auto completion) -> CancelOperation {
        if (auto service = weak.lock()) {
          return service->StartUnregister([completion](auto result) { completion.Complete(std::move(result)); });
        }
        completion.Complete(PushResult<void>::Failure(MakeError(PushErrorCode::Closed)));
        return {};
      });
}

} // namespace

void InstallService(ApplicationContext& context, InstallOptions options, PlatformFactory factory) {
  ValidateInstallOptions(options);
  PreparePlatformHooks(options);
  context.RegisterPlatformModule<std::shared_ptr<PlatformBackend>>(platform_module, std::move(factory));
  auto service = std::make_shared<Service>(UseApplicationTaskScope(), std::move(options));
  service->Initialize();
  context.Provide(service);
  context.Provide(Service::MakeFacade(service));
}

} // namespace huxerui::push::detail

namespace huxerui::push {

PushDeliveryCompletion::PushDeliveryCompletion(std::shared_ptr<detail::DeliveryCompletionImpl> impl) noexcept
    : impl_(std::move(impl)) {}

PushDeliveryCompletion::~PushDeliveryCompletion() {
  Finish(BackgroundFetchOutcome::NoData);
}

PushDeliveryCompletion::PushDeliveryCompletion(PushDeliveryCompletion&& other) noexcept
    : impl_(std::move(other.impl_)) {}

PushDeliveryCompletion& PushDeliveryCompletion::operator=(PushDeliveryCompletion&& other) noexcept {
  if (this != &other) {
    Finish(BackgroundFetchOutcome::NoData);
    impl_ = std::move(other.impl_);
  }
  return *this;
}

bool PushDeliveryCompletion::IsPending() const noexcept {
  return impl_ && impl_->IsPending();
}

void PushDeliveryCompletion::Finish(BackgroundFetchOutcome outcome) noexcept {
  if (impl_) {
    impl_->Finish(outcome);
    impl_.reset();
  }
}

PushProviderHost::PushProviderHost(std::weak_ptr<detail::ProviderHostImpl> impl) noexcept : impl_(std::move(impl)) {}

bool PushProviderHost::IsAttached() const noexcept {
  const auto host = impl_.lock();
  return host && host->IsAttached();
}

void PushProviderHost::NotifyTokenRefreshed(PushToken token) const {
  const auto host = impl_.lock();
  if (!host) {
    return;
  }
  if (auto service = host->LockService()) {
    service->EnqueueTokenRefreshed(std::move(token));
  }
}

void PushProviderHost::NotifyMessageReceived(PushMessage message, BackgroundFetchCallback completion) const {
  const auto host = impl_.lock();
  if (!host) {
    if (completion) {
      completion(BackgroundFetchOutcome::NoData);
    }
    return;
  }
  if (auto service = host->LockService()) {
    service->EnqueueMessageReceived(std::move(message), std::move(completion));
  } else if (completion) {
    completion(BackgroundFetchOutcome::NoData);
  }
}

void PushProviderHost::NotifyNotificationOpened(PushNotificationOpen open) const {
  const auto host = impl_.lock();
  if (!host) {
    return;
  }
  if (auto service = host->LockService()) {
    service->EnqueueNotificationOpened(std::move(open));
  }
}

Subscription::Subscription(std::weak_ptr<detail::Service> service, std::uint64_t id) noexcept
    : service_(std::move(service)), id_(id) {}

Subscription::~Subscription() {
  Stop();
}

Subscription::Subscription(Subscription&& other) noexcept
    : service_(std::move(other.service_)), id_(std::exchange(other.id_, 0)) {}

Subscription& Subscription::operator=(Subscription&& other) noexcept {
  if (this != &other) {
    Stop();
    service_ = std::move(other.service_);
    id_ = std::exchange(other.id_, 0);
  }
  return *this;
}

void Subscription::Stop() noexcept {
  const auto id = std::exchange(id_, 0);
  if (id != 0) {
    if (auto service = service_.lock()) {
      service->RemoveSubscription(id);
    }
    service_.reset();
  }
}

bool Subscription::IsActive() const noexcept {
  if (id_ == 0) {
    return false;
  }
  const auto service = service_.lock();
  return service && service->HasSubscription(id_);
}

Task<PushResult<PushCapabilities>> PushService::QueryCapabilitiesAsync() const {
  return detail::RunQueryCapabilities(service_);
}

Task<PushResult<PushToken>> PushService::RegisterAsync(RegisterOptions options) const {
  return detail::RunRegister(service_, std::move(options));
}

Task<PushResult<void>> PushService::UnregisterAsync() const {
  return detail::RunUnregister(service_);
}

std::optional<PushToken> PushService::CurrentToken() const {
  if (auto service = service_.lock()) {
    return service->CurrentToken();
  }
  return std::nullopt;
}

PushResult<void> PushService::SetForegroundPresentation(ForegroundPresentation presentation) const {
  if (auto service = service_.lock()) {
    return service->SetForegroundPresentation(presentation);
  }
  return PushResult<void>::Failure(detail::MakeError(PushErrorCode::Closed));
}

ForegroundPresentation PushService::GetForegroundPresentation() const {
  if (auto service = service_.lock()) {
    return service->GetForegroundPresentation();
  }
  return {};
}

PushResult<void> PushService::RegisterProvider(std::shared_ptr<PushProvider> provider) const {
  if (auto service = service_.lock()) {
    return service->RegisterCustomProvider(std::move(provider));
  }
  return PushResult<void>::Failure(detail::MakeError(PushErrorCode::Closed));
}

std::optional<PushNotificationOpen> PushService::TakeInitialNotificationOpen() const {
  if (auto service = service_.lock()) {
    return service->TakeInitialNotificationOpen();
  }
  return std::nullopt;
}

PushResult<Subscription> PushService::OnTokenRefreshed(TokenCallback callback) const {
  if (auto service = service_.lock()) {
    return service->SubscribeToken(std::move(callback));
  }
  return PushResult<Subscription>::Failure(detail::MakeError(PushErrorCode::Closed));
}

PushResult<Subscription> PushService::OnMessageReceived(MessageCallback callback) const {
  if (auto service = service_.lock()) {
    return service->SubscribeMessage(std::move(callback));
  }
  return PushResult<Subscription>::Failure(detail::MakeError(PushErrorCode::Closed));
}

PushResult<Subscription> PushService::OnNotificationOpened(
    NotificationOpenCallback callback, OpenSubscriptionOptions options) const {
  if (auto service = service_.lock()) {
    return service->SubscribeOpen(std::move(callback), options);
  }
  return PushResult<Subscription>::Failure(detail::MakeError(PushErrorCode::Closed));
}

void Install(ApplicationContext& context) {
  InstallWithOptions(context, InstallOptions{});
}

void InstallWithOptions(ApplicationContext& context, InstallOptions options) {
  detail::InstallService(context, std::move(options), detail::CreatePlatformBackend);
}

ApplicationHook MakeInstallHook(InstallOptions options) {
  return [options = std::move(options)](ApplicationContext& context) {
    InstallWithOptions(context, options);
  };
}

PushService UsePush() {
  return *UseService<PushService>();
}

} // namespace huxerui::push
