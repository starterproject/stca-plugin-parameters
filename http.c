/*
 * Copyright (C) 2026 Christian Brunello <brncrs@gmail.com>
 *
 * This library is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library.  If not, see
 * <https://www.gnu.org/licenses/>.
*/

#include "http.h"

#include <string.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <gio/gio.h>

#define LOGI(msg...) g_log("parameters", G_LOG_LEVEL_INFO, msg)
#define LOGW(msg...) g_log("parameters", G_LOG_LEVEL_WARNING, msg)

struct ParamHttp
{
  SoupServer *server;
  GPtrArray *defs;		/* unowned */
  GHashTable *defs_by_name;	/* unowned */
  ParamStore *store;		/* unowned */
  ParamEmitFunc emit_cb;
  gpointer emit_data;
};

static void
add_param_object (JsonBuilder * builder, const ParamDef * def, gdouble value)
{
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "value");
  json_builder_add_double_value (builder, value);
  json_builder_set_member_name (builder, "description");
  json_builder_add_string_value (builder,
				 def->description ? def->description : "");
  json_builder_end_object (builder);
}

static gchar *
param_to_json (const ParamDef * def, gdouble value)
{
  JsonBuilder *builder;
  JsonGenerator *gen;
  JsonNode *root;
  gchar *text;

  builder = json_builder_new ();
  add_param_object (builder, def, value);
  root = json_builder_get_root (builder);
  gen = json_generator_new ();
  json_generator_set_root (gen, root);
  text = json_generator_to_data (gen, NULL);

  json_node_unref (root);
  g_object_unref (gen);
  g_object_unref (builder);
  return text;
}

static gchar *
params_to_json (ParamHttp * self)
{
  JsonBuilder *builder;
  JsonGenerator *gen;
  JsonNode *root;
  gchar *text;
  guint i;

  builder = json_builder_new ();
  json_builder_begin_object (builder);

  for (i = 0; i < self->defs->len; i++)
    {
      ParamDef *def = g_ptr_array_index (self->defs, i);
      gdouble value = def->default_value;
      GError *error = NULL;

      if (!param_store_get (self->store, def->name, &value, &error))
	{
	  LOGW ("get `%s' failed: %s", def->name, error->message);
	  g_clear_error (&error);
	  value = def->default_value;
	}

      json_builder_set_member_name (builder, def->name);
      add_param_object (builder, def, value);
    }

  json_builder_end_object (builder);
  root = json_builder_get_root (builder);
  gen = json_generator_new ();
  json_generator_set_root (gen, root);
  text = json_generator_to_data (gen, NULL);

  json_node_unref (root);
  g_object_unref (gen);
  g_object_unref (builder);
  return text;
}

static gboolean
parse_value_object (const gchar * body, gsize len, gdouble * out,
		    GError ** error)
{
  JsonParser *parser;
  JsonNode *root;
  JsonObject *obj;
  JsonNode *node;
  gboolean ok = FALSE;

  parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, body, (gssize) len, error))
    {
      g_object_unref (parser);
      return FALSE;
    }

  root = json_parser_get_root (parser);
  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "body must be a JSON object with a numeric `value'");
      g_object_unref (parser);
      return FALSE;
    }

  obj = json_node_get_object (root);
  node = json_object_get_member (obj, "value");
  if (node != NULL && JSON_NODE_HOLDS_VALUE (node))
    {
      *out = json_node_get_double (node);
      ok = TRUE;
    }
  else
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "body must contain a numeric `value' field");
    }

  g_object_unref (parser);
  return ok;
}

