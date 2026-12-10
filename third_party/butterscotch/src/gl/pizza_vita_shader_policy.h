#ifndef _BS_PIZZA_VITA_SHADER_POLICY_H_
#define _BS_PIZZA_VITA_SHADER_POLICY_H_

#include <stdbool.h>
#include <string.h>

/* GL arrays may be reflected as either their base name or element zero.
 * Never alias other elements: gm_Matrices[4] is not the array base. */
static inline bool PizzaVitaShaderPolicy_uniformNamesMatch(const char* actual,
                                                          const char* requested) {
    if (!actual || !requested) return false;
    size_t a = strlen(actual), b = strlen(requested);
    if (a >= 3 && strcmp(actual + a - 3, "[0]") == 0) a -= 3;
    if (b >= 3 && strcmp(requested + b - 3, "[0]") == 0) b -= 3;
    return a == b && strncmp(actual, requested, a) == 0;
}

static inline bool PizzaVitaShaderPolicy_requiresNative(const char* shaderName) {
    return shaderName != NULL && strcmp(shaderName, "shd_alphafix") == 0;
}

#endif
