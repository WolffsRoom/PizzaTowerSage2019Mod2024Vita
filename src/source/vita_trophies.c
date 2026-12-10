#include "vita_trophies.h"
#include "ini.h"

#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/system_param.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <vitaGL.h>

#define PT19_TROPHY_LOG_PATH   "ux0:data/pt19plus/pt19plus.log"
#define PT19_TROPHY_CACHE_PATH "ux0:data/pt19plus/trophies.bin"
#define PT19_TROPHY_PACK_PATH  "app0:sce_sys/trophy/PTSG00019_00/TROPHY.TRP"

static void trophyLogMsg(const char* text) {
    if (text == NULL) return;
    SceUID fd = sceIoOpen(PT19_TROPHY_LOG_PATH,
                          SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, text, strlen(text));
        sceIoWrite(fd, "\n", 1);
        sceIoClose(fd);
    }
}

static void trophyLogStage(const char* stage, int result) {
    char buf[192];
    snprintf(buf, sizeof(buf), "TROPHY=%s result=0x%08X", stage, (unsigned int)result);
    trophyLogMsg(buf);
}

typedef struct {
    int sdkVersion;
    SceCommonDialogParam commonParam;
    int context;
    int options;
    unsigned char reserved[128];
} SceNpTrophySetupDialogParam;

typedef struct {
    unsigned int bits[4];
} SceNpTrophyUnlockState;

typedef struct {
    int result;
    char reserved[128];
} SceNpTrophySetupDialogResultDiag;

int sceNpTrophyInit(void* unk);
int sceNpTrophyCreateContext(int* context, char* commId, char* commSign, unsigned long long options);
int sceNpTrophySetupDialogInit(SceNpTrophySetupDialogParam* param);
SceCommonDialogStatus sceNpTrophySetupDialogGetStatus(void);
int sceNpTrophySetupDialogTerm(void);
int sceNpTrophySetupDialogGetResult(SceNpTrophySetupDialogResultDiag* result);
int sceNpTrophyCreateHandle(int* handle);
int sceNpTrophyDestroyHandle(int handle);
int sceNpTrophyUnlockTrophy(int context, int handle, int id, int* platinumId);
int sceNpTrophyGetTrophyUnlockState(int context, int handle, SceNpTrophyUnlockState* state, unsigned int* count);

extern GLboolean vgl_has_cdlg_support;

static int trophyContext = -1;
static SceNpTrophyUnlockState unlockState;
static SceNpTrophyUnlockState pendingState;
static bool available = false;
static SceUID unlockSemaphore = -1;
static SceUID unlockThread = -1;
static volatile unsigned int queueRead = 0;
static volatile unsigned int queueWrite = 0;
static int unlockQueue[32];
static const char* lastStage = "not_started";
static int lastResult = 0;
static uint32_t localUnlockedMask = 0;

static void loadLocalMask(void) {
    SceUID fd = sceIoOpen(PT19_TROPHY_CACHE_PATH, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        uint32_t m = 0;
        if (sceIoRead(fd, &m, sizeof(m)) == (int)sizeof(m)) {
            localUnlockedMask = m & ~1U; // Never persist Platinum bit
        }
        sceIoClose(fd);
    }
}

static void saveLocalMask(void) {
    SceUID fd = sceIoOpen(PT19_TROPHY_CACHE_PATH,
                          SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd >= 0) {
        uint32_t m = localUnlockedMask & ~1U;
        sceIoWrite(fd, &m, sizeof(m));
        sceIoClose(fd);
    }
}

static bool trophyFail(const char* stage, int result) {
    lastStage = stage;
    lastResult = result;
    trophyLogStage(stage, result);
    return false;
}

const char* VitaTrophies_lastStage(void) { return lastStage; }
int VitaTrophies_lastResult(void) { return lastResult; }

