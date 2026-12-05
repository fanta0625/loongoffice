/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#pragma once

#include <rtl/ustring.hxx>

class SfxMedium;
class SdDrawDocument;
class SdrPage;
class Graphic;

namespace sd
{
bool ImportOfd(SfxMedium& medium, SdDrawDocument& document);
bool IsNativeOfdPage(const SdrPage& page);
Graphic CreateOfdPrintGraphic(const SdrPage& page, sal_Int32 fallbackDpiX, sal_Int32 fallbackDpiY);
inline constexpr OUStringLiteral OFD_NAVIGATION_PROPERTY = u"LoongOffice OFD Navigation";
bool ImportOfdForEditing(SfxMedium& medium, SdDrawDocument& document);
}
