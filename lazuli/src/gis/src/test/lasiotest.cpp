#include"test_pch.hpp"
#include"..\LasIO.hpp"

#include<cstdint>
#include<filesystem>
#include<fstream>


//if you used the conda install of lazperf, this test will only succeed in release mode

//insufficiently tested:
//synthetic
//keypoint
//withheld
//edge of flightline
//extra bytes
namespace lazuli {
	TEST(LasIOTest, laz10) {
		std::string testfilefolder = std::string(LAZULIGISTESTFILES);
		LasIO laz{ testfilefolder + "testlaz10.laz" };

		auto& h = laz.header;
		
		EXPECT_EQ(h.VersionMinor, 0);
		EXPECT_EQ(h.PointLength, 28);

		EXPECT_NEAR(h.ScaleFactor.x, 0.01,LAZULI_EPSILON);
		EXPECT_NEAR(h.ScaleFactor.y, 0.01, LAZULI_EPSILON);
		EXPECT_NEAR(h.ScaleFactor.z, 0.01, LAZULI_EPSILON);

		EXPECT_EQ(h.Offset.x, 2200000);
		EXPECT_EQ(h.Offset.y, 1100000);
		EXPECT_EQ(h.Offset.z, 0);

		EXPECT_NEAR(h.xmin, 2212594, 1);
		EXPECT_NEAR(h.xmax, 2212967, 1);
		EXPECT_NEAR(h.ymin, 1190539, 1);
		EXPECT_NEAR(h.ymax, 1190995, 1);
		EXPECT_NEAR(h.zmin, 1282, 1);
		EXPECT_NEAR(h.zmax, 1287, 1);

		EXPECT_EQ(h.NumberOfPoints(), 2139);
		EXPECT_FALSE(h.isWKT());
		EXPECT_EQ(h.PointFormat(), 1);
		EXPECT_TRUE(h.isCompressed());

		std::vector<coord_t> xExpected = { 2212751,2212753,2212752 };
		std::vector<coord_t> yExpected = { 1190985,1190947,1190931 };
		std::vector<coord_t> zExpected = { 1286,1286,1286 };
		std::vector<uint16_t> intExpected = { 56,53,33 };
		std::vector<uint8_t> retNumExpected = { 1,1,1 };
		std::vector<uint8_t> numRetsExpected = { 1,1,1 };
		std::vector<bool> scanDirectionFlagExpected = { 0,1,0 };
		std::vector<bool> edgeOfFlightlineExpected = { false,false,false };
		std::vector<double> scanAngleExpected = { 2,3,3 };
		std::vector<uint8_t> classificationExpected = { 2,2,2 };
		std::vector<bool> syntheticExpected = { false,false,false };
		std::vector<bool> keypointExpected = { false,false,false };
		std::vector<bool> withheldExpected = { false,false,false };

		std::array<char, 256> buffer;
		for (int i = 0; i < 3; ++i) {
			laz.readPoint(buffer.data());
			LasPoint10* point = (LasPoint10*)(buffer.data());

			EXPECT_NEAR(point->x * h.ScaleFactor.x + h.Offset.x, xExpected[i], 1);
			EXPECT_NEAR(point->y * h.ScaleFactor.y + h.Offset.y, yExpected[i], 1);
			EXPECT_NEAR(point->z * h.ScaleFactor.z + h.Offset.z, zExpected[i], 1);

			EXPECT_EQ(point->intensity, intExpected[i]);
			EXPECT_EQ(point->returnNumber(), retNumExpected[i]);
			EXPECT_EQ(point->numberOfReturns(), numRetsExpected[i]);
			EXPECT_EQ(point->scanDirectionFlag(), scanDirectionFlagExpected[i]);
			EXPECT_EQ(point->edgeOfFlightline(), edgeOfFlightlineExpected[i]);
			EXPECT_EQ(point->scanAngle(), scanAngleExpected[i]); //exact equality is fine for point10, point14 will want approx equality
			EXPECT_EQ(point->classification(), classificationExpected[i]);
			EXPECT_EQ(point->synthetic(), syntheticExpected[i]);
			EXPECT_EQ(point->keypoint(), keypointExpected[i]);
			EXPECT_EQ(point->withheld(), withheldExpected[i]);

		}
	}

