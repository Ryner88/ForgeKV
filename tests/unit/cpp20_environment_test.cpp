#include <array>
#include <concepts>
#include <span>

#include <gtest/gtest.h>

TEST(Cpp20Environment, SpanViewsArrayWithoutCopying) {
    std::array<int, 3> values{10, 20, 30};
    std::span<int> view(values);

    view[1] = 42;

    EXPECT_EQ(values[1], 42);
    EXPECT_EQ(view.size(), 3);
}

static_assert(std::integral<int>);
