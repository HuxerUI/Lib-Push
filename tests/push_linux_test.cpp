#include "push_test_runtime.h"

#include <huxerui/push.h>

#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace {

using namespace huxerui;
using namespace huxerui::push;
using huxerui::push::testing::Check;
using huxerui::push::testing::TestRuntime;

View DummyRoot() {
  return Text("push_linux_tests");
}

class UnifiedPushCustomProvider final : public PushProvider {
public:
  PushProviderInfo Describe() const override {
    return {
        .id = "unified_push",
        .display_name = "UnifiedPush",
        .priority = 90,
        .available = true,
        .supports_silent_push = true,
        .supports_unregister = true,
    };
  }

  CancelOperation Register(
      const RegisterOptions&, std::function<void(PushResult<PushToken>)> completion) override {
    completion(PushResult<PushToken>::Success(PushToken{
        .provider_id = "unified_push",
        .token = "https://ntfy.example/up_endpoint",
    }));
    return {};
  }

  CancelOperation Unregister(std::function<void(PushResult<void>)> completion) override {
    completion(PushResult<void>::Success());
    return {};
  }
};

void TestLinuxDefaultAndCustomProvider() {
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
    Check(res.Succeeded(), "Linux QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();
  Check(caps.has_value() && caps->availability == PushAvailability::UnsupportedPlatform,
        "Default Linux backend must report UnsupportedPlatform.");

  Check(push->RegisterProvider(std::make_shared<UnifiedPushCustomProvider>()).Succeeded(),
        "Custom UnifiedPush provider must register on Linux.");

  std::optional<PushToken> token;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync();
    Check(res.Succeeded(), "RegisterAsync with custom provider must succeed on Linux.");
    token = std::move(res).Value();
  });
  runtime.Pump();
  Check(token.has_value() && token->provider_id == "unified_push", "Linux custom provider must issue token.");
}

} // namespace

int main() {
  try {
    TestLinuxDefaultAndCustomProvider();
    std::cout << "push_linux_tests passed.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "push_linux_tests failed: " << error.what() << "\n";
    return 1;
  }
}
