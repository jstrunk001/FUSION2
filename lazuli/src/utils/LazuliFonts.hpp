#pragma once
#ifndef LP_LAZULIFONTS_H
#define LP_LAZULIFONTS_H

#include"..\imgui\imgui.h"

namespace lazuli {
	class LazuliFonts {
	public:
		static ImFont* getRegularFont();
		static ImFont* getBoldFont();
		static ImFont* getTitleFont();
		static void initFonts();
	};
}

#endif