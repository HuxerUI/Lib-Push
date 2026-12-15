package org.huxerui.lib.push;

/**
 * Capability flags advertised by an Android {@link PushProvider}.
 */
public final class PushProviderCapabilities {
    public final boolean supportsSilentPush;
    public final boolean supportsUnregister;
    public final boolean requiresNotificationPermissionForToken;

    public PushProviderCapabilities(
            boolean supportsSilentPush,
            boolean supportsUnregister,
            boolean requiresNotificationPermissionForToken) {
        this.supportsSilentPush = supportsSilentPush;
        this.supportsUnregister = supportsUnregister;
        this.requiresNotificationPermissionForToken = requiresNotificationPermissionForToken;
    }

    public static PushProviderCapabilities defaults() {
        return new PushProviderCapabilities(true, true, false);
    }
}
