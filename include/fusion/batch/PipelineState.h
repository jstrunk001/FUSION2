#ifndef FUSION_BATCH_PIPELINESTATE_H
#define FUSION_BATCH_PIPELINESTATE_H

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "fusion/batch/RunFolder.h"

namespace fusion::batch {

enum class StageStatus {
    Running,
    Done,
    NoData, // no input covers the tile, or it holds no usable points
    Failed
};

struct StageResult {
    std::string tile;
    std::string stage;
    StageStatus status{StageStatus::Failed};
    std::string outputPath;
    int exitCode{0};
    std::string startedAt;
    std::string finishedAt;
    std::string settingsKey;
    std::string inputKey;
    std::string message;
};

// Reads and writes the table of tile and stage progress
// (_processing/pipeline_state.csv, described in docs/run_folder_format.md).
// Each change adds one line to the end of the file, and the last line for a
// tile and stage is the current one, so a crash can cost at most the line
// being written.
class PipelineState {
public:
    // Loads the table at statePath, if there is one, and remembers the path
    // for Record(). Columns are found by name. A last line with no line break
    // and lines with missing fields are ignored: a crash cut them short.
    // Returns false when the file exists but is not in this format. Load never
    // changes the file.
    bool Load(const std::filesystem::path& statePath);

    // Forgets every result. An existing file is kept beside the new one as
    // pipeline_state_previous.csv. Returns false when it cannot be moved.
    bool StartOver();

    // The current result for a tile and stage, if one is recorded.
    std::optional<StageResult> Find(const std::string& tile, const std::string& stage) const;

    // Records a result in memory and on disk. Safe to call from several
    // threads. Without a Load() call nothing is written to disk.
    void Record(const StageResult& result);

    // True when a line could not be written, for example on a full disk. The
    // file then no longer describes the run.
    bool HasWriteError() const;

    // Names of the tiles with at least one stage in the given status, in the
    // order they were first recorded.
    std::vector<std::string> TilesWithStatus(StageStatus status) const;

    // All results for a stage in tile-number order (tile_0001, tile_0002, ...).
    std::vector<StageResult> ResultsForStage(const std::string& stage) const;

    // Calls visit for every current result.
    void ForEachResult(const std::function<void(const StageResult&)>& visit) const;

    void Close();

private:
    void Store(const StageResult& result);

    std::filesystem::path m_statePath;
    mutable std::mutex m_mutex;
    std::vector<StageResult> m_results;
    std::unordered_map<std::string, size_t> m_index; // "tile|stage" -> index into m_results
    GrowingCsvFile m_file;
    CsvTail m_tail{CsvTail::None};
    bool m_hasHeader{false};
    bool m_hasWriteError{false};
};

} // namespace fusion::batch

#endif // FUSION_BATCH_PIPELINESTATE_H
