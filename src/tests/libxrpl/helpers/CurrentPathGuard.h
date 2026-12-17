#pragma once

#include <filesystem>
#include <system_error>

namespace xrpl::test {

/**
 * Restore the working directory of the process when done.
 */
class CurrentPathGuard
{
private:
    std::filesystem::path const saved_;

public:
    /**
     * Change back to the saved working directory.
     */
    ~CurrentPathGuard()
    {
        // A destructor must not throw, so a failure is ignored.
        std::error_code ec;
        std::filesystem::current_path(saved_, ec);
    }

    /**
     * Save the working directory of the process.
     */
    CurrentPathGuard() : saved_(std::filesystem::current_path())
    {
    }

    CurrentPathGuard(CurrentPathGuard const&) = delete;
    CurrentPathGuard&
    operator=(CurrentPathGuard const&) = delete;
};

}  // namespace xrpl::test
