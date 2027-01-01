#include"test_pch.hpp"
#include"..\algorithms\PointSource.hpp"
#include"..\algorithms\AlreadyNormalized.hpp"
#include"..\algorithms\VendorRaster.hpp"

#include<filesystem>
#include<cmath>
#include<limits>
#include<thread>

namespace lazuli {

	namespace {

		// Minimal DemFileGetter for VendorRasterApplier unit tests.
		class SingleDemGetter {
		public:
			explicit SingleDemGetter(const std::filesystem::path& demPath,
				const LinearUnit& zUnitOverride = linearUnitPresets::unknownLinear)
				: _path(demPath), _align(demPath.string()), _zUnitOverride(zUnitOverride)
			{
				if (!_zUnitOverride.isUnknown()) {
					_align.setZUnits(_zUnitOverride);
				}
				_aligns.push_back(_align);
			}

			const std::vector<Alignment>& demAligns() const { return _aligns; }
			const Alignment& demAlign(size_t, const CoordRef& crs) const {
				_cachedProj = transformAlignment(_align, crs);
				return _cachedProj;
			}
			size_t nDem() const { return 1; }
			std::optional<Raster<coord_t>> getDem(size_t, const Extent&) const {
				Raster<coord_t> r(_path.string());
				if (!_zUnitOverride.isUnknown()) {
					r.setZUnits(_zUnitOverride);
				}
				return r;
			}

		private:
			std::filesystem::path _path;
			Alignment _align;
			LinearUnit _zUnitOverride;
			std::vector<Alignment> _aligns;
			mutable Alignment _cachedProj;
		};

		// Temporary directory cleaned up on destruction (only test artifacts created here).
		struct TempTestDir {
			std::filesystem::path dir;
			explicit TempTestDir(const std::string& tag) {
				dir = std::filesystem::temp_directory_path() / ("lazuli_raster_src_test_" + tag);
				std::filesystem::create_directories(dir);
			}
			~TempTestDir() {
				std::error_code ec;
				std::filesystem::remove_all(dir, ec);
			}
		};

		// Write a small projected GeoTIFF (EPSG:32610, UTM 10N meters) from a Raster<float>.
		std::filesystem::path writeTestRaster(const std::filesystem::path& path,
			double xmin, double ymin, int ncol, int nrow, double res,
			const std::vector<std::optional<float>>& values)
		{
			CoordRef crs("EPSG:32610");
			Alignment align(Extent(xmin, xmin + ncol * res, ymin, ymin + nrow * res, crs),
				xmin, ymin, res, res);
			Raster<float> r(align);
			for (size_t i = 0; i < values.size(); ++i) {
				if (values[i].has_value()) {
					r[static_cast<cell_t>(i)].has_value() = true;
					r[static_cast<cell_t>(i)].value() = values[i].value();
				}
			}
			r.writeRaster(path.string());
			return path;
		}
	}

	TEST(RasterPointSourceTest, emitsPixelCentersAndSkipsNoData) {
		TempTestDir tmp("centers");
		// 2 rows x 3 cols, 2 m pixels, origin (500000, 5000000) -> ymax = 5000004
		// Row 0 (y = 5000003): 5.0, NoData, 12.5
		// Row 1 (y = 5000001): NaN, 0.0, 8.25
		const float nanVal = std::numeric_limits<float>::quiet_NaN();
		std::vector<std::optional<float>> vals = {
			5.0f, std::nullopt, 12.5f,
			nanVal, 0.0f, 8.25f
		};
		auto tif = writeTestRaster(tmp.dir / "chm.tif", 500000.0, 5000000.0, 3, 2, 2.0, vals);

		RasterPointSource src(tif.string());
		EXPECT_EQ(src.filename(), tif.string());
		EXPECT_EQ(src.nPointsRemaining(), 6u);

		LidarPointVector pts = src.getPoints(100);
		EXPECT_EQ(src.nPointsRemaining(), 0u);
		ASSERT_EQ(pts.size(), 4u);

		// Pixel (row 0, col 0): center (500001, 5000003), z = 5.0
		EXPECT_NEAR(pts[0].x, 500001.0, 1e-6);
		EXPECT_NEAR(pts[0].y, 5000003.0, 1e-6);
		EXPECT_NEAR(pts[0].z, 5.0, 1e-5);
		EXPECT_EQ(pts[0].intensity, 0);
		EXPECT_EQ(pts[0].returnNumber, 1);

		// Pixel (row 0, col 2): center (500005, 5000003), z = 12.5
		EXPECT_NEAR(pts[1].x, 500005.0, 1e-6);
		EXPECT_NEAR(pts[1].y, 5000003.0, 1e-6);
		EXPECT_NEAR(pts[1].z, 12.5, 1e-5);

		// Pixel (row 1, col 1): center (500003, 5000001), z = 0.0
		EXPECT_NEAR(pts[2].x, 500003.0, 1e-6);
		EXPECT_NEAR(pts[2].y, 5000001.0, 1e-6);
		EXPECT_NEAR(pts[2].z, 0.0, 1e-5);

		// Pixel (row 1, col 2): center (500005, 5000001), z = 8.25
		EXPECT_NEAR(pts[3].x, 500005.0, 1e-6);
		EXPECT_NEAR(pts[3].y, 5000001.0, 1e-6);
		EXPECT_NEAR(pts[3].z, 8.25, 1e-5);
	}

