#include "lingo_vm.h"

namespace dd {
const LingoScriptDesc* const* getLiftedScripts(size_t& outCount) {
    outCount = 0;
    return nullptr;
}
const char* staticSymbolName(uint32_t) { return ""; }
uint32_t findStaticSymbol(std::string_view) { return UINT32_MAX; }
} // namespace dd
