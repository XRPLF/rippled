#pragma once

#include <gtest/gtest.h>

#include <exception>
#include <stdexcept>
#include <string_view>

namespace xrpl::test {

/**
 * Check that a call throws `std::overflow_error` with exactly the given
 * message. Every length check in the serializer throws that same type, so the
 * type alone does not say which check rejected the input.
 *
 * @param call The code to run.
 * @param expectedMessage The message the exception must carry.
 * @return Success if the call threw `std::overflow_error` with that message,
 *     otherwise a failure that says what happened instead.
 */
template <class Callable>
testing::AssertionResult
throwsOverflow(Callable const& call, std::string_view expectedMessage)
{
    try
    {
        call();
    }
    catch (std::overflow_error const& error)
    {
        if (expectedMessage == error.what())
            return testing::AssertionSuccess();

        return testing::AssertionFailure()
            << "threw \"" << error.what() << "\", expected \"" << expectedMessage << '"';
    }
    catch (std::exception const& error)
    {
        return testing::AssertionFailure() << "threw the wrong type: " << error.what();
    }

    return testing::AssertionFailure() << "did not throw";
}

}  // namespace xrpl::test
