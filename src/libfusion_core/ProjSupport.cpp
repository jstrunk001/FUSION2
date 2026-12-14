// See ProjSupport.h for the Lapis notice that covers the ideas adapted here.
#include "ProjSupport.h"

#include <cpl_conv.h>

#include <filesystem>
#include <mutex>

namespace fusion::crs::detail {

SharedPJ MakeSharedPJ(PJ* pj) {
    if (pj == nullptr) {
        return SharedPJ();
    }
    return SharedPJ(pj, [](PJ* object) { proj_destroy(object); });
}

std::string ProjDataDirectory() {
    static const std::string directory = []() {
        char execPathBuf[2048];
        if (!CPLGetExecPath(execPathBuf, sizeof(execPathBuf))) {
            return std::string();
        }
        std::filesystem::path projDataDir = std::filesystem::path(execPathBuf).parent_path() / "proj_data";
        std::error_code error;
        if (!std::filesystem::exists(projDataDir / "proj.db", error)) {
            return std::string();
        }
        return projDataDir.string();
    }();
    return directory;
}

void ConfigureGdalProjData() {
    static std::once_flag configuredOnce;
    std::call_once(configuredOnce, []() {
        std::string directory = ProjDataDirectory();
        if (directory.empty()) {
            return;
        }
        CPLSetConfigOption("PROJ_DATA", directory.c_str()); // PROJ >= 9.1
        CPLSetConfigOption("PROJ_LIB", directory.c_str());  // older PROJ, harmless otherwise
    });
}

PJ_CONTEXT* ThreadContext() {
    thread_local PJ_CONTEXT* context = nullptr;
    if (context == nullptr) {
        context = proj_context_create();

        // Errors are reported to callers through return values; keep PROJ
        // from also printing its own lines in the middle of tool output.
        proj_log_level(context, PJ_LOG_NONE);

        std::string directory = ProjDataDirectory();
        if (!directory.empty()) {
            const char* paths[1] = { directory.c_str() };
            proj_context_set_search_paths(context, 1, paths);
        }
    }
    return context;
}

SharedPJ UnwrapBoundCrs(const SharedPJ& crs) {
    if (!crs) {
        return crs;
    }
    if (proj_get_type(crs.get()) == PJ_TYPE_BOUND_CRS) {
        SharedPJ source = MakeSharedPJ(proj_get_source_crs(ThreadContext(), crs.get()));
        if (source) {
            return source;
        }
    }
    return crs;
}

SharedPJ HorizontalPart(const SharedPJ& crs) {
    SharedPJ unwrapped = UnwrapBoundCrs(crs);
    if (!unwrapped) {
        return unwrapped;
    }
    if (proj_get_type(unwrapped.get()) == PJ_TYPE_COMPOUND_CRS) {
        SharedPJ first = MakeSharedPJ(proj_crs_get_sub_crs(ThreadContext(), unwrapped.get(), 0));
        if (first) {
            return UnwrapBoundCrs(first);
        }
    }
    return unwrapped;
}

SharedPJ VerticalPart(const SharedPJ& crs) {
    SharedPJ unwrapped = UnwrapBoundCrs(crs);
    if (!unwrapped) {
        return SharedPJ();
    }
    if (proj_get_type(unwrapped.get()) != PJ_TYPE_COMPOUND_CRS) {
        return SharedPJ();
    }
    SharedPJ second = MakeSharedPJ(proj_crs_get_sub_crs(ThreadContext(), unwrapped.get(), 1));
    return UnwrapBoundCrs(second);
}

} // namespace fusion::crs::detail
