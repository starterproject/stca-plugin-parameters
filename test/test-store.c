/*
 * stca-plugin-parameters - test-store.c
 *
 * Unit tests for ParamStore (SQLite seed/get/set/cleanup).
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

#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>

#include "params.h"

static ParamDef *
make_def (const gchar * name, const gchar * desc, gdouble def)
{
  ParamDef *d = g_new0 (ParamDef, 1);

  d->name = g_strdup (name);
  d->description = g_strdup (desc);
  d->default_value = def;
  return d;
}

static void
test_seed_get_set_cleanup (void)
{
  gchar *dir;
  gchar *path;
  ParamStore *store;
  GPtrArray *defs;
  GError *error = NULL;
  gdouble value = 0;

  dir = g_dir_make_tmp ("stca-param-test-XXXXXX", &error);
  g_assert_no_error (error);
  path = g_build_filename (dir, "params.db", NULL);

  store = param_store_open (path, &error);
  g_assert_no_error (error);
  g_assert_nonnull (store);

  defs = g_ptr_array_new_with_free_func ((GDestroyNotify) param_def_free);
  g_ptr_array_add (defs, make_def ("setpoint", "Target", 21.0));
  g_ptr_array_add (defs, make_def ("offset", "Offset", 0.0));

  g_assert_true (param_store_seed (store, defs, &error));
  g_assert_no_error (error);

  g_assert_true (param_store_get (store, "setpoint", &value, &error));
  g_assert_cmpfloat (value, ==, 21.0);

  g_assert_true (param_store_set (store, "setpoint", 22.5, &error));
  g_assert_true (param_store_get (store, "setpoint", &value, &error));
  g_assert_cmpfloat (value, ==, 22.5);

  /* Re-seed must not overwrite existing value (INSERT OR IGNORE). */
  g_assert_true (param_store_seed (store, defs, &error));
  g_assert_true (param_store_get (store, "setpoint", &value, &error));
  g_assert_cmpfloat (value, ==, 22.5);

  g_assert_true (param_store_set (store, "orphan", 1.0, &error));
  g_assert_true (param_store_cleanup (store, defs, &error));
  g_assert_false (param_store_get (store, "orphan", &value, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
  g_clear_error (&error);

  param_store_close (store);
  g_ptr_array_unref (defs);

  g_unlink (path);
  g_free (path);
  g_rmdir (dir);
  g_free (dir);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/parameters/store/seed-get-set-cleanup",
		   test_seed_get_set_cleanup);
  return g_test_run ();
}
