#include"gis_pch.hpp"
#include"CoordRef.hpp"
#include"GisExceptions.hpp"
#include<cmath>


//these functions aren't in the GDAL headers but are in gdal_i.lib and are linkable
extern "C" {
	char* GTIFGetOGISDefn(GTIF*, GTIFDefn*);
	void VSIFree(void* data);
}

namespace {
	struct PairPJHasher {
		size_t operator()(const std::pair<const PJ*, const PJ*>& p) const {
			size_t h1 = std::hash<const PJ*>()(p.first);
			size_t h2 = std::hash<const PJ*>()(p.second);
			return h1 ^ (h2 << 1);
		}
	};
}

namespace lazuli {

	// ISSUE-009: the longitude/latitude box where a CRS is meant to be used. The
	// CRS's own area of use is tried first; when it has none, the box comes from
	// the database entry of the CRS's authority code, and failing that from the
	// database CRS that PROJ identifies as the best match (at least 70% confidence).
	static bool areaOfUseOrLookup(const SharedPJ& crs, double& west, double& south, double& east, double& north)
	{
		PJ_CONTEXT* ctx = ProjContextByThread::get();

		// 1. the CRS's own area of use
		if (proj_get_area_of_use(ctx, crs.get(), &west, &south, &east, &north, nullptr)) {
			return true;
		}

		// 2. the database entry for the CRS's authority code
		const char* auth = proj_get_id_auth_name(crs.get(), 0);
		const char* code = proj_get_id_code(crs.get(), 0);
		if (auth && code) {
			SharedPJ fromDatabase = makeSharedPJ(proj_create_from_database(ctx, auth, code, PJ_CATEGORY_CRS, 0, nullptr));
			if (fromDatabase && proj_get_area_of_use(ctx, fromDatabase.get(), &west, &south, &east, &north, nullptr)) {
				return true;
			}
		}

		// 3. the best database match PROJ can identify
		int* confidence = nullptr;
		PJ_OBJ_LIST* candidates = proj_identify(ctx, crs.get(), "EPSG", nullptr, &confidence);
		bool hasArea = false;
		if (candidates && proj_list_get_count(candidates) > 0 && confidence && confidence[0] >= 70) {
			SharedPJ best = makeSharedPJ(proj_list_get(ctx, candidates, 0));
			hasArea = best && proj_get_area_of_use(ctx, best.get(), &west, &south, &east, &north, nullptr);
		}
		proj_int_list_destroy(confidence);
		proj_list_destroy(candidates);
		return hasArea;
	}

