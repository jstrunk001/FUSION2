#pragma once
#ifndef LP_LAZULIOSSPECIFIC_H
#define LP_LAZULIOSSPECIFIC_H

#ifdef _WIN32
#undef APIENTRY
#define _WIN32_WINNT 0x0501
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include<windows.h>
#include<shellapi.h>
#undef near
#endif

#include<iostream>
#include<sstream>

namespace lazuli {
	class LazuliWindowsWriter {
	public:
		LazuliWindowsWriter() : _os(nullptr), _handle(nullptr) {}

		//HANDLE is an alias for void*; using the true type so that this compiles on other OSes
		LazuliWindowsWriter(std::ostream* os, void* windowsHandle) : _os(os), _handle(windowsHandle) {}

		template<class T>
		LazuliWindowsWriter& operator<<(const T& t) {
			if (_os) {
				*_os << t;
			}
#ifdef _WIN32
			if (_handle == nullptr) {
				return *this;
			}
			std::stringstream ss;
			ss << t;
			std::string s = ss.str();
			DWORD bytesWritten = 0;
			WriteFile(_handle, s.c_str(), (DWORD)s.size(), &bytesWritten, nullptr);
#endif
			return *this;
		}

	private:
		std::ostream* _os;
		void* _handle;
	};

	std::string executableFilePath();


	//these variables get re-defined if the program enters via WinMain
	inline LazuliWindowsWriter lazuliCout = LazuliWindowsWriter(&std::cout, nullptr);
	inline LazuliWindowsWriter lazuliCerr = LazuliWindowsWriter(&std::cerr, nullptr);
}
#endif