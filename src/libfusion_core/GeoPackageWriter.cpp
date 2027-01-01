#include "fusion/vector/GeoPackageWriter.h"

#include "fusion/raster/GDALRaster.h"

#include <cpl_conv.h>
#include <cpl_error.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <system_error>

namespace fusion::vector {

namespace {

// Features written between commits. One commit per feature would be hundreds
// of times slower, and one commit for the whole file would let SQLite's
// rollback file grow without limit.
constexpr int64_t kFeaturesPerCommit = 100000;

OGRwkbGeometryType ToOgrType(GeometryType type) {
    switch (type) {
        case GeometryType::Point: return wkbPoint;
        case GeometryType::MultiLineString: return wkbMultiLineString;
        case GeometryType::Polygon: return wkbPolygon;
        case GeometryType::MultiPolygon: return wkbMultiPolygon;
    }
    return wkbUnknown;
}

OGRFieldType ToOgrType(FieldType type) {
    switch (type) {
        case FieldType::Integer: return OFTInteger;
        case FieldType::Integer64: return OFTInteger64;
        case FieldType::Real: return OFTReal;
        case FieldType::Text: return OFTString;
    }
    return OFTString;
}

// What GDAL said about the last failure, or a general phrase when it said nothing.
std::string LastGdalMessage() {
    std::string message = CPLGetLastErrorMsg();
    return message.empty() ? std::string("GDAL gave no reason") : message;
}

// Fills an OGR ring, closed. Returns false when the ring has fewer than
// three vertices, not counting a repeated first vertex.
bool FillRing(const VertexList& vertices, OGRLinearRing& ring) {
    size_t count = vertices.size();
    if (count > 1 && vertices.front().x == vertices.back().x && vertices.front().y == vertices.back().y) {
        --count;
    }
    if (count < 3) {
        return false;
    }
    for (size_t vertex_i = 0; vertex_i < count; ++vertex_i) {
        ring.addPoint(vertices[vertex_i].x, vertices[vertex_i].y);
    }
    ring.addPoint(vertices[0].x, vertices[0].y);
    return true;
}

bool FillPolygon(const Polygon& polygon, OGRPolygon& ogrPolygon) {
    OGRLinearRing outer;
    if (!FillRing(polygon.outer, outer)) {
        return false;
    }
    ogrPolygon.addRing(&outer);
    for (const VertexList& holeVertices : polygon.holes) {
        OGRLinearRing hole;
        if (FillRing(holeVertices, hole)) {
            ogrPolygon.addRing(&hole);
        }
    }
    return true;
}

} // namespace

class GeoPackageWriter::Impl {
public:
    struct LayerEntry {
        OGRLayer* layer{nullptr};
        GeometryType type{GeometryType::Point};
        size_t numFields{0};
    };

    GDALDataset* dataset{nullptr};
    std::filesystem::path outputPath;
    std::filesystem::path partialPath;
    std::vector<LayerEntry> layers;
    std::string firstError;
    int64_t uncommitted{0};
    bool inTransaction{false};

    void NoteError(const std::string& text) {
        if (firstError.empty()) {
            firstError = text;
        }
    }

    // Removes the partial file and the side files SQLite may keep next to it.
    void RemovePartial() {
        if (partialPath.empty()) {
            return;
        }
        for (const char* suffix : {"", "-journal", "-wal", "-shm"}) {
            std::error_code ignored;
            std::filesystem::path sideFile = partialPath;
            sideFile += suffix;
            std::filesystem::remove(sideFile, ignored);
        }
    }

    void Discard() {
        if (dataset != nullptr) {
            CPLPushErrorHandler(CPLQuietErrorHandler);
            if (inTransaction) {
                dataset->RollbackTransaction();
            }
            GDALClose(dataset);
            CPLPopErrorHandler();
            dataset = nullptr;
            inTransaction = false;
            RemovePartial();
        }
        layers.clear();
    }

    LayerEntry* FindLayer(int layer, size_t numValues) {
        if (dataset == nullptr || layer < 0 || static_cast<size_t>(layer) >= layers.size()) {
            NoteError("a feature was given for a layer that does not exist");
            return nullptr;
        }
        LayerEntry& entry = layers[static_cast<size_t>(layer)];
        if (entry.numFields != numValues) {
            NoteError("a feature for layer '" + std::string(entry.layer->GetName()) + "' has "
                      + std::to_string(numValues) + " values, but the layer has " + std::to_string(entry.numFields) + " fields");
            return nullptr;
        }
        return &entry;
    }

