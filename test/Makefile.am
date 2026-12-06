#
# stca-plugin-parameters - test/Makefile.am
#
# Copyright (C) 2026 Christian Brunello <brncrs@gmail.com>

AM_CPPFLAGS = -I$(top_srcdir) $(PLUGIN_CFLAGS)
AM_LDFLAGS = $(PLUGIN_LIBS)

TESTS = test-store
check_PROGRAMS = $(TESTS)

test_store_SOURCES = test-store.c
test_store_LDADD = $(top_builddir)/libparamcore.la $(AM_LDFLAGS)
