# -*- Mode: makefile-gmake; tab-width: 4; indent-tabs-mode: t -*-
#
# This file is part of the LibreOffice project.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#

$(eval $(call gb_CppunitTest_CppunitTest,filter_ofd))

$(eval $(call gb_CppunitTest_use_externals,filter_ofd,\
	boost_headers \
	zlib \
))

$(eval $(call gb_CppunitTest_add_exception_objects,filter_ofd, \
    filter/qa/ofd/ofdpackage \
))

$(eval $(call gb_CppunitTest_use_libraries,filter_ofd, \
    basegfx \
    comphelper \
    cppu \
    cppuhelper \
    ofdfilter \
    sal \
    salhelper \
    sot \
    tl \
    utl \
    vcl \
))

$(eval $(call gb_CppunitTest_use_sdk_api,filter_ofd))

$(eval $(call gb_CppunitTest_use_ure,filter_ofd))
$(eval $(call gb_CppunitTest_use_vcl,filter_ofd))
$(eval $(call gb_CppunitTest_use_rdb,filter_ofd,services))
$(eval $(call gb_CppunitTest_use_configuration,filter_ofd))

# vim: set noet sw=4 ts=4:
