# Third-party notices

## Lapis

The coordinate system layer (`include/fusion/crs/`, `src/libfusion_core/CoordRef.cpp`,
`CoordTransform.cpp`, `ProjSupport.*`) is adapted from the GIS library of Lapis,
https://github.com/jontkane/Lapis. The notice below is kept as required by its license,
and is repeated at the top of `src/libfusion_core/ProjSupport.h`.

Copyright (c) 2025 University of Washington. Developed in the Precision Forestry Cooperative by Jonathan Kane

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.

Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.

Neither the name of the University of Washington nor the names of its contributors may be used to endorse or promote products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE UNIVERSITY OF WASHINGTON AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE UNIVERSITY OF WASHINGTON OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## FUSION (legacy command-line tools, version 4.40)

Prepared by Bob McGaughey, USDA Forest Service, Pacific Northwest Research Station.
Licensing status of this code is to be confirmed.

## Libraries linked into the built programs

GDAL, PROJ, LASzip, and SQLite, each under its own license. The exact versions and
license texts are to be listed here.

## Lazuli

The `lazuli/` folder holds the Lazuli interface and engine, derived from Lapis. Its license is
`lazuli/LICENSE.txt` (BSD 3-Clause). The Lapis notice above also applies to it. Parts of the FUSION2 tools ported from it keep the same notice:
`TerrainMetrics.*` and `CanopySurfaceMetrics.*` in `include/fusion/metrics/` and `src/libfusion_core/`.
