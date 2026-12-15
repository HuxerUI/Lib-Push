// Reference Service Worker bridge for HuxerUI::Push Web Push.
// Copy or import this script at your web app's Service Worker root and pass its URL via InstallOptions::web.

const HUXERUI_PUSH_CHANNEL = "huxerui_push";

function broadcastToClients(payload) {
  try {
    if (typeof BroadcastChannel === "function") {
      const channel = new BroadcastChannel(HUXERUI_PUSH_CHANNEL);
      channel.postMessage(payload);
      channel.close();
    }
  } catch (_) {}

  return self.clients.matchAll({ type: "window", includeUncontrolled: true }).then((clients) => {
    for (const client of clients) {
      client.postMessage(payload);
    }
  });
}

self.addEventListener("push", (event) => {
  let payload = {};
  if (event.data) {
    try {
      payload = event.data.json();
    } catch (_) {
      payload = { body: event.data.text() };
    }
  }

  const title = typeof payload.title === "string" ? payload.title : "Notification";
  const body = typeof payload.body === "string" ? payload.body : "";
  const messageId = typeof payload.message_id === "string" ? payload.message_id : "";
  const data = payload.data && typeof payload.data === "object" ? payload.data : {};

  event.waitUntil(
    Promise.all([
      self.registration.showNotification(title, {
        body: body,
        data: { message_id: messageId, title: title, body: body, data: data },
      }),
      broadcastToClients({
        type: "huxerui_push_message",
        message_id: messageId,
        silent: false,
        title: title,
        body: body,
        data: data,
      }),
    ])
  );
});

self.addEventListener("notificationclick", (event) => {
  event.notification.close();
  const raw = event.notification.data || {};
  const openPayload = {
    type: "huxerui_push_open",
    message_id: typeof raw.message_id === "string" ? raw.message_id : "",
    action_id: event.action || "",
    cold_start: false,
    title: typeof raw.title === "string" ? raw.title : "",
    body: typeof raw.body === "string" ? raw.body : "",
    data: raw.data && typeof raw.data === "object" ? raw.data : {},
  };

  event.waitUntil(
    self.clients.matchAll({ type: "window", includeUncontrolled: true }).then((clients) => {
      for (const client of clients) {
        if ("focus" in client) {
          client.focus();
        }
        client.postMessage(openPayload);
        return;
      }
      if (self.clients.openWindow) {
        openPayload.cold_start = true;
        return self.clients.openWindow("/").then((opened) => {
          if (opened) {
            opened.postMessage(openPayload);
          }
        });
      }
    })
  );
});
