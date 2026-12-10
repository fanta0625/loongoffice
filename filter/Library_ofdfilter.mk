# -*- Mode: makefile-gmake; tab-width: 4; indent-tabs-mode: t -*-
#
# This file is part of the LibreOffice project.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#

$(eval $(call gb_Library_Library,ofdfilter))

$(eval $(call gb_Library_set_componentfile,ofdfilter,filter/source/ofd/ofdfilter,services))

$(eval $(call gb_Library_use_sdk_api,ofdfilter))

$(eval $(call gb_Library_set_include,ofdfilter,\
	-I$(SRCDIR)/filter/inc \
	$$(INCLUDE) \
))

$(eval $(call gb_Library_use_externals,ofdfilter,\
	boost_headers \
	zlib \
	icu_headers \
	icuuc \
))

$(eval $(call gb_Library_use_libraries,ofdfilter,\
	tk \
	vcl \
	utl \
	tl \
	svl \
	sot \
	comphelper \
	basegfx \
	cppuhelper \
	cppu \
	sal \
	salhelper \
))

$(eval $(call gb_Library_add_exception_objects,ofdfilter,\
	filter/source/ofd/ofdexport \
	filter/source/ofd/ofdfilter \
	filter/source/ofd/ofdnavigation \
	filter/source/ofd/ofdpackage \
	filter/source/ofd/metafilemapper \
))

# vim: set noet sw=4 ts=4:
