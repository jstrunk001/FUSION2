#pragma once
#ifndef LP_FLIGHTLINEPARAMETER_H
#define LP_FLIGHTLINEPARAMETER_H

#include"Parameter.hpp"

namespace lazuli {

	// Cat 34: Flightline Vector Layer parameter.
	// Drives the FlightlineHandler, which emits flightlines.gpkg containing
	// one centerline polyline and one convex-hull extent polygon per LAS
	// pointSourceID. Depends on Cat 33's pointSourceID plumbing through
	// LasPoint plus a Cat 34 gpsTime addition (see LasReader.hpp).
	class FlightlineParameter : public Parameter {
	public:
		FlightlineParameter();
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

		// Output accessor used by ParameterGetter / FlightlineHandler.
		bool doFlightlineVector() const;

	private:
		Title _title{ "Flightline Vector Layer" };

		CheckBox _doFlightlineVector{ "Generate flightline vector layer", "flightline-vector",
			"Emit flightlines.gpkg with one centerline (MultiLineString) and one extent "
			"(convex-hull Polygon) per LAS pointSourceID. Requires LAS point formats that "
			"carry GPS time (1/3/4/5/6/7/8/10); formats 0 and 2 produce extents only." };

		bool _runPrepared = false;
	};
}

#endif
