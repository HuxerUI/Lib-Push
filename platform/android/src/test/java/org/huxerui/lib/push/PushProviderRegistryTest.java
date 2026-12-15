package org.huxerui.lib.push;

import android.content.Context;
import android.content.Intent;

import org.junit.Before;
import org.junit.Test;

import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

public class PushProviderRegistryTest {

    private static final class StubProvider implements PushProvider {
        final String id;
        final String name;
        final int priority;
        final boolean supported;
        final AtomicInteger registerCalls = new AtomicInteger();
        final PushOpenEvent parsedEvent;

        StubProvider(String id, String name, int priority, boolean supported, PushOpenEvent parsedEvent) {
            this.id = id;
            this.name = name;
            this.priority = priority;
            this.supported = supported;
            this.parsedEvent = parsedEvent;
        }

        @Override
        public String getProviderId() {
            return id;
        }

        @Override
        public String getDisplayName() {
            return name;
        }

        @Override
        public int getPriority() {
            return priority;
        }

        @Override
        public PushProviderCapabilities getCapabilities() {
            return PushProviderCapabilities.defaults();
        }

        @Override
        public boolean isSupported(Context appContext) {
            return supported;
        }

        @Override
        public void register(Context appContext, Map<String, String> options, TokenCallback callback) {
            registerCalls.incrementAndGet();
            callback.onSuccess(new PushTokenResult(id, id + "_token_123", Collections.<String, String>emptyMap()));
        }

        @Override
        public void unregister(Context appContext, CompletionCallback callback) {
            callback.onSuccess();
        }

        @Override
        public PushOpenEvent parseLaunchIntent(Intent intent) {
            return parsedEvent;
        }
    }

    @Before
    public void setUp() {
        PushProviderRegistry.clearForTesting();
    }

    @Test
    public void selectsHighestPrioritySupportedProviderWithoutInitializingSdk() {
        StubProvider fcm = new StubProvider("fcm", "FCM", 50, true, null);
        StubProvider hms = new StubProvider("hms", "Huawei HMS", 100, true, null);
        StubProvider unsupportedXiaomi = new StubProvider("mipush", "Xiaomi MiPush", 120, false, null);

        PushProviderRegistry.registerProvider(fcm);
        PushProviderRegistry.registerProvider(hms);
        PushProviderRegistry.registerProvider(unsupportedXiaomi);

        List<PushProvider> listed = PushProviderRegistry.listProviders(getClass().getClassLoader());
        assertEquals(3, listed.size());
        assertEquals("mipush", listed.get(0).getProviderId());
        assertEquals("hms", listed.get(1).getProviderId());
        assertEquals("fcm", listed.get(2).getProviderId());

        PushProvider selected = PushProviderRegistry.selectBestProvider(null);
        assertNotNull(selected);
        assertEquals("hms", selected.getProviderId());
        assertEquals(0, hms.registerCalls.get());
        assertEquals(0, fcm.registerCalls.get());
        assertEquals(0, unsupportedXiaomi.registerCalls.get());
    }

    @Test
    public void returnsNullWhenNoProviderSupportsDevice() {
        StubProvider fcm = new StubProvider("fcm", "FCM", 50, false, null);
        PushProviderRegistry.registerProvider(fcm);

        assertNull(PushProviderRegistry.selectBestProvider(null));
    }

    @Test
    public void delegatesLaunchIntentParsingInPriorityOrder() {
        PushOpenEvent expected = new PushOpenEvent(
                "hms",
                "hms-msg-9",
                "",
                false,
                "Order Ready",
                "Tap to inspect",
                Collections.singletonMap("route", "/orders/9"),
                1700000000000L);
        StubProvider hms = new StubProvider("hms", "Huawei HMS", 100, true, expected);
        StubProvider fcm = new StubProvider("fcm", "FCM", 50, true, null);

        PushProviderRegistry.registerProvider(fcm);
        PushProviderRegistry.registerProvider(hms);

        PushOpenEvent parsed = PushProviderRegistry.parseLaunchIntent(null, new Intent());
        assertNotNull(parsed);
        assertEquals("hms", parsed.providerId);
        assertEquals("hms-msg-9", parsed.messageId);
        assertEquals("/orders/9", parsed.data.get("route"));

        PushOpenEvent cold = parsed.withColdStart(true);
        assertTrue(cold.coldStart);
        assertEquals("hms-msg-9", cold.messageId);
    }
}
