#include"test_pch.hpp"
#include"..\CoordRef.hpp"
#include"..\projwrappers.hpp"
#include<chrono>
#include<cstdio>
#include<cstdlib>
#include<fstream>
#include<map>
#include<regex>
#include<sstream>

// ISSUE-009 sweep: runs CoordRef::isConsistentHoriz() over every non-deprecated
// EPSG projected and geographic 2D CRS in PROJ's database and checks three kinds
// of pair:
//   1. the same CRS written another way (ESRI WKT, GDAL WKT, PROJ string, and a
//      GDAL WKT with the inverse flattening rounded as NAIP3D LAS files do it);
//      these must match
//   2. the same projection on a different datum (UTM zone 10 on NAD27, NAD83,
//      NAD83(2011), WGS 84, ...); these must not match, both as database CRSs
//      and when one side is re-read from ESRI WKT, which often has no datum code
//   3. a CRS against the same CRS in US feet, and against the next EPSG code;
//      these must not match unless the two codes define the same CRS
// For every pair the old, strict comparison (PROJ's equivalence test alone) is
// recorded next to the new result, so every change of behavior can be listed.
//
// The full sweep takes minutes, so it is disabled in the normal run:
//   LazuliGis_test.exe --gtest_also_run_disabled_tests --gtest_filter=CoordRefSweep.*
// Environment variables: LAZULI_CRS_SWEEP_STRIDE (test every Nth CRS, default 1)
// and LAZULI_CRS_SWEEP_CSV (path of a CSV with one row per pair).
// CoordRefSweep.sampled runs every 100th CRS as part of the normal suite.

namespace lazuli {
	namespace {

		// the value of an environment variable, or "" when it is not set
		std::string environmentValue(const char* name)
		{
#ifdef _MSC_VER
			char* buffer = nullptr;
			size_t length = 0;
			std::string value;
			if (_dupenv_s(&buffer, &length, name) == 0 && buffer) {
				value = buffer;
			}
			std::free(buffer);
			return value;
#else
			const char* buffer = std::getenv(name);
			return buffer ? std::string(buffer) : std::string();
#endif
		}

		// one database CRS
		struct SweepCrs {
			std::string code;
			std::string name;
			std::string datumCode;
			std::string projKey; // PROJ string without datum or ellipsoid terms
			SharedPJ pj;
		};

		// one compared pair and its results
		struct SweepRow {
			std::string kind;
			std::string codeA;
			std::string codeB;
			std::string nameA;
			std::string nameB;
			bool expected = false;
			bool oldResult = false;
			bool newResult = false;
			bool hasError = false;
			double ms = 0;
		};

		// datum authority code of a CRS's geodetic CRS, or "" when it has none
		std::string datumCodeOf(const SharedPJ& crs)
		{
			PJ_CONTEXT* ctx = ProjContextByThread::get();
			SharedPJ geodetic = makeSharedPJ(proj_crs_get_geodetic_crs(ctx, crs.get()));
			if (!geodetic) {
				return "";
			}
			SharedPJ datum = makeSharedPJ(proj_crs_get_datum_forced(ctx, geodetic.get()));
			if (!datum) {
				return "";
			}
			const char* code = proj_get_id_code(datum.get(), 0);
			return code ? std::string(code) : std::string();
		}

		// the PROJ string with the datum, ellipsoid, and datum-shift terms removed,
		// so CRSs that differ only by datum share one key
		std::string projKeyOf(const SharedPJ& crs)
		{
			PJ_CONTEXT* ctx = ProjContextByThread::get();
			const char* projString = proj_as_proj_string(ctx, crs.get(), PJ_PROJ_5, nullptr);
			if (!projString) {
				return "";
			}
			std::istringstream tokens{ std::string(projString) };
			std::string token;
			std::string key;
			const std::vector<std::string> droppedPrefixes = {
				"+datum=", "+ellps=", "+towgs84=", "+nadgrids=", "+a=", "+b=", "+rf=", "+R=", "+no_defs", "+type="
			};
			while (tokens >> token) {
				bool isDropped = false;
				for (const std::string& prefix : droppedPrefixes) {
					if (token.rfind(prefix, 0) == 0) {
						isDropped = true;
					}
				}
				if (!isDropped) {
					key += token + " ";
				}
			}
			return key;
		}

