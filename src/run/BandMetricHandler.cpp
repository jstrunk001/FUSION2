#include"run_pch.hpp"
#include"BandMetricHandler.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\utils\VrtWriter.hpp"

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(BandMetricHandler);

	BandMetricHandler::BandMetricHandler(ParamGetter* p) : ProductHandler(p), _getter(p) {}

	void BandMetricHandler::reset()
	{
		*this = BandMetricHandler(_getter);
	}

	bool BandMetricHandler::doThisProduct()
	{
		// intensity metrics are the int_* bands of the point metrics; this
		// handler computes the spectral (R, G, B, NIR) metrics only
		return _getter->doSpectralMetrics();
	}

	std::string BandMetricHandler::name()
	{
		return "Band Metrics";
	}

	void BandMetricHandler::prepareForRun()
	{
		namespace fs = std::filesystem;
		tryRemove(parentDir() / "SpectralMetrics");

		// Determine enabled channels from parameters and input file formats
		_enabledChannels = 0;
		_presentSpectral = 0;
		_hasSpectral = false;

		if (_getter->doSpectralMetrics()) {
			// Scan input file headers for spectral point formats
			ParameterManager& pm = parameterManager();
			bool anyRGB = false, anyNIR = false;
			std::vector<std::string> missingSpectral;
			const size_t nFiles = _getter->lasExtents().size();
			for (size_t i = 0; i < nFiles; ++i) {
				LasReader lr = pm.getLas(i);
				uint8_t fmt = lr.pointFormat();
				bool hasRGB = (fmt == 2 || fmt == 3 || fmt == 5 || fmt == 7 || fmt == 8 || fmt == 10);
				bool hasNIR = (fmt == 8 || fmt == 10);
				if (hasRGB) { anyRGB = true; }
				if (hasNIR) { anyNIR = true; }
				if (!hasRGB) {
					missingSpectral.push_back(lr.filename());
				}
			}

			if (!anyRGB) {
				LazuliLogger::getLogger().logWarning(
					"Spectral metrics requested but no input LAS files carry spectral bands — spectral metrics disabled.");
			}
			else {
				_hasSpectral = true;
				_enabledChannels |= (1u << BandMetricCalculator::CH_R);
				_enabledChannels |= (1u << BandMetricCalculator::CH_G);
				_enabledChannels |= (1u << BandMetricCalculator::CH_B);
				_presentSpectral |= (1u << BandMetricCalculator::CH_R);
				_presentSpectral |= (1u << BandMetricCalculator::CH_G);
				_presentSpectral |= (1u << BandMetricCalculator::CH_B);
				if (anyNIR) {
					_enabledChannels |= (1u << BandMetricCalculator::CH_NIR);
					_presentSpectral |= (1u << BandMetricCalculator::CH_NIR);
				}
				if (!missingSpectral.empty()) {
					std::ostringstream oss;
					oss << missingSpectral.size() << " LAS file(s) have no spectral bands and will not contribute spectral values.";
					LazuliLogger::getLogger().logWarning(oss.str());
				}
			}
		}

		BandMetricCalculator::setInfo(_enabledChannels, _getter->bandCanopyCutoff());

		// Build nLaz count raster
		_nLaz = Raster<int>(*_getter->metricAlign());
		for (const Extent& e : _getter->lasExtents()) {
			for (cell_t cell : CellIterator(_nLaz, metricCellExtent(e, *_getter->metricAlign()), SnapType::out)) {
				_nLaz[cell].has_value() = true;
				_nLaz[cell].value()++;
			}
		}

		// Allocate calculator raster
		_bmc = std::make_unique<Raster<BandMetricCalculator>>(*_getter->metricAlign());

		_initMetrics();
	}

	void BandMetricHandler::_initMetrics()
	{
		namespace fs = std::filesystem;
		using bmc = BandMetricCalculator;
		using MetricFunc = BandRaster::MetricFunc;
		const fs::path spectralDir  = parentDir() / "SpectralMetrics";
		const bool adv = _getter->doAdvancedBandMetrics();

		// Build the list of (channel, metricName, func) combinations to output,
		// one set per spectral channel present in the input.
		struct MetricDef {
			const char* baseName;
			MetricFunc  fun;
			bool        advanced;
		};

		static const MetricDef defs[] = {
			{"Mean",    &bmc::mean,  false},
			{"StdDev",  &bmc::stdDev, true},
			{"P25",     &bmc::p25,   false},
			{"P50",     &bmc::p50,   false},
			{"P75",     &bmc::p75,   false},
			{"P95",     &bmc::p95,   false},
			{"P05",     &bmc::p05,   true},
			{"P10",     &bmc::p10,   true},
			{"P15",     &bmc::p15,   true},
			{"P20",     &bmc::p20,   true},
			{"P30",     &bmc::p30,   true},
			{"P35",     &bmc::p35,   true},
			{"P40",     &bmc::p40,   true},
			{"P45",     &bmc::p45,   true},
			{"P55",     &bmc::p55,   true},
			{"P60",     &bmc::p60,   true},
			{"P65",     &bmc::p65,   true},
			{"P70",     &bmc::p70,   true},
			{"P80",     &bmc::p80,   true},
			{"P85",     &bmc::p85,   true},
			{"P90",     &bmc::p90,   true},
			{"P99",     &bmc::p99,   true},
		};

		auto addChannelMetrics = [&](size_t ch, const fs::path& dir) {
			for (const auto& d : defs) {
				if (d.advanced && !adv) continue;
				BandRaster br;
				br.name    = std::string(_chPrefix[ch]) + "_" + d.baseName;
				br.channel = ch;
				br.fun     = d.fun;
				fs::path path = getFullFilename(dir, br.name, OutputUnitLabel::Unitless);
				br.raster.create(path, *_getter->metricAlign());
				_metrics.push_back(std::move(br));
			}
		};

		if (_hasSpectral) {
			if (_presentSpectral & (1u << bmc::CH_R)) addChannelMetrics(bmc::CH_R, spectralDir);
			if (_presentSpectral & (1u << bmc::CH_G)) addChannelMetrics(bmc::CH_G, spectralDir);
			if (_presentSpectral & (1u << bmc::CH_B)) addChannelMetrics(bmc::CH_B, spectralDir);
			if (_presentSpectral & (1u << bmc::CH_NIR)) addChannelMetrics(bmc::CH_NIR, spectralDir);
		}
	}

	void BandMetricHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.beginVerboseBenchmarkTimer("Assigning points to band metric cells");

		for (const LasPoint& p : points) {
			cell_t cell = _getter->metricAlign()->cellFromXYUnsafe(p.x, p.y);
			std::lock_guard lock{ _getter->cellMutex(cell) };
			_bmc->atCellUnsafe(cell).value().addPoint(p);
		}

		log.pauseVerboseBenchmarkTimer("Assigning points to band metric cells");
	}

	void BandMetricHandler::_processBMCCell(cell_t cell)
	{
		BandMetricCalculator& calc = _bmc->atCellUnsafe(cell).value();
		for (BandRaster& br : _metrics) {
			std::optional<metric_t> result = (calc.*br.fun)(br.channel);
			if (result.has_value()) {
				br.raster.accumulateCell(cell, result.value());
			}
		}
		calc.cleanUp();
	}

	void BandMetricHandler::finishLasFile(const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.endVerboseBenchmarkTimer("Assigning points to band metric cells");
		log.beginVerboseBenchmarkTimer("Calculating band metrics");

		for (cell_t cell : CellIterator(_nLaz, metricCellExtent(e, *_getter->metricAlign()), SnapType::out)) {
			std::scoped_lock lock{ _getter->cellMutex(cell) };
			_nLaz.atCellUnsafe(cell).value()--;
			if (_nLaz.atCellUnsafe(cell).value() != 0) continue;
			_processBMCCell(cell);
		}

		for (BandRaster& br : _metrics) {
			br.raster.flushPending();
		}

		log.endVerboseBenchmarkTimer("Calculating band metrics");
	}

	void BandMetricHandler::skipLasFile(const Extent& e, size_t index)
	{
		finishLasFile(e, index);
	}

	void BandMetricHandler::handleDem(const Raster<coord_t>& dem, size_t index) {}
	void BandMetricHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) {}

	void BandMetricHandler::cleanup()
	{
		for (BandRaster& br : _metrics) {
			br.raster.close();
		}

		// 7F: one multiband VRT combining all spectral channels (R/G/B/NIR)
		namespace fs = std::filesystem;
		const fs::path spectralDir  = parentDir() / "SpectralMetrics";

		std::vector<std::pair<std::string, fs::path>> spectralBands;
		for (const BandRaster& br : _metrics) {
			fs::path path = getFullFilename(spectralDir, br.name, OutputUnitLabel::Unitless);
			spectralBands.emplace_back(br.name, path);
		}

		// Spectral RGB default: natural true-color (Red/Green/Blue channel means).
		if (!spectralBands.empty()) {
			const std::array<std::string, 3> spectralRgb =
				{ "Red_Mean", "Green_Mean", "Blue_Mean" };
			VrtWriter::writeMultibandVrt(spectralDir / "SpectralMetrics.vrt",
				spectralBands, spectralRgb);
		}

		_metrics.clear();
		_bmc.reset();
	}

	void BandMetricHandler::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Band Metrics");
		std::ostringstream oss;
		oss << "The SpectralMetrics folder contains quantile statistics "
			"calculated on the spectral channel values of canopy returns. "
			"Intensity metrics are the int_* bands of the point metrics. "
			"Canopy returns are those at least "
			<< pdf.numberWithUnits(_getter->bandCanopyCutoff(), _getter->unitSingular(), _getter->unitPlural())
			<< " above the ground. "
			"Metrics are computed per output cell using all returns above the canopy threshold.";
		pdf.writeTextBlockWithWrap(oss.str());

		if (_hasSpectral) {
			pdf.writeSubsectionTitle("Spectral metrics");
			std::ostringstream spec;
			spec << "File names follow the pattern <channel>_<statistic>. Channels present: ";
			if (_presentSpectral & (1u << BandMetricCalculator::CH_R))   spec << "Red ";
			if (_presentSpectral & (1u << BandMetricCalculator::CH_G))   spec << "Green ";
			if (_presentSpectral & (1u << BandMetricCalculator::CH_B))   spec << "Blue ";
			if (_presentSpectral & (1u << BandMetricCalculator::CH_NIR)) spec << "NIR ";
			spec << ". Computed from the uint16 spectral value of each canopy return. Unitless. "
				"A companion SpectralMetrics.vrt file is written in the SpectralMetrics directory; "
				"opening it in QGIS or ArcGIS loads every <channel>_<statistic> as a band of a "
				"single raster. Red_Mean, Green_Mean, and Blue_Mean are tagged as Red, Green, and "
				"Blue respectively by default, so the VRT renders as a natural true-color composite.";
			pdf.writeTextBlockWithWrap(spec.str());
		}
	}
}
