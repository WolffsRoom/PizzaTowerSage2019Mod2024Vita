#ifndef PIZZA_VITA_GUI_POLICY_H
#define PIZZA_VITA_GUI_POLICY_H

#include <stdbool.h>

static inline bool PizzaVitaGuiPolicy_drawBeforePresentation(void) {
    return false;
}

static inline bool PizzaVitaGuiPolicy_targetApplicationSurface(void) {
    return false;
}

static inline bool PizzaVitaGuiPolicy_drawAfterPresentation(void) {
    return true;
}

static inline bool PizzaVitaGuiPolicy_targetHostFramebuffer(void) {
    return true;
}

static inline bool PizzaVitaGuiPolicy_restoreHostWhenSurfaceStackEmpty(
    bool inGuiPass
) {
    return inGuiPass;
}

#endif