		// the CRS exported in one text form, or "" when PROJ cannot write it
		std::string exportAs(const SharedPJ& crs, const std::string& form)
		{
			PJ_CONTEXT* ctx = ProjContextByThread::get();
			const char* text = nullptr;
			if (form == "esri") {
				text = proj_as_wkt(ctx, crs.get(), PJ_WKT1_ESRI, nullptr);
			}
			else if (form == "gdal") {
				text = proj_as_wkt(ctx, crs.get(), PJ_WKT1_GDAL, nullptr);
			}
			else if (form == "proj") {
				text = proj_as_proj_string(ctx, crs.get(), PJ_PROJ_5, nullptr);
			}
			return text ? std::string(text) : std::string();
		}

		// a GDAL WKT with its inverse flattening lowered by 5e-9, the rounding seen
		// in NAIP3D LAS headers (298.257222096 for 298.257222101); a sphere
		// (inverse flattening 0) is left as it is
		std::string roundInverseFlattening(const std::string& wkt)
		{
			std::regex spheroidPattern{ R"re(SPHEROID\["([^"]*)",([0-9.eE+-]+),([0-9.eE+-]+))re" };
			std::smatch match;
			if (!std::regex_search(wkt, match, spheroidPattern)) {
				return "";
			}
			double inverseFlattening = std::stod(match[3].str());
			if (inverseFlattening == 0) {
				return wkt;
			}
			char rounded[64];
			std::snprintf(rounded, sizeof(rounded), "%.9f", inverseFlattening - 5e-9);
			std::string replacement = "SPHEROID[\"" + match[1].str() + "\"," + match[2].str() + "," + rounded;
			return match.prefix().str() + replacement + match.suffix().str();
		}

		// PROJ's strict equivalence test alone: the comparison before ISSUE-009
		bool strictResult(const CoordRef& a, const CoordRef& b)
		{
			return proj_is_equivalent_to_with_ctx(ProjContextByThread::get(), a.getPtr(), b.getPtr(), PJ_COMP_EQUIVALENT) != 0;
		}

		// compare one pair, timing the new test; a fresh copy of each side is made
		// so the result cache never answers
		SweepRow comparePair(const std::string& kind, const CoordRef& a, const CoordRef& b,
			const std::string& codeA, const std::string& codeB,
			const std::string& nameA, const std::string& nameB, bool expected)
		{
			SweepRow row;
			row.kind = kind;
			row.codeA = codeA;
			row.codeB = codeB;
			row.nameA = nameA;
			row.nameB = nameB;
			row.expected = expected;
			try {
				row.oldResult = strictResult(a, b);
				auto start = std::chrono::steady_clock::now();
				row.newResult = a.isConsistentHoriz(b);
				auto stop = std::chrono::steady_clock::now();
				row.ms = std::chrono::duration<double, std::milli>(stop - start).count();
			}
			catch (...) {
				row.hasError = true;
			}
			return row;
		}

		// read the database list of non-deprecated EPSG projected and geographic 2D CRSs
		std::vector<SweepCrs> loadDatabaseCrs(int stride)
		{
			PJ_CONTEXT* ctx = ProjContextByThread::get();
			PROJ_CRS_LIST_PARAMETERS* params = proj_get_crs_list_parameters_create();
			PJ_TYPE types[2] = { PJ_TYPE_PROJECTED_CRS, PJ_TYPE_GEOGRAPHIC_2D_CRS };
			params->types = types;
			params->typesCount = 2;
			params->allow_deprecated = 0;
			int count = 0;
			PROJ_CRS_INFO** infos = proj_get_crs_info_list_from_database(ctx, "EPSG", params, &count);
			proj_get_crs_list_parameters_destroy(params);

			std::vector<SweepCrs> crsList;
			for (int crs_i = 0; crs_i < count; crs_i += stride) {
				SweepCrs crs;
				crs.code = infos[crs_i]->code;
				crs.name = infos[crs_i]->name;
				crs.pj = makeSharedPJ(proj_create_from_database(ctx, "EPSG", infos[crs_i]->code, PJ_CATEGORY_CRS, 0, nullptr));
				if (!crs.pj) {
					continue;
				}
				crs.datumCode = datumCodeOf(crs.pj);
				crs.projKey = projKeyOf(crs.pj);
				crsList.push_back(crs);
			}
			proj_crs_info_list_destroy(infos);
			return crsList;
		}

		// run the three kinds of pair over the CRS list
		std::vector<SweepRow> runSweep(const std::vector<SweepCrs>& crsList, bool includeDatumGroups)
		{
			std::vector<SweepRow> rows;

			// 1. the same CRS written another way: must match
			for (const SweepCrs& crs : crsList) {
				CoordRef database{ crs.pj };
				std::string gdalWkt = exportAs(crs.pj, "gdal");
				std::vector<std::pair<std::string, std::string>> variants = {
					{ "same_esri_wkt", exportAs(crs.pj, "esri") },
					{ "same_gdal_wkt", gdalWkt },
					{ "same_proj_string", exportAs(crs.pj, "proj") },
					{ "same_rounded_rf", gdalWkt.empty() ? std::string() : roundInverseFlattening(gdalWkt) },
				};
				for (const auto& [kind, text] : variants) {
					if (text.empty()) {
						continue;
					}
					try {
						CoordRef variant{ text };
						rows.push_back(comparePair(kind, variant, database, crs.code, crs.code, crs.name, crs.name, true));
					}
					catch (...) {
						SweepRow row;
						row.kind = kind;
						row.codeA = crs.code;
						row.codeB = crs.code;
						row.nameA = crs.name;
						row.expected = true;
						row.hasError = true;
						rows.push_back(row);
					}
				}
			}

			// 2. the same projection on different datums: must not match
			if (includeDatumGroups) {
				std::map<std::string, std::vector<const SweepCrs*>> groups;
				for (const SweepCrs& crs : crsList) {
					if (!crs.projKey.empty() && !crs.datumCode.empty()) {
						groups[crs.projKey].push_back(&crs);
					}
				}
				for (const auto& [key, members] : groups) {
					// at most 8 members per group, so a group of hundreds of UTM
					// variants does not dominate the run
					size_t nMember = std::min<size_t>(members.size(), 8);
					for (size_t a_i = 0; a_i < nMember; ++a_i) {
						for (size_t b_i = a_i + 1; b_i < nMember; ++b_i) {
							const SweepCrs& a = *members[a_i];
							const SweepCrs& b = *members[b_i];
							if (a.datumCode == b.datumCode) {
								continue;
							}
							CoordRef databaseA{ a.pj };
							CoordRef databaseB{ b.pj };
							rows.push_back(comparePair("datum_database", databaseA, databaseB, a.code, b.code, a.name, b.name, false));
							std::string esriA = exportAs(a.pj, "esri");
							if (!esriA.empty()) {
								try {
									CoordRef esriCopyA{ esriA };
									rows.push_back(comparePair("datum_esri_wkt", esriCopyA, databaseB, a.code, b.code, a.name, b.name, false));
								}
								catch (...) {
								}
							}
						}
					}
				}
			}

			// 3. other units and the next EPSG code: must not match unless the two
			//    codes define the same CRS
			for (size_t crs_i = 0; crs_i < crsList.size(); ++crs_i) {
				const SweepCrs& crs = crsList[crs_i];
				CoordRef database{ crs.pj };
				bool isProjected = proj_get_type(crs.pj.get()) == PJ_TYPE_PROJECTED_CRS;
				if (isProjected) {
					try {
						CoordRef feet = database.withAlteredLinearUnits(linearUnitPresets::usSurveyFoot);
						bool isAlreadyFeet = database.getXYLinearUnits().has_value()
							&& database.getXYLinearUnits()->isConsistent(linearUnitPresets::usSurveyFoot);
						if (!feet.isEmpty() && !isAlreadyFeet) {
							rows.push_back(comparePair("units_us_foot", feet, database, crs.code, crs.code, crs.name, crs.name, false));
						}
					}
					catch (...) {
					}
				}
				if (crs_i + 1 < crsList.size()) {
					const SweepCrs& next = crsList[crs_i + 1];
					CoordRef nextDatabase{ next.pj };
					bool isSameDefinition = !crs.projKey.empty() && crs.projKey == next.projKey && crs.datumCode == next.datumCode;
					rows.push_back(comparePair("next_code", database, nextDatabase, crs.code, next.code, crs.name, next.name, isSameDefinition));
				}
			}
			return rows;
		}

		// print one summary line per kind, the slow cases, and the first wrong
		// results; write the CSV when asked
		void reportSweep(const std::vector<SweepRow>& rows, size_t nCrs)
		{
			struct KindSummary {
				int n = 0;
				int nError = 0;
				int nWrong = 0;
				int nOldWrong = 0;
				int nChanged = 0;
				double totalMs = 0;
				double maxMs = 0;
			};
			std::map<std::string, KindSummary> summaries;
			for (const SweepRow& row : rows) {
				KindSummary& summary = summaries[row.kind];
				summary.n++;
				if (row.hasError) {
					summary.nError++;
					continue;
				}
				summary.nWrong += row.newResult != row.expected;
				summary.nOldWrong += row.oldResult != row.expected;
				summary.nChanged += row.newResult != row.oldResult;
				summary.totalMs += row.ms;
				summary.maxMs = std::max(summary.maxMs, row.ms);
			}

			std::cout << "[sweep] CRSs tested: " << nCrs << "\n";
			std::cout << "[sweep] kind | pairs | errors | wrong (new) | wrong (old strict) | changed | mean ms | max ms\n";
			for (const auto& [kind, summary] : summaries) {
				int nTimed = summary.n - summary.nError;
				double meanMs = nTimed > 0 ? summary.totalMs / nTimed : 0;
				std::cout << "[sweep] " << kind << " | " << summary.n << " | " << summary.nError
					<< " | " << summary.nWrong << " | " << summary.nOldWrong << " | " << summary.nChanged
					<< " | " << meanMs << " | " << summary.maxMs << "\n";
			}

			int nPrinted = 0;
			for (const SweepRow& row : rows) {
				bool isWrong = !row.hasError && row.newResult != row.expected;
				if (isWrong && nPrinted < 40) {
					std::cout << "[sweep wrong] " << row.kind << " EPSG:" << row.codeA << " (" << row.nameA << ") vs EPSG:"
						<< row.codeB << " (" << row.nameB << ") expected " << row.expected << " got " << row.newResult
						<< " old " << row.oldResult << "\n";
					++nPrinted;
				}
			}

			std::string csvPath = environmentValue("LAZULI_CRS_SWEEP_CSV");
			if (!csvPath.empty()) {
				std::ofstream csv{ csvPath };
				csv << "kind,code_a,code_b,expected,old_result,new_result,error,ms,name_a,name_b\n";
				for (const SweepRow& row : rows) {
					csv << row.kind << "," << row.codeA << "," << row.codeB << "," << row.expected << ","
						<< row.oldResult << "," << row.newResult << "," << row.hasError << "," << row.ms
						<< ",\"" << row.nameA << "\",\"" << row.nameB << "\"\n";
				}
			}
		}

		// count the pairs that must not match but that the new test accepts and
		// PROJ's strict test does not: an accepted pair here would skip a needed
		// reprojection. Pairs PROJ itself calls equivalent are left out: they
		// are national realizations of one datum ensemble (EUREF-FIN and
		// ETRS89-NOR are both ETRS89), which the old comparison also accepted
		int countFalseMatches(const std::vector<SweepRow>& rows)
		{
			int nFalseMatch = 0;
			for (const SweepRow& row : rows) {
				if (!row.hasError && !row.expected && row.newResult && !row.oldResult) {
					++nFalseMatch;
				}
			}
			return nFalseMatch;
		}
	}

	TEST(CoordRefSweep, sampled) {
		// 1. every 100th database CRS, all three kinds of pair
		std::vector<SweepCrs> crsList = loadDatabaseCrs(100);
		ASSERT_GT(crsList.size(), 50u);
		std::vector<SweepRow> rows = runSweep(crsList, true);
		reportSweep(rows, crsList.size());

		// 2. no pair that must not match is accepted
		EXPECT_EQ(countFalseMatches(rows), 0);
	}

	TEST(CoordRefSweep, DISABLED_full) {
		// 1. every CRS, or every Nth when LAZULI_CRS_SWEEP_STRIDE is set
		int stride = 1;
		std::string strideText = environmentValue("LAZULI_CRS_SWEEP_STRIDE");
		if (!strideText.empty()) {
			stride = std::max(1, std::atoi(strideText.c_str()));
		}
		std::vector<SweepCrs> crsList = loadDatabaseCrs(stride);
		std::vector<SweepRow> rows = runSweep(crsList, true);
		reportSweep(rows, crsList.size());

		// 2. no pair that must not match is accepted
		EXPECT_EQ(countFalseMatches(rows), 0);
	}
}
