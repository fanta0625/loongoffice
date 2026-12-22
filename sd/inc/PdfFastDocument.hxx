/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once

#include <memory>
#include <vector>
#include <sal/types.h>
#include <tools/link.hxx>
#include <sddllapi.h>

class SdDrawDocument;
class SdrObject;
class SdrView;
class OutputDevice;
class SdrPage;
class SdrPageView;
class SdrGrafObj;
class Size;
class Bitmap;
namespace sdr::contact
{
class ViewObjectContact;
}
namespace vcl
{
class PDFMetadataReader;
class PDFExtOutDevData;
}
namespace drawinglayer::primitive2d
{
class Primitive2DDecompositionVisitor;
}

namespace sd
{
// Owns deferred PDF state. The native document remains the authority for objects,
// annotations, undo, serialization and export. No document mutation during paint.
class SAL_DLLPRIVATE PdfFastDocument final
{
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    explicit PdfFastDocument(SdDrawDocument&);

public:
    SD_DLLPUBLIC ~PdfFastDocument();
    SD_DLLPUBLIC static bool Attach(SdDrawDocument&);
    SD_DLLPUBLIC void SetMetadataReader(std::unique_ptr<vcl::PDFMetadataReader>);
    SD_DLLPUBLIC bool EnsureMetadata(SdrPage&);
    SD_DLLPUBLIC bool EnsureAllMetadata();
    // False for materialized pages: keep the original Draw redirector untouched.
    SD_DLLPUBLIC bool PreparePaint(SdrView&, OutputDevice&);
    SD_DLLPUBLIC bool Paint(const sdr::contact::ViewObjectContact&, OutputDevice&,
                            drawinglayer::primitive2d::Primitive2DDecompositionVisitor&);
    SD_DLLPUBLIC void PrepareCurrentPage(SdrView&);
    // Page-change notifications happen while the PDF is initially being
    // constructed. They must not start native conversion until the user has
    // explicitly entered Draw's edit mode.
    SD_DLLPUBLIC void SetEditMode(bool);
    SD_DLLPUBLIC bool IsEditMode() const;
    SD_DLLPUBLIC bool HasPrefetchedPage(const SdrPage&) const;
    SD_DLLPUBLIC void NoteScroll();
    enum class EditState
    {
        Ready,
        // The page shows its read-only PDF preview while conversion is
        // scheduled or running. Only a stale target (page switch/edit exit)
        // abandons the replay, so ordinary interaction never waits for Draw
        // object replay or cancels it.
        Waiting,
        // An explicit edit action is waiting for its page conversion; the
        // page is blocked and a wait cursor may appear.
        Preparing,
        Failed
    };
    // Converts the page now: `settle` only selects the gate state (Waiting
    // for navigation, Preparing for explicit edits) and the debounce is the
    // same. The replay itself yields between short slices and abandons only
    // when its page/task target becomes stale.
    SD_DLLPUBLIC void RequestCurrentPage(SdrView&, const Link<bool, void>& = {},
                                         bool settle = false);
    SD_DLLPUBLIC EditState GetEditState(const SdrView&) const;
    // Deterministic UI-thread checkpoints for regression tests. Production
    // leaves the hook unset; a set hook runs immediately after an event-loop
    // pump inside staging or sliced insertion, when a page transport is
    // requested, and when obsolete background prefetch work is cancelled.
    enum class TestPhase
    {
        Staging,
        Inserting,
        TransportStarted,
        PrefetchCancelled
    };
    using TestHook = void (*)(void* userData, TestPhase phase);
    SD_DLLPUBLIC void SetTestHook(TestHook hook, void* userData = nullptr);
    SD_DLLPUBLIC void ForgetView(const SdrView&);
    SD_DLLPUBLIC bool PrepareForSave();
    // Immutable imported bytes, borrowed for the duration of PDF export.
    SD_DLLPUBLIC const std::shared_ptr<const std::vector<sal_uInt8>>& GetSourceData() const;
    // PDF export and printing to PDF. The returned source graphic is borrowed;
    // the live page is never replaced or changed. Unknown/changed pages use
    // native Draw.
    SD_DLLPUBLIC const SdrGrafObj* GetUnchangedPageGraphic(const SdrPage&, const SdrPageView&);
    // Materialized pages no longer contain a PDF graphic to carry source links.
    SD_DLLPUBLIC void ExportPageLinks(const SdrPage&, vcl::PDFExtOutDevData&) const;
    enum class PreviewResult
    {
        NotHandled,
        Pending,
        Ready
    };
    SD_DLLPUBLIC PreviewResult GetPagePreview(const SdrPage&, const Size&, Bitmap&,
                                              bool visible = true);
};
}
