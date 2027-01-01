#pragma once
#ifndef lp_lazulitypedefs_h
#define lp_lazulitypedefs_h

#define LAZULI_VERSION_MAJOR 1
#define LAZULI_VERSION_MINOR 0

//if this is true, the program will catch errors and log them in the gui
//if false, the program will crash (and provide a more useful traceback)
#define LAZULI_HANDLE_ERRORS true

namespace lazuli {
	using csm_t = coord_t;
	using taoid_t = uint32_t; //int64 would be ideal but none of the common raster formats support it
}

#endif