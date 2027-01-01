#include "fusion/batch/PipelineState.h"

#include <algorithm>
#include <unordered_set>

namespace fusion::batch {

static const std::vector<std::string> kStateColumns = {
    "tile", "stage", "status", "output_path", "exit_code", "started_at", "finished_at",
    "settings_key", "input_key", "message"
};

static std::string StatusToString(StageStatus status) {
    switch (status) {
        case StageStatus::Running: return "running";
        case StageStatus::Done:    return "done";
        case StageStatus::NoData:  return "no_data";
        default:                   return "failed";
    }
}

static std::optional<StageStatus> StatusFromString(const std::string& text) {
    if (text == "running") return StageStatus::Running;
    if (text == "done") return StageStatus::Done;
    if (text == "no_data") return StageStatus::NoData;
    if (text == "failed") return StageStatus::Failed;
    return std::nullopt;
}

static std::string Key(const std::string& tile, const std::string& stage) {
    return tile + "|" + stage;
}

// The number at the end of a tile name ("tile_0012" -> 12), or -1 when the
// name does not end in digits. Sorting on this number rather than the name
// keeps tile_10000 after tile_9999, which a text sort would not.
static long long TileNumber(const std::string& tile) {
    size_t start = tile.find_last_not_of("0123456789");
    start = (start == std::string::npos) ? 0 : start + 1;
    if (start >= tile.size()) return -1;
    return std::stoll(tile.substr(start));
}

bool PipelineState::Load(const std::filesystem::path& statePath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_file.Close();
    m_statePath = statePath;
    m_results.clear();
    m_index.clear();
    m_hasWriteError = false;

    // 1. read the whole file; a missing file is an empty table
    std::string text;
    ReadTextFile(statePath, text);

    // 2. the first line names the columns, and every other line is a result
    std::unordered_map<std::string, size_t> columnAt;
    m_tail = ForEachCsvRow(text, [&](const std::vector<std::string>& fields) {
        if (columnAt.empty()) {
            for (size_t i = 0; i < fields.size(); ++i) columnAt[fields[i]] = i;
            return;
        }
        if (fields.size() < columnAt.size()) return; // a line that was cut off
        auto value = [&](const char* name) -> std::string {
            auto found = columnAt.find(name);
            return found == columnAt.end() ? std::string() : fields[found->second];
        };
        std::optional<StageStatus> status = StatusFromString(value("status"));
        if (!status) return;

        StageResult result;
        result.tile = value("tile");
        result.stage = value("stage");
        result.status = *status;
        result.outputPath = value("output_path");
        result.exitCode = std::atoi(value("exit_code").c_str());
        result.startedAt = value("started_at");
        result.finishedAt = value("finished_at");
        result.settingsKey = value("settings_key");
        result.inputKey = value("input_key");
        result.message = value("message");
        Store(result);
    });
    m_hasHeader = !columnAt.empty();

    // 3. every column must be there
    if (!m_hasHeader) return true;
    return std::all_of(kStateColumns.begin(), kStateColumns.end(),
                       [&](const std::string& column) { return columnAt.count(column) > 0; });
}

bool PipelineState::StartOver() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_file.Close();
    m_results.clear();
    m_index.clear();
    m_hasHeader = false;
    m_tail = CsvTail::None;
    std::error_code ec;
    if (!std::filesystem::exists(m_statePath, ec)) return true;
    std::filesystem::path previousPath = m_statePath.parent_path() / "pipeline_state_previous.csv";
    std::filesystem::rename(m_statePath, previousPath, ec);
    return !ec;
}

std::optional<StageResult> PipelineState::Find(const std::string& tile, const std::string& stage) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_index.find(Key(tile, stage));
    if (it == m_index.end()) return std::nullopt;
    return m_results[it->second];
}

// Caller already holds m_mutex.
void PipelineState::Store(const StageResult& result) {
    auto [it, isNew] = m_index.emplace(Key(result.tile, result.stage), m_results.size());
    if (isNew) m_results.push_back(result);
    else m_results[it->second] = result;
}

void PipelineState::Record(const StageResult& result) {
    std::lock_guard<std::mutex> lock(m_mutex);
    Store(result);
    if (m_statePath.empty()) return;

    // the file is opened at the first change, so only looking at a finished
    // run leaves it untouched
    if (!m_file.IsOpen()) {
        if (!m_file.Open(m_statePath, kStateColumns, m_tail, !m_hasHeader)) m_hasWriteError = true;
        m_hasHeader = true;
        m_tail = CsvTail::None;
    }
    bool isWritten = m_file.AppendRow({
        result.tile, result.stage, StatusToString(result.status), result.outputPath,
        result.status == StageStatus::Running ? std::string() : std::to_string(result.exitCode),
        result.startedAt, result.finishedAt, result.settingsKey, result.inputKey, result.message});
    if (!isWritten) m_hasWriteError = true;
}

bool PipelineState::HasWriteError() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_hasWriteError;
}

std::vector<std::string> PipelineState::TilesWithStatus(StageStatus status) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> tiles;
    std::unordered_set<std::string> seen;
    for (const auto& result : m_results) {
        if (result.status == status && seen.insert(result.tile).second) tiles.push_back(result.tile);
    }
    return tiles;
}

std::vector<StageResult> PipelineState::ResultsForStage(const std::string& stage) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<StageResult> results;
    for (const auto& result : m_results) {
        if (result.stage == stage) {
            results.push_back(result);
        }
    }

    // tile order, not the order tiles happened to finish, so the list is the
    // same on every run
    std::stable_sort(results.begin(), results.end(), [](const StageResult& a, const StageResult& b) {
        long long numA = TileNumber(a.tile);
        long long numB = TileNumber(b.tile);
        if (numA != numB) return numA < numB;
        return a.tile < b.tile;
    });
    return results;
}

void PipelineState::ForEachResult(const std::function<void(const StageResult&)>& visit) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& result : m_results) visit(result);
}

void PipelineState::Close() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_file.Close();
}

} // namespace fusion::batch
