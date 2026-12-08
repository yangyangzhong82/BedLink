#pragma once

#include <type_traits>

namespace bedlink {

template <typename T>
struct is_reflectable : std::false_type {};

} // namespace bedlink
