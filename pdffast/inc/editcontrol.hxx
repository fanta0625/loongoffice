/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once

#include <atomic>

namespace pdffast
{
// Task invalidation token shared by sd's PdfFastDocument and the private
// pdfimport replay. The document owns the token on the UI thread for the
// duration of a synchronous filter call; the replay only polls it. Ordinary
// interaction (mouse movement, hover, repaint, same-page scroll/zoom) never
// sets it. It is set only when the conversion target becomes stale: page
// switch, edit-mode exit, deleted page or view destruction.
struct EditTaskControl
{
    std::atomic<bool> cancelled{ false };

    void cancel() noexcept { cancelled.store(true, std::memory_order_release); }
    bool isCancelled() const noexcept { return cancelled.load(std::memory_order_acquire); }
};
}
