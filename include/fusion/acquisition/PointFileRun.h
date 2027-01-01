#ifndef FUSION_ACQUISITION_POINTFILERUN_H
#define FUSION_ACQUISITION_POINTFILERUN_H

#include "fusion/batch/TilePointSource.h"
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/CrsOptions.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/PointFilter.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// What the acquisition tools (qareport, flightlines, intensityimage) have in
// common: finding the input files, choosing the coordinate system they are
// read in, and reading them one file per worker thread.

namespace fusion::acquisition {

// Program exit codes: a run that finished but left out an input is not the
// same as one that could not run.
constexpr int kExitGood = 0;
constexpr int kExitCouldNotRun = 1;
constexpr int kExitDamagedInput = 2;

struct Extent {
    double minX{0.0};
    double minY{0.0};
    double maxX{0.0};
    double maxY{0.0};
};

// The options all of these tools take.
struct RunOptions {
    std::vector<std::string> inputs;       // files and folders, as given
    fusion::cli::CrsOptions crs;
    fusion::lidar::PointFilter filter;
    bool hasExtent{false};
    Extent extent;                         // in the coordinate system of the output
    int numThreads{4};

    static void Register(fusion::cli::ArgumentParser& parser);

    // Returns false, with error saying which option and why, when one cannot be read.
    static bool FromParser(const fusion::cli::ArgumentParser& parser, RunOptions& options, std::string& error);
};

// Reads a number option; value keeps what it held when the option was not
// given and has no default. Returns false with error filled in when the text
// is not a number.
bool ReadNumberOption(const fusion::cli::ArgumentParser& parser, const std::string& name, double& value, std::string& error);

struct InputFile {
    std::filesystem::path path;
    Extent extent;              // in the coordinate system the points are read in
    uint64_t pointCount{0};
};

struct DamagedFile {
    std::filesystem::path path;
    std::string reason;
};

// The inputs of one run, looked at once before any point is read.
struct RunInputs {
    std::vector<InputFile> files;          // readable files that hold points and touch the extent
    std::vector<DamagedFile> damaged;
    Extent extent;                         // /extent when given, else what the files cover
    bool hasFixedExtent{false};

    // The CRS the points are read in, chosen the way gridmetrics chooses it:
    // /outcrs, else the one most files declare. May be empty.
    fusion::crs::CoordRef pointsCrs;
    fusion::lidar::Reprojection reprojection;   // inactive when nothing is converted

    // One horizontal coordinate unit in meters; 1 when the unit is unknown.
    double metersPerUnit{1.0};
    bool isGeographic{false};   // coordinates are degrees, so lengths mean nothing

