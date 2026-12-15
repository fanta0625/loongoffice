/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <PdfFastDocument.hxx>
#include <DrawDocShell.hxx>
#include <drawdoc.hxx>
#include <sdpage.hxx>
#include <sdpdffilter.hxx>
#include <vcl/pdfread.hxx>
#include <vcl/pdfextoutdevdata.hxx>
#include <o3tl/unit_conversion.hxx>
#include <vcl/idle.hxx>
#include <session.hxx>
#include <cache.hxx>
#include <transfer.hxx>
#include <viewpolicy.hxx>
#include <nativeimport.hxx>
#include <editcontrol.hxx>
#include <tilefailure.hxx>
#include <basegfx/matrix/b2dhommatrixtools.hxx>
#include <basegfx/polygon/b2dpolygontools.hxx>
#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <drawinglayer/primitive2d/bitmapprimitive2d.hxx>
#include <drawinglayer/primitive2d/maskprimitive2d.hxx>
#include <comphelper/lok.hxx>
#include <comphelper/processfactory.hxx>
#include <comphelper/propertysequence.hxx>
#include <com/sun/star/container/XNameAccess.hpp>
#include <com/sun/star/document/XFilter.hpp>
#include <com/sun/star/document/XImporter.hpp>
#include <com/sun/star/lang/XInitialization.hpp>
#include <com/sun/star/lang/XMultiComponentFactory.hpp>
#include <com/sun/star/frame/XModel.hpp>
#include <sfx2/objsh.hxx>
#include <sfx2/progress.hxx>
#include <sdresid.hxx>
#include <strings.hrc>
#include <svx/sdr/contact/viewobjectcontact.hxx>
#include <svx/sdr/contact/viewcontact.hxx>
#include <svx/svdograf.hxx>
#include <svx/svdpage.hxx>
#include <svx/svdpagv.hxx>
#include <svx/svdview.hxx>
#include <svx/svditer.hxx>
#include <svx/svdlayer.hxx>
#include <svx/annotation/Annotation.hxx>
#include <svl/whiter.hxx>
#include <svl/lstner.hxx>
#include <svx/svdmodel.hxx>
#include <vcl/gfxlink.hxx>
#include <vcl/BitmapWriteAccess.hxx>
#include <vcl/dibtools.hxx>
#include <vcl/outdev.hxx>
#include <vcl/mapmod.hxx>
#include <vcl/svapp.hxx>
#include <vcl/timer.hxx>
#include <vcl/window.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <sal/log.hxx>
#include <comphelper/scopeguard.hxx>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <cmath>
#include <map>
#include <limits>
#include <optional>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

void SdDrawDocument::SetPdfFastDocument(std::unique_ptr<sd::PdfFastDocument> document)
{
    mpPdfFastDocument = std::move(document);
}

namespace sd
{
namespace
{
using pdffast::TileKey;
using Clock = std::chrono::steady_clock;
// A page activation is debounced briefly so fast browsing does not start a
// conversion for every page passed through. Ordinary input (mouse movement,
// hover, repaint, status updates, same-page scroll/zoom) does not pause or
// cancel an already scheduled conversion; only an invalidated target does.
constexpr auto REQUEST_DEBOUNCE = std::chrono::milliseconds(120);
// Incremental commit: object insertion is spread over bounded UI-thread
// slices so page flipping and scrolling never wait for a whole page.
constexpr auto COMMIT_SLICE = std::chrono::milliseconds(8);
// Consecutive slices are chained inside one timer invocation with the event
// loop pumped in between. Waiting for the 16 ms poll tick per slice would
// idle throughput away; the time cap yields to event processing/repaints.
constexpr auto COMMIT_CHAIN_BUDGET = std::chrono::milliseconds(100);
// Staging was abandoned because its edit target became stale (page switch,
// edit-mode exit, deleted page or view destruction), never merely because of
// ordinary mouse/repaint traffic.
struct StagingInterrupted
{
};
std::size_t cost(const TileKey& key)
{
    const auto padded = pdffast::tileWithGutter(key);
    return std::size_t(padded.width) * padded.height * 4;
}
}

struct PdfFastDocument::Impl : public SfxListener
{
    struct Page
    {
        explicit Page(SdrGrafObj* graphic)
            : original(graphic)
        {
        }
        rtl::Reference<SdrGrafObj> original;
        bool prepared = false;
        bool failed = false;
        bool metadataReady = true;
        bool metadataFailed = false;
        sal_uInt64 pageId = 0;
        bool dirty = false;
        Size size;
        std::array<sal_Int32, 4> borders{};
        drawinglayer::primitive2d::Primitive2DContainer background;
        drawinglayer::primitive2d::Primitive2DContainer sourceContent;
        std::vector<drawinglayer::primitive2d::Primitive2DContainer> content;
        std::vector<SdrLayerID> layers;
        std::vector<std::pair<basegfx::B2DRectangle, OUString>> sourceLinks;
    };
    struct Viewport
    {
        std::vector<TileKey> visible;
        std::vector<TileKey> speculative;
        std::vector<TileKey> adjacent;
        std::vector<TileKey> adjacentSharp;
        TileKey preview;
        Clock::time_point seen;
        pdffast::ZoomSettle zoom;
        bool deferred = false;
        bool native = false;
    };
    struct PaintState
    {
        MapMode mapMode;
        Size pixels;
        const SdrPage* page;
    };
    SdDrawDocument& doc;
    std::deque<Page> pages;
    std::map<const SdrObject*, Page*> rawPages;
    std::unique_ptr<pdffast::Session> session;
    pdffast::Cache<TileKey, Bitmap> cache{ 128 * 1024 * 1024 };
    // Device addresses are identity only; never dereferenced or retained as windows.
    std::map<const OutputDevice*, Viewport> viewports;
    std::map<const OutputDevice*, PaintState> paintStates;
    std::map<const OutputDevice*, const SdrView*> devices;
    struct Thumbnail
    {
        Clock::time_point seen;
        bool visible;
    };
    std::map<TileKey, Thumbnail> thumbnails;
    std::shared_ptr<const std::vector<sal_uInt8>> source;
    std::unique_ptr<pdffast::NativeImport> importer;
    struct EditIntent
    {
        rtl::Reference<SdrGrafObj> original;
        Clock::time_point due;
        // Navigation intent (SwitchPage): the gate stays Waiting (read-only
        // preview, no wait cursor) while the page converts. Explicit intents
        // (mode change, page click, UNO) use Preparing. Both convert after
        // the same short debounce; only target invalidation cancels them.
        bool settle = false;
        sal_uInt64 generation = 0;
    };
    std::map<SdrView*, EditIntent> intents;
    sal_uInt64 editGeneration = 0;
    // Invalidation token of the replay currently on the UI stack. Only a
    // stale target (page switch, edit-mode exit, deleted page/view) sets it.
    pdffast::EditTaskControl* activeControl = nullptr;
    rtl::Reference<SdrGrafObj> activeOriginal;
    sal_uInt64 activeGeneration = 0;
    sal_uInt64 activePageId = 0;
    bool stagingCancelled = false;
    bool pendingInteractiveCleanup = false;
    bool hasIntentFor(const rtl::Reference<SdrGrafObj>& original, sal_uInt64 generation = 0,
                      bool requireGeneration = false) const
    {
        return std::any_of(intents.begin(), intents.end(), [&](const auto& entry) {
            if (entry.second.original != original)
                return false;
            return !requireGeneration || entry.second.generation == generation;
        });
    }
    bool taskWanted(const rtl::Reference<SdrGrafObj>& original, sal_uInt64 pageId,
                    sal_uInt64 generation) const
    {
        if (!editMode || !original.is())
            return false;
        auto* page = original->getSdrPageFromSdrObject();
        if (!page || &page->getSdrModelFromSdrPage() != &doc || page->IsMasterPage()
            || page->GetUniqueID() != pageId)
            return false;
        if (doc.GetDocSh() && (doc.GetDocSh()->IsReadOnly() || doc.GetDocSh()->IsReadOnlyUI()))
            return false;
        return hasIntentFor(original, generation, true);
    }
    // Revalidates the staging owner after any event-loop pump: the control
    // token must still belong to this task, the page must still be alive with
    // the same identity and a view must still request this exact task.
    bool stagingTaskValid(const rtl::Reference<SdrGrafObj>& original,
                          const pdffast::EditTaskControl* control) const
    {
        return control && control == activeControl && activeOriginal == original
               && taskWanted(original, activePageId, activeGeneration);
    }
    void invalidateActiveTask(const char* reason)
    {
        if (!activeControl)
            return;
        activeControl->cancel();
        SAL_INFO("pdffast",
                 "native-edit-invalidate reason="
                     << reason << " pdf_page="
                     << (activeOriginal.is() ? activeOriginal->GetGraphic().getPageNumber() : -1)
                     << " generation=" << activeGeneration);
    }
    struct EditGate
    {
        PdfFastDocument::EditState state = PdfFastDocument::EditState::Ready;
        Link<bool, void> changed;
    };
    std::map<SdrView*, EditGate> gates;
    void setGate(SdrView& view, PdfFastDocument::EditState state)
    {
        auto& gate = gates[&view];
        gate.state = state;
        const bool blocked = state != PdfFastDocument::EditState::Ready;
        if (auto* page = view.GetSdrPageView())
            page->SetContentReadOnly(blocked);
        if (blocked)
            view.UnmarkAllObj();
        gate.changed.Call(blocked);
    }
    rtl::Reference<SdrGrafObj> running;
    int runningPage = -1;
    bool runningPrefetch = false;
    sal_uInt64 runningGeneration = 0;
    struct PrefetchedEdit
    {
        rtl::Reference<SdrGrafObj> original;
        // Transport spool only. The UI-thread replay happens on the commit
        // path, after input settles; it is never run speculatively.
        pdffast::NativeImport::Result result;
    };
    std::deque<PrefetchedEdit> prefetchedEdits;
    std::set<sal_uInt64> prefetchAttempted;
    // Incremental UI-thread commit. Staging happens once; object insertion is
    // sliced by COMMIT_SLICE with event pumping between slices, so ordinary
    // interaction stays responsive without cancelling the task. Staged objects are inserted
    // below the opaque PDF placeholder; removing the placeholder is the
    // final one-turn swap.
    struct Commit
    {
        enum class Phase
        {
            // The replay/clone is running on the UI thread. The vector below
            // is not published yet and must never be treated as a completed
            // (possibly blank) page by synchronous save/export barriers.
            Staging,
            // Objects are complete and validated; insertion may start.
            ReadyToInsert,
            // Sliced insertion is in progress. A synchronous barrier may finish
            // the remaining slices and finalize the commit.
            Inserting,
            // The placeholder was swapped and the commit is being released.
            Completed
        };
        Phase phase = Phase::Staging;
        rtl::Reference<SdrGrafObj> original;
        // Page identity only: the SdrPage may be deleted between slices.
        sal_uInt64 pageId = 0;
        sal_uInt64 generation = 0;
        Page* entry = nullptr;
        std::vector<rtl::Reference<SdrObject>> objects;
        std::size_t next = 0;
        sal_uInt32 originalPosition = 0;
        sal_uInt64 metadataUs = 0;
        sal_uInt64 stagingUs = 0;
        sal_uInt64 insertUs = 0;
        // Unlocking the model after a slice flushes deferred broadcasts and
        // reformats edge objects document-wide; it is slice overhead too.
        sal_uInt64 unlockUs = 0;
        sal_uInt64 maxSliceUs = 0;
        sal_uInt64 slices = 0;
        Clock::time_point started{};
        // View windows whose painting is suspended for the duration of the
        // sliced insert. Every slice would otherwise repaint the whole page
        // into a window that keeps showing the opaque placeholder, which is
        // the dominant cost of a heavy commit (measured 91% of the gap on a
        // 4254-object page). Invalidations accumulate and are replayed once
        // when the commit ends.
        std::vector<vcl::Window*> paintFrozen;
    };
    std::optional<Commit> commit;
    bool startCommit(const rtl::Reference<SdrGrafObj>&, const pdffast::NativeImport::Result&,
                     sal_uInt64 generation);
    bool advanceCommit();
    bool insertCommitSlice(Commit&, bool unlimited);
    void freezeCommitPaint(Commit&);
    void thawCommitPaint(Commit&);
    void finalizeCommit();
    void abortCommit(bool failure, const char* reason);
    bool finishCommitNow();
    void completeCommitViews(const rtl::Reference<SdrGrafObj>&, sal_uInt64 pageId, bool ready);
    // Direction the user is traveling; the next request in that direction is
    // transported first.
    int navigationDirection = 1;
    int previousEditPage = -1;
    bool prefetchEdits();
    std::vector<rtl::Reference<SdrObject>>
    stagePageObjects(const rtl::Reference<SdrGrafObj>& original,
                     const pdffast::NativeImport::Result& result, bool interruptible,
                     const pdffast::EditTaskControl* control);
    std::optional<pdffast::NativeImport::Result> pendingEditResult;
    // Transport result whose UI replay was paused/invalidated. For
    // non-detached results its helper lease stays held, so a same-target retry
    // replays the same spool instead of waiting for another transport round trip.
    std::optional<pdffast::NativeImport::Result> stagedResult;
    rtl::Reference<SdrGrafObj> stagedOriginal;
    sal_uInt64 stagedGeneration = 0;
    bool stagedLease = false;
    void dropStagedResult()
    {
        if (!stagedResult)
            return;
        stagedResult.reset();
        stagedOriginal.clear();
        stagedGeneration = 0;
        if (stagedLease)
        {
            stagedLease = false;
            importer->release();
        }
    }
    // Retained import chain of a paused replay. The temporary Draw shell, its
    // OA importer and the pdf-fast filter service stay alive between same-target
    // retries, so a paused emit continues at the page position where it
    // stopped instead of re-parsing and re-emitting the page. Only one page
    // keeps a session; synchronous staging (save/API) never resumes one.
    struct StagingSession
    {
        rtl::Reference<SdrGrafObj> original;
        SfxObjectShellLock shell;
        DrawDocShell* nativeShell = nullptr;
        css::uno::Reference<css::document::XFilter> filter;
        // The page reached the native model; a retry only redoes BurnIn/Clone.
        bool imported = false;
    };
    std::unique_ptr<StagingSession> stagingSession;
    void dropStaging()
    {
        if (!stagingSession)
            return;
        const auto closeStart = Clock::now();
        const int page = stagingSession->original.is()
                             ? stagingSession->original->GetGraphic().getPageNumber()
                             : -1;
        stagingSession->filter.clear();
        stagingSession->shell->DoClose();
        stagingSession->shell.Clear();
        stagingSession.reset();
        SAL_INFO("pdffast", "native-edit-close pdf_page="
                                << page << " close_us="
                                << std::chrono::duration_cast<std::chrono::microseconds>(
                                       Clock::now() - closeStart)
                                       .count());
    }
    // Set by startCommit when staging was abandoned because the target became
    // stale. stagingCancelled distinguishes that from a generic interruption.
    bool stagingInterrupted = false;
    Clock::time_point lastScroll{};
    Timer poll{ "Draw PDF tile delivery" };
    pdffast::TileFailureTracker failedTiles;
    Timer tileRetry{ "Draw PDF tile retry" };
    void wake()
    {
        // Sidebar retries run every 10 ms. Restarting a 16 ms timer on every
        // request would postpone delivery forever while thumbnails are pending.
        if (!poll.IsActive())
            poll.Start();
    }
    bool tileBlocked(const TileKey& key, Clock::time_point now) const
    {
        return failedTiles.blocked(key, now);
    }
    void noteTileFailure(const TileKey& key, const OUString& message)
    {
        // Bounded exponential backoff prevents a rejected request from spinning
        // the worker while still allowing a transient failure to recover. The
        // tracker may evict older entries while recording this one, so only the
        // returned attempt count is used for logging afterwards.
        const unsigned attempts = failedTiles.noteFailure(key, Clock::now());
        const bool fullPage = pdffast::isFullPageTile(key);
        SAL_WARN("pdffast", "native-tile-failed page="
                                << key.page << " kind=" << (fullPage ? "preview" : "tile")
                                << " request=" << key.width << 'x' << key.height << '@' << key.x
                                << ',' << key.y << " page_size=" << key.pageWidth << 'x'
                                << key.pageHeight << " attempt=" << attempts
                                << " reason=" << message);
    }
    void noteTileSuccess(const TileKey& key) { failedTiles.noteSuccess(key); }
    void armTileRetry()
    {
        if (failedTiles.empty() || failed)
            return;
        const auto now = Clock::now();
        // Expired entries are already eligible for the next schedule() request;
        // only future backoffs need a timer, otherwise a pending retry would
        // re-arm a 1 ms timer continuously while the worker renders it.
        const auto next = failedTiles.nextRetry(now);
        if (!next)
            return;
        const auto delay = *next - now;
        tileRetry.Stop();
        tileRetry.SetTimeout(std::max<std::chrono::milliseconds::rep>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(delay).count()));
        tileRetry.Start();
    }
    void arrangeInteractiveCleanup()
    {
        if (!pendingInteractiveCleanup || preparing || advancingCommit)
            return;
        pendingInteractiveCleanup = false;
        abortCommit(false, "edit-mode-off");
        dropStagedResult();
        dropStaging();
    }
    Idle metadataIdle{ "Draw PDF deferred metadata" };
    // Deterministic UI-thread checkpoint hook used only by regression tests.
    PdfFastDocument::TestHook testHook = nullptr;
    void* testHookData = nullptr;
    void invokeTestHook(PdfFastDocument::TestPhase phase)
    {
        if (testHook)
            testHook(testHookData, phase);
    }
    std::mutex editEventMutex;
    ImplSVEvent* editEvent = nullptr;
    DECL_LINK(EditCompleted, void*, void);
    std::unique_ptr<vcl::PDFMetadataReader> metadata;
    // Deferred metadata is parsed on one background thread; the UI only applies
    // the finished result. PDFium calls stay serialized by the process-wide
    // guard, so the page open no longer blocks a flip. Stamp-bitmap pages are
    // declined by the worker-safe read and fall back to the UI thread.
    std::thread metadataWorker;
    std::mutex metadataMutex;
    Page* metadataReadEntry = nullptr; // guarded by metadataMutex
    std::optional<vcl::PDFGraphicResult> metadataReadResult; // guarded by metadataMutex
    std::atomic<bool> metadataReadDone{ false };
    std::mutex metadataEventMutex;
    ImplSVEvent* metadataEvent = nullptr;
    DECL_LINK(MetadataReady, void*, void);
    bool firstContent = false;
    bool failed = false;
    bool preparing = false;
    // The chained commit pumps the event loop between slices; nested delivery
    // or a barrier may reach processEdits while the outer frame still owns the
    // commit (and its references). They must not advance or abort it.
    bool advancingCommit = false;
    bool editMode = false;

