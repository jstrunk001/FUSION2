#include"param_pch.hpp"
#include"DemParameter.hpp"
#include"ParameterGetter.hpp"
#include"VertUnitsParameter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(DemParameter);
	void DemParameter::reset()
	{
		*this = DemParameter();
	}

	void DemParameter::_addCrsToMap(const CoordRef& crs)
	{
		static std::mutex mut;
		static bool currentlyWorking = false;
		if (_alignsByCrs.contains(crs) && !currentlyWorking) {
			return;
		}
		std::scoped_lock lock{ mut };
		if (_alignsByCrs.contains(crs) && !currentlyWorking) {
			return;
		}
		currentlyWorking = true;
		_alignsByCrs.emplace(crs, std::vector<std::unique_ptr<Alignment>>(_demFileAligns.size()));
		auto& vec = _alignsByCrs[crs];
		for (size_t i = 0; i < _demFileAligns.size(); ++i) {
			const Alignment& baseAlign = _demFileAligns[i].align;
			vec[i] = std::make_unique<Alignment>(transformAlignment(baseAlign, crs));
		}
		currentlyWorking = false;
	}

	void DemParameter::_renderAdvancedOptions()
	{
		ImGui::Text("CRS of DEM Files:");
		_crs.renderDisplayString();
		if (ImGui::Button("Specify CRS")) {
			_displayCrsWindow = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Reset")) {
			_crs.reset();
		}

		static HelpMarker help{ "Most of the time, Lazuli can telln the projection and units of the dem raster files.\n\n"
			"However, sometimes the units are unexpected, or the projection isn't defined.\n\n"
			"You can specify the correct information here.\n\n"
			"Note that this will be applied to ALL DEM rasters. You cannot yet specify one projection for some and another for others.\n\n" };
		help.renderGui();

		_unit.renderGui();

		if (_displayCrsWindow) {
			ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar;
			ImGui::SetNextWindowSize(ImVec2(400, 250));
			if (!ImGui::Begin("DEM CRS window", &_displayCrsWindow, flags)) {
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

	bool operator<(const DemParameter::DemFileAlignment& a, const DemParameter::DemFileAlignment& b) {
		return a.file < b.file;
	}

	DemParameter::DemParameter() {
		_specifiers.addShortCmdAlias('D');
		_specifiers.addHelpText("Use these buttons to specify the vendor-provided DEM rasters you want to use for this run.\n\n"
			"If you select a folder, it will assume all rasters in that folder are DEMs.\n\n"
			"If the 'recursive' box is checked, it will also include any las/laz files in subfolders.\n\n"
			"Lazuli cannot currently create its own ground model.\n\n"
			"If your rasters are in ESRI grid format, select the folder itself.");

		_unit.addOption("Same as Las Files", UnitRadio::UNKNOWN, linearUnitPresets::unknownLinear);
		_unit.addOption("Meters", UnitRadio::METERS, linearUnitPresets::meter);
		_unit.addOption("International Feet", UnitRadio::INTFEET, linearUnitPresets::internationalFoot);
		_unit.addOption("US Survey Feet", UnitRadio::USFEET, linearUnitPresets::usSurveyFoot);

		_demAlgo.addOption("Provide pre-made DEM rasters", DemAlgo::VENDORRASTER, DemAlgo::VENDORRASTER);
		_demAlgo.addOption("This data represents height above ground, not elevation above sea level (uncommon)",
			DemAlgo::DONTNORMALIZE, DemAlgo::DONTNORMALIZE);
		_title.addHelpText("Most lidar data is provided as elevation above sea level, not height above ground.\n"
			"Normalizing to height above ground is an important step in processing lidar data.\n"
			"Currently, the only normalization method supported is providing a DEM calculated in another program, usually done by the lidar vendor and provided to their customers.");
	}
	void DemParameter::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden) {
		_specifiers.addToCmd(visible, hidden);
		_unit.addToCmd(visible, hidden);
		_crs.addToCmd(visible, hidden);
		_demAlgo.addToCmd(visible, hidden);
	}
	std::ostream& DemParameter::printToIni(std::ostream& o) {
		_specifiers.printToIni(o);
		_unit.printToIni(o);
		_crs.printToIni(o);
		_demAlgo.printToIni(o);
		return o;
	}
	ParamCategory DemParameter::getCategory() const {
		return ParamCategory::data;
	}
	void DemParameter::renderGui() {
		_title.renderGui();
		_demAlgo.renderGui();

		switch (_demAlgo.currentSelection()) {
		case DemAlgo::DONTNORMALIZE:
			break;
		case DemAlgo::VENDORRASTER:
			ImGui::BeginChild("##lasspecifiers", ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y / 2.f), false, 0);
			_specifiers.renderGui();
			ImGui::EndChild();

			//ImGui::Checkbox("Advanced Options", &_displayAdvanced);
			//if (_displayAdvanced) {
				_renderAdvancedOptions();
			//}
			break;
		}
	}
	void DemParameter::importFromBoost() {
	
		_unit.importFromBoost();
		_crs.importFromBoost();

		bool addedFiles = _specifiers.importFromBoost();

		if (!_demAlgo.importFromBoost() && addedFiles) {
			_demAlgo.setSelection(DemAlgo::VENDORRASTER);
		}

	}
	void DemParameter::updateUnits() {}
	bool DemParameter::prepareForRun() {
		if (_runPrepared) {
			return true;
		}

		LazuliLogger& log = LazuliLogger::getLogger();
        ParameterManager& pm = parameterManager();

		std::vector<DemFileAlignment> fileAligns;
		std::vector<DemFileAlignment>::iterator it;
		std::unordered_map<CoordRef, int, CoordRefHasher, CoordRefComparator> countByCRS;
		std::optional<LinearUnit> lasUnits;
		coord_t minCellSizeInM;

		// In raster input mode, if no DEM was provided, treat raster pixel values
		// as already normalized (heights above ground) rather than failing.
		const int effectiveAlgo = (pm.isRasterMode() && _specifiers.getSpecifiers().empty())
			? DemAlgo::DONTNORMALIZE
			: _demAlgo.currentSelection();

		switch (effectiveAlgo) {
		case DemAlgo::DONTNORMALIZE:
			_algorithm = std::make_unique<AlreadyNormalized>();
			break;

		case DemAlgo::VENDORRASTER:
			if (!_specifiers.getSpecifiers().size()) {
				log.logError("No DEM rasters specified");
				return false;
			}

			log.setProgress("Identifying DEM Files");

			_demUnitsCache = _unit.currentSelection();

			if (_demUnitsCache == linearUnitPresets::unknownLinear) {
				lasUnits = pm.lasZUnits();
				if (!lasUnits.has_value()) {
					log.logError("The las files use different vertical units, so the unit of the DEM files cannot be taken from them. "
						"Give the unit of the DEM files with --dem-units (or under 'DEM Files' in the window).");
					return false;
				}
				_demUnitsCache = lasUnits.value();
			}

			// Cat 35B: previously this block called getFiles twice in series — once via
			// the DI-aware abstract opener and again via a fresh real DemOpener whose result
			// silently overwrote the first via assignment. The second call doubled DEM ID
			// wall time on SMB-hosted DTM sets and defeated the test DI hooks. Removed.
			fileAligns = _specifiers.getFiles<DemOpenerAbstract, DemFileAlignment>(
				*_mockedDemOpener,
				_fsWrapper.get()
            );
            it = fileAligns.begin();
			while (it != fileAligns.end()) {
				DemFileAlignment& dem = *it;
				if (!_crs.cachedCrs().isEmpty()) {
					dem.align.defineCRS(_crs.cachedCrs());
				}
				dem.align.setZUnits(_demUnitsCache);
				if (!pm.overlapsAoI(dem.align)) {
					it = fileAligns.erase(it);
				}
				else {
					++it;
                }
			}

			minCellSizeInM = std::numeric_limits<coord_t>::max();
			for (auto& dem : fileAligns) {
				const Alignment& align = dem.align;
				auto converter = LinearUnitConverter(align.crs().getXYLinearUnits(), linearUnitPresets::meter);
				coord_t xResInM = converter.convertOne(align.xres());
				coord_t yResInM = converter.convertOne(align.yres());
				minCellSizeInM = std::min(minCellSizeInM, xResInM);
				minCellSizeInM = std::min(minCellSizeInM, yResInM);
			}

			log.logMessage(std::to_string(fileAligns.size()) + " Dem Files Found");
			if (fileAligns.size() == 0) {
				return false;
			}

			for (const DemFileAlignment& dfa : fileAligns) {
				const CoordRef& crs = dfa.align.crs();
				countByCRS.try_emplace(crs, 0);
				countByCRS[crs]++;
			}
			for (auto& pair : countByCRS) {
				std::stringstream ss;
				ss << pair.second << " of the dem files had the following CRS: ";
				ss << pair.first.getShortName() << " and the following vertical units: ";
				ss << pair.first.getZUnits().name() << ". If this seems wrong, consider specifying the CRS and units manually.";
				log.logMessage(ss.str());
			}

			if (minCellSizeInM < 0.5) {
				int minCellSizeInCm = static_cast<int>(std::round(minCellSizeInM * 100));
				std::stringstream ss;
				ss << "At least one dem file has a resolution of " << minCellSizeInCm << " cm. ";
				ss << "Very fine resolution dem files may cause a large amount of memory usage, and possibly cause a crash.";
				log.logWarning(ss.str());
			}

			for (const DemFileAlignment& d : fileAligns) {
				_demFileAligns.push_back(d);
			}
			_algorithm = std::make_unique<VendorRaster<DemParameter>>(this);
			break;
		default:
			log.logError("Invalid DEM algorithm value");
			return false;
		}

		if (_demFileAligns.size()) {
			auto demSort = [](const DemFileAlignment& a, const DemFileAlignment& b) {
				if (a.align.crs().isConsistentHoriz(b.align.crs())) {
					return (a.align.xres() * a.align.yres()) < (b.align.xres() * b.align.yres());
				}
				else {
					Alignment tmp = transformAlignment(b.align, a.align.crs());
					return (a.align.xres() * a.align.yres()) < (tmp.xres() * tmp.yres());
				}
			};
			// Files are found by several threads, in no fixed order. Put them in order of their
			// names first, so that rasters with the same cell size always end up in the same order.
			std::sort(_demFileAligns.begin(), _demFileAligns.end());
			std::stable_sort(_demFileAligns.begin(), _demFileAligns.end(), demSort);
		}

		_runPrepared = true;
		return true;
	}
	void DemParameter::cleanAfterRun() {
		_demFileAligns.clear();
		_algorithm.reset();
		_runPrepared = false;
	}
	DemAlgorithm* DemParameter::demAlgorithm()
	{
		return _algorithm.get();
	}
	bool DemParameter::demExists() const
	{
        if (parameterManager().isRasterMode() && _specifiers.getSpecifiers().empty()) {
            return false;
        }
        return _demAlgo.currentSelection() != DemAlgo::DONTNORMALIZE;
	}

	DemParameter::DemContainerWrapper DemParameter::demAligns()
	{
		prepareForRun();
		return DemContainerWrapper{ _demFileAligns };
	}
	const Alignment& DemParameter::demAlign(size_t index, const CoordRef& crs)
	{
		_addCrsToMap(crs);
		auto& vec = _alignsByCrs[crs];
		if (index >= vec.size()) {
			throw std::out_of_range("dem index too high");
		}
		return *vec[index];
	}
	std::optional<Raster<coord_t>> DemParameter::getDem(size_t n, const Extent& e)
	{
		prepareForRun();

		if (n >= _demFileAligns.size()) {
			return std::optional<Raster<coord_t>>();
		}

		Alignment& thisAlign = _demFileAligns[n].align;

		Extent projE = QuadExtent(e, thisAlign.crs()).outerExtent();
		if (!projE.overlaps(thisAlign)) {
			return std::optional<Raster<coord_t>>();
		}

		projE.defineCRS(CoordRef("")); //if there's a crs override, then there may be a spurious CRS mismatch

		if (!std::filesystem::exists(_demFileAligns[n].file.string())) {
			std::stringstream ss;
			ss << "The following DEM file no longer exists: " << _demFileAligns[n].file.string();
			LazuliLogger::getLogger().logWarning(ss.str());
			return std::optional<Raster<coord_t>>();
		}

		std::optional<Raster<coord_t>> outopt{ std::in_place, _demFileAligns[n].file.string(), projE, SnapType::out};
		Raster<coord_t>& out = outopt.value();
		const CoordRef& crsOverride = _crs.cachedCrs();
		if (!crsOverride.isEmpty()) {
			out.defineCRS(crsOverride);
		}
		out.setZUnits(_demUnitsCache);
		return outopt;
	}
	size_t DemParameter::nDem() const
	{
		return _demFileAligns.size();
	}
	std::filesystem::path DemParameter::demFilePath(size_t n) const
	{
		return _demFileAligns[n].file;
	}

	std::shared_ptr<VectorDataset<Polygon>> DemParameter::demFileLayout()
	{
        ParameterManager& pm = parameterManager();

		if (_demAlgo.currentSelection() != DemAlgo::VENDORRASTER) {
			return nullptr;
		}
		if (_demLayout) {
			return _demLayout;
		}

		_demLayout = std::make_shared<VectorDataset<Polygon>>(pm.outputCrs());
		_demLayout->addStringField("Filename", 255);
		for (const auto& fileAlign : _demFileAligns) {
            const CoordTransform& transform = CoordTransformFactory::getTransform(fileAlign.align.crs(), pm.outputCrs());
			_demLayout->addGeometry(Polygon(QuadExtent((Extent)fileAlign.align, transform)));
			_demLayout->back().setStringField("Filename", fileAlign.file.string());
		}
		return _demLayout;
	}
	Raster<coord_t> DemParameter::bufferElevation(const Raster<coord_t>& elev, const GridWindow& elevWindow, const Extent& desired)
	{
		ParameterManager& pm = parameterManager();
		const Alignment& fullAlign = *pm.metricAlign();

		// 1. The metric grid extended to the desired extent. All coordinates come from it, so that a
		//    block computes the same elevation for a cell as a run of the whole project.
		Alignment extended = extendAlignment(fullAlign, desired, SnapType::out);
		extended = cropAlignment(extended, desired, SnapType::out);
		const rowcol_t rowShift = (rowcol_t)std::round((extended.ymax() - fullAlign.ymax()) / fullAlign.yres());
		const rowcol_t colShift = (rowcol_t)std::round((fullAlign.xmin() - extended.xmin()) / fullAlign.xres());

		// 2. the part of it that is kept: all of it, or the surroundings of the block
		GridWindow kept = GridWindow::whole(extended);
		if (!elevWindow.isWhole) {
			const GridWindow& block = pm.metricWindow();
			const rowcol_t reach = pm.topoReach();
			kept = GridWindow::part(extended, block.firstRow + rowShift - reach, block.firstCol + colShift - reach,
				block.align.nrow() + 2 * reach, block.align.ncol() + 2 * reach);
		}

		// 3. copy the elevations that are known
		Raster<coord_t> out{ kept.align };
		for (rowcol_t row = 0; row < elev.nrow(); ++row) {
			for (rowcol_t col = 0; col < elev.ncol(); ++col) {
				auto known = elev.atRCUnsafe(row, col);
				if (!known.has_value()) {
					continue;
				}
				const cell_t cell = kept.cellFromFullRowCol(row + elevWindow.firstRow + rowShift, col + elevWindow.firstCol + colShift);
				if (cell >= 0) {
					out[cell].has_value() = true;
					out[cell].value() = known.value();
				}
			}
		}

		if (!_demFileAligns.size()) {
			return out;
		}

		Alignment layout = *pm.layout();
		layout = extendAlignment(layout, extended, SnapType::out);

		// The known elevations are in the output vertical unit; the DEM files may not be
		const VertUnitsParameter& vertUnitsParam = pm.getParam<VertUnitsParameter>();
		const LinearUnit demToUnit = vertUnitsParam.isCustomMode() ? out.crs().getZUnits() : pm.vertUnits();
		coord_t demScale = 1;
		if (!_demUnitsCache.isUnknown() && !demToUnit.isUnknown() && !_demUnitsCache.isConsistent(demToUnit)) {
			demScale = LinearUnitConverter(_demUnitsCache, demToUnit).convertOne(1);
		}
		if (vertUnitsParam.isCustomMode()) {
			demScale *= pm.vertScaleFactor();
		}

		// 4. fill the other cells from the DEM files, one processing tile at a time
		for (size_t i = 0; i < _demFileAligns.size(); ++i) {

			std::optional<const CoordTransform*> tr;
				
			if (!_demFileAligns[i].align.crs().isConsistentHoriz(out.crs())) {
                tr = &CoordTransformFactory::getTransform(out.crs(), _demFileAligns[i].align.crs());
			}

			Extent e = QuadExtent(_demFileAligns[i].align,layout.crs()).outerExtent();
			if (!e.overlapsUnsafe(kept.extent)) {
				continue;
			}
			// a tile's piece of the DEM can reach a few DEM cells beyond the tile
			const Extent search = bufferExtent(kept.extent,
				4 * std::max((e.xmax() - e.xmin()) / _demFileAligns[i].align.ncol(), (e.ymax() - e.ymin()) / _demFileAligns[i].align.nrow()));
			for (cell_t tile = 0; tile < layout.ncell(); ++tile) {
				const Extent tileExtent = layout.extentFromCell(tile);
				if (!e.overlapsUnsafe(tileExtent) || !search.overlapsUnsafe(tileExtent)) {
					continue;
				}
				std::optional<Raster<coord_t>> demopt;

				for (cell_t extendedCell : CellIterator(extended, kept.isWhole ? e : cropExtent(e, kept.extent), SnapType::out)) {
					const rowcol_t row = extended.rowFromCellUnsafe(extendedCell);
					const rowcol_t col = extended.colFromCellUnsafe(extendedCell);
					const cell_t cell = kept.cellFromFullRowCol(row, col);
					if (cell < 0 || out[cell].has_value()) {
						continue;
					}

					if (!demopt.has_value()) {
						demopt = getDem(i, tileExtent);
						if (!demopt.has_value()) {
							break;
						}
					}

					CoordXY xy{ extended.xFromColUnsafe(col), extended.yFromRowUnsafe(row) };
					if (tr) {
						xy = tr.value()->transformSingleXY(xy.x, xy.y);
					}

					auto v = demopt.value().extract(xy.x,xy.y, ExtractMethod::bilinear);
					if (v.has_value()) {
						out[cell].has_value() = true;
						out[cell].value() = v.value() * demScale;
					}
				}
			}
		}
		return out;
	}
	void DemParameter::setFileSystemWrapperForTests(std::unique_ptr<FileSystemWrapper>&& fsWrapper)
	{
        _fsWrapper = std::move(fsWrapper);
	}
	void DemParameter::setDemOpenerForTests(std::unique_ptr<DemOpenerAbstract>&& demOpener)
	{
        _mockedDemOpener = std::move(demOpener);
	}
	DemParameter::DemOpener::DemOpener()
	{
	}
	DemParameter::DemFileAlignment DemParameter::DemOpener::operator()(const std::filesystem::path& f) const
	{
		if (f.extension() == ".aux" || f.extension() == ".ovr" || f.extension() == ".adf"
			|| f.extension() == ".xml") { //excluding commonly-found non-raster files to prevent slow calls to GDAL
			throw InvalidRasterFileException("");
		}
		Alignment a{ f.string() };
		return { f,a };
	}
	int DemParameter::DemAlgoDecider::operator()(const std::string& s) const
	{
		static std::regex vendorRasterRegex{ "(.*raster.*)|(.*vendor.*)",std::regex::icase };
		if (std::regex_match(s, vendorRasterRegex)) {
			return DemAlgo::VENDORRASTER;
		}
		else {
			return DemAlgo::DONTNORMALIZE;
		}
	}
	std::string DemParameter::DemAlgoDecider::operator()(int i) const
	{
		if (i == DemAlgo::VENDORRASTER) {
			return "raster";
		}
		if (i == DemAlgo::DONTNORMALIZE) {
			return "none";
		}
		return "other";
	}
}