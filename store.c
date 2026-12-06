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

#include "store.h"

#include <errno.h>
#include <string.h>
#include <sqlite3.h>
#include <gio/gio.h>

struct ParamStore
{
  sqlite3 *db;
  gchar *path;
};

void
param_def_free (ParamDef * def)
{
  if (def == NULL)
    return;
  g_free (def->name);
  g_free (def->description);
  g_free (def);
}

static gboolean
ensure_parent_dir (const gchar * path, GError ** error)
{
  gchar *dir;
  gint rc;

  dir = g_path_get_dirname (path);
  if (dir == NULL || g_strcmp0 (dir, ".") == 0)
    {
      g_free (dir);
      return TRUE;
    }

  rc = g_mkdir_with_parents (dir, 0755);
  g_free (dir);
  if (rc != 0)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   g_io_error_from_errno (errno),
		   "cannot create directory for `%s': %s",
		   path, g_strerror (errno));
      return FALSE;
    }

  return TRUE;
}

static gboolean
exec_sql (ParamStore * store, const gchar * sql, GError ** error)
{
  char *errmsg = NULL;
  int rc;

  rc = sqlite3_exec (store->db, sql, NULL, NULL, &errmsg);
  if (rc != SQLITE_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite: %s",
		   errmsg ? errmsg : sqlite3_errmsg (store->db));
      sqlite3_free (errmsg);
      return FALSE;
    }

  return TRUE;
}

ParamStore *
param_store_open (const gchar * path, GError ** error)
{
  ParamStore *store;
  int rc;

  g_return_val_if_fail (path != NULL, NULL);

  if (!ensure_parent_dir (path, error))
    return NULL;

  store = g_new0 (ParamStore, 1);
  store->path = g_strdup (path);

  rc = sqlite3_open (path, &store->db);
  if (rc != SQLITE_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "cannot open sqlite db `%s': %s",
		   path,
		   store->db ? sqlite3_errmsg (store->db) : "unknown error");
      param_store_close (store);
      return NULL;
    }

  if (!exec_sql (store,
		 "CREATE TABLE IF NOT EXISTS parameters ("
		 "  name TEXT PRIMARY KEY NOT NULL,"
		 "  value REAL NOT NULL" ");", error))
    {
      param_store_close (store);
      return NULL;
    }

  return store;
}

void
param_store_close (ParamStore * store)
{
  if (store == NULL)
    return;

  if (store->db != NULL)
    sqlite3_close (store->db);

  g_free (store->path);
  g_free (store);
}

gboolean
param_store_seed (ParamStore * store, GPtrArray * defs, GError ** error)
{
  sqlite3_stmt *stmt = NULL;
  guint i;
  int rc;

  g_return_val_if_fail (store != NULL, FALSE);
  g_return_val_if_fail (defs != NULL, FALSE);

  rc = sqlite3_prepare_v2 (store->db,
			   "INSERT OR IGNORE INTO parameters (name, value) VALUES (?, ?);",
			   -1, &stmt, NULL);
  if (rc != SQLITE_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite prepare seed: %s", sqlite3_errmsg (store->db));
      return FALSE;
    }

  for (i = 0; i < defs->len; i++)
    {
      ParamDef *def = g_ptr_array_index (defs, i);

      sqlite3_reset (stmt);
      sqlite3_clear_bindings (stmt);
      sqlite3_bind_text (stmt, 1, def->name, -1, SQLITE_TRANSIENT);
      sqlite3_bind_double (stmt, 2, def->default_value);

      rc = sqlite3_step (stmt);
      if (rc != SQLITE_DONE)
	{
	  g_set_error (error,
		       G_IO_ERROR,
		       G_IO_ERROR_FAILED,
		       "sqlite seed `%s': %s",
		       def->name, sqlite3_errmsg (store->db));
	  sqlite3_finalize (stmt);
	  return FALSE;
	}
    }

  sqlite3_finalize (stmt);
  return TRUE;
}

gboolean
param_store_cleanup (ParamStore * store, GPtrArray * defs, GError ** error)
{
  GString *sql;
  guint i;
  gboolean ok;

  g_return_val_if_fail (store != NULL, FALSE);
  g_return_val_if_fail (defs != NULL, FALSE);

  if (defs->len == 0)
    {
      return exec_sql (store, "DELETE FROM parameters;", error);
    }

  sql = g_string_new ("DELETE FROM parameters WHERE name NOT IN (");
  for (i = 0; i < defs->len; i++)
    {
      ParamDef *def = g_ptr_array_index (defs, i);
      gchar *quoted = sqlite3_mprintf ("%Q", def->name);

      if (i > 0)
	g_string_append_c (sql, ',');
      g_string_append (sql, quoted);
      sqlite3_free (quoted);
    }
  g_string_append (sql, ");");

  ok = exec_sql (store, sql->str, error);
  g_string_free (sql, TRUE);
  return ok;
}

gboolean
param_store_get (ParamStore * store, const gchar * name, gdouble * out,
		 GError ** error)
{
  sqlite3_stmt *stmt = NULL;
  int rc;

  g_return_val_if_fail (store != NULL, FALSE);
  g_return_val_if_fail (name != NULL, FALSE);
  g_return_val_if_fail (out != NULL, FALSE);

  rc = sqlite3_prepare_v2 (store->db,
			   "SELECT value FROM parameters WHERE name = ?;",
			   -1, &stmt, NULL);
  if (rc != SQLITE_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite prepare get: %s", sqlite3_errmsg (store->db));
      return FALSE;
    }

  sqlite3_bind_text (stmt, 1, name, -1, SQLITE_TRANSIENT);
  rc = sqlite3_step (stmt);
  if (rc == SQLITE_ROW)
    {
      *out = sqlite3_column_double (stmt, 0);
      sqlite3_finalize (stmt);
      return TRUE;
    }

  if (rc == SQLITE_DONE)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_NOT_FOUND,
		   "parameter `%s' not found in store", name);
    }
  else
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite get `%s': %s", name, sqlite3_errmsg (store->db));
    }

  sqlite3_finalize (stmt);
  return FALSE;
}

gboolean
param_store_set (ParamStore * store, const gchar * name, gdouble value,
		 GError ** error)
{
  sqlite3_stmt *stmt = NULL;
  int rc;

  g_return_val_if_fail (store != NULL, FALSE);
  g_return_val_if_fail (name != NULL, FALSE);

  rc = sqlite3_prepare_v2 (store->db,
			   "INSERT INTO parameters (name, value) VALUES (?, ?) "
			   "ON CONFLICT(name) DO UPDATE SET value = excluded.value;",
			   -1, &stmt, NULL);
  if (rc != SQLITE_OK)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite prepare set: %s", sqlite3_errmsg (store->db));
      return FALSE;
    }

  sqlite3_bind_text (stmt, 1, name, -1, SQLITE_TRANSIENT);
  sqlite3_bind_double (stmt, 2, value);

  rc = sqlite3_step (stmt);
  if (rc != SQLITE_DONE)
    {
      g_set_error (error,
		   G_IO_ERROR,
		   G_IO_ERROR_FAILED,
		   "sqlite set `%s': %s", name, sqlite3_errmsg (store->db));
      sqlite3_finalize (stmt);
      return FALSE;
    }

  sqlite3_finalize (stmt);
  return TRUE;
}
