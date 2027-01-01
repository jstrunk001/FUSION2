#pragma once
#ifndef LP_GRIDWINDOW_H
#define LP_GRIDWINDOW_H

#include<Alignment.hpp>

namespace lazuli {

	// The part of a project's grid that a run holds in memory and writes to disk: one block of a
	// block run, or the whole grid otherwise. Every calculation still uses the full grid, so that
	// a point falls in the same cell however the project is divided; the window only says where
	// a cell of the full grid is stored.
	struct GridWindow {
		Alignment align;         // the cells of the window
		Extent extent;           // its outline; neighboring windows have exactly the same edge in common
		rowcol_t firstRow = 0;   // position of its upper left cell in the full grid
		rowcol_t firstCol = 0;
		bool isWhole = true;

		static GridWindow whole(const Alignment& full) {
			GridWindow out;
			out.align = full;
			out.extent = (Extent)full;
			return out;
		}

		// Rows and columns outside the full grid are cut off. At least one cell must remain.
		static GridWindow part(const Alignment& full, rowcol_t firstRow, rowcol_t firstCol, rowcol_t nRow, rowcol_t nCol) {
			const rowcol_t endRow = std::min(firstRow + nRow, full.nrow());
			const rowcol_t endCol = std::min(firstCol + nCol, full.ncol());
			GridWindow out;
			out.isWhole = false;
			out.firstRow = std::max((rowcol_t)0, firstRow);
			out.firstCol = std::max((rowcol_t)0, firstCol);
			if (endRow <= out.firstRow || endCol <= out.firstCol) {
				throw OutsideExtentException("The window lies outside the grid");
			}
			auto xEdge = [&](rowcol_t col) { return col == full.ncol() ? full.xmax() : full.xmin() + full.xres() * col; };
			auto yEdge = [&](rowcol_t row) { return row == full.nrow() ? full.ymin() : full.ymax() - full.yres() * row; };
			out.extent = Extent(xEdge(out.firstCol), xEdge(endCol), yEdge(endRow), yEdge(out.firstRow), full.crs());
			out.align = Alignment(out.extent.xmin(), out.extent.ymin(), endRow - out.firstRow, endCol - out.firstCol,
				full.xres(), full.yres(), full.crs());
			return out;
		}

		// The same window widened by a number of cells on every side
		static GridWindow widened(const Alignment& full, const GridWindow& window, rowcol_t nCells) {
			return part(full, window.firstRow - nCells, window.firstCol - nCells,
				window.align.nrow() + 2 * nCells, window.align.ncol() + 2 * nCells);
		}

		// The cell number inside the window of a cell of the full grid; -1 if it lies outside
		cell_t cellFromFullRowCol(rowcol_t fullRow, rowcol_t fullCol) const {
			const rowcol_t row = fullRow - firstRow;
			const rowcol_t col = fullCol - firstCol;
			if (row < 0 || col < 0 || row >= align.nrow() || col >= align.ncol()) {
				return -1;
			}
			return align.cellFromRowColUnsafe(row, col);
		}
	};
}

#endif
