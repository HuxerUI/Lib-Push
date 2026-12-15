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
  return Text("push_windows_tests");
}

class DesktopGatewayProvider final : public PushProvider {
public:
  PushProviderInfo Describe() const override {
    return {
        .id = "desktop_gateway",
        .display_name = "Desktop Gateway",
        .priority = 80,
        .available = true,
        .supports_silent_push = true,
        .supports_unregister = true,
    };
  }

  CancelOperation Register(
      const RegisterOptions&, std::function<void(PushResult<PushToken>)> completion) override {
    completion(PushResult<PushToken>::Success(PushToken{
        .provider_id = "desktop_gateway",
        .token = "win_gateway_tok",
    }));
    return {};
  }

  CancelOperation Unregister(std::function<void(PushResult<void>)> completion) override {
    completion(PushResult<void>::Success());
    return {};
  }
};

void TestDefaultWindowsUnsupported() {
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
    Check(res.Succeeded(), "Windows QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();

  Check(caps.has_value(), "Capabilities must resolve.");
  Check(caps->availability == PushAvailability::UnsupportedPlatform,
        "Default Windows backend must report UnsupportedPlatform.");
  Check(!caps->active_provider_id.has_value(), "Default Windows backend must not report an active provider.");

  std::optional<PushErrorCode> reg_err;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync();
    Check(!res.Succeeded(), "RegisterAsync without a custom provider on Windows must fail.");
    reg_err = res.Error().code;
  });
  runtime.Pump();
  Check(reg_err == PushErrorCode::UnsupportedPlatform, "Windows RegisterAsync must report UnsupportedPlatform.");
}

void TestWindowsWithCustomProvider() {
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

  Check(push->RegisterProvider(std::make_shared<DesktopGatewayProvider>()).Succeeded(),
        "Dynamic custom provider registration must succeed on Windows.");

  std::optional<PushToken> token;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync();
    Check(res.Succeeded(), "RegisterAsync with custom provider on Windows must succeed.");
    token = std::move(res).Value();
  });
  runtime.Pump();

  Check(token.has_value() && token->provider_id == "desktop_gateway" && token->token == "win_gateway_tok",
        "Custom provider token must be returned on Windows.");
}

} // namespace

int main() {
  try {
    TestDefaultWindowsUnsupported();
    TestWindowsWithCustomProvider();
    std::cout << "push_windows_tests passed.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "push_windows_tests failed: " << error.what() << "\n";
    return 1;
  }
}
