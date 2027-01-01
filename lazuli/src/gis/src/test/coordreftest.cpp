#include"test_pch.hpp"
#include"..\CoordRef.hpp"
#include"..\Alignment.hpp"
#include"..\LasExtent.hpp"
#include<filesystem>
#include<cstdlib>

namespace lazuli {
	TEST(CoordRefTest, constructor) {
		std::string testfilefolder = std::string(LAZULIGISTESTFILES);
		std::vector<std::string> sources = {
		""
		, "EPSG:2927"
		, "2927"
		, "+proj=utm +zone=11 +datum=NAD83 +units=m +no_defs +type=crs" //EPSG 26911
		, "+proj=utm +zone=11 +datum=NAD83 +units=m +no_defs" // EPSG 26911
		, testfilefolder + "testlaz10.laz" // EPSG 2927+Unknown
		, testfilefolder + "testlaz14.laz" // EPSG 6340+5703
		, testfilefolder + "testraster.img" // EPSG 26911
		, testfilefolder + "testvect.shp" // EPSG 6340
		, testfilefolder + "testvect.prj" // EPSG 6340
		};

		std::vector<std::string> expected = {
		"Unknown"
		, "2927"
		, "2927"
		, "26911"
		, "26911"
		, "32149+Unknown"
		, "6340+5703"
		, "26911"
		, "6340"
		, "6340"
		};

		for (int i = 0; i < sources.size(); ++i) {
			CoordRef crs{ sources[i] };
			EXPECT_EQ(crs.getEPSG(), expected[i]);
		}
	}

	TEST(CoordRefTest, xyUnits) {
		std::vector<CoordRef> source = {
			""
			, "2927"
			, "6340"
			, "2927+5703"
			, "4269"
		};
		std::vector<std::optional<LinearUnit>> expected = {
			linearUnitPresets::unknownLinear,
			linearUnitPresets::usSurveyFoot,
			linearUnitPresets::meter,
			linearUnitPresets::usSurveyFoot,
			std::optional<LinearUnit>()
		};

		for (int i = 0; i < source.size(); ++i) {
			CoordRef crs{ source[i] };
			std::optional<LinearUnit> xy = crs.getXYLinearUnits();
			EXPECT_EQ(expected[i].has_value(), xy.has_value());
			if (expected[i].has_value() && xy.has_value()) {
				EXPECT_TRUE(expected[i].value().isConsistent(xy.value()));
			}
		}
	}

	TEST(CoordRefTest, horizConsistent) {
		CoordRef against{ "6340+5703" };
		std::vector<CoordRef> source = {
			""
			, "6340"
			, "2927+5703"
			, "4269"
			, "6340+5702"
		};
		std::vector<bool> expected = {
			true
			, true
			, false
			, false
			, true
		};

		for (int i = 0; i < source.size(); ++i) {
			EXPECT_TRUE(against.isConsistentHoriz(source[i]) == expected[i]) << "Failed on test " + std::to_string(i);
			EXPECT_TRUE(source[i].isConsistentHoriz(against) == expected[i]) << "Failed on test " + std::to_string(i);
		}
	}

	TEST(CoordRefTest, isProjected) {
		CoordRef crs = "2927";
		EXPECT_TRUE(crs.isProjected());

		crs = "2927+5703";
		EXPECT_TRUE(crs.isProjected());

		crs = "4326";
		EXPECT_FALSE(crs.isProjected());

		crs = "4326+5703";
		EXPECT_FALSE(crs.isProjected());
	}

	// ISSUE-009: NAIP3D LAZ headers carry a WKT1 compound CRS whose horizontal part
	// is EPSG:3310 written with a slightly different ellipsoid inverse flattening
	// (298.257222096) and central meridian (-119.99999999999999), and whose vertical
	// datum is named after a geoid file. The horizontal part must be treated as the
	// same CRS as EPSG:3310, so a DTM in EPSG:3310 is not reprojected.
	static const char* naip3dCompoundWkt =
		"COMPD_CS[\"Projected\", PROJCS[\"NAD83 / California Albers (3310)\", GEOGCS [ \"NAD83\", "
		"DATUM [ \"NAD83\", SPHEROID [\"GRS 1980\", 6378137.000, 298.257222096 ] ], PRIMEM [ \"Greenwich\", 0.000000 ] , "
		"UNIT[ \"degree\",0.0174532925199433 ] ], PROJECTION[\"Albers_Conic_Equal_Area\"], "
		"PARAMETER[\"Latitude_Of_Center\",0.00000000000000], PARAMETER[\"Longitude_Of_Center\",-119.99999999999999], "
		"PARAMETER[\"Standard_Parallel_1\",34.00000000000000], PARAMETER[\"Standard_Parallel_2\",40.50000000000000], "
		"PARAMETER[\"False_Easting\",0.00000000000000], PARAMETER[\"False_Northing\",-4000000.00000000000000], "
		"UNIT [\"metres\", 1.000000000000] ], VERT_CS[\"NAVD88 (Geoid12A) Conterminous United States\", "
		"VERT_DATUM[\"navd88_geo12a_conus.bin\", 1 ], UNIT [\"metres\", 1.000000000000] ]]";

