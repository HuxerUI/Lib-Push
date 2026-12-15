#include "push_test_runtime.h"

#include <huxerui/push.h>

#include <emscripten.h>

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace huxerui;
using namespace huxerui::push;
using huxerui::push::testing::Check;
using huxerui::push::testing::TestRuntime;

View DummyRoot() {
  return Text("push_web_tests");
}

EM_JS(void, SetupMockBrowserEnv, (int secure, int has_sw, int perm_mode), {
  globalThis.isSecureContext = !!secure;
  globalThis.Notification = {
    permission: perm_mode === 2 ? "granted" : (perm_mode === 3 ? "denied" : "default"),
  };
  const setNavigator = (val) => {
    Object.defineProperty(globalThis, "navigator", { value: val, configurable: true, writable: true });
  };
  if (!has_sw) {
    setNavigator({});
    delete globalThis.PushManager;
    return;
  }
  globalThis.PushManager = function() {};
  let currentSub = null;
  const mockSub = {
    endpoint: "https://push.example.test/sub/abc",
    toJSON() {
      return {
        endpoint: "https://push.example.test/sub/abc",
        keys: { p256dh: "mock_p256dh_key", auth: "mock_auth_secret" },
      };
    },
    unsubscribe() {
      currentSub = null;
      return Promise.resolve(true);
    },
  };
  const mockRegistration = {
    pushManager: {
      getSubscription() {
        return Promise.resolve(currentSub);
      },
      subscribe() {
        currentSub = mockSub;
        return Promise.resolve(mockSub);
      },
    },
  };
  setNavigator({
    serviceWorker: {
      ready: Promise.resolve(mockRegistration),
      register() {
        return Promise.resolve(mockRegistration);
      },
      addEventListener() {},
      removeEventListener() {},
    },
  });
});

EM_JS(void, SimulateIncomingWebEvents, (), {
  if (Module.huxeruiPushForward) {
    Module.huxeruiPushForward({
      type: "huxerui_push_message",
      message_id: "web-msg-1",
      silent: false,
      title: "Web Alert",
      body: "Hello from SW",
      data: { route: "/web/inbox" },
    });
    Module.huxeruiPushForward({
      type: "huxerui_push_open",
      message_id: "web-msg-1",
      action_id: "",
      cold_start: true,
      title: "Web Alert",
      body: "Hello from SW",
      data: { route: "/web/inbox" },
    });
  }
});

void TestInsecureAndUnconfiguredCapabilities() {
  SetupMockBrowserEnv(0, 1, 2);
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
    Check(res.Succeeded(), "Web QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();
  Check(caps.has_value() && caps->availability == PushAvailability::ServiceUnavailable,
        "Insecure browser context must report ServiceUnavailable.");

  SetupMockBrowserEnv(1, 1, 1);
  caps.reset();
  tasks->Launch([&]() -> Task<void> {
    auto res = co_await push->QueryCapabilitiesAsync();
    Check(res.Succeeded(), "Secure unconfigured QueryCapabilitiesAsync must succeed.");
    caps = std::move(res).Value();
  });
  runtime.Pump();
  Check(caps.has_value() && caps->availability == PushAvailability::NotConfigured,
        "Missing VAPID key must report NotConfigured.");
  Check(caps->notification_permission == PermissionStatus::NotDetermined,
        "Default Notification.permission must map to NotDetermined.");
}

void TestWebPushMessageAndOpenForwarding() {
  SetupMockBrowserEnv(1, 1, 2);
  std::optional<PushService> push;
  const Application app{
      DummyRoot,
      {
          .application_hooks = {
              MakeInstallHook({
                  .web = WebPushOptions{
                      .vapid_public_key = "BEl62iUYgUivxIkv69yViEuiBIa-Ib9-SkvMeAtA3LFgDzkrxZJjSgSnfckjBJuBkr3qBUYIHBQFLXYp5Nksh8U",
                  },
              }),
              [&](ApplicationContext&) { push = UsePush(); },
          },
      },
  };
  TestRuntime runtime(app);
  runtime.Pump();

  std::vector<std::string> messages;
  auto msg_sub = push->OnMessageReceived([&](const PushMessage& msg, PushDeliveryCompletion) {
    messages.push_back(msg.message_id + ":" + std::string(msg.data.at("route").AsString()));
  }).Value();

  SimulateIncomingWebEvents();
  runtime.Pump();

  Check(messages.size() == 1 && messages[0] == "web-msg-1:/web/inbox",
        "Web Service Worker message event must forward into C++.");

  auto initial_open = push->TakeInitialNotificationOpen();
  Check(initial_open.has_value() && initial_open->provider_id == providers::kWebPush &&
            initial_open->is_cold_start && initial_open->data.at("route").AsString() == "/web/inbox",
        "Web cold-start notification click must be captured by TakeInitialNotificationOpen.");
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE int huxerui_push_run_web_tests() {
  try {
    TestInsecureAndUnconfiguredCapabilities();
    TestWebPushMessageAndOpenForwarding();
    std::cout << "push_web_tests passed.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "push_web_tests failed: " << error.what() << "\n";
    return 1;
  }
}

} // extern "C"