    static auto borders(const SdrPage& page)
    {
        return std::array<sal_Int32, 4>{ page.GetLeftBorder(), page.GetUpperBorder(),
                                         page.GetRightBorder(), page.GetLowerBorder() };
    }

    static auto primitives(const SdrObject& object)
    {
        drawinglayer::primitive2d::Primitive2DContainer result;
        object.GetViewContact().getViewIndependentPrimitive2DContainer(result);
        return result;
    }

    static auto background(const SdrPage& page)
    {
        drawinglayer::primitive2d::Primitive2DContainer result;
        // Page fill and master descriptor, excluding the page's object hierarchy.
        auto& contact = page.GetViewContact();
        contact.GetViewContact(2).getViewIndependentPrimitive2DContainer(result);
        contact.GetViewContact(3).getViewIndependentPrimitive2DContainer(result);
        return result;
    }

    static void markDirty(Page& entry)
    {
        entry.dirty = true;
        // Keep the immutable baseline. An edit followed by a complete undo can
        // still be compared against it safely at export time.
    }

    void Notify(SfxBroadcaster&, const SfxHint& hint) override
    {
        // Import and metadata delivery are internal changes, not user edits.
        if (preparing || hint.GetId() != SfxHintId::ThisIsAnSdrHint)
            return;
        const auto& change = static_cast<const SdrHint&>(hint);
        switch (change.GetKind())
        {
            case SdrHintKind::ObjectChange:
            case SdrHintKind::ObjectInserted:
            case SdrHintKind::ObjectRemoved:
            {
                const auto* page = change.GetPage();
                for (auto& entry : pages)
                    if (!page || page->IsMasterPage() || entry.pageId == page->GetUniqueID())
                        markDirty(entry);
                break;
            }
            case SdrHintKind::LayerChange:
            case SdrHintKind::LayerOrderChange:
            case SdrHintKind::ModelCleared:
                for (auto& entry : pages)
                    markDirty(entry);
                break;
            default:
                break; // Selection, navigation and page order do not change content.
        }
    }

    void rememberContent(Page& entry, SdrPage& page)
    {
        entry.content.clear();
        entry.layers.clear();
        entry.sourceContent.clear();
        if (entry.dirty)
            return;
        for (size_t n = 0; n < page.GetObjCount(); ++n)
            entry.content.push_back(primitives(*page.GetObj(n)));
        for (size_t n = 0; n < page.GetObjCount(); ++n)
            entry.layers.push_back(page.GetObj(n)->GetLayer());
    }

    bool editPending(int page) const
    {
        if (commit && commit->original.is()
            && commit->original->GetGraphic().getPageNumber() == page)
            return true;
        return std::any_of(intents.begin(), intents.end(), [&](const auto& intent) {
            return intent.second.original.is()
                   && intent.second.original->GetGraphic().getPageNumber() == page;
        });
    }

    void setEditMode(bool enabled)
    {
        if (editMode == enabled)
            return;
        editMode = enabled;
        SAL_INFO("pdffast", "native-edit-mode enabled=" << editMode);
        if (editMode)
            return;

        // Leaving edit mode invalidates every pending page intent and the
        // currently running replay/commit. Destructive cleanup is deferred
        // while an outer staging/commit frame still owns those objects.
        ++editGeneration;
        if (activeControl)
            activeControl->cancel();
        intents.clear();
        prefetchedEdits.clear();
        prefetchAttempted.clear();
        if (preparing || advancingCommit)
            pendingInteractiveCleanup = true;
        else
        {
            dropStagedResult();
            dropStaging();
            // The placeholder is still intact, so the page returns to its
            // read-only preview.
            abortCommit(false, "edit-mode-off");
        }
        for (auto & [ view, gate ] : gates)
            if (gate.state != PdfFastDocument::EditState::Ready)
                setGate(*view, PdfFastDocument::EditState::Ready);
        if (running.is())
            importer->cancel();
        wake();
    }

    explicit Impl(SdDrawDocument& document)
        : doc(document)
    {
        for (sal_uInt16 i = 0; i < doc.GetSdPageCount(PageKind::Standard); ++i)
        {
            auto* page = doc.GetSdPage(i, PageKind::Standard);
            rtl::Reference<SdrGrafObj> original;
            for (size_t n = 0; n < page->GetObjCount(); ++n)
            {
                auto* graphic = dynamic_cast<SdrGrafObj*>(page->GetObj(n));
                if (graphic && graphic->GetGraphic().GetSharedGfxLink()
                    && graphic->GetGraphic().GetSharedGfxLink()->GetType()
                           == GfxLinkType::NativePdf)
                {
                    original = graphic;
                    break;
                }
            }
            pages.emplace_back(original.get());
            auto& entry = pages.back();
            entry.pageId = page->GetUniqueID();
            entry.size = page->GetSize();
            entry.borders = borders(*page);
            entry.background = background(*page);
            entry.sourceLinks = page->getLinkAnnotations();
            if (original.is())
                entry.sourceContent = primitives(*original);
            entry.dirty = page->GetObjCount() != 1;
            rawPages.emplace(original.get(), &pages.back());
        }
        const auto link = pages.front().original->GetGraphic().GetSharedGfxLink();
        // Use the very same imported source as the native graphics, never reopen
        // a path that may have changed after import. Session pins the immutable
        // storage on this thread before its worker starts, with no source copy.
        const auto& bytes = link->getDataContainer();
        source = bytes.getDataShared();
        session = std::make_unique<pdffast::Session>(bytes);
        // Create the default event window on the UI thread before workers use it.
        Application::GetDefaultDevice();
        importer = std::make_unique<pdffast::NativeImport>(source, std::chrono::minutes(2), [this] {
            std::scoped_lock lock(editEventMutex);
            if (!editEvent)
                editEvent = Application::PostUserEvent(LINK(this, Impl, EditCompleted));
        });
        poll.SetTimeout(16);
        poll.SetInvokeHandler(LINK(this, Impl, Deliver));
        tileRetry.SetInvokeHandler(LINK(this, Impl, TileRetry));
        metadataIdle.SetPriority(TaskPriority::LOWEST);
        metadataIdle.SetInvokeHandler(LINK(this, Impl, ReadMetadata));
        StartListening(doc);
        wake();
    }

    // A cloned/reordered/undo-restored raw page still refers to the same frozen
    // PDF. Discover by object identity, but address raster work by PDF page index.
    Page* findPage(SdrPage& page)
    {
        for (size_t n = 0; n < page.GetObjCount(); ++n)
        {
            auto* object = dynamic_cast<SdrGrafObj*>(page.GetObj(n));
            if (!object)
                continue;
            const auto& graphic = object->GetGraphic();
            const auto link = graphic.GetSharedGfxLink();
            if (!link || link->GetType() != GfxLinkType::NativePdf
                || link->getDataContainer().getDataShared() != source)
                continue;
            if (const auto found = rawPages.find(object); found != rawPages.end())
                return found->second;
            pages.emplace_back(object);
            // No original edit baseline is available for a discovered clone.
            pages.back().dirty = true;
            rawPages.emplace(object, &pages.back());
            return &pages.back();
        }
        return nullptr;
    }

