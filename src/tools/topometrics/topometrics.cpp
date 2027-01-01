// topometrics.cpp : Terrain products (slope, aspect, curvature, solar
// radiation, ruggedness, topographic position) from a ground elevation raster
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/metrics/TerrainMetrics.h"
#include "fusion/raster/CellGrid.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/SurfaceReader.h"
#include "fusion/table/TableWriter.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using fusion::metrics::TerrainProduct;

constexpr float kOutNoData = -9999.0f;

// One output band
struct ProductBand {
    TerrainProduct product;
    double radius{0.0};   // topographic position only
    std::string name;
};

// The words /metrics takes, in the order "all" writes them
const std::vector<std::pair<std::string, TerrainProduct>>& ProductWords() {
    static const std::vector<std::pair<std::string, TerrainProduct>> words = {
        {"elevation", TerrainProduct::MeanElevation},
        {"slope", TerrainProduct::Slope},
        {"aspect", TerrainProduct::Aspect},
        {"curvature", TerrainProduct::Curvature},
        {"profile", TerrainProduct::ProfileCurvature},
        {"plan", TerrainProduct::PlanCurvature},
        {"sri", TerrainProduct::SolarRadiationIndex},
        {"tri", TerrainProduct::TopoRuggednessIndex},
        {"tpi", TerrainProduct::TopoPositionIndex}
    };
    return words;
}

std::vector<std::string> SplitList(const std::string& text) {
    std::vector<std::string> items;
    std::stringstream stream(text);
    std::string item;
    while (std::getline(stream, item, ',')) {
        item.erase(std::remove(item.begin(), item.end(), ' '), item.end());
        if (!item.empty()) {
            items.push_back(item);
        }
    }
    return items;
}

// 500 as "500" and 12.5 as "12.5"
std::string NumberText(double value) {
    std::ostringstream text;
    text.precision(12);
    text << value;
    return text.str();
}

// The output bands for /metrics, /tpiradius and /angle. Returns false with a
// message in error when a word or number is not understood.
bool ListBands(const std::string& metricsText, const std::vector<double>& radii, bool useRadians,
               std::vector<ProductBand>& bands, std::string& error) {
    // 1. the products asked for, each once
    std::vector<TerrainProduct> products;
    for (std::string word : SplitList(metricsText)) {
        std::transform(word.begin(), word.end(), word.begin(), ::tolower);
        bool is_known = false;
        for (const auto& [name, product] : ProductWords()) {
            if (word == name || word == "all") {
                is_known = true;
                if (std::find(products.begin(), products.end(), product) == products.end()) {
                    products.push_back(product);
                }
            }
        }
        if (!is_known) {
            error = "/metrics does not know \"" + word + "\"; use all, or any of elevation, slope, aspect, curvature, profile, plan, sri, tri, tpi";
            return false;
        }
    }
    if (products.empty()) {
        error = "/metrics is empty";
        return false;
    }

    // 2. the name of each band
    const std::string angleUnit = useRadians ? "radians" : "degrees";
    const std::map<TerrainProduct, std::string> names = {
        {TerrainProduct::MeanElevation, "mean_elevation"},
        {TerrainProduct::Slope, "slope_" + angleUnit},
        {TerrainProduct::Aspect, "aspect_" + angleUnit},
        {TerrainProduct::Curvature, "curvature"},
        {TerrainProduct::ProfileCurvature, "profile_curvature"},
        {TerrainProduct::PlanCurvature, "plan_curvature"},
        {TerrainProduct::SolarRadiationIndex, "solar_radiation_index"},
        {TerrainProduct::TopoRuggednessIndex, "topo_ruggedness_index"}
    };
    for (TerrainProduct product : products) {
        if (product == TerrainProduct::TopoPositionIndex) {
            for (double radius : radii) {
                bands.push_back(ProductBand{product, radius, "topo_position_index_" + NumberText(radius)});
            }
        }else {
            bands.push_back(ProductBand{product, 0.0, names.at(product)});
        }
    }
    return true;
}

