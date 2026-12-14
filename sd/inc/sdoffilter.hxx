/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#pragma once

#include <rtl/ustring.hxx>

class SfxMedium;
class SdDrawDocument;
class SdrObject;
class SdrPage;
class Graphic;

namespace sd
{
bool ImportOfd(SfxMedium& medium, SdDrawDocument& document);
// The reader preview of one page: the object that is shown until the page is
// converted to Draw objects, the OFD page it comes from and the identity of the
// reader source that owns it. Two previews of the same import share the source
// identity, a page the user created has none.
struct OfdPagePreview
{
    SdrObject* Object = nullptr;
    int Index = -1;
    const void* Source = nullptr;
};
// Preview of a page that still shows the reader preview, or an empty value when
// the page holds Draw content or was edited by the user. The returned object is
// owned by the page.
OfdPagePreview GetOfdPagePreview(SdrPage& page);
// Removes the destination anchors a page inherited when it was duplicated. An
// anchor is the navigation identity of the page it was written for: a copy is a
// new page, and keeping the anchor would make the copy answer the bookmark
// lookups of the original, so a link could jump to the copy.
void RemoveOfdDestinationAnchors(SdrPage& page);
bool IsNativeOfdPage(const SdrPage& page);
// True when the object is the reader preview of an OFD page, the only object a
// page that has not been converted to Draw content yet holds.
bool IsOfdPreviewObject(const SdrObject& object);
Graphic CreateOfdPrintGraphic(const SdrPage& page, sal_Int32 fallbackDpiX, sal_Int32 fallbackDpiY);
inline constexpr OUStringLiteral OFD_NAVIGATION_PROPERTY = u"LoongOffice OFD Navigation";
bool ImportOfdForEditing(SfxMedium& medium, SdDrawDocument& document);
}