    bool preparePage(SdrPage&, SdrView*, const pdffast::NativeImport::Result* = nullptr);
    bool processEdits();
    // Applies one parsed page on the UI thread: annotation objects and links
    // belong to the model. The parse may have run on the metadata worker.
    bool applyMetadata(Page& entry, SdrPage& target, const vcl::PDFGraphicResult& result)
    {
        const auto started = Clock::now();
        try
        {
            const bool changed = doc.IsChanged();
            const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
            const bool undo = doc.IsUndoEnabled();
            const bool locked = doc.isLocked();
            doc.EnableUndo(false);
            doc.setLock(true);
            comphelper::ScopeGuard restore([&] {
                doc.setLock(locked);
                doc.EnableUndo(undo);
                doc.SetChanged(changed);
                if (auto* shell = doc.GetDocSh())
                    shell->SetModified(modified);
            });
            // A malformed annotation must not leave a half-applied page that would
            // duplicate annotations when the user retries.
            auto& page = static_cast<SdPage&>(target);
            const auto annotations = page.getAnnotations();
            const auto links = page.getLinkAnnotations();
            bool applied = false;
            comphelper::ScopeGuard rollback([&] {
                if (applied)
                    return;
                const auto partial = page.getAnnotations();
                for (const auto& annotation : partial)
                    if (std::find(annotations.begin(), annotations.end(), annotation)
                        == annotations.end())
                        page.removeAnnotationNoNotify(annotation);
                page.setLinkAnnotations(links);
            });
            SdPdfFilter::ApplyPageMetadata(page, result);
            entry.sourceLinks = result.GetLinksInfo();
            applied = true;
            entry.metadataReady = true;
            entry.metadataFailed = false;
            target.ActionChanged();
            SAL_INFO("pdffast", "native-metadata page="
                                    << result.GetGraphic().getPageNumber()
                                    << " annotations=" << result.GetAnnotations().size()
                                    << " links=" << result.GetLinksInfo().size() << " apply_us="
                                    << std::chrono::duration_cast<std::chrono::microseconds>(
                                           Clock::now() - started)
                                           .count());
            return true;
        }
        catch (const css::uno::Exception& error)
        {
            SAL_WARN("pdffast", "Deferred PDF metadata failed: " << error.Message);
        }
        catch (const std::exception& error)
        {
            SAL_WARN("pdffast", "Deferred PDF metadata failed: " << error.what());
        }
        return false;
    }
    // Starts the one background parse for an entry that is still pending.
    void startMetadataRead(Page& entry)
    {
        if (!metadata || metadataWorker.joinable())
            return;
        const int index = entry.original->GetGraphic().getPageNumber();
        {
            std::scoped_lock lock(metadataMutex);
            metadataReadEntry = &entry;
            metadataReadResult.reset();
        }
        metadataReadDone = false;
        metadataWorker = std::thread([this, index] {
            std::optional<vcl::PDFGraphicResult> result;
            const auto started = Clock::now();
            try
            {
                result = metadata->ReadPageWorkerSafe(index);
            }
            catch (const std::exception& error)
            {
                SAL_WARN("pdffast", "Deferred PDF metadata read failed: " << error.what());
            }
            catch (...)
            {
                SAL_WARN("pdffast", "Deferred PDF metadata read failed");
            }
            const auto readUs
                = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started)
                      .count();
            SAL_INFO("pdffast", "native-metadata-read page=" << index
                                                             << " worker=1 success=" << bool(result)
                                                             << " read_us=" << readUs);
            {
                std::scoped_lock lock(metadataMutex);
                metadataReadResult = std::move(result);
            }
            metadataReadDone = true;
            // The UI applies the result in its metadata idle; wake it.
            std::scoped_lock lock(metadataEventMutex);
            if (!metadataEvent)
                metadataEvent = Application::PostUserEvent(LINK(this, Impl, MetadataReady));
        });
    }
    // Joins the background reader and moves its result out. UI thread only;
    // never called with a lock the worker could need.
    std::optional<vcl::PDFGraphicResult> finishMetadataRead(Page*& entry)
    {
        entry = nullptr;
        if (metadataWorker.joinable())
            metadataWorker.join();
        metadataReadDone = false;
        std::optional<vcl::PDFGraphicResult> result;
        {
            std::scoped_lock lock(metadataMutex);
            entry = metadataReadEntry;
            metadataReadEntry = nullptr;
            result = std::move(metadataReadResult);
            metadataReadResult.reset();
        }
        return result;
    }
    bool ensureMetadata(SdrPage& target)
    {
        auto* entry = findPage(target);
        if (!entry || entry->metadataReady)
            return true;
        if (!metadata)
            return false;
        // A barrier must not race the background reader. Consume its result
        // first; it is already this page's metadata in the common case.
        if (metadataWorker.joinable() || metadataReadDone)
        {
            Page* readEntry = nullptr;
            auto pending = finishMetadataRead(readEntry);
            auto* pendingTarget = readEntry && readEntry->original.is()
                                      ? readEntry->original->getSdrPageFromSdrObject()
                                      : nullptr;
            if (pending && pendingTarget && pendingTarget->GetUniqueID() == readEntry->pageId
                && &pendingTarget->getSdrModelFromSdrPage() == &doc && !readEntry->metadataReady)
                applyMetadata(*readEntry, *pendingTarget, *pending);
            if (entry->metadataReady)
                return true;
        }
        entry->metadataFailed = true;
        const auto readStart = Clock::now();
        try
        {
            auto result = metadata->ReadPage(entry->original->GetGraphic().getPageNumber());
            const auto readUs
                = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - readStart)
                      .count();
            SAL_INFO("pdffast",
                     "native-metadata-read page=" << entry->original->GetGraphic().getPageNumber()
                                                  << " worker=0 success=" << bool(result)
                                                  << " read_us=" << readUs);
            if (!result)
                return false;
            return applyMetadata(*entry, target, *result);
        }
        catch (const css::uno::Exception& error)
        {
            SAL_WARN("pdffast", "Deferred PDF metadata failed: " << error.Message);
        }
        catch (const std::exception& error)
        {
            SAL_WARN("pdffast", "Deferred PDF metadata failed: " << error.what());
        }
        return false;
    }

    ~Impl()
    {
        // The document resets this adapter before its pages die; staged
        // objects still inserted must leave the page with it, and the released
        // references must never outlive their page.
        if (activeControl)
            activeControl->cancel();
        abortCommit(false, "shutdown");
        EndListeningAll();
        poll.Stop();
        tileRetry.Stop();
        metadataIdle.Stop();
        // Join the metadata parser before the reader and the model die; it may
        // have queued one UI event.
        if (metadataWorker.joinable())
            metadataWorker.join();
        metadataReadDone = false;
        {
            std::scoped_lock lock(metadataMutex);
            metadataReadEntry = nullptr;
            metadataReadResult.reset();
        }
        if (metadataEvent)
            Application::RemoveUserEvent(metadataEvent);
        prefetchedEdits.clear();
        dropStaging(); // closes the import shell before the original page dies
        importer.reset(); // join the producer before removing its queued UI event
        if (editEvent)
            Application::RemoveUserEvent(editEvent);
        session.reset(); // cancel and join before the model or original graphics die
    }

    rtl::Reference<SdrPage> importEditablePage(const rtl::Reference<SdrGrafObj>& original,
                                               const pdffast::NativeImport::Result& result,
                                               bool interruptible,
                                               const pdffast::EditTaskControl* control)
    {
        using namespace css;
        // Staging runs in one UI-thread turn; keep every sub-step timed so a
        // page that feels slow can be attributed without a profiler. With
        // interruptible set (interactive commit), the recorded replay polls
        // the task control token (page switch/edit exit) and pauses at a clean
        // page boundary. Mouse movement, repaint and same-page scroll/zoom do
        // not set it, so ordinary interaction never abandons the conversion.
        const auto micros = [](auto duration) {
            return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
        };
        const Graphic& graphic = original->GetGraphic();
        const auto link = graphic.GetSharedGfxLink();
        if (!link || graphic.getPageNumber() < 0)
            throw std::runtime_error("Missing native PDF page");
        const auto bytes = link->getDataContainer().getDataShared();
        if (!bytes || bytes->empty())
            throw std::runtime_error("Missing native PDF source");
        if (result.success && result.page != graphic.getPageNumber())
            throw std::runtime_error("Native PDF transport failed");

        // Resume only an interrupted command replay of this same page: the
        // session owns its shell and filter, and the previous emit is still
        // open inside them at a clean page position.
        const bool resume = interruptible && result.success && stagingSession
                            && stagingSession->original == original;
        if (resume)
            SAL_INFO("pdffast",
                     "native-edit-resume pdf_page=" << graphic.getPageNumber()
                                                    << " imported=" << stagingSession->imported);
        if (!resume)
            dropStaging(); // a sync barrier or another page never resumes

        // The asynchronous command transport is an optimization around the
        // native Draw importer. Complex pages can make that transport fail
        // after the helper has already produced partial output. Fall back to
        // the ordinary native filter from the frozen source instead of leaving
        // an otherwise editable page permanently read-only.
        std::unique_ptr<utl::TempFileNamed> fallbackSource;
        OUString inputUrl(u"private:stream"_ustr);
        uno::Sequence<beans::PropertyValue> fallbackProperties;
        if (!result.success)
        {
            fallbackSource = std::make_unique<utl::TempFileNamed>();
            fallbackSource->EnableKillingFile();
            SvFileStream stream(fallbackSource->GetURL(), StreamMode::WRITE);
            stream.WriteBytes(bytes->data(), bytes->size());
            stream.Close();
            if (stream.GetError())
                throw std::runtime_error("Cannot create native PDF fallback source");
            inputUrl = fallbackSource->GetURL();
            fallbackProperties = comphelper::InitPropertySequence({
                { "URL", uno::Any(inputUrl) },
                { "FilterName", uno::Any(u"draw_pdf_import"_ustr) },
                { "FilterOptions", uno::Any(u"LoongOfficePdfPage="_ustr
                                            + OUString::number(graphic.getPageNumber() + 1)) },
            });
            SAL_INFO("pdffast", "native-edit-fallback page=" << graphic.getPageNumber());
        }

        // Anything but a kept (paused) session is closed on exit, including a
        // freshly armed one after a successful or failed staging run.
        bool keepSession = false;
        comphelper::ScopeGuard releaseSession([&] {
            if (!keepSession)
                dropStaging();
        });
        if (!resume)
        {
            // Initialize an import/data model. Completing a new Draw document
            // here installs defaults such as automatic kerning which the normal
            // PDF loading path does not use, changing the imported text layout.
            auto* fresh = new DrawDocShell(SfxObjectCreateMode::EMBEDDED, true, DocumentType::Draw);
            // Arm the session before anything that can throw so the guard above
            // closes the temporary model on every exit path below.
            stagingSession = std::make_unique<StagingSession>();
            stagingSession->original = original;
            stagingSession->shell = SfxObjectShellLock(fresh);
            stagingSession->nativeShell = fresh;
            if (!fresh->DoInitNew())
                throw std::runtime_error("Cannot initialize native PDF import document");
            const auto context = comphelper::getProcessComponentContext();
            uno::Reference<container::XNameAccess> factory(
                context->getServiceManager()->createInstanceWithContext(
                    u"com.sun.star.document.FilterFactory"_ustr, context),
                uno::UNO_QUERY_THROW);
            uno::Sequence<beans::PropertyValue> definition;
            if (!(factory->getByName(u"draw_pdf_import"_ustr) >>= definition))
                throw std::runtime_error("Missing native Draw PDF filter definition");
            OUString service;
            for (const auto& property : definition)
                if (property.Name == "FilterService")
                    property.Value >>= service;
            if (service.isEmpty())
                throw std::runtime_error("Missing native Draw PDF filter service");
            uno::Reference<document::XFilter> filter(
                context->getServiceManager()->createInstanceWithContext(service, context),
                uno::UNO_QUERY_THROW);
            uno::Reference<lang::XInitialization>(filter, uno::UNO_QUERY_THROW)
                ->initialize({ uno::Any(definition) });
            uno::Reference<document::XImporter>(filter, uno::UNO_QUERY_THROW)
                ->setTargetDocument(fresh->GetModel());
            // Keep the converter before invoking it: a paused emit must survive
            // in it for the retry.
            stagingSession->filter = filter;
        }
        DrawDocShell* nativeShell = stagingSession->nativeShell;

        // Invoke the default desktop filter directly. Loading through sfx would
        // route back into the PDFium read-only filter when PDF Fast is enabled.
        // Replay only a completed helper job. Files, helper startup/parse and
        // pipe waits happened on the transport worker; UNO/VCL stay on this thread.
        uno::Sequence<beans::PropertyValue> replayProperties = comphelper::InitPropertySequence({
            { "URL", uno::Any(inputUrl) },
            { "LoongOfficePdfCommands", uno::Any(result.commands) },
            { "LoongOfficePdfBinary", uno::Any(result.binary) },
            { "FilterName", uno::Any(u"draw_pdf_import"_ustr) },
            { "FilterOptions", uno::Any(u"LoongOfficePdfPage="_ustr
                                        + OUString::number(graphic.getPageNumber() + 1)) },
        });
        if (interruptible)
        {
            // Private pdfimport switch: the replay polls the task control token
            // and abandons itself only when the target becomes stale. The
            // property is never passed by ordinary PDF import.
            replayProperties.realloc(replayProperties.getLength() + 2);
            beans::PropertyValue property;
            property.Name = "LoongOfficePdfInterruptible";
            property.Value <<= true;
            replayProperties.getArray()[replayProperties.getLength() - 2] = property;
            beans::PropertyValue cancelProperty;
            cancelProperty.Name = "LoongOfficePdfCancelContext";
            cancelProperty.Value <<= sal_Int64(reinterpret_cast<intptr_t>(control));
            replayProperties.getArray()[replayProperties.getLength() - 1] = cancelProperty;
        }
        const auto validateSession = [&] {
            if (!stagingSession || stagingSession->original != original
                || !stagingSession->nativeShell || stagingSession->nativeShell != nativeShell
                || !stagingSession->shell || !stagingSession->filter.is())
                throw std::runtime_error("Native PDF staging session lost");
        };
        const auto cancelled = [&] {
            if (!interruptible || !control)
                return false;
            // Revalidate the owner/page/task after every pump as well as the
            // explicit invalidation token.
            return control->isCancelled() || !stagingTaskValid(original, control);
        };
        const auto checkCancelled = [&] {
            if (!cancelled())
                return;
            keepSession = result.success;
            throw StagingInterrupted();
        };
        const auto pumpAndCheck = [&] {
            if (!interruptible)
                return;
            checkCancelled();
            validateSession();
            Application::Reschedule(false);
            invokeTestHook(PdfFastDocument::TestPhase::Staging);
            checkCancelled();
            validateSession();
        };
        // A retry after a later staging phase only needs BurnIn/Clone: the
        // page already reached the native model before the session paused.
        const auto started = Clock::now();
        bool imported = true;
        if (!(resume && stagingSession->imported))
        {
            validateSession();
            imported = result.success ? stagingSession->filter->filter(replayProperties)
                                      : stagingSession->filter->filter(fallbackProperties);
            // The replay already stopped on invalidation; stop before the
            // remaining staging phases too instead of paying for objects
            // nobody will use. A command replay chain survives the retry; a
            // native fallback re-parses from the frozen source.
            checkCancelled();
            pumpAndCheck();
        }
        validateSession();
        auto& nativeDoc = *nativeShell->GetDoc();
        const auto count = nativeDoc.GetSdPageCount(PageKind::Standard);
        SAL_INFO("pdffast", "native-edit-import backend="
                                << (result.success ? "session" : "native-fallback")
                                << " pdf_page=" << graphic.getPageNumber() << " resumed=" << resume
                                << " success=" << imported << " pages=" << count << " total_us="
                                << std::chrono::duration_cast<std::chrono::microseconds>(
                                       Clock::now() - started)
                                       .count());
        // Also reject a stale xpdfimport which silently ignores the private page
        // option: editing must never import an entire document behind the UI.
        if (!imported || count != 1)
            throw std::runtime_error("Native single-page PDF import failed");
        // From here on a retry resumes the retained chain instead of replaying
        // the page again.
        stagingSession->imported = true;

        // PDF styles have no external semantic identity. Materialize them using
        // Draw's own style-to-hard-attributes implementation before crossing
        // models; otherwise a same-name destination style can change rendering.
        pumpAndCheck();
        const auto burnInStart = Clock::now();
        nativeDoc.BurnInStyleSheetAttributes();
        pumpAndCheck();
        const auto burnInUs = micros(Clock::now() - burnInStart);
        const auto cloneStart = Clock::now();
        validateSession();
        auto staged = nativeDoc.GetSdPage(0, PageKind::Standard)->CloneSdrPage(doc);
        const auto cloneUs = micros(Clock::now() - cloneStart);
        if (!staged.is())
            throw std::runtime_error("Cannot stage native PDF page objects");
        pumpAndCheck();
        const auto flattenStart = Clock::now();
        // Never retain the temporary document through a master-page reference.
        if (staged->TRG_HasMasterPage())
            staged->TRG_ClearMasterPage();
        // Page properties also have a stylesheet parent, independent of the
        // objects. Flatten inherited fill items before closing the source shell.
        auto& pageProperties = staged->getSdrPageProperties();
        SfxItemSet pageAttributes(pageProperties.GetItemSet());
        pageAttributes.SetParent(nullptr);
        SfxWhichIter which(pageProperties.GetItemSet());
        for (sal_uInt16 id = which.FirstWhich(); id; id = which.NextWhich())
        {
            const SfxPoolItem* item = nullptr;
            if (which.GetItemState(true, &item) == SfxItemState::SET)
                pageAttributes.Put(*item);
        }
        pageProperties.SetStyleSheet(nullptr);
        pageProperties.PutItemSet(pageAttributes);
        const auto flattenUs = micros(Clock::now() - flattenStart);

        // Native page cloning preserves geometry, groups and connector links.
        // Map layer IDs by name, without Paste()'s recentering or layer override.
        const auto layerStart = Clock::now();
        auto& targetLayers = doc.GetLayerAdmin();
        const auto& sourceLayers = nativeDoc.GetLayerAdmin();
        std::map<SdrLayerID, SdrLayerID> layerIds;
        SdrObjListIter objects(staged.get(), SdrIterMode::DeepWithGroups);
        while (objects.IsMore())
        {
            auto* object = objects.Next();
            auto mapped = layerIds.find(object->GetLayer());
            if (mapped == layerIds.end())
            {
                const auto* layer = sourceLayers.GetLayerPerID(object->GetLayer());
                if (!layer)
                    throw std::runtime_error("Missing native PDF object layer");
                auto* target = targetLayers.GetLayer(layer->GetName());
                if (!target)
                    target = targetLayers.NewLayer(layer->GetName());
                mapped = layerIds.emplace(object->GetLayer(), target->GetID()).first;
            }
            // The staged page is standalone and not displayed: SetLayer would
            // broadcast one ObjectChange into the live document per object (and
            // create a ViewContact for each), which dominated staging on pages
            // with thousands of objects. Insertion broadcasts normally later.
            object->NbcSetLayer(mapped->second);
        }
        const auto layerUs = micros(Clock::now() - layerStart);
        SAL_INFO("pdffast", "native-edit-staging pdf_page="
                                << graphic.getPageNumber() << " burnin_us=" << burnInUs
                                << " clone_us=" << cloneUs << " flatten_us=" << flattenUs
                                << " layer_us=" << layerUs << " objects=" << staged->GetObjCount());
        return staged;
    }

    void collectAdjacent(const SdrPage& current, OutputDevice& output, Viewport& viewport)
    {
        const auto number = current.GetPageNum();
        const int index = (int(number) - 1) / 2;
        const int count = doc.GetSdPageCount(PageKind::Standard);
        if (number == 0 || index < 0 || index >= count
            || doc.GetSdPage(index, PageKind::Standard) != &current)
            return;
        const auto window
            = output.PixelToLogic(tools::Rectangle(Point(), output.GetOutputSizePixel()));
        for (const int adjacent : { index + 1, index - 1 })
        {
            if (adjacent < 0 || adjacent >= count)
                continue;
            const auto* neighbor = doc.GetSdPage(adjacent, PageKind::Standard);
            if (neighbor->GetObjCount() != 1)
                continue;
            const auto known = rawPages.find(neighbor->GetObj(0));
            if (known == rawPages.end() || known->second->prepared || !known->second->original.is())
                continue;
            const auto& original = known->second->original;
            const auto bounds = original->GetLogicRect();
            if (bounds.IsEmpty() || original->GetRotateAngle() != Degree100(0)
                || original->GetShearAngle() != Degree100(0))
                continue;
            const int page = original->GetGraphic().getPageNumber();
            viewport.adjacent.push_back(
                pdffast::pagePreview(page, bounds.GetWidth(), bounds.GetHeight()));
            const Size pixels = output.LogicToPixel(bounds.GetSize());
            const int width = std::clamp<tools::Long>(pixels.Width(), 1, 1000000);
            const int height = std::clamp<tools::Long>(pixels.Height(), 1, 1000000);
            const double sx = double(width) / bounds.GetWidth();
            const int left = std::clamp(int((window.Left() - bounds.Left()) * sx), 0, width - 1);
            const int right = std::clamp(int(std::ceil((window.Right() - bounds.Left()) * sx)),
                                         left + 1, width);
            const int firstX = left / 512 * 512;
            const int firstY = adjacent > index ? 0 : (height - 1) / 512 * 512;
            const int step = adjacent > index ? 512 : -512;
            int added = 0;
            for (int y = firstY; y >= 0 && y < height && added < 8; y += step)
            {
                if (std::abs(y - firstY) >= 1024)
                    break;
                for (int x = firstX; x < right && added < 8; x += 512, ++added)
                    viewport.adjacentSharp.push_back({ page, width, height, x, y,
                                                       std::min(512, width - x),
                                                       std::min(512, height - y) });
            }
        }
    }

    void schedule()
    {
        std::map<TileKey, std::size_t> visible, previews;
        std::vector<pdffast::Request> requests;
        std::set<TileKey> queued;
        const auto now = Clock::now();
        for (auto it = viewports.begin(); it != viewports.end();)
            if (now - it->second.seen > std::chrono::seconds(2))
                it = viewports.erase(it);
            else
                ++it;
        for (auto it = thumbnails.begin(); it != thumbnails.end();)
            if (now - it->second.seen > std::chrono::seconds(2))
                it = thumbnails.erase(it);
            else
                ++it;
        auto add = [&](const TileKey& key, bool speculative) {
            if (!cache.contains(key) && !tileBlocked(key, now) && queued.insert(key).second)
                requests.push_back({ key.page, key, speculative });
        };
        for (const auto& entry : viewports)
        {
            const auto& viewport = entry.second;
            if (viewport.native)
                continue;
            previews[viewport.preview] = cost(viewport.preview);
            visible[viewport.preview] = cost(viewport.preview);
            add(viewport.preview, false);
        }
        // Visible navigation previews must not wait for a full main-view
        // refinement. Non-visible thumbnails remain background work.
        for (const auto& entry : thumbnails)
            if (entry.second.visible)
            {
                previews[entry.first] = cost(entry.first);
                visible[entry.first] = cost(entry.first);
                add(entry.first, false);
            }
        for (const auto& entry : viewports)
        {
            if (entry.second.native)
                continue;
            // Page navigation is preview-first. Do not enqueue all visible
            // high-resolution tiles until the new page's bounded preview has
            // arrived; on a complex page those tiles can otherwise delay the
            // first useful frame by several seconds on slower CPUs.
            if (entry.second.zoom.pending(now) || !cache.contains(entry.second.preview)
                || editPending(entry.second.preview.page))
                continue;
            for (const auto& key : entry.second.visible)
            {
                visible[key] = cost(key);
                // Foreground previews can preempt a running sharp region.
                add(key, true);
            }
        }
        // Background thumbnails cannot preempt visible content.
        for (const auto& entry : thumbnails)
            if (!entry.second.visible)
                add(entry.first, true);
        cache.protect(std::move(visible), std::move(previews));
        std::size_t spare = cache.spareForSpeculation();
        if (!preparing && !commit && !running.is() && intents.empty())
            for (const auto& entry : viewports)
                for (const auto& key : entry.second.adjacent)
                    if (cost(key) <= spare && !cache.contains(key))
                    {
                        spare -= cost(key);
                        add(key, true);
                    }
        for (const auto& entry : viewports)
        {
            if (entry.second.native)
                continue;
            if (entry.second.zoom.pending(now) || editPending(entry.second.preview.page))
                continue;
            for (const auto& key : entry.second.speculative)
                if (cost(key) <= spare && !cache.contains(key))
                {
                    spare -= cost(key);
                    add(key, true);
                }
        }
        if (!preparing && !commit && !running.is() && intents.empty())
            for (const auto& entry : viewports)
                if (!entry.second.zoom.pending(now))
                    for (const auto& key : entry.second.adjacentSharp)
                        if (cost(key) <= spare && !cache.contains(key))
                        {
                            spare -= cost(key);
                            add(key, true);
                        }
        session->request(std::move(requests));
        if (!failed)
        {
            armTileRetry();
            wake();
        }
    }

    DECL_LINK(Deliver, Timer*, void);
    DECL_LINK(ReadMetadata, Timer*, void);
    DECL_LINK(TileRetry, Timer*, void);
};