	// ISSUE-009: true when two horizontal CRSs put the same point at the same
	// coordinates. Some LAS writers emit a standard CRS with its parameters
	// rounded (an ellipsoid inverse flattening of 298.257222096 instead of
	// 298.257222101, a central meridian of -119.99999999999999 instead of -120).
	// PROJ's strict equivalence test rejects those, which made Lazuli reproject
	// matching DTMs. This test transforms a 5 x 5 grid of points across the CRS's
	// area of use from one CRS to the other and accepts the pair when no point
	// moves more than 1 mm (projected) or 1e-8 degrees (geographic). A real
	// difference in datum, projection, or units moves points much further.
	static bool horizontalCrsPlacePointsAlike(const SharedPJ& first, const SharedPJ& second)
	{
		PJ_CONTEXT* ctx = ProjContextByThread::get();

		// 1. find a longitude/latitude box to sample: the area of use of either
		//    CRS. A CRS rebuilt from GeoTIFF keys or LAS WKT often has none of
		//    its own, so it is looked up by the CRS's authority code, or by
		//    PROJ's best identification of the CRS
		double west = 0, south = 0, east = 0, north = 0;
		bool hasArea = areaOfUseOrLookup(first, west, south, east, north);
		if (!hasArea) {
			hasArea = areaOfUseOrLookup(second, west, south, east, north);
		}
		bool isUsableBox = hasArea && west != east && south < north;
		if (!isUsableBox) {
			return false;
		}
		// an area that crosses the 180th meridian has west > east (Fiji, New
		// Zealand, Alaska's Aleutians); unwrap it so east is past 180 degrees,
		// and wrap each sample longitude back into -180..180 below
		if (west > east) {
			east += 360;
		}

		// 2. build the transforms: the first CRS's own geographic CRS to the first
		//    CRS (to place the sample points), and the first CRS to the second,
		//    both with longitude/x first
		SharedPJ geodeticFirst = makeSharedPJ(proj_crs_get_geodetic_crs(ctx, first.get()));
		SharedPJ geodeticSecond = makeSharedPJ(proj_crs_get_geodetic_crs(ctx, second.get()));
		if (!geodeticFirst || !geodeticSecond) {
			return false;
		}

		// when both datums carry an authority code, different codes mean
		// different datums (NAD83 and NAD83(2011), for example), even when no
		// shift grid is installed and the points therefore do not move
		SharedPJ datumFirst = makeSharedPJ(proj_crs_get_datum_forced(ctx, geodeticFirst.get()));
		SharedPJ datumSecond = makeSharedPJ(proj_crs_get_datum_forced(ctx, geodeticSecond.get()));
		if (datumFirst && datumSecond) {
			const char* authFirst = proj_get_id_auth_name(datumFirst.get(), 0);
			const char* codeFirst = proj_get_id_code(datumFirst.get(), 0);
			const char* authSecond = proj_get_id_auth_name(datumSecond.get(), 0);
			const char* codeSecond = proj_get_id_code(datumSecond.get(), 0);
			bool hasBothCodes = authFirst && codeFirst && authSecond && codeSecond;
			if (hasBothCodes) {
				bool isSameDatumCode = std::string(authFirst) == std::string(authSecond)
					&& std::string(codeFirst) == std::string(codeSecond);
				if (!isSameDatumCode) {
					return false;
				}
			}
		}
		SharedPJ geoToFirstRaw = makeSharedPJ(proj_create_crs_to_crs_from_pj(ctx, geodeticFirst.get(), first.get(), nullptr, nullptr));
		SharedPJ firstToSecondRaw = makeSharedPJ(proj_create_crs_to_crs_from_pj(ctx, first.get(), second.get(), nullptr, nullptr));
		if (!geoToFirstRaw || !firstToSecondRaw) {
			return false;
		}
		// a "ballpark" step means PROJ found no real transformation between two
		// different datums (NAD83 and NAD83(2011), for example) and assumed none;
		// the points then do not move, but the CRSs still differ
		if (proj_coordoperation_has_ballpark_transformation(ctx, firstToSecondRaw.get())) {
			return false;
		}
		SharedPJ geoToFirst = makeSharedPJ(proj_normalize_for_visualization(ctx, geoToFirstRaw.get()));
		SharedPJ firstToSecond = makeSharedPJ(proj_normalize_for_visualization(ctx, firstToSecondRaw.get()));
		if (!geoToFirst || !firstToSecond) {
			return false;
		}

		// 3. pick the tolerance from the kind of CRS
		bool isGeographic = proj_get_type(first.get()) == PJ_TYPE_GEOGRAPHIC_2D_CRS
			|| proj_get_type(first.get()) == PJ_TYPE_GEOGRAPHIC_3D_CRS;
		double tolerance = isGeographic ? 1e-8 : 1e-3;

		// 4. move each grid point from the first CRS to the second and keep the
		//    largest shift
		constexpr int nPerSide = 5;
		int nValid = 0;
		double maxShift = 0;
		for (int row_i = 0; row_i < nPerSide; ++row_i) {
			for (int col_i = 0; col_i < nPerSide; ++col_i) {
				double lon = west + (east - west) * (col_i + 0.5) / nPerSide;
				if (lon > 180) {
					lon -= 360;
				}
				double lat = south + (north - south) * (row_i + 0.5) / nPerSide;
				PJ_COORD geoPoint = proj_coord(lon, lat, 0, 0);
				PJ_COORD pointFirst = proj_trans(geoToFirst.get(), PJ_FWD, geoPoint);
				if (!std::isfinite(pointFirst.xy.x) || !std::isfinite(pointFirst.xy.y)) {
					continue;
				}
				PJ_COORD pointSecond = proj_trans(firstToSecond.get(), PJ_FWD, pointFirst);
				if (!std::isfinite(pointSecond.xy.x) || !std::isfinite(pointSecond.xy.y)) {
					return false;
				}
				double shift = std::hypot(pointSecond.xy.x - pointFirst.xy.x, pointSecond.xy.y - pointFirst.xy.y);
				maxShift = std::max(maxShift, shift);
				++nValid;
			}
		}

		// 5. accept only when enough points were tested and none moved
		return nValid >= 4 && maxShift <= tolerance;
	}

