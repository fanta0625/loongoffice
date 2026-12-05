# -*- Mode: makefile-gmake; tab-width: 4; indent-tabs-mode: t -*-
#
# This file is part of the LibreOffice project.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#

$(eval $(call gb_CppunitTest_CppunitTest,sd_ofd_edit_test))

$(eval $(call gb_CppunitTest_add_exception_objects,sd_ofd_edit_test, \
    sd/qa/unit/SdrOfdEditTest \
))

$(eval $(call gb_CppunitTest_use_externals,sd_ofd_edit_test, \
    boost_headers \
))

$(eval $(call gb_CppunitTest_set_include,sd_ofd_edit_test,\
    -I$(SRCDIR)/sd/inc \
    -I$(SRCDIR)/sd/source/ui/inc \
    -I$(SRCDIR)/sd/source/ui/slidesorter/inc \
    -I$(SRCDIR)/svx/source/inc \
    -I$(SRCDIR)/svx/inc \
    $$(INCLUDE) \
))

$(eval $(call gb_CppunitTest_use_libraries,sd_ofd_edit_test, \
    $(call gb_Helper_optional,AVMEDIA,avmedia) \
    basegfx \
    canvastools \
    comphelper \
    cppcanvas \
    cppu \
    cppuhelper \
    drawinglayer \
    editeng \
    for \
    forui \
    i18nlangtag \
    i18nutil \
    msfilter \
    oox \
    sal \
    salhelper \
    sax \
    sb \
    sd \
    sfx \
    sot \
    subsequenttest \
    svl \
    svt \
    svx \
    svxcore \
    test \
    tl \
    tk \
    ucbhelper \
    unotest \
    utl \
    vcl \
    xo \
))

$(eval $(call gb_CppunitTest_use_sdk_api,sd_ofd_edit_test))
$(eval $(call gb_CppunitTest_use_ure,sd_ofd_edit_test))
$(eval $(call gb_CppunitTest_use_vcl,sd_ofd_edit_test))
$(eval $(call gb_CppunitTest_use_rdb,sd_ofd_edit_test,services))
$(eval $(call gb_CppunitTest_use_configuration,sd_ofd_edit_test))

# vim: set noet sw=4 ts=4:
