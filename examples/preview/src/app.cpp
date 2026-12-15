#include <huxerui/huxerui.h>
#include <huxerui/push.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace huxerui;
using namespace huxerui::push;

namespace {

struct EventEntry {
  std::uint64_t id = 0;
  std::string kind;
  std::string provider_id;
  std::string summary;
  std::string detail;
  std::string timestamp;

  bool operator==(const EventEntry&) const = default;
};

struct TonePalette {
  Color bg;
  Color fg;
  Color border;
};

std::string CurrentTimeLabel() {
  const auto now = std::chrono::system_clock::now();
  const auto tt = std::chrono::system_clock::to_time_t(now);
  std::tm local_tm{};
#if defined(_WIN32)
  localtime_s(&local_tm, &tt);
#else
  localtime_r(&tt, &local_tm);
#endif
  std::ostringstream out;
  out << std::setfill('0') << std::setw(2) << local_tm.tm_hour << ':'
      << std::setw(2) << local_tm.tm_min << ':'
      << std::setw(2) << local_tm.tm_sec;
  return out.str();
}

std::string AvailabilityLabel(PushAvailability value) {
  switch (value) {
    case PushAvailability::Available: return "Available";
    case PushAvailability::NoProviderAvailable: return "No Provider";
    case PushAvailability::ServiceUnavailable: return "Service Unavailable";
    case PushAvailability::NotConfigured: return "Not Configured";
    case PushAvailability::UnsupportedPlatform: return "Unsupported Platform";
  }
  return "Unknown";
}

std::string PermissionLabel(PermissionStatus value) {
  switch (value) {
    case PermissionStatus::NotDetermined: return "Not Determined";
    case PermissionStatus::Granted: return "Granted";
    case PermissionStatus::Denied: return "Denied";
    case PermissionStatus::PermanentlyDenied: return "Permanently Denied";
    case PermissionStatus::Restricted: return "Restricted";
    case PermissionStatus::Unavailable: return "Unavailable";
    case PermissionStatus::Provisional: return "Provisional";
    case PermissionStatus::Limited: return "Limited";
    case PermissionStatus::SystemDisabled: return "System Disabled";
  }
  return "Unknown";
}

std::string EnvironmentLabel(PushEnvironment value) {
  switch (value) {
    case PushEnvironment::Production: return "Production";
    case PushEnvironment::Sandbox: return "Sandbox";
    case PushEnvironment::Unknown: return "Default";
  }
  return "Default";
}

std::string FormatPayloadSummary(const PlatformPayload::Object& data) {
  if (data.empty()) {
    return "{}";
  }
  std::ostringstream out;
  out << "{ ";
  bool first = true;
  for (const auto& [key, val] : data) {
    if (!first) {
      out << ", ";
    }
    first = false;
    out << key << ": ";
    switch (val.Kind()) {
      case PlatformPayloadKind::String: out << '"' << val.AsString() << '"'; break;
      case PlatformPayloadKind::Integer: out << val.AsInteger(); break;
      case PlatformPayloadKind::Double: out << val.AsDouble(); break;
      case PlatformPayloadKind::Boolean: out << (val.AsBoolean() ? "true" : "false"); break;
      case PlatformPayloadKind::Null: out << "null"; break;
      default: out << "<value>"; break;
    }
  }
  out << " }";
  return out.str();
}

TonePalette StatusTone(PushAvailability value, bool dark) {
  if (value == PushAvailability::Available) {
    return dark ? TonePalette{Color::Rgb(16, 68, 42), Color::Rgb(126, 231, 175), Color::Rgb(35, 134, 83)}
                : TonePalette{Color::Rgb(226, 248, 235), Color::Rgb(17, 110, 61), Color::Rgb(149, 224, 180)};
  }
  if (value == PushAvailability::NotConfigured || value == PushAvailability::ServiceUnavailable) {
    return dark ? TonePalette{Color::Rgb(79, 53, 14), Color::Rgb(255, 207, 115), Color::Rgb(153, 106, 28)}
                : TonePalette{Color::Rgb(255, 244, 219), Color::Rgb(145, 90, 6), Color::Rgb(245, 208, 127)};
  }
  return dark ? TonePalette{Color::Rgb(55, 62, 74), Color::Rgb(197, 206, 219), Color::Rgb(92, 102, 118)}
              : TonePalette{Color::Rgb(236, 240, 245), Color::Rgb(75, 85, 99), Color::Rgb(203, 213, 225)};
}

TonePalette EventTone(std::string_view kind, bool dark) {
  if (kind == "TOKEN") {
    return dark ? TonePalette{Color::Rgb(20, 56, 94), Color::Rgb(138, 198, 255), Color::Rgb(41, 108, 179)}
                : TonePalette{Color::Rgb(224, 240, 255), Color::Rgb(13, 82, 163), Color::Rgb(163, 208, 255)};
  }
  if (kind == "ALERT") {
    return dark ? TonePalette{Color::Rgb(16, 68, 42), Color::Rgb(126, 231, 175), Color::Rgb(35, 134, 83)}
                : TonePalette{Color::Rgb(226, 248, 235), Color::Rgb(17, 110, 61), Color::Rgb(149, 224, 180)};
  }
  if (kind == "SILENT") {
    return dark ? TonePalette{Color::Rgb(61, 41, 94), Color::Rgb(209, 178, 255), Color::Rgb(118, 82, 178)}
                : TonePalette{Color::Rgb(241, 232, 255), Color::Rgb(96, 48, 168), Color::Rgb(209, 184, 250)};
  }
  return dark ? TonePalette{Color::Rgb(84, 48, 16), Color::Rgb(255, 196, 125), Color::Rgb(163, 98, 34)}
              : TonePalette{Color::Rgb(255, 240, 222), Color::Rgb(166, 78, 8), Color::Rgb(247, 198, 146)};
}

class PreviewSandboxProvider final : public PushProvider {
public:
  PushProviderInfo Describe() const override {
    return {
        .id = "preview_gateway",
        .display_name = "Local Sandbox Gateway (C++ PushProvider)",
        .priority = 90,
        .available = true,
        .supports_silent_push = true,
        .supports_unregister = true,
        .requires_notification_permission_for_token = false,
    };
  }

