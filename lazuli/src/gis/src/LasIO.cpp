#include"gis_pch.hpp"
#include"GisExceptions.hpp"
#include"LasIO.hpp"

#ifdef _MSC_VER
#include<excpt.h>
#endif

namespace lazuli {

#ifdef _MSC_VER
	// A corrupt or internally-inconsistent LAZ (e.g. a header point count or chunk
	// layout that doesn't match the actual compressed data) can drive the lazperf
	// arithmetic decoder past the end of a chunk's layer buffer, producing a
	// structured access violation (0xC0000005) deep inside decompress(). Under /EHsc
	// that is NOT catchable with catch(...), so without this guard a single bad file
	// in a large batch crashes the entire run. Mirror the SEH-safe split used for the
	// header scan (GuiFileSpecifier): the __try lives in its own function with no
	// stack-unwinding C++ locals (MSVC C2712), and we only swallow true structured
	// exceptions, letting genuine C++ exceptions (EH magic 0xE06D7363) propagate.
	namespace {
		inline int decompressSehFilter(unsigned long code) {
			return code == 0xE06D7363ul ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
		}
		bool decompressOnePointSehSafe(lazperf::las_decompressor* decompressor, char* buffer) {
			__try {
				decompressor->decompress(buffer);
				return true;
			}
			__except (decompressSehFilter(GetExceptionCode())) {
				return false;
			}
		}
	}
#endif

	namespace {
		//An ifstream that owns its own read buffer. The buffer is a base class listed
		//before std::ifstream, so it is built before the stream and destroyed after it:
		//the stream can never hold a pointer to freed buffer memory, including when a
		//LasIO is moved.
		struct ReadBufferHolder {
			std::vector<char> readBuffer;
		};

		struct BufferedIfstream : private ReadBufferHolder, public std::ifstream {
			BufferedIfstream(const std::string& filename, std::size_t bufferBytes) {

				// 1. allocate the buffer
				readBuffer.resize(bufferBytes);
				const std::streamsize bufferSize = static_cast<std::streamsize>(readBuffer.size());

				// 2. attach it. GCC and Clang accept a buffer only before open();
				//    Microsoft's library accepts it only after open() and before the first
				//    read (it passes the buffer to setvbuf on the open file). Calling at both
				//    points works on all three; the call that does not apply is ignored.
				rdbuf()->pubsetbuf(readBuffer.data(), bufferSize);
				open(filename, std::ios::binary);
				rdbuf()->pubsetbuf(readBuffer.data(), bufferSize);
			}
		};
	}

	LasIO::LasIO(const std::string& filename) {

		_openAndReadHeader(filename);
		_checkFileLength();

		if (header.isCompressed()) {
			_initChunks();
		}

		_pointDataStart = header.isCompressed() ? header.OffsetToPointData + sizeof(uint64_t) : header.OffsetToPointData;
		_ifs->seekg(_pointDataStart, std::ios_base::beg);

		_pointInChunk = 0;
		_currentChunk = nullptr;
	}

	LasIO LasIO::openHeaderOnly(const std::string& filename) {
		LasIO out;
		out._openAndReadHeader(filename);
		return out;
	}

	void LasIO::_checkFileLength() {
		std::ifstream& ifs = *_ifs;
		ifs.clear();
		ifs.seekg(0, std::ios_base::end);
		const std::streamoff fileLength = ifs.tellg();
		ifs.clear();

		//compressed points have no fixed size, so only the start of the data can be checked here;
		//the chunk table check in _initChunks() finds compressed files that were cut short
		uint64_t neededLength = header.OffsetToPointData;
		if (!header.isCompressed()) {
			neededLength += header.NumberOfPoints() * (uint64_t)header.PointLength;
		}
		if (fileLength < 0 || (uint64_t)fileLength < neededLength) {
			throw InvalidLasFileException("The file is shorter than its header says it should be. Try re-downloading or re-copying it if possible.");
		}
	}

