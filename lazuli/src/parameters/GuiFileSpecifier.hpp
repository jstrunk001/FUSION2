#pragma once
#ifndef LP_GUIFILESPECIFIER_H
#define LP_GUIFILESPECIFIER_H

#include"GuiCmdElement.hpp"
#include<atomic>
#include<thread>
#include<algorithm>
#include<optional>
#ifdef _MSC_VER
#include<excpt.h>
#endif

namespace lazuli {

	//abstracted for dependency injection; mocked version in test code
	class FileSystemWrapper {
	public:
		virtual ~FileSystemWrapper() = default;
        virtual std::vector<std::filesystem::path> listDirectory(const std::filesystem::path& dirPath) const = 0;
        virtual bool isDirectory(const std::filesystem::path& path) const = 0;
		virtual bool isRegularFile(const std::filesystem::path& path) const = 0;
	};
	class RealFileSystem : public FileSystemWrapper {
	public:
		std::vector<std::filesystem::path> listDirectory(const std::filesystem::path& dirPath) const override;
		bool isDirectory(const std::filesystem::path& path) const override;
		bool isRegularFile(const std::filesystem::path& path) const override;
	};

	class FileSpecifierSet : public GuiCmdElement {
	public:
		FileSpecifierSet(const std::string& guiDesc, const std::string& cmdName,
			const std::string& cmdDescription,
			const std::vector<std::string>& wildcards,
			std::unique_ptr<nfdnfilteritem_t>&& fileFilter);

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;
		std::ostream& printToIni(std::ostream& o) const override;

		bool renderGui() override;

		bool importFromBoost() override;

        void addSpecifier(const std::string& specifier);

		const std::unordered_set<std::string>& getSpecifiers() const;

		template<class OPENER, class RETURNTYPE>
		std::vector<RETURNTYPE> getFiles(const OPENER& opener, const FileSystemWrapper* fileSystem) const;

		//uses the real filesystem
		template<class OPENER, class RETURNTYPE>
		std::vector<RETURNTYPE> getFiles(const OPENER& opener) const;

	private:
		std::unordered_set<std::string> _fileSpecsSet;
		std::vector<std::string> _fileSpecsBoost;
		NFD::UniquePathU8 _nfdFolder;
		NFD::UniquePathSet _nfdFiles;
		bool _recursiveCheck = true;
		std::unique_ptr<nfdnfilteritem_t> _fileFilter;
		std::vector<std::string> _wildcards;
		std::string _lastDir;
		bool _lastDirSeeded = false;
	};


#ifdef _MSC_VER
	// ── SEH-safe opener invocation ──────────────────────────────────────────
	// getFiles() opens thousands of LAS/raster headers in parallel; on a network
	// share a single corrupt or transiently-unreadable file can make the native
	// LAS/GDAL reader raise a hard structured exception (e.g. access violation
	// 0xC0000005). Under MSVC's default /EHsc that SEH is NOT caught by catch(...),
	// so one bad file crashes the entire run with nothing logged. These helpers
	// wrap the opener in __try/__except so the offending file is skipped instead.
	namespace detail {
		// The C++ work (running the user-supplied opener) must live in its own
		// function: a function containing __try/__except may not also hold local
		// C++ objects that require stack unwinding (MSVC C2712). Same split as the
		// vendored googletest SEH handler.
		template<class OPENER, class RETURNTYPE>
		void runOpenerInto(const OPENER& opener, const std::filesystem::path& p,
			std::optional<RETURNTYPE>& out)
		{
			out.emplace(opener(p));
		}

		// Let genuine C++ exceptions (MSVC EH magic 0xE06D7363) propagate to the
		// surrounding catch(...); only swallow true structured exceptions.
		inline int openerSehFilter(unsigned long code)
		{
			return code == 0xE06D7363ul ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
		}

		// Returns true and fills `out` on success; returns false if a structured
		// exception fired inside the opener (caller then skips the file).
		template<class OPENER, class RETURNTYPE>
		bool runOpenerSehSafe(const OPENER& opener, const std::filesystem::path& p,
			std::optional<RETURNTYPE>& out)
		{
			__try {
				runOpenerInto(opener, p, out);
				return true;
			}
			__except (openerSehFilter(GetExceptionCode())) {
				return false;
			}
		}
	}
#endif

