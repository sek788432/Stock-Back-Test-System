#pragma once

#include <filesystem>

namespace bte::bindings::testing {

void setReplayCsvDataDirectoryForTests(std::filesystem::path directory);
void clearReplayCsvDataDirectoryForTests() noexcept;

} // namespace bte::bindings::testing