  void Attach(PushProviderHost host) override {
    host_ = std::move(host);
  }

  CancelOperation Register(
      const RegisterOptions&, std::function<void(PushResult<PushToken>)> completion) override {
    const int seq = ++token_seq_;
    completion(PushResult<PushToken>::Success(PushToken{
        .provider_id = "preview_gateway",
        .token = "hxp_sandbox_" + std::to_string(seq) + "_9f4a2e8c1b7d",
        .environment = PushEnvironment::Sandbox,
        .obtained_at = std::chrono::system_clock::now(),
        .metadata = {{"transport", PlatformPayload("local_sandbox")}},
    }));
    return {};
  }

  CancelOperation Unregister(std::function<void(PushResult<void>)> completion) override {
    completion(PushResult<void>::Success());
    return {};
  }

  void SimulateTokenRefresh() {
    const int seq = ++token_seq_;
    host_.NotifyTokenRefreshed(PushToken{
        .provider_id = "preview_gateway",
        .token = "hxp_rotated_" + std::to_string(seq) + "_3c8e5a1d9b4f",
        .environment = PushEnvironment::Sandbox,
        .obtained_at = std::chrono::system_clock::now(),
    });
  }

  void SimulateAlertMessage() {
    const int seq = ++msg_seq_;
    host_.NotifyMessageReceived(PushMessage{
        .provider_id = "preview_gateway",
        .message_id = "msg_alert_" + std::to_string(seq),
        .delivery_context = PushDeliveryContext::Foreground,
        .is_silent = false,
        .notification = PushNotificationContent{
            .title = "New Order Update",
            .body = "Shipment #" + std::to_string(1000 + seq) + " arrived at distribution center.",
            .channel_id = "orders",
            .badge = seq,
        },
        .data = {
            {"route", PlatformPayload("/orders/" + std::to_string(1000 + seq))},
            {"priority", PlatformPayload(std::int64_t{1})},
        },
    });
  }

