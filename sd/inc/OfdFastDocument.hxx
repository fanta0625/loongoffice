/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once

#include <memory>
#include <vector>
#include <rtl/ustring.hxx>
#include <sal/types.h>
#include <tools/link.hxx>
#include <sddllapi.h>

class SdDrawDocument;
class SdrObject;
class SdrPage;
class SdrView;
class SfxMedium;

namespace sd
{
// Owns deferred OFD edit conversion for a document opened by the native OFD
// reader. Reading keeps one preview object per page; the editable Draw objects
// of a page are produced on demand. The document remains the authority for
// objects, undo, serialization and export.
class SD_DLLPUBLIC OfdFastDocument final
{
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    OfdFastDocument(SdDrawDocument&, SfxMedium&);

public:
    ~OfdFastDocument();
    // Attaches to a document whose pages already hold the reader preview objects.
    static bool Attach(SdDrawDocument&, SfxMedium&);
    enum class EditState
    {
        Ready,
        Preparing,
        Failed
    };
    // Page conversion is only started while Draw is in its edit mode.
    void SetEditMode(bool);
    bool IsEditMode() const;
    // Registers the view and prepares its current page. Repeated requests for the
    // same page are merged; a new current page takes priority over older work.
    void RequestCurrentPage(SdrView&, const Link<bool, void>& = {});
    EditState GetEditState(const SdrView&) const;
    void ForgetView(const SdrView&);
    // Converts every remaining preview page before an ODG destination is written
    // and then stores the source outline. Pages the user added are kept as they
    // are, deleted pages are not converted and the current page order is
    // preserved. Calling it again after the document was edited stores the same
    // document again: the outline property is updated, not added twice.
    bool PrepareForSave();
    // Converts every remaining preview page without writing document properties;
    // used before the document is exported to another format. Page structure
    // changes are allowed here too: only previews of pages that still exist are
    // converted.
    bool PrepareForExport();
    // True while at least one page of the document still shows the reader
    // preview. Previews of pages the user deleted do not count.
    bool HasPendingPages() const;
    // Number of pages of the current document that still show the reader
    // preview.
    sal_uInt16 GetPendingPageCount() const;
    // Testing hook: the next conversion of this page fails after the objects and
    // metadata were swapped in, so the rollback path can be verified.
    void FailNextConversionForTest(sal_uInt16 pageIndex);
};
}
