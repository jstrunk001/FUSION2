#include"test_pch.hpp"
#include"..\CoordTransform.hpp"

namespace lazuli {

	class CoordTransformTest : public ::testing::Test {
	public:
		struct xyz {
			coord_t x, y, z;
		};
		inline static CoordRef empty, stateplane, utm;
		std::vector<xyz> v;

		static void SetUpTestSuite() {
			empty = CoordRef{ "" };
			stateplane = CoordRef{ "2927", linearUnitPresets::usSurveyFoot };
			utm = CoordRef{ "32611", linearUnitPresets::meter };
		}

		void SetUp() override {
			v = { {0,0,0},
				{1000,1000,1000},
				{5000,5000,5000} };
		}
	};

	void closeXYZ(const std::vector<CoordTransformTest::xyz>& actual, const std::vector<CoordTransformTest::xyz>& expected) {
		for (int i = 0; i < actual.size(); ++i) {
			EXPECT_NEAR(actual[i].x, expected[i].x, 1);
			EXPECT_NEAR(actual[i].y, expected[i].y, 1);
			EXPECT_NEAR(actual[i].z, expected[i].z, 1);
		}
	}

	TEST_F(CoordTransformTest, noOp) {
		std::vector<const CoordTransform*> noops = {
            &CoordTransformFactory::getTransform(empty, empty),
			&CoordTransformFactory::getTransform(empty, stateplane),
			&CoordTransformFactory::getTransform(utm, empty),
			&CoordTransformFactory::getTransform(utm, utm)
		};
		std::vector<xyz> exp = { {0,0,0},
				{1000,1000,1000},
				{5000,5000,5000} };
		for (int i = 0; i < noops.size(); ++i) {
			noops[i]->transformXY(v);
			closeXYZ(v, exp);
			noops[i]->transformXYZ(v);
			closeXYZ(v, exp);
		}
	}

	TEST_F(CoordTransformTest, xyOnly) {
        const CoordTransform& tr = CoordTransformFactory::getTransform(stateplane, utm);
		tr.transformXY(v, 1);
		std::vector<xyz> exp = {
			{0,0,0},
			{-275004,5047656,1000},
			{-273726,5048831,5000}
		};
		closeXYZ(v, exp);
	}

	TEST_F(CoordTransformTest, xyzTr) {
        const CoordTransform& tr = CoordTransformFactory::getTransform(stateplane, utm);
		tr.transformXYZ(v, 1);
		std::vector<xyz> exp = {
			{0,0,0},
			{-275004,5047656,304},
			{-273726,5048831,1524}
		};
		closeXYZ(v, exp);
	}
		
}