  void SimulateSilentPush(std::function<void(BackgroundFetchOutcome)> on_finished) {
    const int seq = ++msg_seq_;
    host_.NotifyMessageReceived(
        PushMessage{
            .provider_id = "preview_gateway",
            .message_id = "msg_silent_" + std::to_string(seq),
            .delivery_context = PushDeliveryContext::BackgroundSilent,
            .is_silent = true,
            .data = {
                {"sync_topic", PlatformPayload("inbox_delta")},
                {"cursor", PlatformPayload(std::int64_t{4200 + seq})},
            },
        },
        std::move(on_finished));
  }

  void SimulateNotificationTap() {
    const int seq = ++msg_seq_;
    host_.NotifyNotificationOpened(PushNotificationOpen{
        .provider_id = "preview_gateway",
        .message_id = "msg_open_" + std::to_string(seq),
        .action_id = "",
        .is_cold_start = false,
        .notification = PushNotificationContent{
            .title = "Direct Message",
            .body = "Tap to jump directly into conversation #42.",
        },
        .data = {
            {"route", PlatformPayload("/chat/42")},
            {"sender", PlatformPayload("alice")},
        },
    });
  }

private:
  PushProviderHost host_;
  std::atomic<int> token_seq_{0};
  std::atomic<int> msg_seq_{0};
};

struct PreviewController {
  State<bool> dark_mode{false};
  State<PushAvailability> availability{PushAvailability::UnsupportedPlatform};
  State<PermissionStatus> permission{PermissionStatus::Unavailable};
  State<std::string> active_provider{"None"};
  State<std::vector<PushProviderInfo>> providers{std::vector<PushProviderInfo>{}};
  State<std::optional<PushToken>> token{std::nullopt};
  State<std::string> status_banner{"Querying host remote push capabilities..."};
  State<bool> sandbox_installed{false};
  State<ForegroundPresentation> presentation{ForegroundPresentation{}};
  State<std::vector<EventEntry>> events{std::vector<EventEntry>{}};

  std::shared_ptr<PreviewSandboxProvider> sandbox_provider;
  std::vector<Subscription> subscriptions;
  std::uint64_t next_event_id = 1;