/* gchar* → gdouble* */
static GHashTable *
parse_bulk_values (const gchar * body, gsize len, GError ** error)
{
  JsonParser *parser;
  JsonNode *root;
  JsonObject *obj;
  GHashTable *table;
  GList *members;
  GList *l;

  parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, body, (gssize) len, error))
    {
      g_object_unref (parser);
      return NULL;
    }

  root = json_parser_get_root (parser);
  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "body must be a JSON object of { \"value\": number }");
      g_object_unref (parser);
      return NULL;
    }

  obj = json_node_get_object (root);
  table = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  members = json_object_get_members (obj);

  for (l = members; l != NULL; l = l->next)
    {
      const gchar *name = l->data;
      JsonNode *node = json_object_get_member (obj, name);
      JsonObject *inner;
      JsonNode *value_node;
      gdouble *boxed;

      if (node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
	{
	  g_set_error (error,
		       G_IO_ERROR,
		       G_IO_ERROR_INVALID_DATA,
		       "member `%s' must be an object with `value'", name);
	  g_list_free (members);
	  g_hash_table_unref (table);
	  g_object_unref (parser);
	  return NULL;
	}

      inner = json_node_get_object (node);
      value_node = json_object_get_member (inner, "value");
      if (value_node == NULL || !JSON_NODE_HOLDS_VALUE (value_node))
	{
	  g_set_error (error,
		       G_IO_ERROR,
		       G_IO_ERROR_INVALID_DATA,
		       "member `%s' must contain a numeric `value'", name);
	  g_list_free (members);
	  g_hash_table_unref (table);
	  g_object_unref (parser);
	  return NULL;
	}

      boxed = g_new (gdouble, 1);
      *boxed = json_node_get_double (value_node);
      g_hash_table_insert (table, g_strdup (name), boxed);
    }

  g_list_free (members);
  g_object_unref (parser);
  return table;
}

#ifdef HAVE_LIBSOUP_3

static void
set_json_response (SoupServerMessage * msg, guint status, const gchar * json)
{
  SoupMessageHeaders *headers =
    soup_server_message_get_response_headers (msg);

  soup_server_message_set_status (msg, status, NULL);
  soup_message_headers_replace (headers, "Content-Type", "application/json");
  soup_server_message_set_response (msg, "application/json",
				    SOUP_MEMORY_COPY,
				    json ? json : "{}",
				    json ? strlen (json) : 2);
}