	TEST(RasterPointSourceTest, streamsInSmallBatches) {
		TempTestDir tmp("batches");
		std::vector<std::optional<float>> vals = {
			1.0f, 2.0f, std::nullopt,
			4.0f, 5.0f, 6.0f
		};
		auto tif = writeTestRaster(tmp.dir / "chm.tif", 500000.0, 5000000.0, 3, 2, 1.0, vals);

		RasterPointSource src(tif.string());
		std::vector<double> heights;
		while (src.nPointsRemaining() > 0) {
			LidarPointVector batch = src.getPoints(2);
			for (const LasPoint& p : batch) {
				heights.push_back(p.z);
			}
		}

		ASSERT_EQ(heights.size(), 5u);
		EXPECT_NEAR(heights[0], 1.0, 1e-5);
		EXPECT_NEAR(heights[1], 2.0, 1e-5);
		EXPECT_NEAR(heights[2], 4.0, 1e-5);
		EXPECT_NEAR(heights[3], 5.0, 1e-5);
		EXPECT_NEAR(heights[4], 6.0, 1e-5);
	}

	TEST(RasterPointSourceTest, alreadyNormalizedAppliesHeightFilter) {
		TempTestDir tmp("filter");
		std::vector<std::optional<float>> vals = {
			-2.0f, 0.5f, 5.0f, 25.0f
		};
		auto tif = writeTestRaster(tmp.dir / "chm.tif", 500000.0, 5000000.0, 2, 2, 1.0, vals);

		CoordRef outCrs("EPSG:32610");
		auto src = std::make_unique<RasterPointSource>(tif.string());
		AlreadyNormalized algo;
		algo.setMinMax(0.0, 20.0);
		auto applier = algo.getApplier(std::move(src), outCrs);

		std::vector<double> kept;
		while (applier->pointsRemaining() > 0) {
			auto view = applier->getPoints(100);
			for (const LasPoint& p : view) {
				kept.push_back(p.z);
			}
		}

		ASSERT_EQ(kept.size(), 2u);
		EXPECT_NEAR(kept[0], 0.5, 1e-5);
		EXPECT_NEAR(kept[1], 5.0, 1e-5);
	}

	TEST(RasterPointSourceTest, vendorRasterSubtractsGround) {
		TempTestDir tmp("ground");
		// 3x3 surface model at 100 m + heights {2, 4, 6, ...}
		std::vector<std::optional<float>> dsmVals = {
			102.0f, 104.0f, 106.0f,
			108.0f, 110.0f, 112.0f,
			114.0f, 116.0f, 118.0f
		};
		// 3x3 flat ground model at 100.0 m
		std::vector<std::optional<float>> demVals(9, 100.0f);

		auto dsmTif = writeTestRaster(tmp.dir / "dsm.tif", 500000.0, 5000000.0, 3, 3, 2.0, dsmVals);
		auto demTif = writeTestRaster(tmp.dir / "dem.tif", 500000.0, 5000000.0, 3, 3, 2.0, demVals);

		CoordRef outCrs("EPSG:32610");
		SingleDemGetter demGetter(demTif);
		VendorRaster<SingleDemGetter> algo(&demGetter);
		algo.setMinMax(0.0, 100.0);

		auto src = std::make_unique<RasterPointSource>(dsmTif.string());
		auto applier = algo.getApplier(std::move(src), outCrs);

		std::vector<double> heights;
		while (applier->pointsRemaining() > 0) {
			auto view = applier->getPoints(100);
			for (const LasPoint& p : view) {
				heights.push_back(p.z);
			}
		}

		ASSERT_EQ(heights.size(), 9u);
		for (size_t i = 0; i < heights.size(); ++i) {
			EXPECT_NEAR(heights[i], 2.0 * static_cast<double>(i + 1), 1e-4);
		}
	}