	CoordRef::CoordRef(const std::string& s) {
		_crsFromString(s);
		_zUnits = _inferZUnits();
	}

	CoordRef::CoordRef(const std::string& s, LinearUnit zUnits) {
		_crsFromString(s);
		setZUnits(zUnits);
	}

	CoordRef::CoordRef(const char* s) 
	{
		if (s) {
			_crsFromString(std::string(s));
		}
	}

	CoordRef::CoordRef(const char* s, LinearUnit zUnits)
	{
		if (s) {
			_crsFromString(std::string(s));
		}
		setZUnits(zUnits);
	}

	CoordRef::CoordRef(const SharedPJ& pj)
	{
		_p = pj;
		_zUnits = _inferZUnits();
	}

	CoordRef::CoordRef(const LasIO& las)
	{
		_crsFromLasIO(las);
		_zUnits = _inferZUnits();
	}

	CoordRef::CoordRef(const OGRSpatialReference* osr)
	{
		if (osr != nullptr) {
			_crsFromString(osr->exportToWkt());
			_zUnits = _inferZUnits();
		}
	}

	const std::string CoordRef::getPrettyWKT() const {
		if (isEmpty()) {
			return std::string("");
		}
		const char* wkt = proj_as_wkt(ProjContextByThread::get(), _p.get(), PJ_WKT2_2019_SIMPLIFIED, nullptr);
		std::string out{ wkt };
		return out;
	}

	const std::string CoordRef::getCompleteWKT() const
	{
		if (isEmpty()) {
			return std::string("");
		}

		//Multithreading was sometimes causing problems here despite the different proj contexts. Either a bug in proj or I'm missing something about how the functions are supposed to be used.
		//Either way, this function is called rarely enough that using a mutex to manage it doesn't really slow the code down.
		static std::mutex mut;
		std::scoped_lock lock{ mut };

		const char* wkt = proj_as_wkt(ProjContextByThread::get(), _p.get(), PJ_WKT2_2019, nullptr);
		std::string out{ wkt };
		return out;
	}

	const std::string CoordRef::getSingleLineWKT() const
	{
		if (isEmpty()) {
			return std::string("");
		}
		const char* wkt = proj_as_wkt(ProjContextByThread::get(), _p.get(), PJ_WKT1_ESRI, nullptr);
		std::string out{ wkt };
		return out;
	}

	const std::string CoordRef::getShortName() const
	{
		if (isEmpty()) {
			return "Unknown";
		}
		return proj_get_name(getPtr());
	}

	bool CoordRef::isEmpty() const {
		return _p.get() == nullptr;
	}

	bool CoordRef::isSame(const CoordRef& other) const {
		if (getPtr() == nullptr && other.getPtr() == nullptr) {
			return true;
		}
		if (getPtr() == other.getPtr()) {
			return true;
		}
		return proj_is_equivalent_to_with_ctx(ProjContextByThread::get(), _p.get(), other.getPtr(), PJ_COMP_EQUIVALENT);
	}

	bool CoordRef::isConsistentHoriz(const CoordRef& other) const {
		if (isEmpty() || other.isEmpty()) {
			return true;
		}
		if (isSame(other)) {
			return true;
		}

		// 1. check the cache. Each entry holds its own references to the two
		//    CRS objects, so the addresses used as its key cannot be freed and
		//    reused by an unrelated CRS while the entry exists (ISSUE-009: a
		//    key of bare addresses returned stale results for new objects).
		struct CacheEntry {
			bool result = false;
			SharedPJ first;
			SharedPJ second;
		};
		static std::mutex cacheMutex;
		static std::unordered_map<std::pair<const PJ*, const PJ*>, CacheEntry, PairPJHasher> cache;
		static constexpr size_t MAX_CACHE_SIZE = 1000;

		const PJ* thisPtr = _p.get();
		const PJ* otherPtr = other._p.get();
		auto key = std::make_pair(std::min(thisPtr, otherPtr), std::max(thisPtr, otherPtr));

		{
			std::scoped_lock lock{ cacheMutex };
			auto it = cache.find(key);
			if (it != cache.end()) {
				return it->second.result;
			}
		}

		// 2. compare the horizontal parts: PROJ's strict test first, then the
		//    numeric test for definitions that differ only in rounding of their
		//    parameters (ISSUE-009)
		SharedPJ thishoriz = getHorizontalCrs(_p);
		SharedPJ otherhoriz = getHorizontalCrs(other._p);
		bool result = false;
		if (thishoriz && otherhoriz) {
			result = proj_is_equivalent_to(thishoriz.get(), otherhoriz.get(), PJ_COMP_EQUIVALENT);
			if (!result) {
				result = horizontalCrsPlacePointsAlike(thishoriz, otherhoriz);
			}
		}

		// 3. store the result with references to both CRS objects
		{
			std::scoped_lock lock{ cacheMutex };
			if (cache.size() >= MAX_CACHE_SIZE) {
				cache.clear();
			}
			cache[key] = CacheEntry{ result, _p, other._p };
		}

		return result;
	}

