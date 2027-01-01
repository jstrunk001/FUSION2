#ifndef FUSION_CLI_INPUTCHECKOPTIONS_H
#define FUSION_CLI_INPUTCHECKOPTIONS_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/lidar/InputFileLog.h"

namespace fusion::cli {

// The /strictinput option, shared by every tool that reads point clouds.
struct InputCheckOptions {
    static void RegisterOptions(ArgumentParser& parser) {
        parser.AddFlag("strictinput",
            "Stop at once with exit code 1 when an input point file is damaged or cannot be read. Without it the run "
            "continues with the points that can be read, names the files, and ends with exit code 2");
    }

    // Call after Parse() and before any point file is opened.
    static void Apply(const ArgumentParser& parser) {
        fusion::lidar::InputFileLog::Instance().SetStrict(parser.HasFlag("strictinput"));
    }
};

} // namespace fusion::cli

#endif // FUSION_CLI_INPUTCHECKOPTIONS_H
