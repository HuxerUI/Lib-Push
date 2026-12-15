package org.huxerui.lib.push;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Immutable device registration token emitted by an Android {@link PushProvider}.
 */
public final class PushTokenResult {
    public final String providerId;
    public final String token;
    public final Map<String, String> metadata;
    public final long obtainedAtMs;

    public PushTokenResult(String providerId, String token, Map<String, String> metadata) {
        this(providerId, token, metadata, System.currentTimeMillis());
    }

    public PushTokenResult(String providerId, String token, Map<String, String> metadata, long obtainedAtMs) {
        this.providerId = providerId == null ? "" : providerId;
        this.token = token == null ? "" : token;
        if (metadata == null || metadata.isEmpty()) {
            this.metadata = Collections.emptyMap();
        } else {
            this.metadata = Collections.unmodifiableMap(new LinkedHashMap<>(metadata));
        }
        this.obtainedAtMs = obtainedAtMs;
    }
}
