package org.huxerui.lib.push;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Normalized notification tap event emitted when the user opens the application from a remote push notification.
 */
public final class PushOpenEvent {
    public final String providerId;
    public final String messageId;
    public final String actionId;
    public final boolean coldStart;
    public final String title;
    public final String body;
    public final Map<String, String> data;
    public final long openedAtMs;

    public PushOpenEvent(
            String providerId,
            String messageId,
            String actionId,
            boolean coldStart,
            String title,
            String body,
            Map<String, String> data,
            long openedAtMs) {
        this.providerId = providerId == null ? "" : providerId;
        this.messageId = messageId == null ? "" : messageId;
        this.actionId = actionId == null ? "" : actionId;
        this.coldStart = coldStart;
        this.title = title;
        this.body = body;
        if (data == null || data.isEmpty()) {
            this.data = Collections.emptyMap();
        } else {
            this.data = Collections.unmodifiableMap(new LinkedHashMap<>(data));
        }
        this.openedAtMs = openedAtMs > 0 ? openedAtMs : System.currentTimeMillis();
    }

    public PushOpenEvent withColdStart(boolean isColdStart) {
        return new PushOpenEvent(
                providerId, messageId, actionId, isColdStart, title, body, data, openedAtMs);
    }
}
