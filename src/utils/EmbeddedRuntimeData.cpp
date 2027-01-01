#include"EmbeddedRuntimeData.hpp"

#include<cstdint>
#include<cstring>
#include<fstream>
#include<iomanip>
#include<sstream>
#include<vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include<windows.h>
#include<zlib.h>
#endif

namespace lazuli {

	namespace {

#ifdef _WIN32
		constexpr char kBundleMagic[8] = { 'L','P','R','U','N','0','0','1' };

		template<class T>
		bool readLE(const uint8_t* data, size_t size, size_t& offset, T& out) {
			if (offset + sizeof(T) > size) {
				return false;
			}
			std::memcpy(&out, data + offset, sizeof(T));
			offset += sizeof(T);
			return true;
		}

		bool inflateRawDeflate(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
			z_stream zs{};
			if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
				return false;
			}
			zs.next_in = const_cast<Bytef*>(src);
			zs.avail_in = static_cast<uInt>(srcLen);
			zs.next_out = dst;
			zs.avail_out = static_cast<uInt>(dstLen);

			// Loop in chunks in case srcLen or dstLen ever exceeds uInt max (unlikely here).
			int ret = inflate(&zs, Z_FINISH);
			size_t totalOut = zs.total_out;
			inflateEnd(&zs);
			return (ret == Z_STREAM_END) && (totalOut == dstLen);
		}

		std::filesystem::path getCacheBaseDir() {
			char* localAppData = nullptr;
			size_t len = 0;
			if (_dupenv_s(&localAppData, &len, "LOCALAPPDATA") == 0 && localAppData != nullptr) {
				std::filesystem::path p(localAppData);
				std::free(localAppData);
				return p / "Lazuli" / "runtime";
			}
			return std::filesystem::temp_directory_path() / "Lazuli_runtime";
		}

		bool extractPayloadToDir(const uint8_t* payload, size_t payloadSize, const std::filesystem::path& targetDir) {
			namespace fs = std::filesystem;
			size_t off = 0;
			uint32_t fileCount = 0;
			if (!readLE(payload, payloadSize, off, fileCount)) {
				return false;
			}

			std::error_code ec;
			fs::create_directories(targetDir, ec);

			for (uint32_t i = 0; i < fileCount; ++i) {
				uint32_t pathLen = 0;
				if (!readLE(payload, payloadSize, off, pathLen) || off + pathLen > payloadSize) {
					return false;
				}
				std::string relPath(reinterpret_cast<const char*>(payload + off), pathLen);
				off += pathLen;

				uint64_t fileSize = 0;
				if (!readLE(payload, payloadSize, off, fileSize) || off + fileSize > payloadSize) {
					return false;
				}

				fs::path destPath = targetDir / fs::path(relPath);
				fs::create_directories(destPath.parent_path(), ec);

				std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
				if (!out) {
					return false;
				}
				if (fileSize > 0) {
					out.write(reinterpret_cast<const char*>(payload + off), static_cast<std::streamsize>(fileSize));
					if (!out) {
						return false;
					}
				}
				off += static_cast<size_t>(fileSize);
			}

			// Write completion marker last so a partial extraction is never mistaken for ready.
			std::ofstream marker(targetDir / ".ready", std::ios::binary | std::ios::trunc);
			marker << "ok\n";
			return static_cast<bool>(marker);
		}
#endif

	} // namespace

	std::filesystem::path resolveRuntimeDataDir(const std::string& exeDir) {
		namespace fs = std::filesystem;
		fs::path exePath(exeDir);

		// 1. Prefer side-by-side proj.db when present (standard build or user override).
		std::error_code ec;
		if (fs::exists(exePath / "proj.db", ec)) {
			return exePath;
		}

#ifdef _WIN32
		// 2. Check for an embedded RCDATA runtime bundle in this executable.
		HMODULE hMod = GetModuleHandleW(nullptr);
		HRSRC hRes = FindResourceA(hMod, "LAZULI_RUNTIME_BUNDLE", RT_RCDATA);
		if (!hRes) {
			return exePath;
		}
		HGLOBAL hLoaded = LoadResource(hMod, hRes);
		if (!hLoaded) {
			return exePath;
		}
		const uint8_t* raw = static_cast<const uint8_t*>(LockResource(hLoaded));
		size_t rawSize = static_cast<size_t>(SizeofResource(hMod, hRes));
		if (!raw || rawSize < 32 || std::memcmp(raw, kBundleMagic, 8) != 0) {
			return exePath;
		}

		// 3. Parse bundle header: magic(8) + uncompressedSize(8) + compressedSize(8) + hash(8).
		size_t off = 8;
		uint64_t uncompressedSize = 0;
		uint64_t compressedSize = 0;
		uint64_t bundleHash = 0;
		if (!readLE(raw, rawSize, off, uncompressedSize) ||
			!readLE(raw, rawSize, off, compressedSize) ||
			!readLE(raw, rawSize, off, bundleHash) ||
			off + compressedSize > rawSize) {
			return exePath;
		}

		std::ostringstream hexHash;
		hexHash << std::hex << std::setfill('0') << std::setw(16) << bundleHash;
		fs::path cacheDir = getCacheBaseDir() / hexHash.str();

		// 4. Fast path: already extracted in a previous run.
		if (fs::exists(cacheDir / ".ready", ec) && fs::exists(cacheDir / "proj.db", ec)) {
			_putenv_s("PROJ_DATA", cacheDir.string().c_str());
			return cacheDir;
		}

		// 5. Extract once under a named mutex so concurrent launches do not race.
		std::string mutexName = "Local\\LazuliRuntimeExtract_" + hexHash.str();
		HANDLE hMutex = CreateMutexA(nullptr, FALSE, mutexName.c_str());
		if (hMutex) {
			WaitForSingleObject(hMutex, INFINITE);
		}

		bool ok = fs::exists(cacheDir / ".ready", ec) && fs::exists(cacheDir / "proj.db", ec);
		if (!ok) {
			std::vector<uint8_t> payload(static_cast<size_t>(uncompressedSize));
			if (inflateRawDeflate(raw + off, static_cast<size_t>(compressedSize),
				payload.data(), payload.size())) {
				ok = extractPayloadToDir(payload.data(), payload.size(), cacheDir);
			}
		}

		if (hMutex) {
			ReleaseMutex(hMutex);
			CloseHandle(hMutex);
		}

		if (ok) {
			_putenv_s("PROJ_DATA", cacheDir.string().c_str());
			return cacheDir;
		}
#endif

		return exePath;
	}

}