  void PushEvent(std::string kind, std::string provider_id, std::string summary, std::string detail) {
    std::vector<EventEntry> next = events;
    next.insert(
        next.begin(),
        EventEntry{
            .id = next_event_id++,
            .kind = std::move(kind),
            .provider_id = std::move(provider_id),
            .summary = std::move(summary),
            .detail = std::move(detail),
            .timestamp = CurrentTimeLabel(),
        });
    if (next.size() > 30) {
      next.resize(30);
    }
    events = std::move(next);
  }
};

View PillBadge(const std::string& label, const TonePalette& tone) {
  return Text(label)
      .Style(TextStyle{
          .font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
          .foreground = tone.fg,
      })
      .With(
          Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
          Background(tone.bg),
          Border{.color = tone.border, .width = 1.0F},
          CornerRadius(999.0F)
      );
}

View SectionCard(const ThemeSpec& theme, bool dark, const std::string& title, const std::string& subtitle, View body) {
  const Color border_color = dark ? Color::Rgb(255, 255, 255, 0.10F) : Color::Rgb(15, 23, 42, 0.08F);
  return Column {
    Column {
      Text(title).Style(TextStyle{
          .font = Font::System(16.0F).WithWeight(FontWeight::SemiBold),
          .foreground = theme.colors.on_surface,
      }),
      Text(subtitle).Style(TextStyle{
          .font = Font::System(13.0F),
          .foreground = theme.colors.on_surface_variant,
      }),
    }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Divider(),
    std::move(body),
  }.With(
      Padding(20.0F),
      Spacing(14.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background(theme.colors.surface),
      Border{.color = border_color, .width = 1.0F},
      CornerRadius(theme.shapes.large)
  );
}

View MetricTile(const ThemeSpec& theme, bool dark, const std::string& label, const std::string& value) {
  const Color tile_bg = dark ? Color::Rgb(255, 255, 255, 0.04F) : theme.colors.background;
  const Color border_color = dark ? Color::Rgb(255, 255, 255, 0.08F) : Color::Rgb(15, 23, 42, 0.06F);
  return Column {
    Text(label).Style(TextStyle{
        .font = Font::System(11.0F).WithWeight(FontWeight::Medium),
        .foreground = theme.colors.on_surface_variant,
    }),
    Text(value).Style(TextStyle{
        .font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
        .foreground = theme.colors.on_surface,
    }),
  }.With(
      Padding(EdgeInsets::Symmetric(12.0F, 10.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Start),
      Background(tile_bg),
      Border{.color = border_color, .width = 1.0F},
      CornerRadius(theme.shapes.medium),
      Grow()
  );
}

[[huxerui::composable]] View PushConsoleContent(const std::shared_ptr<PreviewController>& controller) {
  const auto theme = UseTheme();
  const auto push = UsePush();
  const auto app = UseApplication();
  const auto tasks = UseApplicationTaskScope();

  const bool dark = controller->dark_mode;
  const PushAvailability availability = controller->availability;
  const PermissionStatus permission = controller->permission;
  const std::string active_provider = controller->active_provider;
  const std::vector<PushProviderInfo> providers = controller->providers;
  const std::optional<PushToken> token = controller->token;
  const std::string status_banner = controller->status_banner;
  const bool sandbox_installed = controller->sandbox_installed;
  const ForegroundPresentation presentation = controller->presentation;
  const std::vector<EventEntry> events = controller->events;

  auto refresh_caps = [push, tasks, controller]() {
    tasks.Launch([push, controller]() -> Task<void> {
      const auto caps = co_await push.QueryCapabilitiesAsync();
      if (!caps.Succeeded()) {
        controller->status_banner = "Capability query failed: " + caps.Error().message;
        co_return;
      }
      controller->availability = caps->availability;
      controller->permission = caps->notification_permission;
      controller->active_provider = caps->active_provider_id.value_or("None");
      controller->providers = caps->providers;
      controller->token = push.CurrentToken();
      controller->status_banner =
          caps->availability == PushAvailability::Available
              ? ("Ready to register with provider '" + caps->active_provider_id.value_or("unknown") + "'.")
              : "No native OS push provider active on this host. Enable the Sandbox Provider below to test end-to-end.";
    });
  };

  auto register_with = [push, tasks, controller](std::optional<std::string> preferred_id) {
    controller->status_banner = preferred_id.has_value()
                                    ? ("Registering with provider '" + *preferred_id + "'...")
                                    : "Registering with highest-priority available provider...";
    tasks.Launch([push, controller, preferred_id = std::move(preferred_id)]() -> Task<void> {
      RegisterOptions options;
      options.preferred_provider_id = preferred_id;
      const auto res = co_await push.RegisterAsync(std::move(options));
      if (!res.Succeeded()) {
        controller->status_banner = "Registration failed: " + res.Error().message;
        co_return;
      }
      controller->token = res.Value();
      controller->active_provider = res->provider_id;
      controller->status_banner = "Registered successfully via '" + res->provider_id + "'.";
      controller->PushEvent("TOKEN", res->provider_id, "Device token registered", res->token);
    });
  };

  auto update_presentation = [push, controller](ForegroundPresentation next) {
    if (const auto res = push.SetForegroundPresentation(next); res.Succeeded()) {
      controller->presentation = next;
      controller->status_banner = "Updated foreground presentation policy.";
    } else {
      controller->status_banner = res.Error().message;
    }
  };

  const TonePalette status_tone = StatusTone(availability, dark);
  const Color subtle_border = dark ? Color::Rgb(255, 255, 255, 0.10F) : Color::Rgb(15, 23, 42, 0.08F);
  const Color code_bg = dark ? Color::Rgb(255, 255, 255, 0.05F) : theme.colors.surface_container_highest;

  Views provider_rows;
  if (providers.empty()) {
    provider_rows.Add(
        Text("No platform or custom providers discovered on this host yet.")
            .Style(TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface_variant}));
  } else {
    for (const auto& entry : providers) {
      const TonePalette item_tone = entry.available
                                        ? StatusTone(PushAvailability::Available, dark)
                                        : StatusTone(PushAvailability::UnsupportedPlatform, dark);
      provider_rows.Add(
          Row {
            Column {
              Row {
                Text(entry.display_name).Style(TextStyle{
                    .font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                    .foreground = theme.colors.on_surface,
                }),
                PillBadge(entry.id, EventTone("TOKEN", dark)),
                PillBadge(entry.available ? "Available" : "Unavailable", item_tone),
              }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
              Text("Priority " + std::to_string(entry.priority) + "  ·  Silent Push: " +
                   (entry.supports_silent_push ? "Yes" : "No") + "  ·  Unregister: " +
                   (entry.supports_unregister ? "Yes" : "No"))
                  .Style(TextStyle{
                      .font = Font::System(12.5F),
                      .foreground = theme.colors.on_surface_variant,
                  }),
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Start), Grow()),
            Button("Register").OnClick([register_with, id = entry.id] { register_with(id); }),
          }
              .Key("provider:" + entry.id)
              .With(
                  Padding(EdgeInsets::Symmetric(14.0F, 12.0F)),
                  Spacing(12.0F),
                  CrossAlign(CrossAxisAlignment::Center),
                  Background(dark ? Color::Rgb(255, 255, 255, 0.03F) : theme.colors.background),
                  Border{.color = subtle_border, .width = 1.0F},
                  CornerRadius(theme.shapes.medium)
              ));
    }
  }

  Views event_rows;
  if (events.empty()) {
    event_rows.Add(
        Text("No push events recorded yet. Register a provider or use the Sandbox triggers to inspect live events.")
            .Style(TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface_variant}));
  } else {
    for (const auto& entry : events) {
      event_rows.Add(
          Column {
            Row {
              PillBadge(entry.kind, EventTone(entry.kind, dark)),
              Text(entry.provider_id).Style(TextStyle{
                  .font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                  .foreground = theme.colors.on_surface_variant,
              }),
              Spacer(),
              Text(entry.timestamp).Style(TextStyle{
                  .font = Font::System(12.0F),
                  .foreground = theme.colors.on_surface_variant,
              }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
            Text(entry.summary).Style(TextStyle{
                .font = Font::System(13.5F).WithWeight(FontWeight::SemiBold),
                .foreground = theme.colors.on_surface,
            }),
            Text(entry.detail).Style(TextStyle{
                .font = Font::System(12.5F),
                .foreground = theme.colors.on_surface_variant,
            }),
          }
              .Key("event:" + std::to_string(entry.id))
              .With(
                  Padding(EdgeInsets::Symmetric(14.0F, 10.0F)),
                  Spacing(4.0F),
                  CrossAlign(CrossAxisAlignment::Stretch),
                  Background(dark ? Color::Rgb(255, 255, 255, 0.03F) : theme.colors.background),
                  Border{.color = subtle_border, .width = 1.0F},
                  CornerRadius(theme.shapes.medium)
              ));
    }
  }

  View overview_card = SectionCard(
      theme, dark, "Channel Overview",
      "Unified push capabilities, active provider resolution, and HuxerUI Core notification permission.",
      Column {
        Row {
          PillBadge(AvailabilityLabel(availability), status_tone),
          PillBadge("Permission: " + PermissionLabel(permission), EventTone("TOKEN", dark)),
          Spacer(),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
          MetricTile(theme, dark, "PROVIDER", active_provider),
          MetricTile(theme, dark, "CHANNELS", std::to_string(providers.size())),
          MetricTile(theme, dark, "ENV",
                     token.has_value() ? EnvironmentLabel(token->environment) : "Idle"),
        }.With(Spacing(8.0F)),
        Text(status_banner)
            .Style(TextStyle{
                .font = Font::System(13.0F),
                .foreground = theme.colors.on_surface,
            })
            .With(
                Padding(EdgeInsets::Symmetric(12.0F, 10.0F)),
                Background(code_bg),
                CornerRadius(theme.shapes.small)
            ),
        Flow {
          Button("Register Push").OnClick([register_with] { register_with(std::nullopt); }),
          Button("Unregister").OnClick([push, tasks, controller] {
            tasks.Launch([push, controller]() -> Task<void> {
              const auto res = co_await push.UnregisterAsync();
              if (!res.Succeeded()) {
                controller->status_banner = "Unregister failed: " + res.Error().message;
                co_return;
              }
              controller->token = std::nullopt;
              controller->status_banner = "Unregistered device token cleanly.";
            });
          }),
          Button("Request Permission").OnClick([app, tasks, controller, refresh_caps] {
            tasks.Launch([app, controller, refresh_caps]() -> Task<void> {
              const auto grant = co_await app.RequestPermissionAsync(Permission::Notifications);
              controller->permission = grant;
              controller->status_banner = "Notification permission: " + PermissionLabel(grant);
              refresh_caps();
            });
          }),
          Button("App Settings").OnClick([app, tasks, controller] {
            tasks.Launch([app, controller]() -> Task<void> {
              const bool opened = co_await app.OpenPermissionSettingsAsync(Permission::Notifications);
              controller->status_banner = opened ? "Opened application notification settings."
                                                 : "Notification settings shortcut is unavailable on this host.";
            });
          }),
        }.With(Spacing(10.0F)),
      }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  View token_card = SectionCard(
      theme, dark, "Device Registration Token",
      "Upload both provider_id and token to your backend push gateway.",
      Column {
        SelectionArea(
            Column {
              Text(token.has_value() ? ("provider_id: " + token->provider_id + "   ·   environment: " +
                                        EnvironmentLabel(token->environment))
                                     : "No active registration token")
                  .Style(TextStyle{
                      .font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                      .foreground = theme.colors.on_surface_variant,
                  }),
              Text(token.has_value() ? token->token : "Click Register Push above to obtain a device token.")
                  .Style(TextStyle{
                      .font = Font::System(13.5F),
                      .foreground = theme.colors.on_surface,
                  }),
            }.With(
                Padding(14.0F),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Stretch),
                Background(code_bg),
                Border{.color = subtle_border, .width = 1.0F},
                CornerRadius(theme.shapes.medium)
            )),
        Row {
          Button("Copy Token").OnClick([app, controller, token] {
            if (!token.has_value()) {
              controller->status_banner = "No active token to copy.";
              return;
            }
            app.Clipboard()->WriteText(token->provider_id + ":" + token->token);
            controller->status_banner = "Copied provider_id:token to clipboard.";
          }),
          Spacer(),
        }.With(Spacing(10.0F)),
      }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  View providers_card = SectionCard(
      theme, dark, "Registered Providers & C++ Sandbox",
      "Built-in OS backends, Android Java PushProvider SPI entries, and custom C++ PushProvider plugins.",
      Column {
        Column(std::move(provider_rows)).With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        Divider(),
        Text("Interactive Custom PushProvider Sandbox").Style(TextStyle{
            .font = Font::System(13.5F).WithWeight(FontWeight::SemiBold),
            .foreground = theme.colors.on_surface,
        }),
        Flow {
          Button(sandbox_installed ? "Sandbox Provider Active" : "Enable Sandbox Provider")
              .OnClick([push, controller, refresh_caps, sandbox_installed] {
                if (sandbox_installed) {
                  controller->status_banner = "Sandbox provider 'preview_gateway' is already registered.";
                  return;
                }
                auto sandbox = std::make_shared<PreviewSandboxProvider>();
                const auto res = push.RegisterProvider(sandbox);
                if (!res.Succeeded()) {
                  controller->status_banner = res.Error().message;
                  return;
                }
                controller->sandbox_provider = std::move(sandbox);
                controller->sandbox_installed = true;
                controller->status_banner = "Registered custom C++ provider 'preview_gateway'.";
                refresh_caps();
              }),
          Button("Rotate Token").OnClick([controller] {
            if (!controller->sandbox_provider) {
              controller->status_banner = "Enable Sandbox Provider first to simulate token refresh.";
              return;
            }
            controller->sandbox_provider->SimulateTokenRefresh();
          }),
          Button("Send Alert Push").OnClick([controller] {
            if (!controller->sandbox_provider) {
              controller->status_banner = "Enable Sandbox Provider first to simulate foreground alert.";
              return;
            }
            controller->sandbox_provider->SimulateAlertMessage();
          }),
          Button("Send Silent Push").OnClick([controller] {
            if (!controller->sandbox_provider) {
              controller->status_banner = "Enable Sandbox Provider first to simulate background silent push.";
              return;
            }
            controller->sandbox_provider->SimulateSilentPush([controller](BackgroundFetchOutcome outcome) {
              const std::string label = outcome == BackgroundFetchOutcome::NewData ? "NewData"
                                      : outcome == BackgroundFetchOutcome::Failed ? "Failed"
                                                                                  : "NoData";
              controller->status_banner = "Silent push completion acknowledged with " + label + ".";
            });
          }),
          Button("Simulate Tap Open").OnClick([controller] {
            if (!controller->sandbox_provider) {
              controller->status_banner = "Enable Sandbox Provider first to simulate notification tap routing.";
              return;
            }
            controller->sandbox_provider->SimulateNotificationTap();
          }),
        }.With(Spacing(10.0F)),
      }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  View presentation_card = SectionCard(
      theme, dark, "Foreground Presentation Policy",
      "Controls how incoming remote alerts appear while the application is active (APNs & Android SPI).",
      Column {
        Switch("Show Banner / Heads-up Alert", presentation.show_banner)
            .OnChanged([presentation, update_presentation](bool checked) {
              auto next = presentation;
              next.show_banner = checked;
              update_presentation(next);
            }),
        Switch("Keep in Notification Center List", presentation.show_in_list)
            .OnChanged([presentation, update_presentation](bool checked) {
              auto next = presentation;
              next.show_in_list = checked;
              update_presentation(next);
            }),
        Switch("Play Notification Sound", presentation.play_sound)
            .OnChanged([presentation, update_presentation](bool checked) {
              auto next = presentation;
              next.play_sound = checked;
              update_presentation(next);
            }),
        Switch("Apply Payload Badge Update", presentation.update_badge)
            .OnChanged([presentation, update_presentation](bool checked) {
              auto next = presentation;
              next.update_badge = checked;
              update_presentation(next);
            }),
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Start)));

  View events_card = SectionCard(
      theme, dark, "Live Push Event Timeline",
      "Token rotations, foreground alerts, background silent fetches, and notification tap payloads.",
      Column {
        Row {
          Text(std::to_string(events.size()) + " recorded events").Style(TextStyle{
              .font = Font::System(12.5F),
              .foreground = theme.colors.on_surface_variant,
          }),
          Spacer(),
          Button("Clear Log").OnClick([controller] { controller->events = std::vector<EventEntry>{}; }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Column(std::move(event_rows)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  return Column {
    TopAppBar(
        "Push Preview",
        std::nullopt,
        {
            Chip(dark ? "Dark" : "Light", dark).OnChanged([controller](bool selected) {
              controller->dark_mode = selected;
            }),
            Button("Refresh").OnClick([refresh_caps] { refresh_caps(); }),
        }),
    ScrollView(
        Column {
          Column {
            std::move(overview_card),
            std::move(token_card),
            std::move(providers_card),
            std::move(presentation_card),
            std::move(events_card),
          }.With(
              Spacing(16.0F),
              CrossAlign(CrossAxisAlignment::Stretch),
              Frame{.max_width = 920.0F}
          ),
        }.With(
            Padding(20.0F),
            CrossAlign(CrossAxisAlignment::Center)
        ))
        .With(Grow()),
  }.With(
      CrossAlign(CrossAxisAlignment::Stretch),
      Background(theme.colors.background)
  );
}

} // namespace

View App() {
  const auto push = UsePush();
  const auto tasks = UseApplicationTaskScope();
  const auto controller_holder = UseState(std::shared_ptr<PreviewController>{});

  Lifecycle([push, tasks, controller_holder] {
    auto controller = std::make_shared<PreviewController>();
    controller->presentation = push.GetForegroundPresentation();

    if (auto token_sub = push.OnTokenRefreshed([controller](const PushToken& token) {
          controller->token = token;
          controller->active_provider = token.provider_id;
          controller->status_banner = "Received refreshed token from '" + token.provider_id + "'.";
          controller->PushEvent("TOKEN", token.provider_id, "Token rotated", token.token);
        });
        token_sub.Succeeded()) {
      controller->subscriptions.push_back(std::move(token_sub).Value());
    }

    if (auto msg_sub = push.OnMessageReceived([controller](const PushMessage& msg, PushDeliveryCompletion completion) {
          const std::string kind = msg.is_silent ? "SILENT" : "ALERT";
          const std::string title =
              (msg.notification.has_value() && msg.notification->title.has_value())
                  ? *msg.notification->title
                  : (msg.is_silent ? "Silent background sync" : "Foreground push message");
          const std::string detail = "id=" + msg.message_id + "  ·  data=" + FormatPayloadSummary(msg.data);
          controller->PushEvent(kind, msg.provider_id, title, detail);
          completion.Finish(BackgroundFetchOutcome::NewData);
        });
        msg_sub.Succeeded()) {
      controller->subscriptions.push_back(std::move(msg_sub).Value());
    }

    if (auto open_sub = push.OnNotificationOpened([controller](const PushNotificationOpen& open) {
          const std::string summary =
              open.is_cold_start ? "Cold-start notification tap" : "Notification tap opened app";
          const std::string detail = "id=" + open.message_id + "  ·  data=" + FormatPayloadSummary(open.data);
          controller->status_banner = "Routed notification open (" + open.message_id + ").";
          controller->PushEvent("OPEN", open.provider_id, summary, detail);
        });
        open_sub.Succeeded()) {
      controller->subscriptions.push_back(std::move(open_sub).Value());
    }

    controller_holder = controller;

    tasks.Launch([push, controller]() -> Task<void> {
      const auto caps = co_await push.QueryCapabilitiesAsync();
      if (!caps.Succeeded()) {
        controller->status_banner = "Capability query failed: " + caps.Error().message;
        co_return;
      }
      controller->availability = caps->availability;
      controller->permission = caps->notification_permission;
      controller->active_provider = caps->active_provider_id.value_or("None");
      controller->providers = caps->providers;
      controller->token = push.CurrentToken();
      controller->status_banner =
          caps->availability == PushAvailability::Available
              ? ("Ready to register with provider '" + caps->active_provider_id.value_or("unknown") + "'.")
              : "No native OS push provider active on this host. Enable the Sandbox Provider below to test end-to-end.";
    });

    return [controller] {
      for (auto& sub : controller->subscriptions) {
        sub.Stop();
      }
      controller->subscriptions.clear();
    };
  });

  const std::shared_ptr<PreviewController> controller = controller_holder;
  if (!controller) {
    return MaterialTheme(
        Column {
          Text("Loading Push Console..."),
        }.With(Padding(24.0F)));
  }

  const bool dark = controller->dark_mode;
  return dark ? View(MaterialDarkTheme(PushConsoleContent(controller)))
              : View(MaterialTheme(PushConsoleContent(controller)));
}

const Application application{
    App,
    {
        .window = {
            .title = "HuxerUI::Push Console",
            .initial_size = {960.0F, 720.0F},
        },
        .application_hooks = {huxerui::push::Install},
    },
};
