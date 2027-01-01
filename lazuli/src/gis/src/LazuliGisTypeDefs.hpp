#pragma once
#ifndef lp_lazuligistypedefs_h
#define lp_lazuligistypedefs_h

namespace lazuli {

	using coord_t = double;
	using cell_t = int64_t;
	using rowcol_t = int32_t;
	constexpr coord_t LAZULI_EPSILON = 0.0001;
	using intensity_t = uint32_t;
	using metric_t = float;
	using band_t = int;
}

#endif