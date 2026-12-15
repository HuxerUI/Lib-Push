package org.huxerui.lib.push.fcm;

import org.huxerui.lib.push.PushProviderCapabilities;
import org.junit.Test;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

public class FcmPushProviderTest {

    @Test
    public void exposesCanonicalMetadataAndCapabilities() {
        FcmPushProvider provider = new FcmPushProvider();
        assertEquals("fcm", provider.getProviderId());
        assertEquals(50, provider.getPriority());
        PushProviderCapabilities caps = provider.getCapabilities();
        assertNotNull(caps);
        assertTrue(caps.supportsSilentPush);
        assertTrue(caps.supportsUnregister);
        assertFalse(caps.requiresNotificationPermissionForToken);
    }

    @Test
    public void filtersReservedFcmPayloadKeys() {
        assertTrue(FcmPushProvider.isReservedFcmKey("google.message_id"));
        assertTrue(FcmPushProvider.isReservedFcmKey("gcm.notification.title"));
        assertTrue(FcmPushProvider.isReservedFcmKey("from"));
        assertTrue(FcmPushProvider.isReservedFcmKey("collapse_key"));
        assertFalse(FcmPushProvider.isReservedFcmKey("route"));
        assertFalse(FcmPushProvider.isReservedFcmKey("order_id"));
        assertNull(new FcmPushProvider().parseLaunchIntent(null));
    }
}