static void
handle_request (SoupServer * server,
		SoupServerMessage * msg,
		const char *path, GHashTable * query, gpointer user_data)
{
  ParamHttp *self = user_data;
  const char *method = soup_server_message_get_method (msg);
  SoupMessageBody *req_body;
  const gchar *body_data = NULL;
  gsize body_len = 0;

  (void) server;
  (void) query;

  req_body = soup_server_message_get_request_body (msg);
  if (req_body != NULL)
    {
      soup_message_body_flatten (req_body);
      body_data = req_body->data;
      body_len = req_body->length;
    }

  if (g_strcmp0 (path, "/params") == 0 && g_strcmp0 (method, "GET") == 0)
    {
      gchar *json = params_to_json (self);
      set_json_response (msg, 200, json);
      g_free (json);
      return;
    }

  if (g_str_has_prefix (path, "/params/") && g_strcmp0 (method, "GET") == 0)
    {
      const gchar *key = path + strlen ("/params/");
      ParamDef *def;
      gdouble value;
      GError *error = NULL;
      gchar *json;

      if (*key == '\0')
	{
	  set_json_response (msg, 404, "{\"error\":\"missing key\"}");
	  return;
	}

      def = g_hash_table_lookup (self->defs_by_name, key);
      if (def == NULL)
	{
	  set_json_response (msg, 404, "{\"error\":\"not found\"}");
	  return;
	}

      if (!param_store_get (self->store, key, &value, &error))
	{
	  value = def->default_value;
	  g_clear_error (&error);
	}

      json = param_to_json (def, value);
      set_json_response (msg, 200, json);
      g_free (json);
      return;
    }

  if (g_strcmp0 (path, "/params") == 0
      && (g_strcmp0 (method, "PUT") == 0 || g_strcmp0 (method, "POST") == 0))
    {
      GError *error = NULL;
      GHashTable *table;
      GHashTableIter iter;
      gpointer key;
      gpointer val;

      table =
	parse_bulk_values (body_data ? body_data : "", body_len, &error);
      if (table == NULL)
	{
	  set_json_response (msg, 400, "{\"error\":\"invalid JSON object\"}");
	  g_clear_error (&error);
	  return;
	}

      g_hash_table_iter_init (&iter, table);
      while (g_hash_table_iter_next (&iter, &key, NULL))
	{
	  if (g_hash_table_lookup (self->defs_by_name, key) == NULL)
	    {
	      set_json_response (msg, 404, "{\"error\":\"not found\"}");
	      g_hash_table_unref (table);
	      return;
	    }
	}

      g_hash_table_iter_init (&iter, table);
      while (g_hash_table_iter_next (&iter, &key, &val))
	{
	  const gdouble *boxed = val;

	  if (!param_store_set (self->store, key, *boxed, &error))
	    {
	      set_json_response (msg, 500, "{\"error\":\"write failed\"}");
	      g_clear_error (&error);
	      g_hash_table_unref (table);
	      return;
	    }
	}

      g_hash_table_unref (table);
      if (self->emit_cb != NULL)
	self->emit_cb (self->emit_data);

      {
	gchar *json = params_to_json (self);
	set_json_response (msg, 200, json);
	g_free (json);
      }
      return;
    }

  if (g_str_has_prefix (path, "/params/")
      && (g_strcmp0 (method, "PUT") == 0 || g_strcmp0 (method, "POST") == 0))
    {
      const gchar *key = path + strlen ("/params/");
      ParamDef *def;
      gdouble value = 0.0;
      GError *error = NULL;
      gchar *json;

      if (*key == '\0')
	{
	  set_json_response (msg, 400, "{\"error\":\"missing key\"}");
	  return;
	}

      def = g_hash_table_lookup (self->defs_by_name, key);
      if (def == NULL)
	{
	  set_json_response (msg, 404, "{\"error\":\"not found\"}");
	  return;
	}

      if (!parse_value_object
	  (body_data ? body_data : "", body_len, &value, &error))
	{
	  set_json_response (msg, 400, "{\"error\":\"invalid JSON object\"}");
	  g_clear_error (&error);
	  return;
	}

      if (!param_store_set (self->store, key, value, &error))
	{
	  set_json_response (msg, 500, "{\"error\":\"write failed\"}");
	  g_clear_error (&error);
	  return;
	}

      if (self->emit_cb != NULL)
	self->emit_cb (self->emit_data);

      json = param_to_json (def, value);
      set_json_response (msg, 200, json);
      g_free (json);
      return;
    }

  set_json_response (msg, 404, "{\"error\":\"not found\"}");
}

ParamHttp *
param_http_start (const gchar * listen_address,
		  guint listen_port,
		  GPtrArray * defs,
		  GHashTable * defs_by_name,
		  ParamStore * store,
		  ParamEmitFunc emit_cb, gpointer emit_data, GError ** error)
{
  ParamHttp *self;
  SoupServer *server;
  GSocketAddress *addr;
  GError *local_error = NULL;

  g_return_val_if_fail (listen_address != NULL, NULL);
  g_return_val_if_fail (defs != NULL, NULL);
  g_return_val_if_fail (defs_by_name != NULL, NULL);
  g_return_val_if_fail (store != NULL, NULL);

  server = soup_server_new ("server-header", "stca-plugin-parameters", NULL);

  addr = g_inet_socket_address_new_from_string (listen_address, listen_port);
  if (addr == NULL)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "invalid listen-address `%s'", listen_address);
      g_object_unref (server);
      return NULL;
    }

  if (!soup_server_listen (server, addr, 0, &local_error))
    {
      g_propagate_error (error, local_error);
      g_object_unref (addr);
      g_object_unref (server);
      return NULL;
    }

  g_object_unref (addr);

  self = g_new0 (ParamHttp, 1);
  self->server = server;
  self->defs = defs;
  self->defs_by_name = defs_by_name;
  self->store = store;
  self->emit_cb = emit_cb;
  self->emit_data = emit_data;

  soup_server_add_handler (server, NULL, handle_request, self, NULL);

  LOGI ("parameters HTTP listening on %s:%u", listen_address, listen_port);
  return self;
}

