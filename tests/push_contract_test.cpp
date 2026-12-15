#include "push_test_runtime.h"

#include <huxerui/push.h>

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace huxerui;
using namespace huxerui::push;
using huxerui::push::testing::Check;
using huxerui::push::testing::TestRuntime;

View DummyRoot() {
  return Text("push_contract_tests");
}

class FakePushProvider final : public PushProvider {
public:
  explicit FakePushProvider(PushProviderInfo info) : info_(std::move(info)) {}

  PushProviderInfo Describe() const override {
    return info_;
  }

  void Attach(PushProviderHost host) override {
    host_ = std::move(host);
    attached_count += 1;
  }

  void Detach() override {
    detached_count += 1;
  }

  CancelOperation Register(
      const RegisterOptions&, std::function<void(PushResult<PushToken>)> completion) override {
    register_calls += 1;
    if (defer_register) {
      pending_register = std::move(completion);
      return [this] { register_canceled += 1; };
    }
    if (next_register_error.has_value()) {
      completion(PushResult<PushToken>::Failure(*next_register_error));
      return {};
    }
    completion(PushResult<PushToken>::Success(PushToken{
        .provider_id = info_.id,
        .token = next_token,
        .environment = PushEnvironment::Production,
        .metadata = {{"channel", PlatformPayload(info_.id)}},
    }));
    return {};
  }

  CancelOperation Unregister(std::function<void(PushResult<void>)> completion) override {
    unregister_calls += 1;
    if (next_unregister_error.has_value()) {
      completion(PushResult<void>::Failure(*next_unregister_error));
      return {};
    }
    completion(PushResult<void>::Success());
    return {};
  }

  void ApplyForegroundPresentation(ForegroundPresentation presentation) override {
    last_presentation = presentation;
  }

  void EmitToken(std::string token_value) const {
    host_.NotifyTokenRefreshed(PushToken{
        .provider_id = info_.id,
        .token = std::move(token_value),
    });
  }

  void EmitMessage(PushMessage message, BackgroundFetchCallback done = {}) const {
    host_.NotifyMessageReceived(std::move(message), std::move(done));
  }

  void EmitOpen(PushNotificationOpen open) const {
    host_.NotifyNotificationOpened(std::move(open));
  }

  PushProviderInfo info_;
  PushProviderHost host_;
  std::string next_token = "tok_default";
  bool defer_register = false;
  std::function<void(PushResult<PushToken>)> pending_register;
  std::optional<PushError> next_register_error;
  std::optional<PushError> next_unregister_error;
  ForegroundPresentation last_presentation{};
  int attached_count = 0;
  int detached_count = 0;
  int register_calls = 0;
  int register_canceled = 0;
  int unregister_calls = 0;
};

