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
  return Text("push_android_tests");
}

class MockOemCppProvider final : public PushProvider {
public:
  PushProviderInfo Describe() const override {
    return {
        .id = std::string(providers::kHms),
        .display_name = "Huawei HMS Push",
        .priority = 100,
        .available = true,
        .supports_silent_push = true,
        .supports_unregister = true,
    };
  }

  CancelOperation Register(
      const RegisterOptions&, std::function<void(PushResult<PushToken>)> completion) override {
    completion(PushResult<PushToken>::Success(PushToken{
        .provider_id = std::string(providers::kHms),
        .token = "hms_android_tok",
    }));
    return {};
  }

  CancelOperation Unregister(std::function<void(PushResult<void>)> completion) override {
    completion(PushResult<void>::Success());
    return {};
  }
};

void TestAndroidCppSurfaceWithCustomProvider() {
  std::optional<PushService> push;
  std::shared_ptr<PushService> service_ptr;
  std::optional<TaskScope> tasks;

  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              MakeInstallHook({.custom_providers = {std::make_shared<MockOemCppProvider>()}}),
              [&](ApplicationContext&) {
                push = UsePush();
                service_ptr = UseService<PushService>();
                tasks = UseApplicationTaskScope();
              },
          },
      },
  };

  TestRuntime runtime(app);
  runtime.Pump();

  Check(push.has_value() && service_ptr != nullptr, "Android target must support UsePush and UseService<PushService>.");
  std::optional<PushToken> token;
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->RegisterAsync({.preferred_provider_id = std::string(providers::kHms)});
    Check(res.Succeeded(), "RegisterAsync must succeed with custom HMS provider.");
    token = std::move(res).Value();
  });
  runtime.Pump();
  Check(token.has_value() && token->provider_id == providers::kHms && token->token == "hms_android_tok",
        "Android custom provider token must match.");
}

} // namespace

int main() {
  try {
    TestAndroidCppSurfaceWithCustomProvider();
    std::cout << "push_android_tests passed.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "push_android_tests failed: " << error.what() << "\n";
    return 1;
  }
}