	bool CoordRef::isConsistentZUnits(const CoordRef& other) const {
		return _zUnits.isConsistent(other.getZUnits());
	}

	bool CoordRef::isConsistent(const CoordRef& other) const {
		return isConsistentHoriz(other) && isConsistentZUnits(other);
	}

	bool CoordRef::isProjected() const {
		if (isEmpty()) {
			return true;
		}
        SharedPJ horiz = getHorizontalCrs(_p);
		if (horiz && proj_get_type(horiz.get()) == PJ_TYPE_PROJECTED_CRS) {
			return true;
        }
		return false;
	}

	std::optional<LinearUnit> CoordRef::getXYLinearUnits() const {
		if (isEmpty()) {
			return linearUnitPresets::unknownLinear;
		}
		if (!isProjected()) {
			return std::optional<LinearUnit>();
		}

		SharedPJ horiz = getHorizontalCrs(_p);
		if (!horiz) {
			return linearUnitPresets::unknownLinear;
        }

		SharedPJ cs = makeSharedPJ(proj_crs_get_coordinate_system(ProjContextByThread::get(), horiz.get()));
		if (!cs) {
			return std::optional<LinearUnit>();
		}

		double convFactor = 0;
		const char* unitName = nullptr; //I'm pretty sure the string that's being put here will be cleaned up when cs is destroyed

		proj_cs_get_axis_info(ProjContextByThread::get(), cs.get(), 0,
			nullptr, nullptr, nullptr,
			&convFactor, &unitName,
			nullptr, nullptr);
		if (unitName == nullptr) {
			return linearUnitPresets::unknownLinear;
		}
		return LinearUnit(std::string(unitName), convFactor);
	}

	//returns the Z units of the CRS
	//If there's no vertical datum, it returns a Unit object which is unknown, but has the same convfactor as the horizontal units
	const LinearUnit& CoordRef::getZUnits() const {
		return _zUnits;
	}

	void CoordRef::setZUnits(const LinearUnit& zUnits) {
		_zUnits = zUnits;
        _hashCache = std::make_shared<HashCache>(); //this object is no longer identical to anything it's copy-constructed from
	}

	CoordRef CoordRef::withAlteredLinearUnits(const LinearUnit& newUnit) const {
		if (isEmpty() || !isProjected()) {
			return *this;
		}
		std::optional<LinearUnit> current = getXYLinearUnits();
		if (current.has_value() && current->isConsistent(newUnit)) {
			return *this;
		}

		PJ* altered = proj_crs_alter_cs_linear_unit(
			ProjContextByThread::get(),
			_p.get(),
			newUnit.name().c_str(),
			newUnit.convertOneToSI(1.0),
			nullptr,
			nullptr);

		if (altered == nullptr) {
			return *this;
		}

		CoordRef result(makeSharedPJ(altered));
		result.setZUnits(_zUnits);
		return result;
	}

	bool CoordRef::hasVertDatum() const {
		return proj_get_type(_p.get()) == PJ_TYPE_COMPOUND_CRS;
	}

	std::string CoordRef::getEPSG() const {
		if (isEmpty()) {
			return "Unknown";
		}
		PJ_TYPE t = proj_get_type(_p.get());

		auto epsgFromCRS = [&](const SharedPJ& pj)->std::string {
			PJIdentifyWrapper matches{ pj };
			if (!proj_list_get_count(matches.getObjList())) {
				return "Unknown";
			}
			SharedPJ epsgcrs = makeSharedPJ(proj_list_get(ProjContextByThread::get(),matches.getObjList(),0));
			const char* code = proj_get_id_code(epsgcrs.get(), 0);
			if (code == nullptr) {
				return "Unknown";
			}
			std::string out{ code };
			return out;
		};

		if (t != PJ_TYPE_COMPOUND_CRS) {
			return epsgFromCRS(_p);
		}
		else {
			SharedPJ horiz = getSubCrs(_p, 0);
			std::string out = epsgFromCRS(horiz);
			SharedPJ vert = getSubCrs(_p, 1);
			out = out + '+' + epsgFromCRS(vert);
			return out;
		}

	}

