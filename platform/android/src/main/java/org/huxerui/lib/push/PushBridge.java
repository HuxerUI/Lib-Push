package org.huxerui.lib.push;

import android.Manifest;
import android.app.Activity;
import android.app.Application;
import android.app.NotificationManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;

import java.util.ArrayDeque;
import java.util.Collections;
import java.util.Deque;
import java.util.List;
import java.util.Map;

/**
 * JNI bridge and cold-start event buffer connecting Android {@link PushProvider} instances to HuxerUI::Push.
 *
 * <p>Host Activities supporting {@code singleTop} / {@code singleTask} warm-start notification taps should forward
 * {@code onNewIntent(Intent)} to {@link #handleNewIntent(Context, Intent)}.
 */
public final class PushBridge {

    static final int PERM_NOT_DETERMINED = 0;
    static final int PERM_GRANTED = 1;
    static final int PERM_DENIED = 2;
    static final int PERM_UNAVAILABLE = 3;

    private static final int MAX_BUFFERED_EVENTS = 32;
    private static final Object STATIC_LOCK = new Object();
    private static final Deque<PushTokenResult> PENDING_TOKENS = new ArrayDeque<>();
    private static final Deque<PushMessageEvent> PENDING_MESSAGES = new ArrayDeque<>();
    private static final Deque<PushOpenEvent> PENDING_OPENS = new ArrayDeque<>();
    private static volatile PushBridge activeBridge;
    private static boolean lifecycleInstalled = false;
    private static boolean firstActivityObserved = false;

    private final Context appContext;
    private final long nativeHandle;
    private volatile boolean disposed = false;

    public PushBridge(Context context, long nativeHandle) {
        this.appContext = context.getApplicationContext();
        this.nativeHandle = nativeHandle;
        installActivityLifecycle(this.appContext);
    }

