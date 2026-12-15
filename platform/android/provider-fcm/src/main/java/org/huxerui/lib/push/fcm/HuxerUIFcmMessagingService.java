package org.huxerui.lib.push.fcm;

import com.google.firebase.messaging.FirebaseMessagingService;
import com.google.firebase.messaging.RemoteMessage;

import org.huxerui.lib.push.PushMessageEvent;
import org.huxerui.lib.push.PushProviderRegistry;
import org.huxerui.lib.push.PushTokenResult;

import java.util.Collections;
import java.util.Map;

/**
 * Firebase Messaging service forwarding token refreshes and incoming FCM messages into {@link PushProviderRegistry}.
 */
public final class HuxerUIFcmMessagingService extends FirebaseMessagingService {

    @Override
    public void onNewToken(String token) {
        if (token == null || token.isEmpty()) {
            return;
        }
        PushProviderRegistry.onTokenRefreshed(
                new PushTokenResult(FcmPushProvider.PROVIDER_ID, token, Collections.<String, String>emptyMap()));
    }

    @Override
    public void onMessageReceived(RemoteMessage remoteMessage) {
        if (remoteMessage == null) {
            return;
        }
        RemoteMessage.Notification notification = remoteMessage.getNotification();
        boolean isSilent = notification == null;
        String title = notification != null ? notification.getTitle() : null;
        String body = notification != null ? notification.getBody() : null;
        String channelId = notification != null ? notification.getChannelId() : null;
        String imageUrl = (notification != null && notification.getImageUrl() != null)
                ? notification.getImageUrl().toString()
                : null;
        Map<String, String> data = remoteMessage.getData();
        PushMessageEvent event = new PushMessageEvent(
                FcmPushProvider.PROVIDER_ID,
                remoteMessage.getMessageId(),
                isSilent ? PushMessageEvent.CONTEXT_BACKGROUND_SILENT : PushMessageEvent.CONTEXT_FOREGROUND,
                isSilent,
                title,
                body,
                channelId,
                imageUrl,
                remoteMessage.getCollapseKey(),
                data,
                remoteMessage.getSentTime());
        PushProviderRegistry.onMessageReceived(event);
    }
}