	CoordRef CoordRef::getCleanEPSG() const
	{
		std::string epsg = getEPSG();
		std::regex horizunknown{ "Unknown.*" };
		std::regex vertunknown{ ".*Unknown" };
		//TODO: if the horizontal is Unknown, return *this
		//if the horizontal is known, clean it up and then read the units from the vertical
		if (std::regex_match(epsg, horizunknown)) {
			return *this;
		}
		else if (std::regex_match(epsg, vertunknown)) {
			SharedPJ horiz = getSubCrs(_p, 0);
			CoordRef out = CoordRef(CoordRef(horiz).getEPSG());
			LinearUnit vertUnits = getZUnits();
			out.setZUnits(vertUnits);
			return out;
		}
		else {
			LinearUnit vertUnits = getZUnits();
			CoordRef out = CoordRef(epsg);
			out.setZUnits(vertUnits);
			return out;
		}
	}

	PJ* CoordRef::getPtr() {
		return _p.get();
	}

	const PJ* CoordRef::getPtr() const {
		return _p.get();
	}

	SharedPJ& CoordRef::getSharedPtr() {
		return _p;
	}

	const SharedPJ& CoordRef::getSharedPtr() const {
		return _p;
	}

	OGRSpatialReference* CoordRef::gdalSpatialRef() const
	{
		if (!_p) {
			return nullptr;
		}
		if (_gdalCache->spatialRef) {
            return _gdalCache->spatialRef.get();
		}
        std::scoped_lock lock{ _gdalCache->mut };
		if (_gdalCache->spatialRef) {
			return _gdalCache->spatialRef.get();
        }
        std::string wkt = getCompleteWKT();
		_gdalCache->spatialRef = ogrSpatialRefFromWkt(wkt);
        return _gdalCache->spatialRef.get();
	}

	size_t CoordRef::hash() const
	{
		_updateCache();
        return _hashCache->hash;
	}

	bool CoordRef::equalForHash(const CoordRef& other) const
	{
		_updateCache();
		other._updateCache();
        return _hashCache->wkt == other._hashCache->wkt && _hashCache->zUnitName == other._hashCache->zUnitName;
	}

	void CoordRef::_crsFromString(const std::string& s) {
		if (!s.size()) {
			_p = SharedPJ();
			return;
		}
		std::ifstream ifs;
		ifs.open(s);
		if (!ifs) { //if it isn't an openable file, then we check in with proj
			if (s[0] == '+') { //only a proj-string should start with +
				_p = projCreateWrapper(s + " +type=crs"); //not all methods of producing a proj-string will have this, and it's important to make PROJ realize I'm trying to define a CRS
			}
			else if (std::isdigit(s[0])) { //likely an ill-formatted EPSG code
				_p = projCreateWrapper("EPSG:" + s);
			}
			else {
				_p = projCreateWrapper(s);
			}
		}
		ifs.close();

		if (s.size() < 4) { //not enough characters to be a filename with an extension
			throw UnableToDeduceCRSException("No extension in " + s);
		}
		std::string ext = s.substr(s.size() - 4, 4);

		if (ext == ".prj") {
			_crsFromPrj(s);
			return;
		}
		if (ext == ".las" || ext == ".laz") {
			LasIO l{ s };
			_crsFromLasIO(l);
			return;
		}

		_crsFromRaster(s);
		if (isEmpty()) {
			_crsFromVector(s);
		}

		if (isEmpty()) {
			throw UnableToDeduceCRSException("Unable to get a CRS from " + s);
		}
	}