	void LasIO::_openAndReadHeader(const std::string& filename) {

		_filename = filename;
		_ifs = std::make_unique<std::ifstream>(filename, std::ios::binary);
		std::ifstream& ifs = *_ifs;
		if (!ifs) {
			throw lazuli::InvalidLasFileException("Unable to open file " + filename);
		}

		_readHeader();
		if (!ifs) {
			throw InvalidLasFileException("The file ends before the end of its header");
		}

		ifs.seekg(header.HeaderSize, std::ios_base::beg);

		_readVLRs<std::uint16_t>(header.NumberOfVLRs, header.OffsetToPointData);


		if (header.NumberOfEVLRs != 0) {
			ifs.seekg(header.StartOfEVLRs, std::ios_base::beg);
			//EVLRs are optional metadata (e.g. WKT CRS). Some files in the wild record a
			//NumberOfEVLRs > 0 with a StartOfEVLRs that points past EOF (stale/garbage header
			//field). Seeking there and reading trips the stream into a fail state; if we don't
			//recover it, the later chunk-table read in _initChunks() silently returns garbage
			//and the file is wrongly rejected as a corrupt LAZ. Only read EVLRs if the seek
			//landed cleanly, and always clear the stream afterwards so a bad offset can't poison
			//subsequent reads.
			if (ifs.good()) {
				_readVLRs<std::uint64_t>(header.NumberOfEVLRs);
			}
			ifs.clear();
		}
	}

	void LasIO::_readHeader() {
		std::ifstream& ifs = *_ifs;
		std::array<char, 4> filesignature{};
		ifs.read(filesignature.data(), 4); //File Signature ("LASF")
		std::string filesig_str{ filesignature.data(), 4 };
		if (filesig_str != "LASF") {
			throw lazuli::InvalidLasFileException("Not a LAS/LAZ file");
		}

		const std::streamsize skipToGlobalEncoding = 2ll; //File Source ID
		ifs.seekg(skipToGlobalEncoding, std::ios_base::cur);
		_readBytes(&header.GlobalEncoding);

		constexpr std::streamsize skipToVersion = 4ll //Project ID - GUID data 1
			+ 2ll //Project ID - GUID data 2
			+ 2ll //Project ID - GUID data 3
			+ 8ll //Project IS - GUID data 4
			;
		ifs.seekg(skipToVersion, std::ios_base::cur);
		_readBytes(&header.VersionMajor); //Version Major
		_readBytes(&header.VersionMinor); //Version Minor

		if (header.VersionMajor > 1 || header.VersionMinor > 4) { //neither 2.0 nor 1.5 exist yet, better to fail gracefully if they come out than trip on our faces
			throw lazuli::InvalidLasFileException("Unsupported LAS format");
		}

		constexpr std::streamsize skipToYear = 32ll //System identifier
			+ 32ll //Generating software
			+ 2ll; //File creation day of year
		
		ifs.seekg(skipToYear, std::ios_base::cur);
		_readBytes(&header.FileCreationYear); //File creation year
		_readBytes(&header.HeaderSize); //Header Size
		_readBytes(&header.OffsetToPointData); //Offset to point data
		_readBytes(&header.NumberOfVLRs); //Number of Variable Length Records
		_readBytes(&header.ModifiedPointFormat); //point data record format
		_readBytes(&header.PointLength); //point data record length
		_readBytes(&header.LegacyNumberOfPoints); //Legacy Number of point records

		constexpr std::streamsize skipToXScale = 20ll; //Legacy number of points by return
		ifs.seekg(skipToXScale, std::ios::cur);
		_readBytes(&header.ScaleFactor.x); //X scale factor
		_readBytes(&header.ScaleFactor.y); //Y scale factor
		_readBytes(&header.ScaleFactor.z); //Z scale factor
		_readBytes(&header.Offset.x); //X offset
		_readBytes(&header.Offset.y); //Y offset
		_readBytes(&header.Offset.z); //Z offset
		_readBytes(&header.xmax); //Max X
		_readBytes(&header.xmin); //Min X
		_readBytes(&header.ymax); //Max Y
		_readBytes(&header.ymin); //Min y
		_readBytes(&header.zmax); //Max Z
		_readBytes(&header.zmin); //Min Z

		if (header.VersionMinor >= 4) { //technically 1.3 has the start of waveform entry but who cares
			const std::streamsize skipToEVLRStart = 8ll; //Start of waveform data packet record

			ifs.seekg(skipToEVLRStart, std::ios_base::cur);
			_readBytes(&header.StartOfEVLRs); //Start of first Extended Variable Length Record
			_readBytes(&header.NumberOfEVLRs); //Number of Extended Variable Length Records
			_readBytes(&header.NewNumberOfPoints); //Number of point records
		}
	}

