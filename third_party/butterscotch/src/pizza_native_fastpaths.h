#ifndef PIZZA_NATIVE_FASTPATHS_H
#define PIZZA_NATIVE_FASTPATHS_H

#include <stdbool.h>
#include <stdint.h>
#include "rvalue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VMContext VMContext;

/**
 * Register Pizza Tower native C fast-paths into the VM builtin map.
 * Must be called before funcCallCache is resolved in VM_createContext.
 *
 * Accelerates hot scripts identified in CPU profiles:
 * - Approach / gml_Script_Approach
 * - Wave / gml_Script_Wave
 * - bbox_in_camera / gml_Script_bbox_in_camera
 * - window_to_gui_* (identity transforms on Vita 960x544)
 * - reset_blendmode / gml_Script_reset_blendmode
 * - gameframe_* (no-ops for desktop window chrome decorators)
 * - (PIZZA_DEMO_2021) scr_solid, scr_solid_player, scr_slope, check_slope,
 *   check_slope_player, scr_solid_slope, point_in_camera(_ext), scr_keyname
 */
void PizzaNative_registerBuiltins(VMContext* ctx);

#if defined(PIZZA_DEMO_2021)
/**
 * Fast native C intercept for ultra-hot object Draw events in Demo 2021
 * (e.g. obj_secrettile_Draw_0 and obj_particlesystem_Draw_0).
 * Returns true if handled natively (setting *outResult).
 */
bool PizzaNative_tryExecuteEvent(VMContext* ctx, int32_t codeIndex, RValue* outResult);
#endif

#ifdef __cplusplus
}
#endif

#endif // PIZZA_NATIVE_FASTPATHS_H

