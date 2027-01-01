#include "fusion/lidar/InputFileLog.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace fusion::lidar {

namespace {

const char* kCsvColumns = "path,status,points_expected,points_read,min_x,min_y,max_x,max_y,message";

// Quotes a CSV field that holds a comma, quote, or line break.
std::string CsvField(const std::string& text) {
    if (text.find_first_of(",\"\r\n") == std::string::npos) {
        return text;
    }
    std::string quoted = "\"";
    for (char ch : text) {
        if (ch == '"') {
            quoted += '"';
        }
        quoted += ch;
    }
    return quoted + "\"";
}

// One row, without a line break. Coordinates are left empty when the file
// could not be opened.
std::string CsvRow(const InputFileRecord& record) {
    std::ostringstream row;
    row << CsvField(record.path.u8string()) << "," << InputFileStatusName(record.status) << ","
        << record.pointsExpected << "," << record.pointsRead;
    if (record.hasExtent) {
        row << std::fixed << std::setprecision(6) << "," << record.minX << "," << record.minY << ","
            << record.maxX << "," << record.maxY;
    } else {
        row << ",,,,";
    }
    std::string message = record.message;
    bool isOk = record.status == InputFileStatus::Ok;
    if (isOk && message.empty() && !record.note.empty()) {
        message = record.note;
    } else if (isOk && message.empty() && !record.isReadAttempted) {
        message = "only the header was read";
    } else if (isOk && message.empty() && record.isPartialRead) {
        message = "only the part needed was read";
    }
    row << "," << CsvField(message);
    return row.str();
}

// "a.laz: read 10 of 20 points (reason)", or "a.laz: could not be read (reason)".
std::string DescribeProblem(const InputFileRecord& record) {
    std::ostringstream text;
    text << record.path.string() << ": ";
    if (record.status == InputFileStatus::Damaged) {
        text << "damaged";
    } else {
        text << "could not be read";
    }
    if (record.status == InputFileStatus::Damaged && record.isReadAttempted) {
        text << ", read " << record.pointsRead << " of " << record.pointsExpected << " points";
    }
    if (!record.message.empty()) {
        text << " (" << record.message << ")";
    }
    return text.str();
}

} // namespace

std::string InputFileStatusName(InputFileStatus status) {
    if (status == InputFileStatus::Damaged) {
        return "damaged";
    }
    if (status == InputFileStatus::Unreadable) {
        return "unreadable";
    }
    return "ok";
}

InputFileLog& InputFileLog::Instance() {
    static InputFileLog log;
    return log;
}

void InputFileLog::SetStrict(bool isStrict) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_isStrict = isStrict;
}

void InputFileLog::Report(const InputFileRecord& record) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto found = m_entries.find(record.path);
    bool isNew = (found == m_entries.end());
    Entry& entry = m_entries[record.path];
    InputFileRecord& known = entry.record;
    bool isFirstNote = !record.note.empty() && (isNew || known.note.empty());
    bool isFirstProblem = record.status != InputFileStatus::Ok && (isNew || known.status == InputFileStatus::Ok);

    // 1. combine with what is already known: the worst status wins, then a
    //    read of points over a header-only look, then the larger count
    if (isNew) {
        known = record;
        entry.isChanged = true;
    } else {
        bool isBetterRead = (record.isReadAttempted && !known.isReadAttempted) || record.pointsRead > known.pointsRead;
        bool isTaken = record.status > known.status || (record.status == known.status && isBetterRead);
        if (isTaken) {
            known.status = record.status;
            known.pointsExpected = record.pointsExpected;
            known.pointsRead = record.pointsRead;
            known.isReadAttempted = record.isReadAttempted;
            known.isPartialRead = record.isPartialRead;
            known.message = record.message;
            entry.isChanged = true;
        }

        // 2. an extent in the output CRS replaces one in the file's own CRS
        if (record.hasExtent && (!known.hasExtent || (record.isReprojected && !known.isReprojected))) {
            known.hasExtent = true;
            known.isReprojected = record.isReprojected;
            known.minX = record.minX;
            known.minY = record.minY;
            known.maxX = record.maxX;
            known.maxY = record.maxY;
            entry.isChanged = true;
        }
    }

    // 3. keep a note, and name its file once. A folder can hold thousands of
    //    such files, so only the first ten are named here; all are in the CSV.
    if (isFirstNote) {
        known.note = record.note;
        entry.isChanged = true;
        ++m_noteCount;
        constexpr size_t kMaxNamed = 10;
        if (m_noteCount <= kMaxNamed) {
            std::cerr << "Warning: input file " << known.path.string() << " " << known.note << "\n";
        } else if (m_noteCount == kMaxNamed + 1) {
            std::cerr << "Warning: more input files have the same note and are not named here.\n";
        }
    }

    // 4. say so once, and stop here when /strictinput was given. _Exit ends
    //    the process without waiting for other threads that are still working.
    if (isFirstProblem) {
        std::cerr << (m_isStrict ? "Error: " : "Warning: ") << "input file " << DescribeProblem(known) << "\n";
        if (m_isStrict) {
            std::cerr << "Error: stopped because /strictinput was given.\n";
            std::cout.flush();
            std::cerr.flush();
            std::_Exit(1);
        }
    }
}

