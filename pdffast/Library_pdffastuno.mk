# This file is part of the LibreOffice project.
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

$(eval $(call gb_Library_Library,pdffastuno))

$(eval $(call gb_Library_set_componentfile,pdffastuno,pdffast/util/pdffastuno,services))

$(eval $(call gb_Library_use_sdk_api,pdffastuno))

$(eval $(call gb_Library_set_include,pdffastuno,\
	$$(INCLUDE) \
	-I$(SRCDIR)/pdffast/inc \
	-I$(SRCDIR)/sd/inc \
))

$(eval $(call gb_Library_use_libraries,pdffastuno,\
	comphelper \
	cppuhelper \
	cppu \
	sal \
	sd \
	vcl \
	tl \
	utl \
))

$(eval $(call gb_Library_add_exception_objects,pdffastuno,\
	pdffast/source/pdffastimportfilter \
))

# vim: set noet sw=4 ts=4:
