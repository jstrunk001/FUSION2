#ifndef FUSION_LIDAR_INPUTFILELOG_H
#define FUSION_LIDAR_INPUTFILELOG_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fusion::lidar {

enum class InputFileStatus {
    Ok,         // every point asked for was read (or only the header was needed)
    Damaged,    // opened, but fewer points could be read than the header states
    Unreadable  // could not be opened, or its coordinates could not be converted
};

// "ok", "damaged", or "unreadable", as written in input_files.csv.
std::string InputFileStatusName(InputFileStatus status);

// What is known about one input point file.
struct InputFileRecord {
    std::filesystem::path path;
    InputFileStatus status{InputFileStatus::Ok};
    uint64_t pointsExpected{0};  // the header's point count
    uint64_t pointsRead{0};      // points decoded from the file, before any filter
    bool isReadAttempted{false}; // false when only the header was read
    bool isPartialRead{false};   // only the part of the file covering an extent was read
    bool hasExtent{false};
    bool isReprojected{false};   // the extent is in the output CRS, not the file's own
    double minX{0.0};
    double minY{0.0};
    double maxX{0.0};
    double maxY{0.0};
    std::string message;
    std::string note;            // something to know about a file that is not a problem (it declares no CRS)
};

// The condition of every input point file this program has opened. LASReader
// reports to it on its own, so each tool, and every thread of a tool, is
// covered without extra code in its read loops. A tool ends with
// `return InputFileLog::Instance().FinishRun(exitCode)`, which names the bad
// files and turns exit code 0 into 2 when there were any.
//
// There is one log per process, because one process is one run. All
// functions may be called from several threads at once.
class InputFileLog {
public:
    static InputFileLog& Instance();

    // Exit code of a run that finished although an input file was damaged or
    // unreadable.
    static constexpr int kExitDamagedInput = 2;

    // With isStrict true, the first damaged or unreadable file ends the
    // program at once with exit code 1 (the /strictinput option).
    void SetStrict(bool isStrict);

    // Adds what was learned about a file. A file reported more than once (two
    // passes, or several tiles) keeps its worst status. The first report of a
    // problem prints one warning line, and so does the first note, for up to
    // ten files.
    void Report(const InputFileRecord& record);

    // True when the file has been reported unreadable.
    bool IsUnreadable(const std::filesystem::path& path) const;

    // Every file reported so far, sorted by path.
    std::vector<InputFileRecord> Files() const;

    // Number of files that are damaged or unreadable.
    size_t ProblemCount() const;

    // Writes every file to a new input_files.csv (see
    // docs/run_folder_format.md), replacing an older one only once complete.
    bool WriteCsv(const std::filesystem::path& csvPath) const;

    // Appends one row for each file that changed since the last call, adding
    // the column names first when the file is new. Files whose points were
    // not read in this run are left out, so a resumed run does not hide a
    // row an earlier run wrote. Used by runs that grow the file as they go.
    bool AppendCsv(const std::filesystem::path& csvPath);

    // Prints one line for each damaged or unreadable file, with the points
    // expected and read, and returns the program's exit code: exitCode, or
    // kExitDamagedInput when exitCode is 0 and there were such files.
    int FinishRun(int exitCode) const;

    // Forgets every file (for tests).
    void Clear();

private:
    InputFileLog() = default;

    struct Entry {
        InputFileRecord record;
        bool isChanged{false}; // not yet written by AppendCsv
    };

    mutable std::mutex m_mutex;
    std::map<std::filesystem::path, Entry> m_entries;
    bool m_isStrict{false};
    size_t m_noteCount{0}; // files with a note
};

} // namespace fusion::lidar

#endif // FUSION_LIDAR_INPUTFILELOG_H
