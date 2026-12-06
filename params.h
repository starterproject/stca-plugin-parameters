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

#ifndef PARAMS_H
#define PARAMS_H

#include <glib.h>
#include <starter/configurable-adapter/plugin.h>

G_BEGIN_DECLS typedef struct
{
  gchar *name;
  gchar *description;
  gdouble default_value;
} ParamDef;

void param_def_free (ParamDef * def);

typedef struct ParamStore ParamStore;

ParamStore *param_store_open (const gchar * path, GError ** error);
void param_store_close (ParamStore * store);

gboolean param_store_seed (ParamStore * store, GPtrArray * defs,
			   GError ** error);
gboolean param_store_cleanup (ParamStore * store, GPtrArray * defs,
			      GError ** error);
gboolean param_store_get (ParamStore * store, const gchar * name,
			  gdouble * out, GError ** error);
gboolean param_store_set (ParamStore * store, const gchar * name,
			  gdouble value, GError ** error);

/*
 * Callback used by the HTTP layer after a successful write so the plugin
 * can re-emit data-ready to STCA.
 */
typedef void (*ParamEmitFunc) (gpointer user_data);

typedef struct ParamHttp ParamHttp;

ParamHttp *param_http_start (const gchar * listen_address,
			     guint listen_port,
			     GPtrArray * defs,
			     GHashTable * defs_by_name,
			     ParamStore * store,
			     ParamEmitFunc emit_cb,
			     gpointer emit_data, GError ** error);
void param_http_stop (ParamHttp * http);

G_END_DECLS
#endif /* PARAMS_H */