static int trophyUnlockWorker(SceSize args, void* argp) {
    (void)args;
    (void)argp;
    for (;;) {
        if (sceKernelWaitSema(unlockSemaphore, 1, NULL) < 0) break;
        if (!available) break;
        unsigned int read = queueRead;
        __sync_synchronize();
        int id = unlockQueue[read & 31U];
        queueRead = read + 1U;

        int handle = -1;
        int platinumId = -1;
        unsigned int mask = 1U << (id & 31);
        if (sceNpTrophyCreateHandle(&handle) >= 0) {
            int result = sceNpTrophyUnlockTrophy(trophyContext, handle, id, &platinumId);
            sceNpTrophyDestroyHandle(handle);
            char ubuf[128];
            snprintf(ubuf, sizeof(ubuf), "TROPHY=unlock_done id=%03d res=0x%08X platinum=%d",
                     id, (unsigned int)result, platinumId);
            trophyLogMsg(ubuf);
            if (result >= 0 || result == (int)0x8055160F) {
                __sync_fetch_and_or(&unlockState.bits[id >> 5], mask);
            }
        }
        __sync_fetch_and_and(&pendingState.bits[id >> 5], ~mask);
    }
    return 0;
}

bool VitaTrophies_init(void) {
    loadLocalMask();
    if (available) {
        lastStage = "ready";
        lastResult = 0;
        return true;
    }
    trophyLogMsg("TROPHY=init_start id=PTSG00019_00");
    lastStage = "pack_open";
    lastResult = 0;

    SceUID pack = sceIoOpen(PT19_TROPHY_PACK_PATH, SCE_O_RDONLY, 0);
    if (pack < 0) return trophyFail("pack_missing", pack);
    sceIoClose(pack);

    // 12-byte SceNpCommunicationId: 9-byte Sony-compliant base "PTSG00019"
    // ([A-Z]{4}[0-9]{5}), NUL terminator, set number 0 (=> PTSG00019_00), reserved 0.
    // param.sfo intentionally omits NP_COMMUNICATION_ID to avoid C0-11133-9.
    static const unsigned char expectedId[12] = {
        'P','T','S','G','0','0','0','1','9','\0',0,0
    };
    unsigned char communicationId[12];
    memcpy(communicationId, expectedId, sizeof(communicationId));
    char signature[160] = {0xb9, 0xdd, 0xe1, 0x3b, 0x01, 0x00};

    int result = sceSysmoduleLoadModule(SCE_SYSMODULE_NP_TROPHY);
    if (result < 0) return trophyFail("load_np_trophy", result);

    result = sceNpTrophyInit(NULL);
    if (result < 0 && result != (int)0x80551602) {
        return trophyFail("np_trophy_init", result);
    }

    result = sceNpTrophyCreateContext(&trophyContext, (char*)communicationId, signature, 0);
    if (result < 0) {
        return trophyFail(result == (int)0x8055160C
                              ? "create_context_no_notrpdrm"
                              : "create_context",
                          result);
    }

    SceAppUtilInitParam appUtilParam;
    SceAppUtilBootParam appUtilBootParam;
    memset(&appUtilParam, 0, sizeof(appUtilParam));
    memset(&appUtilBootParam, 0, sizeof(appUtilBootParam));
    int appUtilRes = sceAppUtilInit(&appUtilParam, &appUtilBootParam);

    SceCommonDialogConfigParam dialogConfig;
    sceCommonDialogConfigParamInit(&dialogConfig);
    int sysLang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
    int enterBtn = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &sysLang);
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enterBtn);
    dialogConfig.language = (SceSystemParamLang)sysLang;
    dialogConfig.enterButtonAssign = (SceSystemParamEnterButtonAssign)enterBtn;
    int cfgRes = sceCommonDialogSetConfigParam(&dialogConfig);
    {
        char lbuf[160];
        snprintf(lbuf, sizeof(lbuf),
                 "TROPHY=dialog_cfg apputil=0x%08X cfg=0x%08X lang=%d enter=%d cdlg=%d",
                 (unsigned int)appUtilRes, (unsigned int)cfgRes,
                 sysLang, enterBtn, (int)vgl_has_cdlg_support);
        trophyLogMsg(lbuf);
    }

    // Present warmup frames so display/GXM backbuffer is established before the dialog runs.
    for (int w = 0; w < 8; ++w) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_FALSE);
    }

    SceNpTrophySetupDialogParam setup;
    memset(&setup, 0, sizeof(setup));
    _sceCommonDialogSetMagicNumber(&setup.commonParam);
    setup.sdkVersion = PSP2_SDK_VERSION;
    setup.context = trophyContext;

    trophyLogMsg("TROPHY=setup_dialog_init_before");
    result = sceNpTrophySetupDialogInit(&setup);
    trophyLogStage("setup_dialog_init_after", result);
    if (result < 0) {
        sceAppUtilShutdown();
        return trophyFail("setup_dialog_init", result);
    }

    bool setupTimedOut = false;
    int setupGetResult = 0;
    int setupDialogResult = 0;
    SceCommonDialogStatus setupStatus = SCE_COMMON_DIALOG_STATUS_RUNNING;
    int guard = 0;
    trophyLogMsg("TROPHY=dialog_loop_enter");
    while ((setupStatus = sceNpTrophySetupDialogGetStatus()) == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);
        if (++guard > 3600) {
            setupTimedOut = true;
            trophyLogMsg("TROPHY=setup_dialog_timeout");
            break;
        }
    }
    trophyLogStage("dialog_loop_exit", (int)setupStatus);
    if (!setupTimedOut) {
        SceNpTrophySetupDialogResultDiag dres;
        memset(&dres, 0, sizeof(dres));
        setupGetResult = sceNpTrophySetupDialogGetResult(&dres);
        setupDialogResult = dres.result;
        char rbuf[160];
        snprintf(rbuf, sizeof(rbuf),
                 "TROPHY=setup_dialog_result getresult=0x%08X dialog_result=0x%08X",
                 (unsigned int)setupGetResult, (unsigned int)setupDialogResult);
        trophyLogMsg(rbuf);
    }
    sceNpTrophySetupDialogTerm();
    sceAppUtilShutdown();

    if (setupTimedOut) return trophyFail("setup_dialog_timeout", (int)0x80551612);
    if (setupGetResult < 0) return trophyFail("setup_dialog_get_result", setupGetResult);
    if (setupDialogResult < 0) return trophyFail("setup_dialog_result", setupDialogResult);

    int handle = -1;
    unsigned int count = 0;
    int hres = sceNpTrophyCreateHandle(&handle);
    if (hres < 0) return trophyFail("create_handle", hres);
    int gus = sceNpTrophyGetTrophyUnlockState(trophyContext, handle, &unlockState, &count);
    sceNpTrophyDestroyHandle(handle);
    if (gus < 0) return trophyFail("get_unlock_state", gus);

    memset(&pendingState, 0, sizeof(pendingState));
    unlockSemaphore = sceKernelCreateSema("pt19plus trophy queue", 0, 0, 32, NULL);
    if (unlockSemaphore < 0) return trophyFail("create_semaphore", unlockSemaphore);
    unlockThread = sceKernelCreateThread("pt19plus trophy unlocker", trophyUnlockWorker,
                                         0x10000100, 0x10000, 0, 0, NULL);
    available = true;
    if (unlockThread < 0 || sceKernelStartThread(unlockThread, 0, NULL) < 0) {
        available = false;
        return trophyFail("start_unlock_thread", unlockThread);
    }

    lastStage = "ready";
    lastResult = 0;
    trophyLogMsg("TROPHY=ready");
    if (localUnlockedMask != 0U) {
        VitaTrophies_syncMask(localUnlockedMask);
    }
    return true;
}

