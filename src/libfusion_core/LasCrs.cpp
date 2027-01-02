#include "fusion/crs/LasCrs.h"

#include <cstdint>
#include <map>
#include <vector>

namespace fusion::crs {

namespace {

// GeoTIFF key ids used here
constexpr uint16_t kGeographicTypeKey = 2048;
constexpr uint16_t kProjectedCsTypeKey = 3072;
constexpr uint16_t kVerticalCsTypeKey = 4096;
constexpr uint16_t kVerticalUnitsKey = 4099;
constexpr uint16_t kModelTypeKey = 1024;

// "user defined" and "undefined" markers in GeoTIFF keys
constexpr uint16_t kUserDefined = 32767;
constexpr uint16_t kUndefined = 0;

constexpr uint16_t kModelTypeProjected = 1;

// the short (two-byte) keys of the GeoKeyDirectory record (record ID 34735)
std::map<uint16_t, uint16_t> ReadShortKeys(const fusion::lidar::LASHeaderInfo& header) {
    std::map<uint16_t, uint16_t> keys;
    for (const fusion::lidar::LASHeaderInfo::RawVLR& record : header.geoKeyVLRs) {
        if (record.recordID != 34735) {
            continue;
        }
        const std::vector<uint8_t>& bytes = record.data;
        size_t wordCount = bytes.size() / 2;
        auto word = [&](size_t word_i) -> uint16_t {
            return static_cast<uint16_t>(bytes[2 * word_i] | (bytes[2 * word_i + 1] << 8));
        };
        if (wordCount < 4) {
            return keys;
        }
        size_t keyCount = word(3);
        for (size_t key_i = 0; key_i < keyCount; ++key_i) {
            size_t first = 4 + 4 * key_i;
            if (first + 3 >= wordCount) {
                break;
            }
            uint16_t keyId = word(first);
            uint16_t tagLocation = word(first + 1);
            uint16_t value = word(first + 3);
            // a tag location of 0 means the value sits in the entry itself
            if (tagLocation == 0) {
                keys[keyId] = value;
            }
        }
        break;
    }
    return keys;
}

bool IsCode(const std::map<uint16_t, uint16_t>& keys, uint16_t keyId, uint16_t& code) {
    auto found = keys.find(keyId);
    if (found == keys.end()) {
        return false;
    }
    if (found->second == kUndefined || found->second == kUserDefined) {
        return false;
    }
    code = found->second;
    return true;
}

// EPSG unit codes that LAS files use for the vertical unit key
bool VerticalUnitFromCode(uint16_t code, LinearUnit& unit) {
    switch (code) {
        case 9001: unit = { "metre", 1.0 }; return true;
        case 9002: unit = { "foot", 0.3048 }; return true;
        case 9003: unit = { "US survey foot", 1200.0 / 3937.0 }; return true;
        default: return false;
    }
}

CoordRef CrsFromGeoKeys(const fusion::lidar::LASHeaderInfo& header, std::string& problem) {
    std::map<uint16_t, uint16_t> keys = ReadShortKeys(header);
    if (keys.empty()) {
        return CoordRef();
    }

    uint16_t projectedCode = 0;
    uint16_t geographicCode = 0;
    uint16_t verticalCode = 0;
    bool hasProjected = IsCode(keys, kProjectedCsTypeKey, projectedCode);
    bool hasGeographic = IsCode(keys, kGeographicTypeKey, geographicCode);
    bool hasVertical = IsCode(keys, kVerticalCsTypeKey, verticalCode);

    // a projected model with no EPSG code for the projection is a projection
    // defined by parameters, which is not read here
    auto modelType = keys.find(kModelTypeKey);
    bool isProjectedModel = modelType != keys.end() && modelType->second == kModelTypeProjected;

    std::string horizontalText;
    if (hasProjected) {
        horizontalText = "EPSG:" + std::to_string(projectedCode);
    } else if (hasGeographic && !isProjectedModel) {
        horizontalText = "EPSG:" + std::to_string(geographicCode);
    } else {
        problem = "the GeoTIFF keys do not give an EPSG code for the coordinate system";
        return CoordRef();
    }

    // the compound form first, then without the vertical part
    std::string error;
    CoordRef crs;
    if (hasVertical) {
        crs = CoordRef::FromText(horizontalText + "+" + std::to_string(verticalCode), error);
    }
    if (crs.IsEmpty()) {
        crs = CoordRef::FromText(horizontalText, error);
    }
    if (crs.IsEmpty()) {
        problem = "the GeoTIFF keys name a coordinate system PROJ does not know (" + horizontalText + "): " + error;
        return CoordRef();
    }

    // an explicit vertical unit key states the unit of the heights
    uint16_t unitCode = 0;
    LinearUnit unit;
    if (IsCode(keys, kVerticalUnitsKey, unitCode) && VerticalUnitFromCode(unitCode, unit)) {
        crs.SetZUnit(unit);
    }
    return crs;
}

} // namespace

CoordRef CrsFromLasHeader(const fusion::lidar::LASHeaderInfo& header, std::string& problem) {
    problem.clear();

    // 1. WKT, when the file has it
    std::string wktProblem;
    if (!header.projectionWKT.empty()) {
        std::string error;
        CoordRef fromWkt = CoordRef::FromText(header.projectionWKT, error);
        if (!fromWkt.IsEmpty()) {
            return fromWkt;
        }
        wktProblem = "the WKT in the file could not be read: " + error;
    }

    // 2. GeoTIFF keys
    std::string keyProblem;
    CoordRef fromKeys = CrsFromGeoKeys(header, keyProblem);
    if (!fromKeys.IsEmpty()) {
        return fromKeys;
    }

    // 3. nothing readable
    if (!wktProblem.empty()) {
        problem = wktProblem;
    } else if (!keyProblem.empty()) {
        problem = keyProblem;
    } else {
        problem = header.projectionProblem;
    }
    return CoordRef();
}

std::string OutputWktFromLasHeader(const fusion::lidar::LASHeaderInfo& header) {
    if (!header.projectionWKT.empty()) {
        return header.projectionWKT;
    }
    std::string ignoredProblem;
    CoordRef crs = CrsFromLasHeader(header, ignoredProblem);
    return crs.IsEmpty() ? std::string() : crs.WKT();
}

CoordRef CrsFromLasFile(const std::filesystem::path& path, std::string& problem) {
    problem.clear();
    fusion::lidar::LASReader reader;
    if (!reader.Open(path)) {
        problem = "could not open " + path.string();
        return CoordRef();
    }
    return CrsFromLasHeader(reader.GetHeader(), problem);
}

} // namespace fusion::crs