	TEST(LasIOTest, laz14) {
		std::string testfilefolder = std::string(LAZULIGISTESTFILES);
		LasIO laz{ testfilefolder + "testlaz14.laz" };

		auto& h = laz.header;

		EXPECT_EQ(h.VersionMinor, 4);
		EXPECT_EQ(h.PointLength, 30);

		EXPECT_NEAR(h.ScaleFactor.x, 0.01, LAZULI_EPSILON);
		EXPECT_NEAR(h.ScaleFactor.y, 0.01, LAZULI_EPSILON);
		EXPECT_NEAR(h.ScaleFactor.z, 0.01, LAZULI_EPSILON);

		EXPECT_EQ(h.Offset.x, 0);
		EXPECT_EQ(h.Offset.y, 0);
		EXPECT_EQ(h.Offset.z, 0);

		EXPECT_NEAR(h.xmin, 299000, 1);
		EXPECT_NEAR(h.xmax, 299001, 1);
		EXPECT_NEAR(h.ymin, 4202000, 1);
		EXPECT_NEAR(h.ymax, 4202006, 1);
		EXPECT_NEAR(h.zmin, 3312, 1);
		EXPECT_NEAR(h.zmax, 3314, 1);

		EXPECT_EQ(h.NumberOfPoints(), 93);
		EXPECT_TRUE(h.isWKT());
		EXPECT_EQ(h.PointFormat(), 6);
		EXPECT_TRUE(h.isCompressed());

		std::vector<coord_t> xExpected = { 299000,299000,299000 };
		std::vector<coord_t> yExpected = { 4202005,4202005,4202005 };
		std::vector<coord_t> zExpected = { 3312,3313,3312 };
		std::vector<uint16_t> intExpected = { 16485,10586,30045 };
		std::vector<uint8_t> retNumExpected = { 2,1,2 };
		std::vector<uint8_t> numRetsExpected = { 2,2,2 };
		std::vector<bool> scanDirectionFlagExpected = { 1,1,1 };
		std::vector<bool> edgeOfFlightlineExpected = { false,false,false };
		std::vector<double> scanAngleExpected = { 25,25,25 };
		std::vector<uint8_t> classificationExpected = { 2,3,2 };
		std::vector<bool> syntheticExpected = { false,false,false };
		std::vector<bool> keypointExpected = { false,false,false };
		std::vector<bool> withheldExpected = { false,false,false };

		std::array<char, 256> buffer;

		for (int i = 0; i < 12; ++i) { //there's more variety in points 12-14 than in 0-2
			laz.readPoint(buffer.data());
		}

		for (int i = 0; i < 3; ++i) {
			laz.readPoint(buffer.data());
			LasPoint14* point = (LasPoint14*)(buffer.data());

			EXPECT_NEAR(point->x * h.ScaleFactor.x + h.Offset.x, xExpected[i], 1);
			EXPECT_NEAR(point->y * h.ScaleFactor.y + h.Offset.y, yExpected[i], 1);
			EXPECT_NEAR(point->z * h.ScaleFactor.z + h.Offset.z, zExpected[i], 1);

			EXPECT_EQ(point->intensity, intExpected[i]);
			EXPECT_EQ(point->returnNumber(), retNumExpected[i]);
			EXPECT_EQ(point->numberOfReturns(), numRetsExpected[i]);
			EXPECT_EQ(point->scanDirectionFlag(), scanDirectionFlagExpected[i]);
			EXPECT_EQ(point->edgeOfFlightline(), edgeOfFlightlineExpected[i]);
			EXPECT_NEAR(point->scanAngle(), scanAngleExpected[i],1);
			EXPECT_EQ(point->classification(), classificationExpected[i]);
			EXPECT_EQ(point->synthetic(), syntheticExpected[i]);
			EXPECT_EQ(point->keypoint(), keypointExpected[i]);
			EXPECT_EQ(point->withheld(), withheldExpected[i]);

		}
	}

	//Regression test for the LASzip "-1" chunk-table-offset sentinel. Files written to a
	//non-seekable stream store -1 in place of the chunk-table offset (the real table is
	//appended at the end and the front pointer is never backfilled). LASzip/CloudCompare read
	//these fine, but the old _initChunks() seeked to -1, read garbage, and threw "Unsupported
	//laz chunk type" — which silently dropped every such tile from a run. We reproduce the
	//sentinel by patching a copy of testlaz14.laz (overwriting the 8-byte chunk-table offset at
	//OffsetToPointData with 0xFF..FF) and confirm the file still opens and decodes identically.
	TEST(LasIOTest, laz14NegativeOneChunkTableOffset) {
		std::string testfilefolder = std::string(LAZULIGISTESTFILES);
		std::filesystem::path original = std::filesystem::path(testfilefolder) / "testlaz14.laz";

		std::filesystem::path patched =
			std::filesystem::temp_directory_path() / "lazuli_testlaz14_neg1.laz";
		std::filesystem::copy_file(original, patched,
			std::filesystem::copy_options::overwrite_existing);

		//OffsetToPointData is a uint32 at byte 96 of the LAS header; the 8 bytes there are the
		//chunk-table offset. Overwrite them with -1 to emulate the streamed-write sentinel.
		uint32_t offsetToPointData = 0;
		{
			std::fstream fs(patched, std::ios::in | std::ios::out | std::ios::binary);
			fs.seekg(96, std::ios::beg);
			fs.read(reinterpret_cast<char*>(&offsetToPointData), sizeof(offsetToPointData));
			int64_t sentinel = -1;
			fs.seekp(offsetToPointData, std::ios::beg);
			fs.write(reinterpret_cast<const char*>(&sentinel), sizeof(sentinel));
		}

		LasIO laz{ patched.string() }; //must not throw "Unsupported laz chunk type"
		auto& h = laz.header;
		EXPECT_EQ(h.NumberOfPoints(), 93);
		EXPECT_EQ(h.PointFormat(), 6);
		EXPECT_TRUE(h.isCompressed());

		//Same expectations as the laz14 test: skip the first 12 points, check points 12-14.
		std::vector<coord_t> xExpected = { 299000,299000,299000 };
		std::vector<coord_t> yExpected = { 4202005,4202005,4202005 };
		std::vector<coord_t> zExpected = { 3312,3313,3312 };
		std::vector<uint16_t> intExpected = { 16485,10586,30045 };
		std::vector<uint8_t> classificationExpected = { 2,3,2 };

		std::array<char, 256> buffer;
		for (int i = 0; i < 12; ++i) {
			laz.readPoint(buffer.data());
		}
		for (int i = 0; i < 3; ++i) {
			laz.readPoint(buffer.data());
			LasPoint14* point = (LasPoint14*)(buffer.data());

			EXPECT_NEAR(point->x * h.ScaleFactor.x + h.Offset.x, xExpected[i], 1);
			EXPECT_NEAR(point->y * h.ScaleFactor.y + h.Offset.y, yExpected[i], 1);
			EXPECT_NEAR(point->z * h.ScaleFactor.z + h.Offset.z, zExpected[i], 1);
			EXPECT_EQ(point->intensity, intExpected[i]);
			EXPECT_EQ(point->classification(), classificationExpected[i]);
		}

		std::error_code ec;
		std::filesystem::remove(patched, ec);
	}

