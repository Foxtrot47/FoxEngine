#include <cstdio>
#include "Common.h"
#include "Engine/Core/Project.h"

namespace FoxProject {

int CommandApi(ToolContext& context, const std::vector<std::string>& args)
{
    bool checkOnly = false;
    for (const std::string& arg : args)
    {
        if (arg == "--check")
            checkOnly = true;
        else
            return UsageError("api", "unexpected argument '" + arg + "'");
    }

    const SE::ProjectSettings project = SE::Project::Load().project;
    if (!LoadProjectModule(context, project))
        return k_exitFailure;
    int result = k_exitSuccess;
    for (const ApiStubs& stubs : CheckApiStubs(context, project))
    {
        std::string error;
        if (stubs.state == ApiStubState::UpToDate)
            std::printf("api: %s is up to date\n", stubs.path.c_str());
        else if (checkOnly)
            error = stubs.state == ApiStubState::Missing ? "API stubs are missing; run 'FoxProject api'"
                                                         : "API stubs are stale; run 'FoxProject api'";
        else if (WriteTextFile(stubs.path, stubs.text, &error))
            std::printf("api: wrote %s (%zu bytes)\n", stubs.path.c_str(), stubs.text.size());
        if (error.empty())
            continue;
        PrintDiagnostic(Severity::Error, stubs.path, error);
        result = k_exitFailure;
    }
    return result;
}

} // namespace FoxProject
