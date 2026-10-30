#include "core/Version.h"
#include "TahoeVersion.h" // только здесь: новый коммит пересобирает один файл

namespace tahoe::version {
int number() { return TAHOE_VERSION; }
std::wstring commit() { return TAHOE_COMMIT_WSTR; }
} // namespace tahoe::version
