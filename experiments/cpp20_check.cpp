#include <iostream>
#include <concepts>
#include <span>
#include <array>

template <std::integral T>
T add(T a, T b) {
    return a + b;
}

int main() {
    std::array<int, 3> values{10, 20, 30};
    std::span<int> view(values);

    std::cout << "ForgeKV C++20 environment\n";
    std::cout << "Concepts: " << add(10, 20) << '\n';
    std::cout << "Span size: " << view.size() << '\n';
    std::cout << "C++ standard: " << __cplusplus << '\n';
    std::cout << "Environment check passed.\n";

    return 0;
}