	TEST(CoordRefTest, compoundWktMatchesEpsgHorizontally) {
		CoordRef lasCrs{ naip3dCompoundWkt };
		CoordRef demCrs{ "EPSG:3310" };

		// 1. the LAS CRS is read as compound, with metre heights
		EXPECT_TRUE(lasCrs.hasVertDatum());
		EXPECT_TRUE(lasCrs.getZUnits().isConsistent(linearUnitPresets::meter));

		// 2. the horizontal part matches EPSG:3310 in both directions
		EXPECT_TRUE(lasCrs.isConsistentHoriz(demCrs));
		EXPECT_TRUE(demCrs.isConsistentHoriz(lasCrs));

		// 3. the same holds after the output-CRS steps a run applies
		CoordRef cleaned = lasCrs.getCleanEPSG();
		EXPECT_TRUE(cleaned.isConsistentHoriz(demCrs));
		CoordRef altered = lasCrs.withAlteredLinearUnits(linearUnitPresets::meter);
		EXPECT_TRUE(altered.isConsistentHoriz(demCrs));

		std::cout << "[ISSUE-009] las EPSG=" << lasCrs.getEPSG()
			<< " cleaned EPSG=" << cleaned.getEPSG() << "\n";
	}

	// A genuinely different projection must still be reported as different.
	TEST(CoordRefTest, compoundWktDiffersFromOtherProjection) {
		CoordRef lasCrs{ naip3dCompoundWkt };
		EXPECT_FALSE(lasCrs.isConsistentHoriz(CoordRef("EPSG:26910")));
		EXPECT_FALSE(lasCrs.isConsistentHoriz(CoordRef("EPSG:6414")));

		// same projection in US survey feet is a different CRS
		CoordRef feetCrs = CoordRef("EPSG:3310").withAlteredLinearUnits(linearUnitPresets::usSurveyFoot);
		EXPECT_FALSE(lasCrs.isConsistentHoriz(feetCrs));
	}

	// The comparison cache must not return a result for a CRS object that has
	// been freed and replaced by another at the same address (ISSUE-009).
	TEST(CoordRefTest, horizConsistentCacheSurvivesFreedObjects) {
		CoordRef albers{ "EPSG:3310" };
		for (int i = 0; i < 50; ++i) {
			EXPECT_TRUE(albers.isConsistentHoriz(CoordRef("EPSG:3310")));
			EXPECT_FALSE(albers.isConsistentHoriz(CoordRef("EPSG:26910")));
		}
	}

	// ISSUE-009, end to end: the CRS read from a real LAS tile and the CRS read
	// from a DTM GeoTIFF must match horizontally, including after the
	// output-unit step a run applies. Skipped unless LAZULI_TEST_LAS_TILE and LAZULI_TEST_DEM_TILE name existing files.
	TEST(CoordRefTest, lasTileMatchesDtm) {
		// the files come from the environment so the test does not depend on a local folder
		const char* lasEnv = std::getenv("LAZULI_TEST_LAS_TILE");
		const char* demEnv = std::getenv("LAZULI_TEST_DEM_TILE");
		if (lasEnv == nullptr || demEnv == nullptr) {
			GTEST_SKIP() << "LAZULI_TEST_LAS_TILE and LAZULI_TEST_DEM_TILE are not set";
		}
		std::string lasPath = lasEnv;
		std::string demPath = demEnv;
		if (!std::filesystem::exists(lasPath) || !std::filesystem::exists(demPath)) {
			GTEST_SKIP() << "test files not present";
		}

		// 1. read both CRSs from the files
		LasExtent lasExtent{ lasPath };
		Alignment demAlign{ demPath };
		CoordRef lasCrs = lasExtent.crs();
		CoordRef demCrs = demAlign.crs();
		CoordRef outCrs = lasCrs.withAlteredLinearUnits(linearUnitPresets::meter);

		std::cout << "[ISSUE-009] tile EPSG=" << lasCrs.getEPSG() << " dem EPSG=" << demCrs.getEPSG()
			<< " out EPSG=" << outCrs.getEPSG() << "\n";
		// 2. the DEM matches both the file CRS and the output CRS
		EXPECT_TRUE(demCrs.isConsistentHoriz(lasCrs));
		EXPECT_TRUE(demCrs.isConsistentHoriz(outCrs));
		EXPECT_TRUE(outCrs.isConsistentHoriz(demCrs));
	}
}