    bool WriteFeature(LayerEntry& entry, const OGRGeometry* geometry, const std::vector<FieldValue>& values) {
        // 1. open a transaction when none is open
        if (!inTransaction) {
            inTransaction = dataset->StartTransaction() == OGRERR_NONE;
        }

        // 2. attributes and geometry
        OGRFeature feature(entry.layer->GetLayerDefn());
        for (size_t field_i = 0; field_i < values.size(); ++field_i) {
            int index = static_cast<int>(field_i);
            const FieldValue& value = values[field_i];
            if (std::holds_alternative<int64_t>(value)) {
                feature.SetField(index, static_cast<GIntBig>(std::get<int64_t>(value)));
            }else if (std::holds_alternative<double>(value)) {
                feature.SetField(index, std::get<double>(value));
            }else if (std::holds_alternative<std::string>(value)) {
                feature.SetField(index, std::get<std::string>(value).c_str());
            }else{
                feature.SetFieldNull(index);
            }
        }
        if (geometry != nullptr) {
            feature.SetGeometry(geometry);
        }

        // 3. write it, and commit now and then
        CPLErrorReset();
        if (entry.layer->CreateFeature(&feature) != OGRERR_NONE) {
            NoteError("could not write a feature: " + LastGdalMessage());
            return false;
        }
        ++uncommitted;
        if (inTransaction && uncommitted >= kFeaturesPerCommit) {
            uncommitted = 0;
            inTransaction = false;
            if (dataset->CommitTransaction() != OGRERR_NONE) {
                NoteError("could not save features: " + LastGdalMessage());
                return false;
            }
        }
        return true;
    }
};

GeoPackageWriter::GeoPackageWriter() : m_impl(std::make_unique<Impl>()) {}

GeoPackageWriter::~GeoPackageWriter() {
    m_impl->Discard();
}

bool GeoPackageWriter::Open(const std::filesystem::path& outputPath, std::string& error) {
    error.clear();
    m_impl->Discard();
    m_impl->firstError.clear();

    // 1. find the driver
    //  - making a GDALRaster registers GDAL's drivers and points PROJ at the
    //    proj.db beside the program, once per process
    fusion::raster::GDALRaster registerDrivers;
    GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GPKG");
    if (driver == nullptr) {
        error = "this build of GDAL has no GeoPackage driver; rebuild it with build_gdal_minimal.ps1";
        return false;
    }

    // 2. the partial file sits beside the output, so the final rename stays on one disk
    m_impl->outputPath = outputPath;
    m_impl->partialPath = outputPath;
    m_impl->partialPath.replace_extension(".partial.gpkg");
    if (outputPath.has_parent_path()) {
        std::error_code folderError;
        std::filesystem::create_directories(outputPath.parent_path(), folderError);
    }
    m_impl->RemovePartial();

    // 3. create it
    CPLErrorReset();
    m_impl->dataset = driver->Create(m_impl->partialPath.string().c_str(), 0, 0, 0, GDT_Unknown, nullptr);
    if (m_impl->dataset == nullptr) {
        error = "could not create " + m_impl->partialPath.string() + ": " + LastGdalMessage();
        return false;
    }
    return true;
}

int GeoPackageWriter::AddLayer(const std::string& name, GeometryType type, const std::vector<FieldDef>& fields,
                               const std::string& projectionWKT, std::string& error) {
    error.clear();
    if (m_impl->dataset == nullptr) {
        error = "the GeoPackage is not open";
        return -1;
    }

    // 1. save features written so far; a layer is created outside a transaction
    if (m_impl->inTransaction) {
        m_impl->inTransaction = false;
        m_impl->uncommitted = 0;
        if (m_impl->dataset->CommitTransaction() != OGRERR_NONE) {
            error = "could not save features: " + LastGdalMessage();
            m_impl->NoteError(error);
            return -1;
        }
    }

    // 2. the CRS, with x before y whatever the authority's own axis order is
    OGRSpatialReference crs;
    bool hasCrs = false;
    if (!projectionWKT.empty()) {
        if (crs.importFromWkt(projectionWKT.c_str()) != OGRERR_NONE) {
            error = "the coordinate system of layer '" + name + "' could not be read";
            m_impl->NoteError(error);
            return -1;
        }
        crs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        hasCrs = true;
    }

    // 3. the layer and its fields
    CPLErrorReset();
    OGRLayer* layer = m_impl->dataset->CreateLayer(name.c_str(), hasCrs ? &crs : nullptr, ToOgrType(type), nullptr);
    if (layer == nullptr) {
        error = "could not create layer '" + name + "': " + LastGdalMessage();
        m_impl->NoteError(error);
        return -1;
    }
    for (const FieldDef& field : fields) {
        OGRFieldDefn definition(field.name.c_str(), ToOgrType(field.type));
        if (layer->CreateField(&definition) != OGRERR_NONE) {
            error = "could not create field '" + field.name + "' in layer '" + name + "': " + LastGdalMessage();
            m_impl->NoteError(error);
            return -1;
        }
    }
    Impl::LayerEntry entry;
    entry.layer = layer;
    entry.type = type;
    entry.numFields = fields.size();
    m_impl->layers.push_back(entry);
    return static_cast<int>(m_impl->layers.size()) - 1;
}

bool GeoPackageWriter::AddPoint(int layer, double x, double y, const std::vector<FieldValue>& values) {
    Impl::LayerEntry* entry = m_impl->FindLayer(layer, values.size());
    if (entry == nullptr) {
        return false;
    }
    if (entry->type != GeometryType::Point) {
        m_impl->NoteError("a point was given for a layer of another geometry type");
        return false;
    }
    OGRPoint point(x, y);
    return m_impl->WriteFeature(*entry, &point, values);
}

bool GeoPackageWriter::AddMultiLine(int layer, const std::vector<VertexList>& lines, const std::vector<FieldValue>& values) {
    Impl::LayerEntry* entry = m_impl->FindLayer(layer, values.size());
    if (entry == nullptr) {
        return false;
    }
    if (entry->type != GeometryType::MultiLineString) {
        m_impl->NoteError("a line was given for a layer of another geometry type");
        return false;
    }
    OGRMultiLineString multiLine;
    for (const VertexList& vertices : lines) {
        if (vertices.size() < 2) {
            continue;
        }
        OGRLineString line;
        for (const Vertex& vertex : vertices) {
            line.addPoint(vertex.x, vertex.y);
        }
        multiLine.addGeometry(&line);
    }
    const OGRGeometry* geometry = multiLine.getNumGeometries() > 0 ? &multiLine : nullptr;
    return m_impl->WriteFeature(*entry, geometry, values);
}

bool GeoPackageWriter::AddPolygon(int layer, const Polygon& polygon, const std::vector<FieldValue>& values) {
    Impl::LayerEntry* entry = m_impl->FindLayer(layer, values.size());
    if (entry == nullptr) {
        return false;
    }
    if (entry->type == GeometryType::MultiPolygon) {
        return AddMultiPolygon(layer, {polygon}, values);
    }
    if (entry->type != GeometryType::Polygon) {
        m_impl->NoteError("a polygon was given for a layer of another geometry type");
        return false;
    }
    OGRPolygon ogrPolygon;
    bool hasGeometry = FillPolygon(polygon, ogrPolygon);
    return m_impl->WriteFeature(*entry, hasGeometry ? &ogrPolygon : nullptr, values);
}

bool GeoPackageWriter::AddMultiPolygon(int layer, const std::vector<Polygon>& polygons, const std::vector<FieldValue>& values) {
    Impl::LayerEntry* entry = m_impl->FindLayer(layer, values.size());
    if (entry == nullptr) {
        return false;
    }
    if (entry->type != GeometryType::MultiPolygon) {
        m_impl->NoteError("a multipolygon was given for a layer of another geometry type");
        return false;
    }
    OGRMultiPolygon multiPolygon;
    for (const Polygon& polygon : polygons) {
        OGRPolygon ogrPolygon;
        if (FillPolygon(polygon, ogrPolygon)) {
            multiPolygon.addGeometry(&ogrPolygon);
        }
    }
    const OGRGeometry* geometry = multiPolygon.getNumGeometries() > 0 ? &multiPolygon : nullptr;
    return m_impl->WriteFeature(*entry, geometry, values);
}

bool GeoPackageWriter::Close(std::string& error) {
    error.clear();
    if (m_impl->dataset == nullptr) {
        error = m_impl->firstError.empty() ? std::string("the GeoPackage is not open") : m_impl->firstError;
        return false;
    }

    // 1. an earlier failure means the file is incomplete, so it is discarded
    if (!m_impl->firstError.empty()) {
        error = m_impl->firstError;
        m_impl->Discard();
        return false;
    }

    // 2. save the last features and close (the spatial indexes are built here)
    CPLErrorReset();
    if (m_impl->inTransaction) {
        m_impl->inTransaction = false;
        if (m_impl->dataset->CommitTransaction() != OGRERR_NONE) {
            error = "could not save features: " + LastGdalMessage();
            m_impl->Discard();
            return false;
        }
    }
    CPLErr closed = GDALClose(m_impl->dataset);
    m_impl->dataset = nullptr;
    m_impl->layers.clear();
    if (closed != CE_None) {
        error = "could not finish " + m_impl->partialPath.string() + ": " + LastGdalMessage();
        m_impl->RemovePartial();
        return false;
    }

    // 3. give it its final name
    std::error_code renameError;
    std::filesystem::rename(m_impl->partialPath, m_impl->outputPath, renameError);
    if (renameError) {
        error = "could not rename " + m_impl->partialPath.string() + " to " + m_impl->outputPath.string() + ": "
                + renameError.message() + " (is the file open in another program?)";
        return false;
    }
    return true;
}

} // namespace fusion::vector
