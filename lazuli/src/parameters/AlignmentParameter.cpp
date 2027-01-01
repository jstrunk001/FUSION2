#include"param_pch.hpp"
#include"AlignmentParameter.hpp"
#include"ParameterGetter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(AlignmentParameter);
	void AlignmentParameter::reset()
	{
		*this = AlignmentParameter();
	}

	AlignmentParameter::AlignmentParameter()
	{
		_title.addHelpText("This section allows you to specify the details of the desired output rasters, including their cellsize and projections.\n\n"
			"The Coordinate Reference System specified here doesn't need to match the input data; reprojection is handled automatically");
		_xorigin.addHelpText("The origin is what sometimes causes rasters with the same cellsize and CRS to not line up.\n\n"
			"Most of the time, when you specify this, it's to ensure a match with some other specific raster.\n\n"
			"You can specify the coordinates of the lower-left corner of any cell in the desired output grid.\n\n");
		_yorigin.addHelpText("");
		_origin.addHelpText("The origin is what sometimes causes rasters with the same cellsize and CRS to not line up.\n\n"
			"Most of the time, when you specify this, it's to ensure a match with some other specific raster.\n\n"
			"You can specify the coordinates of the lower-left corner of any cell in the desired output grid.\n\n");
		_xres.addHelpText("The cellsize is the size of each pixel on a side.\n\n"
			"This cellsize will be used for coarse output rasters, like point metrics, but not for fine output rasters, like the canopy surface model.\n\n");
		_yres.addHelpText("");
		_cellsize.addHelpText("The cellsize is the size of each pixel on a side.\n\n"
			"This cellsize will be used for coarse output rasters, like point metrics, but not for fine output rasters, like the canopy surface model.\n\n");

        _alignFile.addShortCmdAlias('A');
	}
	void AlignmentParameter::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden) {
		_alignFile.addToCmd(visible, hidden);
		_cellsize.addToCmd(visible, hidden);
		_xres.addToCmd(visible, hidden);
		_yres.addToCmd(visible, hidden);
		_origin.addToCmd(visible, hidden);
		_xorigin.addToCmd(visible, hidden);
		_yorigin.addToCmd(visible, hidden);
		_crs.addToCmd(visible, hidden);
	}
	std::ostream& AlignmentParameter::printToIni(std::ostream& o) {

		_xres.printToIni(o);
		_yres.printToIni(o);
		_xorigin.printToIni(o);
		_yorigin.printToIni(o);
		_crs.printToIni(o);

		return o;
	}
	ParamCategory AlignmentParameter::getCategory() const {
		return ParamCategory::process;
	}
	void AlignmentParameter::renderGui() {

		_manualWindow();
		_errorWindow();
		_title.renderGui();

		if (_alignFile.renderGui()) {
			updateFromFile(_alignFile.currentPath());
			_alignFile.setPath("");
		}

		ImGui::SameLine();
		if (ImGui::Button("Specify Manually")) {
			_displayManualWindow = true;
		}

		static HelpMarker help{ "This is how you specify a snap raster for the output of the run.\n\n"
			"If you specify a raster file, the output will have the same cellsize, projection, and alignment as that file.\n\n"
			"If you don't have a file with the alignment you want, you can also specify it manually." };

		help.renderGui();

		ImGui::Text("Output CRS:");
		_crs.renderDisplayString();

		if (_xyResDiffCheck) {
			ImGui::Text("Cellsize: Different X/Y");
		}
		else {
			if (_cellsize.renderGui()) {
				_xres.copyFrom(_cellsize);
				_yres.copyFrom(_cellsize);
			}
		}
	}
	void AlignmentParameter::updateUnits() {
		ParameterManager& pm = parameterManager();
		if (!pm.prevUnits().isConsistent(pm.outUnits())) {
			// On unit switch, reset cellsize to unit-appropriate default
			coord_t defaultCellsize = pm.outUnits().isConsistent(linearUnitPresets::meter) ? 30.0 : 66.0;
			_cellsize.setValue(defaultCellsize);
			_xres.setValue(defaultCellsize);
			_yres.setValue(defaultCellsize);
			// Origins stay at 0 regardless of unit
		}
		else {
			_cellsize.updateUnits();
			_xres.updateUnits();
			_yres.updateUnits();
			_origin.updateUnits();
			_xorigin.updateUnits();
			_yorigin.updateUnits();
		}
	}
	void AlignmentParameter::importFromBoost() {
		if (_alignFile.importFromBoost()) {
            updateFromFile(_alignFile.currentPath());
            _alignFile.setPath("");
		}
		if (_cellsize.importFromBoost()) {
			_xres.copyFrom(_cellsize);
			_yres.copyFrom(_cellsize);
			_xyResDiffCheck = false;
		}
		if (_origin.importFromBoost()) {
			_xorigin.copyFrom(_origin);
			_yorigin.copyFrom(_origin);
			_xyOriginDiffCheck = false;
		}

		bool ximport = _xres.importFromBoost();
		bool yimport = _yres.importFromBoost();
		if (ximport || yimport) {
			if (strcmp(_xres.asText(), _yres.asText()) == 0) {
				_cellsize.copyFrom(_xres);
				_xyResDiffCheck = false;
			}
			else {
				_xyResDiffCheck = true;
			}
		}

		ximport = _xorigin.importFromBoost();
		yimport = _yorigin.importFromBoost();
		if (ximport || yimport) {
			if (strcmp(_xorigin.asText(), _yres.asText()) == 0) {
				_origin.copyFrom(_xorigin);
				_xyOriginDiffCheck = false;
			}
			else {
				_xyOriginDiffCheck = true;
			}
		}

		_crs.importFromBoost();
	}
	const CoordRef& AlignmentParameter::getCurrentOutCrs() const {
		return _crs.cachedCrs();
	}
	const Alignment& AlignmentParameter::getFullAlignment()
	{
		prepareForRun();
		return *_align;
	}
	bool AlignmentParameter::prepareForRun() {
		if (_runPrepared) {
			return true;
		}
		ParameterManager& pm = parameterManager();
		LazuliLogger& log = LazuliLogger::getLogger();

		// Cat 8H.1 — Reject inputs that PROJ parsed as something other than a CRS
		// (e.g. a bare CONVERSION[...] WKT). isProjected() returns false for these,
		// which would then surface a misleading "must be projected" error. Issue
		// the more specific Cat8H message and bail.
		const CoordRef& userCrs = _crs.cachedCrs();
		if (!userCrs.isEmpty()) {
			PJ_TYPE t = proj_get_type(userCrs.getPtr());
			bool isCrs =
				t == PJ_TYPE_CRS               || t == PJ_TYPE_GEODETIC_CRS    ||
				t == PJ_TYPE_GEOCENTRIC_CRS    || t == PJ_TYPE_GEOGRAPHIC_CRS  ||
				t == PJ_TYPE_GEOGRAPHIC_2D_CRS || t == PJ_TYPE_GEOGRAPHIC_3D_CRS ||
				t == PJ_TYPE_VERTICAL_CRS      || t == PJ_TYPE_PROJECTED_CRS   ||
				t == PJ_TYPE_COMPOUND_CRS      || t == PJ_TYPE_TEMPORAL_CRS    ||
				t == PJ_TYPE_ENGINEERING_CRS   || t == PJ_TYPE_BOUND_CRS       ||
				t == PJ_TYPE_OTHER_CRS;
			if (!isCrs) {
				log.logError(
					"Cat8H: Output CRS specification is not a CRS. "
					"PROJ parsed the input as a non-CRS object (a bare CONVERSION[...] "
					"or TRANSFORMATION[...] block, for instance). Wrap it in a full "
					"PROJCRS[\"name\", BASEGEOGCRS[...], CONVERSION[...], "
					"CS[Cartesian,2], AXIS[...], LENGTHUNIT[...]] WKT, or supply an "
					"EPSG code instead.");
				log.setAlertBanner("Output CRS is not a CRS — see log for details.");
				return false;
			}
		}

		if (!_crs.cachedCrs().isProjected()) {
			log.logError("Currently, output must be in a projected CRS. Lat/Lon will be supported in future releases.");
			return false;
		}

		// Cat 8H.2 — authority sanity check on the *original* user WKT, before
		// withAlteredLinearUnits() rebuilds the CRS and strips ID[...] stamps.
		// For the top-level CRS and its coordinate operation, compare any
		// embedded ID["AUTH",code] against the EPSG database and warn when:
		//   (a) the code does not exist in the database;
		//   (b) the code resolves to the wrong category (CRS vs operation);
		//   (c) for an operation, the EPSG record uses a different projection
		//       method than the inline METHOD[...] in the WKT — i.e. the
		//       authority stamp does not actually describe what the WKT
		//       defines (e.g. a Transverse Mercator conversion stamped with
		//       EPSG:4111, which is a different operation entirely).
		{
			PJ_CONTEXT* ctx = ProjContextByThread::get();
			const PJ* userPj = userCrs.getPtr();

			auto probe = [ctx](const char* auth, const char* code)
				-> std::tuple<bool, bool, PJ*> {
				// Returns {found, isCrs, owned PJ — caller destroys}.
				if (!auth || !code) return {false, false, nullptr};
				PJ* asCrs = proj_create_from_database(ctx, auth, code, PJ_CATEGORY_CRS, 0, nullptr);
				if (asCrs) return {true, true, asCrs};
				PJ* asOp  = proj_create_from_database(ctx, auth, code, PJ_CATEGORY_COORDINATE_OPERATION, 0, nullptr);
				if (asOp)  return {true, false, asOp};
				return {false, false, nullptr};
			};

			auto methodInfo = [ctx](const PJ* op) -> std::pair<std::string, std::string> {
				const char* mName = nullptr;
				const char* mAuth = nullptr;
				const char* mCode = nullptr;
				proj_coordoperation_get_method_info(ctx, op, &mName, &mAuth, &mCode);
				return { mAuth ? std::string(mAuth) : "",
				         mCode ? std::string(mCode) : "" };
			};

			auto checkObj = [&](const PJ* obj, bool expectCrs, const char* label) {
				if (!obj) return;
				const char* auth = proj_get_id_auth_name(obj, 0);
				const char* code = proj_get_id_code(obj, 0);
				if (!auth || !code) return;
				auto [found, isCrs, ref] = probe(auth, code);
				if (!found) {
					log.logWarning(std::string("Cat8H: ") + label + " carries ID[\""
						+ auth + "\"," + code + "] but the EPSG database has no entry "
						"for this code. PROJ will use the inline parameters; the "
						"authority stamp is misleading.");
					return;
				}
				bool typeOk = expectCrs ? isCrs : !isCrs;
				if (!typeOk) {
					log.logWarning(std::string("Cat8H: ") + label + " carries ID[\""
						+ auth + "\"," + code + "] but " + auth + ":" + code
						+ " resolves to a "
						+ (isCrs ? "CRS" : "coordinate operation")
						+ " in the EPSG database, not a "
						+ (expectCrs ? "CRS" : "coordinate operation")
						+ ". The WKT is self-contradictory; PROJ will use the inline "
						"parameters but the stamped code does not match.");
					log.setAlertBanner(std::string("Output CRS WKT has a wrong-type authority code (")
						+ auth + ":" + code + ").");
				}
				else if (!expectCrs) {
					// Operation matched on category — verify the projection
					// method also matches what the inline WKT defines.
					auto [iAuth, iCode] = methodInfo(obj);
					auto [rAuth, rCode] = methodInfo(ref);
					if (!iCode.empty() && !rCode.empty()
					    && (iAuth != rAuth || iCode != rCode))
					{
						log.logWarning(std::string("Cat8H: ") + label + " stamped with ID[\""
							+ auth + "\"," + code + "] uses METHOD["
							+ iAuth + ":" + iCode + "] inline, but " + auth + ":"
							+ code + " in the EPSG database uses METHOD["
							+ rAuth + ":" + rCode + "]. The authority stamp does "
							"not describe this conversion — drop the ID[...] line "
							"or replace it with a coordinate-operation code that "
							"actually matches the inline parameters.");
						log.setAlertBanner(std::string("Output CRS WKT has a wrong-method authority code (")
							+ auth + ":" + code + ").");
					}
				}
				proj_destroy(ref);
			};

			checkObj(userPj, /*expectCrs=*/true, "Output CRS");
			PJ* conv = proj_crs_get_coordoperation(ctx, userPj);
			if (conv) {
				checkObj(conv, /*expectCrs=*/false, "Output CRS conversion");
				proj_destroy(conv);
			}
		}

		CoordRef withZUnits = _crs.cachedCrs();
		withZUnits.setZUnits(pm.outUnits());

		// Cat 22 — auto-alter the CRS's horizontal linear unit to match outUnits
		// so the output CRS tag is internally consistent with the user's chosen
		// horizontal unit (no more "OUTPUT CRS UNITS DO NOT MATCH" mismatch).
		//
		// NOTE: we deliberately do NOT call altered.setZUnits(pm.outUnits()) here.
		// LazuliParameters::vertScaleFactor() detects the LAS-native Z unit by
		// reading lasExtents()[0].crs().getZUnits(), and that chain flows from
		// LasFileParameter's outCrs (= this withZUnits after _crs.setCrs below).
		// Overwriting Z units here propagates into reprojected LAS extents and
		// makes Cat 22 compute k = 1.0, so LAS Z stays unscaled and every point
		// fails the height filter. withAlteredLinearUnits already preserves the
		// source CRS's Z units; leave them alone.
		{
			std::optional<LinearUnit> xyUnits = withZUnits.getXYLinearUnits();
			if (xyUnits.has_value() && !xyUnits->isConsistent(pm.outUnits())) {
				CoordRef altered = withZUnits.withAlteredLinearUnits(pm.outUnits());
				if (!altered.isEmpty()) {
					withZUnits = altered;
				}
			}
		}

		_crs.setCrs(withZUnits);

		Extent e = pm.fullExtent();
		if (!e.crs().isProjected()) {
			if (e.xmin() < -180 || e.xmax() > 180 || e.ymin() < -180 || e.ymax() > 180) {
				log.logWarning("There's something unusual with the laz file CRS information. You may need to manually specify the CRS to get accurate results.");
			}
			else {
				log.logError("The input data appears to be in lat/lon. Currently, lazuli does not support output in lat/lon, only in projected CRS. Please specify a different output CRS.");
				return false;
			}

		}

		coord_t xres, yres, xorigin, yorigin;

		if (_xyResDiffCheck) {
			xres = _xres.getValueLogErrors();
			yres = _yres.getValueLogErrors();
		}
		else {
			xres = _cellsize.getValueLogErrors();
			yres = _cellsize.getValueLogErrors();
		}

		if (_xyOriginDiffCheck) {
			xorigin = _xorigin.getValueLogErrors();
			yorigin = _yorigin.getValueLogErrors();
		}
		else {
			xorigin = _origin.getValueLogErrors();
			yorigin = _origin.getValueLogErrors();
		}
		if (std::isnan(xres) || std::isnan(yres) || std::isnan(xorigin) || std::isnan(yorigin)) {
			return false;
		}

		//the branch where this doesn't have a value is handled above
		LinearUnitConverter converter{ pm.outUnits(), e.crs().getXYLinearUnits().value_or(linearUnitPresets::unknownLinear)};

		xres = converter(xres);
		yres = converter(yres);
		xorigin = converter(xorigin);
		yorigin = converter(yorigin);

		if (xres <= 0 || yres <= 0) {
			log.logError("Cellsize must be positive");
			return false;
		}

		_align.reset();
		_align = std::make_shared<Alignment>(e, xorigin, yorigin, xres, yres);

#ifndef NDEBUG
		log.logMessage("Out CRS: " + _align->crs().getShortName());
#endif
		_runPrepared = true;
		return true;
	}
	void AlignmentParameter::cleanAfterRun() {
		_align.reset();
		_runPrepared = false;
	}
	std::shared_ptr<Alignment> AlignmentParameter::metricAlign()
	{
		prepareForRun();
		return _align;
	}
	void AlignmentParameter::describeInPdf(MetadataPdf& pdf)
	{
        ParameterManager& pm = parameterManager();

		prepareForRun();
		pdf.newPage();
		pdf.writePageTitle("Output Data Characteristics");
	
		std::optional<LinearUnit> alignUnits = _align->crs().getXYLinearUnits();
		LinearUnitConverter converter = alignUnits.has_value() ? LinearUnitConverter(alignUnits.value(), pm.outUnits()) : LinearUnitConverter();

		std::string xresDisplay = pdf.numberWithUnits(
			converter(_align->xres()),
			pm.unitSingular(),pm.unitPlural());
		std::string yresDisplay = pdf.numberWithUnits(
			converter(_align->yres()),
			pm.unitSingular(),pm.unitPlural());
		std::string cellsizeDesc;
		if (_align->xres() == _align->yres()) {
			cellsizeDesc = "All metrics were processed at a cellsize of " +
				xresDisplay + ".";
		}
		else {
			cellsizeDesc = "Metrics were processed with cells of unequal x and y size. The x resolution is " +
				xresDisplay + " and the y resolution is " +
				yresDisplay + ".";
		}
		pdf.writeTextBlockWithWrap(cellsizeDesc);
		std::string unitDisplay = pm.unitPlural();
		std::transform(unitDisplay.begin(), unitDisplay.end(), unitDisplay.begin(),
			[](unsigned char c) { return std::tolower(c); });
		pdf.writeTextBlockWithWrap("Where appropriate, the units of all output data are " + unitDisplay + ".");


		std::string crs = "All output data of this run is in the following coordinate reference system: " +
			_align->crs().getShortName() + ". The full WKT string is provided below for reference:";
		pdf.writeTextBlockWithWrap(crs);
		pdf.blankLine();

		std::istringstream wkt{ _align->crs().getPrettyWKT() };
		std::string line;
		while (std::getline(wkt, line)) {
			pdf.writeLeftAlignedTextLine(line, pdf.normalFont(), 12.f);
		}
	}
	void AlignmentParameter::updateFromFile(const std::string& filename)
	{
		try {
			Alignment a{ filename };

			std::optional<LinearUnit> srcOpt = a.crs().getXYLinearUnits();

			if (!srcOpt) {
				LazuliLogger::getLogger().logError("At this time, output coordinate reference systems must be projected. Lat/lon output may be supported in future releases.");
				return;
			}
			LinearUnitConverter converter{ srcOpt.value(), parameterManager().outUnits() };

			_xres.setValue(converter(a.xres()));
			_yres.setValue(converter(a.yres()));
			if (a.xres() == a.yres()) {
				_xyResDiffCheck = false;
				_cellsize.setValue(converter(a.xres()));
			}
			else {
				_xyResDiffCheck = true;
			}

			_xorigin.setValue(converter(a.xOrigin()));
			_yorigin.setValue(converter(a.yOrigin()));
			if (a.xOrigin() == a.yOrigin()) {
				_xyOriginDiffCheck = true;
				_origin.setValue(converter(a.xOrigin()));
			}
			else {
				_xyOriginDiffCheck = false;
			}

			if (!a.crs().isEmpty()) {
				_crs.setCrs(a.crs());
			}
			else {
				_crs.reset();
			}
		}
		catch (const InvalidRasterFileException&) {
			LazuliLogger::getLogger().logError("Error reading alignment raster file: " + filename);
			_displayErrorWindow = true;
		}

	}
	void AlignmentParameter::_manualWindow()
	{
		ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize;
		if (!_displayManualWindow) {
			return;
		}
		if (!ImGui::Begin("Manual Alignment Window", &_displayManualWindow, flags)) {
			ImGui::End();
			return;
		}

		ImGui::Checkbox("Show Advanced Options", &_displayAdvanced);

		if (_displayAdvanced) {
			ImGui::Checkbox("Different X/Y Resolution", &_xyResDiffCheck);
			ImGui::Checkbox("Different X/Y Origin", &_xyOriginDiffCheck);
		}

		if (_displayAdvanced && _xyResDiffCheck) {
			_xres.renderGui();
			_yres.renderGui();
		}
		else {
			if (_cellsize.renderGui()) {
				_xres.copyFrom(_cellsize);
				_yres.copyFrom(_cellsize);
			}
		}

		if (_displayAdvanced && _xyOriginDiffCheck) {
			_xorigin.renderGui();
			_yorigin.renderGui();
		}
		else if (_displayAdvanced) {
			if (_origin.renderGui()) {
				_xorigin.copyFrom(_origin);
				_yorigin.copyFrom(_origin);
			}
		}

		_crs.renderGui();
		ImGui::SameLine();
		if (ImGui::Button("Reset")) {
			_crs.reset();
		}
		if (ImGui::Button("OK")) {
			_displayManualWindow = false;
		}

		ImGui::End();
	}
	void AlignmentParameter::_errorWindow()
	{
		if (!_displayErrorWindow) {
			return;
		}
		ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize;
		if (!ImGui::Begin("Alignment Error Window", &_displayErrorWindow, flags)) {
			ImGui::End();
			return;
		}

		ImGui::Text("Error Reading that Raster File");
		if (ImGui::Button("OK")) {
			_displayErrorWindow = false;
		}

		ImGui::End();
	}
}