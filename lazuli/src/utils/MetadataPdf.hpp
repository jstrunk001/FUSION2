#pragma once
#ifndef LP_METADATAPDF_H
#define LP_METADATAPDF_H

#include<hpdf.h>
#include<string>

namespace lazuli {


	class MetadataPdf {
	public:
		MetadataPdf();
		~MetadataPdf();
		MetadataPdf(const MetadataPdf&) = delete;

		void writeLeftAlignedTextLine(const std::string& text, HPDF_Font font, HPDF_REAL size);
		void writeCenterAlignedTextLine(const std::string& text, HPDF_Font font, HPDF_REAL size);

		void writePageTitle(const std::string& text);
		void writeSubsectionTitle(const std::string& text);
		void writeTextBlockWithWrap(const std::string& text);

		void blankLine();

		void newPage();

		// Map pages — for drawing geospatial rectangles in world coordinates.
		// beginMapPage starts a fresh page, writes the title at the top, and reserves a square-ish
		// drawing area in the middle with a legend strip at the bottom. World coordinates are
		// mapped isotropically into the drawing area (preserves aspect ratio).
		// After beginMapPage, call drawMapRect to draw rectangles in world coords; call
		// drawMapLegendEntry to add legend swatches (auto-positioned left-to-right at bottom).
		void beginMapPage(const std::string& title,
		                  double worldXmin, double worldXmax,
		                  double worldYmin, double worldYmax);

		// Draw a rectangle in world coordinates. Pass fill=false for outline-only.
		// Color components are in [0,1].
		void drawMapRect(double xmin, double xmax, double ymin, double ymax,
		                 float strokeR, float strokeG, float strokeB,
		                 float lineWidth,
		                 bool fill,
		                 float fillR = 0.f, float fillG = 0.f, float fillB = 0.f);

		// Add a labelled swatch to the legend strip at the bottom of the current map page.
		void drawMapLegendEntry(const std::string& label,
		                        float strokeR, float strokeG, float strokeB,
		                        bool fill,
		                        float fillR = 0.f, float fillG = 0.f, float fillB = 0.f);

		// Pops the GSave/clip pushed by beginMapPage (and re-pushed by the last
		// drawMapLegendEntry). Call after the last map-page operation so the
		// finished page has a balanced graphics-state stack. Required when more
		// pages will be added to the doc — without this, libharu sometimes
		// emits PAGE_INVALID_GMODE errors on later pages.
		void endMapPage();

		// Returns true on success, false if HPDF_SaveToFile reported any error.
		bool writeToFile(std::string filename);

		static std::string numberAsDisplayString(double x);
		static std::string numberWithUnits(double x, const std::string& singular, const std::string& plural);
		static std::string strToLower(std::string s);

		HPDF_Font normalFont();
		HPDF_Font boldFont();

	private:
		HPDF_Doc _doc;
		HPDF_Page _currentPage;
		HPDF_Font _normalFont;
		HPDF_Font _boldFont;
		HPDF_REAL _margin = 50;
		HPDF_REAL _currentY;
		// Tracks whether _currentPage is between HPDF_Page_BeginText and
		// HPDF_Page_EndText. If true when a new page is added or the doc is
		// saved, the old page's content stream is malformed (BT without ET)
		// and libharu emits PAGE_INVALID_GMODE / INVALID_DOCUMENT errors. The
		// state-transition helpers close text mode defensively when needed.
		bool _inTextMode = false;

		void _moveTextDown(HPDF_REAL amount);
		void _newPageIfNeeded();

		// Map-page state (only meaningful between beginMapPage and the next newPage).
		// The map-area rectangle (in PDF user-space) is _mapAreaX/Y/W/H. World coordinates
		// are mapped into it via a single isotropic scale, with the result centred.
		double _mapWorldXmin = 0, _mapWorldXmax = 0, _mapWorldYmin = 0, _mapWorldYmax = 0;
		HPDF_REAL _mapAreaX = 0, _mapAreaY = 0, _mapAreaW = 0, _mapAreaH = 0;
		HPDF_REAL _mapScale = 1;     // PDF units per world unit
		HPDF_REAL _mapOffsetX = 0;   // PDF X of world Xmin
		HPDF_REAL _mapOffsetY = 0;   // PDF Y of world Ymin
		HPDF_REAL _legendCursorX = 0;
		HPDF_REAL _legendCursorY = 0;

		HPDF_REAL _worldToPdfX(double x) const;
		HPDF_REAL _worldToPdfY(double y) const;
	};
}

#endif