	// ISSUE-017 regression test: Cat2D DEM reprojection (EPSG:3310 -> EPSG:5070) must
	// preserve the DEM's vertical unit (international feet) and convert it once to meters.
	TEST(RasterPointSourceTest, vendorRasterCrossCrsPreservesDemZUnits) {
		TempTestDir tmp("issue017");
		CoordRef crsCa("EPSG:3310");
		const double res = 10.0;
		const double xmin = -90000.0;
		const double ymin = 166000.0;

		// 5x5 DSM in EPSG:3310 meters: ground (100 m) + canopy height (10 m) = 110 m.
		Alignment alignDsm(Extent(xmin, xmin + 5 * res, ymin, ymin + 5 * res, crsCa), xmin, ymin, res, res);
		Raster<float> dsm(alignDsm);
		for (cell_t c = 0; c < dsm.ncell(); ++c) {
			dsm[c].has_value() = true;
			dsm[c].value() = 110.0f;
		}
		auto dsmTif = tmp.dir / "dsm_ca_m.tif";
		dsm.writeRaster(dsmTif.string());

		// 9x9 DEM in EPSG:3310 covering a wider margin, elevation 100 m stored in international feet.
		Alignment alignDem(Extent(xmin - 2 * res, xmin + 7 * res, ymin - 2 * res, ymin + 7 * res, crsCa),
			xmin - 2 * res, ymin - 2 * res, res, res);
		Raster<float> dem(alignDem);
		const float groundFeet = static_cast<float>(100.0 / 0.3048);
		for (cell_t c = 0; c < dem.ncell(); ++c) {
			dem[c].has_value() = true;
			dem[c].value() = groundFeet;
		}
		auto demTif = tmp.dir / "dem_ca_ft.tif";
		dem.writeRaster(demTif.string());

		CoordRef outCrs("EPSG:5070");
		outCrs.setZUnits(linearUnitPresets::meter);

		SingleDemGetter demGetter(demTif, linearUnitPresets::internationalFoot);
		VendorRaster<SingleDemGetter> algo(&demGetter);
		algo.setMinMax(0.0, 100.0);
		algo.setZScale(1.0);
		algo.setTargetZUnits(linearUnitPresets::meter);

		auto src = std::make_unique<RasterPointSource>(dsmTif.string());
		auto applier = algo.getApplier(std::move(src), outCrs);

		std::vector<double> heights;
		while (applier->pointsRemaining() > 0) {
			auto view = applier->getPoints(100);
			for (const LasPoint& p : view) {
				heights.push_back(p.z);
			}
		}

		ASSERT_EQ(heights.size(), 25u);
		for (double h : heights) {
			EXPECT_NEAR(h, 10.0, 1e-2);
		}
	}

	// ISSUE-018 regression test: concurrent transformRaster() calls across worker threads
	// (EPSG:2927 US survey feet -> EPSG:5070 meters) must not race on a shared PROJ PJ*.
	TEST(RasterPointSourceTest, transformRasterConcurrentAcrossThreads) {
		CoordRef crsWa("EPSG:2927");
		CoordRef crsOut("EPSG:5070");
		Alignment align(Extent(1200000.0, 1201500.0, 200000.0, 201500.0, crsWa),
			1200000.0, 200000.0, 15.0, 15.0);
		Raster<coord_t> r(align);
		for (cell_t c = 0; c < r.ncell(); ++c) {
			r[c].has_value() = true;
			r[c].value() = 500.0;
		}

		const int nThreads = 8;
		std::vector<size_t> validCounts(nThreads, 0);
		std::vector<std::thread> workers;
		workers.reserve(nThreads);
		for (int t = 0; t < nThreads; ++t) {
			workers.emplace_back([&, t]() {
				Raster<coord_t> reproj = transformRaster(r, crsOut, ExtractMethod::bilinear);
				size_t cnt = 0;
				for (cell_t c = 0; c < reproj.ncell(); ++c) {
					if (reproj[c].has_value()) {
						++cnt;
					}
				}
				validCounts[t] = cnt;
			});
		}
		for (auto& w : workers) {
			w.join();
		}

		ASSERT_GT(validCounts[0], 0u);
		for (int t = 1; t < nThreads; ++t) {
			EXPECT_EQ(validCounts[t], validCounts[0]);
		}
	}

