#pragma once
#ifndef LP_CSMPOSTPROCESSOR_H
#define LP_CSMPOSTPROCESSOR_H

#include"algo_pch.hpp"

namespace lazuli {
	class MetadataPdf;
	class CsmParameterGetter;

	class CsmPostProcessor {
	public:

		virtual ~CsmPostProcessor() = default;

		virtual Raster<csm_t> postProcess(const Raster<csm_t>& csm) = 0;

		//How many cells away another cell can affect the result
		virtual rowcol_t lookDistance() const { return 0; }

		virtual void describeInPdf(MetadataPdf& pdf, CsmParameterGetter* getter) = 0;
	};
}

#endif