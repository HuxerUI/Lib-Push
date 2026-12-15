-keep class org.huxerui.lib.push.PushBridge { *; }
-keep class org.huxerui.lib.push.PushProviderRegistry { *; }
-keep class org.huxerui.lib.push.PushProvider { *; }
-keep class org.huxerui.lib.push.PushProviderCapabilities { *; }
-keep class org.huxerui.lib.push.PushTokenResult { *; }
-keep class org.huxerui.lib.push.PushMessageEvent { *; }
-keep class org.huxerui.lib.push.PushOpenEvent { *; }
-keep class * implements org.huxerui.lib.push.PushProvider {
    public <init>();
}
