#include"test_pch.hpp"
#include"../utils/GridWindow.hpp"

using namespace lazuli;

TEST(GridWindowTest, wholeWindowMatchesFullGrid)
{
	Alignment full(100.0, 200.0, 10, 12, 5.0, 5.0, CoordRef());
	GridWindow w = GridWindow::whole(full);
	EXPECT_TRUE(w.isWhole);
	EXPECT_EQ(w.firstRow, 0);
	EXPECT_EQ(w.firstCol, 0);
	EXPECT_EQ(w.align.nrow(), 10);
	EXPECT_EQ(w.align.ncol(), 12);
	EXPECT_DOUBLE_EQ(w.extent.xmin(), 100.0);
	EXPECT_DOUBLE_EQ(w.extent.ymin(), 200.0);
	EXPECT_DOUBLE_EQ(w.extent.xmax(), 160.0);
	EXPECT_DOUBLE_EQ(w.extent.ymax(), 250.0);
	EXPECT_EQ(w.cellFromFullRowCol(3, 4), full.cellFromRowColUnsafe(3, 4));
}

TEST(GridWindowTest, partWindowClipsEdgesAndMapsCells)
{
	Alignment full(100.0, 200.0, 10, 12, 5.0, 5.0, CoordRef());
	GridWindow a = GridWindow::part(full, 0, 0, 6, 7);
	GridWindow b = GridWindow::part(full, 0, 7, 6, 7); // clips past ncol=12
	EXPECT_FALSE(a.isWhole);
	EXPECT_EQ(a.align.nrow(), 6);
	EXPECT_EQ(a.align.ncol(), 7);
	EXPECT_EQ(b.align.ncol(), 5);
	// Neighboring windows share exact edge
	EXPECT_DOUBLE_EQ(a.extent.xmax(), b.extent.xmin());
	EXPECT_DOUBLE_EQ(b.extent.xmax(), full.xmax());
	// Cell mapping
	EXPECT_EQ(a.cellFromFullRowCol(0, 6), a.align.cellFromRowColUnsafe(0, 6));
	EXPECT_EQ(a.cellFromFullRowCol(0, 7), -1);
	EXPECT_EQ(b.cellFromFullRowCol(0, 7), b.align.cellFromRowColUnsafe(0, 0));
	EXPECT_EQ(b.cellFromFullRowCol(0, 6), -1);
}

TEST(GridWindowTest, widenedClampsToGridAndOutsideThrows)
{
	Alignment full(0.0, 0.0, 8, 8, 10.0, 10.0, CoordRef());
	GridWindow inner = GridWindow::part(full, 1, 1, 3, 3);
	GridWindow wide = GridWindow::widened(full, inner, 2);
	EXPECT_EQ(wide.firstRow, 0);
	EXPECT_EQ(wide.firstCol, 0);
	EXPECT_EQ(wide.align.nrow(), 6);
	EXPECT_EQ(wide.align.ncol(), 6);
	EXPECT_THROW(GridWindow::part(full, 10, 0, 2, 2), OutsideExtentException);
}