void
param_http_stop (ParamHttp * http)
{
  if (http == NULL)
    return;

  if (http->server != NULL)
    {
      soup_server_disconnect (http->server);
      g_clear_object (&http->server);
    }

  g_free (http);
  LOGI ("parameters HTTP stopped");
}

#else /* libsoup-2.4 */

static void
set_json_response2 (SoupMessage * msg, guint status, const gchar * json)
{
  soup_message_set_status (msg, status);
  soup_message_set_response (msg, "application/json",
			     SOUP_MEMORY_COPY,
			     json ? json : "{}", json ? strlen (json) : 2);
}

static void
handle_request2 (SoupServer * server,
		 SoupMessage * msg,
		 const char *path,
		 GHashTable * query,
		 SoupClientContext * client, gpointer user_data)
{
  ParamHttp *self = user_data;
  const char *method = msg->method;
  const gchar *body_data = msg->request_body ? msg->request_body->data : NULL;
  gsize body_len = msg->request_body ? msg->request_body->length : 0;

  (void) server;
  (void) query;
  (void) client;

  if (g_strcmp0 (path, "/params") == 0 && method == SOUP_METHOD_GET)
    {
      gchar *json = params_to_json (self);
      set_json_response2 (msg, SOUP_STATUS_OK, json);
      g_free (json);
      return;
    }

  if (g_str_has_prefix (path, "/params/") && method == SOUP_METHOD_GET)
    {
      const gchar *key = path + strlen ("/params/");
      ParamDef *def;
      gdouble value;
      GError *error = NULL;
      gchar *json;

      if (*key == '\0')
	{
	  set_json_response2 (msg, SOUP_STATUS_NOT_FOUND,
			      "{\"error\":\"missing key\"}");
	  return;
	}

      def = g_hash_table_lookup (self->defs_by_name, key);
      if (def == NULL)
	{
	  set_json_response2 (msg, SOUP_STATUS_NOT_FOUND,
			      "{\"error\":\"not found\"}");
	  return;
	}

      if (!param_store_get (self->store, key, &value, &error))
	{
	  value = def->default_value;
	  g_clear_error (&error);
	}

      json = param_to_json (def, value);
      set_json_response2 (msg, SOUP_STATUS_OK, json);
      g_free (json);
      return;
    }

  if (g_strcmp0 (path, "/params") == 0
      && (method == SOUP_METHOD_PUT || method == SOUP_METHOD_POST))
    {
      GError *error = NULL;
      GHashTable *table;
      GHashTableIter iter;
      gpointer key;
      gpointer val;

      table =
	parse_bulk_values (body_data ? body_data : "", body_len, &error);
      if (table == NULL)
	{
	  set_json_response2 (msg, SOUP_STATUS_BAD_REQUEST,
			      "{\"error\":\"invalid JSON object\"}");
	  g_clear_error (&error);
	  return;
	}

      g_hash_table_iter_init (&iter, table);
      while (g_hash_table_iter_next (&iter, &key, NULL))
	{
	  if (g_hash_table_lookup (self->defs_by_name, key) == NULL)
	    {
	      set_json_response2 (msg, SOUP_STATUS_NOT_FOUND,
				  "{\"error\":\"not found\"}");
	      g_hash_table_unref (table);
	      return;
	    }
	}

      g_hash_table_iter_init (&iter, table);
      while (g_hash_table_iter_next (&iter, &key, &val))
	{
	  const gdouble *boxed = val;

	  if (!param_store_set (self->store, key, *boxed, &error))
	    {
	      set_json_response2 (msg, SOUP_STATUS_INTERNAL_SERVER_ERROR,
				  "{\"error\":\"write failed\"}");
	      g_clear_error (&error);
	      g_hash_table_unref (table);
	      return;
	    }
	}

      g_hash_table_unref (table);
      if (self->emit_cb != NULL)
	self->emit_cb (self->emit_data);

      {
	gchar *json = params_to_json (self);
	set_json_response2 (msg, SOUP_STATUS_OK, json);
	g_free (json);
      }
      return;
    }

  if (g_str_has_prefix (path, "/params/")
      && (method == SOUP_METHOD_PUT || method == SOUP_METHOD_POST))
    {
      const gchar *key = path + strlen ("/params/");
      ParamDef *def;
      gdouble value = 0.0;
      GError *error = NULL;
      gchar *json;

      if (*key == '\0')
	{
	  set_json_response2 (msg, SOUP_STATUS_BAD_REQUEST,
			      "{\"error\":\"missing key\"}");
	  return;
	}

      def = g_hash_table_lookup (self->defs_by_name, key);
      if (def == NULL)
	{
	  set_json_response2 (msg, SOUP_STATUS_NOT_FOUND,
			      "{\"error\":\"not found\"}");
	  return;
	}

      if (!parse_value_object
	  (body_data ? body_data : "", body_len, &value, &error))
	{
	  set_json_response2 (msg, SOUP_STATUS_BAD_REQUEST,
			      "{\"error\":\"invalid JSON object\"}");
	  g_clear_error (&error);
	  return;
	}

      if (!param_store_set (self->store, key, value, &error))
	{
	  set_json_response2 (msg, SOUP_STATUS_INTERNAL_SERVER_ERROR,
			      "{\"error\":\"write failed\"}");
	  g_clear_error (&error);
	  return;
	}

      if (self->emit_cb != NULL)
	self->emit_cb (self->emit_data);

      json = param_to_json (def, value);
      set_json_response2 (msg, SOUP_STATUS_OK, json);
      g_free (json);
      return;
    }

  set_json_response2 (msg, SOUP_STATUS_NOT_FOUND,
		      "{\"error\":\"not found\"}");
}

