#pragma once
#ifndef LP_LASFILEPARAMETER_H
#define LP_LASFILEPARAMETER_H

#include"Parameter.hpp"
#include<set>

namespace lazuli {

	class PointSource;

	// An input file that was refused when its header was read
	struct RejectedInputFile {
		std::string path;
		std::string reason;
		// Filled when the header itself could be read, in which case the file is
		// damaged rather than unreadable. The extent is in the file's own CRS until
		// LasFileParameter::prepareForRun() converts it to the output CRS.
		bool isHeaderRead = false;
		uint64_t pointsExpected = 0;
		Extent extent;
	};

	class LasFileParameter : public Parameter {
		class LasOpenerAbstract;
		friend class MockLasOpener;
	public:

		LasFileParameter();
		LAZULI_PARAMETER_REGISTER_DECLARE;

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;

		std::ostream& printToIni(std::ostream& o) override;

		ParamCategory getCategory() const override;

		void renderGui() override;

		void importFromBoost() override;
		void updateUnits() override;

		bool prepareForRun() override;
		void cleanAfterRun() override;

		void reset() override;

		const Extent& getFullExtent();
		const std::vector<Extent>& sortedLasExtents();
		const std::vector<std::string>& lasFileNames();

		// Files that matched the input specifiers but could not be used
		const std::vector<RejectedInputFile>& rejectedFiles();

		// The vertical unit file n declares (or was given by the user)
		LinearUnit nativeZUnit(size_t n);

		LasReader getLas(size_t n);

		bool isRasterMode() const;
		std::unique_ptr<PointSource> getRasterPointSource(size_t n);
		std::optional<Alignment> firstRasterAlignment();

		std::optional<LinearUnit> lasZUnits();
		LinearUnit firstNativeZUnit();

		// Cat 22 preview support — synchronously samples native Z units from up
		// to `sampleSize` randomly-chosen LAS files matching the current
		// specifiers. Reads LAS headers only (no point data) — typical cost is
		// a few hundred ms per file on SMB shares. Returns the most common
		// native Z unit across the sample, or an empty optional if no LAS
		// files match or none could be read.
		//
		// This does NOT call prepareForRun — it's the cheap path used by the
		// Processing Options tab to display a realistic preview k without
		// scanning every file in the input set.
		std::optional<LinearUnit> sampleNativeZUnit(size_t sampleSize = 10) const;

		// True when the user has entered at least one file/folder specifier.
		// Cheap — no filesystem traversal. Used by VertUnitsParameter to
		// decide whether it's worth kicking off sampleNativeZUnit.
		bool hasAnySpecifier() const;

		std::shared_ptr<VectorDataset<Polygon>> lasFileLayout();

		void setFileSystemWrapperForTests(std::unique_ptr<FileSystemWrapper>&& fsWrapper);
        void setLasOpenerForTests(std::unique_ptr<LasOpenerAbstract>&& lasOpener);

	private:
		FileSpecifierSet _specifiers{ "Las","las",
		"Specify input point cloud (las/laz) files in one of three ways:\n"
			"\tAs a file name pointing to a point cloud file\n"
			"As a folder name, which will haves it and its subfolders searched for .las or .laz files\n"
			"As a folder name with a wildcard specifier, e.g. C:\\data\\*.laz\n"
			"This option can be specified multiple times",
			{"*.las","*.laz"},std::make_unique<nfdnfilteritem_t>(L"LAS Files", L"las,laz") };

		FileSpecifierSet _rasterSpecifiers{ "Raster","raster-input",
		"Specify input canopy height or surface model raster files in one of three ways:\n"
			"\tAs a file name pointing to a raster file\n"
			"As a folder name, which will have it and its subfolders searched for raster files\n"
			"As a folder name with a wildcard specifier, e.g. C:\\data\\*.tif\n"
			"This option can be specified multiple times. Do not combine with las=.",
			{"*.*"},std::make_unique<nfdnfilteritem_t>(L"Raster Files", L"tif,tiff,img,vrt,asc") };

		Title _title{ "Input Data (LAS/LAZ or Raster)" };

		bool _isRasterMode = false;
		int _guiInputMode = 0; // 0 = LAS/LAZ, 1 = Raster

		std::vector<std::string> _lasFileNames;
		std::vector<Extent> _lasExtents;
		std::vector<LinearUnit> _nativeZUnits;
		std::vector<RejectedInputFile> _rejectedFiles;
		std::vector<Alignment> _rasterAligns;
		Extent _fullExtent;
		std::shared_ptr<VectorDataset<Polygon>> _lasLayout;

		struct RasterFileAlignment {
			std::filesystem::path file;
			Alignment align;
		};
		class RasterOpener {
		public:
			RasterFileAlignment operator()(const std::filesystem::path& f) const;
		};
		friend bool operator<(const LasFileParameter::RasterFileAlignment& a, const LasFileParameter::RasterFileAlignment& b);

		bool _prepareRasterRun();

		struct LasFileExtent {
			std::filesystem::path file;
			LasExtent ext;
		};
		class LasOpenerAbstract {
		public:
			virtual ~LasOpenerAbstract() = default;
            virtual LasFileExtent operator()(const std::filesystem::path& f) const = 0;
			// The files refused since the last call
			virtual std::vector<RejectedInputFile> takeRejected() const { return {}; }
		};
		class LasOpener : public LasOpenerAbstract {
		public:

			LasOpener();

			LasFileExtent operator()(const std::filesystem::path& f) const override;
			std::vector<RejectedInputFile> takeRejected() const override;

		private:
			// Headers are read by several threads at once. A file stays in _opening if
			// reading it crashed (the caller catches the crash and moves on).
			mutable std::mutex _mut;
			mutable std::set<std::string> _opening;
			mutable std::vector<RejectedInputFile> _rejected;
		};
		friend bool operator<(const LasFileParameter::LasFileExtent& a, const LasFileParameter::LasFileExtent& b);

        std::unique_ptr<LasOpenerAbstract> _mockedLasOpener = std::unique_ptr<LasOpenerAbstract>(new LasOpener{});
        std::unique_ptr<FileSystemWrapper> _fsWrapper = std::unique_ptr<FileSystemWrapper>(new RealFileSystem{});

		bool _runPrepared = false;

		RadioSelect<UnitDecider, LinearUnit> _unit{ "Vertical units in laz files:","las-units" };
		CRSInput _crs{ "Laz CRS:","las-crs","Infer from files" };
		bool _displayCrsWindow = false;

		bool _displayAdvancedOptions = false;
		void _renderAdvancedOptions();

		bool _warnedAboutVersionMinor = false;

		void _applyDebugRunFilter();
	};
}

#endif