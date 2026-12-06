/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "ofdexport.hxx"

#include <cppuhelper/factory.hxx>
#include <cppuhelper/supportsservice.hxx>

using namespace css;

extern "C" SAL_DLLPUBLIC_EXPORT uno::XInterface*
filter_OFDFilter_get_implementation(uno::XComponentContext* pContext,
                                    uno::Sequence<uno::Any> const&)
{
    return cppu::acquire(new filter::ofd::ExportFilter(pContext));
}
