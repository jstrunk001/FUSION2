#pragma once
#ifndef LP_EMBEDDEDRUNTIMEDATA_H
#define LP_EMBEDDEDRUNTIMEDATA_H

#include<filesystem>
#include<string>

namespace lazuli {

	// Resolves the directory holding proj.db, proj.ini, and gdal-data/.
	// 1. If proj.db already exists next to the executable (exeDir), returns exeDir.
	// 2. Otherwise, on Windows builds with an embedded RCDATA runtime bundle,
	//    extracts the bundle once into %LOCALAPPDATA%\Lazuli\runtime\<hash>\
	//    (synchronized across concurrent processes) and returns that directory.
	// 3. Falls back to exeDir if no embedded bundle is present.
	std::filesystem::path resolveRuntimeDataDir(const std::string& exeDir);

}

#endif
