#pragma once
#include <string>

// Версия этой сборки TahoeShell: число коммитов (номер выпуска на GitHub) и коммит — вшиты при сборке (CMake →
// TahoeVersion.h; так же — в сведения о файле exe, их читает обновлятор). 0 — собрано не из git
namespace tahoe::version {
int number();
std::wstring commit();
} // namespace tahoe::version