	void LasIO::_initChunks() {

		//this function is copied with minimal edits from PDAL's LazPerfVlrCompression.cpp file

		std::ifstream& ifs = *_ifs;

		ifs.clear(); //ensure no leftover fail/eof bit (e.g. from a bad EVLR offset) blocks the seek/read below
		ifs.seekg(header.OffsetToPointData, std::ios_base::beg);
		int64_t chunkTablePos = 0;
		_readBytes(&chunkTablePos);
		const std::string cutShortMessage = "The file is cut short: the list of compressed blocks at its end is missing. Try re-downloading or re-copying it if possible.";
		if (!ifs) {
			throw InvalidLasFileException(cutShortMessage);
		}

		bool variable = vlrs.compressionInfo.chunk_size == lazperf::VariableChunkSize;

		//A chunk-table offset of -1 is the LASzip sentinel for "this file was written to a
		//non-seekable stream, so the offset was never backfilled." LASzip and CloudCompare read
		//these fine, but lazperf (and therefore the code below, copied from it) rejects them with
		//"Unsupported laz chunk type". For fixed-size chunks we don't actually need the chunk table
		//to read sequentially: every chunk holds exactly chunk_size points (the final chunk the
		//remainder), and the per-chunk byte offsets are only used for random access, which this
		//reader never does. So when the offset is the -1 sentinel, synthesize the chunk list from
		//the point count and chunk size instead of trying to seek to a bogus table position.
		if (chunkTablePos == -1) {
			if (variable) {
				//variable-size chunks need the table for per-chunk point counts, which we can't
				//recover without locating the appended table; treat as unsupported.
				throw InvalidLasFileException("Unsupported laz chunk type. This is usually due to a corrupted file. Try re-downloading or re-copying it if possible.");
			}
			const uint64_t chunkSize = vlrs.compressionInfo.chunk_size;
			const uint64_t numChunks = chunkSize ? (header.NumberOfPoints() + chunkSize - 1) / chunkSize : 0;
			_chunks.assign(numChunks, lazperf::chunk{});
		}
		else {
			ifs.seekg(chunkTablePos, std::ios_base::beg);
			uint32_t version = 0;
			uint32_t numChunks = 0;
			_readBytes(&version);
			_readBytes(&numChunks);
			if (!ifs) {
				throw InvalidLasFileException(cutShortMessage);
			}

			if (version != 0) {
				throw InvalidLasFileException("Unsupported laz chunk type. This is usually due to a corrupted file. Try re-downloading or re-copying it if possible.");
			}

			if (numChunks) {
				lazperf::InputCb cb = [&](unsigned char* buf, size_t n) { _ifs->read((char*)buf, n); };
				_chunks = lazperf::decompress_chunk_table(cb, numChunks, variable);
			}
		}

		if (!variable)
		{
			uint64_t remaining = header.NumberOfPoints();
			for (lazperf::chunk& chunk : _chunks)
			{
				chunk.count = (std::min)((uint64_t)vlrs.compressionInfo.chunk_size, remaining);
				remaining -= chunk.count;
			}
		}
	}

	template<class T>
	void LasIO::_readVLRs(std::uint32_t nVLR, std::uint32_t pointOffset)
	{
		std::ifstream& ifs = *_ifs;
		for (std::uint32_t i = 0; i < nVLR; ++i) {
			if (ifs.eof() || ifs.tellg() >= pointOffset) { //if the number of VLRs lies
				break;
			}
			const std::streamsize skipToUserID = 2ll; //Reserved
			ifs.seekg(skipToUserID, std::ios_base::cur);
			std::array<char, 16> userID{};
			ifs.read(userID.data(), 16); //User ID

			uint16_t recordID;
			T recordLength = 0;
			_readBytes(&recordID);
			_readBytes(&recordLength);

			const std::streamsize skipToVLR = 32ll; //Description
			ifs.seekg(skipToVLR, std::ios_base::cur);

			const std::string projectionUserID = "LASF_Projection";
			if (!std::strcmp(projectionUserID.data(), userID.data())) {
				if (header.isWKT()) {
					if (recordID == 2111 || recordID == 2112) { //VLR is WKT format
						std::vector<char> vlr = std::vector<char>(recordLength);
						ifs.read(vlr.data(), recordLength);
						vlrs.wkt = std::string(vlr.data(), recordLength);
						continue;
					}
				}
				else {
					if (recordID == gtifKeysCode) {
						if (recordLength % sizeof(gtifKey) != 0) {
							throw InvalidLasFileException("Issue with GeoTiff CRS in LAS header");
						}
						vlrs.gtifKeys.resize(recordLength / sizeof(gtifKey));
						ifs.read((char*)vlrs.gtifKeys.data(), recordLength);

						//if (vlrs.gtifKeys[0].header.numberOfKeys * sizeof(gtifKey) + sizeof(gtifKey) != recordLength) {
						//	throw InvalidLasFileException("Issue with GeoTiff CRS in LAS header");
						//}
						continue;
					}
					if (recordID == gtifDoublesCode) {
						vlrs.gtifDoubleParams.resize(recordLength);
						ifs.read(vlrs.gtifDoubleParams.data(), recordLength);
						continue;
					}
					if (recordID == gtifAsciiCode) {
						vlrs.gtifAsciiParams.resize(recordLength);
						ifs.read(vlrs.gtifAsciiParams.data(), recordLength);
						continue;
					}
				}
			}

			const std::string lazUserID = "laszip encoded";
			if (!std::strcmp(lazUserID.data(), userID.data()) && recordID == 22204) {
				vlrs.compressionInfo.read(ifs);
				if ((header.PointFormat() <= 5 && vlrs.compressionInfo.compressor != 2) ||
					(header.PointFormat() > 5 && vlrs.compressionInfo.compressor != 3)) {
					throw InvalidLasFileException("Unsupported compression format");
				}
				continue;
			}

			ifs.seekg(recordLength, std::ios_base::cur);
		}
	}