IMPL_LINK_NOARG(PdfFastDocument::Impl, ReadMetadata, Timer*, void)
{
    if (preparing || commit || running.is() || !intents.empty() || !session->idle())
        return; // Delivery restarts the idle after interactive work.
    // A finished background parse is applied here, on the UI thread, where
    // the annotation objects and links belong.
    if (metadataReadDone)
    {
        Page* entry = nullptr;
        auto result = finishMetadataRead(entry);
        auto* page
            = entry && entry->original.is() ? entry->original->getSdrPageFromSdrObject() : nullptr;
        if (page && page->GetUniqueID() == entry->pageId && &page->getSdrModelFromSdrPage() == &doc
            && !entry->metadataReady)
        {
            if (result)
                applyMetadata(*entry, *page, *result);
            else
                ensureMetadata(*page); // stamp bitmap or unreadable: UI read
        }
        metadataIdle.Start();
        return;
    }
    // One parse at a time; a started read restarts this idle on completion.
    if (metadataWorker.joinable() || !metadata)
        return;
    // Only visible pages get their links and annotations during interaction.
    for (const auto & [ device, view ] : devices)
        if (auto* pageView = view->GetSdrPageView())
            if (auto* entry = findPage(*pageView->GetPage());
                entry && !entry->metadataReady && !entry->metadataFailed)
            {
                startMetadataRead(*entry);
                return;
            }
    // Do not scan an entire large PDF in UI idles. A metadata read takes the
    // process-wide PDFium lock and can otherwise wait behind raster work.
    // Unvisited pages are completed by the existing save/export barriers.
}

IMPL_LINK_NOARG(PdfFastDocument::Impl, Deliver, Timer*, void)
{
    const bool editsPending = processEdits();
    const auto start = Clock::now();
    std::set<int> changed;
    bool previewDelivered = false;
    for (std::size_t items = 0; pdffast::TransferBudget::allows(items, Clock::now() - start);
         ++items)
    {
        auto result = session->takeResult();
        if (!result)
            break;
        if (result->kind == pdffast::Result::Kind::Tile)
        {
            if (result->page < 0)
                continue;
            const auto imageStart = Clock::now();
            Bitmap bitmap(Size(result->pixels.width, result->pixels.height),
                          vcl::PixelFormat::N24_BPP);
            bool allocated = false;
            {
                BitmapScopedWriteAccess access(bitmap);
                allocated = bool(access);
            }
            const auto allocatedAt = Clock::now();
            if (allocated
                && ReadRawDIB(bitmap, result->pixels.data.data(), ScanlineFormat::N24BitTcBgr,
                              result->pixels.height, result->pixels.stride))
            {
                const auto thumbnail = thumbnails.find(result->tile);
                const bool visible
                    = (thumbnail != thumbnails.end() && thumbnail->second.visible)
                      || std::any_of(viewports.begin(), viewports.end(), [&](const auto& entry) {
                             return entry.second.preview == result->tile
                                    || std::find(entry.second.visible.begin(),
                                                 entry.second.visible.end(), result->tile)
                                           != entry.second.visible.end();
                         });
                cache.put(result->tile, std::move(bitmap), cost(result->tile), !visible);
                noteTileSuccess(result->tile);
                firstContent = true;
                previewDelivered
                    |= std::any_of(viewports.begin(), viewports.end(), [&](const auto& entry) {
                           return entry.second.preview == result->tile;
                       });
            }
            else
                noteTileFailure(result->tile, u"Cannot allocate the page image"_ustr);
            SAL_INFO("pdffast", "native-ui-image page="
                                    << result->page << " kind="
                                    << (pdffast::isFullPageTile(result->tile) ? "preview" : "tile")
                                    << " width=" << result->pixels.width
                                    << " height=" << result->pixels.height << " allocation_us="
                                    << std::chrono::duration_cast<std::chrono::microseconds>(
                                           allocatedAt - imageStart)
                                           .count()
                                    << " upload_cache_us="
                                    << std::chrono::duration_cast<std::chrono::microseconds>(
                                           Clock::now() - allocatedAt)
                                           .count());
            // A sidebar-only image is consumed by its own cache polling.
            // Broadcasting ActionChanged for it rebuilds the slide sorter
            // queue and needlessly invalidates main-view primitive caches.
            if (std::any_of(viewports.begin(), viewports.end(), [&](const auto& entry) {
                    return entry.second.preview == result->tile
                           || std::find(entry.second.visible.begin(), entry.second.visible.end(),
                                        result->tile)
                                  != entry.second.visible.end();
                }))
                changed.insert(result->page);
        }
        else if (result->kind == pdffast::Result::Kind::Error
                 || result->kind == pdffast::Result::Kind::Password)
        {
            if (result->local)
            {
                // A single rejected/failed region must not permanently disable
                // tiled rendering for the whole document. Keep the readable
                // preview and retry this key later with bounded backoff.
                if (result->tile.width > 0 && result->tile.height > 0)
                    noteTileFailure(result->tile, result->message);
                else
                    SAL_WARN("pdffast", "PDF preview request failed page="
                                            << result->page << " reason=" << result->message);
                continue;
            }
            failed = true;
            SAL_WARN("pdffast", "Native tiled preview unavailable: " << result->message);
            for (std::size_t i = 0; i < pages.size(); ++i)
                changed.insert(i);
            poll.Stop();
            break;
        }
    }
    if (failed)
    {
        poll.Stop();
        for (std::size_t page = 0; page < pages.size(); ++page)
            changed.insert(page);
    }
    for (const auto& page : pages)
        if (!page.prepared && page.original.is()
            && (failed || changed.contains(page.original->GetGraphic().getPageNumber())))
            page.original->ActionChanged();
    // Do not resubmit missing tiles here: an over-budget view deliberately keeps
    // its preview instead of endlessly rerendering mutually evicted sharp tiles.
    bool settling = false;
    bool resume = false;
    for (auto& entry : viewports)
        if (entry.second.deferred)
        {
            if (entry.second.zoom.pending(Clock::now()))
                settling = true;
            else
            {
                entry.second.deferred = false;
                resume = true;
            }
        }
    if (resume || previewDelivered)
        schedule();
    else
        armTileRetry();
    if (editsPending || (!failed && (settling || !session->idle())))
        wake();
    else if (metadata && firstContent)
        metadataIdle.Start();
}

IMPL_LINK_NOARG(PdfFastDocument::Impl, TileRetry, Timer*, void)
{
    tileRetry.Stop();
    if (failed)
        return;
    schedule();
}

PdfFastDocument::PdfFastDocument(SdDrawDocument& doc)
    : m_impl(std::make_unique<Impl>(doc))
{
}
PdfFastDocument::~PdfFastDocument() = default;

void PdfFastDocument::SetMetadataReader(std::unique_ptr<vcl::PDFMetadataReader> reader)
{
    // Never replace the reader under the background parser; its result would
    // also belong to the old one.
    if (m_impl->metadataWorker.joinable() || m_impl->metadataReadDone)
    {
        Impl::Page* entry = nullptr;
        m_impl->finishMetadataRead(entry);
    }
    m_impl->metadata = std::move(reader);
    if (m_impl->metadata)
        for (auto& page : m_impl->pages)
            page.metadataReady = false;
}

bool PdfFastDocument::EnsureMetadata(SdrPage& page) { return m_impl->ensureMetadata(page); }

bool PdfFastDocument::EnsureAllMetadata()
{
    m_impl->metadataIdle.Stop();
    const auto count = m_impl->doc.GetSdPageCount(PageKind::Standard);
    std::unique_ptr<SfxProgress> progress;
    if (m_impl->doc.GetDocSh() && !Application::IsHeadlessModeEnabled()
        && std::any_of(m_impl->pages.begin(), m_impl->pages.end(),
                       [](const auto& page) { return !page.metadataReady; }))
        progress = std::make_unique<SfxProgress>(m_impl->doc.GetDocSh(),
                                                 SdResId(STR_PDF_EXPORT_PREPARING), count);
    for (sal_uInt16 n = 0; n < count; ++n)
    {
        if (!EnsureMetadata(*m_impl->doc.GetSdPage(n, PageKind::Standard)))
            return false;
        if (progress)
            progress->SetState(n + 1);
    }
    return true;
}

bool PdfFastDocument::Attach(SdDrawDocument& doc)
{
    if (comphelper::LibreOfficeKit::isActive() || !doc.GetSdPageCount(PageKind::Standard))
        return false;
    // Only accept the untouched native PDF import representation.
    auto* page = doc.GetSdPage(0, PageKind::Standard);
    if (!page->GetObjCount())
        return false;
    auto* object = dynamic_cast<SdrGrafObj*>(page->GetObj(0));
    if (!object || !object->GetGraphic().GetSharedGfxLink()
        || object->GetGraphic().GetSharedGfxLink()->GetType() != GfxLinkType::NativePdf)
        return false;
    doc.SetPdfFastDocument(std::unique_ptr<PdfFastDocument>(new PdfFastDocument(doc)));
    SAL_INFO("pdffast", "native-attach pages=" << doc.GetSdPageCount(PageKind::Standard));
    return true;
}

bool PdfFastDocument::PreparePaint(SdrView& view, OutputDevice& output)
{
    auto& impl = *m_impl;
    impl.devices[&output] = &view;
    const auto* pageView = view.GetSdrPageView();
    auto* entry = pageView ? impl.findPage(*pageView->GetPage()) : nullptr;
    if (impl.failed || !entry || entry->prepared)
    {
        // Materialized pages belong entirely to Draw. In particular, do not
        // redirect each imported object or invalidate its primitive cache.
        if (!impl.failed && pageView && !pageView->GetPage()->IsMasterPage())
        {
            const Impl::PaintState state{ output.GetMapMode(), output.GetOutputSizePixel(),
                                          pageView->GetPage() };
            const auto previous = impl.paintStates.find(&output);
            const auto viewport = impl.viewports.find(&output);
            if (previous != impl.paintStates.end() && previous->second.mapMode == state.mapMode
                && previous->second.pixels == state.pixels && previous->second.page == state.page
                && viewport != impl.viewports.end() && viewport->second.native)
            {
                viewport->second.seen = Clock::now();
                return false;
            }
            Impl::Viewport native;
            native.native = true;
            native.seen = Clock::now();
            if (viewport != impl.viewports.end())
                native.zoom = viewport->second.zoom;
            const Size pagePixels = output.LogicToPixel(pageView->GetPage()->GetSize());
            native.zoom.update(pageView->GetPage()->GetPageNum(), pagePixels.Width(),
                               pagePixels.Height(), native.seen);
            native.deferred = native.zoom.pending(native.seen);
            impl.collectAdjacent(*pageView->GetPage(), output, native);
            impl.paintStates.insert_or_assign(&output, state);
            impl.viewports.insert_or_assign(&output, std::move(native));
            impl.schedule();
        }
        else
        {
            impl.paintStates.erase(&output);
            if (impl.viewports.erase(&output))
                impl.schedule();
        }
        return false;
    }
    const auto* page = pageView->GetPage();
    const Impl::PaintState state{ output.GetMapMode(), output.GetOutputSizePixel(), page };
    const auto previous = impl.paintStates.find(&output);
    const auto viewport = impl.viewports.find(&output);
    if (previous != impl.paintStates.end() && previous->second.mapMode == state.mapMode
        && previous->second.pixels == state.pixels && previous->second.page == state.page
        && viewport != impl.viewports.end() && !viewport->second.native)
        return true;
    impl.paintStates.insert_or_assign(&output, state);
    // Draw caches the redirected primitive sequence. A viewport/zoom change
    // alone does not invalidate object geometry, so Paint() may never run to
    // request newly visible tiles. Invalidate before primitive traversal, not
    // inside the redirector, and only when the viewport actually changes.
    entry->original->ActionChanged();
    SAL_INFO("pdffast",
             "native-viewport pixels=" << state.pixels.Width() << 'x' << state.pixels.Height());
    return true;
}