void TestDualServiceAccessAndProviderPriority() {
  auto hms = std::make_shared<FakePushProvider>(PushProviderInfo{
      .id = "hms",
      .display_name = "Huawei HMS Push",
      .priority = 100,
      .available = true,
      .supports_silent_push = true,
      .supports_unregister = true,
  });
  hms->next_token = "hms_tok_001";

  auto fcm = std::make_shared<FakePushProvider>(PushProviderInfo{
      .id = "fcm",
      .display_name = "Firebase Cloud Messaging",
      .priority = 50,
      .available = true,
      .supports_silent_push = true,
      .supports_unregister = true,
  });
  fcm->next_token = "fcm_tok_002";

  std::optional<PushService> value_handle;
  std::shared_ptr<PushService> shared_handle;
  std::optional<TaskScope> tasks;

  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              MakeInstallHook({.custom_providers = {fcm, hms}}),
              [&](ApplicationContext&) {
                value_handle = UsePush();
                shared_handle = UseService<PushService>();
                tasks = UseApplicationTaskScope();
              },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  Check(value_handle.has_value() && shared_handle != nullptr, "Both UsePush() and UseService<PushService>() must work.");
  Check(hms->attached_count == 1 && fcm->attached_count == 1, "Custom providers must attach on install.");

  std::optional<PushCapabilities> caps;
  tasks->Launch([&, handle = *value_handle]() -> Task<void> {
    auto res = co_await handle.QueryCapabilitiesAsync();
    Check(res.Succeeded(), "QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();

  Check(caps.has_value(), "Capabilities snapshot must resolve.");
  Check(caps->availability == PushAvailability::Available, "Capabilities must report Available.");
  Check(caps->active_provider_id == std::optional<std::string>("hms"), "Highest-priority provider (hms) must be selected.");

  std::optional<PushToken> reg_token;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await shared_handle->RegisterAsync();
    Check(res.Succeeded(), "RegisterAsync via UseService<PushService>() must succeed.");
    reg_token = std::move(res).Value();
  });
  runtime.Pump();

  Check(reg_token.has_value() && reg_token->provider_id == "hms" && reg_token->token == "hms_tok_001",
        "Auto registration must use hms and return its token.");
  Check(value_handle->CurrentToken().has_value() && value_handle->CurrentToken()->token == "hms_tok_001",
        "CurrentToken() must reflect registered token across handles.");

  std::optional<PushToken> fcm_token;
  tasks->Launch([&, handle = *value_handle]() -> Task<void> {
    auto res = co_await handle.RegisterAsync({.preferred_provider_id = std::string("fcm")});
    Check(res.Succeeded(), "Explicit preferred_provider_id=fcm must succeed.");
    fcm_token = std::move(res).Value();
  });
  runtime.Pump();
  Check(fcm_token.has_value() && fcm_token->provider_id == "fcm" && fcm_token->token == "fcm_tok_002",
        "Explicit override must register with fcm.");

  std::optional<PushErrorCode> missing_err;
  tasks->Launch([&, handle = *value_handle]() -> Task<void> {
    auto res = co_await handle.RegisterAsync({.preferred_provider_id = std::string("unknown_vendor")});
    Check(!res.Succeeded(), "Unknown provider id must fail.");
    missing_err = res.Error().code;
  });
  runtime.Pump();
  Check(missing_err == PushErrorCode::ProviderNotFound, "Missing provider must report ProviderNotFound.");

  bool unreg_ok = false;
  tasks->Launch([&, handle = *value_handle]() -> Task<void> {
    auto res = co_await handle.UnregisterAsync();
    unreg_ok = res.Succeeded();
  });
  runtime.Pump();
  Check(unreg_ok && fcm->unregister_calls == 1, "UnregisterAsync must unregister the active provider (fcm).");
  Check(!value_handle->CurrentToken().has_value(), "UnregisterAsync must clear CurrentToken().");

  runtime.Shutdown();
  Check(hms->detached_count == 1 && fcm->detached_count == 1, "Providers must detach on Runtime shutdown.");
  Check(!value_handle->CurrentToken().has_value(), "CurrentToken() after shutdown must be empty.");
  Check(!shared_handle->SetForegroundPresentation({}).Succeeded() &&
            shared_handle->SetForegroundPresentation({}).Error().code == PushErrorCode::Closed,
        "Operations after Runtime shutdown must report Closed.");
}

void TestBusyTimeoutAndCancellation() {
  auto slow = std::make_shared<FakePushProvider>(PushProviderInfo{
      .id = "slow_vendor",
      .display_name = "Slow Vendor",
      .priority = 100,
      .available = true,
      .supports_silent_push = true,
      .supports_unregister = true,
  });
  slow->defer_register = true;

  std::optional<PushService> push;
  std::optional<TaskScope> tasks;

  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              MakeInstallHook({.custom_providers = {slow}}),
              [&](ApplicationContext&) {
                push = UsePush();
                tasks = UseApplicationTaskScope();
              },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  std::optional<PushErrorCode> first_err;
  std::optional<PushErrorCode> second_err;

  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync({.timeout = std::chrono::milliseconds(50)});
    Check(!res.Succeeded(), "Timed-out registration must fail.");
    first_err = res.Error().code;
  });
  runtime.Pump();

  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync();
    Check(!res.Succeeded(), "Overlapping registration must fail with Busy.");
    second_err = res.Error().code;
  });
  runtime.Pump();

  Check(second_err == PushErrorCode::Busy, "Concurrent RegisterAsync must fail with PushErrorCode::Busy.");

  runtime.FireDueTimers();
  Check(first_err == PushErrorCode::Timeout, "Expired registration must fail with PushErrorCode::Timeout.");
  Check(slow->register_canceled == 1, "Timeout must invoke provider cancellation closure.");

  auto cancelable = tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync({.timeout = std::chrono::seconds(10)});
    Check(res.Succeeded(), "Canceled task should not reach completion.");
  });
  runtime.Pump();
  cancelable.Cancel();
  runtime.Pump();
  Check(slow->register_canceled == 2, "Canceling TaskHandle must invoke provider cancellation closure.");
}

