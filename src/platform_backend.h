#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <huxerui/push.h>

namespace huxerui::push::detail {

struct BackendCallbacks {
  std::function<void(PushToken)> on_token_refreshed;
  std::function<void(PushMessage, BackgroundFetchCallback)> on_message_received;
  std::function<void(PushNotificationOpen)> on_notification_opened;
};

PushError MakeError(PushErrorCode code);
PushError MakeError(PushErrorCode code, std::string message, std::optional<std::string> provider_id = std::nullopt,
                    std::optional<std::string> provider_error_code = std::nullopt);

bool IsValidUtf8WithoutNull(std::string_view value) noexcept;
bool IsValidProviderId(std::string_view id) noexcept;

class PlatformBackend {
public:
  virtual ~PlatformBackend() = default;

  virtual void Attach(BackendCallbacks callbacks, const InstallOptions& options) = 0;

  virtual void Detach() = 0;

  virtual CancelOperation QueryCapabilities(
      const InstallOptions& options,
      std::function<void(PushResult<PushCapabilities>)> completion) = 0;

  virtual CancelOperation Register(
      const RegisterOptions& options,
      const InstallOptions& install_options,
      std::function<void(PushResult<PushToken>)> completion) = 0;

  virtual CancelOperation Unregister(
      std::optional<std::string> provider_id,
      std::function<void(PushResult<void>)> completion) = 0;

  virtual void ApplyForegroundPresentation(ForegroundPresentation presentation) = 0;
};

using PlatformFactory = std::function<std::shared_ptr<PlatformBackend>(Runtime&)>;

/// Installs platform hooks synchronously during ApplicationContext setup (used by Apple delegate chaining so cold-start
/// notification responses delivered right after didFinishLaunchingWithOptions are captured before UI mounts).
void PreparePlatformHooks(const InstallOptions& options);

void InstallService(ApplicationContext& context, InstallOptions options, PlatformFactory factory);

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime& runtime);

} // namespace huxerui::push::detail
