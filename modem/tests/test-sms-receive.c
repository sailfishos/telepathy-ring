/* Copyright (C) 2026 Jolla Mobile Ltd
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
/* Exercise the existing oFono signals on a private bus, holding initialization
 * replies so incoming messages arrive before the service becomes connected. */
#include "modem/sms-service.c"

#define IFACE "org.ofono.MessageManager"

static DBusConnection *server;
static DBusMessage *properties_request;
static GPtrArray *delivered;
static guint unexpected_calls;
static gboolean stop_on_receive;

static void append_string (DBusMessageIter *dict, const char *name,
    const char *value)
{
  DBusMessageIter entry, variant;

  dbus_message_iter_open_container (dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
  dbus_message_iter_append_basic (&entry, DBUS_TYPE_STRING, &name);
  dbus_message_iter_open_container (&entry, DBUS_TYPE_VARIANT, "s", &variant);
  dbus_message_iter_append_basic (&variant, DBUS_TYPE_STRING, &value);
  dbus_message_iter_close_container (&entry, &variant);
  dbus_message_iter_close_container (dict, &entry);
}

static void send_message (const char *text, gboolean immediate)
{
  DBusMessage *message = dbus_message_new_signal ("/test", IFACE,
      immediate ? "ImmediateMessage" : "IncomingMessage");
  DBusMessageIter iter, dict;

  dbus_message_iter_init_append (message, &iter);
  dbus_message_iter_append_basic (&iter, DBUS_TYPE_STRING, &text);
  dbus_message_iter_open_container (&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  append_string (&dict, "Sender", "+12345");
  append_string (&dict, "SentTime", "2026-10-18T12:00:00+0000");
  append_string (&dict, "LocalSentTime", "2026-10-18T14:00:00+0200");
  dbus_message_iter_close_container (&iter, &dict);
  dbus_connection_send (server, message, NULL);
  dbus_message_unref (message);
  dbus_connection_flush (server);
}

static void reply_empty_array (DBusMessage *request, const char *signature)
{
  DBusMessage *reply = dbus_message_new_method_return (request);
  DBusMessageIter iter, array;

  dbus_message_iter_init_append (reply, &iter);
  dbus_message_iter_open_container (&iter, DBUS_TYPE_ARRAY, signature, &array);
  dbus_message_iter_close_container (&iter, &array);
  dbus_connection_send (server, reply, NULL);
  dbus_message_unref (reply);
  dbus_connection_flush (server);
}

static DBusHandlerResult handle_method (DBusConnection *connection,
    DBusMessage *message, void *data)
{
  if (dbus_message_get_type (message) != DBUS_MESSAGE_TYPE_METHOD_CALL ||
      !dbus_message_has_interface (message, IFACE))
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

  if (dbus_message_has_member (message, "GetProperties"))
    {
      g_assert (!properties_request);
      properties_request = dbus_message_ref (message);
    }
  else if (dbus_message_has_member (message, "GetMessages"))
    reply_empty_array (message, "(oa{sv})"); /* existing outgoing queue */
  else
    {
      DBusMessage *reply = dbus_message_new_error (message,
          DBUS_ERROR_UNKNOWN_METHOD, "Only the existing oFono API is supported");
      unexpected_calls++;
      dbus_connection_send (server, reply, NULL);
      dbus_message_unref (reply);
    }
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

static void received (ModemSMSService *sms, const char *text,
    GHashTable *info, gpointer data)
{
  const char *kind = data;

  g_assert_cmpstr (g_value_get_string (g_hash_table_lookup (info, "Sender")),
      ==, "+12345");
  g_assert_cmpstr (g_value_get_string (g_hash_table_lookup (info, "SentTime")),
      ==, "2026-10-18T12:00:00+0000");
  g_assert_cmpstr (g_value_get_string (g_hash_table_lookup (info, "LocalSentTime")),
      ==, "2026-10-18T14:00:00+0200");
  g_ptr_array_add (delivered, g_strdup_printf ("%s:%s", kind, text));
  if (stop_on_receive)
    modem_sms_stop_receiving (sms);
}

static void attach_handlers (ModemSMSService *sms)
{
  modem_sms_connect_to_incoming_message (sms, received, "normal");
  modem_sms_connect_to_immediate_message (sms, received, "flash");
}

static ModemSMSService *begin_service (void)
{
  ModemSMSService *sms;

  g_assert (!properties_request);
  unexpected_calls = 0;
  stop_on_receive = FALSE;
  g_ptr_array_set_size (delivered, 0);
  sms = g_object_new (MODEM_TYPE_SMS_SERVICE, "object-path", "/test", NULL);
  g_assert (modem_oface_connect (MODEM_OFACE (sms)));
  drain ();
  g_assert (properties_request);
  g_assert (!modem_oface_is_connected (MODEM_OFACE (sms)));
  return sms;
}

static void finish_connect (ModemSMSService *sms)
{
  reply_empty_array (properties_request, "{sv}");
  dbus_message_unref (properties_request);
  properties_request = NULL;
  drain ();
  g_assert (modem_oface_is_connected (MODEM_OFACE (sms)));
}

static void finish_service (ModemSMSService *sms)
{
  g_object_unref (sms);
  drain ();
  g_assert_cmpuint (unexpected_calls, ==, 0);
  g_assert (!properties_request);
}

static void test_startup (void)
{
  ModemSMSService *sms = begin_service ();

  /* No text manager yet; both signals arrive while GetProperties is pending. */
  send_message ("first", FALSE);
  send_message ("second", TRUE);
  drain ();
  g_assert_cmpuint (sms->priv->incoming.length, ==, 2);
  finish_connect (sms);
  send_message ("third", FALSE); /* connected, but the manager is still absent */
  drain ();
  g_assert_cmpuint (delivered->len, ==, 0);
  attach_handlers (sms);
  modem_sms_start_receiving (sms);
  modem_sms_start_receiving (sms); /* repeated readiness must not duplicate */
  drain ();
  g_assert_cmpuint (delivered->len, ==, 3);
  g_assert_cmpstr (delivered->pdata[0], ==, "normal:first");
  g_assert_cmpstr (delivered->pdata[1], ==, "flash:second");
  g_assert_cmpstr (delivered->pdata[2], ==, "normal:third");
  g_assert_cmpuint (sms->priv->incoming.length, ==, 0);
  send_message ("third", FALSE); /* equal text can be a separate legitimate SMS */
  drain ();
  g_assert_cmpuint (delivered->len, ==, 4);
  finish_service (sms);
}

static void test_ready_before_connected (void)
{
  ModemSMSService *sms = begin_service ();

  attach_handlers (sms);
  modem_sms_start_receiving (sms);
  send_message ("early", FALSE);
  drain ();
  g_assert_cmpuint (delivered->len, ==, 0);
  finish_connect (sms);
  g_assert_cmpuint (delivered->len, ==, 1);
  finish_service (sms);
}

static void test_stop_during_flush (void)
{
  ModemSMSService *sms = begin_service ();

  attach_handlers (sms);
  send_message ("first", FALSE);
  send_message ("second", TRUE);
  drain ();
  finish_connect (sms);
  stop_on_receive = TRUE;
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (delivered->len, ==, 1);
  g_assert_cmpuint (sms->priv->incoming.length, ==, 1);
  stop_on_receive = FALSE;
  modem_sms_start_receiving (sms);
  drain ();
  g_assert_cmpuint (delivered->len, ==, 2);
  g_assert_cmpstr (delivered->pdata[1], ==, "flash:second");
  finish_service (sms);
}

static void test_disconnect_before_flush (void)
{
  ModemSMSService *sms = begin_service ();

  attach_handlers (sms);
  send_message ("pending", FALSE);
  drain ();
  finish_connect (sms);
  modem_sms_start_receiving (sms);
  g_assert_cmpuint (sms->priv->incoming_idle, !=, 0);
  modem_oface_disconnect (MODEM_OFACE (sms));
  drain ();
  g_assert_cmpuint (delivered->len, ==, 0);
  g_assert_cmpuint (sms->priv->incoming_idle, ==, 0);
  finish_service (sms);
}

static void test_dispose_before_flush (void)
{
  ModemSMSService *sms = begin_service ();
  gpointer weak = sms;

  attach_handlers (sms);
  send_message ("pending", FALSE);
  drain ();
  finish_connect (sms);
  modem_sms_start_receiving (sms);
  g_object_add_weak_pointer (G_OBJECT (sms), &weak);
  finish_service (sms);
  g_assert (!weak);
  g_assert_cmpuint (delivered->len, ==, 0);
}

int main (int argc, char **argv)
{
  DBusError error = DBUS_ERROR_INIT;
  int result;

  g_type_init ();
  g_test_init (&argc, &argv, NULL);
  g_assert (g_getenv ("DBUS_SYSTEM_BUS_ADDRESS"));
  server = dbus_bus_get_private (DBUS_BUS_SYSTEM, &error);
  g_assert (server);
  dbus_connection_set_exit_on_disconnect (server, FALSE);
  dbus_connection_setup_with_g_main (server, NULL);
  g_assert_cmpint (dbus_bus_request_name (server, "org.ofono", 0, &error),
      ==, DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
  dbus_connection_add_filter (server, handle_method, NULL, NULL);
  delivered = g_ptr_array_new_with_free_func (g_free);
  g_test_add_func ("/sms-receive/startup", test_startup);
  g_test_add_func ("/sms-receive/ready-before-connected", test_ready_before_connected);
  g_test_add_func ("/sms-receive/stop-during-flush", test_stop_during_flush);
  g_test_add_func ("/sms-receive/disconnect-before-flush", test_disconnect_before_flush);
  g_test_add_func ("/sms-receive/dispose-before-flush", test_dispose_before_flush);
  result = g_test_run ();
  g_ptr_array_free (delivered, TRUE);
  dbus_connection_close (server);
  dbus_connection_unref (server);
  return result;
}
