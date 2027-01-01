#include "fusion/acquisition/PointFileRun.h"

#include "fusion/crs/LasCrs.h"
#include "fusion/lidar/InputResolver.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>

namespace fusion::acquisition {

void RunOptions::Register(fusion::cli::ArgumentParser& parser) {
    fusion::lidar::PointFilter::RegisterOptions(parser);
    fusion::cli::CrsOptions::RegisterOptions(parser);
    parser.AddOption("extent",
        "Use only points inside LLX,LLY,URX,URY, in the coordinates and units of the output coordinate system; omit it to use everything the input files cover");
    parser.AddOption("threads", "Number of worker threads, each reading one file at a time; results do not depend on it", "4");
}

bool ReadNumberOption(const fusion::cli::ArgumentParser& parser, const std::string& name, double& value, std::string& error) {
    std::optional<std::string> text = parser.GetOption(name);
    if (!text.has_value()) {
        return true;
    }
    size_t numUsed = 0;
    bool isNumber = true;
    double number = 0.0;
    try {
        number = std::stod(*text, &numUsed);
    } catch (const std::exception&) {
        isNumber = false;
    }
    if (!isNumber || numUsed != text->size() || !std::isfinite(number)) {
        error = "/" + name + ":" + *text + " is not a number";
        return false;
    }
    value = number;
    return true;
}

bool RunOptions::FromParser(const fusion::cli::ArgumentParser& parser, RunOptions& options, std::string& error) {
    options = RunOptions();

    // 1. the inputs; a path that does not exist is a mistake, not an empty input
    options.inputs = parser.GetPositionalArgs();
    if (options.inputs.empty()) {
        error = "an input LAS/LAZ file or folder is required";
        return false;
    }
    for (const std::string& input : options.inputs) {
        std::error_code pathError;
        if (!std::filesystem::exists(input, pathError)) {
            error = "input '" + input + "' does not exist";
            return false;
        }
    }

    // 2. coordinate systems and point filter
    if (!fusion::cli::CrsOptions::FromParser(parser, options.crs, error)) {
        return false;
    }
    options.filter = fusion::lidar::PointFilter::FromParser(parser);

    // 3. the extent
    if (auto text = parser.GetOption("extent")) {
        std::stringstream stream(*text);
        char comma1 = 0, comma2 = 0, comma3 = 0;
        stream >> options.extent.minX >> comma1 >> options.extent.minY >> comma2 >> options.extent.maxX >> comma3 >> options.extent.maxY;
        bool isReadable = !stream.fail() && comma1 == ',' && comma2 == ',' && comma3 == ',';
        if (!isReadable || options.extent.maxX <= options.extent.minX || options.extent.maxY <= options.extent.minY) {
            error = "/extent:" + *text + " is not LLX,LLY,URX,URY with the lower left corner first";
            return false;
        }
        options.hasExtent = true;
    }

    // 4. threads
    double numThreads = options.numThreads;
    if (!ReadNumberOption(parser, "threads", numThreads, error)) {
        return false;
    }
    if (numThreads < 1.0 || numThreads > 1024.0 || numThreads != std::floor(numThreads)) {
        error = "/threads must be a whole number of at least 1";
        return false;
    }
    options.numThreads = static_cast<int>(numThreads);
    return true;
}

bool PrepareInputs(const RunOptions& options, RunInputs& inputs, std::string& error) {
    inputs = RunInputs();
    const std::vector<std::filesystem::path> paths = fusion::lidar::ResolveInputFiles(options.inputs);
    if (paths.empty()) {
        error = "no .las or .laz files found in the input";
        return false;
    }

    // 1. read every header once: is the file readable, and which CRS does it declare
    struct HeaderFacts {
        bool isOpen{false};
        InputFile file;
        fusion::crs::CoordRef crs;
    };
    std::vector<HeaderFacts> headers(paths.size());
    auto keepNothing = [](size_t, char) {};
    RunInOrder<char>(paths.size(), options.numThreads, [&](size_t file_i) {
        fusion::lidar::LASReader reader;
        HeaderFacts& facts = headers[file_i];
        if (reader.Open(paths[file_i])) {
            const fusion::lidar::LASHeaderInfo& header = reader.GetHeader();
            std::string problem;
            facts.isOpen = true;
            facts.crs = fusion::crs::CrsFromLasHeader(header, problem);
            facts.file = {paths[file_i], {header.minX, header.minY, header.maxX, header.maxY}, header.pointCount};
        }
        return char(0);
    }, keepNothing);

    std::vector<size_t> readable;
    std::vector<fusion::crs::CoordRef> declaredCrs;
    for (size_t file_i = 0; file_i < paths.size(); ++file_i) {
        if (!headers[file_i].isOpen) {
            inputs.damaged.push_back({paths[file_i], "could not be opened"});
            continue;
        }
        readable.push_back(file_i);
        declaredCrs.push_back(headers[file_i].crs);
    }
    if (readable.empty()) {
        error = "none of the " + std::to_string(paths.size()) + " input file(s) could be opened";
        return false;
    }

    // 2. the CRS the points are read in, by the same rules as gridmetrics
    fusion::cli::CrsOptions::InputCrsSurvey survey = options.crs.SurveyInputCrs(declaredCrs);
    if (!survey.error.empty()) {
        error = survey.error;
        return false;
    }
    if (!survey.summary.empty()) {
        inputs.warnings.push_back(survey.summary);
    }
    inputs.pointsCrs = survey.targetCrs;
    if (options.crs.HasOutCrs() || survey.isConversionNeeded) {
        inputs.reprojection = options.crs.ToReprojection(survey.targetCrs);

        // 3. each file's extent in that CRS
        std::vector<std::string> conversionProblems(readable.size());
        RunInOrder<char>(readable.size(), options.numThreads, [&](size_t readable_i) {
            InputFile& file = headers[readable[readable_i]].file;
            fusion::lidar::LASReader reader;
            std::string message;
            if (!fusion::batch::OpenInputFile(reader, file.path, inputs.reprojection, message)) {
                conversionProblems[readable_i] = message.empty() ? "could not be opened" : message;
                return char(0);
            }
            const fusion::lidar::LASHeaderInfo& header = reader.GetHeader();
            file.extent = {header.minX, header.minY, header.maxX, header.maxY};
            return char(0);
        }, keepNothing);
        for (size_t readable_i = 0; readable_i < readable.size(); ++readable_i) {
            if (!conversionProblems[readable_i].empty()) {
                headers[readable[readable_i]].isOpen = false;
                inputs.damaged.push_back({paths[readable[readable_i]], conversionProblems[readable_i]});
            }
        }
    }

    // 4. the horizontal unit
    if (inputs.pointsCrs.IsEmpty()) {
        inputs.warnings.push_back("the inputs declare no coordinate system, so their coordinates are taken to be in meters; give /incrs to say what they are in.");
    }else if (!inputs.pointsCrs.IsProjected()) {
        inputs.isGeographic = true;
    }else{
        std::optional<fusion::crs::LinearUnit> unit = inputs.pointsCrs.XYUnit();
        if (unit.has_value() && unit->IsKnown()) {
            inputs.metersPerUnit = unit->metersPerUnit;
        }else{
            inputs.warnings.push_back("the length unit of " + inputs.pointsCrs.Name() + " is not known and is taken to be meters.");
        }
    }

    // 5. keep the files that hold points and touch the extent
    Extent covered{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
                   std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
    size_t numWithPoints = 0;
    for (size_t file_i : readable) {
        const InputFile& file = headers[file_i].file;
        if (!headers[file_i].isOpen || file.pointCount == 0) {
            continue;
        }
        ++numWithPoints;
        const Extent& box = file.extent;
        if (options.hasExtent && (box.maxX < options.extent.minX || box.minX > options.extent.maxX ||
                                  box.maxY < options.extent.minY || box.minY > options.extent.maxY)) {
            continue;
        }
        covered.minX = (std::min)(covered.minX, box.minX);
        covered.minY = (std::min)(covered.minY, box.minY);
        covered.maxX = (std::max)(covered.maxX, box.maxX);
        covered.maxY = (std::max)(covered.maxY, box.maxY);
        inputs.files.push_back(file);
    }
    if (inputs.files.empty()) {
        error = numWithPoints == 0 ? "the input files hold no points" : "none of the input files overlap /extent";
        return false;
    }
    inputs.hasFixedExtent = options.hasExtent;
    inputs.extent = options.hasExtent ? options.extent : covered;
    return true;
}

int ReportDamagedFiles(const std::string& toolName, const RunInputs& inputs) {
    if (inputs.damaged.empty()) {
        return kExitGood;
    }
    std::cerr << "[" << toolName << "] Finished, but " << inputs.damaged.size()
              << " input file(s) were damaged or unreadable and none of their points were used:\n";
    for (const DamagedFile& file : inputs.damaged) {
        std::cerr << "  " << file.path.string() << ": " << file.reason << "\n";
    }
    return kExitDamagedInput;
}

void PrintInputSummary(const std::string& toolName, const RunInputs& inputs) {
    for (const std::string& warning : inputs.warnings) {
        std::cerr << "Warning: " << warning << "\n";
    }
    std::cout << "[" << toolName << "] " << inputs.files.size() << " point file(s)";
    if (!inputs.pointsCrs.IsEmpty()) {
        std::cout << ", output coordinate system " << inputs.pointsCrs.Name() << " (" << inputs.pointsCrs.Codes() << ")";
    }
    std::cout << "\n";
}

} // namespace fusion::acquisition
