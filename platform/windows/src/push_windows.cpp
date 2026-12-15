#include "../../../src/platform_backend.h"

namespace huxerui::push::detail {
namespace {

class WindowsPushBackend final : public PlatformBackend {
public:
  void Attach(BackendCallbacks, const InstallOptions&) override {}

  void Detach() override {}

  CancelOperation QueryCapabilities(
      const InstallOptions&,
      std::function<void(PushResult<PushCapabilities>)> completion) override {
    PushCapabilities caps;
    caps.availability = PushAvailability::UnsupportedPlatform;
    caps.notification_permission = PermissionStatus::Unavailable;
    completion(PushResult<PushCapabilities>::Success(std::move(caps)));
    return {};
  }

  CancelOperation Register(
      const RegisterOptions&,
      const InstallOptions&,
      std::function<void(PushResult<PushToken>)> completion) override {
    completion(PushResult<PushToken>::Failure(MakeError(
        PushErrorCode::UnsupportedPlatform,
        "Windows does not provide a built-in remote push provider for unpackaged applications; "
        "register a custom C++ PushProvider if needed.")));
    return {};
  }

  CancelOperation Unregister(
      std::optional<std::string>,
      std::function<void(PushResult<void>)> completion) override {
    completion(PushResult<void>::Failure(MakeError(PushErrorCode::UnsupportedPlatform)));
    return {};
  }

  void ApplyForegroundPresentation(ForegroundPresentation) override {}
};

} // namespace

void PreparePlatformHooks(const InstallOptions&) {}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime&) {
  return std::make_shared<WindowsPushBackend>();
}

} // namespace huxerui::push::detail
