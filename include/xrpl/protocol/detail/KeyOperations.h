#pragma once

#include <xrpl/protocol/KeyAlgorithm.h>

namespace xrpl::detail {

// The operations of each row of key_algorithms.macro. A row named `Foo` is
// defined as `kFooOperations` in src/libxrpl/protocol/detail/FooAlgorithm.cpp.

#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

#define KEY_ALGORITHM(type, ...) extern KeyOperations const k##type##Operations;

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")

}  // namespace xrpl::detail