bool VitaTrophies_isUnlocked(int id) {
    if (id < 0 || id >= PT19_TROPHY_COUNT) return false;
    unsigned int mask = 1U << (id & 31);
    return ((unlockState.bits[id >> 5] | pendingState.bits[id >> 5]) & mask) != 0;
}

void VitaTrophies_unlock(int id) {
    // Platinum (id == 0) is automatically awarded by PS Vita when 001..025 are all unlocked.
    if (id <= 0 || id >= PT19_TROPHY_COUNT) return;

    uint32_t bit = 1U << id;
    if ((localUnlockedMask & bit) == 0U) {
        localUnlockedMask |= bit;
        saveLocalMask();
    }

    if (!available) return;
    unsigned int mask = 1U << (id & 31);
    if (((unlockState.bits[id >> 5] | pendingState.bits[id >> 5]) & mask) != 0) return;

    unsigned int write = queueWrite;
    if (write - queueRead >= 32U) return;
    __sync_fetch_and_or(&pendingState.bits[id >> 5], mask);
    unlockQueue[write & 31U] = id;
    __sync_synchronize();
    queueWrite = write + 1U;
    sceKernelSignalSema(unlockSemaphore, 1);
}

unsigned int VitaTrophies_syncMask(uint32_t unlockedMask) {
    if (!available) return 0;
    unsigned int queued = 0;
    for (int id = 1; id < PT19_TROPHY_COUNT; ++id) {
        unsigned int mask = 1U << (id & 31);
        if ((unlockedMask & (1U << id)) == 0U ||
            ((unlockState.bits[id >> 5] | pendingState.bits[id >> 5]) & mask) != 0) {
            continue;
        }
        VitaTrophies_unlock(id);
        ++queued;
    }
    return queued;
}

