// The legacy retained FAT/VFS allocation is a storage backend concern.
#pragma once
#include <stdint.h>
namespace SdRecovery {
struct Result { bool ok; const char* status; };
bool capture(uint8_t& drive, void*& fs);
void detach(uint8_t drive);
Result remount(uint8_t drive, void* fs);
// Only after a canonical mount failure on a dedicated SPI bus. ok means
// a proven orphaned registration was removed; retry canonical mount once.
Result diagnoseAndRepair(uint8_t* sector, uint8_t maxFiles);
}