// Computes the bands one at a time and writes each. Only a table needs all of
// them at once, so without one a single band is in memory.
template <class T>
int WriteProducts(const fusion::metrics::ElevationGrid<T>& grid, const std::vector<ProductBand>& bands,
                  fusion::metrics::TerrainOptions options, const std::string& projectionWKT,
                  const std::optional<std::filesystem::path>& rasterPath, const std::optional<std::filesystem::path>& tablePath) {
    double geotransform[6] = {grid.minX, grid.cellWidth, 0.0, grid.maxY, 0.0, -grid.cellHeight};

    // 1. the output raster
    fusion::raster::GDALRaster outRaster;
    if (rasterPath && !outRaster.Create(*rasterPath, grid.cols, grid.rows, static_cast<int>(bands.size()), "Float32", "GTiff",
                                        projectionWKT, geotransform, kOutNoData)) {
        std::cerr << "Error: could not create " << rasterPath->string() << "\n";
        return 1;
    }

    // 2. each band
    std::vector<std::vector<float>> tableColumns;
    for (size_t band_i = 0; band_i < bands.size(); ++band_i) {
        options.positionRadius = bands[band_i].radius;
        std::vector<float> values = fusion::metrics::ComputeTerrainProduct(grid, bands[band_i].product, options);
        if (rasterPath) {
            int bandNumber = static_cast<int>(band_i) + 1;
            outRaster.SetBandDescription(bandNumber, bands[band_i].name);
            if (!outRaster.WriteBandData(bandNumber, values)) {
                std::cerr << "Error: could not write band " << bands[band_i].name << "\n";
                return 1;
            }
        }
        if (tablePath) {
            tableColumns.push_back(std::move(values));
        }
    }
    if (rasterPath) {
        outRaster.Close();
        std::cout << "[TopoMetrics] Output multi-band terrain GeoTIFF: " << rasterPath->string() << "\n";
    }

    // 3. the table
    if (tablePath) {
        std::vector<fusion::table::BandDef> bandDefs;
        for (size_t band_i = 0; band_i < bands.size(); ++band_i) {
            bandDefs.push_back({bands[band_i].name, &tableColumns[band_i]});
        }
        if (!fusion::table::WriteGridTable(*tablePath, grid.cols, grid.rows, geotransform, bandDefs, kOutNoData)) {
            return 1;
        }
        std::cout << "[TopoMetrics] Successfully output table: " << tablePath->string() << "\n";
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    // 1. options
    fusion::cli::ArgumentParser parser("topometrics", "Computes terrain products (slope, aspect, curvature, solar radiation index, ruggedness, topographic position, mean elevation) from a ground elevation raster");
    parser.SetPositionalArgsUsage("<input_dem.tif>");
    parser.AddOption("output", "Output multi-band GeoTIFF raster path", "topo_metrics.tif");
    parser.AddOption("output-table", "Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely");
    parser.AddFlag("noraster", "Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output");
    parser.AddOption("metrics", "Comma-separated products to write, one band each: elevation, slope, aspect, curvature, profile (profile curvature), plan (plan curvature), sri (solar radiation index), tri (topographic ruggedness index), tpi (topographic position index), or all", "slope,aspect");
    parser.AddOption("angle", "Unit of the slope and aspect bands, degrees or radians", "degrees");
    parser.AddOption("tpiradius", "Comma-separated radii of the topographic position index, one band each, in the horizontal units of the output coordinate system; left out, 500,1000,2000 in meters or 1320,2640,5280 in feet");
    parser.AddOption("threads", "Number of threads used to convert the raster and compute the products", "4");
    fusion::raster::CellGridOptions::RegisterOptions(parser,
        "Output cell size in the horizontal units of the output coordinate system; the ground raster is averaged to these cells before any product is computed, and left out, products are computed at the raster's own resolution");
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::raster::RegisterRasterCrsOptions(parser);

    if (!parser.Parse(argc, argv)) {
        return 0;
    }

    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input DEM GeoTIFF raster file is required.\n";
        parser.PrintHelp();
        return 1;
    }

    bool noRaster = parser.HasFlag("noraster");
    bool wantTable = parser.WasExplicit("output-table");
    if (noRaster && !wantTable) {
        std::cerr << "Error: /noraster requires /output-table:<path> -- a run must produce at least one output.\n";
        return 1;
    }

    std::string error;
    fusion::raster::SurfaceReader::Options readOptions;
    fusion::raster::CellGridOptions gridOptions;
    if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)
        || !fusion::raster::CellGridOptions::FromParser(parser, gridOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }

    std::string angleText = parser.GetOption("angle").value_or("degrees");
    std::transform(angleText.begin(), angleText.end(), angleText.begin(), ::tolower);
    if (angleText != "degrees" && angleText != "radians") {
        std::cerr << "Error: /angle must be degrees or radians.\n";
        return 1;
    }
    fusion::metrics::TerrainOptions terrainOptions;
    terrainOptions.useRadians = angleText == "radians";
    terrainOptions.outNoData = kOutNoData;

    std::vector<double> radii;
    try {
        for (const std::string& radiusText : SplitList(parser.GetOption("tpiradius").value_or(""))) {
            double radius = std::stod(radiusText);
            if (!(radius > 0.0)) {
                throw std::invalid_argument("radius");
            }
            if (std::find(radii.begin(), radii.end(), radius) == radii.end()) {
                radii.push_back(radius);
            }
        }
        readOptions.numThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
        readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
    } catch (const std::exception&) {
        std::cerr << "Error: /tpiradius values must be numbers above 0, and /threads, /zmult and /zshift must be numbers.\n";
        return 1;
    }
    terrainOptions.numThreads = readOptions.numThreads;

    // 2. open the ground raster in the output coordinate system
    fusion::raster::SurfaceReader ground;
    if (!ground.Open(posArgs[0], readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    ground.PrintMessages("[TopoMetrics]");
    const fusion::raster::RasterInfo& info = ground.GetInfo();
    const fusion::crs::CoordRef& crs = ground.GetCrs();
    if (!crs.IsEmpty() && !crs.IsProjected()) {
        std::cerr << "Warning: the raster is in degrees (" << crs.Name()
                  << "), so products that compare heights with distances are not meaningful; give /outcrs a projected system.\n";
    }

    // 3. the products and their bands
    if (radii.empty()) {
        auto unit = crs.XYUnit();
        bool is_feet = unit && unit->IsKnown() && unit->metersPerUnit < 0.5;
        radii = is_feet ? std::vector<double>{1320.0, 2640.0, 5280.0} : std::vector<double>{500.0, 1000.0, 2000.0};
    }
    std::vector<ProductBand> bands;
    if (!ListBands(parser.GetOption("metrics").value_or("slope,aspect"), radii, terrainOptions.useRadians, bands, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    bool needs_latitude = std::any_of(bands.begin(), bands.end(), [](const ProductBand& band) {
        return band.product == TerrainProduct::SolarRadiationIndex;
    });
    if (needs_latitude) {
        if (crs.IsEmpty()) {
            std::cerr << "Error: the solar radiation index needs the latitude, but the raster declares no coordinate system; give /incrs, or leave sri out of /metrics.\n";
            return 1;
        }
        fusion::crs::CoordRef latLon = fusion::crs::CoordRef::FromText("EPSG:4326", error);
        const fusion::crs::CoordTransform& toLatLon = fusion::crs::CoordTransform::Get(crs, latLon);
        if (!toLatLon.IsValid()) {
            std::cerr << "Error: the latitude could not be found: " << toLatLon.Error() << "\n";
            return 1;
        }
        terrainOptions.toLatLon = &toLatLon;
    }

    std::optional<std::filesystem::path> rasterPath;
    std::optional<std::filesystem::path> tablePath;
    if (!noRaster) {
        rasterPath = parser.GetOption("output").value_or("topo_metrics.tif");
    }
    if (wantTable) {
        tablePath = *parser.GetOption("output-table");
    }

    // 4. average to the output cells first, when larger cells are asked for
    if (gridOptions.IsGiven()) {
        fusion::raster::CellGrid cells;
        if (!gridOptions.BuildGrid(ground, cells, error)) {
            std::cerr << "Error: " << error << "\n";
            return 1;
        }
        std::cout << "[TopoMetrics] Averaging " << info.width << "x" << info.height << " pixels to " << cells.cols << "x"
                  << cells.rows << " cells of " << cells.cellSize << ", then computing " << bands.size() << " band(s)\n";
        std::vector<double> meanElevation;
        if (!fusion::raster::AggregateMean(ground, cells, kOutNoData, meanElevation)) {
            std::cerr << "Error: Failed to read DEM band data.\n";
            return 1;
        }
        fusion::metrics::ElevationGrid<double> grid;
        grid.elevation = &meanElevation;
        grid.cols = cells.cols;
        grid.rows = cells.rows;
        grid.minX = cells.minX;
        grid.maxY = cells.maxY;
        grid.cellWidth = cells.cellSize;
        grid.cellHeight = cells.cellSize;
        grid.noData = kOutNoData;
        return WriteProducts(grid, bands, terrainOptions, info.projectionWKT, rasterPath, tablePath);
    }

    // 5. otherwise use the raster's own cells
    std::vector<float> elevation;
    if (!ground.ReadAll(elevation)) {
        std::cerr << "Error: Failed to read DEM band data.\n";
        return 1;
    }
    fusion::metrics::ElevationGrid<float> grid;
    grid.elevation = &elevation;
    grid.cols = info.width;
    grid.rows = info.height;
    grid.minX = info.minX;
    grid.maxY = info.maxY;
    grid.cellWidth = std::abs(info.pixelWidth);
    grid.cellHeight = std::abs(info.pixelHeight);
    if (std::abs(grid.cellHeight - grid.cellWidth) < 1e-6 * grid.cellWidth) {
        // sizes that differ only by rounding count as square
        grid.cellHeight = grid.cellWidth;
    }
    grid.noData = ground.NoData();
    std::cout << "[TopoMetrics] Computing " << bands.size() << " band(s) (" << grid.cols << "x" << grid.rows
              << ")... Cell size: " << grid.cellWidth << "\n";
    return WriteProducts(grid, bands, terrainOptions, info.projectionWKT, rasterPath, tablePath);
}