void VitaTrophies_shutdown(void) {
    available = false;
    if (unlockThread >= 0) {
        sceKernelSignalSema(unlockSemaphore, 1);
        sceKernelWaitThreadEnd(unlockThread, NULL, NULL);
        sceKernelDeleteThread(unlockThread);
        unlockThread = -1;
    }
    if (unlockSemaphore >= 0) {
        sceKernelDeleteSema(unlockSemaphore);
        unlockSemaphore = -1;
    }
}

// ===[ Pizza Tower '19 Plus Trophy Mapping ]===

static const struct {
    const char* key;
    int trophyId;
} kCowboyTaskMap[] = {
    {"entry1",       1},
    {"entry2",       2},
    {"entry3",       3},
    {"medieval1",    4},
    {"medieval2",    5},
    {"medieval3",    6},
    {"ruin1",        7},
    {"ruin2",        8},
    {"ruin3",        9},
    {"dungeon1",     10},
    {"dungeon2",     11},
    {"dungeon3",     12},
    {"dragonslair1", 13},
    {"dragonslair2", 14},
    {"dragonslair3", 15},
};

static bool valIsTruthy(const char* value) {
    if (value == NULL || value[0] == '\0') return false;
    if (strcasecmp(value, "true") == 0) return true;
    return atof(value) >= 0.5;
}

static bool valIsValidRank(const char* value) {
    if (value == NULL) return false;
    while (*value == ' ' || *value == '\t' || *value == '"') value++;
    if (value[0] == '\0') return false;
    if (strcasecmp(value, "none") == 0 || strcmp(value, "-1") == 0) return false;
    char c = (char)tolower((unsigned char)value[0]);
    if (c == 'd' || c == 'c' || c == 'b' || c == 'a' || c == 's' || c == 'p' || c == 'h') {
        return true;
    }
    if (isdigit((unsigned char)value[0])) {
        return atoi(value) >= 0;
    }
    return false;
}

static bool valIsHighRank(const char* value) {
    if (value == NULL) return false;
    while (*value == ' ' || *value == '\t' || *value == '"') value++;
    if (value[0] == '\0') return false;
    char c = (char)tolower((unsigned char)value[0]);
    if (c == 's' || c == 'p') return true;
    if (isdigit((unsigned char)value[0])) {
        return atoi(value) >= 4;
    }
    return false;
}

static bool keyContainsDragon(const char* key) {
    if (key == NULL) return false;
    char lower[64];
    size_t i = 0;
    for (; key[i] != '\0' && i + 1 < sizeof(lower); ++i) {
        lower[i] = (char)tolower((unsigned char)key[i]);
    }
    lower[i] = '\0';
    return strstr(lower, "dragon") != NULL;
}

static void checkAllTreasuresInIni(const IniFile* ini) {
    if (ini == NULL) return;
    int count = 0;
    for (int s = 0; s < ini->count; ++s) {
        if (ini->sections[s].name != NULL && strcasecmp(ini->sections[s].name, "Treasures") == 0) {
            const IniSection* sec = &ini->sections[s];
            for (int k = 0; k < sec->count; ++k) {
                if (valIsTruthy(sec->values[k])) {
                    count++;
                }
            }
        }
    }
    if (count >= 1) VitaTrophies_unlock(19);
    if (count >= 4) VitaTrophies_unlock(20);
}

