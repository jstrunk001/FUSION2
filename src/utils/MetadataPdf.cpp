#include"MetadataPdf.hpp"
#include"LazuliLogger.hpp"
#include<algorithm>
#include<cassert>
#include<queue>
#include<iomanip>
#include<sstream>

namespace lazuli {
	MetadataPdf::MetadataPdf()
	{
		auto error_handler = [](
			HPDF_STATUS error_no,
			HPDF_STATUS detail_no,
			void* user_data) {
				std::stringstream ss;
				ss << "PDF Error: status=0x" << std::hex << error_no
					<< " detail=0x" << detail_no;
				LazuliLogger::getLogger().logError(ss.str());
#ifndef NDEBUG
				assert(false);
#endif
		};
		_doc = HPDF_New(error_handler, nullptr);
		_normalFont = HPDF_GetFont(_doc, "Times-Roman", nullptr);
		_boldFont = HPDF_GetFont(_doc, "Times-Bold", nullptr);
	}
	MetadataPdf::~MetadataPdf()
	{
		HPDF_Free(_doc);
	}
	void MetadataPdf::writeLeftAlignedTextLine(const std::string& text, HPDF_Font font, HPDF_REAL size)
	{
		_newPageIfNeeded();
		HPDF_Page_SetFontAndSize(_currentPage, font, size);
		HPDF_Page_ShowText(_currentPage, text.c_str());
		_moveTextDown(2.f * size);
	}
	void MetadataPdf::writeCenterAlignedTextLine(const std::string& text, HPDF_Font font, HPDF_REAL size)
	{
		_newPageIfNeeded();
		HPDF_Page_SetFontAndSize(_currentPage, font, size);
		HPDF_REAL textWidth = HPDF_Page_TextWidth(_currentPage, text.c_str());
		HPDF_REAL moveBy = HPDF_Page_GetWidth(_currentPage) / 2.f - textWidth / 2.f - _margin;
		HPDF_Page_MoveTextPos(_currentPage, moveBy, 0.f);
		HPDF_Page_ShowText(_currentPage, text.c_str());
		HPDF_Page_MoveTextPos(_currentPage, -moveBy, 0.f);
		_moveTextDown(2.f * size);
	}
	void MetadataPdf::writePageTitle(const std::string& text)
	{
		_newPageIfNeeded();
		writeCenterAlignedTextLine(text, _boldFont, 24);
		_moveTextDown(30.f);
	}
	void MetadataPdf::writeSubsectionTitle(const std::string& text)
	{
		_moveTextDown(20.f);
		_newPageIfNeeded();
		writeLeftAlignedTextLine(text, _boldFont, 16);
	}
	void MetadataPdf::writeTextBlockWithWrap(const std::string& text)
	{
		HPDF_Page_SetFontAndSize(_currentPage, _normalFont, 12);

		std::queue<std::string> lines;

		HPDF_UINT _currentBegin = 0;
		HPDF_REAL totalWidth = HPDF_Page_GetWidth(_currentPage) - 2 * _margin;
		while (_currentBegin < text.size()) {

			HPDF_UINT toPrint = HPDF_Font_MeasureText(
				_normalFont,
				(HPDF_BYTE*)text.c_str(),
				(HPDF_UINT)text.size(),
				totalWidth,
				12,
				HPDF_Page_GetCharSpace(_currentPage),
				HPDF_Page_GetWordSpace(_currentPage),
				HPDF_TRUE,
				nullptr
			);

			auto correctToBegin = [&]()->HPDF_UINT {
				//I'm not really sure why, but sometimes harupdf returns really dumb wordwrap suggestions
				//this code is to correct for that
				if (toPrint <= 0) {
					return toPrint;
				}
				if ((size_t)_currentBegin + toPrint >= text.size()) {
					return toPrint;
				}
				for (HPDF_UINT i = _currentBegin + toPrint - 1; i > _currentBegin; --i) {
					if (text[i] == ' ') {
						return (HPDF_UINT)(i - _currentBegin);
					}
				}
				return toPrint;
			};

			toPrint = correctToBegin();

			auto addLine = [&](HPDF_UINT n) {
				const static std::string WHITESPACE = " \n\r\t\f\v";
				std::string s = text.substr(_currentBegin, n);
				size_t start = s.find_first_not_of(WHITESPACE);
				if (start != std::string::npos) {
					lines.push(s.substr(start));
				}
			};

			if (toPrint > 0) {
				addLine(toPrint);
				_currentBegin += toPrint;
			}
			else {
				addLine((HPDF_UINT)text.size() - _currentBegin);
				break;
			}
		}

		while (lines.size()) {
			writeLeftAlignedTextLine(lines.front(), _normalFont, 12);
			lines.pop();
		}
	}
	void MetadataPdf::blankLine()
	{
		_moveTextDown(24.f);
	}
	void MetadataPdf::newPage()
	{
		// Close text mode on the outgoing page so its content stream is well-formed.
		if (_currentPage && _inTextMode) {
			HPDF_Page_EndText(_currentPage);
			_inTextMode = false;
		}
		_currentPage = HPDF_AddPage(_doc);
		HPDF_Page_BeginText(_currentPage);
		_inTextMode = true;
		_currentY = HPDF_Page_GetHeight(_currentPage) - _margin;
		HPDF_Page_MoveTextPos(_currentPage, _margin, _currentY);
	}
	bool MetadataPdf::writeToFile(std::string filename)
	{
		// Same defense before serialising the doc.
		if (_currentPage && _inTextMode) {
			HPDF_Page_EndText(_currentPage);
			_inTextMode = false;
		}
		HPDF_STATUS status = HPDF_SaveToFile(_doc, filename.c_str());
		LazuliLogger& log = LazuliLogger::getLogger();
		if (status != HPDF_OK) {
			std::stringstream ss;
			ss << "HPDF_SaveToFile failed for '" << filename
				<< "': status=0x" << std::hex << status;
			log.logError(ss.str());
			return false;
		}
		log.logMessage("Wrote metadata PDF: " + filename);
		return true;
	}
	std::string MetadataPdf::numberAsDisplayString(double x)
	{
		std::stringstream temp;
		temp << std::fixed << std::setprecision(2);
		temp << x;
		std::string out = temp.str();
		out.erase(out.find_last_not_of('0') + 1, std::string::npos);
		out.erase(out.find_last_not_of('.') + 1, std::string::npos);
		return out;
	}
	std::string MetadataPdf::numberWithUnits(double x, const std::string& singular, const std::string& plural)
	{
		std::string s = numberAsDisplayString(x);
		std::string unit = s == "1" ? singular : plural;
		return s + " " + strToLower(unit);
	}
	std::string MetadataPdf::strToLower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(),
			[](unsigned char c) { return std::tolower(c); });
		return s;
	}
	HPDF_Font MetadataPdf::normalFont()
	{
		return _normalFont;
	}
	HPDF_Font MetadataPdf::boldFont()
	{
		return _boldFont;
	}
	void MetadataPdf::_moveTextDown(HPDF_REAL amount)
	{
		HPDF_Page_MoveTextPos(_currentPage, 0, -amount);
		_currentY -= amount;
	}
	void MetadataPdf::_newPageIfNeeded()
	{
		if (_currentY < _margin) {
			newPage();
		}
	}

	void MetadataPdf::beginMapPage(const std::string& title,
	                               double worldXmin, double worldXmax,
	                               double worldYmin, double worldYmax)
	{
		// Add a fresh page, but do NOT enter persistent text mode — map drawing happens
		// in path mode, with brief BeginText/EndText pairs for title and legend labels.
		// First close text mode on the outgoing page if it's still open.
		if (_currentPage && _inTextMode) {
			HPDF_Page_EndText(_currentPage);
			_inTextMode = false;
		}
		_currentPage = HPDF_AddPage(_doc);

		HPDF_REAL pageW = HPDF_Page_GetWidth(_currentPage);
		HPDF_REAL pageH = HPDF_Page_GetHeight(_currentPage);

		const HPDF_REAL titleFontSize = 20.f;
		const HPDF_REAL titleHeight = titleFontSize + 20.f;     // title text + padding below
		const HPDF_REAL legendHeight = 60.f;                    // strip at bottom for legend

		_mapAreaX = _margin;
		_mapAreaW = pageW - 2.f * _margin;
		_mapAreaY = _margin + legendHeight;
		_mapAreaH = pageH - 2.f * _margin - titleHeight - legendHeight;

		_mapWorldXmin = worldXmin;
		_mapWorldXmax = worldXmax;
		_mapWorldYmin = worldYmin;
		_mapWorldYmax = worldYmax;

		double wWidth = worldXmax - worldXmin;
		double wHeight = worldYmax - worldYmin;
		if (wWidth <= 0) wWidth = 1;
		if (wHeight <= 0) wHeight = 1;

		double scaleX = _mapAreaW / wWidth;
		double scaleY = _mapAreaH / wHeight;
		_mapScale = static_cast<HPDF_REAL>(std::min(scaleX, scaleY));

		HPDF_REAL usedW = static_cast<HPDF_REAL>(wWidth) * _mapScale;
		HPDF_REAL usedH = static_cast<HPDF_REAL>(wHeight) * _mapScale;
		_mapOffsetX = _mapAreaX + (_mapAreaW - usedW) / 2.f - static_cast<HPDF_REAL>(worldXmin) * _mapScale;
		_mapOffsetY = _mapAreaY + (_mapAreaH - usedH) / 2.f - static_cast<HPDF_REAL>(worldYmin) * _mapScale;

		// Title
		HPDF_Page_BeginText(_currentPage);
		_inTextMode = true;
		HPDF_Page_SetFontAndSize(_currentPage, _boldFont, titleFontSize);
		HPDF_REAL tw = HPDF_Page_TextWidth(_currentPage, title.c_str());
		HPDF_Page_TextOut(_currentPage, (pageW - tw) / 2.f, pageH - _margin - titleFontSize, title.c_str());
		HPDF_Page_EndText(_currentPage);
		_inTextMode = false;

		// Faint border around the map area
		HPDF_Page_SetRGBStroke(_currentPage, 0.6f, 0.6f, 0.6f);
		HPDF_Page_SetLineWidth(_currentPage, 0.5f);
		HPDF_Page_Rectangle(_currentPage, _mapAreaX, _mapAreaY, _mapAreaW, _mapAreaH);
		HPDF_Page_Stroke(_currentPage);

		// Clip subsequent drawing to the map area so extents outside the layout grid don't bleed
		// onto the legend strip or page margins.
		HPDF_Page_GSave(_currentPage);
		HPDF_Page_Rectangle(_currentPage, _mapAreaX, _mapAreaY, _mapAreaW, _mapAreaH);
		HPDF_Page_Clip(_currentPage);
		HPDF_Page_EndPath(_currentPage);

		// Reset cursor for legend swatches (filled left-to-right inside the legend strip).
		_legendCursorX = _margin;
		_legendCursorY = _margin + 18.f;

		// _currentY is repurposed so a stray _newPageIfNeeded() call after a map page
		// would correctly start a new page rather than continue drawing on the map.
		_currentY = -1.f;
	}

	HPDF_REAL MetadataPdf::_worldToPdfX(double x) const
	{
		return _mapOffsetX + static_cast<HPDF_REAL>(x) * _mapScale;
	}

	HPDF_REAL MetadataPdf::_worldToPdfY(double y) const
	{
		return _mapOffsetY + static_cast<HPDF_REAL>(y) * _mapScale;
	}

	void MetadataPdf::drawMapRect(double xmin, double xmax, double ymin, double ymax,
	                              float strokeR, float strokeG, float strokeB,
	                              float lineWidth,
	                              bool fill,
	                              float fillR, float fillG, float fillB)
	{
		HPDF_REAL px = _worldToPdfX(xmin);
		HPDF_REAL py = _worldToPdfY(ymin);
		HPDF_REAL pw = static_cast<HPDF_REAL>(xmax - xmin) * _mapScale;
		HPDF_REAL ph = static_cast<HPDF_REAL>(ymax - ymin) * _mapScale;

		// Stroke and fill colours must be set BEFORE HPDF_Page_Rectangle, which
		// transitions the page from PAGE_DESCRIPTION into PATH_OBJECT gmode.
		// SetRGBFill is invalid in PATH_OBJECT and triggers cascading 0x1051
		// PAGE_INVALID_GMODE errors that ultimately corrupt the whole doc.
		HPDF_Page_SetRGBStroke(_currentPage, strokeR, strokeG, strokeB);
		HPDF_Page_SetLineWidth(_currentPage, lineWidth);
		if (fill) {
			HPDF_Page_SetRGBFill(_currentPage, fillR, fillG, fillB);
		}
		HPDF_Page_Rectangle(_currentPage, px, py, pw, ph);
		if (fill) {
			HPDF_Page_FillStroke(_currentPage);
		}
		else {
			HPDF_Page_Stroke(_currentPage);
		}
	}

	void MetadataPdf::drawMapLegendEntry(const std::string& label,
	                                     float strokeR, float strokeG, float strokeB,
	                                     bool fill,
	                                     float fillR, float fillG, float fillB)
	{
		// Restore the un-clipped graphics state so the legend (which lives below the
		// map area) is not clipped. We restore once and re-save+clip if a subsequent
		// drawMapRect is ever needed — but in practice the legend is drawn last.
		// Cheap: just temporarily restore each legend entry.
		HPDF_Page_GRestore(_currentPage);

		const HPDF_REAL swatchW = 14.f;
		const HPDF_REAL swatchH = 10.f;
		const HPDF_REAL textPad = 4.f;
		const HPDF_REAL entryGap = 16.f;
		const HPDF_REAL labelFontSize = 10.f;

		// Same gmode constraint as drawMapRect: SetRGBFill must come before
		// HPDF_Page_Rectangle, since Rectangle transitions to PATH_OBJECT.
		HPDF_Page_SetRGBStroke(_currentPage, strokeR, strokeG, strokeB);
		HPDF_Page_SetLineWidth(_currentPage, 0.8f);
		if (fill) {
			HPDF_Page_SetRGBFill(_currentPage, fillR, fillG, fillB);
		}
		HPDF_Page_Rectangle(_currentPage, _legendCursorX, _legendCursorY, swatchW, swatchH);
		if (fill) {
			HPDF_Page_FillStroke(_currentPage);
		}
		else {
			HPDF_Page_Stroke(_currentPage);
		}

		HPDF_Page_BeginText(_currentPage);
		_inTextMode = true;
		HPDF_Page_SetFontAndSize(_currentPage, _normalFont, labelFontSize);
		HPDF_Page_SetRGBFill(_currentPage, 0.f, 0.f, 0.f);
		HPDF_REAL labelX = _legendCursorX + swatchW + textPad;
		HPDF_REAL labelY = _legendCursorY + (swatchH - labelFontSize) / 2.f + 1.f;
		HPDF_Page_TextOut(_currentPage, labelX, labelY, label.c_str());
		HPDF_REAL tw = HPDF_Page_TextWidth(_currentPage, label.c_str());
		HPDF_Page_EndText(_currentPage);
		_inTextMode = false;

		_legendCursorX += swatchW + textPad + tw + entryGap;

		// Wrap legend to a second line if the current entry would overflow the next one.
		HPDF_REAL pageW = HPDF_Page_GetWidth(_currentPage);
		if (_legendCursorX > pageW - _margin - 80.f) {
			_legendCursorX = _margin;
			_legendCursorY -= swatchH + 8.f;
		}

		// Re-establish clip in case the caller draws more map rects after a legend entry.
		HPDF_Page_GSave(_currentPage);
		HPDF_Page_Rectangle(_currentPage, _mapAreaX, _mapAreaY, _mapAreaW, _mapAreaH);
		HPDF_Page_Clip(_currentPage);
		HPDF_Page_EndPath(_currentPage);
	}

	void MetadataPdf::endMapPage()
	{
		// Balance the GSave pushed by beginMapPage (and re-pushed by the last
		// drawMapLegendEntry). Without this, the page is left with an unbalanced
		// graphics-state stack and adding more pages to the doc can trigger
		// PAGE_INVALID_GMODE errors on subsequent draws.
		HPDF_Page_GRestore(_currentPage);
	}
}