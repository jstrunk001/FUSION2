// Private helpers shared by CoordRef.cpp and CoordTransform.cpp (not installed
// and not part of the public headers, so proj.h never leaks into them).
//
// The one-context-per-thread idea, and the 5 x 5 point test in CoordRef.cpp,
// are adapted from Lapis (https://github.com/jontkane/Lapis):
//
// Copyright (c) 2025 University of Washington. Developed in the Precision
// Forestry Cooperative by Jonathan Kane.
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
// Redistributions of source code must retain the above copyright notice, this
// list of conditions and the following disclaimer.
// Redistributions in binary form must reproduce the above copyright notice,
// this list of conditions and the following disclaimer in the documentation
// and/or other materials provided with the distribution.
// Neither the name of the University of Washington nor the names of its
// contributors may be used to endorse or promote products derived from this
// software without specific prior written permission.
// THIS SOFTWARE IS PROVIDED BY THE UNIVERSITY OF WASHINGTON AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
// TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
// PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE UNIVERSITY OF WASHINGTON OR
// CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
// EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
// PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
// OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
// WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
// OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
// ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#ifndef FUSION_CRS_PROJSUPPORT_H
#define FUSION_CRS_PROJSUPPORT_H

#include "fusion/crs/CoordRef.h"

#include <proj.h>

#include <memory>
#include <string>

namespace fusion::crs::detail {

// A PROJ object that destroys itself. May be empty (null).
using SharedPJ = std::shared_ptr<PJ>;

SharedPJ MakeSharedPJ(PJ* pj);

// The PROJ context of the calling thread, created on first use. A PROJ
// context must not be used by two threads at once, so each thread gets its
// own. Contexts are never destroyed: a PROJ object created in one thread may
// later be destroyed by another, and it needs its context to still exist.
PJ_CONTEXT* ThreadContext();

// A CRS with any "bound" wrapper (a datum shift attached by older WKT)
// removed, so type and unit queries see the underlying CRS.
SharedPJ UnwrapBoundCrs(const SharedPJ& crs);

// The horizontal part of a CRS: the first part of a compound CRS, or the
// CRS itself.
SharedPJ HorizontalPart(const SharedPJ& crs);

// The vertical part of a compound CRS, or null when there is none.
SharedPJ VerticalPart(const SharedPJ& crs);

// The proj_data folder beside the running executable, where the build
// copies PROJ's proj.db; empty when the folder or database is missing. Every
// context is pointed at it, and ProjDataDirectory is also what the GDAL
// calls made by this library rely on (see ConfigureGdalProjData).
std::string ProjDataDirectory();

// Tells GDAL (once per process) where proj.db is, the same way
// GDALRaster does, so a raster opened to read its CRS finds its EPSG codes.
void ConfigureGdalProjData();

} // namespace fusion::crs::detail

namespace fusion::crs {

// What a CoordRef holds. Defined here, not in CoordRef.h, so the PROJ types
// stay out of the public header; CoordTransform.cpp reads the same fields.
struct CoordRef::Impl {
    detail::SharedPJ crs;
    detail::SharedPJ horizontal;
    detail::SharedPJ vertical; // null when the CRS has no vertical part
    LinearUnit zUnit;
    std::string wkt;
    size_t hash{0};
};

} // namespace fusion::crs

#endif // FUSION_CRS_PROJSUPPORT_H