	template<class OPENER, class RETURNTYPE>
	inline std::vector<RETURNTYPE> FileSpecifierSet::getFiles(const OPENER& opener, const FileSystemWrapper* fileSystem) const
	{
		namespace fs = std::filesystem;

		// Cat 35A: split file identification into two phases.
		//
		// Phase 1 (single-threaded): enumerate filesystem state — recurse into directories,
		// expand wildcards, collect every path the original loop would have invoked opener()
		// on. Only cheap FS metadata calls happen here.
		//
		// Phase 2 (parallel): call opener(path) for each candidate using a small thread pool.
		// opener() is what dominates wall time when input lives on a network share: each call
		// performs a GDAL or LAS header read with a per-file round-trip cost. Parallelising
		// this phase cuts identification time from minutes-to-hours down to seconds-to-minutes
		// on SMB-hosted datasets.

		std::vector<fs::path> candidates;
		std::queue<std::string> toCheck;

		for (const std::string& spec : _fileSpecsSet) {
			toCheck.push(spec);
		}

		while (toCheck.size()) {
			fs::path specPath{ toCheck.front() };
			toCheck.pop();

			//specified directories get searched recursively
			if (fileSystem->isDirectory(specPath)) {
				for (const std::filesystem::path& subpath : fileSystem->listDirectory(specPath)) {
					toCheck.push(subpath.string());
				}
				//because of the dumbass ESRI grid format, I have to try to open folders as rasters as well
				candidates.push_back(specPath);
			}

			if (fileSystem->isRegularFile(specPath)) {
				candidates.push_back(specPath);
			}

			//wildcard specifiers (e.g. C:\data\*.laz) are basically a non-recursive directory check with an extension
			if (specPath.has_filename()) {
				if (fileSystem->isDirectory(specPath.parent_path())) {
					std::regex wildcard{ "^\\*\\..+" };
					std::string ext = "";
					if (std::regex_match(specPath.filename().string(), wildcard)) {
						ext = specPath.extension().string();
					}

					if (ext.size()) {
						for (auto& subpath : fileSystem->listDirectory(specPath.parent_path())) {
							if (subpath.has_extension() && subpath.extension() == ext || ext == ".*") {
								toCheck.push(subpath.string());
							}
						}
					}
				}
			}
		}

		if (candidates.empty()) {
			return std::vector<RETURNTYPE>{};
		}

		// Cap at 16 threads — SMB shares commonly throttle past that point, and
		// 16 is plenty parallelism for the GDAL/LAS header read.
		unsigned int hw = std::thread::hardware_concurrency();
		if (hw == 0) hw = 4;
		const unsigned int kThreadCap = 16u;
		const unsigned int nThreads = std::min(
			std::min(hw, kThreadCap),
			static_cast<unsigned int>(candidates.size())
		);

		std::vector<std::vector<RETURNTYPE>> perThread(nThreads);
		std::atomic<size_t> next{ 0 };

		auto worker = [&](unsigned int threadIdx) {
			auto& out = perThread[threadIdx];
			for (;;) {
				size_t i = next.fetch_add(1, std::memory_order_relaxed);
				if (i >= candidates.size()) break;
				try {
#ifdef _MSC_VER
					// Skip files whose header read raises a structured exception
					// (access violation, etc.) instead of crashing the process.
					std::optional<RETURNTYPE> value;
					if (detail::runOpenerSehSafe(opener, candidates[i], value) && value.has_value()) {
						out.push_back(std::move(*value));
					}
#else
					out.push_back(opener(candidates[i]));
#endif
				}
				catch (...) {}
			}
		};

		std::vector<std::thread> workers;
		workers.reserve(nThreads);
		for (unsigned int t = 0; t < nThreads; ++t) {
			workers.emplace_back(worker, t);
		}
		for (auto& w : workers) w.join();

		size_t total = 0;
		for (const auto& v : perThread) total += v.size();

		std::vector<RETURNTYPE> fileList;
		fileList.reserve(total);
		for (auto& v : perThread) {
			for (auto& item : v) {
				fileList.push_back(std::move(item));
			}
		}
		return fileList;
	}
	template<class OPENER, class RETURNTYPE>
	inline std::vector<RETURNTYPE> FileSpecifierSet::getFiles(const OPENER& opener) const
	{
        RealFileSystem fileSystem = RealFileSystem{};
        return getFiles<OPENER, RETURNTYPE>(opener, &fileSystem);
	}
}

#endif