package org.huxerui.lib.push;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Normalized incoming remote push message passed from an Android {@link PushProvider} to C++.
 */
public final class PushMessageEvent {
    public static final int CONTEXT_FOREGROUND = 0;
    public static final int CONTEXT_BACKGROUND_SILENT = 1;
    public static final int CONTEXT_BACKGROUND = 2;

    public final String providerId;
    public final String messageId;
    public final int deliveryContext;
    public final boolean silent;
    public final String title;
    public final String body;
    public final String channelId;
    public final String imageUrl;
    public final String collapseKey;
    public final Map<String, String> data;
    public final long receivedAtMs;

    public PushMessageEvent(
            String providerId,
            String messageId,
            int deliveryContext,
            boolean silent,
            String title,
            String body,
            String channelId,
            String imageUrl,
            String collapseKey,
            Map<String, String> data,
            long receivedAtMs) {
        this.providerId = providerId == null ? "" : providerId;
        this.messageId = messageId == null ? "" : messageId;
        this.deliveryContext = deliveryContext;
        this.silent = silent;
        this.title = title;
        this.body = body;
        this.channelId = channelId;
        this.imageUrl = imageUrl;
        this.collapseKey = collapseKey;
        if (data == null || data.isEmpty()) {
            this.data = Collections.emptyMap();
        } else {
            this.data = Collections.unmodifiableMap(new LinkedHashMap<>(data));
        }
        this.receivedAtMs = receivedAtMs > 0 ? receivedAtMs : System.currentTimeMillis();
    }
}