bool PdfFastDocument::Paint(const sdr::contact::ViewObjectContact& contact, OutputDevice& output,
                            drawinglayer::primitive2d::Primitive2DDecompositionVisitor& visitor)
{
    auto& impl = *m_impl;
    auto* object = contact.GetViewContact().TryToGetSdrObject();
    if (impl.failed || !object)
        return false;
    const auto found = impl.rawPages.find(object);
    if (found == impl.rawPages.end() || found->second->prepared)
        return false;
    const auto* it = found->second;
    const int page = it->original->GetGraphic().getPageNumber();
    const auto rect = it->original->GetLogicRect();
    if (rect.IsEmpty() || it->original->GetRotateAngle() != Degree100(0)
        || it->original->GetShearAngle() != Degree100(0))
        return false;
    basegfx::B2DRange visible(rect.Left(), rect.Top(), rect.Right(), rect.Bottom());
    // Demand follows the complete window, not ViewInformation2D's paint clip.
    // A small invalidation (e.g. a delivered tile) must not cancel the rest of
    // the visible work. It also bounds requests if the paint viewport is empty.
    const auto window = output.PixelToLogic(tools::Rectangle(Point(), output.GetOutputSizePixel()));
    visible.intersect(
        basegfx::B2DRange(window.Left(), window.Top(), window.Right(), window.Bottom()));
    if (visible.isEmpty())
        return true;
    const Size pixels = output.LogicToPixel(rect.GetSize());
    const int width = std::clamp<tools::Long>(pixels.Width(), 1, 1000000);
    const int height = std::clamp<tools::Long>(pixels.Height(), 1, 1000000);
    // A zoom-independent preview survives every zoom/viewport change.
    Impl::Viewport viewport;
    viewport.preview = pdffast::pagePreview(page, rect.GetWidth(), rect.GetHeight());
    viewport.seen = Clock::now();
    if (const auto* currentPage = it->original->getSdrPageFromSdrObject())
        impl.collectAdjacent(*currentPage, output, viewport);
    const double sx = double(width) / rect.GetWidth();
    const double sy = double(height) / rect.GetHeight();
    const int left
        = std::clamp(int((visible.getMinX() - rect.Left()) * sx), 0, width - 1) / 512 * 512;
    const int top
        = std::clamp(int((visible.getMinY() - rect.Top()) * sy), 0, height - 1) / 512 * 512;
    const int right = std::clamp(int(std::ceil((visible.getMaxX() - rect.Left()) * sx)), 1, width);
    const int bottom = std::clamp(int(std::ceil((visible.getMaxY() - rect.Top()) * sy)), 1, height);
    for (int y = top; y < bottom; y += 512)
        for (int x = left; x < right; x += 512)
            viewport.visible.push_back(
                { page, width, height, x, y, std::min(512, width - x), std::min(512, height - y) });
    // One row beyond the viewport, budgeted behind every visible request.
    const int next = (bottom + 511) / 512 * 512;
    if (next < height)
        for (int x = left; x < right; x += 512)
            viewport.speculative.push_back({ page, width, height, x, next, std::min(512, width - x),
                                             std::min(512, height - next) });
    const auto previous = impl.viewports.find(&output);
    const bool changed = previous == impl.viewports.end() || previous->second.native
                         || previous->second.visible != viewport.visible
                         || previous->second.adjacent != viewport.adjacent
                         || previous->second.adjacentSharp != viewport.adjacentSharp
                         || !(previous->second.preview == viewport.preview);
    if (previous != impl.viewports.end())
        viewport.zoom = previous->second.zoom;
    viewport.zoom.update(page, width, height, viewport.seen);
    viewport.deferred = viewport.zoom.pending(viewport.seen);
    impl.viewports[&output] = viewport;
    if (changed)
        impl.schedule();

    auto draw = [&](const TileKey& key,
                    drawinglayer::primitive2d::Primitive2DDecompositionVisitor& target) {
        if (const Bitmap* bitmap = impl.cache.get(key))
        {
            const auto padded = pdffast::tileWithGutter(key);
            const double dx = double(rect.GetWidth()) / key.pageWidth;
            const double dy = double(rect.GetHeight()) / key.pageHeight;
            target.visit(drawinglayer::primitive2d::Primitive2DReference(
                new drawinglayer::primitive2d::BitmapPrimitive2D(
                    *bitmap, basegfx::utils::createScaleTranslateB2DHomMatrix(
                                 padded.width * dx, padded.height * dy, rect.Left() + padded.x * dx,
                                 rect.Top() + padded.y * dy))));
        }
    };
    std::vector<TileKey> gaps;
    for (const auto& key : viewport.visible)
        if (!impl.cache.contains(key))
            gaps.push_back(key);
    if (!gaps.empty())
    {
        // Once all visible sharp tiles are present, avoid painting the scaled
        // full-page preview underneath them on every native Draw repaint.
        draw(viewport.preview, visitor);
        const auto candidates = impl.cache.keys([&](const TileKey& key) {
            return key.page == page && (key.pageWidth != width || key.pageHeight != height)
                   && !(key == viewport.preview)
                   && std::any_of(gaps.begin(), gaps.end(), [&](const TileKey& gap) {
                          return pdffast::fallbackIntersects(key, gap);
                      });
        });
        const auto level = pdffast::fallbackLevel(candidates, width, height);
        drawinglayer::primitive2d::Primitive2DContainer fallback;
        for (const auto& old : candidates)
            if (old.pageWidth == level.first && old.pageHeight == level.second)
                draw(old, fallback);
        if (!fallback.empty())
        {
            basegfx::B2DPolyPolygon holes;
            for (const auto& gap : gaps)
            {
                basegfx::B2DRange hole(
                    rect.Left() + double(gap.x) * rect.GetWidth() / width,
                    rect.Top() + double(gap.y) * rect.GetHeight() / height,
                    rect.Left() + double(gap.x + gap.width) * rect.GetWidth() / width,
                    rect.Top() + double(gap.y + gap.height) * rect.GetHeight() / height);
                hole.intersect(visible);
                if (!hole.isEmpty())
                    holes.append(basegfx::utils::createPolygonFromRect(hole));
            }
            visitor.visit(drawinglayer::primitive2d::Primitive2DReference(
                new drawinglayer::primitive2d::MaskPrimitive2D(holes, std::move(fallback))));
        }
    }
    for (const auto& key : viewport.visible)
        draw(key, visitor);
    return true;
}

void PdfFastDocument::PrepareCurrentPage(SdrView& view)
{
    const auto* pageView = view.GetSdrPageView();
    if (!pageView || pageView->GetPage()->IsMasterPage())
        return;
    // Synchronous barrier: a suspended incremental commit is finished here
    // rather than raced by a second replay of the same page. Staging still
    // owns the page and its resources on this UI thread; refuse to re-enter it.
    if (!m_impl->finishCommitNow())
        return;
    m_impl->preparePage(*pageView->GetPage(), &view);
}

void PdfFastDocument::SetEditMode(bool enabled) { m_impl->setEditMode(enabled); }

void PdfFastDocument::SetTestHook(TestHook hook, void* userData)
{
    m_impl->testHook = hook;
    m_impl->testHookData = userData;
}

bool PdfFastDocument::IsEditMode() const { return m_impl->editMode; }

bool PdfFastDocument::HasPrefetchedPage(const SdrPage& page) const
{
    return std::any_of(
        m_impl->prefetchedEdits.begin(), m_impl->prefetchedEdits.end(),
        [&](const auto& cached) { return cached.original->getSdrPageFromSdrObject() == &page; });
}

void PdfFastDocument::NoteScroll() { m_impl->lastScroll = Clock::now(); }

void PdfFastDocument::RequestCurrentPage(SdrView& view, const Link<bool, void>& changed,
                                         bool settle)
{
    auto& impl = *m_impl;
    const bool readOnlyUI = impl.doc.GetDocSh() && impl.doc.GetDocSh()->IsReadOnlyUI();
    if (readOnlyUI)
        impl.setEditMode(false);
    else if (!impl.editMode)
        // Direct callers (including UNO/tests) use this method as the explicit
        // edit entry point. Page-change setup no longer calls it automatically.
        impl.setEditMode(true);
    if (changed.IsSet())
        impl.gates[&view].changed = changed;
    const auto* pageView = view.GetSdrPageView();
    const bool validPage = impl.editMode && pageView && !pageView->GetPage()->IsMasterPage()
                           && !(impl.doc.GetDocSh() && impl.doc.GetDocSh()->IsReadOnly());
    if (!validPage)
    {
        impl.intents.erase(&view);
        // Only invalidate shared work when no other view still requests it.
        if (impl.activeControl && !impl.hasIntentFor(impl.activeOriginal))
            impl.invalidateActiveTask("target-invalid");
        if (impl.running.is())
        {
            if (impl.runningPrefetch)
            {
                if (!impl.hasIntentFor(impl.running))
                {
                    if (auto* page = impl.running->getSdrPageFromSdrObject())
                        impl.prefetchAttempted.erase(page->GetUniqueID());
                    impl.invokeTestHook(PdfFastDocument::TestPhase::PrefetchCancelled);
                    impl.importer->cancel();
                }
            }
            else if (!impl.hasIntentFor(impl.running))
                impl.importer->cancel();
        }
        impl.setGate(view, EditState::Ready);
        impl.schedule();
        impl.wake();
        return;
    }
    const int index = (int(pageView->GetPage()->GetPageNum()) - 1) / 2;
    if (impl.previousEditPage >= 0 && index != impl.previousEditPage)
        impl.navigationDirection = index > impl.previousEditPage ? 1 : -1;
    impl.previousEditPage = index;
    auto* entry = impl.findPage(*pageView->GetPage());
    const rtl::Reference<SdrGrafObj> target
        = entry && entry->original.is() ? entry->original : rtl::Reference<SdrGrafObj>();
    if (!entry || entry->prepared || !target.is())
    {
        impl.intents.erase(&view);
        if (impl.activeControl && !impl.hasIntentFor(impl.activeOriginal))
            impl.invalidateActiveTask("target-prepared");
        if (impl.running.is())
        {
            if (impl.runningPrefetch)
            {
                if (!impl.hasIntentFor(impl.running))
                {
                    if (auto* page = impl.running->getSdrPageFromSdrObject())
                        impl.prefetchAttempted.erase(page->GetUniqueID());
                    impl.invokeTestHook(PdfFastDocument::TestPhase::PrefetchCancelled);
                    impl.importer->cancel();
                }
            }
            else if (!impl.hasIntentFor(impl.running))
                impl.importer->cancel();
        }
        impl.setGate(view, EditState::Ready);
        impl.schedule();
        impl.wake();
        return;
    }
    entry->failed = false; // Revisiting the page is a retry.
    const auto now = Clock::now();
    auto old = impl.intents.find(&view);
    const bool sameTarget = old != impl.intents.end() && old->second.original == target;
    if (!sameTarget)
    {
        // A conversion request is shared by every view asking for the same
        // original PDF page object. Reuse the peer's task generation instead
        // of starting a competing task that would invalidate the first one.
        sal_uInt64 generation = 0;
        for (const auto& intent : impl.intents)
            if (intent.first != &view && intent.second.original == target)
            {
                generation = intent.second.generation;
                break;
            }
        if (!generation)
            generation = ++impl.editGeneration;
        impl.intents[&view] = { target, now + REQUEST_DEBOUNCE, settle, generation };
        SAL_INFO("pdffast", "native-edit-request page="
                                << ((pageView->GetPage()->GetPageNum() - 1) / 2) + 1
                                << " pdf_page=" << target->GetGraphic().getPageNumber()
                                << " navigation=" << settle << " generation=" << generation);
    }
    else
    {
        // Explicit edit upgrades a pending navigation request without
        // restarting it; repeated requests keep the existing debounce/state.
        if (!settle)
            old->second.settle = false;
    }
    // A view switching away only invalidates a shared replay/transport when no
    // remaining view intent still requests that page.
    if (impl.activeControl && !impl.hasIntentFor(impl.activeOriginal))
        impl.invalidateActiveTask("page-changed");
    if (impl.running.is())
    {
        if (impl.runningPrefetch)
        {
            if (impl.running != target && !impl.hasIntentFor(impl.running))
            {
                if (auto* page = impl.running->getSdrPageFromSdrObject())
                    impl.prefetchAttempted.erase(page->GetUniqueID());
                impl.invokeTestHook(PdfFastDocument::TestPhase::PrefetchCancelled);
                impl.importer->cancel();
            }
        }
        else if (!impl.hasIntentFor(impl.running))
            impl.importer->cancel();
    }
    EditState desired = settle ? EditState::Waiting : EditState::Preparing;
    const auto gate = impl.gates.find(&view);
    const EditState previous = gate != impl.gates.end() ? gate->second.state : EditState::Ready;
    if (sameTarget && previous == EditState::Preparing && desired == EditState::Waiting)
        desired = EditState::Preparing;
    if (!sameTarget || previous != desired)
        impl.setGate(view, desired);
    else if (changed.IsSet())
        impl.gates[&view].changed.Call(desired != EditState::Ready);
    // Remove stale high-resolution PDF work immediately. The conversion
    // helper and the native Draw renderer must not compete with old tiles.
    impl.schedule();
    impl.wake();
}

PdfFastDocument::EditState PdfFastDocument::GetEditState(const SdrView& view) const
{
    const auto it = m_impl->gates.find(const_cast<SdrView*>(&view));
    return it == m_impl->gates.end() ? EditState::Ready : it->second.state;
}

void PdfFastDocument::ForgetView(const SdrView& view)
{
    auto& impl = *m_impl;
    impl.intents.erase(const_cast<SdrView*>(&view));
    // A frozen window must be thawed before its view (and window) is gone;
    // the commit itself can still finalize or abort without it.
    if (impl.commit)
        impl.thawCommitPaint(*impl.commit);
    // Do not invoke callbacks while sd::View or its owning shell is destructing.
    impl.gates.erase(const_cast<SdrView*>(&view));
    for (auto it = impl.devices.begin(); it != impl.devices.end();)
        if (it->second == &view)
        {
            impl.viewports.erase(it->first);
            impl.paintStates.erase(it->first);
            it = impl.devices.erase(it);
        }
        else
            ++it;
    // Closing one window must not cancel work another view still needs.
    if (impl.activeControl && !impl.hasIntentFor(impl.activeOriginal))
        impl.invalidateActiveTask("view-destroyed");
    if (impl.running.is() && !impl.runningPrefetch && !impl.hasIntentFor(impl.running))
        impl.importer->cancel();
    if (impl.gates.empty())
    {
        impl.prefetchedEdits.clear();
        impl.prefetchAttempted.clear();
        if (impl.preparing || impl.advancingCommit)
            impl.pendingInteractiveCleanup = true;
        else
        {
            impl.dropStagedResult();
            impl.dropStaging();
        }
        if (impl.running.is())
            impl.importer->cancel();
    }
    impl.schedule();
}