	void CoordRef::_crsFromLasIO(const LasIO& las)
	{
		const LasVLRs& vlrs = las.vlrs;

		if (las.header.isWKT()) {
			_p = projCreateWrapper(vlrs.wkt);
			return;
		}

		if (!vlrs.gtifKeys.size()) {
			return; //las file doesn't have a defined CRS
		}

		tiffWrapper t{};
		TIFFMethod method;
		GTIFSetSimpleTagsMethods(&method);

		ST_SetKey(t.ptr, gtifKeysCode, ((int)vlrs.gtifKeys.size() * sizeof(gtifKey)) / sizeof(std::uint16_t), STT_SHORT, (void*)vlrs.gtifKeys.data());
		if (vlrs.gtifDoubleParams.size()) {
			ST_SetKey(t.ptr, gtifDoublesCode, (int)vlrs.gtifDoubleParams.size() / sizeof(double), STT_DOUBLE, (void*)vlrs.gtifDoubleParams.data());
		}
		if (vlrs.gtifAsciiParams.size()) {
			ST_SetKey(t.ptr, gtifAsciiCode, (int)vlrs.gtifAsciiParams.size(), STT_ASCII, (void*)vlrs.gtifAsciiParams.data());
		}

		gtifWrapper g{ t,&method };

		if (g.ptr == nullptr) {
			return; //we did our best
		}

		GTIFDefn defn;
		if (GTIFGetDefn(g.ptr, &defn)) {
			char* wkt = GTIFGetOGISDefn(g.ptr, &defn);
			if (wkt) {
				_p = projCreateWrapper(wkt);
				VSIFree(wkt);
			}
		}
	}

	void CoordRef::_crsFromPrj(const std::string& s)
	{
		UniqueCslString wgp = cslLoadWrapper(s);
		OGRSpatialReference osr{};
		osr.importFromESRI(wgp.get());
		if (osr.IsEmpty()) {
			throw UnableToDeduceCRSException("Failed to read CRS from " + s);
		}
		_p = sharedPJFromOSR(osr);
	}

	void CoordRef::_crsFromRaster(const std::string& s)
	{
		auto rast = rasterGDALWrapper(s);
		if (rast) {
			const char* r_crs = rast->GetProjectionRef();

			if (r_crs == nullptr) {
				_p = SharedPJ();
				return;
			}
			_p = projCreateWrapper(std::string(r_crs));
		}
	}

	void CoordRef::_crsFromVector(const std::string& s)
	{
		auto vect = vectorGDALWrapper(s);
		if (vect) {
			OGRLayer* layer = vect->GetLayer(0);
			const OGRSpatialReference* osr = layer->GetSpatialRef();
			_p = sharedPJFromOSR(*osr);
		}
	}

	LinearUnit CoordRef::_inferZUnits() {
		if (isEmpty()) {
			return linearUnitPresets::unknownLinear;
		}
		PJ_TYPE t = proj_get_type(_p.get());
		if (t != PJ_TYPE_COMPOUND_CRS) {
			std::optional<LinearUnit> u = getXYLinearUnits();
			return u.value_or(linearUnitPresets::unknownLinear);
		}
		SharedPJ vert = getSubCrs(_p, 1);
		SharedPJ cs = makeSharedPJ(
			proj_crs_get_coordinate_system(ProjContextByThread::get(), vert.get())
		);
		double convFactor = 0;
		const char* unitName = nullptr; //I'm pretty sure the string that's being put here will be cleaned up when cs is destroyed
		proj_cs_get_axis_info(ProjContextByThread::get(), cs.get(), 0,
			nullptr, nullptr, nullptr,
			&convFactor, &unitName,
			nullptr, nullptr);
		return LinearUnit(std::string(unitName), convFactor);
	}

	void CoordRef::_updateCache() const
	{
		if (!_hashCache) {
			_hashCache = std::make_shared<HashCache>();
        }
		if (_hashCache->valid) {
			return;
        }
        std::scoped_lock lock{ _hashCache->mut };
		if (_hashCache->valid) {
			return;
		}
        _hashCache->wkt = getCompleteWKT();
        _hashCache->zUnitName = _zUnits.name() + "|" + std::to_string(_zUnits.convertOneFromThis(1, linearUnitPresets::meter));
        _hashCache->hash = std::hash<std::string>()(_hashCache->wkt + _hashCache->zUnitName);
        _hashCache->valid = true;
	}

	bool CoordRefComparator::operator()(const CoordRef& a, const CoordRef& b) const
	{
        return a.equalForHash(b);
	}

	size_t CoordRefHasher::operator()(const CoordRef& a) const
	{
        return a.hash();
	}

}