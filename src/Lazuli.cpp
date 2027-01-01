#include"Lazuli.hpp"

#ifdef LAZULI_USE_MIMALLOC
// must be included in exactly one source file of the executable
#include<mimalloc-new-delete.h>
#endif

#ifdef _WIN32
int APIENTRY WinMain(
	_In_ HINSTANCE hInstance,
	_In_opt_ HINSTANCE hPrevInstance,
	_In_ LPSTR lpCmdLine,
	_In_ int nShowCmd
) {
	return lazuli::lazuliWinMain(hInstance, hPrevInstance, lpCmdLine, nShowCmd);
}
#endif

int main(int argc, char* argv[])
{
	return lazuli::lazuliMain(argc, argv);
}