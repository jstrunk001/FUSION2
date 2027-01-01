#include"param_pch.hpp"
#include"LasFileParameter.hpp"
#include"ParameterGetter.hpp"
#include"..\algorithms\PointSource.hpp"
#include<random>
#include<unordered_set>

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(LasFileParameter);
	void LasFileParameter::reset()
	{
		*this = LasFileParameter();
	}

	bool operator<(const LasFileParameter::LasFileExtent& a, const LasFileParameter::LasFileExtent& b) {
		if (a.file == b.file) { return false; }
		if (a.ext.ymax() > b.ext.ymax()) { return true; }
		if (a.ext.ymax() < b.ext.ymax()) { return false; }
		if (a.ext.ymin() > b.ext.ymin()) { return true; }
		if (a.ext.ymin() < b.ext.ymin()) { return false; }
		if (a.ext.xmax() > b.ext.xmax()) { return true; }
		if (a.ext.xmin() < b.ext.xmin()) { return false; }
		if (a.ext.xmax() > b.ext.xmax()) { return true; }
		if (a.ext.xmax() < b.ext.xmax()) { return false; }
		return a.file < b.file;
	}

	bool operator<(const LasFileParameter::RasterFileAlignment& a, const LasFileParameter::RasterFileAlignment& b) {
		if (a.file == b.file) { return false; }
		if (a.align.ymax() > b.align.ymax()) { return true; }
		if (a.align.ymax() < b.align.ymax()) { return false; }
		if (a.align.ymin() > b.align.ymin()) { return true; }
		if (a.align.ymin() < b.align.ymin()) { return false; }
		if (a.align.xmin() < b.align.xmin()) { return true; }
		if (a.align.xmin() > b.align.xmin()) { return false; }
		if (a.align.xmax() < b.align.xmax()) { return true; }
		if (a.align.xmax() > b.align.xmax()) { return false; }
		return a.file < b.file;
	}

	LasFileParameter::LasFileParameter() {
		_specifiers.addShortCmdAlias('L');
		_specifiers.addHelpText("Use these buttons to specify the las/laz format lidar point clouds you want to process.\n\n"
			"If you select a folder, it will include all las/laz files in that folder.\n\n"
			"If the 'recursive' box is checked, it will also include any las/laz files in subfolders.");

		_rasterSpecifiers.addHelpText("Use these buttons to specify canopy height or surface model raster files to process in place of LAS/LAZ files.\n\n"
			"Each non-NoData pixel becomes one return at the pixel center. If a ground DEM is also provided, it is subtracted from the pixel values.\n\n"
			"Do not specify both LAS/LAZ files and raster input in the same run.");

		_unit.addOption("Infer from files",
			UnitRadio::UNKNOWN, linearUnitPresets::unknownLinear);
		_unit.addOption("Meters", UnitRadio::METERS, linearUnitPresets::meter);
		_unit.addOption("International Feet", UnitRadio::INTFEET, linearUnitPresets::internationalFoot);
		_unit.addOption("US Survey Feet", UnitRadio::USFEET, linearUnitPresets::usSurveyFoot);
	}
	void LasFileParameter::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden) {
		_specifiers.addToCmd(visible, hidden);
		_rasterSpecifiers.addToCmd(visible, hidden);
		_unit.addToCmd(visible, hidden);
		_crs.addToCmd(visible, hidden);
	}
	std::ostream& LasFileParameter::printToIni(std::ostream& o) {
		_specifiers.printToIni(o);
		_rasterSpecifiers.printToIni(o);
		_unit.printToIni(o);
		_crs.printToIni(o);
		return o;
	}
	ParamCategory LasFileParameter::getCategory() const {
		return ParamCategory::data;
	}
	void LasFileParameter::renderGui() {
		_title.renderGui();
		ImGui::RadioButton("LAS / LAZ Point Clouds", &_guiInputMode, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Raster Input (CHM / DSM)", &_guiInputMode, 1);

		ImGui::BeginChild("##lasspecifiers", ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y / 2.f), false, 0);
		if (_guiInputMode == 0) {
			_specifiers.renderGui();
		}
		else {
			_rasterSpecifiers.renderGui();
		}
		ImGui::EndChild();
		_renderAdvancedOptions();
	}
	void LasFileParameter::importFromBoost() {
		bool hasLas = _specifiers.importFromBoost();
		bool hasRaster = _rasterSpecifiers.importFromBoost();
		if (hasRaster && !hasLas) {
			_guiInputMode = 1;
			_isRasterMode = true;
		}
		else if (hasLas) {
			_guiInputMode = 0;
			_isRasterMode = false;
		}
		_unit.importFromBoost();
		_crs.importFromBoost();
	}
	void LasFileParameter::updateUnits() {}
	bool LasFileParameter::prepareForRun() {

		if (_runPrepared) {
			return true;
		}
		_warnedAboutVersionMinor = false;

        ParameterManager& pm = parameterManager();

		LazuliLogger& log = LazuliLogger::getLogger();

		const bool hasLas = !_specifiers.getSpecifiers().empty();
		const bool hasRaster = !_rasterSpecifiers.getSpecifiers().empty();
		if (hasLas && hasRaster) {
			log.logError("Cannot specify both LAS files (las=) and raster input (raster-input=) in the same run.");
			return false;
		}
		if (hasRaster) {
			_isRasterMode = true;
			return _prepareRasterRun();
		}
		_isRasterMode = false;

		log.setProgress("Identifying LAS Files");

		std::vector<LasFileExtent> s = _specifiers.getFiles<LasOpenerAbstract,LasFileExtent>(
            *_mockedLasOpener,
			_fsWrapper.get()
		);
		_rejectedFiles = _mockedLasOpener->takeRejected();
		std::sort(_rejectedFiles.begin(), _rejectedFiles.end(),
			[](const RejectedInputFile& a, const RejectedInputFile& b) { return a.path < b.path; });
		// The headers are read by several threads, in no fixed order. The output CRS may be taken
		// from the first file below, so put the files in order of their names.
		std::sort(s.begin(), s.end(),
			[](const LasFileExtent& a, const LasFileExtent& b) { return a.file < b.file; });
		auto it = s.begin();
		while (it != s.end()) {
			auto& las = *it;
			if (!_crs.cachedCrs().isEmpty()) {
				las.ext.defineCRS(_crs.cachedCrs());
			}
			if (!_unit.currentSelection().isUnknown()) {
				las.ext.setZUnits(_unit.currentSelection());
			}
			else if (las.ext.crs().getZUnits().isUnknown()) {
				// ISSUE-017 (WA EPSG:2927): 2D projected CRSs leave Z units unknown
				// even when XY units are US survey feet / int feet; infer Z from XY.
				auto xyUnits = las.ext.crs().getXYLinearUnits();
				if (xyUnits.has_value() && !xyUnits->isUnknown()) {
					las.ext.setZUnits(xyUnits.value());
				}
			}
			if (!pm.overlapsAoI(las.ext)) {
				it = s.erase(it);
			}
			else {
				++it;
			}
		}

		CoordRef outCrs = pm.userCrsSpecification();
		if (outCrs.isEmpty()) {
			for (const LasFileExtent& e : s) {
				outCrs = e.ext.crs();
				if (!outCrs.isEmpty()) {
					break;
				}
			}
		}

		// Cat 22 (Same-as-LAS path) — when outCrs was derived from the first LAS
		// file (user left Output CRS as "Same as LAS Files"), its linear units are
		// the LAS native units (typically metres for UTM) and won't match the user's
		// chosen Output Units. Re-express outCrs in the chosen unit so all extents
		// reproject into that unit and the alignment inherits it. When the user
		// specified an explicit output CRS, AlignmentParameter::prepareForRun has
		// already altered it upstream and this block is a no-op.
		//
		// NOTE: we deliberately do NOT call altered.setZUnits(pm.outUnits()) here.
		// LazuliParameters::vertScaleFactor() detects the LAS-native Z unit by
		// reading lasExtents()[0].crs().getZUnits(); if we overwrite it with the
		// output Z unit, Cat 22 computes k = 1.0 and LAS Z values are not scaled
		// into the output unit, so every point fails the height filter.
		// withAlteredLinearUnits preserves the source CRS's Z units.
		if (!outCrs.isEmpty()) {
			auto xyUnits = outCrs.getXYLinearUnits();
			if (xyUnits.has_value() && !xyUnits->isConsistent(pm.outUnits())) {
				CoordRef altered = outCrs.withAlteredLinearUnits(pm.outUnits());
				if (!altered.isEmpty()) {
					outCrs = altered;
				}
			}
		}

		// Put the extents of damaged files in the output CRS too, and forget damaged
		// files that lie outside the area of interest
		std::erase_if(_rejectedFiles, [&](RejectedInputFile& r) {
			if (!r.isHeaderRead) {
				return false;
			}
			if (!_crs.cachedCrs().isEmpty()) {
				r.extent.defineCRS(_crs.cachedCrs());
			}
			try {
				if (!pm.overlapsAoI(r.extent)) {
					return true;
				}
				r.extent = QuadExtent(r.extent, CoordTransformFactory::getTransform(r.extent.crs(), outCrs)).outerExtent();
			}
			catch (const std::exception&) {
				r.isHeaderRead = false; // the header makes no sense either
			}
			return false;
		});
		if (!_rejectedFiles.empty()) {
			log.logWarning(std::to_string(_rejectedFiles.size()) + " las file(s) are damaged or unreadable and will not be used");
		}

		std::vector<LasFileExtent> fileExtentVector;
		std::unordered_map<CoordRef, int, CoordRefHasher, CoordRefComparator> countByCRS;

		_lasLayout = std::make_shared<VectorDataset<Polygon>>(outCrs);
		_lasLayout->addStringField("Filename", 255);

		for (const LasFileExtent& l : s) {
			const CoordRef& crs = l.ext.crs();
            const CoordTransform& transform = CoordTransformFactory::getTransform(crs, outCrs);
			countByCRS.try_emplace(crs, 0);
			countByCRS[crs]++;
			QuadExtent q{ l.ext, transform };
			LasExtent e = { q.outerExtent(), l.ext.nPoints() };
			// ISSUE-017: preserve native LAS Z unit before reprojection into outCrs
			// (outCrs may carry the output horizontal unit rather than LAS-native Z).
			if (!crs.getZUnits().isUnknown()) {
				e.setZUnits(crs.getZUnits());
			}
			fileExtentVector.emplace_back(l.file, e);

			Polygon poly{ q };
			_lasLayout->addGeometry(poly);
			_lasLayout->back().setStringField("Filename", l.file.string());
		}
		std::sort(fileExtentVector.begin(), fileExtentVector.end());
		log.logMessage(std::to_string(fileExtentVector.size()) + " Las Files Found");

		for (auto& pair : countByCRS) {
			std::stringstream ss;
			ss << pair.second << " of the las files had the following CRS: ";
			ss << pair.first.getShortName() << " and the following vertical units: ";
			ss << pair.first.getZUnits().name() << ". If this seems wrong, consider specifying the CRS and units manually.";
			log.logMessage(ss.str());
		}

		// 2C: warn once per distinct native LAS CRS that is horizontally inconsistent with the output CRS.
		// Native LAS CRS is only available here; lasExtents() later returns extents already reprojected to outCrs.
		auto xyUnitName = [](const CoordRef& c) -> std::string {
			auto u = c.getXYLinearUnits();
			return u.has_value() ? u->name() : std::string("unknown");
		};
		for (auto& pair : countByCRS) {
			const CoordRef& lasCrs = pair.first;
			if (lasCrs.isEmpty()) continue;
			if (!lasCrs.isConsistentHoriz(outCrs)) {
				std::stringstream ss;
				ss << "Cat2C: " << pair.second << " LAS file(s) declare CRS "
				   << lasCrs.getShortName() << " (EPSG:" << lasCrs.getEPSG() << ", " << xyUnitName(lasCrs) << ")"
				   << " which is inconsistent with the output CRS "
				   << outCrs.getShortName() << " (EPSG:" << outCrs.getEPSG() << ", " << xyUnitName(outCrs) << ")"
				   << ". Points will be reprojected; verify output is correct.";
				log.logWarning(ss.str());
			}
		}

		if (fileExtentVector.size() == 0) {
			return false;
		}

		bool init = false;

		for (const LasFileExtent& l : fileExtentVector) {
			_lasFileNames.push_back(l.file.string());
			_lasExtents.push_back(l.ext);
			_nativeZUnits.push_back(l.ext.crs().getZUnits());
			if (!init) {
				_fullExtent = l.ext;
				init = true;
			}
			else {
				_fullExtent = extendExtent(_fullExtent, l.ext);
			}
		}
		_fullExtent.setZUnits(pm.outUnits());

		if (parameterManager().isDebugRun()) {
			_applyDebugRunFilter();
		}

		_runPrepared = true;
		return true;
	}
	void LasFileParameter::cleanAfterRun() {
		_lasExtents.clear();
		_lasFileNames.clear();
		_nativeZUnits.clear();
		_rejectedFiles.clear();
		_rasterAligns.clear();

		_fullExtent = Extent();
		_isRasterMode = false;

		_runPrepared = false;
	}

	bool LasFileParameter::isRasterMode() const {
		return _isRasterMode || (!_rasterSpecifiers.getSpecifiers().empty() && _specifiers.getSpecifiers().empty());
	}

	std::unique_ptr<PointSource> LasFileParameter::getRasterPointSource(size_t n) {
		prepareForRun();
		if (n >= _lasFileNames.size() || !std::filesystem::exists(_lasFileNames[n])) {
			std::stringstream ss;
			ss << "The following raster file no longer exists: " << (n < _lasFileNames.size() ? _lasFileNames[n] : "<out of range>");
			LazuliLogger::getLogger().logWarning(ss.str());
			return nullptr;
		}
		return std::make_unique<RasterPointSource>(_lasFileNames[n], _crs.cachedCrs(), _unit.currentSelection());
	}

	std::optional<Alignment> LasFileParameter::firstRasterAlignment() {
		prepareForRun();
		if (!_isRasterMode || _rasterAligns.empty()) {
			return std::nullopt;
		}
		return _rasterAligns[0];
	}

	bool LasFileParameter::_prepareRasterRun() {
		ParameterManager& pm = parameterManager();
		LazuliLogger& log = LazuliLogger::getLogger();
		log.setProgress("Identifying Raster Input Files");

		// 1. Discover readable raster files from the user's specifiers.
		std::vector<RasterFileAlignment> s = _rasterSpecifiers.getFiles<RasterOpener, RasterFileAlignment>(
			RasterOpener{},
			_fsWrapper.get()
		);

		// The files are found in no fixed order, and the output CRS may come from the first one
		std::sort(s.begin(), s.end(),
			[](const RasterFileAlignment& a, const RasterFileAlignment& b) { return a.file < b.file; });

		// 2. Apply CRS / vertical-unit overrides and filter by Area of Interest.
		auto it = s.begin();
		while (it != s.end()) {
			auto& r = *it;
			if (!_crs.cachedCrs().isEmpty()) {
				r.align.defineCRS(_crs.cachedCrs());
			}
			if (!_unit.currentSelection().isUnknown()) {
				r.align.setZUnits(_unit.currentSelection());
			}
			else if (r.align.crs().getZUnits().isUnknown()) {
				auto xyUnits = r.align.crs().getXYLinearUnits();
				if (xyUnits.has_value() && !xyUnits->isUnknown()) {
					r.align.setZUnits(xyUnits.value());
				}
			}
			if (!pm.overlapsAoI(r.align)) {
				it = s.erase(it);
			}
			else {
				++it;
			}
		}

		if (s.empty()) {
			log.logError("No readable raster input files found");
			return false;
		}

		// 3. Determine output CRS (user-specified, or inherited from the first raster).
		CoordRef outCrs = pm.userCrsSpecification();
		if (outCrs.isEmpty()) {
			for (const RasterFileAlignment& e : s) {
				outCrs = e.align.crs();
				if (!outCrs.isEmpty()) {
					break;
				}
			}
		}
		if (!outCrs.isEmpty()) {
			auto xyUnits = outCrs.getXYLinearUnits();
			if (xyUnits.has_value() && !xyUnits->isConsistent(pm.outUnits())) {
				CoordRef altered = outCrs.withAlteredLinearUnits(pm.outUnits());
				if (!altered.isEmpty()) {
					outCrs = altered;
				}
			}
		}

		// 4. Sort, reproject tile extents into outCrs, and build the layout polygon layer.
		std::sort(s.begin(), s.end());

		std::unordered_map<CoordRef, int, CoordRefHasher, CoordRefComparator> countByCRS;
		_lasLayout = std::make_shared<VectorDataset<Polygon>>(outCrs);
		_lasLayout->addStringField("Filename", 255);

		bool init = false;
		for (const RasterFileAlignment& r : s) {
			const CoordRef& crs = r.align.crs();
			const CoordTransform& transform = CoordTransformFactory::getTransform(crs, outCrs);
			countByCRS.try_emplace(crs, 0);
			countByCRS[crs]++;

			QuadExtent q{ r.align, transform };
			Extent projExt = q.outerExtent();

			_lasFileNames.push_back(r.file.string());
			_lasExtents.push_back(projExt);
			_nativeZUnits.push_back(crs.getZUnits());
			_rasterAligns.push_back(r.align);

			Polygon poly{ q };
			_lasLayout->addGeometry(poly);
			_lasLayout->back().setStringField("Filename", r.file.string());

			if (!init) {
				_fullExtent = projExt;
				init = true;
			}
			else {
				_fullExtent = extendExtent(_fullExtent, projExt);
			}
		}
		_fullExtent.setZUnits(pm.outUnits());

		log.logMessage(std::to_string(_lasFileNames.size()) + " Raster Input Files Found");
		for (auto& pair : countByCRS) {
			std::stringstream ss;
			ss << pair.second << " of the raster input files had the following CRS: ";
			ss << pair.first.getShortName() << " and the following vertical units: ";
			ss << pair.first.getZUnits().name() << ". If this seems wrong, consider specifying the CRS and units manually.";
			log.logMessage(ss.str());
		}

		if (parameterManager().isDebugRun()) {
			_applyDebugRunFilter();
		}

		_runPrepared = true;
		return true;
	}

	LasFileParameter::RasterFileAlignment LasFileParameter::RasterOpener::operator()(const std::filesystem::path& f) const {
		static const std::unordered_set<std::string> skipExts = {
			".aux", ".ovr", ".adf", ".xml", ".tfw", ".prj", ".txt", ".md",
			".las", ".laz", ".csv", ".gpkg", ".shp", ".dbf", ".shx", ".cpg",
			".qix", ".ini", ".pdf", ".json", ".log"
		};
		std::string ext = f.extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (skipExts.contains(ext)) {
			throw InvalidRasterFileException("");
		}
		Alignment a{ f.string() };
		return { f, a };
	}
	const Extent& LasFileParameter::getFullExtent() {
		prepareForRun();
		return _fullExtent;
	}
	const std::vector<Extent>& LasFileParameter::sortedLasExtents()
	{
		prepareForRun();
		return _lasExtents;
	}
	LasReader LasFileParameter::getLas(size_t n)
	{
		prepareForRun();
		if (!std::filesystem::exists(_lasFileNames[n])) {
			std::stringstream ss;
			ss << "The following las file no longer exists: " << _lasFileNames[n];
			LazuliLogger::getLogger().logWarning(ss.str());
			return LasReader();
		}
		LasReader out{ _lasFileNames[n] };

		if (out.versionMinor() < 4 && !_warnedAboutVersionMinor && _crs.cachedCrs().isEmpty()) {
			_warnedAboutVersionMinor = true;

			LazuliLogger::getLogger().logWarning(
				"Some or all of the laz files are earlier than version 1.4. They are more likely to have incorrect CRS information. Please consider manually specifying their CRS and units.");
			
		}
		
		const CoordRef& crsOverride = _crs.cachedCrs();
		const LinearUnit& unitOverride = _unit.currentSelection();
		if (!crsOverride.isEmpty()) {
			out.defineCRS(crsOverride);
		}
		if (!unitOverride.isUnknown()) {
			out.setZUnits(unitOverride);
		}
		else if (out.crs().getZUnits().isUnknown()) {
			// ISSUE-017 (WA EPSG:2927): infer Z units from XY linear units for 2D CRSs.
			auto xyUnits = out.crs().getXYLinearUnits();
			if (xyUnits.has_value() && !xyUnits->isUnknown()) {
				out.setZUnits(xyUnits.value());
			}
		}
		return out;
	}

	std::optional<LinearUnit> LasFileParameter::lasZUnits()
	{
		prepareForRun();
		std::optional<LinearUnit> out;
		if (!_nativeZUnits.empty()) {
			for (const LinearUnit& u : _nativeZUnits) {
				if (!out.has_value()) {
					out = u;
					continue;
				}
				if (!out.value().isConsistent(u)) {
					return std::optional<LinearUnit>();
				}
			}
			return out;
		}
		for (auto& ext : _lasExtents) {
			if (!out.has_value()) {
				out = ext.crs().getZUnits();
				continue;
			}
			if (out.value() != ext.crs().getZUnits()) {
				return std::optional<LinearUnit>();
			}
		}
		return out;
	}

	LinearUnit LasFileParameter::firstNativeZUnit()
	{
		prepareForRun();
		if (!_nativeZUnits.empty()) {
			return _nativeZUnits[0];
		}
		if (!_lasExtents.empty()) {
			return _lasExtents[0].crs().getZUnits();
		}
		return linearUnitPresets::unknownLinear;
	}

	const std::vector<std::string>& LasFileParameter::lasFileNames()
	{
		prepareForRun();
		return _lasFileNames;
	}

	const std::vector<RejectedInputFile>& LasFileParameter::rejectedFiles()
	{
		prepareForRun();
		return _rejectedFiles;
	}

	LinearUnit LasFileParameter::nativeZUnit(size_t n)
	{
		prepareForRun();
		return n < _nativeZUnits.size() ? _nativeZUnits[n] : linearUnitPresets::unknownLinear;
	}

	std::optional<LinearUnit> LasFileParameter::sampleNativeZUnit(size_t sampleSize) const
	{
		// Enumerate candidate paths without opening any LAS headers.
		// FileSpecifierSet::getFiles applies the OPENER to every regular file
		// (and directory, for ESRI grid support) it finds below the user's
		// specifiers; a path-only opener keeps this traversal cheap.
		struct PathOnlyOpener {
			std::string operator()(const std::filesystem::path& p) const { return p.string(); }
		};

		std::vector<std::string> paths;
		try {
			paths = _specifiers.getFiles<PathOnlyOpener, std::string>(PathOnlyOpener());
		}
		catch (...) {
			return std::nullopt;
		}

		// Keep only .las / .laz — the traversal may yield directories (ESRI) or
		// other file types depending on what the user specified.
		paths.erase(
			std::remove_if(paths.begin(), paths.end(), [](const std::string& p) {
				std::string ext = std::filesystem::path(p).extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return ext != ".las" && ext != ".laz";
			}),
			paths.end());

		if (paths.empty()) {
			return std::nullopt;
		}

		// Random sample — spread across the input set so a mixed-unit folder
		// doesn't bias toward the first N files in directory order.
		std::mt19937 rng{ std::random_device{}() };
		std::shuffle(paths.begin(), paths.end(), rng);
		if (paths.size() > sampleSize) {
			paths.resize(sampleSize);
		}

		// User overrides take precedence over header-declared units, matching
		// the logic in LasFileParameter::getLas.
		const CoordRef& crsOverride = _crs.cachedCrs();
		const LinearUnit& unitOverride = _unit.currentSelection();

		// Tally by LinearUnit (use isConsistent so e.g. "metre" vs "meter"
		// variants with the same scale collapse to one bucket).
		std::vector<LinearUnit> units;
		std::vector<int> counts;

		for (const std::string& p : paths) {
			LinearUnit zUnit;
			try {
				if (!unitOverride.isUnknown()) {
					zUnit = unitOverride;
				}
				else if (!crsOverride.isEmpty()) {
					zUnit = crsOverride.getZUnits();
				}
				else {
					LasIO las{ p };
					CoordRef crs{ las };
					zUnit = crs.getZUnits();
				}
			}
			catch (...) {
				continue;
			}
			if (zUnit.isUnknown()) {
				continue;
			}

			bool merged = false;
			for (size_t i = 0; i < units.size(); ++i) {
				if (units[i].isConsistent(zUnit)) {
					counts[i]++;
					merged = true;
					break;
				}
			}
			if (!merged) {
				units.push_back(zUnit);
				counts.push_back(1);
			}
		}

		if (units.empty()) {
			return std::nullopt;
		}

		size_t bestIdx = 0;
		for (size_t i = 1; i < units.size(); ++i) {
			if (counts[i] > counts[bestIdx]) {
				bestIdx = i;
			}
		}
		return units[bestIdx];
	}

	bool LasFileParameter::hasAnySpecifier() const
	{
		return !_specifiers.getSpecifiers().empty() || !_rasterSpecifiers.getSpecifiers().empty();
	}

	std::shared_ptr<VectorDataset<Polygon>> LasFileParameter::lasFileLayout()
	{
		return _lasLayout;
	}

	void LasFileParameter::_renderAdvancedOptions()
	{
		ImGui::Text("CRS of Laz Files:");
		_crs.renderDisplayString();
		if (ImGui::Button("Specify CRS")) {
			_displayCrsWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Reset")) {
			_crs.reset();
		}

		static HelpMarker help{ "Most of the time, Lazuli can tell the projection and units of the laz files.\n\n"
			"However, especially with very old (pre-2013) laz files, it can sometimes be wrong.\n\n"
			"You can specify the correct information here.\n\n"
			"Note that this will be applied to ALL las/laz files. You cannot specify one projection for some and another for others.\n\n" };
		help.renderGui();

		_unit.renderGui();

		if (_displayCrsWindow) {
			ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar;
			ImGui::SetNextWindowSize(ImVec2(400, 250));
			if (!ImGui::Begin("Laz CRS window", &_displayCrsWindow, flags)) {
				ImGui::End();
			}
			else {
				_crs.renderGui();
				ImGui::SameLine();
				if (ImGui::Button("OK")) {
					_displayCrsWindow = false;
				}
				ImGui::End();
			}
		}
	}

	LasFileParameter::LasOpener::LasOpener()
	{
	}

	LasFileParameter::LasFileExtent LasFileParameter::LasOpener::operator()(const std::filesystem::path& f) const
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		if (!f.has_extension()) {
			throw InvalidLasFileException("");
		}
		if (f.extension() != ".laz" && f.extension() != ".las") {
			throw InvalidLasFileException("");
		}
		const std::string path = f.string();
		{
			std::scoped_lock lock{ _mut };
			_opening.insert(path);
		}
		auto reject = [&](const std::string& reason) {
			log.logWarning(reason + " in file " + path);

			// what can still be told about the file from its header
			RejectedInputFile rejected;
			rejected.path = path;
			rejected.reason = reason;
			try {
				LasIO las = LasIO::openHeaderOnly(path);
				rejected.pointsExpected = las.header.NumberOfPoints();
				rejected.extent = Extent(las.header.xmin, las.header.xmax, las.header.ymin, las.header.ymax, CoordRef(las));
				rejected.isHeaderRead = true;
			}
			catch (const std::exception&) {}

			std::scoped_lock lock{ _mut };
			_opening.erase(path);
			_rejected.push_back(std::move(rejected));
		};
		try {
			LasExtent e{ path };
			std::scoped_lock lock{ _mut };
			_opening.erase(path);
			return { f,e };
		}
		catch (const InvalidLasFileException& e) {
			reject(e.what());
			throw;
		}
		catch (const std::exception& e) {
			reject("Error reading the header (" + std::string(e.what()) + ")");
			throw InvalidLasFileException("");
		}
		catch (...) {
			reject("Unknown error reading the header");
			throw InvalidLasFileException("");
		}
	}

	std::vector<RejectedInputFile> LasFileParameter::LasOpener::takeRejected() const
	{
		std::scoped_lock lock{ _mut };
		for (const std::string& path : _opening) {
			RejectedInputFile rejected;
			rejected.path = path;
			rejected.reason = "Reading the header crashed";
			_rejected.push_back(std::move(rejected));
		}
		_opening.clear();
		return std::exchange(_rejected, {});
	}

	void LasFileParameter::_applyDebugRunFilter()
	{
		ParameterManager& pm = parameterManager();
		int N = std::max(1, pm.debugRunN());
		int W = std::max(1, pm.debugRunW());

		// Collect distinct ymax values, sorted descending (northernmost first)
		std::vector<coord_t> ymaxVals;
		ymaxVals.reserve(_lasExtents.size());
		for (const Extent& e : _lasExtents) ymaxVals.push_back(e.ymax());
		std::sort(ymaxVals.begin(), ymaxVals.end(), std::greater<coord_t>());
		ymaxVals.erase(std::unique(ymaxVals.begin(), ymaxVals.end()), ymaxVals.end());
		coord_t yMaxCutoff = ymaxVals[std::min((int)ymaxVals.size(), N) - 1];

		// From tiles in the top N Y rows, collect distinct xmin values sorted ascending (westernmost first)
		std::vector<coord_t> xminVals;
		for (const Extent& e : _lasExtents) {
			if (e.ymax() >= yMaxCutoff) xminVals.push_back(e.xmin());
		}
		std::sort(xminVals.begin(), xminVals.end());
		xminVals.erase(std::unique(xminVals.begin(), xminVals.end()), xminVals.end());
		coord_t xMinCutoff = xminVals[std::min((int)xminVals.size(), W) - 1];

		// Keep only tiles in the NW corner
		std::vector<std::string> filteredNames;
		std::vector<Extent> filteredExtents;
		std::vector<LinearUnit> filteredNativeZUnits;
		std::vector<Alignment> filteredRasterAligns;
		for (size_t i = 0; i < _lasExtents.size(); ++i) {
			if (_lasExtents[i].ymax() >= yMaxCutoff && _lasExtents[i].xmin() <= xMinCutoff) {
				filteredNames.push_back(_lasFileNames[i]);
				filteredExtents.push_back(_lasExtents[i]);
				if (i < _nativeZUnits.size()) {
					filteredNativeZUnits.push_back(_nativeZUnits[i]);
				}
				if (i < _rasterAligns.size()) {
					filteredRasterAligns.push_back(_rasterAligns[i]);
				}
			}
		}
		_lasFileNames = std::move(filteredNames);
		_lasExtents   = std::move(filteredExtents);
		_nativeZUnits = std::move(filteredNativeZUnits);
		_rasterAligns = std::move(filteredRasterAligns);

		// Recompute full extent from filtered tiles
		if (!_lasExtents.empty()) {
			_fullExtent = _lasExtents[0];
			for (size_t i = 1; i < _lasExtents.size(); ++i) {
				_fullExtent = extendExtent(_fullExtent, _lasExtents[i]);
			}
		}

		LazuliLogger::getLogger().logMessage(
			"Debug run (" + std::to_string(N) + "N x " + std::to_string(W) + "W): "
			+ std::to_string(_lasExtents.size()) + " tiles selected");
	}

	void LasFileParameter::setFileSystemWrapperForTests(std::unique_ptr<FileSystemWrapper>&& fsWrapper)
	{
		_fsWrapper = std::move(fsWrapper);
	}
	void LasFileParameter::setLasOpenerForTests(std::unique_ptr<LasOpenerAbstract>&& lasOpener)
	{
        _mockedLasOpener = std::move(lasOpener);
	}
}