void TestTokenRefreshSilentCompletionAndColdStartOpen() {
  auto provider = std::make_shared<FakePushProvider>(PushProviderInfo{
      .id = "mipush",
      .display_name = "Xiaomi MiPush",
      .priority = 100,
      .available = true,
      .supports_silent_push = true,
      .supports_unregister = true,
  });

  std::optional<PushService> push;
  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              MakeInstallHook({.custom_providers = {provider}}),
              [&](ApplicationContext&) { push = UsePush(); },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  provider->EmitOpen(PushNotificationOpen{
      .provider_id = "mipush",
      .message_id = "cold-1",
      .action_id = "",
      .is_cold_start = true,
      .data = {{"route", PlatformPayload("/order/99")}},
  });
  runtime.Pump();

  auto initial = push->TakeInitialNotificationOpen();
  Check(initial.has_value() && initial->message_id == "cold-1" && initial->is_cold_start,
        "TakeInitialNotificationOpen must return buffered cold-start tap.");
  Check(!push->TakeInitialNotificationOpen().has_value(),
        "Second TakeInitialNotificationOpen call must return std::nullopt.");

  provider->EmitOpen(PushNotificationOpen{
      .provider_id = "mipush",
      .message_id = "queued-2",
      .is_cold_start = false,
      .data = {{"route", PlatformPayload("/chat/7")}},
  });
  runtime.Pump();

  std::vector<std::string> opened_ids;
  auto open_sub_res = push->OnNotificationOpened([&](const PushNotificationOpen& open) {
    opened_ids.push_back(open.message_id);
  });
  Check(open_sub_res.Succeeded(), "OnNotificationOpened must succeed.");
  auto open_sub = std::move(open_sub_res).Value();
  runtime.Pump();
  Check(opened_ids.size() == 1 && opened_ids[0] == "queued-2",
        "Buffered unconsumed open events must replay FIFO to the new subscriber.");

  std::vector<std::string> refreshed_tokens;
  auto token_sub_res = push->OnTokenRefreshed([&](const PushToken& token) {
    refreshed_tokens.push_back(token.token);
  });
  Check(token_sub_res.Succeeded(), "OnTokenRefreshed must succeed.");
  auto token_sub = std::move(token_sub_res).Value();

  provider->EmitToken("mi_tok_v1");
  runtime.Pump();
  Check(refreshed_tokens.size() == 1 && refreshed_tokens[0] == "mi_tok_v1", "Token refresh must be delivered.");
  Check(push->CurrentToken().has_value() && push->CurrentToken()->token == "mi_tok_v1",
        "Token refresh must update CurrentToken().");

  token_sub.Stop();
  Check(!token_sub.IsActive(), "Stopped subscription must report inactive.");
  provider->EmitToken("mi_tok_v2");
  runtime.Pump();
  Check(refreshed_tokens.size() == 1, "Stopped subscription must not receive later events.");

  std::optional<BackgroundFetchOutcome> final_outcome;
  PushDeliveryCompletion retained_completion;
  auto msg_sub1 = push->OnMessageReceived([&](const PushMessage& msg, PushDeliveryCompletion done) {
    Check(msg.is_silent && msg.message_id == "silent-1", "Subscriber 1 must receive silent push.");
    retained_completion = std::move(done);
  }).Value();
  auto msg_sub2 = push->OnMessageReceived([&](const PushMessage&, PushDeliveryCompletion done) {
    done.Finish(BackgroundFetchOutcome::NoData);
  }).Value();

  provider->EmitMessage(
      PushMessage{
          .provider_id = "mipush",
          .message_id = "silent-1",
          .delivery_context = PushDeliveryContext::BackgroundSilent,
          .is_silent = true,
          .data = {{"sync", PlatformPayload(true)}},
      },
      [&](BackgroundFetchOutcome outcome) { final_outcome = outcome; });
  runtime.Pump();

  Check(!final_outcome.has_value(), "Native completion must wait until all subscribers finish.");
  Check(retained_completion.IsPending(), "Retained completion must still be pending.");
  retained_completion.Finish(BackgroundFetchOutcome::NewData);
  Check(!retained_completion.IsPending(), "Finished completion must no longer be pending.");
  Check(final_outcome == BackgroundFetchOutcome::NewData,
        "Merged multi-subscriber outcome must prioritize NewData over NoData.");

  const ForegroundPresentation updated{.show_banner = false, .show_in_list = true, .play_sound = false, .update_badge = false};
  Check(push->SetForegroundPresentation(updated).Succeeded(), "SetForegroundPresentation must succeed.");
  Check(push->GetForegroundPresentation() == updated, "GetForegroundPresentation must reflect updated policy.");
  Check(provider->last_presentation == updated, "Foreground presentation updates must propagate to providers.");
}

