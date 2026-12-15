package org.huxerui.lib.push;

import android.content.Context;
import android.content.Intent;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.ServiceLoader;

/**
 * Process-wide registry for pluggable Android {@link PushProvider} implementations and inbound provider events.
 *
 * <p>Host applications may register OEM adapters (Huawei HMS, Xiaomi MiPush, OPPO, vivo, Honor, or aggregators)
 * explicitly through {@link #registerProvider(PushProvider)} or expose them via standard Java {@link ServiceLoader}
 * metadata ({@code META-INF/services/org.huxerui.lib.push.PushProvider}).
 */
public final class PushProviderRegistry {

    public static final int ERR_INVALID_ARGUMENT = 1;
    public static final int ERR_NO_PROVIDER_AVAILABLE = 2;
    public static final int ERR_PROVIDER_NOT_FOUND = 3;
    public static final int ERR_SERVICE_UNAVAILABLE = 4;
    public static final int ERR_NOT_CONFIGURED = 5;
    public static final int ERR_PERMISSION_REQUIRED = 6;
    public static final int ERR_PERMISSION_DENIED = 7;
    public static final int ERR_NETWORK_ERROR = 8;
    public static final int ERR_PROVIDER_FAILURE = 9;

    private static final Object LOCK = new Object();
    private static final Map<String, PushProvider> PROVIDERS = new LinkedHashMap<>();
    private static boolean serviceLoaderDiscovered = false;

    private PushProviderRegistry() {}

    /** Registers or replaces a provider keyed by {@link PushProvider#getProviderId()}. */
    public static void registerProvider(PushProvider provider) {
        if (provider == null) {
            throw new IllegalArgumentException("HuxerUI PushProvider must not be null");
        }
        String id = provider.getProviderId();
        if (id == null || id.isEmpty()) {
            throw new IllegalArgumentException("HuxerUI PushProvider id must not be empty");
        }
        synchronized (LOCK) {
            PROVIDERS.put(id, provider);
        }
    }

    /** Removes a previously registered provider by identifier. */
    public static void unregisterProvider(String providerId) {
        if (providerId == null || providerId.isEmpty()) {
            return;
        }
        synchronized (LOCK) {
            PROVIDERS.remove(providerId);
        }
    }

    /** Clears all registered providers and resets ServiceLoader discovery (primarily for unit tests). */
    public static void clearForTesting() {
        synchronized (LOCK) {
            PROVIDERS.clear();
            serviceLoaderDiscovered = false;
        }
        PushBridge.clearForTesting();
    }

    /** Discovers classpath providers via ServiceLoader once without initializing any underlying vendor SDK. */
    public static void ensureDiscovered(ClassLoader classLoader) {
        synchronized (LOCK) {
            if (serviceLoaderDiscovered) {
                return;
            }
            serviceLoaderDiscovered = true;
            try {
                ServiceLoader<PushProvider> loader = classLoader != null
                        ? ServiceLoader.load(PushProvider.class, classLoader)
                        : ServiceLoader.load(PushProvider.class);
                for (PushProvider provider : loader) {
                    if (provider != null && provider.getProviderId() != null && !provider.getProviderId().isEmpty()) {
                        if (!PROVIDERS.containsKey(provider.getProviderId())) {
                            PROVIDERS.put(provider.getProviderId(), provider);
                        }
                    }
                }
            } catch (Throwable ignored) {
            }
        }
    }

    /** Returns all registered providers sorted by priority descending, then id ascending. */
    public static List<PushProvider> listProviders(ClassLoader classLoader) {
        ensureDiscovered(classLoader);
        List<PushProvider> copy;
        synchronized (LOCK) {
            copy = new ArrayList<>(PROVIDERS.values());
        }
        Collections.sort(copy, new Comparator<PushProvider>() {
            @Override
            public int compare(PushProvider left, PushProvider right) {
                int byPriority = Integer.compare(right.getPriority(), left.getPriority());
                if (byPriority != 0) {
                    return byPriority;
                }
                return left.getProviderId().compareTo(right.getProviderId());
            }
        });
        return copy;
    }

    /** Finds a registered provider by exact identifier, or {@code null} if absent. */
    public static PushProvider findProvider(String providerId, ClassLoader classLoader) {
        if (providerId == null || providerId.isEmpty()) {
            return null;
        }
        ensureDiscovered(classLoader);
        synchronized (LOCK) {
            return PROVIDERS.get(providerId);
        }
    }

    /** Selects the highest-priority supported provider, or {@code null} if none supports the current device. */
    public static PushProvider selectBestProvider(Context appContext) {
        ClassLoader loader = appContext != null ? appContext.getClassLoader() : PushProvider.class.getClassLoader();
        for (PushProvider provider : listProviders(loader)) {
            try {
                if (provider.isSupported(appContext)) {
                    return provider;
                }
            } catch (Throwable ignored) {
            }
        }
        return null;
    }

    /** Attempts to parse a launch or warm-start Intent using registered providers in priority order. */
    public static PushOpenEvent parseLaunchIntent(Context appContext, Intent intent) {
        if (intent == null) {
            return null;
        }
        ClassLoader loader = appContext != null ? appContext.getClassLoader() : PushProvider.class.getClassLoader();
        for (PushProvider provider : listProviders(loader)) {
            try {
                PushOpenEvent event = provider.parseLaunchIntent(intent);
                if (event != null) {
                    return event;
                }
            } catch (Throwable ignored) {
            }
        }
        return null;
    }

    /** Publishes an unsolicited device token refresh from a vendor Service or BroadcastReceiver. */
    public static void onTokenRefreshed(PushTokenResult token) {
        if (token == null || token.providerId.isEmpty() || token.token.isEmpty()) {
            return;
        }
        PushBridge.dispatchTokenRefreshed(token);
    }

    /** Publishes an incoming foreground or background data push message from a vendor Service or Receiver. */
    public static void onMessageReceived(PushMessageEvent event) {
        if (event == null || event.providerId.isEmpty()) {
            return;
        }
        PushBridge.dispatchMessageReceived(event);
    }

    /** Publishes a remote notification tap event directly from a vendor callback or trampoline Activity. */
    public static void onNotificationOpened(PushOpenEvent event) {
        if (event == null || event.providerId.isEmpty()) {
            return;
        }
        PushBridge.dispatchNotificationOpened(event);
    }
}