bool PdfFastDocument::Impl::processEdits()
{
    // The private replay and the chained commit pump the event loop while this
    // thread is busy, so a nested call (Deliver timer, EditCompleted) can
    // arrive mid-staging or mid-insert. It must not advance or abort the
    // commit the outer frame is still building; this is deferred until the
    // outer frame has finished and rescheduled then.
    if (preparing || advancingCommit)
        return true;
    arrangeInteractiveCleanup();
    // View destruction unregisters synchronously. Never retain page pointers in
    // jobs: the original object's current model membership is authoritative.
    for (auto it = intents.begin(); it != intents.end();)
    {
        const auto* current = it->first->GetSdrPageView();
        const auto* page = it->second.original->getSdrPageFromSdrObject();
        const bool valid = current && page && current->GetPage() == page
                           && &page->getSdrModelFromSdrPage() == &doc
                           && !(doc.GetDocSh() && doc.GetDocSh()->IsReadOnly());
        if (!valid)
        {
            const auto oldOriginal = it->second.original;
            setGate(*it->first, PdfFastDocument::EditState::Ready);
            it = intents.erase(it);
            if (activeControl && activeOriginal == oldOriginal && !hasIntentFor(oldOriginal))
                invalidateActiveTask("intent-invalid");
        }
        else
            ++it;
    }
    // A suspended incremental commit is advanced first; slices are bounded and
    // pump the event loop between them so scrolling/zooming stay responsive.
    if (commit)
    {
        // Requests for other pages wait for this valid commit instead of
        // superseding it; otherwise two windows would cancel each other in a
        // loop. Only a stale target/generation of this same page aborts it.
        const bool wanted = std::any_of(intents.begin(), intents.end(), [&](const auto& intent) {
            return intent.second.original == commit->original
                   && intent.second.generation == commit->generation;
        });
        const bool anySameTarget
            = std::any_of(intents.begin(), intents.end(), [&](const auto& intent) {
                  return intent.second.original == commit->original;
              });
        if (wanted)
        {
            advanceCommit();
            return true;
        }
        // The placeholder is still complete, so dropping the staged objects
        // keeps the page valid and never exposes a half-converted page.
        abortCommit(false, anySameTarget ? "superseded" : "target-gone");
    }
    for (auto it = prefetchedEdits.begin(); it != prefetchedEdits.end();)
    {
        auto* page = it->original->getSdrPageFromSdrObject();
        const auto intent = std::find_if(intents.begin(), intents.end(), [&](const auto& entry) {
            return entry.second.original == it->original;
        });
        const bool wanted = intent != intents.end();
        const auto link = it->original->GetGraphic().GetSharedGfxLink();
        if (!page || &page->getSdrModelFromSdrPage() != &doc || !editMode || !link
            || link->getDataContainer().getDataShared() != source
            || it->result.page != it->original->GetGraphic().getPageNumber())
        {
            it = prefetchedEdits.erase(it);
            continue;
        }
        if (wanted && Clock::now() >= intent->second.due)
        {
            const sal_uInt64 generation = intent->second.generation;
            auto cached = std::move(*it);
            it = prefetchedEdits.erase(it);
            SAL_INFO("pdffast", "native-edit-prefetch-hit page=" << cached.result.page
                                                                 << " generation=" << generation);
            // A speculative transport may still run for another page; cancel
            // it only when no view still needs that page. A foreground task
            // for another window must keep running instead of being killed
            // just because this page commits from its prefetch cache.
            if (running.is() && running != cached.original && runningPrefetch
                && !hasIntentFor(running))
            {
                invokeTestHook(PdfFastDocument::TestPhase::PrefetchCancelled);
                importer->cancel();
            }
            startCommit(cached.original, cached.result, generation);
            if (stagingInterrupted)
            {
                if (!stagingCancelled)
                {
                    // Retained detached spool; no lease is held.
                    dropStagedResult();
                    stagedResult = std::move(cached.result);
                    stagedOriginal = cached.original;
                    stagedGeneration = generation;
                    stagedLease = false;
                }
            }
            schedule();
            return true;
        }
        ++it;
    }
    if (running.is())
    {
        const auto intent = std::find_if(intents.begin(), intents.end(), [&](const auto& entry) {
            if (entry.second.original != running)
                return false;
            return runningPrefetch || entry.second.generation == runningGeneration;
        });
        const bool wanted = intent != intents.end();
        const sal_uInt64 wantedGeneration = wanted ? intent->second.generation : 0;
        if (!wanted
            && (!runningPrefetch || !editMode || !intents.empty() || gates.empty()
                || (doc.GetDocSh()
                    && (doc.GetDocSh()->IsReadOnly() || doc.GetDocSh()->IsReadOnlyUI()))))
            importer->cancel();
        if (!pendingEditResult)
            pendingEditResult = importer->takeResult();
        if (pendingEditResult)
        {
            auto result = std::move(*pendingEditResult);
            pendingEditResult.reset();
            auto original = running;
            const bool wasPrefetch = runningPrefetch;
            const sal_uInt64 completedGeneration = runningGeneration;
            running.clear();
            runningPrefetch = false;
            runningGeneration = 0;
            // The helper lease is released when the result is consumed, except
            // when the replay is cancelled at a staging phase and the spool is
            // retained for the same valid target's retry.
            bool keepLease = false;
            comphelper::ScopeGuard release([&] {
                if (!keepLease)
                    importer->release();
            });
            auto* page = original->getSdrPageFromSdrObject();
            const auto link = original->GetGraphic().GetSharedGfxLink();
            if (wasPrefetch && !wanted && editMode && intents.empty() && page
                && &page->getSdrModelFromSdrPage() == &doc && result.success && result.storage)
            {
                if (prefetchedEdits.size() == 2)
                    prefetchedEdits.pop_front();
                // Publishing the transport result must stay cheap. Replaying it
                // into Draw objects happens only on the commit path.
                SAL_INFO("pdffast", "native-edit-prefetch-ready page=" << result.page);
                prefetchedEdits.push_back(PrefetchedEdit{ original, std::move(result) });
            }
            if (wanted && page && &page->getSdrModelFromSdrPage() == &doc && link
                && link->getDataContainer().getDataShared() == source && result.page == runningPage
                && result.page == original->GetGraphic().getPageNumber())
            {
                if (!result.success)
                    SAL_WARN("pdffast",
                             "Native page transport failed, using Draw fallback: " << result.error);
                startCommit(original, result, wantedGeneration);
                if (stagingInterrupted)
                {
                    if (!stagingCancelled)
                    {
                        dropStagedResult();
                        stagedResult = std::move(result);
                        stagedOriginal = original;
                        stagedGeneration = wantedGeneration;
                        stagedLease = true;
                        keepLease = true;
                    }
                }
                original->ActionChanged();
                schedule();
                return true;
            }
            // Complete/fail only the matching intent; edits made elsewhere
            // while the worker ran keep their undo history and state. A stale
            // result (older generation) must not fail a newer request.
            if (!wasPrefetch)
            {
                for (auto it = intents.begin(); it != intents.end();)
                    if (it->second.original == original
                        && it->second.generation == completedGeneration)
                    {
                        const auto failedOriginal = it->second.original;
                        SAL_WARN("pdffast", "native-edit-failed pdf_page="
                                                << original->GetGraphic().getPageNumber()
                                                << " reason=transport-result-invalid");
                        setGate(*it->first, PdfFastDocument::EditState::Failed);
                        it = intents.erase(it);
                        if (activeControl && activeOriginal == failedOriginal
                            && !hasIntentFor(failedOriginal))
                            invalidateActiveTask("conversion-failed");
                    }
                    else
                        ++it;
            }
            // A failed conversion may continue displaying the read-only PDF;
            // rebuild demand after removing the edit intent.
            schedule();
        }
    }
    if (!running.is())
    {
        // Drop a retained replay source that no matching pending intent
        // targets anymore, releasing its helper lease so a fresh transport
        // can start for the new target.
        const bool retainedWanted
            = stagedResult && stagedOriginal.is()
              && std::any_of(intents.begin(), intents.end(), [&](const auto& entry) {
                     return entry.second.original == stagedOriginal
                            && entry.second.generation == stagedGeneration;
                 });
        if (stagedResult && !retainedWanted)
        {
            dropStagedResult();
            dropStaging();
        }
        for (const auto& entry : intents)
        {
            const auto original = entry.second.original;
            const int page = original->GetGraphic().getPageNumber();
            if (stagedResult && stagedOriginal == original
                && stagedGeneration == entry.second.generation)
            {
                // The helper already produced this page; replay the retained
                // spool instead of asking for another transport round trip.
                auto result = std::move(*stagedResult);
                stagedResult.reset();
                stagedOriginal.clear();
                stagedGeneration = 0;
                stagingInterrupted = false;
                startCommit(original, result, entry.second.generation);
                if (stagingInterrupted)
                {
                    if (!stagingCancelled)
                    {
                        // Keep the spool for the same valid target's retry; a
                        // held lease stays held too.
                        stagedResult = std::move(result);
                        stagedOriginal = original;
                        stagedGeneration = entry.second.generation;
                    }
                    else if (stagedLease)
                    {
                        stagedLease = false;
                        importer->release();
                    }
                }
                else if (stagedLease)
                {
                    stagedLease = false;
                    importer->release();
                }
                schedule();
                return true;
            }
            if (Clock::now() >= entry.second.due
                && std::none_of(prefetchedEdits.begin(), prefetchedEdits.end(),
                                [&](const auto& cached) {
                                    return cached.original == entry.second.original;
                                }))
            {
                if (importer->request(page))
                {
                    running = original;
                    runningPage = page;
                    runningPrefetch = false;
                    runningGeneration = entry.second.generation;
                    invokeTestHook(PdfFastDocument::TestPhase::TransportStarted);
                    SAL_INFO("pdffast", "native-edit-request-start pdf_page="
                                            << page << " generation=" << runningGeneration);
                }
                break;
            }
        }
    }
    const bool background = prefetchEdits();
    return running.is() || !intents.empty() || background;
}

bool PdfFastDocument::Impl::prefetchEdits()
{
    if (!editMode || gates.empty() || preparing || commit
        || (doc.GetDocSh() && (doc.GetDocSh()->IsReadOnly() || doc.GetDocSh()->IsReadOnlyUI())))
        return false;
    if (running.is() || !intents.empty())
        return true;
    std::vector<rtl::Reference<SdrGrafObj>> candidates;
    for (const auto & [ view, gate ] : gates)
    {
        const auto* pv = view->GetSdrPageView();
        if (!pv || pv->GetPage()->IsMasterPage())
            continue;
        // Materialization removes the PDF placeholder; use the retained page
        // identity rather than looking for that object in the live page.
        if (std::none_of(pages.begin(), pages.end(), [&](const auto& entry) {
                return entry.pageId == pv->GetPage()->GetUniqueID() && entry.prepared;
            }))
            continue;
        const int index = (int(pv->GetPage()->GetPageNum()) - 1) / 2;
        for (int delta : { navigationDirection, -navigationDirection })
        {
            const int neighbor = index + delta;
            if (neighbor < 0 || neighbor >= doc.GetSdPageCount(PageKind::Standard))
                continue;
            auto* page = doc.GetSdPage(neighbor, PageKind::Standard);
            auto* entry = findPage(*page);
            if (entry && !entry->prepared && !entry->failed && entry->original.is()
                && page->GetObjCount() == 1 && page->GetObj(0) == entry->original.get())
                candidates.push_back(entry->original);
        }
    }
    std::erase_if(prefetchedEdits, [&](const auto& cached) {
        return std::find(candidates.begin(), candidates.end(), cached.original) == candidates.end();
    });
    std::erase_if(prefetchAttempted, [&](sal_uInt64 id) {
        return std::none_of(candidates.begin(), candidates.end(), [&](const auto& original) {
            const auto* page = original->getSdrPageFromSdrObject();
            return page && page->GetUniqueID() == id;
        });
    });
    for (const auto& original : candidates)
    {
        auto* page = original->getSdrPageFromSdrObject();
        if (!page || prefetchAttempted.contains(page->GetUniqueID())
            || std::any_of(prefetchedEdits.begin(), prefetchedEdits.end(),
                           [&](const auto& cached) { return cached.original == original; }))
            continue;
        // The transport runs in another process and only fills helper spools,
        // so it may start independently of mouse/repaint traffic. Its result
        // is replayed on the UI thread only after the commit gate opens and
        // never triggers the foreground wait cursor.
        // One transport at a time. Foreground navigation cancels speculative
        // work; immutable results are bounded to two 32 MiB disk spools.
        if (importer->request(original->GetGraphic().getPageNumber(), true))
        {
            prefetchAttempted.insert(page->GetUniqueID());
            running = original;
            runningPage = original->GetGraphic().getPageNumber();
            runningPrefetch = true;
            runningGeneration = 0;
            invokeTestHook(PdfFastDocument::TestPhase::TransportStarted);
            SAL_INFO("pdffast", "native-edit-prefetch-start page=" << runningPage);
        }
        return running.is();
    }
    return false;
}

IMPL_LINK_NOARG(PdfFastDocument::Impl, EditCompleted, void*, void)
{
    {
        std::scoped_lock lock(editEventMutex);
        editEvent = nullptr;
    }
    // Completion must wake the UI independently of preview/zoom timer delivery.
    if (processEdits())
        wake();
}

IMPL_LINK_NOARG(PdfFastDocument::Impl, MetadataReady, void*, void)
{
    {
        std::scoped_lock lock(metadataEventMutex);
        metadataEvent = nullptr;
    }
    // Applying needs the UI thread; the idle guards interactive work.
    metadataIdle.Start();
}

bool PdfFastDocument::PrepareForSave()
{
    // An unfinished incremental commit must be part of the saved document;
    // complete it before the full synchronous conversion below. If staging is
    // still running on this UI thread (a re-entrant save triggered by the
    // replay's event pump), report failure instead of silently saving an
    // incomplete/blank page; the caller can retry after conversion returns.
    if (!m_impl->finishCommitNow())
    {
        SAL_INFO("pdffast", "native-edit-save-deferred reason=staging");
        return false;
    }
    comphelper::ScopeGuard refresh([&] {
        for (const auto& gate : m_impl->gates)
        {
            auto* pageView = gate.first->GetSdrPageView();
            auto* entry = pageView ? m_impl->findPage(*pageView->GetPage()) : nullptr;
            m_impl->setGate(*gate.first, entry && !entry->prepared && m_impl->doc.GetDocSh()
                                                 && !m_impl->doc.GetDocSh()->IsReadOnly()
                                             ? EditState::Failed
                                             : EditState::Ready);
        }
    });
    m_impl->intents.clear();
    m_impl->prefetchedEdits.clear();
    m_impl->dropStagedResult();
    m_impl->dropStaging();
    if (!EnsureAllMetadata())
        return false;
    // A regular ODG must remain fully editable without this PDF-only adapter.
    // Convert before opening the output storage; never serialize an incomplete
    // deferred-edit contract that cannot be reconstructed on reopen.
    const sal_uInt16 nPageCount = m_impl->doc.GetSdPageCount(PageKind::Standard);
    std::unique_ptr<SfxProgress> progress;
    if (m_impl->doc.GetDocSh() && !Application::IsHeadlessModeEnabled() && nPageCount > 1)
    {
        progress = std::make_unique<SfxProgress>(m_impl->doc.GetDocSh(),
                                                 SdResId(STR_PDF_EXPORT_PREPARING), nPageCount);
    }
    for (sal_uInt16 n = 0; n < nPageCount; ++n)
    {
        if (!m_impl->preparePage(*m_impl->doc.GetSdPage(n, PageKind::Standard), nullptr))
            return false;
        if (progress)
        {
            progress->SetState(n + 1);
            SfxProgress::Reschedule();
        }
    }
    return true;
}

const std::shared_ptr<const std::vector<sal_uInt8>>& PdfFastDocument::GetSourceData() const
{
    return m_impl->source;
}

const SdrGrafObj* PdfFastDocument::GetUnchangedPageGraphic(const SdrPage& page,
                                                           const SdrPageView& view)
{
    // Export sees a complete page: finish a suspended insertion commit first.
    // During staging no live page object has been replaced yet, so the
    // unchanged source placeholder below is already the complete page.
    m_impl->finishCommitNow();
    // Notes still need native Draw annotation output. Unchanged links are copied
    // once by the existing external-page writer; shape replay is suppressed.
    const auto* sdPage = dynamic_cast<const SdPage*>(&page);
    if (!sdPage || !sdPage->getAnnotations().empty())
        return nullptr;
    auto& impl = *m_impl;
    for (auto& entry : impl.pages)
    {
        if (entry.pageId != page.GetUniqueID() || !entry.original.is())
            continue;
        if (!entry.metadataReady || sdPage->getLinkAnnotations() != entry.sourceLinks)
            return nullptr;
        if (!entry.prepared)
        {
            if (!entry.dirty && page.GetObjCount() == 1 && page.GetObj(0) == entry.original.get()
                && page.GetSize() == entry.size && Impl::borders(page) == entry.borders
                && Impl::background(page) == entry.background && entry.original->IsVisible()
                && entry.original->IsPrintable()
                && view.GetVisibleLayers().IsSet(entry.original->GetLayer())
                && view.GetPrintableLayers().IsSet(entry.original->GetLayer())
                && Impl::primitives(*entry.original) == entry.sourceContent)
                return entry.original.get();
            return nullptr;
        }
        if (entry.content.empty())
            return nullptr;
        // Events alone are insufficient (Nbc setters, page format and inherited
        // styles). Compare immutable primitives too. Never use document IsChanged:
        // another page may have changed, or a previous save cleared that flag.
        if (page.GetSize() != entry.size || Impl::borders(page) != entry.borders
            || Impl::background(page) != entry.background
            || page.GetObjCount() != entry.content.size())
            return nullptr;
        SdrObjListIter objects(&page, SdrIterMode::DeepWithGroups);
        while (objects.IsMore())
        {
            const auto* object = objects.Next();
            if (!object->IsVisible() || !object->IsPrintable()
                || !view.GetVisibleLayers().IsSet(object->GetLayer())
                || !view.GetPrintableLayers().IsSet(object->GetLayer()))
                return nullptr;
        }
        for (size_t n = 0; n < page.GetObjCount(); ++n)
        {
            const auto& object = *page.GetObj(n);
            if (object.GetLayer() != entry.layers[n] || !object.IsVisible() || !object.IsPrintable()
                || !view.GetVisibleLayers().IsSet(object.GetLayer())
                || !view.GetPrintableLayers().IsSet(object.GetLayer())
                || Impl::primitives(object) != entry.content[n])
                return nullptr;
        }
        SAL_INFO("pdffast", "native-export-source page="
                                << page.GetPageNum()
                                << " pdf_page=" << entry.original->GetGraphic().getPageNumber());
        return entry.original.get();
    }
    return nullptr;
}

