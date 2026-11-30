#pragma once

#include <cstdint>
#include <string_view>

// Locate libart.so in this process. Cheap: symbol tables are read from the
// file lazily, on the first lookup dlsym() cannot answer.
// Returns false if libart.so is not loaded.
bool InitElfSymbolResolver();

// Resolve a libart.so symbol: exact name, then the name plus a compiler-added
// `.__uniq.` tag, then the same class::method under a different signature.
// Returns nullptr if nothing matches.
void *ArtSymbolResolver(std::string_view symbol_name);

// First libart.so symbol whose name starts with `symbol_prefix`.
void *ArtSymbolPrefixResolver(std::string_view symbol_prefix);
