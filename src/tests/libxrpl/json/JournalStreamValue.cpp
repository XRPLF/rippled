#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>

namespace xrpl {

// This file includes the header of the value and not the header of the writers.
TEST(JournalStreamValue, value_is_one_compact_line_with_the_header_of_the_value_only)
{
    test::CaptureSink sink;
    beast::Journal const journal{sink};
    json::Value value{json::ValueType::Object};
    value["a"] = 1;
    value["b"]["c"] = 2;

    journal.debug() << value;
    journal.debug() << "text " << value;

    EXPECT_EQ(
        sink.messages(),
        R"({"a":1,"b":{"c":2}})"
        "\n"
        R"(text {"a":1,"b":{"c":2}})"
        "\n");
}

}  // namespace xrpl
