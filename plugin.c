/*
 * parameters — STCA plugin for persistent double parameters
 *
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

#include <stdlib.h>
#include <string.h>
#include <gmodule.h>
#include <gio/gio.h>
#include <libxml/tree.h>

#include "params.h"

#define LOGI(msg...) g_log("parameters", G_LOG_LEVEL_INFO, msg)
#define LOGW(msg...) g_log("parameters", G_LOG_LEVEL_WARNING, msg)

#define STCA_TYPE_PARAMETERS (stca_parameters_get_type())
G_DECLARE_FINAL_TYPE (STCAParameters, stca_parameters, STCA, PARAMETERS,
		      STCAPlugin)
     struct _STCAParameters
     {
       STCAPlugin parent_instance;

       gchar *db_path;
       gchar *listen_address;
       guint listen_port;

       GPtrArray *defs;		/* ParamDef* */
       GHashTable *defs_by_name;	/* name → ParamDef* (unowned) */

       ParamStore *store;
       ParamHttp *http;
     };

G_DEFINE_TYPE (STCAParameters, stca_parameters, STCA_TYPE_PLUGIN)
     static void stca_parameters_clear_defs (STCAParameters * self)
{
  g_clear_pointer (&self->defs_by_name, g_hash_table_unref);
  if (self->defs != NULL)
    {
      g_ptr_array_free (self->defs, TRUE);
      self->defs = NULL;
    }
}

static void
stca_parameters_emit (STCAParameters * self)
{
  GHashTable *batch;
  guint i;

  if (self->defs == NULL || self->store == NULL)
    return;

  batch = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
				 (GDestroyNotify) stca_value_free);

  for (i = 0; i < self->defs->len; i++)
    {
      ParamDef *def = g_ptr_array_index (self->defs, i);
      gdouble value = def->default_value;
      GError *error = NULL;

      if (!param_store_get (self->store, def->name, &value, &error))
	{
	  LOGW ("emit: get `%s' failed: %s", def->name, error->message);
	  g_clear_error (&error);
	  value = def->default_value;
	}

      g_hash_table_insert (batch,
			   g_strdup (def->name),
			   stca_value_new (value, STCA_ACCESS_READ));
    }

  stca_plugin_emit_data_ready (STCA_PLUGIN (self), batch);
  g_hash_table_unref (batch);
}

static void
stca_parameters_emit_cb (gpointer user_data)
{
  stca_parameters_emit (STCA_PARAMETERS (user_data));
}

static gchar *
xml_child_text (xmlNodePtr parent, const char *name)
{
  xmlNodePtr child;

  for (child = parent->children; child != NULL; child = child->next)
    {
      xmlChar *content;
      gchar *text;

      if (child->type != XML_ELEMENT_NODE)
	continue;
      if (xmlStrcmp (child->name, (const xmlChar *) name) != 0)
	continue;

      content = xmlNodeGetContent (child);
      if (content == NULL)
	return NULL;

      text = g_strstrip (g_strdup ((const char *) content));
      xmlFree (content);
      return text;
    }

  return NULL;
}

static gboolean
parse_parameter_node (xmlNodePtr node, ParamDef ** out, GError ** error)
{
  xmlChar *name_attr;
  gchar *description;
  gchar *default_text;
  gchar *end = NULL;
  ParamDef *def;
  gdouble default_value;

  name_attr = xmlGetProp (node, (const xmlChar *) "name");
  if (name_attr == NULL || name_attr[0] == '\0')
    {
      xmlFree (name_attr);
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "<parameter> requires a non-empty name attribute");
      return FALSE;
    }

  description = xml_child_text (node, "description");
  default_text = xml_child_text (node, "default");

  if (description == NULL || description[0] == '\0')
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "parameter `%s' requires <description>",
		   (const char *) name_attr);
      xmlFree (name_attr);
      g_free (description);
      g_free (default_text);
      return FALSE;
    }

  if (default_text == NULL || default_text[0] == '\0')
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "parameter `%s' requires <default>",
		   (const char *) name_attr);
      xmlFree (name_attr);
      g_free (description);
      g_free (default_text);
      return FALSE;
    }

  default_value = g_ascii_strtod (default_text, &end);
  if (end == default_text || (end != NULL && *end != '\0'))
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_INVALID_DATA,
		   "parameter `%s' has invalid default `%s'",
		   (const char *) name_attr, default_text);
      xmlFree (name_attr);
      g_free (description);
      g_free (default_text);
      return FALSE;
    }

  def = g_new0 (ParamDef, 1);
  def->name = g_strdup ((const char *) name_attr);
  def->description = description;
  def->default_value = default_value;

  xmlFree (name_attr);
  g_free (default_text);

  *out = def;
  return TRUE;
}

