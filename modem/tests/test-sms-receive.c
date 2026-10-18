/* Copyright (C) 2026 Jolla Mobile Ltd
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
/* Include the implementation, as other modem unit tests do, to inspect the
 * handoff state while driving its real D-Bus calls against a private bus. */
#include "modem/sms-service.c"
#include "src/ring-connection.h"
#include "src/ring-text-channel.h"
#include <telepathy-glib/handle-repo.h>
#include <telepathy-glib/interfaces.h>

#define TOKEN "0123456789012345678901234567890123456789"
#define IFACE "org.ofono.MessageManager"

static DBusConnection *server;
static guint received, replay_calls, ack_calls;
static gboolean retained, old_ofono, fail_replay, fail_ack, emit_on_connect, repeat_during_ack;

static void append_property (DBusMessageIter *dict, const char *name,
    int type, const char *signature, const void *value)
{
  DBusMessageIter entry, variant;

  dbus_message_iter_open_container (dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
  dbus_message_iter_append_basic (&entry, DBUS_TYPE_STRING, &name);
  dbus_message_iter_open_container (&entry, DBUS_TYPE_VARIANT, signature, &variant);
  dbus_message_iter_append_basic (&variant, type, value);
  dbus_message_iter_close_container (&entry, &variant);
  dbus_message_iter_close_container (dict, &entry);
}

static void append_message (DBusMessageIter *iter)
{
  DBusMessageIter dict;
  const char *text = "Received before login", *token = TOKEN, *sender = "+12345";
  dbus_int64_t timestamp = 1792303200;
  dbus_bool_t immediate = FALSE;

  dbus_message_iter_append_basic (iter, DBUS_TYPE_STRING, &text);
  dbus_message_iter_open_container (iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  if (!old_ofono)
    append_property (&dict, "MessageToken", DBUS_TYPE_STRING, "s", &token);
  append_property (&dict, "Sender", DBUS_TYPE_STRING, "s", &sender);
  append_property (&dict, "ReceivedTime", DBUS_TYPE_INT64, "x", &timestamp);
  append_property (&dict, "Immediate", DBUS_TYPE_BOOLEAN, "b", &immediate);
  dbus_message_iter_close_container (iter, &dict);
}

static void live_message (void)
{
  DBusMessage *message = dbus_message_new_signal ("/test", IFACE, "IncomingMessage");
  DBusMessageIter iter;

  dbus_message_iter_init_append (message, &iter);
  append_message (&iter);
  dbus_connection_send (server, message, NULL);
  dbus_message_unref (message);
  dbus_connection_flush (server);
}

static DBusHandlerResult handle_method (DBusConnection *connection,
    DBusMessage *message, void *data)
{
  const char *method = dbus_message_get_member (message);
  DBusMessage *reply;
  DBusMessageIter iter, array, entry;

  if (dbus_message_get_type (message) != DBUS_MESSAGE_TYPE_METHOD_CALL ||
      !dbus_message_has_interface (message, IFACE))
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

  reply = dbus_message_new_method_return (message);
  dbus_message_iter_init_append (reply, &iter);
  if (!strcmp (method, "GetProperties"))
    {
      /* Signal arrives while GetMessages/GetProperties are still pending. */
      if (emit_on_connect)
        live_message ();
      dbus_message_iter_open_container (&iter, DBUS_TYPE_ARRAY, "{sv}", &array);
      dbus_message_iter_close_container (&iter, &array);
    }
  else if (!strcmp (method, "GetMessages"))
    {
      dbus_message_iter_open_container (&iter, DBUS_TYPE_ARRAY, "(oa{sv})", &array);
      dbus_message_iter_close_container (&iter, &array);
    }
  else if (!strcmp (method, "GetIncomingMessages"))
    {
      replay_calls++;
      if (old_ofono || fail_replay)
        {
          dbus_message_unref (reply);
          reply = dbus_message_new_error (message, old_ofono ?
              DBUS_ERROR_UNKNOWN_METHOD : DBUS_ERROR_FAILED, "test failure");
          fail_replay = FALSE;
        }
      else
        {
          dbus_message_iter_open_container (&iter, DBUS_TYPE_ARRAY, "(sa{sv})", &array);
          if (retained)
            {
              dbus_message_iter_open_container (&array, DBUS_TYPE_STRUCT, NULL, &entry);
              append_message (&entry);
              dbus_message_iter_close_container (&array, &entry);
            }
          dbus_message_iter_close_container (&iter, &array);
        }
    }
  else if (!strcmp (method, "AcknowledgeIncomingMessage"))
    {
      const char *token = NULL;

      ack_calls++;
      g_assert (dbus_message_get_args (message, NULL,
          DBUS_TYPE_STRING, &token, DBUS_TYPE_INVALID));
      g_assert_cmpstr (token, ==, TOKEN);
      if (fail_ack)
        {
          dbus_message_unref (reply);
          reply = dbus_message_new_error (message, DBUS_ERROR_FAILED, "test failure");
          fail_ack = FALSE;
        }
      else
        {
          retained = FALSE;
          if (repeat_during_ack)
            {
              repeat_during_ack = FALSE;
              retained = TRUE;
              live_message ();
            }
        }
    }
  else
    g_assert_not_reached ();
  dbus_connection_send (connection, reply, NULL);
  dbus_message_unref (reply);
  return DBUS_HANDLER_RESULT_HANDLED;
}

static void drain (void)
{
  gint64 end = g_get_monotonic_time () + 100000;

  while (g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (NULL, FALSE));
      g_usleep (1000);
    }
}

static void on_received (ModemSMSService *sms, const char *text,
    GHashTable *info, gpointer data)
{
  GValue *value = g_hash_table_lookup (info, "MessageToken");

  g_assert_cmpstr (text, ==, "Received before login");
  if (!old_ofono)
    g_assert_cmpstr (g_value_get_string (value), ==, TOKEN);
  received++;
}

static ModemSMSService *new_service (void)
{
  ModemSMSService *sms = g_object_new (MODEM_TYPE_SMS_SERVICE,
      "object-path", "/test", NULL);

  modem_sms_connect_to_incoming_message (sms, on_received, NULL);
  g_assert (modem_oface_connect (MODEM_OFACE (sms)));
  drain ();
  g_assert (sms->priv->connected);
  return sms;
}

static void reset (void)
{
  received = replay_calls = ack_calls = 0;
  retained = emit_on_connect = TRUE;
  old_ofono = fail_ack = fail_replay = repeat_during_ack = FALSE;
}

static void test_startup_and_ack (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  g_assert_cmpuint (received, ==, 0);
  g_assert_cmpuint (sms->priv->incoming.length, ==, 1);
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (replay_calls, ==, 1);
  g_assert_cmpuint (received, ==, 1); /* buffered live + replay, one delivery */
  g_assert_cmpuint (ack_calls, ==, 0); /* fetching never acknowledges */
  g_assert (retained);
  live_message ();
  drain ();
  g_assert_cmpuint (received, ==, 1);
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_assert_cmpuint (ack_calls, ==, 1);
  g_assert (!retained);
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_assert_cmpuint (ack_calls, ==, 1);
  g_object_unref (sms);
}

static void test_duplicate_after_ack (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  modem_sms_start_receiving (sms);
  drain ();
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_assert (!retained);
  g_assert_cmpuint (ack_calls, ==, 1);

  /* oFono receives the identical PDU again after consumer acknowledgement. */
  retained = TRUE;
  live_message ();
  drain ();
  g_assert_cmpuint (received, ==, 1);
  g_assert_cmpuint (ack_calls, ==, 2);
  g_assert (!retained);
  g_object_unref (sms);
}

static void test_duplicate_during_ack (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  modem_sms_start_receiving (sms);
  drain ();
  repeat_during_ack = TRUE;
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_assert_cmpuint (received, ==, 1);
  g_assert_cmpuint (ack_calls, ==, 2);
  g_assert (!retained);
  g_object_unref (sms);
}

static void test_retry (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  fail_replay = TRUE;
  g_test_expect_message (NULL, G_LOG_LEVEL_WARNING, "*Unable to recover incoming SMS*");
  modem_sms_start_receiving (sms);
  drain ();
  g_test_assert_expected_messages ();
  g_assert_cmpuint (sms->priv->incoming_retry, !=, 0);
  g_source_remove (sms->priv->incoming_retry);
  incoming_replay (sms);
  drain ();
  g_assert_cmpuint (replay_calls, ==, 2);
  g_assert_cmpuint (received, ==, 1);
  fail_ack = TRUE;
  g_test_expect_message (NULL, G_LOG_LEVEL_WARNING, "*Unable to acknowledge incoming SMS*");
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_test_assert_expected_messages ();
  g_assert (retained);
  g_assert_cmpuint (sms->priv->ack_retry, !=, 0);
  g_source_remove (sms->priv->ack_retry);
  incoming_ack_retry (sms);
  drain ();
  g_assert_cmpuint (ack_calls, ==, 2);
  g_assert (!retained);
  g_object_unref (sms);
}

static void test_restart (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (received, ==, 1);
  g_assert (retained);
  g_object_unref (sms);
  emit_on_connect = FALSE;
  sms = new_service ();
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (received, ==, 2); /* same stable token after process loss */
  modem_sms_acknowledge_incoming (sms, TOKEN);
  drain ();
  g_assert (!retained);
  g_object_unref (sms);
}

static void test_legacy (void)
{
  ModemSMSService *sms;

  reset ();
  old_ofono = TRUE;
  sms = new_service ();
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (received, ==, 1);
  g_assert_cmpuint (sms->priv->incoming_retry, ==, 0);
  live_message ();
  drain ();
  g_assert_cmpuint (received, ==, 2);
  modem_sms_acknowledge_incoming (sms, "legacy-client-token");
  g_assert_cmpuint (ack_calls, ==, 0);
  g_object_unref (sms);
}

static void test_disconnect (void)
{
  ModemSMSService *sms;

  reset ();
  sms = new_service ();
  modem_sms_start_receiving (sms);
  modem_oface_disconnect (MODEM_OFACE (sms));
  drain ();
  g_assert_cmpuint (received, ==, 0);
  g_assert_cmpuint (replay_calls, ==, 0);
  g_assert (retained);
  g_object_unref (sms);
}

/* Only modem selection is replaced; channel registration, message mixin and
 * acknowledgement D-Bus calls use their production implementations. */
static ModemSMSService *channel_sms;

ModemOface *__wrap_ring_connection_get_modem_interface (RingConnection *self,
    const char *name)
{
  return !strcmp (name, MODEM_OFACE_SMS) ? MODEM_OFACE (channel_sms) : NULL;
}

static guint channel_pending_id;
static gboolean channel_call_done;

static void channel_received (RingTextChannel *channel, guint id, guint time,
    guint sender, guint type, guint flags, const char *text, gpointer data)
{
  channel_pending_id = id;
}

static void forward_to_channel (ModemSMSService *sms, const char *text,
    GHashTable *info, gpointer data)
{
  ring_text_channel_receive_text (data, TOKEN, text, 1792303200, 1792303200, 1);
}

static void channel_call_reply (DBusGProxy *proxy, DBusGProxyCall *call,
    gpointer data)
{
  GError *error = NULL;

  g_assert (dbus_g_proxy_end_call (proxy, call, &error, G_TYPE_INVALID));
  g_assert_no_error (error);
  channel_call_done = TRUE;
}

static void test_channel_ack (gconstpointer data)
{
  gboolean destroy = GPOINTER_TO_INT (data);
  RingConnection *connection;
  RingTextChannel *channel;
  TpHandleRepoIface *repo;
  TpHandle target;
  DBusGConnection *bus;
  DBusGProxy *proxy;
  gchar *bus_name = NULL, *connection_path = NULL, *path;
  GError *error = NULL;
  GArray *ids;

  reset ();
  channel_sms = new_service ();
  connection = g_object_new (RING_TYPE_CONNECTION, "protocol", "tel", NULL);
  g_assert (tp_base_connection_register (TP_BASE_CONNECTION (connection),
      "ringtest", &bus_name, &connection_path, &error));
  g_assert_no_error (error);
  repo = tp_base_connection_get_handles (TP_BASE_CONNECTION (connection),
      TP_HANDLE_TYPE_CONTACT);
  target = tp_handle_ensure (repo, "+12345", NULL, &error);
  g_assert_no_error (error);
  path = g_strconcat (connection_path, "/SmsTest", NULL);
  channel = g_object_new (RING_TYPE_TEXT_CHANNEL, "connection", connection,
      "object-path", path, "handle", target, "initiator-handle", target,
      "requested", FALSE, NULL);
  g_signal_connect (channel, "received", G_CALLBACK (channel_received), NULL);
  modem_sms_connect_to_incoming_message (channel_sms, forward_to_channel, channel);
  modem_sms_start_receiving (channel_sms);
  drain ();
  g_assert (tp_message_mixin_has_pending_messages (G_OBJECT (channel), NULL));
  g_assert_cmpuint (ack_calls, ==, 0);
  g_assert (retained);

  bus = dbus_g_bus_get (DBUS_BUS_SESSION, &error);
  g_assert_no_error (error);
  /* Closing an unread channel must leave the retained SMS recoverable. */
  proxy = dbus_g_proxy_new_for_name (bus, bus_name, path, TP_IFACE_CHANNEL);
  channel_call_done = FALSE;
  dbus_g_proxy_begin_call (proxy, "Close", channel_call_reply, NULL, NULL,
      G_TYPE_INVALID);
  drain ();
  g_assert (channel_call_done);
  g_assert (retained);
  g_assert_cmpuint (ack_calls, ==, 0);
  g_object_unref (proxy);

  proxy = dbus_g_proxy_new_for_name (bus, bus_name, path, destroy ?
      TP_IFACE_CHANNEL_INTERFACE_DESTROYABLE : TP_IFACE_CHANNEL_TYPE_TEXT);
  channel_call_done = FALSE;
  if (destroy)
    dbus_g_proxy_begin_call (proxy, "Destroy", channel_call_reply, NULL, NULL,
        G_TYPE_INVALID);
  else
    {
      ids = g_array_new (FALSE, FALSE, sizeof (guint));
      g_array_append_val (ids, channel_pending_id);
      dbus_g_proxy_begin_call (proxy, "AcknowledgePendingMessages",
          channel_call_reply, NULL, NULL, DBUS_TYPE_G_UINT_ARRAY, ids,
          G_TYPE_INVALID);
      g_array_free (ids, TRUE);
    }
  drain ();
  g_assert (channel_call_done);
  g_assert_cmpuint (ack_calls, ==, 1);
  g_assert (!retained);
  g_assert (!tp_message_mixin_has_pending_messages (G_OBJECT (channel), NULL));
  g_object_unref (proxy);
  dbus_g_connection_unref (bus);
  modem_oface_disconnect (MODEM_OFACE (channel_sms));
  g_object_unref (channel_sms);
  channel_sms = NULL;
  g_object_unref (channel);
  tp_handle_unref (repo, target);
  g_object_unref (connection);
  g_free (path);
  g_free (connection_path);
  g_free (bus_name);
}

int main (int argc, char **argv)
{
  DBusError error = DBUS_ERROR_INIT;
  int result;

  g_type_init ();
  g_test_init (&argc, &argv, NULL);
  /* Run through with-session-bus.sh --session --also-for-system. */
  g_assert (g_getenv ("DBUS_SYSTEM_BUS_ADDRESS"));
  server = dbus_bus_get_private (DBUS_BUS_SYSTEM, &error);
  g_assert (server);
  dbus_connection_set_exit_on_disconnect (server, FALSE);
  dbus_connection_setup_with_g_main (server, NULL);
  g_assert_cmpint (dbus_bus_request_name (server, "org.ofono", 0, &error),
      ==, DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
  dbus_connection_add_filter (server, handle_method, NULL, NULL);
  g_test_add_func ("/sms-receive/startup-and-ack", test_startup_and_ack);
  g_test_add_func ("/sms-receive/duplicate-after-ack", test_duplicate_after_ack);
  g_test_add_func ("/sms-receive/duplicate-during-ack", test_duplicate_during_ack);
  g_test_add_func ("/sms-receive/retry", test_retry);
  g_test_add_func ("/sms-receive/restart", test_restart);
  g_test_add_func ("/sms-receive/legacy", test_legacy);
  g_test_add_func ("/sms-receive/disconnect", test_disconnect);
  g_test_add_data_func ("/sms-receive/channel-ack", GINT_TO_POINTER (FALSE),
      test_channel_ack);
  g_test_add_data_func ("/sms-receive/channel-destroy", GINT_TO_POINTER (TRUE),
      test_channel_ack);
  result = g_test_run ();
  dbus_connection_close (server);
  dbus_connection_unref (server);
  return result;
}