	// ISSUE-019 regression test: AlreadyNormalizedApplier::getDem() on cross-CRS
	// raster input (EPSG:32610 -> EPSG:5070) must match outCrs so cropRaster does not throw.
	TEST(RasterPointSourceTest, alreadyNormalizedCrossCrsGetDemMatchesOutCrs) {
		TempTestDir tmp("issue019");
		std::vector<std::optional<float>> vals = { 5.0f, 10.0f, 15.0f, 20.0f };
		auto tif = writeTestRaster(tmp.dir / "chm_utm10.tif", 500000.0, 5000000.0, 2, 2, 1.0, vals);

		CoordRef outCrs("EPSG:5070");
		auto src = std::make_unique<RasterPointSource>(tif.string());
		Extent projectedExtent = QuadExtent(src->extent(), outCrs).outerExtent();

		AlreadyNormalized algo;
		algo.setMinMax(-100.0, 200.0);
		auto applier = algo.getApplier(std::move(src), outCrs);

		std::shared_ptr<Raster<coord_t>> dem = applier->getDem();
		ASSERT_NE(dem, nullptr);
		EXPECT_NO_THROW({
			Raster<coord_t> cropped = cropRaster(*dem, projectedExtent, SnapType::near);
			EXPECT_GT(cropped.ncell(), 0);
		});
	}

	// ISSUE-017 WA/OR regression test: 2D projected input CRS (EPSG:2927, US survey feet)
	// against a pre-warped EPSG:5070 meter DEM must convert p.z ONCE from US survey feet
	// to meters (not skipped, and not double-scaled by _zScale).
	TEST(RasterPointSourceTest, vendorRasterWa2927UsFeetAgainst5070MeterDtm) {
		TempTestDir tmp("issue017_wa");
		CoordRef crsWa("EPSG:2927");
		CoordRef crsOut("EPSG:5070");
		crsOut.setZUnits(linearUnitPresets::meter);

		const double resFt = 10.0;
		const double xminFt = 1200000.0;
		const double yminFt = 200000.0;
		// Ground = 500.0 m, Canopy height = 10.0 m -> total 510.0 m in US survey feet.
		const float elevUsFt = static_cast<float>(510.0 * 3937.0 / 1200.0);

		Alignment alignDsm(Extent(xminFt, xminFt + 5 * resFt, yminFt, yminFt + 5 * resFt, crsWa),
			xminFt, yminFt, resFt, resFt);
		Raster<float> dsm(alignDsm);
		for (cell_t c = 0; c < dsm.ncell(); ++c) {
			dsm[c].has_value() = true;
			dsm[c].value() = elevUsFt;
		}
		auto dsmTif = tmp.dir / "dsm_wa_usft.tif";
		dsm.writeRaster(dsmTif.string());

		// Pre-warped EPSG:5070 DEM covering the projected DSM footprint at 500.0 m.
		Extent projExt = QuadExtent(alignDsm, crsOut).outerExtent();
		const double demRes = 5.0;
		const double demXmin = projExt.xmin() - 50.0;
		const double demYmin = projExt.ymin() - 50.0;
		const double demXmax = projExt.xmax() + 50.0;
		const double demYmax = projExt.ymax() + 50.0;
		Alignment alignDem(Extent(demXmin, demXmax, demYmin, demYmax, crsOut),
			demXmin, demYmin, demRes, demRes);
		Raster<float> dem(alignDem);
		for (cell_t c = 0; c < dem.ncell(); ++c) {
			dem[c].has_value() = true;
			dem[c].value() = 500.0f;
		}
		auto demTif = tmp.dir / "dem_5070_m.tif";
		dem.writeRaster(demTif.string());

		SingleDemGetter demGetter(demTif, linearUnitPresets::meter);
		VendorRaster<SingleDemGetter> algo(&demGetter);
		algo.setMinMax(0.0, 200.0);
		algo.setZScale(static_cast<coord_t>(1200.0 / 3937.0));
		algo.setTargetZUnits(linearUnitPresets::meter);

		auto src = std::make_unique<RasterPointSource>(dsmTif.string());
		auto applier = algo.getApplier(std::move(src), crsOut);

		std::vector<double> heights;
		while (applier->pointsRemaining() > 0) {
			auto view = applier->getPoints(100);
			for (const LasPoint& p : view) {
				heights.push_back(p.z);
			}
		}

		ASSERT_EQ(heights.size(), 25u);
		for (double h : heights) {
			EXPECT_NEAR(h, 10.0, 1e-2);
		}
	}

}