static gboolean
stca_parameters_configure (STCAPlugin * plugin, xmlNodePtr node,
			   GError ** error)
{
  STCAParameters *self = STCA_PARAMETERS (plugin);
  xmlNodePtr child;
  gchar *db_path = NULL;
  gchar *listen_address = NULL;
  gchar *listen_port_text = NULL;
  GPtrArray *defs;
  GHashTable *by_name;
  guint i;

  stca_parameters_clear_defs (self);
  g_clear_pointer (&self->db_path, g_free);
  g_clear_pointer (&self->listen_address, g_free);
  self->listen_port = 0;

  defs = g_ptr_array_new_with_free_func ((GDestroyNotify) param_def_free);
  by_name = g_hash_table_new (g_str_hash, g_str_equal);

  for (child = node->children; child != NULL; child = child->next)
    {
      if (child->type != XML_ELEMENT_NODE)
	continue;

      if (xmlStrcmp (child->name, (const xmlChar *) "db-path") == 0)
	{
	  xmlChar *content = xmlNodeGetContent (child);
	  g_free (db_path);
	  db_path =
	    content ? g_strstrip (g_strdup ((const char *) content)) : NULL;
	  xmlFree (content);
	}
      else if (xmlStrcmp (child->name, (const xmlChar *) "listen-address") ==
	       0)
	{
	  xmlChar *content = xmlNodeGetContent (child);
	  g_free (listen_address);
	  listen_address =
	    content ? g_strstrip (g_strdup ((const char *) content)) : NULL;
	  xmlFree (content);
	}
      else if (xmlStrcmp (child->name, (const xmlChar *) "listen-port") == 0)
	{
	  xmlChar *content = xmlNodeGetContent (child);
	  g_free (listen_port_text);
	  listen_port_text =
	    content ? g_strstrip (g_strdup ((const char *) content)) : NULL;
	  xmlFree (content);
	}
      else if (xmlStrcmp (child->name, (const xmlChar *) "parameter") == 0)
	{
	  ParamDef *def = NULL;

	  if (!parse_parameter_node (child, &def, error))
	    {
	      g_free (db_path);
	      g_free (listen_address);
	      g_free (listen_port_text);
	      g_ptr_array_free (defs, TRUE);
	      g_hash_table_unref (by_name);
	      return FALSE;
	    }

	  if (g_hash_table_contains (by_name, def->name))
	    {
	      g_set_error (error,
			   G_IO_ERROR,
			   G_IO_ERROR_INVALID_DATA,
			   "duplicate parameter name `%s'", def->name);
	      param_def_free (def);
	      g_free (db_path);
	      g_free (listen_address);
	      g_free (listen_port_text);
	      g_ptr_array_free (defs, TRUE);
	      g_hash_table_unref (by_name);
	      return FALSE;
	    }

	  g_ptr_array_add (defs, def);
	  g_hash_table_insert (by_name, def->name, def);
	}
    }

  if (db_path == NULL || db_path[0] == '\0')
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		   "<db-path> is required");
      goto fail;
    }

  if (listen_address == NULL || listen_address[0] == '\0')
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		   "<listen-address> is required");
      goto fail;
    }

  if (listen_port_text == NULL || listen_port_text[0] == '\0')
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		   "<listen-port> is required");
      goto fail;
    }

  {
    gchar *end = NULL;
    unsigned long port = strtoul (listen_port_text, &end, 10);

    if (end == listen_port_text || (end != NULL && *end != '\0')
	|| port == 0 || port > 65535)
      {
	g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		     "invalid <listen-port> `%s'", listen_port_text);
	goto fail;
      }

    self->listen_port = (guint) port;
  }

  if (defs->len == 0)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		   "at least one <parameter> is required");
      goto fail;
    }

  self->db_path = db_path;
  self->listen_address = listen_address;
  self->defs = defs;
  self->defs_by_name = by_name;
  g_free (listen_port_text);

  LOGI ("configured %u parameter(s), db=`%s', http=%s:%u",
	self->defs->len,
	self->db_path, self->listen_address, self->listen_port);

  for (i = 0; i < self->defs->len; i++)
    {
      ParamDef *def = g_ptr_array_index (self->defs, i);
      LOGI ("  %s default=%g -- %s",
	    def->name, def->default_value, def->description);
    }

  return TRUE;

