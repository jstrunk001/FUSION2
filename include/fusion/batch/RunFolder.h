#ifndef FUSION_BATCH_RUNFOLDER_H
#define FUSION_BATCH_RUNFOLDER_H

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "fusion/batch/BatchPipeline.h"

// The files a tiled run keeps in its processing folder so that it can be
// resumed, and so that other programs can show its progress. The layout is
// described in docs/run_folder_format.md, which Lazuli follows too. The tile
// and stage table (pipeline_state.csv) has its own class, PipelineState.

namespace fusion::batch {

// ---- text helpers ----

// Local time as YYYY-MM-DDTHH:MM:SS.
std::string CurrentTimestamp();

// The shortest decimal text that reads back as exactly the same number.
std::string FormatNumber(double value);

// An option value written one way: numbers, alone or in a comma-separated
// list, lose needless digits, so that 25, 25.0 and 2.5e1 compare as equal.
// Anything else is returned unchanged.
std::string NormalizeOptionValue(const std::string& value);

// 16 hexadecimal digits that identify a text (64-bit FNV-1a).
std::string HashText(const std::string& text);

// One CSV line, with its line break. A field that holds a comma or a quote is
// quoted. Line breaks inside a field are replaced with spaces, so one row is
// always one line of the file.
std::string FormatCsvRow(const std::vector<std::string>& fields);

// What is left at the end of a CSV text after its last complete row.
enum class CsvTail {
    None,          // the text ends with a line break
    CutRow,        // a row with no line break
    CutQuotedField // a row cut off inside a quoted field
};

// Calls onRow for every complete row of a CSV text. A last row with no line
// break is not reported, because a crash can have cut it short.
CsvTail ForEachCsvRow(const std::string& text, const std::function<void(const std::vector<std::string>&)>& onRow);

// Reads a whole file; returns false when it cannot be opened.
bool ReadTextFile(const std::filesystem::path& path, std::string& text);

// Writes a file under a temporary name and renames it once it is complete.
bool WriteTextFileWhole(const std::filesystem::path& path, const std::string& text, std::string& error);

// A CSV file that only grows. Each row goes to disk in one write.
class GrowingCsvFile {
public:
    GrowingCsvFile() = default;
    ~GrowingCsvFile() { Close(); }
    GrowingCsvFile(const GrowingCsvFile&) = delete;
    GrowingCsvFile& operator=(const GrowingCsvFile&) = delete;

    // Opens the file for adding rows. tail says how the existing text ends
    // (from ForEachCsvRow); a cut-off row is ended first, so the next row
    // starts on a new line. With startOver the file begins again with only
    // the header row.
    bool Open(const std::filesystem::path& path, const std::vector<std::string>& columns, CsvTail tail, bool startOver);
    bool IsOpen() const { return m_file != nullptr; }
    bool AppendRow(const std::vector<std::string>& fields);
    void Close();

private:
    bool WriteText(const std::string& text);
    std::FILE* m_file{nullptr};
};

// ---- run_info.json ----

// Option names and values that affect an output.
using SettingsMap = std::map<std::string, std::string>;

// The settings behind one settings_key.
struct StageSettings {
    std::string stage;
    SettingsMap settings;
};

struct RunInfo {
    std::string state; // planned, running, finished, finished_with_failures, stopped
    std::string startedAt;
    std::string engineVersion; // filled in by ReadRunInfo
    std::string message;
    std::vector<std::string> command;
    std::vector<std::string> stages;
    SettingsMap settings;
    TileGridSpec grid;
    std::string crsWkt;

    // Every settings_key used in pipeline_state.csv with the settings it
    // stands for, so a later run can name the settings that changed. This is
    // an addition to the fields in docs/run_folder_format.md.
    std::map<std::string, StageSettings> stageSettings;
};

// The FUSION2 version written as engine_version.
std::string EngineVersion();

bool WriteRunInfo(const std::filesystem::path& path, const RunInfo& info, std::string& error);

// Returns false when the file does not exist, is not valid JSON, or has
// another format_version.
bool ReadRunInfo(const std::filesystem::path& path, RunInfo& info);

// ---- tiles.csv ----

bool WriteTilesCsv(const std::filesystem::path& path, const std::vector<TileInfo>& tiles, std::string& error);

// ---- input files and input_files.csv ----

// What is known about one input file before any of its points are read.
struct InputFileFacts {
    std::filesystem::path path;
    std::uintmax_t size{0};
    long long modifiedTime{0};
    bool isReadable{false};
    bool isConverted{false};  // its coordinates are converted to the output CRS
    uint64_t pointCount{0};   // from the header; 0 for a raster
    double minX{0.0};         // extent in the output CRS
    double minY{0.0};
    double maxX{0.0};
    double maxY{0.0};
    std::string message;
};

// Fills in path (made absolute), size and modifiedTime.
InputFileFacts DescribeInputFile(const std::filesystem::path& path);

// The input_key of every tile: identifies the path, size and modified time of
// the readable files that overlap the tile's buffered extent. Empty for a
// tile that no file overlaps.
std::vector<std::string> BuildInputKeys(const std::vector<TileInfo>& tiles, const TileGridSpec& spec,
                                        const std::vector<InputFileFacts>& files);

// Keeps input_files.csv. All knowledge of an input file's condition passes
// through this class: RecordHeader when a run starts, and RecordPointsRead
// for a reader that counts the points it could read.
class InputFileLog {
public:
    // Reads the file, if there is one, without changing it. Returns false
    // when it exists but is not in the expected format.
    bool Load(const std::filesystem::path& path);

    // Records what opening the file showed. A row is added only when it says
    // something new, so an earlier "damaged" row stays current until the file
    // is read again.
    void RecordHeader(const InputFileFacts& file);

    // Records how many points were read: "ok" when pointsRead is the number
    // the header states, "damaged" when it is smaller (or when forceDamaged is true).
    void RecordPointsRead(const InputFileFacts& file, uint64_t pointsRead, const std::string& message, bool forceDamaged = false);

    // True when the file's current row says damaged or unreadable.
    bool HasProblem(const InputFileFacts& file) const;

    void Close();

private:
    struct Row {
        std::string status;
        std::string pointsExpected;
        std::string pointsRead;
        std::string minX, minY, maxX, maxY;
        std::string message;
    };
    void Append(const InputFileFacts& file, const std::string& status, const std::string& pointsRead, const std::string& message);

    mutable std::mutex m_mutex;
    std::filesystem::path m_path;
    std::unordered_map<std::string, Row> m_rows;
    GrowingCsvFile m_file; // opened when the first row is added
    CsvTail m_tail{CsvTail::None};
    bool m_hasHeader{false};
};

// ---- one run at a time ----

// Held for as long as a run uses a processing folder. Windows releases it
// when the program ends, however it ends.
class FolderLock {
public:
    FolderLock() = default;
    ~FolderLock() { Release(); }
    FolderLock(const FolderLock&) = delete;
    FolderLock& operator=(const FolderLock&) = delete;

    // Returns false when another program holds the folder.
    bool Acquire(const std::filesystem::path& processingDir);
    void Release();

private:
    void* m_handle{nullptr};
};

} // namespace fusion::batch

#endif // FUSION_BATCH_RUNFOLDER_H
