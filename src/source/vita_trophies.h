#ifndef PT19PLUS_VITA_TROPHIES_H
#define PT19PLUS_VITA_TROPHIES_H

#include <stdbool.h>
#include <stdint.h>

#define PT19_TROPHY_COUNT 26

// Native Vita trophies are optional (requires NoTrpDrm + TROPHY.TRP).
// Gracefully falls back without crashing when unavailable.
bool VitaTrophies_init(void);
const char* VitaTrophies_lastStage(void);
int VitaTrophies_lastResult(void);
unsigned int VitaTrophies_syncMask(uint32_t unlockedMask);
bool VitaTrophies_isUnlocked(int id);
void VitaTrophies_unlock(int id);
void VitaTrophies_shutdown(void);

// High-level Pizza Tower '19 Plus event hooks
void Pt19Trophies_onIniWrite(const char* section, const char* key, const char* value, const void* currentIni);
void Pt19Trophies_syncFromIni(const void* currentIni);
void Pt19Trophies_onRoomEnter(const char* roomName);
void Pt19Trophies_onManualPage(int page, int maxpage);

#endif