fail:
  g_free (db_path);
  g_free (listen_address);
  g_free (listen_port_text);
  g_ptr_array_free (defs, TRUE);
  g_hash_table_unref (by_name);
  return FALSE;
}

static gboolean
stca_parameters_start (STCAPlugin * plugin, GError ** error)
{
  STCAParameters *self = STCA_PARAMETERS (plugin);

  if (self->defs == NULL || self->db_path == NULL)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_INITIALIZED,
		   "plugin not configured");
      return FALSE;
    }

  self->store = param_store_open (self->db_path, error);
  if (self->store == NULL)
    return FALSE;

  if (!param_store_seed (self->store, self->defs, error))
    {
      param_store_close (self->store);
      self->store = NULL;
      return FALSE;
    }

  if (!param_store_cleanup (self->store, self->defs, error))
    {
      param_store_close (self->store);
      self->store = NULL;
      return FALSE;
    }

  stca_parameters_emit (self);

  self->http = param_http_start (self->listen_address,
				 self->listen_port,
				 self->defs,
				 self->defs_by_name,
				 self->store,
				 stca_parameters_emit_cb, self, error);
  if (self->http == NULL)
    {
      param_store_close (self->store);
      self->store = NULL;
      return FALSE;
    }

  LOGI ("started");
  return TRUE;
}

static gboolean
stca_parameters_stop (STCAPlugin * plugin, GError ** error)
{
  STCAParameters *self = STCA_PARAMETERS (plugin);

  (void) error;

  param_http_stop (self->http);
  self->http = NULL;

  param_store_close (self->store);
  self->store = NULL;

  LOGI ("stopped");
  return TRUE;
}

static gboolean
stca_parameters_write_value (STCAPlugin * plugin,
			     const gchar * key,
			     gdouble value, GError ** error)
{
  (void) plugin;
  (void) value;

  g_set_error (error,
	       G_IO_ERROR,
	       G_IO_ERROR_PERMISSION_DENIED,
	       "parameter `%s' is read-only via STCA; use the plugin HTTP API",
	       key ? key : "?");
  return FALSE;
}

static void
stca_parameters_dispose (GObject * object)
{
  STCAParameters *self = STCA_PARAMETERS (object);

  param_http_stop (self->http);
  self->http = NULL;
  param_store_close (self->store);
  self->store = NULL;

  stca_parameters_clear_defs (self);
  g_clear_pointer (&self->db_path, g_free);
  g_clear_pointer (&self->listen_address, g_free);

  G_OBJECT_CLASS (stca_parameters_parent_class)->dispose (object);
}

static void
stca_parameters_class_init (STCAParametersClass * klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  STCAPluginClass *plugin_class = STCA_PLUGIN_CLASS (klass);

  object_class->dispose = stca_parameters_dispose;

  plugin_class->configure = stca_parameters_configure;
  plugin_class->start = stca_parameters_start;
  plugin_class->stop = stca_parameters_stop;
  plugin_class->write_value = stca_parameters_write_value;
}

static void
stca_parameters_init (STCAParameters * self)
{
  self->listen_port = 0;
}

G_MODULE_EXPORT STCAPluginInfo *
stca_plugin_get_info (void)
{
  return stca_plugin_info_new ("parameters", "1.0.0");
}

G_MODULE_EXPORT GObject *
stca_plugin_create (void)
{
  return g_object_new (STCA_TYPE_PARAMETERS, NULL);
}
