#include"param_pch.hpp"
#include"GuiFileSpecifier.hpp"
#include"RecentDirs.hpp"

namespace lazuli {
	FileSpecifierSet::FileSpecifierSet(const std::string& guiDesc, const std::string& cmdName,
		const std::string& cmdDescription,
		const std::vector<std::string>& wildcards, std::unique_ptr<nfdnfilteritem_t>&& fileFilter)
		: GuiCmdElement(guiDesc, cmdName, cmdDescription), _fileFilter(std::move(fileFilter)), _wildcards(wildcards)
	{
	}
	void FileSpecifierSet::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden)
	{
		addToCmdBase(visible, hidden, &_fileSpecsBoost);
	}
	std::ostream& FileSpecifierSet::printToIni(std::ostream& o) const
	{
		for (const std::string& s : _fileSpecsSet) {
			o << _cmdName << "=" << s << "\n";
		}

		return o;
	}
	bool FileSpecifierSet::renderGui() {

		if (!_lastDirSeeded) {
			if (_lastDir.empty()) {
				_lastDir = RecentDirs::get(_cmdName);
			}
			_lastDirSeeded = true;
		}

		bool changed = false;

		std::string buttonText = "Add " + _guiDesc + " Files";
		auto filterptr = _fileFilter ? _fileFilter.get() : nullptr;
		int filtercnt = _fileFilter ? 1 : 0;
		if (ImGui::Button(buttonText.c_str())) {
			// nfdnfilteritem_t selects the narrow (wchar_t on Win) overload of
			// OpenDialogMultiple, so the defaultPath must be the same native
			// string type. filesystem::path::c_str() returns native chars:
			// wchar_t* on Windows, char* on POSIX — matching nfdnchar_t on both.
			std::filesystem::path lastDirPath = _lastDir;
			NFD::OpenDialogMultiple(_nfdFiles, filterptr, filtercnt,
				_lastDir.empty() ? nullptr : lastDirPath.c_str());
		}
		nfdpathsetsize_t selectedFileCount = 0;
		if (_nfdFiles) {
			NFD::PathSet::Count(_nfdFiles, selectedFileCount);
			std::string firstPickedPath;
			for (nfdpathsetsize_t i = 0; i < selectedFileCount; ++i) {
				NFD::UniquePathSetPathU8 path;
				NFD::PathSet::GetPath(_nfdFiles, i, path);
				if (i == 0) firstPickedPath = path.get();
				_fileSpecsSet.insert(path.get());
			}
			if (!firstPickedPath.empty()) {
				_lastDir = std::filesystem::path(firstPickedPath).parent_path().string();
				RecentDirs::set(_cmdName, _lastDir);
			}
			_nfdFiles.reset();
			changed = true;
		}

		ImGui::SameLine();
		buttonText = "Add " + _guiDesc + " Folder";
		if (ImGui::Button(buttonText.c_str())) {
			NFD::PickFolder(_nfdFolder,
				_lastDir.empty() ? nullptr : _lastDir.c_str());
		}
		if (_nfdFolder) {
			std::string pickedFolder = _nfdFolder.get();
			if (_recursiveCheck) {
				_fileSpecsSet.insert(pickedFolder);
			}
			else {
				for (const std::string& s : _wildcards) {
					_fileSpecsSet.insert(pickedFolder + std::string("\\") + s);
				}
			}
			_lastDir = pickedFolder;
			RecentDirs::set(_cmdName, _lastDir);
			_nfdFolder.reset();
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Remove All")) {
			_fileSpecsSet.clear();
		}

		ImGui::Checkbox("Add subfolders", &_recursiveCheck);
		displayHelp();

		ImGuiWindowFlags window_flags = ImGuiWindowFlags_HorizontalScrollbar;
		std::string childname = "##" + _cmdName;
		ImGui::BeginChild(childname.c_str(), ImVec2(ImGui::GetContentRegionAvail().x - 2, ImGui::GetContentRegionAvail().y), true, window_flags);
		for (const std::string& s : _fileSpecsSet) {
			ImGui::Text(s.c_str());
		}
		ImGui::EndChild();

		return changed;
	}
	bool FileSpecifierSet::importFromBoost()
	{
		bool changed = _fileSpecsBoost.size();
		for (const std::string& s : _fileSpecsBoost) {
			_fileSpecsSet.insert(s);
		}
		if (!_fileSpecsBoost.empty()) {
			const std::string& last = _fileSpecsBoost.back();
			std::filesystem::path p(last);
			// .ini entries may be folders (recursive add) or wildcards
			// (C:\foo\*.las). parent_path correctly yields C:\foo in both cases;
			// for a folder entry, parent_path yields its parent — also reasonable.
			std::filesystem::path parent = p.parent_path();
			if (!parent.empty()) {
				_lastDir = parent.string();
				_lastDirSeeded = true;
			}
		}
		_fileSpecsBoost.clear();
		return changed;
	}
	const std::unordered_set<std::string>& FileSpecifierSet::getSpecifiers() const
	{
		return _fileSpecsSet;
	}
	std::vector<std::filesystem::path> RealFileSystem::listDirectory(const std::filesystem::path& dirPath) const
	{
		std::vector<std::filesystem::path> entries;
		for (const auto& entry : std::filesystem::directory_iterator(dirPath)) {
			entries.push_back(entry.path());
		}
		return entries;
	}
	bool RealFileSystem::isDirectory(const std::filesystem::path& path) const
	{
		return std::filesystem::is_directory(path);
	}
	bool RealFileSystem::isRegularFile(const std::filesystem::path& path) const
	{
		return std::filesystem::is_regular_file(path);
	}

	void FileSpecifierSet::addSpecifier(const std::string& specifier)
	{
        _fileSpecsSet.insert(specifier);
	}
}