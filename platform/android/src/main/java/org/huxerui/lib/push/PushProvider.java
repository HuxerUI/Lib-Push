package org.huxerui.lib.push;

import android.content.Context;
import android.content.Intent;

import java.util.Map;

/**
 * Pluggable Android remote push provider SPI.
 *
 * <p>Implement this interface in your application or a companion Gradle module to integrate FCM, Huawei HMS Push,
 * Xiaomi MiPush, OPPO Push, vivo Push, Honor Push, or an aggregated push SDK without coupling the base
 * {@code org.huxerui.lib.push} artifact to proprietary dependencies.
 *
 * <p>Privacy compliance note: {@link #isSupported(Context)} must perform non-invasive capability detection only and
 * must never initialize vendor SDKs or collect device identifiers before the application explicitly calls
 * {@code PushService::RegisterAsync()} after user consent.
 */
public interface PushProvider {

    interface TokenCallback {
        void onSuccess(PushTokenResult token);

        void onError(int errorCode, String message, String providerErrorCode);
    }

    interface CompletionCallback {
        void onSuccess();

        void onError(int errorCode, String message, String providerErrorCode);
    }

    /** Stable lowercase identifier such as "fcm", "hms", "mipush", "oppo", "vivo", or "honor". */
    String getProviderId();

    /** Human-readable display name for diagnostics and status screens. */
    String getDisplayName();

    /** Routing priority during automatic selection. Higher values win (recommended: OEM 100, FCM 50, fallback 10). */
    int getPriority();

    /** Static feature capabilities of this provider. */
    PushProviderCapabilities getCapabilities();

    /** Non-invasive runtime check reporting whether this provider can operate on the current device. */
    boolean isSupported(Context appContext);

    /**
     * Initializes the vendor SDK if needed and asynchronously fetches a device push token.
     * Invoked only when C++ explicitly calls {@code RegisterAsync()}.
     */
    void register(Context appContext, Map<String, String> options, TokenCallback callback);

    /** Asynchronously invalidates or deletes the active registration token. */
    void unregister(Context appContext, CompletionCallback callback);

    /**
     * Inspects a launch or {@code onNewIntent} {@link Intent} and returns a {@link PushOpenEvent} if the Intent
     * originated from tapping a notification managed by this provider, or {@code null} otherwise.
     */
    default PushOpenEvent parseLaunchIntent(Intent intent) {
        return null;
    }

    /** Optional hook invoked when C++ updates foreground notification presentation flags. */
    default void onForegroundPresentationChanged(
            boolean showBanner, boolean showInList, boolean playSound, boolean updateBadge) {}
}
