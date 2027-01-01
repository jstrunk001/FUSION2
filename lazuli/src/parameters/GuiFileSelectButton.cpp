#include"param_pch.hpp"
#include"GuiFileSelectButton.hpp"
#include"RecentDirs.hpp"

namespace lazuli {
    FileSelectButton::FileSelectButton(const std::string& guiDesc, const std::string& cmdName)
        : GuiCmdElement(guiDesc, cmdName)
    {
    }
    FileSelectButton::FileSelectButton(const std::string& guiDesc, const std::string& cmdName, const std::string& cmdDescription)
        : GuiCmdElement(guiDesc, cmdName, cmdDescription)
    {
    }
    void FileSelectButton::addToCmd(BoostOptDesc& visible,
        BoostOptDesc& hidden)
    {
        addToCmdBase<std::string>(visible, hidden, &_boostString);
    }
    std::ostream& FileSelectButton::printToIni(std::ostream& o) const
    {
        o << _cmdName << "=" << _currentPath << "\n";
        return o;
    }
    bool FileSelectButton::renderGui()
    {
        if (!_lastDirSeeded) {
            if (_lastDir.empty()) {
                _lastDir = RecentDirs::get(_cmdName);
            }
            _lastDirSeeded = true;
        }
        std::string label = _guiDesc;
        label += "##" + _cmdName;
        bool changed = false;
        if (ImGui::Button(label.c_str())) {
            NFD::OpenDialog(_nfdPath, nullptr, 0,
                _lastDir.empty() ? nullptr : _lastDir.c_str());
        }
        if (_nfdPath) {
            _currentPath = _nfdPath.get();
            _lastDir = std::filesystem::path(_currentPath).parent_path().string();
            RecentDirs::set(_cmdName, _lastDir);
            changed = true;
            _nfdPath.reset();
        }
        displayHelp();
        return changed;
    }
    bool FileSelectButton::importFromBoost()
    {
        if (_boostString.empty()) {
            return false;
        }
        _currentPath = _boostString;
        _lastDir = std::filesystem::path(_currentPath).parent_path().string();
        _lastDirSeeded = true;
        return true;
    }
    std::string FileSelectButton::currentPath() const
    {
        return _currentPath;
    }
    void FileSelectButton::setPath(const std::string& s)
    {
        _currentPath = s;
        if (!s.empty()) {
            _lastDir = std::filesystem::path(s).parent_path().string();
            _lastDirSeeded = true;
        }
    }
}