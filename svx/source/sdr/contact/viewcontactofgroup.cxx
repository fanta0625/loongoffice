/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * This file incorporates work covered by the following license notice:
 *
 *   Licensed to the Apache Software Foundation (ASF) under one or more
 *   contributor license agreements. See the NOTICE file distributed
 *   with this work for additional information regarding copyright
 *   ownership. The ASF licenses this file to you under the Apache
 *   License, Version 2.0 (the "License"); you may not use this file
 *   except in compliance with the License. You may obtain a copy of
 *   the License at http://www.apache.org/licenses/LICENSE-2.0 .
 */

#include <sdr/contact/viewcontactofgroup.hxx>
#include <svx/svdogrp.hxx>
#include <svx/svddef.hxx>
#include <svx/sdr/contact/viewobjectcontact.hxx>
#include <sdr/contact/viewobjectcontactofgroup.hxx>
#include <drawinglayer/primitive2d/sdrdecompositiontools2d.hxx>
#include <drawinglayer/primitive2d/groupprimitive2d.hxx>
#include <editeng/xmlcnitm.hxx>
#include <tools/debug.hxx>
#include <vcl/canvastools.hxx>


namespace sdr::contact
{
        // Create an Object-Specific ViewObjectContact, set ViewContact and
        // ObjectContact. Always needs to return something.
        ViewObjectContact& ViewContactOfGroup::CreateObjectSpecificViewObjectContact(ObjectContact& rObjectContact)
        {
            ViewObjectContact* pRetval = new ViewObjectContactOfGroup(rObjectContact, *this);
            DBG_ASSERT(pRetval, "ViewContactOfGroup::CreateObjectSpecificViewObjectContact() failed (!)");

            return *pRetval;
        }

        ViewContactOfGroup::ViewContactOfGroup(SdrObjGroup& rGroup)
        :   ViewContactOfSdrObj(rGroup)
        {
        }

        ViewContactOfGroup::~ViewContactOfGroup()
        {
        }

        OUString ViewContactOfGroup::getBlendMode() const
        {
            if (GetObjectCount() != 2)
                return {};
            const auto* pFallback = GetSdrObjGroup().GetSubList()->GetObj(1);
            const auto& rAttributes = pFallback->GetMergedItem(SDRATTR_XMLATTRIBUTES);
            for (sal_uInt16 i = 0; i < rAttributes.GetAttrCount(); ++i)
                if (rAttributes.GetAttrLName(i) == "ofd-blend-mode"
                    && rAttributes.GetAttrNamespace(i) == "urn:loongoffice:ofd:1.0")
                    return rAttributes.GetAttrValue(i);
            return {};
        }

        void ViewContactOfGroup::createViewIndependentPrimitive2DSequence(drawinglayer::primitive2d::Primitive2DDecompositionVisitor& rVisitor) const
        {
            const sal_uInt32 nObjectCount(GetObjectCount());
            if (auto aMode = getBlendMode(); !aMode.isEmpty())
            {
                using namespace drawinglayer::primitive2d;
                Primitive2DContainer aSource, aFallback;
                GetViewContact(0).getViewIndependentPrimitive2DContainer(aSource);
                GetViewContact(1).getViewIndependentPrimitive2DContainer(aFallback);
                rVisitor.visit(Primitive2DReference(new BlendPrimitive2D(
                    std::move(aSource), std::move(aFallback), std::move(aMode))));
                return;
            }

            if(nObjectCount)
            {
                // collect all sub-primitives
                for(sal_uInt32 a(0); a < nObjectCount; a++)
                {
                    const ViewContact& rCandidate(GetViewContact(a));
                    rCandidate.getViewIndependentPrimitive2DContainer(rVisitor);
                }
            }
            else
            {
                // append an invisible outline for the cases where no visible content exists
                const basegfx::B2DRange aCurrentRange = vcl::unotools::b2DRectangleFromRectangle(GetSdrObjGroup().GetLastBoundRect());

                const drawinglayer::primitive2d::Primitive2DReference xReference(
                    drawinglayer::primitive2d::createHiddenGeometryPrimitives2D(
                        false, aCurrentRange));

                rVisitor.visit(xReference);
            }
        }

} // end of namespace

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