void PdfFastDocument::ExportPageLinks(const SdrPage& page, vcl::PDFExtOutDevData& output) const
{
    const auto* sdPage = dynamic_cast<const SdPage*>(&page);
    if (!sdPage || sdPage->getLinkAnnotations().empty())
        return;
    const auto entry
        = std::find_if(m_impl->pages.begin(), m_impl->pages.end(),
                       [&](const auto& item) { return item.pageId == page.GetUniqueID(); });
    if (entry == m_impl->pages.end() || !entry->prepared || !entry->metadataReady
        || !entry->original.is())
        return;
    // An original page graphic inserted back into the live page already copies
    // its PDF annotations. Do not emit the retained metadata a second time.
    SdrObjListIter objects(&page, SdrIterMode::DeepWithGroups);
    while (objects.IsMore())
    {
        const auto* graphic = dynamic_cast<const SdrGrafObj*>(objects.Next());
        if (!graphic)
            continue;
        const auto& link = graphic->GetGraphic().GetSharedGfxLink();
        if (link && link->GetType() == GfxLinkType::NativePdf
            && link->getDataContainer().getDataShared() == m_impl->source
            && graphic->GetGraphic().getPageNumber()
                   == entry->original->GetGraphic().getPageNumber())
            return;
    }
    const auto coordinate = [](double value) {
        return tools::Long(
            std::lround(o3tl::convert(value, o3tl::Length::twip, o3tl::Length::mm100)));
    };
    for (const auto & [ rectangle, url ] : sdPage->getLinkAnnotations())
    {
        const tools::Rectangle area(
            Point(coordinate(rectangle.getMinX()), coordinate(rectangle.getMinY())),
            Point(coordinate(rectangle.getMaxX()), coordinate(rectangle.getMaxY())));
        const bool tagged = output.GetIsExportTaggedPDF();
        if (tagged)
            output.WrapBeginStructureElement(vcl::pdf::StructElement::Link);
        const sal_Int32 id = output.CreateLink(area, url);
        output.SetLinkURL(id, url);
        if (tagged)
        {
            output.SetAlternateText(url);
            output.SetStructureAttributeNumerical(vcl::pdf::PDFWriter::LinkAnnotation, id);
            output.EndStructureElement();
        }
    }
}

PdfFastDocument::PreviewResult
PdfFastDocument::GetPagePreview(const SdrPage& page, const Size& size, Bitmap& bitmap, bool visible)
{
    auto& impl = *m_impl;
    if (impl.failed || size.Width() <= 0 || size.Height() <= 0 || page.GetObjCount() != 1)
        return PreviewResult::NotHandled;
    auto* entry = impl.findPage(const_cast<SdrPage&>(page));
    if (!entry || entry->prepared)
        return PreviewResult::NotHandled;
    // Only substitute an untouched full-page PDF. Cropped/transformed graphics
    // or additional Draw objects still need the normal composite preview.
    const auto& rect = entry->original->GetLogicRect();
    if (rect.TopLeft() != Point() || rect.GetSize() != page.GetSize()
        || entry->original->GetRotateAngle() != Degree100(0)
        || entry->original->GetShearAngle() != Degree100(0))
        return PreviewResult::NotHandled;
    if (page.GetSize().Width() <= 0 || page.GetSize().Height() <= 0)
        return PreviewResult::NotHandled;
    // Preserve aspect ratio and keep a single result below the worker's
    // bounded output budget, even for oversized preview requests.
    const double scale
        = std::min(double(std::min<tools::Long>(size.Width(), pdffast::MaxThumbnailDimension))
                       / page.GetSize().Width(),
                   double(std::min<tools::Long>(size.Height(), pdffast::MaxThumbnailDimension))
                       / page.GetSize().Height());
    const int width = std::max(1, int(page.GetSize().Width() * scale));
    const int height = std::max(1, int(page.GetSize().Height() * scale));
    const auto preview = pdffast::pagePreview(entry->original->GetGraphic().getPageNumber(),
                                              page.GetSize().Width(), page.GetSize().Height());
    // Share the main window's zoom-independent preview for ordinary sidebar
    // sizes. A page is parsed/rasterized once for both first useful images.
    const TileKey key = width <= preview.width && height <= preview.height
                            ? preview
                            : TileKey{ preview.page, width, height, 0, 0, width, height };
    impl.thumbnails[key] = { Clock::now(), visible };
    if (const auto* cached = impl.cache.get(key))
    {
        bitmap = *cached;
        if (bitmap.GetSizePixel() != Size(width, height))
            bitmap.Scale(Size(width, height));
        return PreviewResult::Ready;
    }
    impl.schedule();
    return PreviewResult::Pending;
}

void PdfFastDocument::Impl::completeCommitViews(const rtl::Reference<SdrGrafObj>& original,
                                                sal_uInt64 pageId, bool ready)
{
    for (auto it = intents.begin(); it != intents.end();)
        if (it->second.original == original)
        {
            setGate(*it->first,
                    ready ? PdfFastDocument::EditState::Ready : PdfFastDocument::EditState::Failed);
            it = intents.erase(it);
        }
        else
            ++it;
    // Views that navigated onto the committing page after its intent was
    // dropped still hold a read-only gate; release them with the page.
    for (auto & [ view, gate ] : gates)
    {
        auto* pageView = view->GetSdrPageView();
        if (pageView && pageView->GetPage()->GetUniqueID() == pageId
            && gate.state != PdfFastDocument::EditState::Ready)
            setGate(*view,
                    ready ? PdfFastDocument::EditState::Ready : PdfFastDocument::EditState::Failed);
    }
}

bool PdfFastDocument::Impl::startCommit(const rtl::Reference<SdrGrafObj>& original,
                                        const pdffast::NativeImport::Result& result,
                                        sal_uInt64 generation)
{
    stagingInterrupted = false;
    stagingCancelled = false;
    if (commit || !original.is())
        return false;
    auto* page = original->getSdrPageFromSdrObject();
    if (!page || &page->getSdrModelFromSdrPage() != &doc || page->IsMasterPage())
    {
        completeCommitViews(original, 0, false);
        return false;
    }
    auto* entry = findPage(*page);
    if (!entry || entry->prepared)
    {
        completeCommitViews(original, entry ? entry->pageId : page->GetUniqueID(), true);
        return false;
    }
    if (!dynamic_cast<SdPage*>(page))
    {
        entry->failed = true;
        completeCommitViews(original, entry->pageId, false);
        return false;
    }
    if (!taskWanted(original, entry->pageId, generation))
    {
        SAL_INFO("pdffast", "native-edit-cancel pdf_page="
                                << original->GetGraphic().getPageNumber()
                                << " reason=stale-before-staging generation=" << generation);
        return false;
    }
    const auto started = Clock::now();
    const auto metadataStart = Clock::now();
    const bool metadataOk = ensureMetadata(*page);
    const auto metadataUs
        = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - metadataStart)
              .count();
    if (!metadataOk)
    {
        entry->failed = true;
        completeCommitViews(original, entry->pageId, false);
        SAL_WARN("pdffast", "Native page conversion skipped, metadata failed: page="
                                << original->GetGraphic().getPageNumber());
        SAL_WARN("pdffast",
                 "native-edit-failed pdf_page=" << original->GetGraphic().getPageNumber()
                                                << " stage=metadata reason=metadata-failed");
        return false;
    }
    if (!taskWanted(original, entry->pageId, generation))
    {
        SAL_INFO("pdffast", "native-edit-cancel pdf_page="
                                << original->GetGraphic().getPageNumber()
                                << " reason=stale-after-metadata generation=" << generation);
        return false;
    }
    // Staging (filter replay + clone) still runs in one UI-thread turn, but
    // the replay pumps the event loop in slices and abandons only when the
    // task token is invalidated; object insertion is sliced between turns.
    const bool wasPreparing = preparing;
    preparing = true;
    comphelper::ScopeGuard resetPreparing([&] { preparing = wasPreparing; });
    const bool changed = doc.IsChanged();
    const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
    const bool undo = doc.IsUndoEnabled();
    comphelper::ScopeGuard restore([&] {
        doc.EnableUndo(undo);
        doc.SetChanged(changed);
        if (auto* shell = doc.GetDocSh())
            shell->SetModified(modified);
    });
    doc.EnableUndo(false);
    // Catch silent changes to raw pages before capturing the editable baseline.
    if (page->GetObjCount() != 1 || primitives(*original) != entry->sourceContent)
        markDirty(*entry);
    const auto originalRect = original->GetLogicRect();
    SAL_INFO("pdffast",
             "native-edit-begin page="
                 << page->GetPageNum() << " pdf_page=" << original->GetGraphic().getPageNumber()
                 << " x=" << originalRect.Left() << " y=" << originalRect.Top()
                 << " width=" << originalRect.GetWidth() << " height=" << originalRect.GetHeight());
    // Other windows and pages retain their own raster demand during import.
    for (auto viewport = viewports.begin(); viewport != viewports.end();)
        if ((!viewport->second.native
             && viewport->second.preview.page == original->GetGraphic().getPageNumber())
            || std::any_of(viewport->second.adjacent.begin(), viewport->second.adjacent.end(),
                           [&](const TileKey& key) {
                               return key.page == original->GetGraphic().getPageNumber();
                           }))
            viewport = viewports.erase(viewport);
        else
            ++viewport;
    schedule();
    commit.emplace();
    commit->original = original;
    commit->pageId = entry->pageId;
    commit->generation = generation;
    commit->entry = entry;
    commit->originalPosition = original->GetOrdNum();
    commit->metadataUs = metadataUs;
    commit->started = started;
    commit->phase = Commit::Phase::Staging;
    pdffast::EditTaskControl control;
    activeControl = &control;
    activeOriginal = original;
    activeGeneration = generation;
    activePageId = entry->pageId;
    const auto clearActiveNow = [&] {
        if (activeControl == &control)
        {
            activeControl = nullptr;
            activeOriginal.clear();
            activeGeneration = 0;
            activePageId = 0;
        }
    };
    comphelper::ScopeGuard clearActive([&] { clearActiveNow(); });
    const auto ownsCommit = [&] {
        return commit && commit->phase == Commit::Phase::Staging && commit->original == original
               && commit->generation == generation;
    };
    const auto stagingStart = Clock::now();
    bool staged = false;
    std::vector<rtl::Reference<SdrObject>> stagedObjects;
    try
    {
        stagedObjects = stagePageObjects(original, result, true, &control);
        staged = true;
    }
    catch (const StagingInterrupted&)
    {
        stagingInterrupted = true;
        stagingCancelled
            = control.isCancelled() || !taskWanted(original, entry->pageId, generation);
    }
    catch (const css::uno::Exception& error)
    {
        SAL_WARN("pdffast", "Native page staging failed: " << error.Message);
    }
    catch (const std::exception& error)
    {
        SAL_WARN("pdffast", "Native page staging failed: " << error.what());
        SAL_WARN("pdffast", "native-edit-failed pdf_page=" << original->GetGraphic().getPageNumber()
                                                           << " stage=staging"
                                                           << " reason=" << error.what());
    }
    const auto stagingUs
        = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - stagingStart)
              .count();
    if (!ownsCommit())
    {
        // Defensive: never touch a commit created by another task. A valid
        // staging frame owns this slot for its whole duration.
        SAL_WARN("pdffast", "native-edit-staging-owner-lost pdf_page="
                                << original->GetGraphic().getPageNumber());
        return false;
    }
    if (!staged)
    {
        commit.reset();
        if (stagingInterrupted)
        {
            if (stagingCancelled)
            {
                // The target changed/was closed while the replay ran. Keep the
                // old page's preview untouched; the new request proceeds on
                // its own and old partial work is discarded.
                dropStagedResult();
                dropStaging();
                SAL_INFO("pdffast", "native-edit-cancel pdf_page="
                                        << original->GetGraphic().getPageNumber()
                                        << " reason=target-invalidated generation=" << generation);
            }
            else
            {
                // A same-target pause keeps the existing gate state (including
                // Preparing and its wait cursor) and retries after the debounce.
                for (auto & [ view, intent ] : intents)
                    if (intent.original == original && intent.generation == generation)
                        intent.due = Clock::now() + REQUEST_DEBOUNCE;
                SAL_INFO("pdffast",
                         "native-edit-interrupt pdf_page=" << original->GetGraphic().getPageNumber()
                                                           << " reason=paused");
            }
            schedule();
            return false;
        }
        entry->failed = true;
        completeCommitViews(original, entry->pageId, false);
        schedule();
        return false;
    }
    // Revalidate every resource after the staging pumps before publishing the
    // object vector to any synchronous barrier.
    auto* currentPage = original->getSdrPageFromSdrObject();
    if (control.isCancelled() || !taskWanted(original, entry->pageId, generation) || !currentPage
        || currentPage->GetUniqueID() != entry->pageId
        || &currentPage->getSdrModelFromSdrPage() != &doc || !dynamic_cast<SdPage*>(currentPage))
    {
        stagingInterrupted = true;
        stagingCancelled = true;
        commit.reset();
        dropStagedResult();
        dropStaging();
        SAL_INFO("pdffast", "native-edit-cancel pdf_page="
                                << original->GetGraphic().getPageNumber()
                                << " reason=stale-after-staging generation=" << generation);
        schedule();
        return false;
    }
    commit->objects = std::move(stagedObjects);
    commit->stagingUs = sal_uInt64(stagingUs);
    commit->phase = Commit::Phase::ReadyToInsert;
    clearActiveNow();
    // The staging page is gone once staging returns; rebind presentation
    // callbacks now instead of at the end, so no suspended slice ever holds a
    // dangling callback.
    const auto rebindStart = Clock::now();
    if (auto* stagedTarget = dynamic_cast<SdPage*>(currentPage))
        for (const auto& object : commit->objects)
        {
            SdrObjListIter children(*object, SdrIterMode::DeepWithGroups);
            while (children.IsMore())
            {
                auto* child = children.Next();
                if (child->GetUserCall() && child->GetUserCall() != stagedTarget)
                    child->SetUserCall(stagedTarget);
            }
        }
    SAL_INFO("pdffast", "native-edit-rebind pdf_page="
                            << original->GetGraphic().getPageNumber()
                            << " objects=" << commit->objects.size() << " rebind_us="
                            << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()
                                                                                     - rebindStart)
                                   .count());
    // Promote a Waiting navigation gate only now: the wait cursor must track
    // the actual UI-thread commit, not the background replay.
    for (auto & [ view, gate ] : gates)
    {
        auto* pageView = view->GetSdrPageView();
        if (pageView && pageView->GetPage()->GetUniqueID() == commit->pageId
            && gate.state != PdfFastDocument::EditState::Preparing)
            setGate(*view, PdfFastDocument::EditState::Preparing);
    }
    // Insertion happens below the opaque placeholder, so every slice repaint
    // would recompose the same visible page. Windows are frozen during each
    // short chain and thawed when it yields to the event loop/repaint.
    freezeCommitPaint(*commit);
    advanceCommit();
    return true;
}

void PdfFastDocument::Impl::freezeCommitPaint(Commit& current)
{
    // sd paints straight into the view's sd::Window; it does not register an
    // SdrPaintWindow for the main view. vcl::Window no longer derives from
    // OutputDevice, so map each registered output device back to its window
    // through GetOwnerWindow() and suspend painting on the window itself.
    for (const auto & [ device, view ] : devices)
        if (auto* window = device->GetOwnerWindow())
            if (window->IsPaintEnabled())
            {
                window->EnablePaint(false);
                current.paintFrozen.push_back(window);
            }
}

void PdfFastDocument::Impl::thawCommitPaint(Commit& current)
{
    for (auto* window : current.paintFrozen)
    {
        window->EnablePaint(true);
        window->Invalidate();
    }
    current.paintFrozen.clear();
}

bool PdfFastDocument::Impl::insertCommitSlice(Commit& current, bool unlimited)
{
    auto* page = current.original.is() ? current.original->getSdrPageFromSdrObject() : nullptr;
    if (!page || page->GetUniqueID() != current.pageId || &page->getSdrModelFromSdrPage() != &doc)
        return false;
    if (current.next >= current.objects.size())
        return true;
    const bool wasPreparing = preparing;
    preparing = true;
    comphelper::ScopeGuard resetPreparing([&] { preparing = wasPreparing; });
    const bool changed = doc.IsChanged();
    const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
    const bool undo = doc.IsUndoEnabled();
    const bool wasLocked = doc.isLocked();
    comphelper::ScopeGuard restore([&] {
        const auto unlockStart = Clock::now();
        doc.setLock(wasLocked);
        current.unlockUs += sal_uInt64(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - unlockStart)
                .count());
        doc.EnableUndo(undo);
        doc.SetChanged(changed);
        if (auto* shell = doc.GetDocSh())
            shell->SetModified(modified);
    });
    doc.EnableUndo(false);
    doc.setLock(true);
    const auto started = Clock::now();
    try
    {
        while (current.next < current.objects.size())
        {
            // Insert below the opaque PDF placeholder: the visible page stays
            // the complete raster preview until the final one-turn swap.
            page->InsertObject(current.objects[current.next].get(),
                               current.originalPosition + current.next);
            ++current.next;
            if (!unlimited && Clock::now() - started >= COMMIT_SLICE)
                break;
        }
    }
    catch (const css::uno::Exception& error)
    {
        SAL_WARN("pdffast", "Native page insert failed: " << error.Message);
        return false;
    }
    catch (const std::exception& error)
    {
        SAL_WARN("pdffast", "Native page insert failed: " << error.what());
        return false;
    }
    const auto elapsed = sal_uInt64(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count());
    current.insertUs += elapsed;
    current.maxSliceUs = std::max(current.maxSliceUs, elapsed);
    ++current.slices;
    return true;
}

