package org.huxerui.lib.push.fcm;

import android.content.Context;
import android.content.Intent;
import android.os.Bundle;

import com.google.android.gms.common.ConnectionResult;
import com.google.android.gms.common.GoogleApiAvailabilityLight;
import com.google.android.gms.tasks.OnCompleteListener;
import com.google.android.gms.tasks.Task;
import com.google.firebase.messaging.FirebaseMessaging;

import org.huxerui.lib.push.PushOpenEvent;
import org.huxerui.lib.push.PushProvider;
import org.huxerui.lib.push.PushProviderCapabilities;
import org.huxerui.lib.push.PushProviderRegistry;
import org.huxerui.lib.push.PushTokenResult;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Built-in optional Firebase Cloud Messaging provider for overseas Android devices with Google Play Services.
 *
 * <p>Discovered automatically via {@code ServiceLoader} when the host app includes {@code provider-fcm}. Does not
 * touch {@link FirebaseMessaging} during {@link #isSupported(Context)}; Firebase token acquisition starts only when
 * {@link #register(Context, Map, TokenCallback)} is invoked explicitly.
 */
public final class FcmPushProvider implements PushProvider {

    public static final String PROVIDER_ID = "fcm";
    public static final int DEFAULT_PRIORITY = 50;

    @Override
    public String getProviderId() {
        return PROVIDER_ID;
    }

    @Override
    public String getDisplayName() {
        return "Firebase Cloud Messaging";
    }

    @Override
    public int getPriority() {
        return DEFAULT_PRIORITY;
    }

    @Override
    public PushProviderCapabilities getCapabilities() {
        return new PushProviderCapabilities(true, true, false);
    }

    @Override
    public boolean isSupported(Context appContext) {
        if (appContext == null) {
            return false;
        }
        try {
            int status = GoogleApiAvailabilityLight.getInstance().isGooglePlayServicesAvailable(appContext);
            return status == ConnectionResult.SUCCESS;
        } catch (Throwable ignored) {
            return false;
        }
    }

    @Override
    public void register(Context appContext, Map<String, String> options, final TokenCallback callback) {
        if (!isSupported(appContext)) {
            callback.onError(
                    PushProviderRegistry.ERR_SERVICE_UNAVAILABLE,
                    "Google Play Services is unavailable on this device.",
                    "GMS_UNAVAILABLE");
            return;
        }
        try {
            FirebaseMessaging.getInstance().getToken().addOnCompleteListener(new OnCompleteListener<String>() {
                @Override
                public void onComplete(Task<String> task) {
                    if (task.isSuccessful() && task.getResult() != null && !task.getResult().isEmpty()) {
                        callback.onSuccess(new PushTokenResult(
                                PROVIDER_ID, task.getResult(), Collections.<String, String>emptyMap()));
                    } else {
                        Exception exception = task.getException();
                        String msg = exception != null && exception.getMessage() != null
                                ? exception.getMessage()
                                : "FCM token registration failed.";
                        callback.onError(PushProviderRegistry.ERR_PROVIDER_FAILURE, msg, "");
                    }
                }
            });
        } catch (IllegalStateException notConfigured) {
            callback.onError(
                    PushProviderRegistry.ERR_NOT_CONFIGURED,
                    "FirebaseApp is not configured (missing google-services.json or Firebase initialization).",
                    "FIREBASE_NOT_INITIALIZED");
        } catch (Throwable failure) {
            callback.onError(
                    PushProviderRegistry.ERR_PROVIDER_FAILURE,
                    failure.getMessage() != null ? failure.getMessage() : failure.toString(),
                    "");
        }
    }

    @Override
    public void unregister(Context appContext, final CompletionCallback callback) {
        try {
            FirebaseMessaging.getInstance().deleteToken().addOnCompleteListener(new OnCompleteListener<Void>() {
                @Override
                public void onComplete(Task<Void> task) {
                    if (task.isSuccessful()) {
                        callback.onSuccess();
                    } else {
                        Exception exception = task.getException();
                        String msg = exception != null && exception.getMessage() != null
                                ? exception.getMessage()
                                : "FCM token deletion failed.";
                        callback.onError(PushProviderRegistry.ERR_PROVIDER_FAILURE, msg, "");
                    }
                }
            });
        } catch (Throwable failure) {
            callback.onError(
                    PushProviderRegistry.ERR_PROVIDER_FAILURE,
                    failure.getMessage() != null ? failure.getMessage() : failure.toString(),
                    "");
        }
    }

    @Override
    public PushOpenEvent parseLaunchIntent(Intent intent) {
        if (intent == null) {
            return null;
        }
        Bundle extras = intent.getExtras();
        if (extras == null || extras.isEmpty()) {
            return null;
        }
        String messageId = extras.getString("google.message_id");
        if (messageId == null || messageId.isEmpty()) {
            messageId = extras.getString("gcm.message_id");
        }
        if (messageId == null || messageId.isEmpty()) {
            return null;
        }
        Map<String, String> data = new LinkedHashMap<>();
        for (String key : extras.keySet()) {
            if (key == null || isReservedFcmKey(key)) {
                continue;
            }
            Object raw = extras.get(key);
            if (raw != null) {
                data.put(key, String.valueOf(raw));
            }
        }
        return new PushOpenEvent(
                PROVIDER_ID,
                messageId,
                "",
                false,
                null,
                null,
                data,
                System.currentTimeMillis());
    }

    static boolean isReservedFcmKey(String key) {
        return key.startsWith("google.")
                || key.startsWith("gcm.")
                || "from".equals(key)
                || "collapse_key".equals(key)
                || "message_type".equals(key);
    }
}
