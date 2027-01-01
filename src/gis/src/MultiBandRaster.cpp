#include"MultiBandRaster.hpp"

namespace lazuli {
    band_t nBandsForFile(const std::string& file)
    {
		UniqueGdalDataset wgd = rasterGDALWrapper(file);
		if (!wgd) {
			return 0;
		}
		return wgd->GetRasterCount();
    }
}