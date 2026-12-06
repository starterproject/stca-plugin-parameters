#
# stca-plugin-parameters - Makefile.am
#
# Copyright (C) 2026 Christian Brunello <brncrs@gmail.com>

ACLOCAL_AMFLAGS = -I m4

SUBDIRS = . test doc

plugindir = $(libdir)/starter/configurable-adapter/plugins
plugin_LTLIBRARIES = parameters.la
noinst_LTLIBRARIES = libparamcore.la

libparamcore_la_SOURCES = store.c
libparamcore_la_CPPFLAGS = $(AM_CPPFLAGS) $(PLUGIN_CFLAGS) -I$(srcdir)
libparamcore_la_LIBADD = $(PLUGIN_LIBS)

parameters_la_SOURCES = \
	plugin.c \
	http.c

noinst_HEADERS = \
	params.h \
	http.h \
	store.h

parameters_la_CPPFLAGS = \
	$(AM_CPPFLAGS) $(PLUGIN_CFLAGS) \
	-I$(srcdir)

if HAVE_LIBSOUP_3
parameters_la_CPPFLAGS += -DHAVE_LIBSOUP_3
libparamcore_la_CPPFLAGS += -DHAVE_LIBSOUP_3
endif

parameters_la_LIBADD = libparamcore.la $(PLUGIN_LIBS)
parameters_la_LDFLAGS = -module -avoid-version -no-undefined

exampledir = $(datadir)/starter/configurable-adapter/examples/parameters
dist_example_DATA = examples/parameters.stca.xml

EXTRA_DIST = README NEWS TODO ChangeLog COPYING COPYING.LESSER AUTHORS

.PHONY: doc
doc:
	$(MAKE) $(AM_MAKEFLAGS) -C doc pdf