void PdfFastDocument::Impl::finalizeCommit()
{
    if (!commit)
        return;
    auto& current = *commit;
    auto* page = current.original.is() ? current.original->getSdrPageFromSdrObject() : nullptr;
    if (!page || page->GetUniqueID() != current.pageId || &page->getSdrModelFromSdrPage() != &doc)
    {
        abortCommit(true, "page-gone");
        return;
    }
    const bool wasPreparing = preparing;
    preparing = true;
    comphelper::ScopeGuard resetPreparing([&] { preparing = wasPreparing; });
    const bool changed = doc.IsChanged();
    const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
    const bool undo = doc.IsUndoEnabled();
    comphelper::ScopeGuard restore([&] {
        doc.EnableUndo(undo);
        doc.SetChanged(changed);
        if (auto* shell = doc.GetDocSh())
            shell->SetModified(modified);
    });
    doc.EnableUndo(false);
    // The one-turn reveal: the staged objects are complete and already sit
    // below the placeholder, so removing the raster handout is the swap. The
    // removal broadcasts like preparePage's; never suppress it with setLock.
    page->RemoveObject(current.original->GetOrdNum());
    current.entry->prepared = true; // A blank native page is a valid editable page too.
    const auto rememberStart = Clock::now();
    rememberContent(*current.entry, *page);
    const auto rememberUs
        = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - rememberStart)
              .count();
    // Page geometry, background and annotations already belong to the live
    // Draw document. Materialization replaces only the source graphic;
    // importing must preserve page-format changes and edits made elsewhere.
    page->GetViewContact().ActionChanged();
    const auto original = current.original;
    const auto pageId = current.pageId;
    const auto objectCount = page->GetObjCount();
    SAL_INFO(
        "pdffast",
        "native-edit-prepare page="
            << page->GetPageNum() << " success=1 objects=" << objectCount
            << " metadata_us=" << current.metadataUs << " staging_us=" << current.stagingUs
            << " insert_us=" << current.insertUs << " unlock_us=" << current.unlockUs
            << " slices=" << current.slices << " max_slice_us=" << current.maxSliceUs
            << " remember_us=" << rememberUs << " total_us="
            << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - current.started)
                   .count());
    current.phase = Commit::Phase::Completed;
    thawCommitPaint(current);
    commit.reset();
    completeCommitViews(original, pageId, true);
    schedule();
}

void PdfFastDocument::Impl::abortCommit(bool failure, const char* reason)
{
    if (!commit)
        return;
    // The outer staging frame still owns a Staging commit and its resources;
    // cancellation is signaled through activeControl and handled on return.
    if (commit->phase == Commit::Phase::Staging)
        return;
    auto current = std::move(*commit);
    commit.reset();
    auto* page = current.original.is() ? current.original->getSdrPageFromSdrObject() : nullptr;
    const bool valid
        = page && page->GetUniqueID() == current.pageId && &page->getSdrModelFromSdrPage() == &doc;
    if (current.next)
    {
        // The placeholder was never removed: drop the partially inserted
        // objects and leave the page as it was before the commit.
        const bool wasPreparing = preparing;
        preparing = true;
        comphelper::ScopeGuard resetPreparing([&] { preparing = wasPreparing; });
        const bool changed = doc.IsChanged();
        const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
        const bool undo = doc.IsUndoEnabled();
        comphelper::ScopeGuard restore([&] {
            doc.EnableUndo(undo);
            doc.SetChanged(changed);
            if (auto* shell = doc.GetDocSh())
                shell->SetModified(modified);
        });
        doc.EnableUndo(false);
        if (valid)
        {
            for (auto object = current.objects.rbegin(); object != current.objects.rend(); ++object)
                if ((*object)->getSdrPageFromSdrObject() == page)
                    page->NbcRemoveObject((*object)->GetOrdNum());
            page->GetViewContact().ActionChanged();
        }
        else
        {
            // The page died with the staged objects it contained; anything it
            // never received must not keep a callback into it.
            for (const auto& object : current.objects)
                if (object->GetUserCall())
                    object->SetUserCall(nullptr);
        }
    }
    if (current.entry && failure)
        current.entry->failed = true;
    thawCommitPaint(current);
    SAL_INFO("pdffast", "native-edit-abort pdf_page="
                            << current.original->GetGraphic().getPageNumber() << " inserted="
                            << current.next << " failed=" << failure << " reason=" << reason);
    if (failure)
        completeCommitViews(current.original, current.pageId, false);
    schedule();
}

bool PdfFastDocument::Impl::finishCommitNow()
{
    if (!commit)
        return true;
    // An incomplete staging object vector is never a valid blank page. A
    // re-entrant save/export/barrier must not consume it; its caller either
    // fails explicitly or leaves the live placeholder untouched.
    if (commit->phase == Commit::Phase::Staging)
        return false;
    commit->phase = Commit::Phase::Inserting;
    if (!insertCommitSlice(*commit, true))
    {
        abortCommit(true, "sync-insert-failed");
        return true;
    }
    finalizeCommit();
    return true;
}

bool PdfFastDocument::Impl::advanceCommit()
{
    if (!commit)
        return false;
    if (commit->phase == Commit::Phase::Staging)
        return false; // A staging object vector is never ready for insertion.
    if (advancingCommit)
        return true; // Nested delivery re-entered; the outer loop owns the commit.
    advancingCommit = true;
    comphelper::ScopeGuard resetAdvancing([&] { advancingCommit = false; });
    commit->phase = Commit::Phase::Inserting;
    const auto chainedAt = Clock::now();
    freezeCommitPaint(*commit);
    for (;;)
    {
        // A pumped event may have finished the commit through a barrier
        // (save) or cancelled it (edit-mode-off); re-read the owner each time.
        if (!commit)
            return false;
        auto& current = *commit;
        if (!editMode)
        {
            abortCommit(false, "edit-mode-off");
            return false;
        }
        // Other valid page requests wait for this task to finish; only loss
        // of this exact target/generation invalidates the commit.
        bool wanted = false;
        bool anySameTarget = false;
        for (const auto & [ view, intent ] : intents)
        {
            if (intent.original == current.original)
            {
                anySameTarget = true;
                if (intent.generation == current.generation)
                    wanted = true;
            }
        }
        if (!wanted)
        {
            abortCommit(false, anySameTarget ? "superseded" : "target-gone");
            return false;
        }
        auto* page = current.original.is() ? current.original->getSdrPageFromSdrObject() : nullptr;
        // The page may have been deleted by the slide sorter while the commit
        // was suspended between slices; never touch a stale page pointer.
        if (!page || page->GetUniqueID() != current.pageId
            || &page->getSdrModelFromSdrPage() != &doc)
        {
            abortCommit(true, "page-gone");
            return false;
        }
        if (!insertCommitSlice(current, false))
        {
            abortCommit(true, "insert-failed");
            return false;
        }
        if (current.next == current.objects.size())
        {
            finalizeCommit();
            return true;
        }
        if (Clock::now() - chainedAt >= COMMIT_CHAIN_BUDGET)
        {
            // Hand the windows their paints back while waiting for the next
            // poll tick so scrolling/zooming can repaint; the next chain
            // re-applies the freeze.
            thawCommitPaint(current);
            return true;
        }
        // Pump the loop between slices: a real page switch or edit-mode exit
        // updates intents/editMode and is noticed at the top of the next
        // iteration. Mouse/repaint traffic is dispatched normally and never
        // cancels the conversion.
        Application::Reschedule(false);
        if (commit)
            invokeTestHook(PdfFastDocument::TestPhase::Inserting);
    }
}

std::vector<rtl::Reference<SdrObject>>
PdfFastDocument::Impl::stagePageObjects(const rtl::Reference<SdrGrafObj>& original,
                                        const pdffast::NativeImport::Result& result,
                                        bool interruptible, const pdffast::EditTaskControl* control)
{
    const bool changed = doc.IsChanged();
    const bool modified = doc.GetDocSh() && doc.GetDocSh()->IsModified();
    const bool undo = doc.IsUndoEnabled();
    comphelper::ScopeGuard restore([&] {
        doc.EnableUndo(undo);
        doc.SetChanged(changed);
        if (auto* shell = doc.GetDocSh())
            shell->SetModified(modified);
    });
    doc.EnableUndo(false);
    auto staged = importEditablePage(original, result, interruptible, control);
    if (!staged)
        throw std::runtime_error("Missing staged PDF page");
    const auto unlinkStart = Clock::now();
    std::vector<rtl::Reference<SdrObject>> objects;
    while (staged->GetObjCount())
        objects.push_back(staged->NbcRemoveObject(staged->GetObjCount() - 1));
    std::reverse(objects.begin(), objects.end());
    SAL_INFO("pdffast", "native-edit-unlink pdf_page="
                            << original->GetGraphic().getPageNumber()
                            << " objects=" << objects.size() << " unlink_us="
                            << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()
                                                                                     - unlinkStart)
                                   .count());
    return objects;
}

bool PdfFastDocument::Impl::preparePage(SdrPage& target, SdrView* view,
                                        const pdffast::NativeImport::Result* completed)
{
    auto& impl = *this;
    if (impl.preparing)
        return false;
    auto* it = impl.findPage(target);
    if (!it || it->prepared)
        return true;
    const auto metadataStart = Clock::now();
    if (!impl.ensureMetadata(target))
        return false;
    const auto metadataUs
        = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - metadataStart)
              .count();
    if (!completed)
    {
        // Explicit save/tests retain a synchronous barrier. Normal navigation
        // uses RequestCurrentPage and never waits for helper work on the UI.
        // A retained replay source holds the helper lease; release it first,
        // and never resume a paused import chain across the barrier.
        impl.dropStagedResult();
        impl.dropStaging();
        if (impl.running.is())
        {
            impl.importer->cancel();
            if (impl.pendingEditResult)
                impl.pendingEditResult.reset();
            else
                impl.importer->wait();
            impl.importer->release();
            impl.running.clear();
            impl.runningPrefetch = false;
        }
        if (!impl.importer->request(it->original->GetGraphic().getPageNumber()))
            return false;
        auto result = impl.importer->wait();
        comphelper::ScopeGuard release([&] { impl.importer->release(); });
        if (!result.success)
        {
            it->failed = true;
            SAL_WARN("pdffast", "Native single-page transport failed: " << result.error);
        }
        return preparePage(target, view, &result);
    }
    auto* page = &target;
    impl.preparing = true;
    comphelper::ScopeGuard resetPreparing([&] { impl.preparing = false; });
    const auto started = Clock::now();
    const bool changed = impl.doc.IsChanged();
    const bool modified = impl.doc.GetDocSh() && impl.doc.GetDocSh()->IsModified();
    const bool undo = impl.doc.IsUndoEnabled();
    // Catch silent changes to raw pages before capturing the editable baseline.
    if (page->GetObjCount() != 1 || primitives(*it->original) != it->sourceContent)
        markDirty(*it);
    const auto originalRect = it->original->GetLogicRect();
    SAL_INFO("pdffast",
             "native-edit-begin page="
                 << page->GetPageNum() << " pdf_page=" << it->original->GetGraphic().getPageNumber()
                 << " x=" << originalRect.Left() << " y=" << originalRect.Top()
                 << " width=" << originalRect.GetWidth() << " height=" << originalRect.GetHeight());
    // Other windows and pages retain their own raster demand during import.
    for (auto viewport = impl.viewports.begin(); viewport != impl.viewports.end();)
        if ((!viewport->second.native
             && viewport->second.preview.page == it->original->GetGraphic().getPageNumber())
            || std::any_of(viewport->second.adjacent.begin(), viewport->second.adjacent.end(),
                           [&](const TileKey& key) {
                               return key.page == it->original->GetGraphic().getPageNumber();
                           }))
            viewport = impl.viewports.erase(viewport);
        else
            ++viewport;
    impl.schedule();
    comphelper::ScopeGuard restore([&] {
        if (view)
            view->UnmarkAllObj();
        impl.doc.EnableUndo(undo);
        impl.doc.SetChanged(changed);
        if (auto* shell = impl.doc.GetDocSh())
            shell->SetModified(modified);
    });
    impl.doc.EnableUndo(false);
    if (view)
        view->UnmarkAllObj();
    // Stage/insert/rememberContent are the remaining UI-thread costs of a
    // commit; keep them separately visible so scheduling stays measurable.
    sal_uInt64 stagingUs = 0, insertUs = 0, rememberUs = 0;
    try
    {
        auto* targetPage = dynamic_cast<SdPage*>(page);
        if (!targetPage)
            throw std::runtime_error("Missing native Draw page");
        const auto originalPosition = it->original->GetOrdNum();
        const auto stagingStart = Clock::now();
        // Synchronous barrier (save/tests): keep the replay atomic here so a
        // stray mouse movement cannot abort a save or the public API.
        std::vector<rtl::Reference<SdrObject>> objects
            = impl.stagePageObjects(it->original, *completed, false, nullptr);
        stagingUs
            = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - stagingStart)
                  .count();
        bool committed = false;
        comphelper::ScopeGuard rollback([&] {
            if (committed)
                return;
            for (const auto& object : objects)
                if (object->getSdrPageFromSdrObject() == page)
                    page->NbcRemoveObject(object->GetOrdNum());
            if (it->original->getSdrPageFromSdrObject() != page)
                page->NbcInsertObject(it->original.get(), originalPosition);
            page->GetViewContact().ActionChanged();
        });
        {
            // Batch insertion: suppress the per-object model broadcast (UNO
            // shape events, repaint marks) like the SD import filters do via
            // setLock. Large pages otherwise pay one broadcast per object;
            // the page-level ActionChanged below delivers one update.
            const bool wasLocked = impl.doc.isLocked();
            impl.doc.setLock(true);
            comphelper::ScopeGuard unlock([&] { impl.doc.setLock(wasLocked); });
            std::size_t position = originalPosition;
            for (const auto& object : objects)
                page->InsertObject(object.get(), position++);
        }
        // SdPage cloning rebinds presentation callbacks to the staging page.
        // Moving its objects must not leave that temporary page as a callback.
        SdrObjListIter callbacks(page, SdrIterMode::DeepWithGroups);
        while (callbacks.IsMore())
        {
            auto* object = callbacks.Next();
            if (object->GetUserCall() && object->GetUserCall() != targetPage)
                object->SetUserCall(targetPage);
        }
        page->RemoveObject(it->original->GetOrdNum());
        committed = true;
        it->prepared = true; // A blank native page is a valid editable page too.
        insertUs
            = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - stagingStart)
                  .count()
              - stagingUs;
        const auto rememberStart = Clock::now();
        impl.rememberContent(*it, *page);
        rememberUs
            = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - rememberStart)
                  .count();
        // Page geometry, background and annotations already belong to the live
        // Draw document. Materialization replaces only the source graphic;
        // importing must preserve page-format changes and edits made elsewhere.
        page->GetViewContact().ActionChanged();
    }
    catch (const css::uno::Exception& error)
    {
        SAL_WARN("pdffast", "Native single-page import failed: " << error.Message);
    }
    catch (const std::exception& error)
    {
        SAL_WARN("pdffast", "Native single-page import failed: " << error.what());
    }
    it->failed = !it->prepared;
    SAL_INFO("pdffast",
             "native-edit-prepare page="
                 << page->GetPageNum() << " success=" << it->prepared
                 << " objects=" << page->GetObjCount() << " metadata_us=" << metadataUs
                 << " staging_us=" << stagingUs << " insert_us=" << insertUs
                 << " remember_us=" << rememberUs << " total_us="
                 << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started)
                        .count());
    return it->prepared;
}
}
