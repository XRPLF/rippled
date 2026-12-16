#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <utility>

namespace xrpl::tools {

/**
 * Why a command stopped: the line the tool prints to stderr, and whether the
 * tool refused the command line.
 */
struct Error
{
    /**
     * What stopped the command.
     */
    enum class Kind : std::uint8_t {
        Runtime,  ///< The command failed.
        Usage,    ///< The tool refused the command line.
    };

    std::string message;        ///< The text of the error, without a line end.
    Kind kind = Kind::Runtime;  ///< A usage error or a runtime error.
};

/**
 * A value, or the error that stopped the tool from making it.
 *
 * @tparam T The type of the value
 */
template <class T>
using Expected = std::expected<T, Error>;

/**
 * Makes the error of a command that failed.
 *
 * @param message The text of the error, without a line end
 * @return The error, for a function that returns an `Expected` to return
 */
[[nodiscard]] inline std::unexpected<Error>
runtimeError(std::string message)
{
    return std::unexpected(Error{.message = std::move(message), .kind = Error::Kind::Runtime});
}

/**
 * Makes the error of a command line the tool refuses: an unknown command, a
 * wrong number of arguments, or an option the command does not take or
 * cannot parse.
 *
 * @param message The text of the error, without a line end
 * @return The error, for a function that returns an `Expected` to return
 */
[[nodiscard]] inline std::unexpected<Error>
usageError(std::string message)
{
    return std::unexpected(Error{.message = std::move(message), .kind = Error::Kind::Usage});
}

}  // namespace xrpl::tools