    /**
     * Installs cold-start Activity intent capture early (for example from {@code Application.onCreate()}).
     * Calling this multiple times is idempotent.
     */
    public static void installActivityLifecycle(Context context) {
        if (context == null) {
            return;
        }
        Context app = context.getApplicationContext();
        if (!(app instanceof Application)) {
            return;
        }
        synchronized (STATIC_LOCK) {
            if (lifecycleInstalled) {
                return;
            }
            lifecycleInstalled = true;
        }
        ((Application) app).registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityCreated(Activity activity, Bundle savedInstanceState) {
                boolean coldStart;
                synchronized (STATIC_LOCK) {
                    coldStart = !firstActivityObserved && savedInstanceState == null;
                    firstActivityObserved = true;
                }
                if (savedInstanceState == null && activity != null) {
                    handleIntentInternal(activity.getApplicationContext(), activity.getIntent(), coldStart);
                }
            }

            @Override
            public void onActivityStarted(Activity activity) {}

            @Override
            public void onActivityResumed(Activity activity) {}

            @Override
            public void onActivityPaused(Activity activity) {}

            @Override
            public void onActivityStopped(Activity activity) {}

            @Override
            public void onActivitySaveInstanceState(Activity activity, Bundle outState) {}

            @Override
            public void onActivityDestroyed(Activity activity) {}
        });
    }

    /**
     * Inspects an {@link Intent} delivered to {@code Activity.onNewIntent(Intent)} and dispatches a warm-start
     * remote notification open event if any registered {@link PushProvider} recognizes it.
     *
     * @return {@code true} if a registered provider recognized and dispatched the intent, {@code false} otherwise.
     */
    public static boolean handleNewIntent(Context context, Intent intent) {
        return handleIntentInternal(context, intent, false);
    }

    private static boolean handleIntentInternal(Context context, Intent intent, boolean coldStart) {
        if (intent == null) {
            return false;
        }
        PushOpenEvent parsed = PushProviderRegistry.parseLaunchIntent(context, intent);
        if (parsed == null) {
            return false;
        }
        dispatchNotificationOpened(parsed.withColdStart(coldStart));
        return true;
    }

    static void clearForTesting() {
        synchronized (STATIC_LOCK) {
            PENDING_TOKENS.clear();
            PENDING_MESSAGES.clear();
            PENDING_OPENS.clear();
            activeBridge = null;
            firstActivityObserved = false;
        }
    }

    static void dispatchTokenRefreshed(PushTokenResult token) {
        PushBridge bridge;
        synchronized (STATIC_LOCK) {
            bridge = activeBridge;
            if (bridge == null || bridge.disposed) {
                if (PENDING_TOKENS.size() >= MAX_BUFFERED_EVENTS) {
                    PENDING_TOKENS.removeFirst();
                }
                PENDING_TOKENS.addLast(token);
                return;
            }
        }
        bridge.deliverTokenToNative(token);
    }

    static void dispatchMessageReceived(PushMessageEvent event) {
        PushBridge bridge;
        synchronized (STATIC_LOCK) {
            bridge = activeBridge;
            if (bridge == null || bridge.disposed) {
                if (PENDING_MESSAGES.size() >= MAX_BUFFERED_EVENTS) {
                    PENDING_MESSAGES.removeFirst();
                }
                PENDING_MESSAGES.addLast(event);
                return;
            }
        }
        bridge.deliverMessageToNative(event);
    }

    static void dispatchNotificationOpened(PushOpenEvent event) {
        PushBridge bridge;
        synchronized (STATIC_LOCK) {
            bridge = activeBridge;
            if (bridge == null || bridge.disposed) {
                if (PENDING_OPENS.size() >= MAX_BUFFERED_EVENTS) {
                    PENDING_OPENS.removeFirst();
                }
                PENDING_OPENS.addLast(event);
                return;
            }
        }
        bridge.deliverOpenToNative(event);
    }

    /** Attaches this bridge to receive live events and flushes any events buffered prior to C++ startup. */
    public void attach() {
        Deque<PushTokenResult> tokens;
        Deque<PushMessageEvent> messages;
        Deque<PushOpenEvent> opens;
        synchronized (STATIC_LOCK) {
            activeBridge = this;
            tokens = new ArrayDeque<>(PENDING_TOKENS);
            PENDING_TOKENS.clear();
            messages = new ArrayDeque<>(PENDING_MESSAGES);
            PENDING_MESSAGES.clear();
            opens = new ArrayDeque<>(PENDING_OPENS);
            PENDING_OPENS.clear();
        }
        for (PushTokenResult token : tokens) {
            deliverTokenToNative(token);
        }
        for (PushMessageEvent message : messages) {
            deliverMessageToNative(message);
        }
        for (PushOpenEvent open : opens) {
            deliverOpenToNative(open);
        }
    }

    public void dispose() {
        disposed = true;
        synchronized (STATIC_LOCK) {
            if (activeBridge == this) {
                activeBridge = null;
            }
        }
    }

    public int queryNotificationPermission() {
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                int granted = appContext.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS);
                return granted == PackageManager.PERMISSION_GRANTED ? PERM_GRANTED : PERM_DENIED;
            }
            NotificationManager manager =
                    (NotificationManager) appContext.getSystemService(Context.NOTIFICATION_SERVICE);
            if (manager == null) {
                return PERM_UNAVAILABLE;
            }
            if (Build.VERSION.SDK_INT >= 24) {
                return manager.areNotificationsEnabled() ? PERM_GRANTED : PERM_DENIED;
            }
            return PERM_GRANTED;
        } catch (Throwable ignored) {
            return PERM_UNAVAILABLE;
        }
    }

    /**
     * Returns provider descriptors flattened into a String array of 7 fields per provider:
     * [id, displayName, priority, available("1"/"0"), supportsSilent, supportsUnregister, requiresPermission].
     */
    public String[] queryProviders() {
        List<PushProvider> providers = PushProviderRegistry.listProviders(appContext.getClassLoader());
        String[] result = new String[providers.size() * 7];
        for (int i = 0; i < providers.size(); ++i) {
            PushProvider provider = providers.get(i);
            boolean supported = false;
            try {
                supported = provider.isSupported(appContext);
            } catch (Throwable ignored) {
            }
            PushProviderCapabilities caps = provider.getCapabilities();
            if (caps == null) {
                caps = PushProviderCapabilities.defaults();
            }
            int base = i * 7;
            result[base] = provider.getProviderId();
            result[base + 1] = provider.getDisplayName() != null ? provider.getDisplayName() : provider.getProviderId();
            result[base + 2] = Integer.toString(provider.getPriority());
            result[base + 3] = supported ? "1" : "0";
            result[base + 4] = caps.supportsSilentPush ? "1" : "0";
            result[base + 5] = caps.supportsUnregister ? "1" : "0";
            result[base + 6] = caps.requiresNotificationPermissionForToken ? "1" : "0";
        }
        return result;
    }

    public void register(final long requestId, String preferredProviderId) {
        PushProvider provider;
        if (preferredProviderId != null && !preferredProviderId.isEmpty()) {
            provider = PushProviderRegistry.findProvider(preferredProviderId, appContext.getClassLoader());
            if (provider == null) {
                nativeOnRegisterError(
                        nativeHandle,
                        requestId,
                        PushProviderRegistry.ERR_PROVIDER_NOT_FOUND,
                        preferredProviderId,
                        "Requested Android PushProvider is not registered.",
                        "");
                return;
            }
            boolean supported = false;
            try {
                supported = provider.isSupported(appContext);
            } catch (Throwable ignored) {
            }
            if (!supported) {
                nativeOnRegisterError(
                        nativeHandle,
                        requestId,
                        PushProviderRegistry.ERR_SERVICE_UNAVAILABLE,
                        provider.getProviderId(),
                        "Requested Android PushProvider is not supported on this device.",
                        "");
                return;
            }
        } else {
            provider = PushProviderRegistry.selectBestProvider(appContext);
            if (provider == null) {
                nativeOnRegisterError(
                        nativeHandle,
                        requestId,
                        PushProviderRegistry.ERR_NO_PROVIDER_AVAILABLE,
                        "",
                        "No supported Android PushProvider is available on this device.",
                        "");
                return;
            }
        }

        final String selectedId = provider.getProviderId();
        try {
            provider.register(appContext, Collections.<String, String>emptyMap(), new PushProvider.TokenCallback() {
                @Override
                public void onSuccess(PushTokenResult token) {
                    if (disposed) {
                        return;
                    }
                    if (token == null || token.token.isEmpty()) {
                        nativeOnRegisterError(
                                nativeHandle,
                                requestId,
                                PushProviderRegistry.ERR_PROVIDER_FAILURE,
                                selectedId,
                                "Android PushProvider returned an empty token.",
                                "");
                        return;
                    }
                    String resolvedId = token.providerId.isEmpty() ? selectedId : token.providerId;
                    nativeOnRegisterSuccess(
                            nativeHandle,
                            requestId,
                            resolvedId,
                            token.token,
                            token.obtainedAtMs,
                            flattenMap(token.metadata));
                }

                @Override
                public void onError(int errorCode, String message, String providerErrorCode) {
                    if (disposed) {
                        return;
                    }
                    nativeOnRegisterError(
                            nativeHandle,
                            requestId,
                            errorCode,
                            selectedId,
                            message != null ? message : "Android PushProvider registration failed.",
                            providerErrorCode != null ? providerErrorCode : "");
                }
            });
        } catch (Throwable failure) {
            if (!disposed) {
                nativeOnRegisterError(
                        nativeHandle,
                        requestId,
                        PushProviderRegistry.ERR_PROVIDER_FAILURE,
                        selectedId,
                        failure.getMessage() != null ? failure.getMessage() : failure.toString(),
                        "");
            }
        }
    }

    public void unregister(final long requestId, String providerId) {
        PushProvider provider = (providerId != null && !providerId.isEmpty())
                ? PushProviderRegistry.findProvider(providerId, appContext.getClassLoader())
                : PushProviderRegistry.selectBestProvider(appContext);
        if (provider == null) {
            nativeOnUnregisterResult(
                    nativeHandle,
                    requestId,
                    false,
                    PushProviderRegistry.ERR_NO_PROVIDER_AVAILABLE,
                    providerId != null ? providerId : "",
                    "No Android PushProvider available to unregister.",
                    "");
            return;
        }
        final String selectedId = provider.getProviderId();
        try {
            provider.unregister(appContext, new PushProvider.CompletionCallback() {
                @Override
                public void onSuccess() {
                    if (!disposed) {
                        nativeOnUnregisterResult(nativeHandle, requestId, true, 0, selectedId, "", "");
                    }
                }

                @Override
                public void onError(int errorCode, String message, String providerErrorCode) {
                    if (!disposed) {
                        nativeOnUnregisterResult(
                                nativeHandle,
                                requestId,
                                false,
                                errorCode,
                                selectedId,
                                message != null ? message : "Android PushProvider unregistration failed.",
                                providerErrorCode != null ? providerErrorCode : "");
                    }
                }
            });
        } catch (Throwable failure) {
            if (!disposed) {
                nativeOnUnregisterResult(
                        nativeHandle,
                        requestId,
                        false,
                        PushProviderRegistry.ERR_PROVIDER_FAILURE,
                        selectedId,
                        failure.getMessage() != null ? failure.getMessage() : failure.toString(),
                        "");
            }
        }
    }

    public void applyForegroundPresentation(
            boolean showBanner, boolean showInList, boolean playSound, boolean updateBadge) {
        for (PushProvider provider : PushProviderRegistry.listProviders(appContext.getClassLoader())) {
            try {
                provider.onForegroundPresentationChanged(showBanner, showInList, playSound, updateBadge);
            } catch (Throwable ignored) {
            }
        }
    }

    private void deliverTokenToNative(PushTokenResult token) {
        if (disposed) {
            return;
        }
        nativeOnTokenRefreshed(
                nativeHandle, token.providerId, token.token, token.obtainedAtMs, flattenMap(token.metadata));
    }

    private void deliverMessageToNative(PushMessageEvent event) {
        if (disposed) {
            return;
        }
        nativeOnMessageReceived(
                nativeHandle,
                event.providerId,
                event.messageId,
                event.deliveryContext,
                event.silent,
                event.title,
                event.body,
                event.channelId,
                event.imageUrl,
                event.collapseKey,
                event.receivedAtMs,
                flattenMap(event.data));
    }

    private void deliverOpenToNative(PushOpenEvent event) {
        if (disposed) {
            return;
        }
        nativeOnNotificationOpened(
                nativeHandle,
                event.providerId,
                event.messageId,
                event.actionId,
                event.coldStart,
                event.title,
                event.body,
                event.openedAtMs,
                flattenMap(event.data));
    }

    private static String[] flattenMap(Map<String, String> map) {
        if (map == null || map.isEmpty()) {
            return new String[0];
        }
        String[] flat = new String[map.size() * 2];
        int index = 0;
        for (Map.Entry<String, String> entry : map.entrySet()) {
            flat[index++] = entry.getKey() != null ? entry.getKey() : "";
            flat[index++] = entry.getValue() != null ? entry.getValue() : "";
        }
        return flat;
    }

    private native void nativeOnRegisterSuccess(
            long handle, long requestId, String providerId, String token, long obtainedAtMs, String[] metadata);

    private native void nativeOnRegisterError(
            long handle, long requestId, int errorCode, String providerId, String message, String providerErrorCode);

    private native void nativeOnUnregisterResult(
            long handle,
            long requestId,
            boolean succeeded,
            int errorCode,
            String providerId,
            String message,
            String providerErrorCode);

    private native void nativeOnTokenRefreshed(
            long handle, String providerId, String token, long obtainedAtMs, String[] metadata);

    private native void nativeOnMessageReceived(
            long handle,
            String providerId,
            String messageId,
            int deliveryContext,
            boolean silent,
            String title,
            String body,
            String channelId,
            String imageUrl,
            String collapseKey,
            long receivedAtMs,
            String[] data);

    private native void nativeOnNotificationOpened(
            long handle,
            String providerId,
            String messageId,
            String actionId,
            boolean coldStart,
            String title,
            String body,
            long openedAtMs,
            String[] data);
}