    std::vector<std::string> warnings;
};

// Finds the files, reads their headers in parallel, and fills inputs. Returns
// false with error filled in when the run cannot go ahead (nothing readable,
// no conversion available, nothing inside the extent).
bool PrepareInputs(const RunOptions& options, RunInputs& inputs, std::string& error);

// Reads one file and calls onPoint for each point, in file order. Returns
// false, with reason filled in, when the file is damaged: it cannot be opened,
// or it ends before the number of points its header promises. This function is
// the one place that decides whether a point file is damaged while reading.
template <typename OnPoint>
bool ReadPointFile(const InputFile& file, const RunInputs& inputs, OnPoint&& onPoint, std::string& reason) {
    fusion::lidar::LASReader reader;
    std::string message;
    if (!fusion::batch::OpenInputFile(reader, file.path, inputs.reprojection, message)) {
        reason = message.empty() ? "could not be opened" : message;
        return false;
    }

    // a COPC file can skip the parts outside a given extent
    if (inputs.hasFixedExtent && reader.IsCOPC()) {
        reader.ReadPointsInExtent(inputs.extent.minX, inputs.extent.minY, inputs.extent.maxX, inputs.extent.maxY,
                                  [&](const fusion::lidar::PointRecord& point) { onPoint(point); });
        return true;
    }

    fusion::lidar::PointRecord point;
    uint64_t numRead = 0;
    while (reader.ReadNextPoint(point)) {
        ++numRead;
        onPoint(point);
    }
    uint64_t numAccounted = numRead + reader.ReprojectionFailures();
    if (numAccounted < reader.GetPointCount()) {
        reason = "ends after " + std::to_string(numAccounted) + " of " + std::to_string(reader.GetPointCount()) + " points";
        return false;
    }
    return true;
}

// Calls work(i) for i = 0 .. count-1 on several threads, and merge(i, result)
// for each result, one at a time and always in the order 0, 1, 2, ... so the
// outcome does not depend on the number of threads. A worker that gets far
// ahead of the merging waits, so few results are held at once. The first
// exception thrown by work or merge stops the run and is thrown again here.
template <typename Result, typename Work, typename Merge>
void RunInOrder(size_t count, int numThreads, Work&& work, Merge&& merge) {
    std::mutex lock;
    std::condition_variable moved;
    std::map<size_t, Result> waiting;
    size_t nextToStart = 0;
    size_t nextToMerge = 0;
    bool isMerging = false;
    std::exception_ptr failure;
    const size_t numWorkers = (std::max)(size_t(1), (std::min)(static_cast<size_t>((std::max)(numThreads, 1)), count));
    const size_t maxAhead = 2 * numWorkers;

    auto worker = [&]() {
        std::unique_lock<std::mutex> held(lock);
        while (true) {
            // 1. take the next item, unless the merging is too far behind
            moved.wait(held, [&]() { return failure || nextToStart >= count || nextToStart < nextToMerge + maxAhead; });
            if (failure || nextToStart >= count) {
                return;
            }
            size_t item = nextToStart++;
            try {
                // 2. do the work without holding the lock
                held.unlock();
                Result result = work(item);
                held.lock();
                waiting.emplace(item, std::move(result));

                // 3. merge every result that is next in line; one thread does this at a time
                while (!isMerging && !failure && !waiting.empty() && waiting.begin()->first == nextToMerge) {
                    isMerging = true;
                    size_t mergeItem = nextToMerge;
                    Result ready = std::move(waiting.begin()->second);
                    waiting.erase(waiting.begin());
                    held.unlock();
                    merge(mergeItem, std::move(ready));
                    held.lock();
                    isMerging = false;
                    ++nextToMerge;
                    moved.notify_all();
                }
            } catch (...) {
                if (!held.owns_lock()) {
                    held.lock();
                }
                if (!failure) {
                    failure = std::current_exception();
                }
                moved.notify_all();
                return;
            }
        }
    };

    std::vector<std::thread> threads;
    for (size_t worker_i = 1; worker_i < numWorkers; ++worker_i) {
        threads.emplace_back(worker);
    }
    worker();
    for (std::thread& thread : threads) {
        thread.join();
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
}

// Reads every input file, one file per worker. startFile(i) makes an empty
// result for file i, addPoint(result, point) takes each point that passes the
// filter and lies in the extent, and merge(result) joins the results in file
// order. A file found to be damaged while reading is added to inputs.damaged
// and none of its points are used.
template <typename FileResult, typename StartFile, typename AddPoint, typename Merge>
void ReadAllFiles(RunInputs& inputs, const RunOptions& options, StartFile&& startFile, AddPoint&& addPoint, Merge&& merge) {
    struct Outcome {
        FileResult result;
        std::string damage;
    };
    const Extent box = inputs.extent;
    const bool isLimited = inputs.hasFixedExtent;
    RunInOrder<Outcome>(
        inputs.files.size(), options.numThreads,
        [&](size_t file_i) {
            Outcome outcome{startFile(file_i), std::string()};
            ReadPointFile(inputs.files[file_i], inputs, [&](const fusion::lidar::PointRecord& point) {
                if (!options.filter.Keep(point)) {
                    return;
                }
                if (isLimited && (point.x < box.minX || point.x > box.maxX || point.y < box.minY || point.y > box.maxY)) {
                    return;
                }
                addPoint(outcome.result, point);
            }, outcome.damage);
            return outcome;
        },
        [&](size_t file_i, Outcome&& outcome) {
            if (!outcome.damage.empty()) {
                inputs.damaged.push_back({inputs.files[file_i].path, outcome.damage});
                return;
            }
            merge(std::move(outcome.result));
        });
}

// Prints one line per damaged file and returns the exit code of a run that
// otherwise finished: kExitDamagedInput when any input was damaged.
int ReportDamagedFiles(const std::string& toolName, const RunInputs& inputs);

// Prints the warnings collected by PrepareInputs, and the CRS and file count.
void PrintInputSummary(const std::string& toolName, const RunInputs& inputs);

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_POINTFILERUN_H
