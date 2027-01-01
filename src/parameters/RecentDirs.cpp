#include"param_pch.hpp"
#include"RecentDirs.hpp"

#include<fstream>
#include<unordered_map>

namespace lazuli {
    namespace RecentDirs {
        namespace {
            std::mutex& mtx() { static std::mutex m; return m; }
            std::unordered_map<std::string, std::string>& store() {
                static std::unordered_map<std::string, std::string> s;
                return s;
            }
            bool& loaded() { static bool b = false; return b; }

            std::filesystem::path filePath() {
                return std::filesystem::path(executableFilePath()).parent_path()
                    / "lazulirecent_dirs.ini";
            }

            void loadLocked() {
                if (loaded()) return;
                loaded() = true;
                std::ifstream ifs(filePath());
                if (!ifs) return;
                std::string line;
                while (std::getline(ifs, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    auto eq = line.find('=');
                    if (eq == std::string::npos) continue;
                    std::string key = line.substr(0, eq);
                    std::string value = line.substr(eq + 1);
                    if (!key.empty() && !value.empty()) {
                        store()[key] = value;
                    }
                }
            }

            void saveLocked() {
                std::filesystem::path final = filePath();
                std::filesystem::path tmp = final;
                tmp += ".tmp";
                {
                    std::ofstream ofs(tmp);
                    if (!ofs) return;
                    for (const auto& kv : store()) {
                        ofs << kv.first << "=" << kv.second << "\n";
                    }
                }
                std::error_code ec;
                std::filesystem::rename(tmp, final, ec);
                if (ec) {
                    std::filesystem::remove(tmp, ec);
                }
            }
        }

        std::string get(const std::string& key) {
            std::lock_guard<std::mutex> g(mtx());
            loadLocked();
            auto it = store().find(key);
            return it == store().end() ? std::string{} : it->second;
        }

        void set(const std::string& key, const std::string& dir) {
            if (key.empty()) return;
            std::lock_guard<std::mutex> g(mtx());
            loadLocked();
            if (dir.empty()) {
                store().erase(key);
            }
            else {
                store()[key] = dir;
            }
            saveLocked();
        }
    }
}
