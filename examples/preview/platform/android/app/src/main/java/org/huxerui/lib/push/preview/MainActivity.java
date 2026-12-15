package org.huxerui.lib.push.preview;

import android.content.Intent;

import org.huxerui.HuxerUIActivity;
import org.huxerui.lib.push.PushBridge;

public final class MainActivity extends HuxerUIActivity {
    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        PushBridge.handleNewIntent(this, intent);
    }
}