	//Regression test for the second failure mode behind "Unsupported laz chunk type": a file that
	//declares NumberOfEVLRs > 0 with a StartOfEVLRs pointing past EOF (a stale/garbage header field,
	//seen on the ID_2020 "2016" QL tiles). The constructor seeks to that bogus offset to read EVLRs,
	//which trips the ifstream into a fail state; seekg() does not clear failbit, so the subsequent
	//chunk-table read in _initChunks() returned garbage (0 instead of the real -1 sentinel) and the
	//file was wrongly rejected. We reproduce by patching testlaz14.laz with both a -1 chunk-table
	//offset and a bogus EVLR pointer, and confirm it still opens and decodes.
	TEST(LasIOTest, laz14BogusEvlrOffsetPastEof) {
		std::string testfilefolder = std::string(LAZULIGISTESTFILES);
		std::filesystem::path original = std::filesystem::path(testfilefolder) / "testlaz14.laz";

		std::filesystem::path patched =
			std::filesystem::temp_directory_path() / "lazuli_testlaz14_bogus_evlr.laz";
		std::filesystem::copy_file(original, patched,
			std::filesystem::copy_options::overwrite_existing);

		uint32_t offsetToPointData = 0;
		{
			std::fstream fs(patched, std::ios::in | std::ios::out | std::ios::binary);
			//Header (LAS 1.4): StartOfEVLRs is a uint64 at byte 235, NumberOfEVLRs a uint32 at 243.
			uint64_t bogusStart = 0x7FFFFFFFull; //~2 GB, far past this tiny test file's EOF
			uint32_t oneEvlr = 1;
			fs.seekp(235, std::ios::beg);
			fs.write(reinterpret_cast<const char*>(&bogusStart), sizeof(bogusStart));
			fs.seekp(243, std::ios::beg);
			fs.write(reinterpret_cast<const char*>(&oneEvlr), sizeof(oneEvlr));

			//Also set the chunk-table offset to the -1 sentinel, as the real tiles have.
			fs.seekg(96, std::ios::beg);
			fs.read(reinterpret_cast<char*>(&offsetToPointData), sizeof(offsetToPointData));
			int64_t sentinel = -1;
			fs.seekp(offsetToPointData, std::ios::beg);
			fs.write(reinterpret_cast<const char*>(&sentinel), sizeof(sentinel));
		}

		LasIO laz{ patched.string() }; //must not throw despite the bogus EVLR offset
		auto& h = laz.header;
		EXPECT_EQ(h.NumberOfPoints(), 93);
		EXPECT_EQ(h.PointFormat(), 6);

		std::array<char, 256> buffer;
		for (int i = 0; i < 12; ++i) {
			laz.readPoint(buffer.data());
		}
		std::vector<coord_t> xExpected = { 299000,299000,299000 };
		std::vector<uint16_t> intExpected = { 16485,10586,30045 };
		for (int i = 0; i < 3; ++i) {
			laz.readPoint(buffer.data());
			LasPoint14* point = (LasPoint14*)(buffer.data());
			EXPECT_NEAR(point->x * h.ScaleFactor.x + h.Offset.x, xExpected[i], 1);
			EXPECT_EQ(point->intensity, intExpected[i]);
		}

		std::error_code ec;
		std::filesystem::remove(patched, ec);
	}
}