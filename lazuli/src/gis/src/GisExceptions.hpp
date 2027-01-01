#pragma once
#ifndef LP_GISEXCEPTIONS_H
#define LP_GISEXCEPTION_H

#include"gis_pch.hpp"

namespace lazuli {

	class LazuliGisException : public std::runtime_error {
	public:
		LazuliGisException(const std::string& s = "") : std::runtime_error(s) {}
	};

	class CRSMismatchException : public LazuliGisException {
	public:
		CRSMismatchException(const std::string& s = "") : LazuliGisException("CRS do not match: " + s) {}
	};
	class UnableToDeduceCRSException : public LazuliGisException {
	public:
		UnableToDeduceCRSException(const std::string& s = "") : LazuliGisException("Unable to deduce CRS: " + s) {}
	};
	class EmptyCRSException : public LazuliGisException {
	public:
		EmptyCRSException(const std::string& s = "") : LazuliGisException("EmptyCRSException: ") {}
	};

	class InvalidExtentException : public LazuliGisException {
	public:
		InvalidExtentException(const std::string& s = "") : LazuliGisException("InvalidExtentException: " + s) {}
	};
	class OutsideExtentException : public LazuliGisException {
	public:
		OutsideExtentException(const std::string& s = "") : LazuliGisException("OutsideExtentException: " + s) {}
	};

	class InvalidRasterFileException : public LazuliGisException {
	public:
		InvalidRasterFileException(const std::string& s = "") : LazuliGisException("Unable to open raster file: " + s) {}
	};

	class InvalidAlignmentException : public LazuliGisException {
	public:
		InvalidAlignmentException(const std::string& s = "") : LazuliGisException("InvalidAlignmentException: " + s) {}
	};
	class AlignmentMismatchException : public LazuliGisException {
	public:
		AlignmentMismatchException(const std::string& s = "") : LazuliGisException("AlignmentMismatchException: " + s) {}
	};

	class InvalidVectorFileException : public LazuliGisException {
	public:
		InvalidVectorFileException(const std::string& s) : LazuliGisException("Unable to open vector file: " + s) {}
	};

	class InvalidLasFileException : public LazuliGisException {
	public:
		InvalidLasFileException(const std::string& s) : LazuliGisException("Unable to open LAS file: " + s) {}
	};

	class UnitMismatchException : public LazuliGisException {
	public:
		UnitMismatchException(const std::string& s) : LazuliGisException("UnitMismatchException: " + s) {}
	};
	class ImproperUnitsException : public LazuliGisException {
	public:
		ImproperUnitsException(const std::string& s = "") : LazuliGisException("ImproperUnitsException: " + s) {}
	};
}

#endif