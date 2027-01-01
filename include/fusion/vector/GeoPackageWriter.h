#ifndef FUSION_VECTOR_GEOPACKAGEWRITER_H
#define FUSION_VECTOR_GEOPACKAGEWRITER_H

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <variant>
#include <vector>

// Writes points, lines, and polygons to a GeoPackage (.gpkg), the single-file
// vector format QGIS, ArcGIS, R's sf, and GDAL all read.
//
//   GeoPackageWriter writer;
//   std::string error;
//   if (!writer.Open("trees.gpkg", error)) { ... }
//   int tops = writer.AddLayer("tree_points", GeometryType::Point,
//                              {{"tree_id", FieldType::Integer64}, {"height", FieldType::Real}},
//                              projectionWKT, error);
//   int crowns = writer.AddLayer("crowns", GeometryType::MultiPolygon, {...}, projectionWKT, error);
//   writer.AddPoint(tops, x, y, {int64_t(7), 31.2});
//   writer.AddPolygon(crowns, {ring, {}}, {...});
//   if (!writer.Close(error)) { ... }
//
// Everything is written to "<name>.partial.gpkg" beside the output and given
// its final name by Close(), so a run that stops part way never leaves a file
// that looks finished. A writer destroyed without a successful Close() removes
// its partial file and leaves any earlier output as it was.
//
// One writer is used from one thread at a time.

namespace fusion::vector {

enum class GeometryType { Point, MultiLineString, Polygon, MultiPolygon };

enum class FieldType { Integer, Integer64, Real, Text };

struct FieldDef {
    std::string name;
    FieldType type{FieldType::Real};
};

// One attribute value. std::monostate writes an empty (NULL) value. Whole
// numbers must be given as int64_t, for Integer and Integer64 fields alike.
using FieldValue = std::variant<std::monostate, int64_t, double, std::string>;

struct Vertex {
    double x{0.0};
    double y{0.0};
};

// Vertices of a line, or of a polygon ring. A ring may repeat its first
// vertex at the end or not; the writer closes it.
using VertexList = std::vector<Vertex>;

struct Polygon {
    VertexList outer;
    std::vector<VertexList> holes;
};

class GeoPackageWriter {
public:
    GeoPackageWriter();
    ~GeoPackageWriter();

    GeoPackageWriter(const GeoPackageWriter&) = delete;
    GeoPackageWriter& operator=(const GeoPackageWriter&) = delete;

    // Starts a new file. Returns false, with error saying why, when the file
    // cannot be created (for example when this GDAL has no GeoPackage driver).
    bool Open(const std::filesystem::path& outputPath, std::string& error);

    // Adds a layer and returns its number, or -1 with error filled in.
    // projectionWKT may be empty (the layer then declares no CRS).
    int AddLayer(const std::string& name, GeometryType type, const std::vector<FieldDef>& fields,
                 const std::string& projectionWKT, std::string& error);

    // Each Add function writes one feature. values holds one entry per field,
    // in the order given to AddLayer. Returns false when the layer number,
    // the geometry type, or the number of values does not match, or the
    // feature cannot be written; Close() then also fails.
    bool AddPoint(int layer, double x, double y, const std::vector<FieldValue>& values);

    // Lines with fewer than two vertices are left out. With none left, the
    // feature is written with its attributes and an empty (NULL) geometry.
    bool AddMultiLine(int layer, const std::vector<VertexList>& lines, const std::vector<FieldValue>& values);

    // A polygon layer takes one polygon. A multipolygon layer takes either
    // call; AddPolygon then writes a multipolygon with one part. Rings with
    // fewer than three different vertices are left out.
    bool AddPolygon(int layer, const Polygon& polygon, const std::vector<FieldValue>& values);
    bool AddMultiPolygon(int layer, const std::vector<Polygon>& polygons, const std::vector<FieldValue>& values);

    // Finishes the file and gives it its final name, replacing an existing
    // file of that name. Returns false, with error saying why, when any
    // feature failed to write or the file cannot be finished.
    bool Close(std::string& error);

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fusion::vector

#endif // FUSION_VECTOR_GEOPACKAGEWRITER_H
