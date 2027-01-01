#pragma once
#ifndef LP_RECENTDIRS_H
#define LP_RECENTDIRS_H

#include<string>

namespace lazuli {
    namespace RecentDirs {
        std::string get(const std::string& key);

        void set(const std::string& key, const std::string& dir);
    }
}

#endif