ParamHttp *
param_http_start (const gchar * listen_address,
		  guint listen_port,
		  GPtrArray * defs,
		  GHashTable * defs_by_name,
		  ParamStore * store,
		  ParamEmitFunc emit_cb, gpointer emit_data, GError ** error)
{
  ParamHttp *self;
  SoupServer *server;
  SoupAddress *addr;

  g_return_val_if_fail (listen_address != NULL, NULL);
  g_return_val_if_fail (defs != NULL, NULL);
  g_return_val_if_fail (defs_by_name != NULL, NULL);
  g_return_val_if_fail (store != NULL, NULL);

  addr = soup_address_new (listen_address, listen_port);
  if (addr == NULL
      || soup_address_resolve_sync (addr, NULL) != SOUP_STATUS_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "invalid listen-address `%s'", listen_address);
      if (addr)
	g_object_unref (addr);
      return NULL;
    }

  server = soup_server_new (SOUP_SERVER_INTERFACE, addr, NULL);
  g_object_unref (addr);

  if (server == NULL)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
		   "soup_server_new failed");
      return NULL;
    }

  self = g_new0 (ParamHttp, 1);
  self->server = server;
  self->defs = defs;
  self->defs_by_name = defs_by_name;
  self->store = store;
  self->emit_cb = emit_cb;
  self->emit_data = emit_data;

  soup_server_add_handler (server, NULL, handle_request2, self, NULL);
  soup_server_run_async (server);

  LOGI ("parameters HTTP listening on %s:%u", listen_address, listen_port);
  return self;
}

void
param_http_stop (ParamHttp * http)
{
  if (http == NULL)
    return;

  if (http->server != NULL)
    {
      soup_server_quit (http->server);
      g_clear_object (&http->server);
    }

  g_free (http);
  LOGI ("parameters HTTP stopped");
}

#endif