	template void LasIO::_readVLRs<std::uint16_t>(std::uint32_t nVLR, std::uint32_t pointOffset);
	template void LasIO::_readVLRs<std::uint64_t>(std::uint32_t nVLR, std::uint32_t pointOffset);

	void LasIO::_reopenWithPointReadBuffer()
	{
		// 1. open a second stream on the same file, with the large buffer
		std::unique_ptr<std::ifstream> bufferedStream = std::make_unique<BufferedIfstream>(_filename, pointReadBufferBytes);
		if (!*bufferedStream) {
			throw InvalidLasFileException("Unable to reopen file " + _filename);
		}

		// 2. position it at the first point record, then replace the header stream
		bufferedStream->seekg(_pointDataStart, std::ios_base::beg);
		if (!*bufferedStream) {
			throw InvalidLasFileException("Error reading file");
		}
		_ifs = std::move(bufferedStream);
		_isPastEndOfFile = false;
		_isPointReadBufferSet = true;
	}

	void LasIO::readPoint(char* buffer)
	{

		//this implementation is copied with minimal modification from lazperf in readers.cpp

		if (!_isPointReadBufferSet) {
			_reopenWithPointReadBuffer();
		}

		if (!header.isCompressed()) {
			_ifs->read(buffer, header.PointLength);
			if (_ifs->gcount() != header.PointLength) {
				throw InvalidLasFileException("Error reading file");
			}
			if (!_ifs->good() && !_ifs->eof()) {
                throw InvalidLasFileException("Error reading file");
			}
			return;
		}
		
		auto readCompressedBytes = [this](unsigned char* buf, size_t n) {
			_ifs->read((char*)buf, n);
			if ((size_t)_ifs->gcount() < n) {
				_isPastEndOfFile = true;
			}
		};
		if (!_decompressor) {
			lazperf::InputCb cb = readCompressedBytes;
			_decompressor = lazperf::build_las_decompressor(cb, header.PointFormat(), header.extraBytes());
			_currentChunk = _chunks.empty() ? nullptr : _chunks.data();
			_pointInChunk = 0;
		}
		if (_currentChunk == nullptr) {
			throw InvalidLasFileException("Error with compression information");
        }
		if (_pointInChunk == _currentChunk->count) {
			lazperf::InputCb cb = readCompressedBytes;
			_decompressor = lazperf::build_las_decompressor(cb, header.PointFormat(), header.extraBytes());
            _currentChunk++;
			_pointInChunk = 0;
			if (_currentChunk == _chunks.data() + _chunks.size()) {
				_currentChunk = nullptr;
				throw InvalidLasFileException("The compressed blocks hold fewer points than the header says");
			}
		}

#ifdef _MSC_VER
		if (!decompressOnePointSehSafe(_decompressor.get(), buffer)) {
			throw InvalidLasFileException("Corrupt or inconsistent LAZ point data: the decoder overran the compressed chunk, so this file was skipped. Its point count or chunk layout does not match its data; try re-exporting/re-downloading it.");
		}
#else
		_decompressor->decompress(buffer);
#endif
		_pointInChunk++;
		if (_isPastEndOfFile) {
			throw InvalidLasFileException("The file ends in the middle of its point data");
		}
		if (!_ifs->good() && !_ifs->eof()) {
            throw InvalidLasFileException("Error reading file");
		}
	}
}