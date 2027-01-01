#pragma once
#ifndef LP_APP_PCH
#define LP_APP_PCH

//std
#include<iostream>
#include<mutex>
#include<map>
#include<chrono>
#include<thread>
#include<functional>
#include<filesystem>
#include<unordered_set>
#include<queue>
#include<unordered_map>
#include<sstream>

//nfd
#include <nfd.hpp>

//lazuli_gis
#include<Unit.hpp>
#include<LasReader.hpp>
#include<RasterAlgos.hpp>

//gdal
#include<gdal_priv.h>

//harupdf
#include<hpdf.h>

//lazuli_utils
#include"../utils/LazuliLogger.hpp"
#include"../utils/DiagnosticGeopackage.hpp"

#endif