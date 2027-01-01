#pragma once
#ifndef LP_BLOCKRUNNER_H
#define LP_BLOCKRUNNER_H

#include"..\utils\GridWindow.hpp"
#include<string>
#include<vector>

namespace lazuli {

	class ParameterManager;

	// The extent of input data a block needs to read so that every cell inside
	// window produces the same value as a run of the whole project (accounting
	// for metric cell edge snapping, CSM smoothing/hole-filling/fileReach, and
	// topographic focal/TPI buffers).
	Extent blockReadExtentForWindow(ParameterManager& pm, const GridWindow& window);

	// Runs the current project one block at a time, each in its own child
	// process, writing progress and resume files in <output>/_processing/ in
	// the shared format (docs/run_folder_format.md), and building .vrt mosaics
	// over the completed block rasters.
	//
	// Exit codes:
	//   0 - every block finished with no damaged/unreadable inputs
	//   1 - could not start (unsupported product, invalid settings, changed settings)
	//   2 - completed, but a block failed or an input file was damaged/unreadable
	//   3 - stopped by <output>/_processing/stop.request
	int runInBlocks(const std::vector<std::string>& originalArgs);

}

#endif