bool InputFileLog::IsUnreadable(const std::filesystem::path& path) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto found = m_entries.find(path);
    return found != m_entries.end() && found->second.record.status == InputFileStatus::Unreadable;
}

std::vector<InputFileRecord> InputFileLog::Files() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<InputFileRecord> files;
    for (const auto& item : m_entries) {
        files.push_back(item.second.record);
    }
    return files;
}

size_t InputFileLog::ProblemCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<size_t>(std::count_if(m_entries.begin(), m_entries.end(), [](const auto& item) {
        return item.second.record.status != InputFileStatus::Ok;
    }));
}

bool InputFileLog::WriteCsv(const std::filesystem::path& csvPath) const {
    // 1. write everything under a temporary name
    std::filesystem::path partialPath = csvPath;
    partialPath += ".partial";
    {
        std::ofstream out(partialPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out << kCsvColumns << "\n";
        for (const InputFileRecord& record : Files()) {
            out << CsvRow(record) << "\n";
        }
        out.close();
        if (!out.good()) {
            return false;
        }
    }

    // 2. give it its name
    std::error_code renameError;
    std::filesystem::rename(partialPath, csvPath, renameError);
    return !renameError;
}

bool InputFileLog::AppendCsv(const std::filesystem::path& csvPath) {
    std::lock_guard<std::mutex> lock(m_mutex);

    // 1. a new file needs the column names; one whose last line was cut short
    //    by a crash needs a line break first
    std::string newText;
    std::error_code sizeError;
    uintmax_t existingSize = std::filesystem::file_size(csvPath, sizeError);
    if (sizeError || existingSize == 0) {
        newText = std::string(kCsvColumns) + "\n";
    } else {
        std::ifstream existing(csvPath, std::ios::binary);
        existing.seekg(-1, std::ios::end);
        char lastChar = '\n';
        existing.get(lastChar);
        if (lastChar != '\n') {
            newText = "\n";
        }
    }

    // 2. the rows that changed
    std::vector<Entry*> writtenEntries;
    for (auto& item : m_entries) {
        Entry& entry = item.second;
        bool isHeaderOnly = entry.record.status == InputFileStatus::Ok && !entry.record.isReadAttempted;
        if (!entry.isChanged || isHeaderOnly) {
            continue;
        }
        newText += CsvRow(entry.record) + "\n";
        writtenEntries.push_back(&entry);
    }
    if (writtenEntries.empty()) {
        return true;
    }

    // 3. one write, so that a reader never sees half of the batch's rows mixed with other text
    std::ofstream out(csvPath, std::ios::binary | std::ios::app);
    if (!out.is_open()) {
        return false;
    }
    out.write(newText.data(), static_cast<std::streamsize>(newText.size()));
    out.close();
    if (!out.good()) {
        return false;
    }
    for (Entry* entry : writtenEntries) {
        entry->isChanged = false;
    }
    return true;
}

int InputFileLog::FinishRun(int exitCode) const {
    // 1. nothing to report
    std::vector<InputFileRecord> problems;
    for (const InputFileRecord& record : Files()) {
        if (record.status != InputFileStatus::Ok) {
            problems.push_back(record);
        }
    }
    if (problems.empty()) {
        return exitCode;
    }

    // 2. name each file
    std::cout.flush();
    std::cerr << "Warning: " << problems.size() << " input point file(s) were damaged or could not be read:\n";
    for (const InputFileRecord& record : problems) {
        std::cerr << "  " << DescribeProblem(record) << "\n";
    }
    if (exitCode != 0) {
        return exitCode;
    }
    std::cerr << "The outputs were written from the points that could be read, so they are incomplete where these "
                 "files lie (exit code " << kExitDamagedInput << ").\n";
    return kExitDamagedInput;
}

void InputFileLog::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
    m_isStrict = false;
    m_noteCount = 0;
}

} // namespace fusion::lidar