void TestValidationAndThreadEnforcement() {
  std::optional<PushService> push;
  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              Install,
              [&](ApplicationContext&) { push = UsePush(); },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  Check(!push->OnTokenRefreshed({}).Succeeded() &&
            push->OnTokenRefreshed({}).Error().code == PushErrorCode::InvalidArgument,
        "Empty TokenCallback must fail with InvalidArgument.");
  Check(!push->OnMessageReceived({}).Succeeded() &&
            push->OnMessageReceived({}).Error().code == PushErrorCode::InvalidArgument,
        "Empty MessageCallback must fail with InvalidArgument.");
  Check(!push->OnNotificationOpened({}).Succeeded() &&
            push->OnNotificationOpened({}).Error().code == PushErrorCode::InvalidArgument,
        "Empty NotificationOpenCallback must fail with InvalidArgument.");
  Check(!push->RegisterProvider(nullptr).Succeeded() &&
            push->RegisterProvider(nullptr).Error().code == PushErrorCode::InvalidArgument,
        "Null custom provider must fail with InvalidArgument.");

  bool threw_off_thread = false;
  std::thread worker([&] {
    try {
      const auto token = push->CurrentToken();
      if (token.has_value()) {
        threw_off_thread = false;
      }
    } catch (const std::logic_error&) {
      threw_off_thread = true;
    }
  });
  worker.join();
  Check(threw_off_thread, "Calling PushService methods off the application thread must throw std::logic_error.");
}

} // namespace

int main() {
  try {
    TestDualServiceAccessAndProviderPriority();
    TestBusyTimeoutAndCancellation();
    TestTokenRefreshSilentCompletionAndColdStartOpen();
    TestValidationAndThreadEnforcement();
    std::cout << "push_contract_tests passed.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "push_contract_tests failed: " << error.what() << "\n";
    return 1;
  }
}