static void checkAllToppinsInIni(const IniFile* ini) {
    if (ini == NULL) return;
    char prefixes[16][48];
    unsigned int masks[16];
    int prefixCount = 0;

    for (int s = 0; s < ini->count; ++s) {
        if (ini->sections[s].name == NULL || strcasecmp(ini->sections[s].name, "Toppins") != 0) {
            continue;
        }
        const IniSection* sec = &ini->sections[s];
        for (int k = 0; k < sec->count; ++k) {
            const char* key = sec->keys[k];
            const char* val = sec->values[k];
            if (key == NULL || val == NULL || !valIsTruthy(val)) continue;
            if (atoi(val) >= 5) {
                VitaTrophies_unlock(22);
                return;
            }
            size_t len = strlen(key);
            if (len < 2 || len >= 48) continue;
            char last = key[len - 1];
            if (last < '1' || last > '5') continue;
            unsigned int bit = 1U << (unsigned int)(last - '1');
            char pref[48];
            memcpy(pref, key, len - 1);
            pref[len - 1] = '\0';
            int idx = -1;
            for (int p = 0; p < prefixCount; ++p) {
                if (strcasecmp(prefixes[p], pref) == 0) {
                    idx = p;
                    break;
                }
            }
            if (idx < 0 && prefixCount < 16) {
                idx = prefixCount++;
                snprintf(prefixes[idx], sizeof(prefixes[idx]), "%s", pref);
                masks[idx] = 0U;
            }
            if (idx >= 0) {
                masks[idx] |= bit;
                if (masks[idx] == 0x1FU) {
                    VitaTrophies_unlock(22);
                    return;
                }
            }
        }
    }
}

static void handleSingleEntry(const char* section, const char* key, const char* value, const IniFile* ini) {
    if (section == NULL || key == NULL || value == NULL) return;

    if (strcasecmp(section, "Achievements") == 0) {
        if (!valIsTruthy(value)) return;
        for (size_t i = 0; i < sizeof(kCowboyTaskMap) / sizeof(kCowboyTaskMap[0]); ++i) {
            if (strcasecmp(key, kCowboyTaskMap[i].key) == 0) {
                VitaTrophies_unlock(kCowboyTaskMap[i].trophyId);
                return;
            }
        }
        return;
    }

    if (strcasecmp(section, "GameProgress") == 0) {
        if (!valIsTruthy(value)) return;
        if (strcasecmp(key, "tutorialdone") == 0) {
            VitaTrophies_unlock(16);
        } else if (strcasecmp(key, "timetrialunlocked") == 0) {
            VitaTrophies_unlock(23);
        }
        return;
    }

    if (strcasecmp(section, "Ranks") == 0) {
        if (!valIsValidRank(value)) return;
        VitaTrophies_unlock(18);
        if (keyContainsDragon(key)) {
            VitaTrophies_unlock(21);
        }
        if (valIsHighRank(value)) {
            VitaTrophies_unlock(24);
        }
        return;
    }

    if (strcasecmp(section, "Treasures") == 0) {
        if (valIsTruthy(value)) {
            VitaTrophies_unlock(19);
            checkAllTreasuresInIni(ini);
        }
        return;
    }

    if (strcasecmp(section, "Toppins") == 0) {
        if (valIsTruthy(value)) {
            checkAllToppinsInIni(ini);
        }
        return;
    }

    if (strcasecmp(section, "Secrets") == 0) {
        if (atoi(value) >= 3) {
            VitaTrophies_unlock(25);
        }
        return;
    }
}

void Pt19Trophies_onIniWrite(const char* section, const char* key, const char* value, const void* currentIni) {
    handleSingleEntry(section, key, value, (const IniFile*)currentIni);
}

void Pt19Trophies_syncFromIni(const void* currentIni) {
    const IniFile* ini = (const IniFile*)currentIni;
    if (ini == NULL) return;
    for (int s = 0; s < ini->count; ++s) {
        const IniSection* sec = &ini->sections[s];
        if (sec->name == NULL) continue;
        for (int k = 0; k < sec->count; ++k) {
            handleSingleEntry(sec->name, sec->keys[k], sec->values[k], ini);
        }
    }
    checkAllTreasuresInIni(ini);
    checkAllToppinsInIni(ini);
}

void Pt19Trophies_onRoomEnter(const char* roomName) {
    if (roomName == NULL) return;
    if (strcmp(roomName, "rank_roomtutorial") == 0) {
        VitaTrophies_unlock(16);
    }
}

void Pt19Trophies_onManualPage(int page, int maxpage) {
    if (maxpage > 0 && page >= maxpage) {
        VitaTrophies_unlock(17);
    }
}
