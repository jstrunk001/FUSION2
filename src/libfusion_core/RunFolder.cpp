#include "fusion/batch/RunFolder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <cpl_json.h>
#include <windows.h>

namespace fusion::batch {

// ---- text helpers ----

std::string CurrentTimestamp() {
    std::time_t now = std::time(nullptr);
    std::tm parts{};
    localtime_s(&parts, &now);
    std::ostringstream text;
    text << std::put_time(&parts, "%Y-%m-%dT%H:%M:%S");
    return text.str();
}

std::string FormatNumber(double value) {
    if (value == 0.0) return "0"; // also for negative zero
    char buffer[64];

    // 1. whole numbers in plain digits, never as 1e+06
    if (std::floor(value) == value && std::fabs(value) < 1e15) {
        std::snprintf(buffer, sizeof(buffer), "%.0f", value);
        return buffer;
    }

    // 2. the fewest digits that read back as the same number
    for (int digits = 6; digits <= 17; ++digits) {
        std::snprintf(buffer, sizeof(buffer), "%.*g", digits, value);
        if (std::strtod(buffer, nullptr) == value) break;
    }
    return buffer;
}

std::string NormalizeOptionValue(const std::string& value) {
    std::string normalized;
    size_t start = 0;
    while (true) {
        size_t comma = value.find(',', start);
        std::string part = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const char* first = part.c_str();
        char* last = nullptr;
        double number = std::strtod(first, &last);
        bool isNumber = !part.empty() && last == first + part.size() && std::isfinite(number);
        normalized += isNumber ? FormatNumber(number) : part;
        if (comma == std::string::npos) break;
        normalized += ",";
        start = comma + 1;
    }
    return normalized;
}

std::string HashText(const std::string& text) {
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

std::string FormatCsvRow(const std::vector<std::string>& fields) {
    std::string line;
    for (size_t field_i = 0; field_i < fields.size(); ++field_i) {
        if (field_i > 0) line += ",";
        bool needsQuotes = fields[field_i].find_first_of(",\"") != std::string::npos;
        if (needsQuotes) line += '"';
        for (char c : fields[field_i]) {
            if (c == '\n' || c == '\r') line += ' ';
            else if (c == '"') line += "\"\"";
            else line += c;
        }
        if (needsQuotes) line += '"';
    }
    return line + "\n";
}

CsvTail ForEachCsvRow(const std::string& text, const std::function<void(const std::vector<std::string>&)>& onRow) {
    std::vector<std::string> fields(1);
    bool isQuoted = false;
    bool hasText = false;
    size_t start = text.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0; // skip a byte order mark

    for (size_t i = start; i < text.size(); ++i) {
        char c = text[i];
        if (isQuoted) {
            if (c != '"') fields.back() += c;
            else if (i + 1 < text.size() && text[i + 1] == '"') { fields.back() += '"'; ++i; }
            else isQuoted = false;
        } else if (c == '\n') {
            if (hasText) onRow(fields);
            fields.assign(1, std::string());
            hasText = false;
        } else if (c == ',') {
            fields.emplace_back();
            hasText = true;
        } else if (c == '"') {
            isQuoted = true;
            hasText = true;
        } else if (c != '\r') {
            fields.back() += c;
            hasText = true;
        }
    }
    if (isQuoted) return CsvTail::CutQuotedField;
    return hasText ? CsvTail::CutRow : CsvTail::None;
}

bool ReadTextFile(const std::filesystem::path& path, std::string& text) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

bool WriteTextFileWhole(const std::filesystem::path& path, const std::string& text, std::string& error) {
    // 1. write the temporary file
    std::filesystem::path partialPath = path;
    partialPath += ".partial";
    {
        std::ofstream out(partialPath, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out) {
            error = "could not write " + partialPath.u8string();
            return false;
        }
    }

    // 2. rename it
    //  - a program that is reading the old file can hold it for a moment, so
    //    a refused rename is tried again for up to two seconds
    for (int attempt = 0; attempt < 40; ++attempt) {
        if (MoveFileExW(partialPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        Sleep(50);
    }
    error = "could not replace " + path.u8string() + " (Windows error " + std::to_string(GetLastError()) + ")";
    return false;
}

bool GrowingCsvFile::Open(const std::filesystem::path& path, const std::vector<std::string>& columns, CsvTail tail, bool startOver) {
    Close();
    std::error_code ec;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);
    m_file = _wfopen(path.c_str(), startOver ? L"wb" : L"ab");
    if (!m_file) return false;

    // a buffer longer than any row, so each row reaches the file in one write
    std::setvbuf(m_file, nullptr, _IOFBF, 1 << 16);
    if (startOver) return WriteText(FormatCsvRow(columns));
    if (tail == CsvTail::CutQuotedField) return WriteText("\"\n");
    if (tail == CsvTail::CutRow) return WriteText("\n");
    return true;
}

bool GrowingCsvFile::AppendRow(const std::vector<std::string>& fields) {
    return WriteText(FormatCsvRow(fields));
}

bool GrowingCsvFile::WriteText(const std::string& text) {
    if (!m_file) return false;
    bool isWritten = std::fwrite(text.data(), 1, text.size(), m_file) == text.size();
    return std::fflush(m_file) == 0 && isWritten;
}

void GrowingCsvFile::Close() {
    if (m_file) std::fclose(m_file);
    m_file = nullptr;
}

// ---- run_info.json ----

// The version of docs/run_folder_format.md these files follow
static constexpr int kFormatVersion = 1;

std::string EngineVersion() {
    return FUSION2_VERSION;
}

static CPLJSONArray ToJsonArray(const std::vector<std::string>& values) {
    CPLJSONArray array;
    for (const auto& value : values) array.Add(value);
    return array;
}

static CPLJSONObject ToJsonObject(const SettingsMap& settings) {
    CPLJSONObject object;
    for (const auto& [name, value] : settings) object.Add(name, value);
    return object;
}

static SettingsMap ToSettingsMap(const CPLJSONObject& object) {
    SettingsMap settings;
    for (const auto& child : object.GetChildren()) settings[child.GetName()] = child.ToString();
    return settings;
}

static std::string ComputerName() {
    wchar_t buffer[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(buffer, &length)) return "";
    return std::filesystem::path(buffer).u8string();
}

bool WriteRunInfo(const std::filesystem::path& path, const RunInfo& info, std::string& error) {
    CPLJSONDocument document;
    CPLJSONObject root;

    // 1. who is running, and how far it is
    root.Add("format_version", kFormatVersion);
    root.Add("engine", std::string("FUSION2"));
    root.Add("engine_version", EngineVersion());
    root.Add("state", info.state);
    root.Add("process_id", static_cast<int>(GetCurrentProcessId()));
    root.Add("computer", ComputerName());
    root.Add("started_at", info.startedAt);
    root.Add("updated_at", CurrentTimestamp());
    root.Add("message", info.message);

    // 2. what is being run
    root.Add("command", ToJsonArray(info.command));
    root.Add("stages", ToJsonArray(info.stages));
    root.Add("settings", ToJsonObject(info.settings));

    // 3. the tile grid
    CPLJSONObject grid;
    grid.Add("min_x", info.grid.minX);
    grid.Add("min_y", info.grid.minY);
    grid.Add("max_x", info.grid.maxX);
    grid.Add("max_y", info.grid.maxY);
    grid.Add("tile_size_x", info.grid.tileSizeX);
    grid.Add("tile_size_y", info.grid.tileSizeY);
    grid.Add("buffer", info.grid.bufferDistance);
    grid.Add("fixed_tiles", info.grid.hasFixedTiles);
    root.Add("grid", grid);
    root.Add("crs_wkt", info.crsWkt);

    // 4. the settings behind each settings_key
    CPLJSONObject stageSettings;
    for (const auto& [key, entry] : info.stageSettings) {
        CPLJSONObject item;
        item.Add("stage", entry.stage);
        item.Add("settings", ToJsonObject(entry.settings));
        stageSettings.Add(key, item);
    }
    root.Add("stage_settings", stageSettings);

    document.SetRoot(root);
    return WriteTextFileWhole(path, document.SaveAsString(), error);
}

bool ReadRunInfo(const std::filesystem::path& path, RunInfo& info) {
    std::string text;
    if (!ReadTextFile(path, text)) return false;
    CPLJSONDocument document;
    if (text.empty() || !document.LoadMemory(text)) return false;
    CPLJSONObject root = document.GetRoot();

    if (root.GetInteger("format_version") != kFormatVersion) return false;

    info = RunInfo();
    info.state = root.GetString("state");
    info.startedAt = root.GetString("started_at");
    info.engineVersion = root.GetString("engine_version");
    info.message = root.GetString("message");
    info.crsWkt = root.GetString("crs_wkt");
    for (const auto& item : root.GetArray("command")) info.command.push_back(item.ToString());
    for (const auto& item : root.GetArray("stages")) info.stages.push_back(item.ToString());
    info.settings = ToSettingsMap(root.GetObj("settings"));
    info.grid.minX = root.GetDouble("grid/min_x");
    info.grid.minY = root.GetDouble("grid/min_y");
    info.grid.maxX = root.GetDouble("grid/max_x");
    info.grid.maxY = root.GetDouble("grid/max_y");
    info.grid.tileSizeX = root.GetDouble("grid/tile_size_x");
    info.grid.tileSizeY = root.GetDouble("grid/tile_size_y");
    info.grid.bufferDistance = root.GetDouble("grid/buffer");
    info.grid.hasFixedTiles = root.GetBool("grid/fixed_tiles");
    for (const auto& item : root.GetObj("stage_settings").GetChildren()) {
        info.stageSettings[item.GetName()] = {item.GetString("stage"), ToSettingsMap(item.GetObj("settings"))};
    }
    return true;
}

// ---- tiles.csv ----

bool WriteTilesCsv(const std::filesystem::path& path, const std::vector<TileInfo>& tiles, std::string& error) {
    std::string text = FormatCsvRow({"tile", "min_x", "min_y", "max_x", "max_y"});
    for (const auto& tile : tiles) {
        text += FormatCsvRow({tile.name, FormatNumber(tile.minX), FormatNumber(tile.minY),
                              FormatNumber(tile.maxX), FormatNumber(tile.maxY)});
    }
    return WriteTextFileWhole(path, text, error);
}

// ---- input files and input_files.csv ----

InputFileFacts DescribeInputFile(const std::filesystem::path& path) {
    InputFileFacts facts;
    std::error_code ec;
    facts.path = std::filesystem::absolute(path, ec).lexically_normal();
    facts.size = std::filesystem::file_size(path, ec);
    if (ec) facts.size = 0;
    auto modified = std::filesystem::last_write_time(path, ec);
    if (!ec) facts.modifiedTime = static_cast<long long>(modified.time_since_epoch().count());
    return facts;
}

std::vector<std::string> BuildInputKeys(const std::vector<TileInfo>& tiles, const TileGridSpec& spec,
                                        const std::vector<InputFileFacts>& files) {
    std::vector<std::string> keys(tiles.size());
    if (tiles.empty()) return keys;

    // 1. index the tiles by column and row, so each file is compared only
    //    with the tiles near it
    std::map<std::pair<long long, long long>, size_t> tileAt;
    long long lastCol = 0;
    long long lastRow = 0;
    for (size_t tile_i = 0; tile_i < tiles.size(); ++tile_i) {
        long long col = std::llround((tiles[tile_i].minX - spec.minX) / spec.tileSizeX);
        long long row = std::llround((tiles[tile_i].minY - spec.minY) / spec.tileSizeY);
        tileAt[{col, row}] = tile_i;
        lastCol = (std::max)(lastCol, col);
        lastRow = (std::max)(lastRow, row);
    }
    auto firstCell = [](double position, double size) {
        return static_cast<long long>((std::max)(0.0, std::floor(position / size) - 1.0));
    };
    auto lastCell = [](double position, double size, long long limit) {
        return static_cast<long long>((std::min)(static_cast<double>(limit), std::floor(position / size) + 1.0));
    };

    // 2. list each tile's files, in path order
    std::vector<size_t> order;
    for (size_t file_i = 0; file_i < files.size(); ++file_i) {
        if (files[file_i].isReadable) order.push_back(file_i);
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return files[a].path < files[b].path; });
    std::vector<std::string> fileLists(tiles.size());
    for (size_t file_i : order) {
        const InputFileFacts& file = files[file_i];
        std::string identity = file.path.u8string() + "|" + std::to_string(file.size) + "|" + std::to_string(file.modifiedTime) + "\n";
        long long colEnd = lastCell(file.maxX + spec.bufferDistance - spec.minX, spec.tileSizeX, lastCol);
        long long rowEnd = lastCell(file.maxY + spec.bufferDistance - spec.minY, spec.tileSizeY, lastRow);
        for (long long col = firstCell(file.minX - spec.bufferDistance - spec.minX, spec.tileSizeX); col <= colEnd; ++col) {
            for (long long row = firstCell(file.minY - spec.bufferDistance - spec.minY, spec.tileSizeY); row <= rowEnd; ++row) {
                auto found = tileAt.find({col, row});
                if (found == tileAt.end()) continue;
                const TileInfo& tile = tiles[found->second];
                bool isOutside = file.maxX < tile.bufferedMinX || file.minX > tile.bufferedMaxX ||
                                 file.maxY < tile.bufferedMinY || file.minY > tile.bufferedMaxY;
                if (!isOutside) fileLists[found->second] += identity;
            }
        }
    }

    // 3. turn each list into a key
    for (size_t tile_i = 0; tile_i < tiles.size(); ++tile_i) {
        if (!fileLists[tile_i].empty()) keys[tile_i] = HashText(fileLists[tile_i]);
    }
    return keys;
}

static const std::vector<std::string> kInputFileColumns = {
    "path", "status", "points_expected", "points_read", "min_x", "min_y", "max_x", "max_y", "message"
};

bool InputFileLog::Load(const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_file.Close();
    m_path = path;
    m_rows.clear();

    // 1. read the rows, finding columns by name; the last row of a path counts
    std::string text;
    ReadTextFile(path, text);
    std::unordered_map<std::string, size_t> columnAt;
    m_tail = ForEachCsvRow(text, [&](const std::vector<std::string>& fields) {
        if (columnAt.empty()) {
            for (size_t i = 0; i < fields.size(); ++i) columnAt[fields[i]] = i;
            return;
        }
        if (fields.size() < columnAt.size()) return; // a row that was cut off
        auto value = [&](const char* name) -> std::string {
            auto found = columnAt.find(name);
            return found == columnAt.end() ? std::string() : fields[found->second];
        };
        m_rows[value("path")] = {value("status"), value("points_expected"), value("points_read"),
                                 value("min_x"), value("min_y"), value("max_x"), value("max_y"), value("message")};
    });

    // 2. every column must be there
    m_hasHeader = !columnAt.empty();
    if (!m_hasHeader) return true;
    return std::all_of(kInputFileColumns.begin(), kInputFileColumns.end(),
                       [&](const std::string& column) { return columnAt.count(column) > 0; });
}

void InputFileLog::Append(const InputFileFacts& file, const std::string& status, const std::string& pointsRead, const std::string& message) {
    std::string path = file.path.u8string();
    Row row;
    row.status = status;
    row.pointsRead = pointsRead;
    row.message = message;
    if (file.isReadable) {
        row.pointsExpected = std::to_string(file.pointCount);
        row.minX = FormatNumber(file.minX);
        row.minY = FormatNumber(file.minY);
        row.maxX = FormatNumber(file.maxX);
        row.maxY = FormatNumber(file.maxY);
    }
    m_rows[path] = row;
    if (!m_file.IsOpen()) {
        if (!m_file.Open(m_path, kInputFileColumns, m_tail, !m_hasHeader)) return;
        m_hasHeader = true;
        m_tail = CsvTail::None;
    }
    m_file.AppendRow({path, row.status, row.pointsExpected, row.pointsRead, row.minX, row.minY, row.maxX, row.maxY, row.message});
}

void InputFileLog::RecordHeader(const InputFileFacts& file) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto found = m_rows.find(file.path.u8string());
    if (found != m_rows.end()) {
        const Row& row = found->second;
        bool isSameHeader = file.isReadable && row.status != "unreadable" &&
                            row.pointsExpected == std::to_string(file.pointCount) &&
                            row.minX == FormatNumber(file.minX) && row.minY == FormatNumber(file.minY) &&
                            row.maxX == FormatNumber(file.maxX) && row.maxY == FormatNumber(file.maxY);
        bool isStillUnreadable = !file.isReadable && row.status == "unreadable";
        if (isSameHeader || isStillUnreadable) return;
    }
    Append(file, file.isReadable ? "ok" : "unreadable", "", file.message);
}

void InputFileLog::RecordPointsRead(const InputFileFacts& file, uint64_t pointsRead, const std::string& message, bool forceDamaged) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string status = (forceDamaged || pointsRead < file.pointCount) ? "damaged" : "ok";
    std::string readText = std::to_string(pointsRead);
    auto found = m_rows.find(file.path.u8string());
    if (found != m_rows.end() && found->second.status == status && found->second.pointsRead == readText &&
        found->second.pointsExpected == std::to_string(file.pointCount)) {
        return;
    }
    Append(file, status, readText, message);
}

bool InputFileLog::HasProblem(const InputFileFacts& file) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto found = m_rows.find(file.path.u8string());
    return found != m_rows.end() && found->second.status != "ok";
}

void InputFileLog::Close() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_file.Close();
}

// ---- one run at a time ----

bool FolderLock::Acquire(const std::filesystem::path& processingDir) {
    Release();
    // no sharing, so a second open fails; Windows removes the file when the
    // handle closes, including when the program is stopped by force
    HANDLE handle = CreateFileW((processingDir / "run.lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    m_handle = handle;
    return true;
}

void FolderLock::Release() {
    if (m_handle) CloseHandle(static_cast<HANDLE>(m_handle));
    m_handle = nullptr;
}

} // namespace fusion::batch
