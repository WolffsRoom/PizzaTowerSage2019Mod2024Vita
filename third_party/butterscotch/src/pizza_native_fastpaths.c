#include "pizza_native_fastpaths.h"
#include "binary_utils.h"
#include "collision.h"
#include "gettime.h"
#include "gml_array.h"
#include "renderer.h"
#include "runner.h"
#include "runner_gamepad.h"
#include "runner_keyboard.h"
#include "rvalue.h"
#include "spatial_grid.h"
#include "stb_ds.h"
#include "text_utils.h"
#include "utils.h"
#include "vm.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ============================================================================
// Approach: Moves current toward target by amount without overshooting.
// ============================================================================
static RValue builtin_pizza_Approach(MAYBE_UNUSED VMContext *ctx, RValue *args,
                                     int32_t argCount) {
  if (argCount < 3) {
    return (argCount > 0) ? args[0] : RValue_makeReal(0.0);
  }
  GMLReal current = RValue_toReal(args[0]);
  GMLReal target = RValue_toReal(args[1]);
  GMLReal amount = RValue_toReal(args[2]);

  if (current < target) {
    current += amount;
    if (current > target) {
      return RValue_makeReal(target);
    }
  } else {
    current -= amount;
    if (current < target) {
      return RValue_makeReal(target);
    }
  }
  return RValue_makeReal(current);
}

// ============================================================================
// Wave: Sinusoidal oscillation between from and to with duration and offset.
// ============================================================================
static RValue builtin_pizza_Wave(VMContext *ctx, RValue *args,
                                 int32_t argCount) {
  if (argCount < 4) {
    return RValue_makeReal(0.0);
  }
  GMLReal from = RValue_toReal(args[0]);
  GMLReal to = RValue_toReal(args[1]);
  GMLReal duration = RValue_toReal(args[2]);
  GMLReal offset = RValue_toReal(args[3]);

  if (duration == 0.0) {
    return RValue_makeReal(from);
  }

  GMLReal currentTimeMs = 0.0;
  if (argCount >= 5 && args[4].type != RVALUE_UNDEFINED) {
    currentTimeMs = RValue_toReal(args[4]);
  } else if (ctx != nullptr && ctx->runner != nullptr) {
    currentTimeMs =
        (GMLReal)((nowNanos() - ctx->runner->gameStartTime) / 1000000.0);
  }

  GMLReal a4 = (to - from) * 0.5;
  GMLReal t = (((currentTimeMs * 0.001) + (duration * offset)) / duration) *
              (2.0 * M_PI);
  GMLReal wave = sinf((float)t);
  return RValue_makeReal(from + a4 + wave * a4);
}

// ============================================================================
// bbox_in_camera: Direct AABB overlap check between currentInstance and active
// camera.
// ============================================================================
static RValue builtin_pizza_bbox_in_camera(VMContext *ctx, RValue *args,
                                           int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeBool(false);
  }

  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  int32_t camId = 0;
  GMLReal padding = 0.0;

  if (argCount >= 1) {
    camId = RValue_toInt32(args[0]);
  }
  if (argCount >= 2) {
    padding = RValue_toReal(args[1]);
  }

  GMLCamera *camera = Runner_getCameraById(runner, camId);
  if (camera == nullptr) {
    camera = Runner_getCameraForView(runner, 0);
  }
  if (camera == nullptr) {
    return RValue_makeBool(true);
  }

  InstanceBBox bbox = Collision_computeBBox(runner, inst);
  GMLReal left, right, top, bottom;
  if (bbox.valid) {
    left = bbox.left;
    right = runner->collisionCompatibilityMode ? (bbox.right - 1) : bbox.right;
    top = bbox.top;
    bottom =
        runner->collisionCompatibilityMode ? (bbox.bottom - 1) : bbox.bottom;
  } else {
    left = right = inst->x;
    top = bottom = inst->y;
  }

  GMLReal camX = camera->viewX;
  GMLReal camY = camera->viewY;
  GMLReal camW = camera->viewWidth;
  GMLReal camH = camera->viewHeight;

  bool inside = (right >= (camX - padding) && left <= (camX + camW + padding) &&
                 bottom >= (camY - padding) && top <= (camY + camH + padding));

  return RValue_makeBool(inside);
}

#ifdef PIZZA_19_PLUS
// Pizza Tower '19 Plus: bbox_in_camera(viewIdx, targetInstOrObj, padding = 0)
// Matches CODE[388] gml_Script_bbox_in_camera:
//   var cam = view_camera[argument0];
//   return rectangle_in_rectangle(
//       argument1.bbox_left, argument1.bbox_top,
//       argument1.bbox_right, argument1.bbox_bottom,
//       camx - argument2, camy - argument2,
//       camx + camw + argument2, camy + camh + argument2);
static RValue builtin_pt19_bbox_in_camera(VMContext *ctx, RValue *args,
                                          int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 1) {
    return RValue_makeReal(0.0);
  }
  Runner *runner = ctx->runner;

  int32_t viewIdx = RValue_toInt32(args[0]);
  GMLCamera *camera = (viewIdx >= 0 && viewIdx < MAX_VIEWS)
                          ? Runner_getCameraForView(runner, viewIdx)
                          : Runner_getCameraById(runner, viewIdx);
  if (camera == nullptr) {
    return RValue_makeReal(0.0);
  }

  Instance *target = nullptr;
  if (argCount < 2 || args[1].type == RVALUE_UNDEFINED) {
    target = ctx->currentInstance;
  } else {
    int32_t targetId = RValue_toInt32(args[1]);
    if (targetId == -1 /* self */) {
      target = ctx->currentInstance;
    } else if (targetId == -2 /* other */) {
      target = ctx->otherInstance;
    } else if (targetId >= 100000) {
      Instance *cand = hmget(runner->instancesById, targetId);
      if (cand != nullptr && cand->active && !cand->destroyed) {
        target = cand;
      }
    } else if (targetId >= 0 && runner->instancesByObject != nullptr &&
               (uint32_t)targetId < runner->dataWin->objt.count) {
      Instance **bucket = runner->instancesByObject[targetId];
      ptrdiff_t n = arrlen(bucket);
      for (ptrdiff_t i = 0; i < n; ++i) {
        if (bucket[i] != nullptr && bucket[i]->active && !bucket[i]->destroyed) {
          target = bucket[i];
          break;
        }
      }
    }
  }
  if (target == nullptr) {
    return RValue_makeReal(0.0);
  }

  GMLReal padding = (argCount >= 3 && args[2].type != RVALUE_UNDEFINED)
                        ? RValue_toReal(args[2])
                        : 0.0;

  InstanceBBox bbox = Collision_computeBBox(runner, target);
  GMLReal left, right, top, bottom;
  if (bbox.valid) {
    left = bbox.left;
    right = runner->collisionCompatibilityMode ? (bbox.right - 1) : bbox.right;
    top = bbox.top;
    bottom =
        runner->collisionCompatibilityMode ? (bbox.bottom - 1) : bbox.bottom;
  } else {
    left = right = target->x;
    top = bottom = target->y;
  }

  GMLReal sx1 = camera->viewX - padding;
  GMLReal sy1 = camera->viewY - padding;
  GMLReal sx2 = camera->viewX + camera->viewWidth + padding;
  GMLReal sy2 = camera->viewY + camera->viewHeight + padding;

  if (right < sx1 || left > sx2 || bottom < sy1 || top > sy2) {
    return RValue_makeReal(0.0);
  }
  if (left >= sx1 && right <= sx2 && top >= sy1 && bottom <= sy2) {
    return RValue_makeReal(1.0);
  }
  return RValue_makeReal(2.0);
}
#endif

// ============================================================================
// window_to_gui_*: Identity transform on Vita 960x544 fullscreen.
// ============================================================================
static RValue builtin_pizza_window_to_gui(MAYBE_UNUSED VMContext *ctx,
                                          RValue *args, int32_t argCount) {
  if (argCount < 1) {
    return RValue_makeReal(0.0);
  }
  return args[0];
}

// ============================================================================
// reset_blendmode: Fast C dispatch to reset GPU blend mode to bm_normal.
// ============================================================================
static RValue builtin_pizza_reset_blendmode(VMContext *ctx,
                                            MAYBE_UNUSED RValue *args,
                                            MAYBE_UNUSED int32_t argCount) {
  if (ctx != nullptr && ctx->runner != nullptr &&
      ctx->runner->renderer != nullptr) {
    ctx->runner->renderer->vtable->gpuSetBlendMode(ctx->runner->renderer,
                                                   0 /* bm_normal */);
  }
  return RValue_makeUndefined();
}

// ============================================================================
// gameframe stubs: Window decoration no-ops for handheld console.
// ============================================================================
static RValue builtin_pizza_noop(MAYBE_UNUSED VMContext *ctx,
                                 MAYBE_UNUSED RValue *args,
                                 MAYBE_UNUSED int32_t argCount) {
  return RValue_makeReal(0.0);
}

#if defined(PIZZA_DEMO_2021)
// ============================================================================
// Pizza Tower Demo 2021 Native C Fast-Paths
// ============================================================================

typedef struct {
  DataWin *dataWin;
  int32_t codeSecretTileDraw;
  int32_t codeParticleSystemDraw;
  int32_t objSolid;
  int32_t objGhostWall;
  int32_t objMach3Solid;
  int32_t objPlatform;
  int32_t objGrindRail;
  int32_t objSlope;
  int32_t objGrindRailSlope;
  int32_t varState;
  int32_t varXscale;
  int32_t varSprMach3Boost;
  int32_t varTauntStoredState;
  int32_t varTiles;
  int32_t varTilemapSprite;
  int32_t varAlpha;
  int32_t varDebrisList;
  int32_t varCollectList;
  int32_t varSpriteIndex;
  int32_t varImageIndex;
  int32_t varX;
  int32_t varY;
  int32_t varImageAngle;
} Demo2021NativeCache;

static Demo2021NativeCache g_d21 = {0};

static int32_t d21_findObjectByName(DataWin *dw, const char *name,
                                    int32_t fallback) {
  if (dw == nullptr)
    return fallback;
  for (uint32_t i = 0; i < dw->objt.count; ++i) {
    if (dw->objt.objects[i].name != nullptr &&
        strcmp(dw->objt.objects[i].name, name) == 0) {
      return (int32_t)i;
    }
  }
  return fallback;
}

static int32_t d21_findCodeByName(VMContext *ctx, const char *name) {
  if (ctx == nullptr || ctx->codeIndexByName == nullptr)
    return -1;
  ptrdiff_t idx = shgeti(ctx->codeIndexByName, (char *)name);
  return (idx >= 0) ? ctx->codeIndexByName[idx].value : -1;
}

static void d21_initCache(VMContext *ctx) {
  if (ctx == nullptr || ctx->dataWin == nullptr)
    return;
  DataWin *dw = ctx->dataWin;
  g_d21.dataWin = dw;
  g_d21.codeSecretTileDraw =
      d21_findCodeByName(ctx, "gml_Object_obj_secrettile_Draw_0");
  g_d21.codeParticleSystemDraw =
      d21_findCodeByName(ctx, "gml_Object_obj_particlesystem_Draw_0");

  g_d21.objSolid = d21_findObjectByName(dw, "obj_solid", 236);
  g_d21.objGhostWall = d21_findObjectByName(dw, "obj_ghostwall", 532);
  g_d21.objMach3Solid = d21_findObjectByName(dw, "obj_mach3solid", 14);
  g_d21.objPlatform = d21_findObjectByName(dw, "obj_platform", 430);
  g_d21.objGrindRail = d21_findObjectByName(dw, "obj_grindrail", 451);
  g_d21.objSlope = d21_findObjectByName(dw, "obj_slope", 235);
  g_d21.objGrindRailSlope = d21_findObjectByName(dw, "obj_grindrailslope", 1);

  g_d21.varState = VM_getOrAllocateVarID(ctx, "state");
  g_d21.varXscale = VM_getOrAllocateVarID(ctx, "xscale");
  g_d21.varSprMach3Boost = VM_getOrAllocateVarID(ctx, "spr_mach3boost");
  g_d21.varTauntStoredState = VM_getOrAllocateVarID(ctx, "tauntstoredstate");
  g_d21.varTiles = VM_getOrAllocateVarID(ctx, "tiles");
  g_d21.varTilemapSprite = VM_getOrAllocateVarID(ctx, "tilemap_sprite");
  g_d21.varAlpha = VM_getOrAllocateVarID(ctx, "alpha");
  g_d21.varDebrisList = VM_getOrAllocateVarID(ctx, "debris_list");
  g_d21.varCollectList = VM_getOrAllocateVarID(ctx, "collect_list");
  g_d21.varSpriteIndex = VM_getOrAllocateVarID(ctx, "sprite_index");
  g_d21.varImageIndex = VM_getOrAllocateVarID(ctx, "image_index");
  g_d21.varX = VM_getOrAllocateVarID(ctx, "x");
  g_d21.varY = VM_getOrAllocateVarID(ctx, "y");
  g_d21.varImageAngle = VM_getOrAllocateVarID(ctx, "image_angle");
}

static inline void d21_syncSpatialGridIfNeeded(Runner *runner,
                                               Instance *caller) {
  if (runner->spatialGrid != nullptr &&
      arrlen(runner->spatialGrid->dirtyInstances) > 0) {
    bool onlyCallerDirty = true;
    int32_t dirtyLen = (int32_t)arrlen(runner->spatialGrid->dirtyInstances);
    for (int32_t i = 0; i < dirtyLen; ++i) {
      if ((uint32_t)runner->spatialGrid->dirtyInstances[i] !=
          caller->instanceId) {
        onlyCallerDirty = false;
        break;
      }
    }
    if (!onlyCallerDirty) {
      SpatialGrid_syncGrid(runner, runner->spatialGrid);
    }
  }
}

static inline bool d21_slopeFormula(Runner *runner, InstanceBBox callerBBox,
                                    Instance *slope, InstanceBBox slopeBBox) {
  bool compat = runner->collisionCompatibilityMode;
  GMLReal cLeft = callerBBox.left;
  GMLReal cRight = compat ? (callerBBox.right - 1.0) : callerBBox.right;
  GMLReal cBottom = compat ? (callerBBox.bottom - 1.0) : callerBBox.bottom;

  GMLReal sLeft = slopeBBox.left;
  GMLReal sRight = compat ? (slopeBBox.right - 1.0) : slopeBBox.right;
  GMLReal sTop = slopeBBox.top;
  GMLReal sBottom = compat ? (slopeBBox.bottom - 1.0) : slopeBBox.bottom;

  GMLReal denom = sRight - sLeft;
  if (denom == 0.0)
    return false;

  GMLReal objectSide, slopeStart, sgn;
  if (slope->imageXscale > 0.0f) {
    objectSide = cRight;
    slopeStart = sBottom;
    sgn = 1.0;
  } else {
    objectSide = cLeft;
    slopeStart = sTop;
    sgn = (slope->imageXscale < 0.0f) ? -1.0 : 0.0;
  }

  GMLReal m = sgn * (sBottom - sTop) / denom;
  GMLReal slopeY = slopeStart - GMLReal_bankersRound(m * (objectSide - sLeft));
  return cBottom >= slopeY;
}

static Instance *d21_findOverlappingSlope(Runner *runner, Instance *caller,
                                          InstanceBBox callerBBox,
                                          int32_t slopeObjId,
                                          InstanceBBox *outSlopeBBox) {
  if (runner->spatialGrid == nullptr || !callerBBox.valid || slopeObjId < 0)
    return nullptr;
  SpatialGridQuery query =
      SpatialGrid_prepareQuery(runner, callerBBox.left, callerBBox.top,
                               callerBBox.right, callerBBox.bottom, slopeObjId);
  for (int32_t gx = query.range.minGridX; gx <= query.range.maxGridX; ++gx) {
    for (int32_t gy = query.range.minGridY; gy <= query.range.maxGridY; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;
        if (!VM_isObjectOrDescendant(runner->dataWin, other->objectIndex,
                                     slopeObjId))
          continue;

        InstanceBBox otherBBox = Collision_computeBBox(runner, other);
        if (!otherBBox.valid)
          continue;
        if (Collision_instancesOverlapPrecise(runner, caller, other, callerBBox,
                                              otherBBox)) {
          if (outSlopeBBox != nullptr)
            *outSlopeBBox = otherBBox;
          return other;
        }
      }
    }
  }
  return nullptr;
}

static bool d21_checkSlopeAtCurrent(Runner *runner, Instance *caller,
                                    int32_t slopeObjId, Instance **outSlope) {
  d21_syncSpatialGridIfNeeded(runner, caller);
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid)
    return false;
  InstanceBBox slopeBBox;
  Instance *slope = d21_findOverlappingSlope(runner, caller, callerBBox,
                                             slopeObjId, &slopeBBox);
  if (slope == nullptr)
    return false;
  if (outSlope != nullptr)
    *outSlope = slope;
  return d21_slopeFormula(runner, callerBBox, slope, slopeBBox);
}

static RValue builtin_d21_check_slope(VMContext *ctx, RValue *args,
                                      int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 1) {
    return RValue_makeBool(false);
  }
  int32_t slopeObj = RValue_toInt32(args[0]);
  return RValue_makeBool(d21_checkSlopeAtCurrent(
      ctx->runner, ctx->currentInstance, slopeObj, nullptr));
}

static RValue builtin_d21_scr_slope(VMContext *ctx, MAYBE_UNUSED RValue *args,
                                    MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeBool(false);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  d21_syncSpatialGridIfNeeded(runner, caller);
  float savedY = caller->y;
  caller->y = savedY + 1.0f;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  bool hit = false;
  if (callerBBox.valid) {
    InstanceBBox slopeBBox;
    Instance *slope = d21_findOverlappingSlope(runner, caller, callerBBox,
                                               g_d21.objSlope, &slopeBBox);
    if (slope != nullptr &&
        d21_slopeFormula(runner, callerBBox, slope, slopeBBox)) {
      hit = true;
    }
  }
  caller->y = savedY;
  return RValue_makeBool(hit);
}

static RValue builtin_d21_scr_solid_slope(VMContext *ctx, RValue *args,
                                          int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 2) {
    return RValue_makeBool(false);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  d21_syncSpatialGridIfNeeded(runner, caller);
  float savedX = caller->x;
  float savedY = caller->y;
  caller->x = (float)RValue_toReal(args[0]);
  caller->y = (float)RValue_toReal(args[1]);
  Instance *slope = nullptr;
  bool hit = false;
  if (d21_checkSlopeAtCurrent(runner, caller, g_d21.objSlope, &slope) &&
      slope != nullptr) {
    GMLReal slopeSign = (slope->imageXscale > 0.0f)
                            ? 1.0
                            : ((slope->imageXscale < 0.0f) ? -1.0 : 0.0);
    RValue xscaleVal = Instance_getSelfVar(caller, g_d21.varXscale);
    GMLReal callerXscale =
        (xscaleVal.type != RVALUE_UNDEFINED) ? RValue_toReal(xscaleVal) : 0.0;
    if (slopeSign != callerXscale) {
      hit = true;
    }
  }
  caller->x = savedX;
  caller->y = savedY;
  return RValue_makeBool(hit);
}

static inline bool d21_checkOneWayPlatformAt(Runner *runner, Instance *caller,
                                             Instance *plat,
                                             InstanceBBox platBBox, float testX,
                                             float oldY, float testY) {
  caller->x = testX;
  caller->y = oldY;
  InstanceBBox oldBBox = Collision_computeBBox(runner, caller);
  bool overlappedOld =
      oldBBox.valid && Collision_instancesOverlapPrecise(runner, caller, plat,
                                                         oldBBox, platBBox);
  caller->y = testY;
  return !overlappedOld;
}

static RValue builtin_d21_scr_solid(VMContext *ctx, RValue *args,
                                    int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 2) {
    return RValue_makeBool(false);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  if (runner->spatialGrid == nullptr)
    return RValue_makeBool(false);

  d21_syncSpatialGridIfNeeded(runner, caller);

  float oldX = caller->x;
  float oldY = caller->y;
  float testX = (float)RValue_toReal(args[0]);
  float testY = (float)RValue_toReal(args[1]);
  bool movingDown = (testY > oldY);

  caller->x = testX;
  caller->y = testY;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid) {
    caller->x = oldX;
    caller->y = oldY;
    return RValue_makeBool(false);
  }

  DataWin *dw = runner->dataWin;
  SpatialGridQuery query = SpatialGrid_prepareQuery(
      runner, callerBBox.left, callerBBox.top, callerBBox.right,
      callerBBox.bottom, INSTANCE_ALL);

  bool found = false;
  Instance *firstSlope = nullptr;
  InstanceBBox firstSlopeBBox = {0};

  for (int32_t gx = query.range.minGridX; gx <= query.range.maxGridX && !found;
       ++gx) {
    for (int32_t gy = query.range.minGridY;
         gy <= query.range.maxGridY && !found; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;

        int32_t oid = other->objectIndex;
        bool isSolid = (oid == g_d21.objSolid || oid == g_d21.objGhostWall ||
                        oid == g_d21.objMach3Solid ||
                        VM_isObjectOrDescendant(dw, oid, g_d21.objSolid));
        bool isPlat = (!isSolid && movingDown &&
                       (oid == g_d21.objPlatform ||
                        VM_isObjectOrDescendant(dw, oid, g_d21.objPlatform)));
        bool isSlope = (!isSolid && !isPlat && firstSlope == nullptr &&
                        (oid == g_d21.objSlope ||
                         VM_isObjectOrDescendant(dw, oid, g_d21.objSlope)));
        if (!isSolid && !isPlat && !isSlope)
          continue;

        InstanceBBox otherBBox = Collision_computeBBox(runner, other);
        if (!otherBBox.valid)
          continue;
        if (!Collision_instancesOverlapPrecise(runner, caller, other,
                                               callerBBox, otherBBox))
          continue;

        if (isSolid) {
          found = true;
          break;
        } else if (isPlat) {
          if (d21_checkOneWayPlatformAt(runner, caller, other, otherBBox, testX,
                                        oldY, testY)) {
            found = true;
            break;
          }
        } else if (isSlope) {
          firstSlope = other;
          firstSlopeBBox = otherBBox;
        }
      }
    }
  }

  if (!found && firstSlope != nullptr) {
    found = d21_slopeFormula(runner, callerBBox, firstSlope, firstSlopeBBox);
  }

  caller->x = oldX;
  caller->y = oldY;
  return RValue_makeBool(found);
}

static RValue builtin_d21_scr_solid_player(VMContext *ctx, RValue *args,
                                           int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 2) {
    return RValue_makeBool(false);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  if (runner->spatialGrid == nullptr)
    return RValue_makeBool(false);

  d21_syncSpatialGridIfNeeded(runner, caller);

  float oldX = caller->x;
  float oldY = caller->y;
  float testX = (float)RValue_toReal(args[0]);
  float testY = (float)RValue_toReal(args[1]);
  bool movingDown = (testY > oldY);

  RValue stateVal = Instance_getSelfVar(caller, g_d21.varState);
  int64_t playerState =
      (stateVal.type != RVALUE_UNDEFINED) ? RValue_toInt64(stateVal) : 0;

  bool mach3SolidPassThrough = false;
  if (playerState == 121) {
    mach3SolidPassThrough = true;
  } else if (playerState == 105) {
    RValue boostVal = Instance_getSelfVar(caller, g_d21.varSprMach3Boost);
    if (boostVal.type != RVALUE_UNDEFINED &&
        caller->spriteIndex == RValue_toInt32(boostVal)) {
      mach3SolidPassThrough = true;
    }
  } else if (playerState == 61) {
    RValue storedVal = Instance_getSelfVar(caller, g_d21.varTauntStoredState);
    if (storedVal.type != RVALUE_UNDEFINED &&
        RValue_toInt64(storedVal) == 121) {
      mach3SolidPassThrough = true;
    }
  }

  caller->x = testX;
  caller->y = testY;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid) {
    caller->x = oldX;
    caller->y = oldY;
    return RValue_makeBool(false);
  }

  GMLReal callerBottom = runner->collisionCompatibilityMode
                             ? (callerBBox.bottom - 1.0)
                             : callerBBox.bottom;
  bool checkPlat = (movingDown && playerState != 93);
  bool checkGrindRail =
      (movingDown && playerState == 78 && (((int64_t)callerBottom % 16) == 0));
  bool checkGrindSlope = (playerState == 78);

  DataWin *dw = runner->dataWin;
  SpatialGridQuery query = SpatialGrid_prepareQuery(
      runner, callerBBox.left, callerBBox.top, callerBBox.right,
      callerBBox.bottom, INSTANCE_ALL);

  bool found = false;
  Instance *firstSlope = nullptr;
  InstanceBBox firstSlopeBBox = {0};
  Instance *firstGrindSlope = nullptr;
  InstanceBBox firstGrindSlopeBBox = {0};

  for (int32_t gx = query.range.minGridX; gx <= query.range.maxGridX && !found;
       ++gx) {
    for (int32_t gy = query.range.minGridY;
         gy <= query.range.maxGridY && !found; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;

        int32_t oid = other->objectIndex;
        bool isSolid = (oid == g_d21.objSolid || oid == g_d21.objGhostWall ||
                        oid == g_d21.objMach3Solid ||
                        VM_isObjectOrDescendant(dw, oid, g_d21.objSolid));
        if (isSolid) {
          if (oid == g_d21.objGhostWall && playerState == 16)
            continue;
          if (oid == g_d21.objMach3Solid && mach3SolidPassThrough)
            continue;
          InstanceBBox otherBBox = Collision_computeBBox(runner, other);
          if (otherBBox.valid &&
              Collision_instancesOverlapPrecise(runner, caller, other,
                                                callerBBox, otherBBox)) {
            found = true;
            break;
          }
          continue;
        }

        if (checkPlat &&
            (oid == g_d21.objPlatform ||
             VM_isObjectOrDescendant(dw, oid, g_d21.objPlatform))) {
          InstanceBBox otherBBox = Collision_computeBBox(runner, other);
          if (otherBBox.valid &&
              Collision_instancesOverlapPrecise(runner, caller, other,
                                                callerBBox, otherBBox)) {
            if (d21_checkOneWayPlatformAt(runner, caller, other, otherBBox,
                                          testX, oldY, testY)) {
              found = true;
              break;
            }
          }
          continue;
        }

        if (checkGrindRail &&
            (oid == g_d21.objGrindRail ||
             VM_isObjectOrDescendant(dw, oid, g_d21.objGrindRail))) {
          InstanceBBox otherBBox = Collision_computeBBox(runner, other);
          if (otherBBox.valid &&
              Collision_instancesOverlapPrecise(runner, caller, other,
                                                callerBBox, otherBBox)) {
            if (d21_checkOneWayPlatformAt(runner, caller, other, otherBBox,
                                          testX, oldY, testY)) {
              found = true;
              break;
            }
          }
          continue;
        }

        if (firstSlope == nullptr &&
            (oid == g_d21.objSlope ||
             VM_isObjectOrDescendant(dw, oid, g_d21.objSlope))) {
          InstanceBBox otherBBox = Collision_computeBBox(runner, other);
          if (otherBBox.valid &&
              Collision_instancesOverlapPrecise(runner, caller, other,
                                                callerBBox, otherBBox)) {
            firstSlope = other;
            firstSlopeBBox = otherBBox;
          }
          continue;
        }

        if (checkGrindSlope && firstGrindSlope == nullptr &&
            (oid == g_d21.objGrindRailSlope ||
             VM_isObjectOrDescendant(dw, oid, g_d21.objGrindRailSlope))) {
          InstanceBBox otherBBox = Collision_computeBBox(runner, other);
          if (otherBBox.valid &&
              Collision_instancesOverlapPrecise(runner, caller, other,
                                                callerBBox, otherBBox)) {
            firstGrindSlope = other;
            firstGrindSlopeBBox = otherBBox;
          }
          continue;
        }
      }
    }
  }

  if (!found && firstSlope != nullptr) {
    found = d21_slopeFormula(runner, callerBBox, firstSlope, firstSlopeBBox);
  }
  if (!found && firstGrindSlope != nullptr) {
    found = d21_slopeFormula(runner, callerBBox, firstGrindSlope,
                             firstGrindSlopeBBox);
  }

  caller->x = oldX;
  caller->y = oldY;
  return RValue_makeBool(found);
}

static RValue builtin_d21_scr_keyname(MAYBE_UNUSED VMContext *ctx, RValue *args,
                                      int32_t argCount) {
  if (argCount < 1)
    return RValue_makeString("");
  int32_t k = RValue_toInt32(args[0]);
  switch (k) {
  case 38:
    return RValue_makeString("UP");
  case 40:
    return RValue_makeString("DOWN");
  case 37:
    return RValue_makeString("LEFT");
  case 39:
    return RValue_makeString("RIGHT");
  case 90: /* Z = Jump */
    return RValue_makeString("CROSS");
  case 88: /* X = Grab */
    return RValue_makeString("SQUARE");
  case 67: /* C = Taunt */
    return RValue_makeString("TRIANGLE");
  case 16:
  case 160:
  case 161: /* Shift = Dash */
    return RValue_makeString("R1");
  case 17:
  case 162:
  case 163: /* Ctrl */
    return RValue_makeString("L1");
  case 27: /* Escape = Pause */
    return RValue_makeString("START");
  case 13: /* Enter */
    return RValue_makeString("CROSS");
  case 32: /* Space */
    return RValue_makeString("CIRCLE");
  case 8: /* Backspace */
    return RValue_makeString("SELECT");
  case 65: /* A */
    return RValue_makeString("CIRCLE");
  case 83: /* S */
    return RValue_makeString("L1");
  case 68: /* D */
    return RValue_makeString("R1");
  case -1:
    return RValue_makeString("PRESS BUTTON");
  default: {
    if (k >= 32 && k < 127) {
      char buf[2] = {(char)k, '\0'};
      return RValue_makeString(buf);
    }
    return RValue_makeString("BUTTON");
  }
  }
}

static inline int32_t d21_arrayLen(GMLArray *arr) {
  if (arr == nullptr)
    return 0;
  if (arr->type == GML_MODERN_ARRAY)
    return arr->modern.length;
  return (arr->legacy.rowCount > 0) ? arr->legacy.rows[0].length : 0;
}

static bool d21_execSecretTileDraw(VMContext *ctx) {
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  if (runner == nullptr || runner->renderer == nullptr || inst == nullptr)
    return true;

  RValue tilesVal = Instance_getSelfVar(inst, g_d21.varTiles);
  if (tilesVal.type != RVALUE_ARRAY || tilesVal.array == nullptr)
    return true;
  GMLArray *tilesOuter = tilesVal.array;
  if (d21_arrayLen(tilesOuter) <= 0)
    return true;

  RValue alphaVal = Instance_getSelfVar(inst, g_d21.varAlpha);
  float alpha = (alphaVal.type != RVALUE_UNDEFINED)
                    ? (float)RValue_toReal(alphaVal)
                    : 1.0f;
  if (alpha <= 0.001f)
    return true;

  RValue sprArrVal = Instance_getSelfVar(inst, g_d21.varTilemapSprite);
  if (sprArrVal.type != RVALUE_ARRAY || sprArrVal.array == nullptr)
    return true;
  GMLArray *sprArr = sprArrVal.array;
  int32_t sprCount = d21_arrayLen(sprArr);

  GMLCamera *cam = Runner_getCameraForView(runner, 0);
  float camL = -1e9f, camT = -1e9f, camR = 1e9f, camB = 1e9f;
  if (cam != nullptr) {
    camL = (float)cam->viewX - 32.0f;
    camT = (float)cam->viewY - 32.0f;
    camR = (float)(cam->viewX + cam->viewWidth) + 32.0f;
    camB = (float)(cam->viewY + cam->viewHeight) + 32.0f;
  }

  DataWin *dw = runner->dataWin;
  Renderer *renderer = runner->renderer;
  for (int32_t k = 0; k < sprCount; ++k) {
    RValue *sprSlot = GMLArray_slot(sprArr, k);
    if (sprSlot == nullptr)
      continue;
    int32_t sprIdx = RValue_toInt32(*sprSlot);
    if (sprIdx < 0 || (uint32_t)sprIdx >= dw->sprt.count)
      continue;
    int32_t wTiles = (int32_t)(dw->sprt.sprites[sprIdx].width / 32);
    if (wTiles <= 0)
      continue;

    RValue *layerSlot = GMLArray_slot(tilesOuter, k);
    if (layerSlot == nullptr || layerSlot->type != RVALUE_ARRAY ||
        layerSlot->array == nullptr)
      continue;
    GMLArray *layerArr = layerSlot->array;
    int32_t tileCount = d21_arrayLen(layerArr);

    for (int32_t i = 0; i < tileCount; ++i) {
      RValue *tileSlot = GMLArray_slot(layerArr, i);
      if (tileSlot == nullptr || tileSlot->type != RVALUE_ARRAY ||
          tileSlot->array == nullptr)
        continue;
      GMLArray *b = tileSlot->array;
      RValue *b0 = GMLArray_slot(b, 0);
      RValue *b1 = GMLArray_slot(b, 1);
      RValue *b2 = GMLArray_slot(b, 2);
      if (b0 == nullptr || b1 == nullptr || b2 == nullptr)
        continue;

      float bx = (float)RValue_toReal(*b1);
      float by = (float)RValue_toReal(*b2);
      if (bx + 32.0f < camL || bx > camR || by + 32.0f < camT || by > camB)
        continue;

      int32_t idx = RValue_toInt32(*b0);
      if (idx < 0)
        continue;
      int32_t left = (idx % wTiles) * 32;
      int32_t top = (idx / wTiles) * 32;
      Renderer_drawSpritePartExt(renderer, sprIdx, 0, left, top, 32, 32, bx, by,
                                 1.0f, 1.0f, 0.0f, bx, by, 0xFFFFFFU, alpha);
    }
  }
  return true;
}

static bool d21_execParticleSystemDraw(VMContext *ctx) {
  Runner *runner = ctx->runner;
  if (runner == nullptr || runner->renderer == nullptr ||
      ctx->globalScopeInstance == nullptr)
    return true;
  Renderer *renderer = runner->renderer;
  int32_t listPoolLen = (int32_t)arrlen(runner->dsListPool);

  GMLCamera *cam = Runner_getCameraForView(runner, 0);
  float camX = cam ? (float)cam->viewX : 0.0f;
  float camY = cam ? (float)cam->viewY : 0.0f;
  float camW = cam ? (float)cam->viewWidth : 960.0f;
  float camH = cam ? (float)cam->viewHeight : 544.0f;

  RValue debrisVal =
      Instance_getSelfVar(ctx->globalScopeInstance, g_d21.varDebrisList);
  if (debrisVal.type != RVALUE_UNDEFINED) {
    int32_t listId = RValue_toInt32(debrisVal);
    if (listId >= 0 && listId < listPoolLen &&
        !runner->dsListPool[listId].freed) {
      RValue *items = runner->dsListPool[listId].items;
      int32_t count = (int32_t)arrlen(items);
      for (int32_t i = 0; i < count; ++i) {
        if (items[i].type != RVALUE_STRUCT || items[i].structInst == nullptr)
          continue;
        Instance *q = items[i].structInst;
        float qx = (float)RValue_toReal(
            VM_structGetVariableByVarId(q, g_d21.varX, -1));
        float qy = (float)RValue_toReal(
            VM_structGetVariableByVarId(q, g_d21.varY, -1));
        if (qx < camX - 128.0f || qx > camX + camW + 128.0f ||
            qy < camY - 128.0f || qy > camY + camH + 128.0f)
          continue;
        int32_t spr = RValue_toInt32(
            VM_structGetVariableByVarId(q, g_d21.varSpriteIndex, -1));
        int32_t img = RValue_toInt32(
            VM_structGetVariableByVarId(q, g_d21.varImageIndex, -1));
        float ang = (float)RValue_toReal(
            VM_structGetVariableByVarId(q, g_d21.varImageAngle, -1));
        Renderer_drawSpriteExt(renderer, spr, img, qx, qy, 1.0f, 1.0f, ang,
                               0xFFFFFFU, 1.0f);
      }
    }
  }

  RValue collectVal =
      Instance_getSelfVar(ctx->globalScopeInstance, g_d21.varCollectList);
  if (collectVal.type != RVALUE_UNDEFINED) {
    int32_t listId = RValue_toInt32(collectVal);
    if (listId >= 0 && listId < listPoolLen &&
        !runner->dsListPool[listId].freed) {
      RValue *items = runner->dsListPool[listId].items;
      int32_t count = (int32_t)arrlen(items);
      for (int32_t i = 0; i < count; ++i) {
        if (items[i].type != RVALUE_STRUCT || items[i].structInst == nullptr)
          continue;
        Instance *b = items[i].structInst;
        float bx = (float)RValue_toReal(
            VM_structGetVariableByVarId(b, g_d21.varX, -1));
        float by = (float)RValue_toReal(
            VM_structGetVariableByVarId(b, g_d21.varY, -1));
        int32_t spr = RValue_toInt32(
            VM_structGetVariableByVarId(b, g_d21.varSpriteIndex, -1));
        int32_t img = RValue_toInt32(
            VM_structGetVariableByVarId(b, g_d21.varImageIndex, -1));
        Renderer_drawSpriteExt(renderer, spr, img, bx + camX, by + camY, 1.0f,
                               1.0f, 0.0f, 0xFFFFFFU, 1.0f);
      }
    }
  }
  return true;
}

bool PizzaNative_tryExecuteEvent(VMContext *ctx, int32_t codeIndex,
                                 RValue *outResult) {
  if (ctx == nullptr || g_d21.dataWin != ctx->dataWin)
    return false;
  if (codeIndex == g_d21.codeSecretTileDraw && codeIndex >= 0) {
    d21_execSecretTileDraw(ctx);
    if (outResult != nullptr)
      *outResult = RValue_makeUndefined();
    return true;
  }
  if (codeIndex == g_d21.codeParticleSystemDraw && codeIndex >= 0) {
    d21_execParticleSystemDraw(ctx);
    if (outResult != nullptr)
      *outResult = RValue_makeUndefined();
    return true;
  }
  return false;
}
#endif

// ============================================================================
// Universal Camera & Input Fast-Paths (Full Game + Demos)
// ============================================================================
static RValue builtin_pizza_point_in_camera(VMContext *ctx, RValue *args,
                                            int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 3)
    return RValue_makeBool(false);
  GMLReal px = RValue_toReal(args[0]);
  GMLReal py = RValue_toReal(args[1]);
  int32_t camId = RValue_toInt32(args[2]);
  GMLCamera *cam = Runner_getCameraById(ctx->runner, camId);
  if (cam == nullptr)
    cam = Runner_getCameraForView(ctx->runner, 0);
  if (cam == nullptr)
    return RValue_makeBool(false);
  bool inside = (px >= cam->viewX && px <= cam->viewX + cam->viewWidth &&
                 py >= cam->viewY && py <= cam->viewY + cam->viewHeight);
  return RValue_makeBool(inside);
}

static RValue builtin_pizza_point_in_camera_ext(VMContext *ctx, RValue *args,
                                                int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 5)
    return RValue_makeBool(false);
  GMLReal px = RValue_toReal(args[0]);
  GMLReal py = RValue_toReal(args[1]);
  int32_t camId = RValue_toInt32(args[2]);
  GMLReal padX = RValue_toReal(args[3]);
  GMLReal padY = RValue_toReal(args[4]);
  GMLCamera *cam = Runner_getCameraById(ctx->runner, camId);
  if (cam == nullptr)
    cam = Runner_getCameraForView(ctx->runner, 0);
  if (cam == nullptr)
    return RValue_makeBool(false);
  bool inside =
      (px >= cam->viewX - padX && px <= cam->viewX + cam->viewWidth + padX &&
       py >= cam->viewY - padY && py <= cam->viewY + cam->viewHeight + padY);
  return RValue_makeBool(inside);
}

/* Full Game scr_getinput() calls tdp_input_get(key_name) 121 times per frame!
 * Its GML body is strictly: return ds_map_find_value(global.input_list, arg0).
 * Looking up global.input_list directly in C avoids 121 VM call frames and
 * 121 struct "Object" probe scans every single frame (~2-3 ms/frame saved). */
static DataWin *g_tdpDataWin = nullptr;
static int32_t g_varInputList = -1;

static RValue builtin_pizza_tdp_input_get(VMContext *ctx, RValue *args,
                                          int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->globalScopeInstance == nullptr || argCount < 1) {
    return RValue_makeUndefined();
  }
  if (g_tdpDataWin != ctx->dataWin) {
    g_tdpDataWin = ctx->dataWin;
    g_varInputList = VM_getOrAllocateVarID(ctx, "input_list");
  }
  if (g_varInputList < 0)
    return RValue_makeUndefined();

  RValue mapIdVal =
      Instance_getSelfVar(ctx->globalScopeInstance, g_varInputList);
  if (mapIdVal.type == RVALUE_UNDEFINED)
    return RValue_makeUndefined();
  int32_t mapId = RValue_toInt32(mapIdVal);

  Runner *runner = ctx->runner;
  if (mapId < 0 || mapId >= (int32_t)arrlen(runner->dsMapPool)) {
    return RValue_makeUndefined();
  }
  DsMapEntry *map = runner->dsMapPool[mapId];
  if (map == nullptr)
    return RValue_makeUndefined();

  ptrdiff_t idx;
  if (args[0].type == RVALUE_STRING && args[0].string != nullptr) {
    idx = shgeti(map, args[0].string);
  } else {
    char *key = RValue_toString(args[0]);
    idx = shgeti(map, key);
    free(key);
  }
  if (idx < 0)
    return RValue_makeUndefined();

  RValue val = map[idx].value;
  if (val.type == RVALUE_STRING && val.string != nullptr) {
    return RValue_makeOwnedString(safeStrdup(val.string));
  }
  /* Return a weak view: the ds_map retains ownership. The caller's Pop will
   * incRef into the destination slot; leaving ownsReference=true here would
   * cause RValue_free() to decRef and free the struct still stored in the map! */
  val.ownsReference = false;
  return val;
}

static RValue builtin_pizza_object_get_depth(VMContext *ctx, RValue *args,
                                             int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 1)
    return RValue_makeReal(0.0);
  int32_t objIdx = RValue_toInt32(args[0]);
  DataWin *dw = ctx->runner->dataWin;
  if (dw == nullptr || objIdx < 0 || (uint32_t)objIdx >= dw->objt.count)
    return RValue_makeReal(0.0);
  return RValue_makeReal((GMLReal)dw->objt.objects[objIdx].depth);
}

static RValue builtin_pizza_instance_create(VMContext *ctx, RValue *args,
                                            int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 3)
    return RValue_makeReal(INSTANCE_NOONE);
  Runner *runner = ctx->runner;
  DataWin *dw = runner->dataWin;
  GMLReal x = RValue_toReal(args[0]);
  GMLReal y = RValue_toReal(args[1]);
  int32_t objIdx = RValue_toInt32(args[2]);
  if (dw == nullptr || objIdx < 0 || (uint32_t)objIdx >= dw->objt.count)
    return RValue_makeReal(INSTANCE_NOONE);
  int32_t depth = dw->objt.objects[objIdx].depth;
  Instance *callerInst = ctx->currentInstance;
  Instance *inst = Runner_createInstanceWithDepth(runner, x, y, objIdx, depth);
  if (inst == nullptr)
    return RValue_makeReal(INSTANCE_NOONE);
  if (callerInst != nullptr && ctx->creatorVarID >= 0) {
    Instance_setSelfVar(inst, ctx->creatorVarID,
                        RValue_makeReal((GMLReal)callerInst->instanceId));
  }
#ifdef PLATFORM_VITA
  {
    const char *objName = dw->objt.objects[objIdx].name;
    if (objName != nullptr &&
        (strcmp(objName, "obj_fadeout") == 0 ||
         strcmp(objName, "obj_titlecard") == 0 ||
         strcmp(objName, "obj_loadingscreen") == 0)) {
      extern void PizzaVita_logLine(const char *message);
      char sline[128];
      snprintf(sline, sizeof(sline), "SPAWN obj=%s id=%u caller=%s", objName,
               (unsigned)inst->instanceId,
               (callerInst && callerInst->objectIndex >= 0 &&
                (uint32_t)callerInst->objectIndex < dw->objt.count &&
                dw->objt.objects[callerInst->objectIndex].name)
                   ? dw->objt.objects[callerInst->objectIndex].name
                   : "<none>");
      PizzaVita_logLine(sline);
    }
  }
#endif
  return RValue_makeReal((GMLReal)inst->instanceId);
}

static RValue builtin_pizza_concat(MAYBE_UNUSED VMContext *ctx, RValue *args,
                                   int32_t argCount) {
  if (argCount <= 0)
    return RValue_makeOwnedString(safeStrdup(""));
  char *tempBufs[16];
  const char *parts[16];
  size_t lens[16];
  int32_t count = argCount;
  char **dynTemps = nullptr;
  const char **dynParts = nullptr;
  size_t *dynLens = nullptr;
  char **tArr = tempBufs;
  const char **pArr = parts;
  size_t *lArr = lens;
  if (count > 16) {
    dynTemps = (char **)safeCalloc((size_t)count, sizeof(char *));
    dynParts = (const char **)safeMalloc((size_t)count * sizeof(const char *));
    dynLens = (size_t *)safeMalloc((size_t)count * sizeof(size_t));
    tArr = dynTemps;
    pArr = dynParts;
    lArr = dynLens;
  }
  size_t totalLen = 0;
  for (int32_t i = 0; i < count; ++i) {
    if (args[i].type == RVALUE_STRING && args[i].string != nullptr) {
      tArr[i] = nullptr;
      pArr[i] = args[i].string;
    } else {
      tArr[i] = RValue_toString(args[i]);
      pArr[i] = tArr[i] != nullptr ? tArr[i] : "";
    }
    lArr[i] = strlen(pArr[i]);
    totalLen += lArr[i];
  }
  char *out = (char *)safeMalloc(totalLen + 1);
  char *dst = out;
  for (int32_t i = 0; i < count; ++i) {
    if (lArr[i] > 0) {
      memcpy(dst, pArr[i], lArr[i]);
      dst += lArr[i];
    }
    free(tArr[i]);
  }
  *dst = '\0';
  if (count > 16) {
    free(dynTemps);
    free(dynParts);
    free(dynLens);
  }
  return RValue_makeOwnedString(out);
}

#if defined(PLATFORM_VITA) && !defined(PIZZA_DEMO_2021) &&                     \
    !defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) && !defined(PIZZA_SAGE_2019)
static int32_t g_grannyDefaultBgSprite = -2;
static int32_t g_grannyDefaultBubbleSprite = -2;

static int32_t pizza_findSpriteByName(DataWin *dw, const char *name) {
  if (dw == nullptr || name == nullptr)
    return -1;
  for (uint32_t i = 0; i < dw->sprt.count; ++i) {
    if (dw->sprt.sprites[i].present && dw->sprt.sprites[i].name != nullptr &&
        strcmp(dw->sprt.sprites[i].name, name) == 0) {
      return (int32_t)i;
    }
  }
  return -1;
}

static RValue builtin_pizza_scr_draw_granny_texture(VMContext *ctx,
                                                    RValue *args,
                                                    int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || ctx->dataWin == nullptr ||
      argCount < 6) {
    return RValue_makeUndefined();
  }
  Renderer *renderer = ctx->runner->renderer;
  if (renderer->vtable == nullptr ||
      renderer->vtable->drawMaskedTiledSprite == nullptr) {
    return RValue_makeUndefined();
  }
  DataWin *dw = ctx->dataWin;
  float x = (float)RValue_toReal(args[0]);
  float y = (float)RValue_toReal(args[1]);
  float xscale = (float)RValue_toReal(args[2]);
  float yscale = (float)RValue_toReal(args[3]);
  float texX = (float)RValue_toReal(args[4]);
  float texY = (float)RValue_toReal(args[5]);

  int32_t bgSprIdx = -1;
  if (argCount >= 7 && args[6].type != RVALUE_UNDEFINED) {
    bgSprIdx = RValue_toInt32(args[6]);
  } else {
    if (g_grannyDefaultBgSprite == -2)
      g_grannyDefaultBgSprite =
          pizza_findSpriteByName(dw, "spr_pizzagrannytexture");
    bgSprIdx = g_grannyDefaultBgSprite;
  }

  int32_t bubbleSprIdx = -1;
  if (argCount >= 8 && args[7].type != RVALUE_UNDEFINED) {
    bubbleSprIdx = RValue_toInt32(args[7]);
  } else {
    if (g_grannyDefaultBubbleSprite == -2)
      g_grannyDefaultBubbleSprite =
          pizza_findSpriteByName(dw, "spr_tutorialbubble");
    bubbleSprIdx = g_grannyDefaultBubbleSprite;
  }

  if (bgSprIdx < 0 || (uint32_t)bgSprIdx >= dw->sprt.count ||
      bubbleSprIdx < 0 || (uint32_t)bubbleSprIdx >= dw->sprt.count) {
    return RValue_makeUndefined();
  }
  Sprite *bgSpr = &dw->sprt.sprites[bgSprIdx];
  Sprite *bubbleSpr = &dw->sprt.sprites[bubbleSprIdx];
  if (!bgSpr->present || bgSpr->textureCount == 0 ||
      bgSpr->tpagIndices == nullptr || !bubbleSpr->present ||
      bubbleSpr->textureCount == 0 || bubbleSpr->tpagIndices == nullptr) {
    return RValue_makeUndefined();
  }

  float w = (float)bubbleSpr->width * xscale;
  float h = (float)bubbleSpr->height * yscale;
  renderer->vtable->drawMaskedTiledSprite(
      renderer, bubbleSpr->tpagIndices[0], bgSpr->tpagIndices[0],
      (float)bgSpr->originX, (float)bgSpr->originY, x, y, w, h, texX, texY,
      renderer->drawAlpha);
  return RValue_makeUndefined();
}
#endif

#if defined(PIZZA_19_PLUS)
// ============================================================================
// Pizza Tower '19 Plus SAGE Demo Native C Fast-Paths
// ============================================================================

typedef struct {
  DataWin *dataWin;
  int32_t objSolid;
  int32_t objSlope;
  int32_t objPlatform;
  int32_t objInfestedWater;
  int32_t objGrindRailSlope;
  int32_t objGrindRail;
  int32_t objRamp;
  int32_t objDrawController;
  int32_t varGuiSurf;
  int32_t shdPalSwapper;
  int32_t shdPalPremultiply;
  Runner *palUniformRunner;
  int32_t uPalNTexel, uPalNUVs, uPalNIndex, uPalNTexture;
  int32_t uPalPMTexel, uPalPMUVs, uPalPMIndex, uPalPMTexture;
  int32_t varState;
  int32_t varSprMachSlideBoost3;
  int32_t varSprMachSlideBoost3End;
  Runner *extArgsRunner;
  int32_t extArgsBufId;
  // Cached Juju Adams Input 7.0 handles & varIDs
  VMContext *inputGlobalVm;
  Instance *inputGlobalStruct;
  int32_t codeInputGlobal;
  int32_t codeInputGetTime;
  int32_t codeInputHotswapTick;
  int32_t codeInputPlayerTickSources;
  int32_t codeInputSourceSet;
  int32_t codeInputGamepadTypeOverrideSet;
  int32_t varGamepadConnsInternal;
  int32_t varGamepads;
  int32_t varSourceGamepad;
  int32_t varGamepadTypeOverride;
  int32_t varSimpleType;
  int32_t varRawType;
  int32_t varPlayers;
  int32_t varBasicVerbArray;
  int32_t varCleared;
  int32_t varGameInputAllowed;
  int32_t varSourceMode;
  int32_t varProfileName;
  int32_t varProfilesDict;
  int32_t varVerbStateDict;
  int32_t varSourceArray;
  int32_t varIndex;
  int32_t varSource;
  int32_t varGamepad;
  int32_t varType;
  int32_t varValue;
  int32_t varRaw;
  int32_t varAnalogue;
  int32_t varRawAnalogue;
  int32_t varMinThreshold;
  int32_t varMaxThreshold;
  int32_t varThresholdMin;
  int32_t varThresholdMax;
  int32_t varAxisThresholdsDict;
  int32_t varAxisNegative;
  int32_t varMini;
  int32_t varMaxi;
  int32_t varGamepadIndex;
  int32_t varVirtualValue;
  int32_t varVirtualRawValue;
  int32_t varVirtualAnalogue;
  int32_t varForceValue;
  int32_t varForceAnalogue;
  int32_t varInactive;
  int32_t varHeld;
  int32_t varPress;
  int32_t varRelease;
  int32_t varHeldTime;
  int32_t varPressTime;
  int32_t varReleaseTime;
  int32_t varMappingGmToRaw;
  int32_t codeScrCollide;
  int32_t codeScrCollideEnemy;
  int32_t codeStringWidthFancy;
  int32_t codeDrawTextFancy;
  int32_t shdPremultiply;
  int32_t shdSdfPremultiply;
  int32_t varFontExtra;
  int32_t varGrounded;
  int32_t varVsp;
  int32_t varHsp;
  int32_t varGrav;
  int32_t varKilled;
  int32_t varHp;
  int32_t varThrown;
  int32_t varParried;
  int32_t varPummelled;
  int32_t varPreviousValue;
  int32_t varPreviousRawAnalogue;
  int32_t varDoublePress;
  int32_t varDoubleRelease;
  int32_t varLongPress;
  int32_t varLongRelease;
  int32_t varQuickPress;
  int32_t varTogglePrevValue;
  int32_t varToggleValue;
  // v0.20 lighting + pointloss overrides
  int32_t objPlayer;
  int32_t objLamp;
  int32_t varThinFont;
  int32_t varSurf;
  int32_t varW;
  int32_t varH;
  int32_t varTarget;
  int32_t varRadius;
  int32_t varRadiusGrow;
  int32_t varCircleRadius;
  int32_t varCircleRadiusPhase;
  // v0.22 TV text, disappearing cheese floor, hub gate, and ratblock fast-paths
  int32_t objJunk;
  int32_t objMortProjectile;
  int32_t sprCheeseBlock;
  int32_t sprCheeseBlockFalling;
  int32_t sprCheeseBlockReform;
  int32_t sprMoldyCheese;
  int32_t sprMoldyCheeseFalling;
  int32_t sprMoldyCheeseReform;
  int32_t sprMaskNull;
  int32_t sprRailH2;
  int32_t codePushNotif;
  int32_t codeSageGateDraw0;
  int32_t codeRatBlockStep0;
  int32_t codeDrawInput;
  int32_t codeInputProfileGet;
  int32_t varInputs;
  int32_t varFalling;
  int32_t varReset;
  int32_t varSaveRoom;
  int32_t varUnlockedAnim;
  int32_t varUnlocked;
  int32_t varCurrSpr;
  int32_t varGateSpd;
  int32_t varShouldSniff;
  int32_t varBumpSpr;
  // v0.23 frametime stability fast-paths (collectibles, startgate, parallax)
  int32_t objMetalBlock;
  int32_t objDestructibles;
  int32_t objTargetBlock;
  int32_t codeStartGateDraw0;
  int32_t varMagnetized;
  int32_t varMagnetSpeed;
  int32_t varCollectSound;
  int32_t varSecretSpeed;
  // v0.23 Vita Video menu & resolution/FPS/language controls
  int32_t codeOptionsMenuCreate0;
  int32_t codeOptionSelectionCtor;
  int32_t codeApplyVideoGlobals;
  int32_t codeConfigGetOption;
  int32_t codeConfigSetOption;
  int32_t codeStringGet;
  int32_t varOptionStack;
  int32_t varOptions;
  int32_t varSelections;
  int32_t varVariable;
  int32_t varSection;
  int32_t varName;
  int32_t varOptValue;
  int32_t varChosenSel;
  int32_t varParent;
  int32_t varYSpacing;
  int32_t varMaxHeight;
  int32_t varScreenSizes;
  int32_t varResMode;
  int32_t varResNumb;
  int32_t varVitaRes;
  int32_t varCurrentRes;
  int32_t varCurrentInternalRes;
  int32_t varVsync;
  int32_t varFpsLimit;
  int32_t varLanguage;
  int32_t varFullscreen;
  int32_t varUpdateMethod;
  // v0.28 Step optimization caches (fire_ray, escapecollect, static solidvisible)
  int32_t spr1x1;
  int32_t sprSausageCollect;
  int32_t varPanic;
  int32_t varSolidVisible;
  // v0.29 Bloodsauce dark-room lightsource fast-path cache
  int32_t objLightSource;
  int32_t varDistance;
  int32_t varDarkObjArr;
  int32_t varDarkAlpha;
  // v0.30/v0.32 Disclaimer layout + Input tick native fast-paths
  int32_t codeDrawTextTransformedHook;
  int32_t codeVerbStateTick;
  int32_t codeGamepadMappingTick;
  int32_t varDiscStr;
  int32_t varDiscAnim;
  int32_t varDiscSpin;
  int32_t varDiscSquash;
  int32_t varGlobal;
  int32_t varFrame;
  int32_t varCurrentTime;
  int32_t varToggleMomentaryState;
  int32_t varCooldownState;
  int32_t varPlayer;
  int32_t varLastInputTime;
  int32_t varMaxValue;
  int32_t varPreviousHeld;
  int32_t varConsumed;
  int32_t varDoublePressTime;
  int32_t varDoubleHeld;
  int32_t varDoubleHeldTime;
  int32_t varDoubleReleaseTime;
  int32_t varLongPressTime;
  int32_t varLongHeld;
  int32_t varLongHeldTime;
  int32_t varLongReleaseTime;
  int32_t varQuickPressTime;
  int32_t varGroupInactive;
  int32_t varRawHistoryArray;
  int32_t varHeldPrevious;
  int32_t varValuePrevious;
  int32_t varValueDelta;
  int32_t varRawPositive;
  int32_t varRawNegative;
  int32_t varHatMask;
  int32_t varHatMaskPositive;
  int32_t varHatMaskNegative;
  int32_t varPosClampNeg;
  int32_t varPosClampPos;
  int32_t varNegClampNeg;
  int32_t varNegClampPos;
  int32_t varLimitedRange;
  int32_t varExtendedRange;
  int32_t varReverse;
  int32_t varClampNegative;
  int32_t varClampPositive;
  int32_t varInvert;
  int32_t varScale;
  // Direct cache for GM gamepad constant varIDs (32768..32831)
  int32_t gmConstVarIds[64];
} Pt19NativeCache;

static Pt19NativeCache g_pt19 = {0};

static int32_t pt19_findObjectByName(DataWin *dw, const char *name,
                                     int32_t fallback) {
  if (dw == nullptr)
    return fallback;
  for (uint32_t i = 0; i < dw->objt.count; ++i) {
    if (dw->objt.objects[i].name != nullptr &&
        strcmp(dw->objt.objects[i].name, name) == 0) {
      return (int32_t)i;
    }
  }
  return fallback;
}

static int32_t pt19_findSpriteByName(DataWin *dw, const char *name,
                                     int32_t fallback) {
  if (dw == nullptr)
    return fallback;
  for (uint32_t i = 0; i < dw->sprt.count; ++i) {
    if (dw->sprt.sprites[i].name != nullptr &&
        strcmp(dw->sprt.sprites[i].name, name) == 0) {
      return (int32_t)i;
    }
  }
  return fallback;
}

static void pt19_initCache(VMContext *ctx) {
  if (ctx == nullptr || ctx->dataWin == nullptr)
    return;
  DataWin *dw = ctx->dataWin;
  g_pt19.dataWin = dw;
  g_pt19.objSolid = pt19_findObjectByName(dw, "obj_solid", 345);
  g_pt19.objSlope = pt19_findObjectByName(dw, "obj_slope", 342);
  g_pt19.objPlatform = pt19_findObjectByName(dw, "obj_platform", 287);
  g_pt19.objInfestedWater =
      pt19_findObjectByName(dw, "obj_infestedwater", 172);
  g_pt19.objGrindRailSlope =
      pt19_findObjectByName(dw, "obj_grindrailslope", 163);
  g_pt19.objGrindRail = pt19_findObjectByName(dw, "obj_grindrail", 162);
  g_pt19.objRamp = pt19_findObjectByName(dw, "obj_ramp", 304);
  g_pt19.objDrawController = pt19_findObjectByName(dw, "obj_drawcontroller", 112);
  g_pt19.varGuiSurf = VM_getOrAllocateVarID(ctx, "guisurf");
  g_pt19.shdPalSwapper = -1;
  g_pt19.shdPalPremultiply = -1;
  g_pt19.shdPremultiply = -1;
  g_pt19.shdSdfPremultiply = -1;
  for (uint32_t si = 0; si < dw->shdr.count; ++si) {
    const char *sn = dw->shdr.shaders[si].name;
    if (sn == nullptr) continue;
    if (strcmp(sn, "shd_pal_swapper") == 0) g_pt19.shdPalSwapper = (int32_t)si;
    else if (strcmp(sn, "shd_pal_premultiply") == 0) g_pt19.shdPalPremultiply = (int32_t)si;
    else if (strcmp(sn, "shd_premultiply") == 0) g_pt19.shdPremultiply = (int32_t)si;
    else if (strcmp(sn, "shd_sdf_premultiply") == 0) g_pt19.shdSdfPremultiply = (int32_t)si;
  }
  g_pt19.palUniformRunner = nullptr;

  g_pt19.varState = VM_getOrAllocateVarID(ctx, "state");
  g_pt19.varSprMachSlideBoost3 =
      VM_getOrAllocateVarID(ctx, "spr_machslideboost3");
  g_pt19.varSprMachSlideBoost3End =
      VM_getOrAllocateVarID(ctx, "spr_machslideboost3end");
  g_pt19.extArgsRunner = nullptr;
  g_pt19.extArgsBufId = -1;
  g_pt19.inputGlobalVm = nullptr;
  g_pt19.inputGlobalStruct = nullptr;

  g_pt19.codeInputGlobal = -1;
  g_pt19.codeInputGetTime = -1;
  g_pt19.codeInputHotswapTick = -1;
  g_pt19.codeInputPlayerTickSources = -1;
  g_pt19.codeInputSourceSet = -1;
  g_pt19.codeInputGamepadTypeOverrideSet = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t idx;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script___input_global");
    if (idx >= 0) g_pt19.codeInputGlobal = ctx->codeIndexByName[idx].value;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script___input_get_time");
    if (idx >= 0) g_pt19.codeInputGetTime = ctx->codeIndexByName[idx].value;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script___input_hotswap_tick");
    if (idx >= 0) g_pt19.codeInputHotswapTick = ctx->codeIndexByName[idx].value;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script___input_player_tick_sources");
    if (idx >= 0) g_pt19.codeInputPlayerTickSources = ctx->codeIndexByName[idx].value;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_input_source_set");
    if (idx >= 0) g_pt19.codeInputSourceSet = ctx->codeIndexByName[idx].value;
    idx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_input_player_gamepad_type_override_set");
    if (idx >= 0) g_pt19.codeInputGamepadTypeOverrideSet = ctx->codeIndexByName[idx].value;
  }

  g_pt19.varGamepadConnsInternal = VM_getOrAllocateVarID(ctx, "__gamepad_connections_internal");
  g_pt19.varGamepads = VM_getOrAllocateVarID(ctx, "__gamepads");
  g_pt19.varSourceGamepad = VM_getOrAllocateVarID(ctx, "__source_gamepad");
  g_pt19.varGamepadTypeOverride = VM_getOrAllocateVarID(ctx, "__gamepad_type_override");
  g_pt19.varSimpleType = VM_getOrAllocateVarID(ctx, "__simple_type");
  g_pt19.varRawType = VM_getOrAllocateVarID(ctx, "__raw_type");
  g_pt19.varPlayers = VM_getOrAllocateVarID(ctx, "__players");
  g_pt19.varBasicVerbArray = VM_getOrAllocateVarID(ctx, "__basic_verb_array");
  g_pt19.varCleared = VM_getOrAllocateVarID(ctx, "__cleared");
  g_pt19.varGameInputAllowed = VM_getOrAllocateVarID(ctx, "__game_input_allowed");
  g_pt19.varSourceMode = VM_getOrAllocateVarID(ctx, "__source_mode");
  g_pt19.varProfileName = VM_getOrAllocateVarID(ctx, "__profile_name");
  g_pt19.varProfilesDict = VM_getOrAllocateVarID(ctx, "__profiles_dict");
  g_pt19.varVerbStateDict = VM_getOrAllocateVarID(ctx, "__verb_state_dict");
  g_pt19.varSourceArray = VM_getOrAllocateVarID(ctx, "__source_array");
  g_pt19.varIndex = VM_getOrAllocateVarID(ctx, "__index");
  g_pt19.varSource = VM_getOrAllocateVarID(ctx, "__source");
  g_pt19.varGamepad = VM_getOrAllocateVarID(ctx, "__gamepad");
  g_pt19.varType = VM_getOrAllocateVarID(ctx, "__type");
  g_pt19.varValue = VM_getOrAllocateVarID(ctx, "__value");
  g_pt19.varRaw = VM_getOrAllocateVarID(ctx, "__raw");
  g_pt19.varAnalogue = VM_getOrAllocateVarID(ctx, "__analogue");
  g_pt19.varRawAnalogue = VM_getOrAllocateVarID(ctx, "__raw_analogue");
  g_pt19.varMinThreshold = VM_getOrAllocateVarID(ctx, "__min_threshold");
  g_pt19.varMaxThreshold = VM_getOrAllocateVarID(ctx, "__max_threshold");
  g_pt19.varThresholdMin = VM_getOrAllocateVarID(ctx, "__threshold_min");
  g_pt19.varThresholdMax = VM_getOrAllocateVarID(ctx, "__threshold_max");
  g_pt19.varAxisThresholdsDict = VM_getOrAllocateVarID(ctx, "__axis_thresholds_dict");
  g_pt19.varAxisNegative = VM_getOrAllocateVarID(ctx, "__axis_negative");
  g_pt19.varMini = VM_getOrAllocateVarID(ctx, "__mini");
  g_pt19.varMaxi = VM_getOrAllocateVarID(ctx, "__maxi");
  g_pt19.varGamepadIndex = VM_getOrAllocateVarID(ctx, "__gamepad_index");
  g_pt19.varVirtualValue = VM_getOrAllocateVarID(ctx, "__virtual_value");
  g_pt19.varVirtualRawValue = VM_getOrAllocateVarID(ctx, "__virtual_raw_value");
  g_pt19.varVirtualAnalogue = VM_getOrAllocateVarID(ctx, "__virtual_analogue");
  g_pt19.varForceValue = VM_getOrAllocateVarID(ctx, "__force_value");
  g_pt19.varForceAnalogue = VM_getOrAllocateVarID(ctx, "__force_analogue");
  g_pt19.varInactive = VM_getOrAllocateVarID(ctx, "__inactive");
  g_pt19.varHeld = VM_getOrAllocateVarID(ctx, "__held");
  g_pt19.varPress = VM_getOrAllocateVarID(ctx, "__press");
  g_pt19.varRelease = VM_getOrAllocateVarID(ctx, "__release");
  g_pt19.varHeldTime = VM_getOrAllocateVarID(ctx, "__held_time");
  g_pt19.varPressTime = VM_getOrAllocateVarID(ctx, "__press_time");
  g_pt19.varReleaseTime = VM_getOrAllocateVarID(ctx, "__release_time");
  g_pt19.varMappingGmToRaw = VM_getOrAllocateVarID(ctx, "__mapping_gm_to_raw");
  g_pt19.codeScrCollide = -1;
  g_pt19.codeScrCollideEnemy = -1;
  g_pt19.codeStringWidthFancy = -1;
  g_pt19.codeDrawTextFancy = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_scr_collide");
    if (cidx >= 0) g_pt19.codeScrCollide = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_scr_collide_enemy");
    if (cidx >= 0) g_pt19.codeScrCollideEnemy = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_string_width_fancy");
    if (cidx >= 0) g_pt19.codeStringWidthFancy = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_draw_text_fancy");
    if (cidx >= 0) g_pt19.codeDrawTextFancy = ctx->codeIndexByName[cidx].value;
  }
  g_pt19.varFontExtra = VM_getOrAllocateVarID(ctx, "fontextra");
  g_pt19.varGrounded = VM_getOrAllocateVarID(ctx, "grounded");
  g_pt19.varVsp = VM_getOrAllocateVarID(ctx, "vsp");
  g_pt19.varHsp = VM_getOrAllocateVarID(ctx, "hsp");
  g_pt19.varGrav = VM_getOrAllocateVarID(ctx, "grav");
  g_pt19.varKilled = VM_getOrAllocateVarID(ctx, "killed");
  g_pt19.varHp = VM_getOrAllocateVarID(ctx, "hp");
  g_pt19.varThrown = VM_getOrAllocateVarID(ctx, "thrown");
  g_pt19.varParried = VM_getOrAllocateVarID(ctx, "parried");
  g_pt19.varPummelled = VM_getOrAllocateVarID(ctx, "pummelled");
  g_pt19.varPreviousValue = VM_getOrAllocateVarID(ctx, "__previous_value");
  g_pt19.varPreviousRawAnalogue = VM_getOrAllocateVarID(ctx, "__previous_raw_analogue");
  g_pt19.varDoublePress = VM_getOrAllocateVarID(ctx, "__double_press");
  g_pt19.varDoubleRelease = VM_getOrAllocateVarID(ctx, "__double_release");
  g_pt19.varLongPress = VM_getOrAllocateVarID(ctx, "__long_press");
  g_pt19.varLongRelease = VM_getOrAllocateVarID(ctx, "__long_release");
  g_pt19.varQuickPress = VM_getOrAllocateVarID(ctx, "__quick_press");
  g_pt19.varTogglePrevValue = VM_getOrAllocateVarID(ctx, "__toggle_prev_value");
  g_pt19.varToggleValue = VM_getOrAllocateVarID(ctx, "__toggle_value");
  g_pt19.objPlayer = pt19_findObjectByName(dw, "obj_player", 289);
  g_pt19.objLamp = pt19_findObjectByName(dw, "obj_lamp", 190);
  g_pt19.varThinFont = VM_getOrAllocateVarID(ctx, "thinfont");
  g_pt19.varSurf = VM_getOrAllocateVarID(ctx, "surf");
  g_pt19.varW = VM_getOrAllocateVarID(ctx, "w");
  g_pt19.varH = VM_getOrAllocateVarID(ctx, "h");
  g_pt19.varTarget = VM_getOrAllocateVarID(ctx, "target");
  g_pt19.varRadius = VM_getOrAllocateVarID(ctx, "radius");
  g_pt19.varRadiusGrow = VM_getOrAllocateVarID(ctx, "radiusgrow");
  g_pt19.varCircleRadius = VM_getOrAllocateVarID(ctx, "circleradius");
  g_pt19.varCircleRadiusPhase = VM_getOrAllocateVarID(ctx, "cirlceradiusphase");
  g_pt19.objJunk = pt19_findObjectByName(dw, "obj_junk", 182);
  g_pt19.objMortProjectile = pt19_findObjectByName(dw, "obj_mortprojectile", -1);
  g_pt19.sprCheeseBlock = pt19_findSpriteByName(dw, "spr_cheeseblock", 293);
  g_pt19.sprCheeseBlockFalling = pt19_findSpriteByName(dw, "spr_cheeseblock_falling", 294);
  g_pt19.sprCheeseBlockReform = pt19_findSpriteByName(dw, "spr_cheeseblock_reform", 295);
  g_pt19.sprMoldyCheese = pt19_findSpriteByName(dw, "spr_moldycheese", 547);
  g_pt19.sprMoldyCheeseFalling = pt19_findSpriteByName(dw, "spr_moldycheese_falling", 355);
  g_pt19.sprMoldyCheeseReform = pt19_findSpriteByName(dw, "spr_moldycheese_reform", 656);
  g_pt19.sprMaskNull = pt19_findSpriteByName(dw, "spr_masknull", 628);
  g_pt19.sprRailH2 = pt19_findSpriteByName(dw, "spr_railh2", 1265);
  g_pt19.spr1x1 = pt19_findSpriteByName(dw, "spr_1x1", 178);
  g_pt19.sprSausageCollect = pt19_findSpriteByName(dw, "spr_sausagecollect", 1306);
  g_pt19.varPanic = VM_getOrAllocateVarID(ctx, "panic");
  g_pt19.varSolidVisible = VM_getOrAllocateVarID(ctx, "solidvisible");
  g_pt19.objLightSource = pt19_findObjectByName(dw, "obj_lightsource", -1);
  g_pt19.varDistance = VM_getOrAllocateVarID(ctx, "distance");
  g_pt19.varDarkObjArr = VM_getOrAllocateVarID(ctx, "darkobjarr");
  g_pt19.varDarkAlpha = VM_getOrAllocateVarID(ctx, "darkalpha");
  g_pt19.codeDrawTextTransformedHook = -1;
  g_pt19.codeVerbStateTick = -1;
  g_pt19.codeGamepadMappingTick = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t cidx = shgeti(ctx->codeIndexByName,
                            (char *)"gml_Script___draw_text_transformed_hook");
    if (cidx >= 0)
      g_pt19.codeDrawTextTransformedHook = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(
        ctx->codeIndexByName,
        (char *)"gml_Script_anon@2463@__input_class_verb_state___input_class_verb_state");
    if (cidx >= 0)
      g_pt19.codeVerbStateTick = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(
        ctx->codeIndexByName,
        (char *)"gml_Script_anon@1434@__input_class_gamepad_mapping___input_class_gamepad_mapping");
    if (cidx >= 0)
      g_pt19.codeGamepadMappingTick = ctx->codeIndexByName[cidx].value;
  }
  g_pt19.varDiscStr = VM_getOrAllocateVarID(ctx, "discstr");
  g_pt19.varDiscAnim = VM_getOrAllocateVarID(ctx, "discanim");
  g_pt19.varDiscSpin = VM_getOrAllocateVarID(ctx, "discspin");
  g_pt19.varDiscSquash = VM_getOrAllocateVarID(ctx, "discsquash");
  g_pt19.varGlobal = VM_getOrAllocateVarID(ctx, "__global");
  g_pt19.varFrame = VM_getOrAllocateVarID(ctx, "__frame");
  g_pt19.varCurrentTime = VM_getOrAllocateVarID(ctx, "__current_time");
  g_pt19.varToggleMomentaryState = VM_getOrAllocateVarID(ctx, "__toggle_momentary_state");
  g_pt19.varCooldownState = VM_getOrAllocateVarID(ctx, "__cooldown_state");
  g_pt19.varPlayer = VM_getOrAllocateVarID(ctx, "__player");
  g_pt19.varLastInputTime = VM_getOrAllocateVarID(ctx, "__last_input_time");
  g_pt19.varMaxValue = VM_getOrAllocateVarID(ctx, "__max_value");
  g_pt19.varPreviousHeld = VM_getOrAllocateVarID(ctx, "__previous_held");
  g_pt19.varConsumed = VM_getOrAllocateVarID(ctx, "__consumed");
  g_pt19.varDoublePressTime = VM_getOrAllocateVarID(ctx, "__double_press_time");
  g_pt19.varDoubleHeld = VM_getOrAllocateVarID(ctx, "__double_held");
  g_pt19.varDoubleHeldTime = VM_getOrAllocateVarID(ctx, "__double_held_time");
  g_pt19.varDoubleReleaseTime = VM_getOrAllocateVarID(ctx, "__double_release_time");
  g_pt19.varLongPressTime = VM_getOrAllocateVarID(ctx, "__long_press_time");
  g_pt19.varLongHeld = VM_getOrAllocateVarID(ctx, "__long_held");
  g_pt19.varLongHeldTime = VM_getOrAllocateVarID(ctx, "__long_held_time");
  g_pt19.varLongReleaseTime = VM_getOrAllocateVarID(ctx, "__long_release_time");
  g_pt19.varQuickPressTime = VM_getOrAllocateVarID(ctx, "__quick_press_time");
  g_pt19.varGroupInactive = VM_getOrAllocateVarID(ctx, "__group_inactive");
  g_pt19.varRawHistoryArray = VM_getOrAllocateVarID(ctx, "__raw_history_array");
  g_pt19.varHeldPrevious = VM_getOrAllocateVarID(ctx, "__held_previous");
  g_pt19.varValuePrevious = VM_getOrAllocateVarID(ctx, "__value_previous");
  g_pt19.varValueDelta = VM_getOrAllocateVarID(ctx, "__value_delta");
  g_pt19.varRawPositive = VM_getOrAllocateVarID(ctx, "__raw_positive");
  g_pt19.varRawNegative = VM_getOrAllocateVarID(ctx, "__raw_negative");
  g_pt19.varHatMask = VM_getOrAllocateVarID(ctx, "__hat_mask");
  g_pt19.varHatMaskPositive = VM_getOrAllocateVarID(ctx, "__hat_mask_positive");
  g_pt19.varHatMaskNegative = VM_getOrAllocateVarID(ctx, "__hat_mask_negative");
  g_pt19.varPosClampNeg = VM_getOrAllocateVarID(ctx, "__positive_clamp_negative");
  g_pt19.varPosClampPos = VM_getOrAllocateVarID(ctx, "__positive_clamp_positive");
  g_pt19.varNegClampNeg = VM_getOrAllocateVarID(ctx, "__negative_clamp_negative");
  g_pt19.varNegClampPos = VM_getOrAllocateVarID(ctx, "__negative_clamp_positive");
  g_pt19.varLimitedRange = VM_getOrAllocateVarID(ctx, "__limited_range");
  g_pt19.varExtendedRange = VM_getOrAllocateVarID(ctx, "__extended_range");
  g_pt19.varReverse = VM_getOrAllocateVarID(ctx, "__reverse");
  g_pt19.varClampNegative = VM_getOrAllocateVarID(ctx, "__clamp_negative");
  g_pt19.varClampPositive = VM_getOrAllocateVarID(ctx, "__clamp_positive");
  g_pt19.varInvert = VM_getOrAllocateVarID(ctx, "__invert");
  g_pt19.varScale = VM_getOrAllocateVarID(ctx, "__scale");
  g_pt19.codePushNotif = -1;
  g_pt19.codeSageGateDraw0 = -1;
  g_pt19.codeRatBlockStep0 = -1;
  g_pt19.codeDrawInput = -1;
  g_pt19.codeInputProfileGet = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_push_notif");
    if (cidx >= 0) g_pt19.codePushNotif = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Object_obj_sagegate_Draw_0");
    if (cidx >= 0) g_pt19.codeSageGateDraw0 = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Object_obj_ratblock_Step_0");
    if (cidx >= 0) g_pt19.codeRatBlockStep0 = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_draw_input");
    if (cidx >= 0) g_pt19.codeDrawInput = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_input_profile_get");
    if (cidx >= 0) g_pt19.codeInputProfileGet = ctx->codeIndexByName[cidx].value;
  }
  g_pt19.varInputs = VM_getOrAllocateVarID(ctx, "inputs");
  g_pt19.varFalling = VM_getOrAllocateVarID(ctx, "falling");
  g_pt19.varReset = VM_getOrAllocateVarID(ctx, "reset");
  g_pt19.varSaveRoom = VM_getOrAllocateVarID(ctx, "saveroom");
  g_pt19.varUnlockedAnim = VM_getOrAllocateVarID(ctx, "unlockedanim");
  g_pt19.varUnlocked = VM_getOrAllocateVarID(ctx, "unlocked");
  g_pt19.varCurrSpr = VM_getOrAllocateVarID(ctx, "currspr");
  g_pt19.varGateSpd = VM_getOrAllocateVarID(ctx, "gatespd");
  g_pt19.varShouldSniff = VM_getOrAllocateVarID(ctx, "shouldsniff");
  g_pt19.varBumpSpr = VM_getOrAllocateVarID(ctx, "bumpspr");
  g_pt19.objMetalBlock = pt19_findObjectByName(dw, "obj_metalblock", 204);
  g_pt19.objDestructibles = pt19_findObjectByName(dw, "obj_destructibles", 88);
  g_pt19.objTargetBlock = pt19_findObjectByName(dw, "obj_targetblock", 370);
  g_pt19.codeStartGateDraw0 = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Object_obj_startgate_Draw_0");
    if (cidx >= 0) g_pt19.codeStartGateDraw0 = ctx->codeIndexByName[cidx].value;
  }
  g_pt19.varMagnetized = VM_getOrAllocateVarID(ctx, "magnetized");
  g_pt19.varMagnetSpeed = VM_getOrAllocateVarID(ctx, "magnetspeed");
  g_pt19.varCollectSound = VM_getOrAllocateVarID(ctx, "collectsound");
  g_pt19.varSecretSpeed = VM_getOrAllocateVarID(ctx, "secretspeed");
  g_pt19.codeOptionsMenuCreate0 = -1;
  g_pt19.codeOptionSelectionCtor = -1;
  g_pt19.codeApplyVideoGlobals = -1;
  g_pt19.codeConfigGetOption = -1;
  g_pt19.codeConfigSetOption = -1;
  g_pt19.codeStringGet = -1;
  if (ctx->codeIndexByName != nullptr) {
    ptrdiff_t cidx;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Object_obj_optionsmenu_Create_0");
    if (cidx >= 0) g_pt19.codeOptionsMenuCreate0 = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_Selection@gml_Object_obj_optionsmenu_Create_0");
    if (cidx >= 0) g_pt19.codeOptionSelectionCtor = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_apply_videoglobals");
    if (cidx >= 0) g_pt19.codeApplyVideoGlobals = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_config_get_option");
    if (cidx >= 0) g_pt19.codeConfigGetOption = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_config_set_option");
    if (cidx >= 0) g_pt19.codeConfigSetOption = ctx->codeIndexByName[cidx].value;
    cidx = shgeti(ctx->codeIndexByName, (char *)"gml_Script_string_get");
    if (cidx >= 0) g_pt19.codeStringGet = ctx->codeIndexByName[cidx].value;
  }
  g_pt19.varOptionStack = VM_getOrAllocateVarID(ctx, "optionstack");
  g_pt19.varOptions = VM_getOrAllocateVarID(ctx, "options");
  g_pt19.varSelections = VM_getOrAllocateVarID(ctx, "selections");
  g_pt19.varVariable = VM_getOrAllocateVarID(ctx, "variable");
  g_pt19.varSection = VM_getOrAllocateVarID(ctx, "section");
  g_pt19.varName = VM_getOrAllocateVarID(ctx, "name");
  g_pt19.varOptValue = VM_getOrAllocateVarID(ctx, "value");
  g_pt19.varChosenSel = VM_getOrAllocateVarID(ctx, "chosensel");
  g_pt19.varParent = VM_getOrAllocateVarID(ctx, "parent");
  g_pt19.varYSpacing = VM_getOrAllocateVarID(ctx, "yspacing");
  g_pt19.varMaxHeight = VM_getOrAllocateVarID(ctx, "maxheight");
  g_pt19.varScreenSizes = VM_getOrAllocateVarID(ctx, "screensizes");
  g_pt19.varResMode = VM_getOrAllocateVarID(ctx, "resmode");
  g_pt19.varResNumb = VM_getOrAllocateVarID(ctx, "resnumb");
  g_pt19.varVitaRes = VM_getOrAllocateVarID(ctx, "vita_res");
  g_pt19.varCurrentRes = VM_getOrAllocateVarID(ctx, "currentres");
  g_pt19.varCurrentInternalRes = VM_getOrAllocateVarID(ctx, "currentinternalres");
  g_pt19.varVsync = VM_getOrAllocateVarID(ctx, "vsync");
  g_pt19.varFpsLimit = VM_getOrAllocateVarID(ctx, "fpslimit");
  g_pt19.varLanguage = VM_getOrAllocateVarID(ctx, "language");
  g_pt19.varFullscreen = VM_getOrAllocateVarID(ctx, "fullscreen");
  g_pt19.varUpdateMethod = VM_getOrAllocateVarID(ctx, "update");
  for (int i = 0; i < 64; ++i)
    g_pt19.gmConstVarIds[i] = -1;
}

static RValue builtin_pt19_object_is_parent_or_ancestor(VMContext *ctx,
                                                        RValue *args,
                                                        int32_t argCount) {
  if (ctx == nullptr || ctx->dataWin == nullptr || argCount < 1) {
    return RValue_makeBool(false);
  }
  int32_t parentObj = RValue_toInt32(args[0]);
  int32_t childObj = -1;
  if (argCount >= 2 && args[1].type != RVALUE_UNDEFINED) {
    childObj = RValue_toInt32(args[1]);
  } else if (ctx->currentInstance != nullptr) {
    childObj = ctx->currentInstance->objectIndex;
  }
  bool match = (childObj == parentObj) ||
               VM_isObjectOrDescendant(ctx->dataWin, childObj, parentObj);
  return RValue_makeBool(match);
}

// --- Native C YYFMOD ext_buffer_pack / ext_pack_args ---

static inline GmlBuffer *pt19_bufGet(Runner *runner, int32_t id) {
  if (runner == nullptr || id < 0 || id >= (int32_t)arrlen(runner->gmlBufferPool))
    return nullptr;
  GmlBuffer *buf = &runner->gmlBufferPool[id];
  return buf->isValid ? buf : nullptr;
}

static inline void pt19_bufEnsure(GmlBuffer *buf, int32_t newSize) {
  if (buf->type != GML_BUFFER_GROW || newSize <= buf->size)
    return;
  int32_t newAlloc = buf->size > 0 ? buf->size * 2 : 64;
  if (newAlloc < newSize)
    newAlloc = newSize;
  buf->data = (uint8_t *)safeRealloc(buf->data, (size_t)newAlloc);
  memset(buf->data + buf->size, 0, (size_t)(newAlloc - buf->size));
  buf->size = newAlloc;
}

static inline void pt19_bufWriteU8(GmlBuffer *buf, uint8_t v) {
  pt19_bufEnsure(buf, buf->position + 1);
  if (buf->position < buf->size)
    buf->data[buf->position] = v;
  buf->position += 1;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteU16(GmlBuffer *buf, uint16_t v) {
  pt19_bufEnsure(buf, buf->position + 2);
  if (buf->position + 2 <= buf->size)
    BinaryUtils_writeUint16(buf->data + buf->position, v);
  buf->position += 2;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteU32(GmlBuffer *buf, uint32_t v) {
  pt19_bufEnsure(buf, buf->position + 4);
  if (buf->position + 4 <= buf->size)
    BinaryUtils_writeUint32(buf->data + buf->position, v);
  buf->position += 4;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteF32(GmlBuffer *buf, float v) {
  pt19_bufEnsure(buf, buf->position + 4);
  if (buf->position + 4 <= buf->size)
    BinaryUtils_writeFloat32(buf->data + buf->position, v);
  buf->position += 4;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteF64(GmlBuffer *buf, double v) {
  pt19_bufEnsure(buf, buf->position + 8);
  if (buf->position + 8 <= buf->size)
    BinaryUtils_writeFloat64(buf->data + buf->position, v);
  buf->position += 8;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteU64(GmlBuffer *buf, uint64_t v) {
  pt19_bufEnsure(buf, buf->position + 8);
  if (buf->position + 8 <= buf->size)
    BinaryUtils_writeUint64(buf->data + buf->position, v);
  buf->position += 8;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static inline void pt19_bufWriteCStr(GmlBuffer *buf, const char *str) {
  if (str == nullptr)
    str = "";
  int32_t writeLen = (int32_t)strlen(str) + 1;
  pt19_bufEnsure(buf, buf->position + writeLen);
  if (buf->position + writeLen <= buf->size)
    memcpy(buf->data + buf->position, str, (size_t)writeLen);
  buf->position += writeLen;
  if (buf->position > buf->usedSize)
    buf->usedSize = buf->position;
}

static void pt19_bufWriteTyped(GmlBuffer *buf, int32_t dataType, RValue val) {
  switch (dataType) {
  case GML_BUFTYPE_U8:
  case GML_BUFTYPE_BOOL:
    pt19_bufWriteU8(buf, (uint8_t)RValue_toInt32(val));
    break;
  case GML_BUFTYPE_S8:
    pt19_bufWriteU8(buf, (uint8_t)(int8_t)RValue_toInt32(val));
    break;
  case GML_BUFTYPE_U16:
    pt19_bufWriteU16(buf, (uint16_t)RValue_toInt32(val));
    break;
  case GML_BUFTYPE_S16:
    pt19_bufWriteU16(buf, (uint16_t)(int16_t)RValue_toInt32(val));
    break;
  case GML_BUFTYPE_U32:
  case GML_BUFTYPE_S32:
    pt19_bufWriteU32(buf, (uint32_t)RValue_toInt32(val));
    break;
  case GML_BUFTYPE_F32:
    pt19_bufWriteF32(buf, (float)RValue_toReal(val));
    break;
  case GML_BUFTYPE_F64:
    pt19_bufWriteF64(buf, (double)RValue_toReal(val));
    break;
  case GML_BUFTYPE_U64:
    pt19_bufWriteU64(buf, (uint64_t)RValue_toInt64(val));
    break;
  case GML_BUFTYPE_STRING: {
    if (val.type == RVALUE_STRING) {
      pt19_bufWriteCStr(buf, val.string);
    } else {
      char *s = RValue_toString(val);
      pt19_bufWriteCStr(buf, s);
      free(s);
    }
    break;
  }
  case GML_BUFTYPE_TEXT: {
    const char *s = (val.type == RVALUE_STRING) ? val.string : nullptr;
    char *owned = (s == nullptr) ? RValue_toString(val) : nullptr;
    const char *src = (s != nullptr) ? s : owned;
    int32_t len = (int32_t)strlen(src);
    pt19_bufEnsure(buf, buf->position + len);
    if (buf->position + len <= buf->size)
      memcpy(buf->data + buf->position, src, (size_t)len);
    buf->position += len;
    if (buf->position > buf->usedSize)
      buf->usedSize = buf->position;
    free(owned);
    break;
  }
  default:
    break;
  }
}

static inline int32_t pt19_arrayLen(const GMLArray *arr) {
  if (arr == nullptr)
    return 0;
  if (arr->type == GML_MODERN_ARRAY)
    return arr->modern.length;
  return (arr->legacy.rowCount > 0) ? arr->legacy.rows[0].length : 0;
}

static inline RValue pt19_arrayGet(const GMLArray *arr, int32_t idx) {
  if (arr == nullptr || idx < 0)
    return RValue_makeUndefined();
  if (arr->type == GML_MODERN_ARRAY) {
    return (idx < arr->modern.length) ? arr->modern.data[idx]
                                      : RValue_makeUndefined();
  }
  if (arr->legacy.rowCount > 0 && idx < arr->legacy.rows[0].length) {
    return arr->legacy.rows[0].data[idx];
  }
  return RValue_makeUndefined();
}

static void pt19_extBufferPackValue(VMContext *ctx, GmlBuffer *buf, RValue val,
                                    bool hasType, int32_t typeVal) {
  if (val.type == RVALUE_ARRAY && val.array != nullptr) {
    int32_t len = pt19_arrayLen(val.array);
    pt19_bufWriteU8(buf, 254);
    pt19_bufWriteU16(buf, (uint16_t)len);
    for (int32_t i = 0; i < len; ++i) {
      pt19_extBufferPackValue(ctx, buf, pt19_arrayGet(val.array, i), hasType,
                              typeVal);
    }
    return;
  }
  if (val.type == RVALUE_STRUCT && val.structInst != nullptr) {
    Instance *st = val.structInst;
    uint16_t count = 0;
    for (uint32_t i = 0; i < st->selfVars.capacity; ++i) {
      if (st->selfVars.entries[i].key != INT_RVALUE_HASHMAP_EMPTY_KEY)
        count++;
    }
    pt19_bufWriteU8(buf, 255);
    pt19_bufWriteU16(buf, count);
    for (uint32_t i = 0; i < st->selfVars.capacity; ++i) {
      IntRValueEntry e = st->selfVars.entries[i];
      if (e.key == INT_RVALUE_HASHMAP_EMPTY_KEY)
        continue;
      char *name = VM_getVariableNameByVarId(ctx, e.key);
      pt19_bufWriteCStr(buf, name != nullptr ? name : "");
      pt19_extBufferPackValue(ctx, buf, e.value, hasType, typeVal);
    }
    return;
  }
  if (hasType) {
    pt19_bufWriteU8(buf, (uint8_t)typeVal);
    if (typeVal == 253) {
      if (val.type == RVALUE_UNDEFINED) {
        pt19_bufWriteU32(buf, 0);
        pt19_bufWriteU64(buf, 0);
      } else {
        GmlBuffer *src = pt19_bufGet(ctx->runner, RValue_toInt32(val));
        pt19_bufWriteU32(buf, src != nullptr ? (uint32_t)src->size : 0U);
        pt19_bufWriteU64(
            buf, (src != nullptr && src->data != nullptr)
                     ? (uint64_t)(uintptr_t)src->data
                     : 0ULL);
      }
    } else if (typeVal == 252) {
      uint64_t addr =
          (val.type == RVALUE_UNDEFINED) ? 0ULL : (uint64_t)RValue_toInt64(val);
      pt19_bufWriteU64(buf, addr);
    } else {
      pt19_bufWriteTyped(buf, typeVal, val);
    }
    return;
  }
  // Auto-typed path matching GML order: is_ptr -> is_string -> is_bool ->
  // is_int32 -> is_int64 -> is_real. Note: in Butterscotch is_ptr() checks
  // RVALUE_INT64, so RVALUE_INT64 matches tag 252 first!
  switch (val.type) {
  case RVALUE_INT64:
    pt19_bufWriteU8(buf, 252);
    pt19_bufWriteU64(buf, (uint64_t)val.int64);
    break;
  case RVALUE_STRING:
    pt19_bufWriteU8(buf, GML_BUFTYPE_STRING);
    pt19_bufWriteCStr(buf, val.string);
    break;
  case RVALUE_BOOL:
    pt19_bufWriteU8(buf, GML_BUFTYPE_BOOL);
    pt19_bufWriteU8(buf, RValue_toBool(val) ? 1 : 0);
    break;
  case RVALUE_INT32:
    pt19_bufWriteU8(buf, GML_BUFTYPE_S32);
    pt19_bufWriteU32(buf, (uint32_t)val.int32);
    break;
  case RVALUE_REAL:
    pt19_bufWriteU8(buf, GML_BUFTYPE_F64);
    pt19_bufWriteF64(buf, (double)val.real);
    break;
  default:
    break;
  }
}

static RValue builtin_pt19_ext_buffer_pack(VMContext *ctx, RValue *args,
                                           int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 2)
    return RValue_makeUndefined();
  GmlBuffer *buf = pt19_bufGet(ctx->runner, RValue_toInt32(args[0]));
  if (buf == nullptr)
    return RValue_makeUndefined();
  bool hasType = (argCount >= 3 && args[2].type != RVALUE_UNDEFINED);
  int32_t typeVal = hasType ? RValue_toInt32(args[2]) : 0;
  pt19_extBufferPackValue(ctx, buf, args[1], hasType, typeVal);
  return RValue_makeUndefined();
}

static RValue builtin_pt19_ext_pack_args(VMContext *ctx, RValue *args,
                                         int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || argCount < 1 ||
      args[0].type != RVALUE_ARRAY || args[0].array == nullptr) {
    return RValue_makeInt64(0);
  }
  Runner *runner = ctx->runner;
  GmlBuffer *buf = nullptr;
  if (g_pt19.extArgsRunner == runner && g_pt19.extArgsBufId >= 0) {
    buf = pt19_bufGet(runner, g_pt19.extArgsBufId);
  }
  if (buf == nullptr) {
    GmlBuffer nb = {0};
    nb.size = 256;
    nb.data = (uint8_t *)safeCalloc((size_t)nb.size, 1);
    nb.position = 0;
    nb.usedSize = 0;
    nb.alignment = 1;
    nb.type = GML_BUFFER_GROW;
    nb.isValid = true;
    int32_t id = (int32_t)arrlen(runner->gmlBufferPool);
    arrput(runner->gmlBufferPool, nb);
    g_pt19.extArgsRunner = runner;
    g_pt19.extArgsBufId = id;
    buf = &runner->gmlBufferPool[id];
  }
  buf->position = 0;
  GMLArray *arr = args[0].array;
  int32_t len = pt19_arrayLen(arr);
  pt19_bufWriteU16(buf, (uint16_t)len);
  for (int32_t i = 0; i < len; ++i) {
    RValue entry = pt19_arrayGet(arr, i);
    if (entry.type == RVALUE_ARRAY && entry.array != nullptr) {
      int32_t elen = pt19_arrayLen(entry.array);
      if (elen >= 1) {
        RValue v = pt19_arrayGet(entry.array, 0);
        RValue t = (elen >= 2) ? pt19_arrayGet(entry.array, 1)
                               : RValue_makeUndefined();
        bool hasType = (t.type != RVALUE_UNDEFINED);
        int32_t typeVal = hasType ? RValue_toInt32(t) : 0;
        pt19_extBufferPackValue(ctx, buf, v, hasType, typeVal);
      }
    }
  }
  return RValue_makeInt64((int64_t)(uintptr_t)buf->data);
}

// --- Native C scr_solid_player & check_slope_player ---

static inline void pt19_syncSpatialGridIfNeeded(Runner *runner,
                                                Instance *caller) {
  if (runner->spatialGrid != nullptr &&
      arrlen(runner->spatialGrid->dirtyInstances) > 0) {
    bool onlyCallerDirty = true;
    int32_t dirtyLen = (int32_t)arrlen(runner->spatialGrid->dirtyInstances);
    for (int32_t i = 0; i < dirtyLen; ++i) {
      if ((uint32_t)runner->spatialGrid->dirtyInstances[i] !=
          caller->instanceId) {
        onlyCallerDirty = false;
        break;
      }
    }
    if (!onlyCallerDirty) {
      SpatialGrid_syncGrid(runner, runner->spatialGrid);
    }
  }
}

static inline bool pt19_slopeFormula(Runner *runner, InstanceBBox callerBBox,
                                     Instance *slope, InstanceBBox slopeBBox) {
  bool compat = runner->collisionCompatibilityMode;
  GMLReal cLeft = callerBBox.left;
  GMLReal cRight = compat ? (callerBBox.right - 1.0) : callerBBox.right;
  GMLReal cBottom = compat ? (callerBBox.bottom - 1.0) : callerBBox.bottom;

  GMLReal sLeft = slopeBBox.left;
  GMLReal sRight = compat ? (slopeBBox.right - 1.0) : slopeBBox.right;
  GMLReal sTop = slopeBBox.top;
  GMLReal sBottom = compat ? (slopeBBox.bottom - 1.0) : slopeBBox.bottom;

  GMLReal denom = sRight - sLeft;
  if (denom == 0.0)
    return false;

  GMLReal objectSide, slopeStart, sgn;
  if (slope->imageXscale > 0.0f) {
    objectSide = cRight;
    slopeStart = sBottom;
    sgn = 1.0;
  } else {
    objectSide = cLeft;
    slopeStart = sTop;
    sgn = (slope->imageXscale < 0.0f) ? -1.0 : 0.0;
  }

  GMLReal m = sgn * (sBottom - sTop) / denom;
  GMLReal slopeY = slopeStart - GMLReal_bankersRound(m * (objectSide - sLeft));
  return cBottom >= slopeY;
}

static inline bool pt19_checkOneWayAt(Runner *runner, Instance *caller,
                                      Instance *plat, InstanceBBox platBBox,
                                      float testX, float oldY, float testY) {
  caller->x = testX;
  caller->y = oldY;
  InstanceBBox oldBBox = Collision_computeBBox(runner, caller);
  bool overlappedOld =
      oldBBox.valid && Collision_instancesOverlapPrecise(runner, caller, plat,
                                                         oldBBox, platBBox);
  caller->y = testY;
  return !overlappedOld;
}

static bool pt19_scr_solid_at(Runner *runner, Instance *caller, float testX,
                              float testY) {
  float oldX = caller->x;
  float oldY = caller->y;
  bool movingDown = (testY > oldY);

  caller->x = testX;
  caller->y = testY;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid) {
    caller->x = oldX;
    caller->y = oldY;
    return false;
  }

  DataWin *dw = runner->dataWin;
  SpatialGridQuery query = SpatialGrid_prepareQuery(
      runner, callerBBox.left, callerBBox.top, callerBBox.right,
      callerBBox.bottom, INSTANCE_ALL);

  bool collided = false;
  for (int32_t gx = query.range.minGridX;
       gx <= query.range.maxGridX && !collided; ++gx) {
    for (int32_t gy = query.range.minGridY;
         gy <= query.range.maxGridY && !collided; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;

        int32_t obj = other->objectIndex;
        int kind = 0; // 1=solid, 2=slope/ramp, 3=platform
        if (obj == g_pt19.objSolid ||
            VM_isObjectOrDescendant(dw, obj, g_pt19.objSolid)) {
          kind = 1;
        } else if (obj == g_pt19.objSlope || obj == g_pt19.objRamp ||
                   VM_isObjectOrDescendant(dw, obj, g_pt19.objSlope)) {
          kind = 2;
        } else if (movingDown &&
                   (obj == g_pt19.objPlatform ||
                    VM_isObjectOrDescendant(dw, obj, g_pt19.objPlatform))) {
          kind = 3;
        } else {
          continue;
        }

        InstanceBBox otherBBox = Collision_computeBBox(runner, other);
        if (!otherBBox.valid)
          continue;
        if (!Collision_instancesOverlapPrecise(runner, caller, other,
                                               callerBBox, otherBBox))
          continue;

        if (kind == 1) {
          collided = true;
          break;
        } else if (kind == 2) {
          if (obj == g_pt19.objSlope || obj == g_pt19.objRamp) {
            if (pt19_slopeFormula(runner, callerBBox, other, otherBBox)) {
              collided = true;
              break;
            }
          } else {
            collided = true;
            break;
          }
        } else if (kind == 3) {
          if (obj == g_pt19.objPlatform) {
            if (pt19_checkOneWayAt(runner, caller, other, otherBBox, testX,
                                   oldY, testY)) {
              collided = true;
              break;
            }
          } else {
            collided = true;
            break;
          }
        }
      }
    }
  }

  caller->x = oldX;
  caller->y = oldY;
  return collided;
}

static RValue builtin_pt19_scr_solid(VMContext *ctx, RValue *args,
                                     int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 2) {
    return RValue_makeInt32(0);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  if (runner->spatialGrid == nullptr)
    return RValue_makeInt32(0);

  pt19_syncSpatialGridIfNeeded(runner, caller);
  float testX = (float)RValue_toReal(args[0]);
  float testY = (float)RValue_toReal(args[1]);
  return RValue_makeInt32(pt19_scr_solid_at(runner, caller, testX, testY) ? 1 : 0);
}

static RValue builtin_pt19_scr_collide(VMContext *ctx, RValue *args,
                                       int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || ctx->runner->spatialGrid == nullptr) {
    return (g_pt19.codeScrCollide >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeScrCollide, args, argCount)
               : RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  pt19_syncSpatialGridIfNeeded(runner, caller);

  float origX = caller->x;
  float origY = caller->y;
  bool grounded = false;
  double vsp = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varVsp));
  double hsp = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varHsp));
  double grav = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varGrav));

  double vy = vsp;
  int32_t vSteps = (int32_t)ceil(fabs(vy));
  for (int32_t i = 0; i < vSteps; ++i) {
    double v = vy;
    if (v < -1.0) v = -1.0;
    else if (v > 1.0) v = 1.0;
    if (!pt19_scr_solid_at(runner, caller, caller->x, (float)(caller->y + v))) {
      caller->y = (float)(caller->y + v);
      vy -= v;
    } else {
      vsp = 0.0;
      break;
    }
  }

  double vx = hsp;
  int32_t hSteps = (int32_t)ceil(fabs(vx));
  for (int32_t i = 0; i < hSteps; ++i) {
    double v = vx;
    if (v < -1.0) v = -1.0;
    else if (v > 1.0) v = 1.0;
    bool cDefault =
        pt19_scr_solid_at(runner, caller, (float)(caller->x + v), caller->y);
    bool skipCollision = false;
    const double snapPrecision = 0.25;
    const double maxSnapUp = 2.75;
    const double maxSnapDown = 3.0;
    double snap = 0.0;
    float ogY = caller->y;
    if (cDefault) {
      while (pt19_scr_solid_at(runner, caller, (float)(caller->x + v), caller->y)) {
        skipCollision = true;
        caller->y = (float)(caller->y - snapPrecision);
        snap += snapPrecision;
        if (snap > maxSnapUp) {
          skipCollision = false;
          caller->y = ogY;
          break;
        }
      }
    } else {
      skipCollision = true;
      while (!pt19_scr_solid_at(runner, caller, (float)(caller->x + v),
                                (float)(caller->y + snapPrecision))) {
        caller->y = (float)(caller->y + snapPrecision);
        snap += snapPrecision;
        if (snap > maxSnapDown) {
          caller->y = ogY;
          break;
        }
      }
    }
    if (skipCollision) {
      caller->x = (float)(caller->x + v);
      vx -= v;
    } else {
      hsp = 0.0;
      break;
    }
  }

  if (vsp < 10.0) {
    vsp += grav;
  }
  grounded = grounded ||
             pt19_scr_solid_at(runner, caller, caller->x, caller->y + 1.0f);

  if (caller->x != origX || caller->y != origY) {
    SpatialGrid_markInstanceAsDirty(runner->spatialGrid, caller);
  }
  Instance_setSelfVar(caller, g_pt19.varGrounded, RValue_makeBool(grounded));
  Instance_setSelfVar(caller, g_pt19.varVsp, RValue_makeReal(vsp));
  Instance_setSelfVar(caller, g_pt19.varHsp, RValue_makeReal(hsp));
  return RValue_makeUndefined();
}

static inline bool pt19_isEffectTag(const char *s) {
  return s[0] == '{' &&
         (s[1] == 'S' || s[1] == 'V' || s[1] == 'W' || s[1] == '/') &&
         s[2] == '}';
}

static inline DsMapEntry *pt19_getGlobalInputsMap(VMContext *ctx) {
  if (ctx == nullptr || ctx->runner == nullptr || ctx->globalScopeInstance == nullptr)
    return nullptr;
  RValue mapVal = Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varInputs);
  int32_t mapId = RValue_toInt32(mapVal);
  if (mapId < 0 || mapId >= (int32_t)arrlen(ctx->runner->dsMapPool))
    return nullptr;
  return ctx->runner->dsMapPool[mapId];
}

static inline GMLArray *pt19_getFontExtraRow(VMContext *ctx, int32_t fontId) {
  if (ctx == nullptr || ctx->globalScopeInstance == nullptr)
    return nullptr;
  RValue feVal = Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varFontExtra);
  if (feVal.type != RVALUE_ARRAY || feVal.array == nullptr)
    return nullptr;
  RValue rowVal = pt19_arrayGet(feVal.array, fontId);
  return (rowVal.type == RVALUE_ARRAY) ? rowVal.array : nullptr;
}

static float pt19_measureFancyLineWidthExt(Font *font, const char *p,
                                           int32_t segLen,
                                           DsMapEntry *inputsMap,
                                           float iconAdvance) {
  if (font == nullptr || p == nullptr || segLen <= 0)
    return 0.0f;
  bool hasBrace = (memchr(p, '{', (size_t)segLen) != nullptr);
  bool hasBracket = (inputsMap != nullptr && memchr(p, '[', (size_t)segLen) != nullptr);
  if (!hasBrace && !hasBracket) {
    return TextUtils_measureLineWidth(font, p, segLen) * font->scaleX;
  }
  char buf[512];
  int32_t out = 0;
  float extraW = 0.0f;
  for (int32_t i = 0; i < segLen;) {
    if (hasBrace && i + 2 < segLen && pt19_isEffectTag(p + i)) {
      i += 3;
      continue;
    }
    if (hasBracket && i + 2 < segLen && p[i] == '[' && p[i + 2] == ']') {
      char tag[4] = {p[i], p[i + 1], p[i + 2], '\0'};
      if (shgeti(inputsMap, tag) >= 0) {
        extraW += iconAdvance;
        i += 3;
        continue;
      }
    }
    if (out < (int32_t)sizeof(buf) - 1)
      buf[out++] = p[i];
    i++;
  }
  buf[out] = '\0';
  return extraW + TextUtils_measureLineWidth(font, buf, out) * font->scaleX;
}

static float pt19_measureTextWidthExt(Font *font, const char *str,
                                      DsMapEntry *inputsMap,
                                      float iconAdvance) {
  if (font == nullptr || str == nullptr)
    return 0.0f;
  float maxW = 0.0f;
  const char *p = str;
  while (*p != '\0') {
    const char *nl = strchr(p, '\n');
    int32_t segLen = (nl != nullptr) ? (int32_t)(nl - p) : (int32_t)strlen(p);
    if (segLen > 0 && p[segLen - 1] == '\r')
      segLen--;
    float w = pt19_measureFancyLineWidthExt(font, p, segLen, inputsMap, iconAdvance);
    if (w > maxW)
      maxW = w;
    if (nl == nullptr)
      break;
    p = nl + 1;
  }
  return maxW;
}

static RValue builtin_pt19_string_width_fancy(VMContext *ctx, RValue *args,
                                              int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || argCount < 1) {
    return RValue_makeReal(0.0);
  }
  if (args[0].type == RVALUE_STRING && args[0].string != nullptr) {
    const char *str = args[0].string;
    if (strchr(str, '[') != nullptr && g_pt19.codeStringWidthFancy >= 0) {
      return VM_callCodeIndex(ctx, g_pt19.codeStringWidthFancy, args, argCount);
    }
    Renderer *r = ctx->runner->renderer;
    int32_t fi = r->drawFont;
    if (fi < 0 || (uint32_t)fi >= r->dataWin->font.count)
      return RValue_makeReal(0.0);
    Font *font = &r->dataWin->font.fonts[fi];
    return RValue_makeReal((GMLReal)pt19_measureTextWidthExt(font, str, nullptr, 0.0f));
  }
  return (g_pt19.codeStringWidthFancy >= 0)
             ? VM_callCodeIndex(ctx, g_pt19.codeStringWidthFancy, args, argCount)
             : RValue_makeReal(0.0);
}

static inline uint32_t pt19_utf8CharLen(unsigned char c) {
  if ((c & 0x80u) == 0) return 1;
  if ((c & 0xE0u) == 0xC0u) return 2;
  if ((c & 0xF0u) == 0xE0u) return 3;
  if ((c & 0xF8u) == 0xF0u) return 4;
  return 1;
}

typedef struct {
  float x;
  float y;
  RValue verb;
} Pt19PendingInputDraw;

static RValue builtin_pt19_draw_text_fancy(VMContext *ctx, RValue *args,
                                           int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || argCount < 3) {
    return RValue_makeUndefined();
  }
  if (args[2].type == RVALUE_STRING && args[2].string != nullptr) {
    const char *text = args[2].string;
    // Delegate strings with [input] prompt tags to the original GML implementation
    // so manual/options/disclaimer controller icons render with 100% fidelity.
    if (strchr(text, '[') != nullptr && g_pt19.codeDrawTextFancy >= 0) {
      return VM_callCodeIndex(ctx, g_pt19.codeDrawTextFancy, args, argCount);
    }
    Runner *runner = ctx->runner;
    Renderer *r = runner->renderer;
    int32_t fi = r->drawFont;
    if (fi < 0 || (uint32_t)fi >= r->dataWin->font.count)
      return RValue_makeUndefined();
    Font *font = &r->dataWin->font.fonts[fi];

    float baseX = (float)RValue_toReal(args[0]);
    float baseY = (float)RValue_toReal(args[1]);
    int32_t col = (argCount >= 4 && args[3].type != RVALUE_UNDEFINED)
                      ? RValue_toInt32(args[3])
                      : 0xFFFFFF;
    float alpha = (argCount >= 5 && args[4].type != RVALUE_UNDEFINED)
                      ? (float)RValue_toReal(args[4])
                      : 1.0f;

    int32_t prevHalign = r->drawHalign;
    int32_t prevValign = r->drawValign;

    GMLArray *feRow = pt19_getFontExtraRow(ctx, fi);
    float extraLineH = 0.0f;
    float iconAdvance = 0.0f;
    float iconOffX = 0.0f;
    float iconOffY = 0.0f;
    if (feRow != nullptr) {
      RValue lhVal = pt19_arrayGet(feRow, 7);
      if (lhVal.type != RVALUE_UNDEFINED) extraLineH = (float)RValue_toReal(lhVal);
      RValue advVal = pt19_arrayGet(feRow, 4);
      if (advVal.type != RVALUE_UNDEFINED) iconAdvance = (float)RValue_toReal(advVal);
      RValue oxVal = pt19_arrayGet(feRow, 5);
      if (oxVal.type != RVALUE_UNDEFINED) iconOffX = (float)RValue_toReal(oxVal);
      RValue oyVal = pt19_arrayGet(feRow, 6);
      if (oyVal.type != RVALUE_UNDEFINED) iconOffY = (float)RValue_toReal(oyVal);
    }
    float lineHeight = TextUtils_lineStride(font) * font->scaleY + extraLineH;

    int32_t lineCount = 1;
    for (const char *s = text; *s != '\0'; ++s) {
      if (*s == '\n')
        lineCount++;
    }
    float totalH = (float)lineCount * lineHeight;
    float drawY = baseY;
    if (prevValign == 1)
      drawY -= totalH * 0.5f;
    else if (prevValign == 2)
      drawY -= totalH;

    int32_t prevShader = r->currentShader;
    bool switchedSdf = false;
    if (font->hasSDFSpread && font->sdfSpread > 0 &&
        prevShader == g_pt19.shdPremultiply &&
        g_pt19.shdSdfPremultiply >= 0) {
      r->vtable->gpuSetShader(r, g_pt19.shdSdfPremultiply);
      switchedSdf = true;
    }

    r->drawHalign = 0;
    r->drawValign = 0;

    int32_t curTarget = Runner_surfaceGetTarget(runner);
    bool clipToSurface = (curTarget >= 0 && curTarget != runner->applicationSurfaceId);
    float surfClipW = clipToSurface ? r->vtable->getSurfaceWidth(r, curTarget) : 0.0f;

    bool hasEffectTags = (strchr(text, '{') != nullptr);
    bool hasBracketTags = (strchr(text, '[') != nullptr);
    DsMapEntry *inputsMap = hasBracketTags ? pt19_getGlobalInputsMap(ctx) : nullptr;
    Pt19PendingInputDraw pendingInputs[24];
    int32_t pendingInputCount = 0;

    if (!hasEffectTags && inputsMap == nullptr) {
      const char *p = text;
      if (lineCount == 1) {
        float lx = baseX;
        if (prevHalign != 0) {
          float lw = pt19_measureTextWidthExt(font, text, nullptr, 0.0f);
          lx -= (prevHalign == 1) ? (lw * 0.5f) : lw;
        }
        r->vtable->drawTextColor(r, text, roundf(lx), roundf(drawY), 1.0f, 1.0f,
                                 0.0f, col, col, col, col, alpha, -1.0f);
      } else {
        char lineBuf[512];
        while (true) {
          const char *nl = strchr(p, '\n');
          int32_t segLen = (nl != nullptr) ? (int32_t)(nl - p) : (int32_t)strlen(p);
          int32_t copyLen = segLen < (int32_t)sizeof(lineBuf) - 1
                                ? segLen
                                : (int32_t)sizeof(lineBuf) - 1;
          memcpy(lineBuf, p, (size_t)copyLen);
          lineBuf[copyLen] = '\0';
          float lx = baseX;
          if (prevHalign != 0) {
            float lw = TextUtils_measureLineWidth(font, lineBuf, copyLen) * font->scaleX;
            lx -= (prevHalign == 1) ? (lw * 0.5f) : lw;
          }
          r->vtable->drawTextColor(r, lineBuf, roundf(lx), roundf(drawY), 1.0f, 1.0f,
                                   0.0f, col, col, col, col, alpha, -1.0f);
          drawY += lineHeight;
          if (nl == nullptr)
            break;
          p = nl + 1;
        }
      }
    } else {
      double currentTimeMs = (double)(nowNanos() - runner->gameStartTime) / 1000000.0;
      double frameNum = floor(currentTimeMs / 16.666666666666668);
      bool shake = false;
      bool vertShake = false;
      bool wave = false;
      int32_t vertShakeDir = ((int32_t)floor(frameNum * 0.5)) & 1;

      const char *p = text;
      float curX = baseX;
      if (prevHalign != 0) {
        float maxW = pt19_measureTextWidthExt(font, text, inputsMap, iconAdvance);
        curX -= (prevHalign == 1) ? (maxW * 0.5f) : maxW;
      }

      while (*p != '\0') {
        if (*p == '\n') {
          drawY += lineHeight;
          p++;
          curX = baseX;
          if (prevHalign != 0) {
            const char *nextNl = strchr(p, '\n');
            int32_t nextLen = (nextNl != nullptr) ? (int32_t)(nextNl - p) : (int32_t)strlen(p);
            float lw = pt19_measureFancyLineWidthExt(font, p, nextLen, inputsMap, iconAdvance);
            curX -= (prevHalign == 1) ? (lw * 0.5f) : lw;
          }
          continue;
        }
        if (p[0] == '{' && p[1] != '\0' && p[2] == '}') {
          if (p[1] == 'S') { shake = true; p += 3; continue; }
          if (p[1] == 'V') { vertShake = true; p += 3; continue; }
          if (p[1] == 'W') { wave = true; p += 3; continue; }
          if (p[1] == '/') { shake = false; wave = false; p += 3; continue; }
        }

        // Batch plain unanimated runs when not at an input tag
        if (!shake && !vertShake && !wave) {
          if (inputsMap != nullptr && p[0] == '[' && p[1] != '\0' && p[2] == ']') {
            char tag[4] = {p[0], p[1], p[2], '\0'};
            ptrdiff_t mi = shgeti(inputsMap, tag);
            if (mi >= 0) {
              float ix = roundf(curX + iconOffX);
              float iy = roundf(drawY + iconOffY);
              if ((!clipToSurface || (ix >= -32.0f && ix <= surfClipW + 32.0f)) &&
                  pendingInputCount < 24) {
                pendingInputs[pendingInputCount].x = ix;
                pendingInputs[pendingInputCount].y = iy;
                pendingInputs[pendingInputCount].verb = inputsMap[mi].value;
                pendingInputCount++;
              }
              curX += iconAdvance;
              p += 3;
              continue;
            }
          }
          const char *runStart = p;
          while (*p != '\0' && *p != '\n') {
            if (p[0] == '{' && p[1] != '\0' && p[2] == '}' && pt19_isEffectTag(p))
              break;
            if (inputsMap != nullptr && p[0] == '[' && p[1] != '\0' && p[2] == ']') {
              char tag[4] = {p[0], p[1], p[2], '\0'};
              if (shgeti(inputsMap, tag) >= 0)
                break;
            }
            p++;
          }
          int32_t runLen = (int32_t)(p - runStart);
          if (runLen > 0) {
            float runW = TextUtils_measureLineWidth(font, runStart, runLen) * font->scaleX;
            if (!clipToSurface || (curX + runW >= -16.0f && curX <= surfClipW + 16.0f)) {
              char runBuf[512];
              int32_t pos = 0;
              float rx = curX;
              while (pos < runLen) {
                int32_t chunk = runLen - pos;
                if (chunk > (int32_t)sizeof(runBuf) - 1)
                  chunk = (int32_t)sizeof(runBuf) - 1;
                memcpy(runBuf, runStart + pos, (size_t)chunk);
                runBuf[chunk] = '\0';
                r->vtable->drawTextColor(r, runBuf, roundf(rx), roundf(drawY), 1.0f, 1.0f,
                                         0.0f, col, col, col, col, alpha, -1.0f);
                rx += TextUtils_measureLineWidth(font, runBuf, chunk) * font->scaleX;
                pos += chunk;
              }
            }
            curX += runW;
          }
          continue;
        }

        // Animated step ({S}, {V}, or {W})
        float xoff = 0.0f;
        float yoff = 0.0f;
        if (shake) {
          xoff = (float)((rand() % 3) - 1);
          yoff = (float)((rand() % 3) - 1);
        }
        vertShakeDir = !vertShakeDir;
        if (vertShake) {
          yoff = (float)vertShakeDir;
        }
        if (wave) {
          double t = ((currentTimeMs + (double)curX) * 0.001) * (2.0 * M_PI);
          yoff = sinf((float)t) * 2.0f;
        }

        // Check for [input] icon tag while animated
        if (inputsMap != nullptr && p[0] == '[' && p[1] != '\0' && p[2] == ']') {
          char tag[4] = {p[0], p[1], p[2], '\0'};
          ptrdiff_t mi = shgeti(inputsMap, tag);
          if (mi >= 0) {
            float ix = roundf(curX + iconOffX + xoff);
            float iy = roundf(drawY + iconOffY + yoff);
            if ((!clipToSurface || (ix >= -32.0f && ix <= surfClipW + 32.0f)) &&
                pendingInputCount < 24) {
              pendingInputs[pendingInputCount].x = ix;
              pendingInputs[pendingInputCount].y = iy;
              pendingInputs[pendingInputCount].verb = inputsMap[mi].value;
              pendingInputCount++;
            }
            curX += iconAdvance;
            p += 3;
            continue;
          }
        }

        uint32_t clen = pt19_utf8CharLen((unsigned char)*p);
        char chBuf[8];
        uint32_t copyN = 0;
        while (copyN < clen && p[copyN] != '\0') {
          chBuf[copyN] = p[copyN];
          copyN++;
        }
        chBuf[copyN] = '\0';
        p += copyN;

        float cw = TextUtils_measureLineWidth(font, chBuf, (int32_t)copyN) * font->scaleX;
        if (!clipToSurface || (curX + cw >= -16.0f && curX <= surfClipW + 16.0f)) {
          r->vtable->drawTextColor(r, chBuf, roundf(curX + xoff), roundf(drawY + yoff),
                                   1.0f, 1.0f, 0.0f, col, col, col, col, alpha, -1.0f);
        }
        curX += cw;
      }
    }

    if (switchedSdf) {
      r->vtable->gpuSetShader(r, prevShader);
    }

    // Draw any visible [input] icons via gml_Script_draw_input (typically 0-2 icons).
    if (pendingInputCount > 0 && g_pt19.codeDrawInput >= 0 && feRow != nullptr) {
      RValue arg5 = (argCount >= 6 && args[5].type != RVALUE_UNDEFINED) ? args[5] : RValue_makeBool(true);
      RValue arg6 = (argCount >= 7 && args[6].type != RVALUE_UNDEFINED)
                        ? args[6]
                        : ((g_pt19.codeInputProfileGet >= 0)
                               ? VM_callCodeIndex(ctx, g_pt19.codeInputProfileGet, nullptr, 0)
                               : RValue_makeUndefined());
      RValue arg7 = (argCount >= 8 && args[7].type != RVALUE_UNDEFINED) ? args[7] : RValue_makeInt32(0);
      RValue fe0 = pt19_arrayGet(feRow, 0);
      RValue fe1 = pt19_arrayGet(feRow, 1);
      RValue fe2 = pt19_arrayGet(feRow, 2);
      RValue fe3 = pt19_arrayGet(feRow, 3);
      for (int32_t k = 0; k < pendingInputCount; ++k) {
        RValue callArgs[11];
        callArgs[0] = RValue_makeReal(pendingInputs[k].x);
        callArgs[1] = RValue_makeReal(pendingInputs[k].y);
        callArgs[2] = RValue_makeReal(alpha);
        callArgs[3] = pendingInputs[k].verb;
        callArgs[4] = arg5;
        callArgs[5] = arg6;
        callArgs[6] = arg7;
        callArgs[7] = fe0;
        callArgs[8] = fe1;
        callArgs[9] = fe2;
        callArgs[10] = fe3;
        RValue ret = VM_callCodeIndex(ctx, g_pt19.codeDrawInput, callArgs, 11);
        RValue_free(&ret);
      }
      if (!(argCount >= 7 && args[6].type != RVALUE_UNDEFINED)) {
        RValue_free(&arg6);
      }
    }

    r->drawHalign = prevHalign;
    r->drawValign = prevValign;
    return RValue_makeUndefined();
  }

  return (g_pt19.codeDrawTextFancy >= 0)
             ? VM_callCodeIndex(ctx, g_pt19.codeDrawTextFancy, args, argCount)
             : RValue_makeUndefined();
}

// --- v0.22: Disappearing cheese floor, achievement notif dedup, hub gate cull, ratblock idle ---

static Runner *s_pt19CheeseNotifRunner = nullptr;
static int32_t s_pt19CheeseNotifRoom = -1;
static int32_t s_pt19CheeseNotifIds[128];
static int32_t s_pt19CheeseNotifCount = 0;

static RValue builtin_pt19_push_notif(VMContext *ctx, RValue *args,
                                      int32_t argCount) {
  if (ctx != nullptr && ctx->runner != nullptr && argCount >= 2 &&
      RValue_toInt32(args[0]) == 1 && args[1].type == RVALUE_ARRAY &&
      args[1].array != nullptr && pt19_arrayLen(args[1].array) >= 1) {
    Runner *runner = ctx->runner;
    if (runner != s_pt19CheeseNotifRunner ||
        runner->currentRoomIndex != s_pt19CheeseNotifRoom) {
      s_pt19CheeseNotifRunner = runner;
      s_pt19CheeseNotifRoom = runner->currentRoomIndex;
      s_pt19CheeseNotifCount = 0;
    }
    int32_t cheeseId = RValue_toInt32(pt19_arrayGet(args[1].array, 0));
    for (int32_t i = 0; i < s_pt19CheeseNotifCount; ++i) {
      if (s_pt19CheeseNotifIds[i] == cheeseId) {
        return RValue_makeUndefined();
      }
    }
    if (s_pt19CheeseNotifCount < 128) {
      s_pt19CheeseNotifIds[s_pt19CheeseNotifCount++] = cheeseId;
    }
  }
  return (g_pt19.codePushNotif >= 0)
             ? VM_callCodeIndex(ctx, g_pt19.codePushNotif, args, argCount)
             : RValue_makeUndefined();
}

static bool pt19_placeMeetingObj(Runner *runner, Instance *caller,
                                 int32_t targetObjId) {
  if (runner == nullptr || caller == nullptr || targetObjId < 0 ||
      runner->spatialGrid == nullptr)
    return false;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid)
    return false;
  SpatialGridQuery query = SpatialGrid_prepareQuery(
      runner, callerBBox.left, callerBBox.top, callerBBox.right,
      callerBBox.bottom, targetObjId);
  for (int32_t gx = query.range.minGridX; gx <= query.range.maxGridX; ++gx) {
    for (int32_t gy = query.range.minGridY; gy <= query.range.maxGridY; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;
        if (!VM_isObjectOrDescendant(runner->dataWin, other->objectIndex,
                                     targetObjId))
          continue;
        InstanceBBox otherBBox = Collision_computeBBox(runner, other);
        if (!otherBBox.valid)
          continue;
        if (Collision_instancesOverlapPrecise(runner, caller, other, callerBBox,
                                              otherBBox)) {
          return true;
        }
      }
    }
  }
  return false;
}

static inline int32_t pt19_spriteNumFrames(DataWin *dw, int32_t sprIdx) {
  if (dw == nullptr || sprIdx < 0 || (uint32_t)sprIdx >= dw->sprt.count)
    return 0;
  return (int32_t)dw->sprt.sprites[sprIdx].textureCount;
}

static RValue builtin_pt19_obj_destructibleplatform_Step_2(VMContext *ctx,
                                                           RValue *args,
                                                           int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  DataWin *dw = runner->dataWin;

  int32_t spr = inst->spriteIndex;
  int32_t imgFloor = (int32_t)floorf(inst->imageIndex);
  int32_t imgNum = pt19_spriteNumFrames(dw, spr);
  bool falling = RValue_toBool(Instance_getSelfVar(inst, g_pt19.varFalling));

  if (falling && imgNum > 0 && imgFloor == imgNum - 1) {
    if (spr == g_pt19.sprCheeseBlock) {
      inst->spriteIndex = g_pt19.sprCheeseBlockFalling;
      inst->maskIndex = g_pt19.sprMaskNull;
      SpatialGrid_markInstanceAsDirty(runner->spatialGrid, inst);
      spr = inst->spriteIndex;
    } else if (spr == g_pt19.sprMoldyCheese) {
      inst->spriteIndex = g_pt19.sprMoldyCheeseFalling;
      inst->maskIndex = g_pt19.sprMaskNull;
      SpatialGrid_markInstanceAsDirty(runner->spatialGrid, inst);
      spr = inst->spriteIndex;
    }
  }

  GMLReal resetVal = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varReset));
  if (spr == g_pt19.sprCheeseBlockFalling || spr == g_pt19.sprMoldyCheeseFalling) {
    resetVal -= 1.0;
    Instance_setSelfVar(inst, g_pt19.varReset, RValue_makeReal(resetVal));
  }

  if (resetVal < 0.0 &&
      !pt19_placeMeetingObj(runner, inst, g_pt19.objPlayer) &&
      !pt19_placeMeetingObj(runner, inst, g_pt19.objJunk)) {
    Instance_setSelfVar(inst, g_pt19.varReset, RValue_makeInt32(100));
    Instance_setSelfVar(inst, g_pt19.varFalling, RValue_makeInt32(0));
    inst->maskIndex = g_pt19.sprRailH2;
    SpatialGrid_markInstanceAsDirty(runner->spatialGrid, inst);

    bool inSaveRoom = false;
    if (ctx->globalScopeInstance != nullptr) {
      int32_t listId = RValue_toInt32(
          Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varSaveRoom));
      if (listId >= 0 && listId < (int32_t)arrlen(runner->dsListPool) &&
          !runner->dsListPool[listId].freed) {
        RValue *items = runner->dsListPool[listId].items;
        int32_t len = (int32_t)arrlen(items);
        for (int32_t i = 0; i < len; ++i) {
          if (RValue_toInt32(items[i]) == inst->instanceId) {
            inSaveRoom = true;
            break;
          }
        }
      }
    }
    inst->spriteIndex =
        inSaveRoom ? g_pt19.sprMoldyCheeseReform : g_pt19.sprCheeseBlockReform;
    spr = inst->spriteIndex;
  }

  if (spr == g_pt19.sprCheeseBlockReform) {
    int32_t n = pt19_spriteNumFrames(dw, spr);
    if (n > 0 && (int32_t)floorf(inst->imageIndex) == n - 1) {
      inst->spriteIndex = g_pt19.sprCheeseBlock;
      inst->imageSpeed = 0.0f;
      inst->imageIndex = 0.0f;
    }
  } else if (spr == g_pt19.sprMoldyCheeseReform) {
    int32_t n = pt19_spriteNumFrames(dw, spr);
    if (n > 0 && (int32_t)floorf(inst->imageIndex) == n - 1) {
      inst->spriteIndex = g_pt19.sprMoldyCheese;
      inst->imageSpeed = 0.0f;
      inst->imageIndex = 0.0f;
    }
  }

  return RValue_makeUndefined();
}

static const int32_t kPt19VitaResTable[4][2] = {
  {960, 544},
  {864, 490},
  {768, 435},
  {672, 381},
};

static int32_t g_pt19RenderW = 960;
static int32_t g_pt19RenderH = 544;
static int32_t g_pt19RequestedFpsLimit = 60; // 0=No, 30, 40, 60 (default 60 so vsync=0 never fast-forwards)
static int32_t g_pt19CurrentLang = 0;       // 0=EN, 1=PTBR
static bool g_pt19PtbrAvailable = true;
static int32_t g_pt19PendingLangRestart = -1;
static bool g_pt19VideoGlobalsInitialized = false;

void Pt19Vita_getRenderResolution(int32_t *outW, int32_t *outH) {
  if (outW != nullptr) *outW = g_pt19RenderW;
  if (outH != nullptr) *outH = g_pt19RenderH;
}

int32_t Pt19Vita_getRequestedFpsLimit(void) {
  return g_pt19RequestedFpsLimit;
}

void Pt19Vita_setLanguageState(int32_t currentLang, bool ptbrAvailable) {
  g_pt19CurrentLang = (currentLang != 0) ? 1 : 0;
  g_pt19PtbrAvailable = ptbrAvailable;
  g_pt19PendingLangRestart = -1;
  g_pt19VideoGlobalsInitialized = false;
}

int32_t Pt19Vita_consumePendingLanguageRestart(void) {
  int32_t r = g_pt19PendingLangRestart;
  g_pt19PendingLangRestart = -1;
  return r;
}

static GMLArray *pt19_makePairArray(VMContext *ctx, int32_t a, int32_t b) {
  (void)ctx;
  GMLArray *arr = GMLArray_create(17, 2);
  GMLArray_set(arr, 0, RValue_makeInt32(a));
  GMLArray_set(arr, 1, RValue_makeInt32(b));
  return arr;
}

static void pt19_populateVitaScreenSizes(VMContext *ctx) {
  if (ctx == nullptr || ctx->globalScopeInstance == nullptr) return;
  GMLArray *outer = GMLArray_create(17, 3);
  for (int m = 0; m < 3; ++m) {
    GMLArray *modeArr = GMLArray_create(17, 4);
    for (int r = 0; r < 4; ++r) {
      GMLArray *pair = pt19_makePairArray(ctx, kPt19VitaResTable[r][0], kPt19VitaResTable[r][1]);
      RValue pv = RValue_makeArray(pair);
      GMLArray_set(modeArr, r, pv);
      GMLArray_decRef(pair);
    }
    RValue mv = RValue_makeArray(modeArr);
    GMLArray_set(outer, m, mv);
    GMLArray_decRef(modeArr);
  }
  RValue ov = RValue_makeArray(outer);
  Instance_setSelfVar(ctx->globalScopeInstance, g_pt19.varScreenSizes, ov);
  GMLArray_decRef(outer);
}

static char *pt19_callStringGet(VMContext *ctx, const char *key, const char *fallback) {
  if (ctx != nullptr && g_pt19.codeStringGet >= 0) {
    RValue arg = RValue_makeString(key);
    RValue res = VM_callCodeIndex(ctx, g_pt19.codeStringGet, &arg, 1);
    if (res.type == RVALUE_STRING && res.string != nullptr && res.string[0] != '\0' &&
        strcmp(res.string, key) != 0 &&
        strcmp(res.string, "UNDEFINED STRING") != 0) {
      char *out = safeStrdup(res.string);
      RValue_free(&res);
      return out;
    }
    RValue_free(&res);
  }
  return safeStrdup(fallback);
}

static RValue pt19_callConfigGetOption(VMContext *ctx, const char *section, const char *key, RValue defVal) {
  if (ctx != nullptr && g_pt19.codeConfigGetOption >= 0) {
    RValue cargs[3] = {
      RValue_makeString(section),
      RValue_makeString(key),
      defVal,
    };
    return VM_callCodeIndex(ctx, g_pt19.codeConfigGetOption, cargs, 3);
  }
  return defVal;
}

static RValue pt19_newOptionSelection(VMContext *ctx, const char *label, int32_t value, Instance *parentOpt) {
  if (ctx == nullptr || ctx->runner == nullptr || g_pt19.codeOptionSelectionCtor < 0) {
    return RValue_makeUndefined();
  }
  Instance *s = Runner_createStruct(ctx->runner);
  s->constructorCodeIndex = g_pt19.codeOptionSelectionCtor;
  Instance *savedSelf = ctx->currentInstance;
  Instance *savedOther = ctx->otherInstance;
  ctx->otherInstance = savedSelf;
  ctx->currentInstance = s;
  RValue cargs[2] = { RValue_makeString(label), RValue_makeInt32(value) };
  RValue res = VM_callCodeIndex(ctx, g_pt19.codeOptionSelectionCtor, cargs, 2);
  RValue_free(&res);
  ctx->currentInstance = savedSelf;
  ctx->otherInstance = savedOther;
  if (parentOpt != nullptr) {
    Instance_setSelfVar(s, g_pt19.varParent, RValue_makeStructWeak(parentOpt));
  }
  return RValue_makeStructAndIncRef(s);
}

static RValue builtin_pt19_apply_videoglobals(VMContext *ctx,
                                              MAYBE_UNUSED RValue *args,
                                              MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || ctx->globalScopeInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *glb = ctx->globalScopeInstance;

  pt19_populateVitaScreenSizes(ctx);

  // Force 16:9 mode index 1 and fullscreen=0 (Vita is always native fullscreen).
  Instance_setSelfVar(glb, g_pt19.varResMode, RValue_makeInt32(1));
  Instance_setSelfVar(glb, g_pt19.varFullscreen, RValue_makeInt32(0));

  if (!g_pt19VideoGlobalsInitialized) {
    g_pt19VideoGlobalsInitialized = true;
    RValue cfgRes = pt19_callConfigGetOption(ctx, "Video", "vita_res", RValue_makeInt32(0));
    int32_t ridx = RValue_toInt32(cfgRes);
    RValue_free(&cfgRes);
    if (ridx < 0 || ridx > 3) ridx = 0;
    Instance_setSelfVar(glb, g_pt19.varVitaRes, RValue_makeInt32(ridx));
    Instance_setSelfVar(glb, g_pt19.varResNumb, RValue_makeInt32(ridx));

    RValue cfgFps = pt19_callConfigGetOption(ctx, "Video", "fpslimit", RValue_makeInt32(60));
    int32_t fps = RValue_toInt32(cfgFps);
    RValue_free(&cfgFps);
    if (fps != 0 && fps != 30 && fps != 40 && fps != 60) fps = 60;
    Instance_setSelfVar(glb, g_pt19.varFpsLimit, RValue_makeInt32(fps));

    Instance_setSelfVar(glb, g_pt19.varLanguage, RValue_makeInt32(g_pt19CurrentLang));
  }

  int32_t resIdx = RValue_toInt32(Instance_getSelfVar(glb, g_pt19.varVitaRes));
  if (resIdx < 0 || resIdx > 3) resIdx = 0;
  Instance_setSelfVar(glb, g_pt19.varVitaRes, RValue_makeInt32(resIdx));
  Instance_setSelfVar(glb, g_pt19.varResNumb, RValue_makeInt32(resIdx));

  int32_t rw = kPt19VitaResTable[resIdx][0];
  int32_t rh = kPt19VitaResTable[resIdx][1];
  g_pt19RenderW = rw;
  g_pt19RenderH = rh;

  // currentres = chosen Vita render resolution; currentinternalres stays 960x540 for camera/HUD.
  GMLArray *curRes = pt19_makePairArray(ctx, rw, rh);
  Instance_setSelfVar(glb, g_pt19.varCurrentRes, RValue_makeArray(curRes));
  GMLArray_decRef(curRes);

  GMLArray *intRes = pt19_makePairArray(ctx, 960, 540);
  Instance_setSelfVar(glb, g_pt19.varCurrentInternalRes, RValue_makeArray(intRes));
  GMLArray_decRef(intRes);

  // Sync view 0 camera to 960x540 and resize application_surface to rw x rh.
  if (runner->currentRoom != nullptr) {
    GMLCamera *cam0 = Runner_getCameraForView(runner, 0);
    if (cam0 != nullptr) {
      cam0->viewWidth = 960.0f;
      cam0->viewHeight = 540.0f;
    }
  }
  if (runner->renderer != nullptr && runner->applicationSurfaceId >= 0 &&
      runner->renderer->vtable->surfaceExists(runner->renderer, runner->applicationSurfaceId)) {
    if (runner->applicationWidth != rw || runner->applicationHeight != rh) {
      runner->renderer->vtable->surfaceResize(runner->renderer, runner->applicationSurfaceId, rw, rh);
      runner->applicationWidth = rw;
      runner->applicationHeight = rh;
    }
  }

  // Sync FPS limit (0=No, 30, 40, 60)
  int32_t fps = RValue_toInt32(Instance_getSelfVar(glb, g_pt19.varFpsLimit));
  if (fps != 0 && fps != 30 && fps != 40 && fps != 60) fps = 60;
  g_pt19RequestedFpsLimit = fps;

  // Sync VSync via display_reset(0, global.vsync)
  int32_t vsyncVal = RValue_toBool(Instance_getSelfVar(glb, g_pt19.varVsync)) ? 1 : 0;
  if (ctx->builtinMap != nullptr) {
    ptrdiff_t bi = shgeti(ctx->builtinMap, (char *)"display_reset");
    if (bi >= 0 && ctx->builtinMap[bi].value != nullptr) {
      RValue drArgs[2] = { RValue_makeInt32(0), RValue_makeInt32(vsyncVal) };
      RValue drRes = ctx->builtinMap[bi].value(ctx, drArgs, 2);
      RValue_free(&drRes);
    }
  }

  // Check if user switched language in Video options
  int32_t langVal = RValue_toInt32(Instance_getSelfVar(glb, g_pt19.varLanguage));
  langVal = (langVal != 0 && g_pt19PtbrAvailable) ? 1 : 0;
  if (langVal != g_pt19CurrentLang) {
    g_pt19PendingLangRestart = langVal;
  }

  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_optionsmenu_Create_0(VMContext *ctx,
                                                    MAYBE_UNUSED RValue *args,
                                                    MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  // Ensure Vita screensizes, vita_res, fpslimit, language globals are initialized before Option ctors run.
  builtin_pt19_apply_videoglobals(ctx, nullptr, 0);

  // Run original obj_optionsmenu_Create_0 bytecode first to build the full menu tree.
  int32_t codeIdx = g_pt19.codeOptionsMenuCreate0;
  if (codeIdx >= 0 && ctx->methodOverrides != nullptr) {
    BuiltinFunc saved = ctx->methodOverrides[codeIdx];
    ctx->methodOverrides[codeIdx] = nullptr;
    VM_executeCode(ctx, codeIdx);
    ctx->methodOverrides[codeIdx] = saved;
  }

  // Locate Video folder inside ds_stack_top(self.optionstack).options and reshape it for PS Vita.
  int32_t wad = 17;
  Instance *menuInst = ctx->currentInstance;
  RValue stackVal = Instance_getSelfVar(menuInst, g_pt19.varOptionStack);
  RValue baseFolderVal = RValue_makeUndefined();
  if (stackVal.type == RVALUE_ARRAY && stackVal.array != nullptr && GMLArray_length1D(stackVal.array) >= 1) {
    baseFolderVal = GMLArray_get(stackVal.array, 0);
  } else {
    int32_t stackId = RValue_toInt32(stackVal);
    if (stackId >= 0 && stackId < (int32_t)arrlen(ctx->runner->dsStackPool) &&
        !ctx->runner->dsStackPool[stackId].freed &&
        arrlen(ctx->runner->dsStackPool[stackId].items) >= 1) {
      baseFolderVal = ctx->runner->dsStackPool[stackId].items[0];
    }
  }
  if (baseFolderVal.type != RVALUE_STRUCT || baseFolderVal.structInst == nullptr) {
    return RValue_makeUndefined();
  }
  RValue topOptsVal = Instance_getSelfVar(baseFolderVal.structInst, g_pt19.varOptions);
  if (topOptsVal.type != RVALUE_ARRAY || topOptsVal.array == nullptr) {
    return RValue_makeUndefined();
  }

  Instance *vidFolder = nullptr;
  int32_t topLen = GMLArray_length1D(topOptsVal.array);
  for (int32_t i = 0; i < topLen; ++i) {
    RValue fv = GMLArray_get(topOptsVal.array, i);
    if (fv.type != RVALUE_STRUCT || fv.structInst == nullptr) continue;
    RValue fopts = Instance_getSelfVar(fv.structInst, g_pt19.varOptions);
    if (fopts.type != RVALUE_ARRAY || fopts.array == nullptr) continue;
    int32_t flen = GMLArray_length1D(fopts.array);
    for (int32_t j = 0; j < flen; ++j) {
      RValue ov = GMLArray_get(fopts.array, j);
      if (ov.type != RVALUE_STRUCT || ov.structInst == nullptr) continue;
      RValue sec = Instance_getSelfVar(ov.structInst, g_pt19.varSection);
      if (sec.type == RVALUE_STRING && sec.string != nullptr && strcmp(sec.string, "Video") == 0) {
        vidFolder = fv.structInst;
        break;
      }
    }
    if (vidFolder != nullptr) break;
  }
  if (vidFolder == nullptr) {
    return RValue_makeUndefined();
  }

  RValue vidOptsVal = Instance_getSelfVar(vidFolder, g_pt19.varOptions);
  if (vidOptsVal.type != RVALUE_ARRAY || vidOptsVal.array == nullptr) {
    return RValue_makeUndefined();
  }

  Instance *optFullscreen = nullptr;
  Instance *optResMode = nullptr;
  Instance *optResNumb = nullptr;
  Instance *optScaleMode = nullptr;
  Instance *optBorder = nullptr;
  Instance *optAA = nullptr;
  Instance *optVsync = nullptr;

  int32_t vlen = GMLArray_length1D(vidOptsVal.array);
  for (int32_t i = 0; i < vlen; ++i) {
    RValue ov = GMLArray_get(vidOptsVal.array, i);
    if (ov.type != RVALUE_STRUCT || ov.structInst == nullptr) continue;
    RValue vv = Instance_getSelfVar(ov.structInst, g_pt19.varVariable);
    if (vv.type != RVALUE_STRING || vv.string == nullptr) continue;
    if (strcmp(vv.string, "fullscreen") == 0) optFullscreen = ov.structInst;
    else if (strcmp(vv.string, "resmode") == 0) optResMode = ov.structInst;
    else if (strcmp(vv.string, "resnumb") == 0) optResNumb = ov.structInst;
    else if (strcmp(vv.string, "scalemode") == 0) optScaleMode = ov.structInst;
    else if (strcmp(vv.string, "border") == 0) optBorder = ov.structInst;
    else if (strcmp(vv.string, "antialiasing") == 0) optAA = ov.structInst;
    else if (strcmp(vv.string, "vsync") == 0) optVsync = ov.structInst;
  }

  // 1. Update Resolution option to use vita_res with 4 proportional Vita resolutions (960x544..672x381).
  if (optResNumb != nullptr) {
    Instance_setSelfVar(optResNumb, g_pt19.varVariable, RValue_makeString("vita_res"));
    int32_t curIdx = RValue_toInt32(Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varVitaRes));
    if (curIdx < 0 || curIdx > 3) curIdx = 0;
    RValue selsVal = Instance_getSelfVar(optResNumb, g_pt19.varSelections);
    if (selsVal.type == RVALUE_ARRAY && selsVal.array != nullptr && GMLArray_length1D(selsVal.array) >= 4) {
      GMLArray *newSels = GMLArray_create(wad, 4);
      for (int32_t r = 0; r < 4; ++r) {
        RValue sv = GMLArray_get(selsVal.array, r);
        if (sv.type == RVALUE_STRUCT && sv.structInst != nullptr) {
          char rbuf[32];
          snprintf(rbuf, sizeof(rbuf), "%dX%d", kPt19VitaResTable[r][0], kPt19VitaResTable[r][1]);
          Instance_setSelfVar(sv.structInst, g_pt19.varOptValue, RValue_makeInt32(r));
          Instance_setSelfVar(sv.structInst, g_pt19.varName, RValue_makeString(rbuf));
        }
        GMLArray_set(newSels, r, sv);
      }
      Instance_setSelfVar(optResNumb, g_pt19.varSelections, RValue_makeArray(newSels));
      GMLArray_decRef(newSels);
    }
    Instance_setSelfVar(optResNumb, g_pt19.varChosenSel, RValue_makeInt32(curIdx));
  }

  // 2. Repurpose removed fullscreen option into "FPS LIMIT" (No, 30, 40, 60) directly below VSync.
  Instance *optFpsLimit = optFullscreen;
  if (optFpsLimit != nullptr) {
    char *fpsLabel = pt19_callStringGet(ctx, "menu/options/video/fpslimit",
                                        g_pt19CurrentLang ? "LIMITE DE FPS" : "FPS LIMIT");
    char *noLabel = pt19_callStringGet(ctx, "menu/options/generic/no",
                                       g_pt19CurrentLang ? "NÃO" : "NO");
    Instance_setSelfVar(optFpsLimit, g_pt19.varName, RValue_makeString(fpsLabel));
    Instance_setSelfVar(optFpsLimit, g_pt19.varVariable, RValue_makeString("fpslimit"));
    Instance_setSelfVar(optFpsLimit, g_pt19.varSection, RValue_makeString("Video"));

    static const int32_t kFpsVals[4] = {0, 30, 40, 60};
    const char *fpsLabels[4] = {noLabel, "30", "40", "60"};
    GMLArray *fpsSels = GMLArray_create(wad, 4);
    for (int32_t k = 0; k < 4; ++k) {
      RValue sv = pt19_newOptionSelection(ctx, fpsLabels[k], kFpsVals[k], optFpsLimit);
      GMLArray_set(fpsSels, k, sv);
      RValue_free(&sv);
    }
    Instance_setSelfVar(optFpsLimit, g_pt19.varSelections, RValue_makeArray(fpsSels));
    GMLArray_decRef(fpsSels);

    int32_t curFps = RValue_toInt32(Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varFpsLimit));
    int32_t chosenFps = 0;
    for (int32_t k = 0; k < 4; ++k) {
      if (kFpsVals[k] == curFps) { chosenFps = k; break; }
    }
    Instance_setSelfVar(optFpsLimit, g_pt19.varChosenSel, RValue_makeInt32(chosenFps));
    free(fpsLabel);
    free(noLabel);
  }

  // 3. Repurpose removed aspectratio option into "LANGUAGE / IDIOMA" inside Video.
  Instance *optLanguage = optResMode;
  if (optLanguage != nullptr) {
    char *langLabel = pt19_callStringGet(ctx, "menu/options/video/language",
                                         g_pt19CurrentLang ? "IDIOMA" : "LANGUAGE");
    char *enLabel = pt19_callStringGet(ctx, "menu/options/video/lang_en",
                                       g_pt19CurrentLang ? "INGLÊS" : "ENGLISH");
    char *ptLabel = pt19_callStringGet(ctx, "menu/options/video/lang_ptbr", "PORTUGUÊS (BR)");
    Instance_setSelfVar(optLanguage, g_pt19.varName, RValue_makeString(langLabel));
    Instance_setSelfVar(optLanguage, g_pt19.varVariable, RValue_makeString("language"));
    Instance_setSelfVar(optLanguage, g_pt19.varSection, RValue_makeString("Video"));

    int32_t langCount = g_pt19PtbrAvailable ? 2 : 1;
    GMLArray *langSels = GMLArray_create(wad, langCount);
    RValue s0 = pt19_newOptionSelection(ctx, enLabel, 0, optLanguage);
    GMLArray_set(langSels, 0, s0);
    RValue_free(&s0);
    if (langCount > 1) {
      RValue s1 = pt19_newOptionSelection(ctx, ptLabel, 1, optLanguage);
      GMLArray_set(langSels, 1, s1);
      RValue_free(&s1);
    }
    Instance_setSelfVar(optLanguage, g_pt19.varSelections, RValue_makeArray(langSels));
    GMLArray_decRef(langSels);
    Instance_setSelfVar(optLanguage, g_pt19.varChosenSel,
                        RValue_makeInt32((g_pt19CurrentLang != 0 && langCount > 1) ? 1 : 0));
    free(langLabel);
    free(enLabel);
    free(ptLabel);
  }

  // 4. Rebuild Video folder options array in exact requested order (Window & Aspect removed):
  //    Resolution, Scale Mode, Border, Anti-Aliasing, VSync, FPS Limit, Language.
  Instance *ordered[7] = {
    optResNumb, optScaleMode, optBorder, optAA, optVsync, optFpsLimit, optLanguage
  };
  int32_t outCount = 0;
  for (int32_t i = 0; i < 7; ++i) {
    if (ordered[i] != nullptr) outCount++;
  }
  if (outCount > 0) {
    GMLArray *newOpts = GMLArray_create(wad, outCount);
    GMLReal totalHeight = 0.0;
    int32_t widx = 0;
    for (int32_t i = 0; i < 7; ++i) {
      if (ordered[i] == nullptr) continue;
      GMLArray_set(newOpts, widx++, RValue_makeStructWeak(ordered[i]));
      totalHeight += RValue_toReal(Instance_getSelfVar(ordered[i], g_pt19.varYSpacing));
    }
    Instance_setSelfVar(vidFolder, g_pt19.varOptions, RValue_makeArray(newOpts));
    GMLArray_decRef(newOpts);
    Instance_setSelfVar(vidFolder, g_pt19.varMaxHeight, RValue_makeReal(totalHeight));
  }

  return RValue_makeUndefined();
}

static void pt19_drawSpriteDirect(Runner *runner, int32_t sprIdx, int32_t subimg, float x, float y) {
  if (runner == nullptr || runner->renderer == nullptr || runner->dataWin == nullptr) return;
  if (sprIdx < 0 || (uint32_t)sprIdx >= runner->dataWin->sprt.count) return;
  Sprite *spr = &runner->dataWin->sprt.sprites[sprIdx];
  if (spr->textureCount == 0 || spr->tpagIndices == nullptr) return;
  int32_t idx = subimg % (int32_t)spr->textureCount;
  if (idx < 0) idx += (int32_t)spr->textureCount;
  int32_t tpag = spr->tpagIndices[idx];
  if (tpag < 0) return;
  runner->renderer->vtable->drawSprite(
      runner->renderer, tpag, x, y, (float)spr->originX, (float)spr->originY,
      1.0f, 1.0f, 0.0f, 0xFFFFFF, 1.0f);
}

static RValue builtin_pt19_obj_sagegate_Draw_0(VMContext *ctx, RValue *args,
                                               int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  // Fast-path for already-unlocked gates: skips 160x256 FBO scene split & INI queries.
  bool unlocked = RValue_toBool(Instance_getSelfVar(inst, g_pt19.varUnlocked));
  GMLReal unlockedAnim = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varUnlockedAnim));
  if (unlocked && unlockedAnim >= 1.0) {
    GMLCamera *cam = Runner_getCameraForView(runner, 0);
    if (cam != nullptr && cam->viewWidth > 0 && cam->viewHeight > 0) {
      if (inst->x + 110.0f < cam->viewX ||
          inst->x - 110.0f > cam->viewX + (float)cam->viewWidth ||
          inst->y + 200.0f < cam->viewY ||
          inst->y - 200.0f > cam->viewY + (float)cam->viewHeight) {
        return RValue_makeUndefined();
      }
    }
    int32_t currspr = RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varCurrSpr));
    GMLReal gatespd = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varGateSpd));
    if (currspr >= 0 && gatespd == 0.0 &&
        !pt19_placeMeetingObj(runner, inst, g_pt19.objPlayer)) {
      pt19_drawSpriteDirect(runner, currspr, 0, (float)inst->x, (float)inst->y);
      return RValue_makeUndefined();
    }
  }

  int32_t codeIdx = g_pt19.codeSageGateDraw0;
  if (codeIdx >= 0 && ctx->methodOverrides != nullptr) {
    BuiltinFunc saved = ctx->methodOverrides[codeIdx];
    ctx->methodOverrides[codeIdx] = nullptr;
    VM_executeCode(ctx, codeIdx);
    ctx->methodOverrides[codeIdx] = saved;
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_startgate_Draw_0(VMContext *ctx, RValue *args,
                                                int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  bool unlocked = RValue_toBool(Instance_getSelfVar(inst, g_pt19.varUnlocked));
  GMLReal unlockedAnim = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varUnlockedAnim));
  if (unlocked && unlockedAnim >= 1.0) {
    GMLCamera *cam = Runner_getCameraForView(runner, 0);
    if (cam != nullptr && cam->viewWidth > 0 && cam->viewHeight > 0) {
      if (inst->x + 110.0f < cam->viewX ||
          inst->x - 110.0f > cam->viewX + (float)cam->viewWidth ||
          inst->y + 160.0f < cam->viewY ||
          inst->y - 160.0f > cam->viewY + (float)cam->viewHeight) {
        return RValue_makeUndefined();
      }
    }
    if (!pt19_placeMeetingObj(runner, inst, g_pt19.objPlayer)) {
      pt19_drawSpriteDirect(runner, inst->spriteIndex, (int32_t)inst->imageIndex,
                            (float)inst->x, (float)inst->y);
      return RValue_makeUndefined();
    }
  }

  int32_t codeIdx = g_pt19.codeStartGateDraw0;
  if (codeIdx >= 0 && ctx->methodOverrides != nullptr) {
    BuiltinFunc saved = ctx->methodOverrides[codeIdx];
    ctx->methodOverrides[codeIdx] = nullptr;
    VM_executeCode(ctx, codeIdx);
    ctx->methodOverrides[codeIdx] = saved;
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_collect_Step_0(VMContext *ctx, RValue *args,
                                              int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  int32_t magnetized = RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varMagnetized));
  bool blockedByWall = false;
  if (magnetized == -4) {
    blockedByWall =
        pt19_placeMeetingObj(runner, inst, g_pt19.objMetalBlock) ||
        pt19_placeMeetingObj(runner, inst, g_pt19.objDestructibles);
    inst->visible = !blockedByWall;
  } else {
    inst->visible = true;
  }

  if (magnetized == -4 && !blockedByWall &&
      !pt19_placeMeetingObj(runner, inst, g_pt19.objTargetBlock)) {
    if (g_pt19.objPlayer >= 0 && runner->instancesByObject != nullptr &&
        (uint32_t)g_pt19.objPlayer < ctx->dataWin->objt.count) {
      Instance **plist = runner->instancesByObject[g_pt19.objPlayer];
      ptrdiff_t plen = arrlen(plist);
      GMLReal cx = inst->x + 16.0;
      GMLReal cy = inst->y + 16.0;
      Instance *nearest = nullptr;
      GMLReal bestDistSq = 1e30;
      for (ptrdiff_t i = 0; i < plen; ++i) {
        Instance *p = plist[i];
        if (p == nullptr || !p->active || p->destroyed) continue;
        GMLReal dx = p->x - cx;
        GMLReal dy = p->y - cy;
        GMLReal d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq) {
          bestDistSq = d2;
          nearest = p;
        }
      }
      if (nearest != nullptr) {
        InstanceBBox pb = Collision_computeBBox(runner, nearest);
        GMLReal dx = 0.0, dy = 0.0;
        if (pb.valid) {
          if (cx < pb.left) dx = pb.left - cx;
          else if (cx > pb.right) dx = cx - pb.right;
          if (cy < pb.top) dy = pb.top - cy;
          else if (cy > pb.bottom) dy = cy - pb.bottom;
        } else {
          dx = nearest->x - cx;
          dy = nearest->y - cy;
        }
        if (dx * dx + dy * dy <= 48.0 * 48.0) {
          magnetized = (int32_t)nearest->instanceId;
          Instance_setSelfVar(inst, g_pt19.varMagnetized, RValue_makeInt32(magnetized));
        }
      }
    }
  }

  if (magnetized != -4) {
    uint32_t magId = (uint32_t)magnetized;
    Instance *target = hmget(runner->instancesById, magId);
    if (target != nullptr && target->active && !target->destroyed) {
      GMLReal mspd = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varMagnetSpeed));
      GMLReal dx = target->x - inst->x;
      GMLReal dy = target->y - inst->y;
      GMLReal dist = sqrt(dx * dx + dy * dy);
      if (dist > 1e-6) {
        inst->x += (dx / dist) * mspd;
        inst->y += (dy / dist) * mspd;
      } else {
        inst->x += mspd;
      }
      Instance_setSelfVar(inst, g_pt19.varMagnetSpeed, RValue_makeReal(mspd + 1.0));
    }
  }

  if (ctx->globalScopeInstance != nullptr) {
    GMLReal cs = RValue_toReal(Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varCollectSound));
    if (cs < 10.0) {
      Instance_setSelfVar(ctx->globalScopeInstance, g_pt19.varCollectSound, RValue_makeReal(cs + 1.0));
    }
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_escapecollect_Step_0(VMContext *ctx, RValue *args,
                                                    int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  int32_t magnetized = RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varMagnetized));
  if (magnetized == -4) {
    bool blockedByWall =
        pt19_placeMeetingObj(runner, inst, g_pt19.objMetalBlock) ||
        pt19_placeMeetingObj(runner, inst, g_pt19.objDestructibles);
    inst->visible = !blockedByWall;
  } else {
    inst->visible = true;
  }

  bool panic = (ctx->globalScopeInstance != nullptr) &&
               RValue_toBool(Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varPanic));
  if (panic) {
    if (magnetized == -4 &&
        !pt19_placeMeetingObj(runner, inst, g_pt19.objDestructibles) &&
        !pt19_placeMeetingObj(runner, inst, g_pt19.objTargetBlock)) {
      if (g_pt19.objPlayer >= 0 && runner->instancesByObject != nullptr &&
          (uint32_t)g_pt19.objPlayer < ctx->dataWin->objt.count) {
        Instance **plist = runner->instancesByObject[g_pt19.objPlayer];
        ptrdiff_t plen = arrlen(plist);
        GMLReal cx = inst->x + 16.0;
        GMLReal cy = inst->y + 16.0;
        Instance *nearest = nullptr;
        GMLReal bestDistSq = 1e30;
        for (ptrdiff_t i = 0; i < plen; ++i) {
          Instance *p = plist[i];
          if (p == nullptr || !p->active || p->destroyed) continue;
          GMLReal dx = p->x - cx;
          GMLReal dy = p->y - cy;
          GMLReal d2 = dx * dx + dy * dy;
          if (d2 < bestDistSq) {
            bestDistSq = d2;
            nearest = p;
          }
        }
        if (nearest != nullptr) {
          InstanceBBox pb = Collision_computeBBox(runner, nearest);
          GMLReal dx = 0.0, dy = 0.0;
          if (pb.valid) {
            if (cx < pb.left) dx = pb.left - cx;
            else if (cx > pb.right) dx = cx - pb.right;
            if (cy < pb.top) dy = pb.top - cy;
            else if (cy > pb.bottom) dy = cy - pb.bottom;
          } else {
            dx = nearest->x - cx;
            dy = nearest->y - cy;
          }
          if (dx * dx + dy * dy <= 48.0 * 48.0) {
            magnetized = (int32_t)nearest->instanceId;
            Instance_setSelfVar(inst, g_pt19.varMagnetized, RValue_makeInt32(magnetized));
          }
        }
      }
    }

    if (magnetized != -4) {
      uint32_t magId = (uint32_t)magnetized;
      Instance *target = hmget(runner->instancesById, magId);
      if (target != nullptr && target->active && !target->destroyed) {
        GMLReal mspd = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varMagnetSpeed));
        GMLReal dx = target->x - inst->x;
        GMLReal dy = target->y - inst->y;
        GMLReal dist = sqrt(dx * dx + dy * dy);
        if (dist > 1e-6) {
          inst->x += (dx / dist) * mspd;
          inst->y += (dy / dist) * mspd;
        } else {
          inst->x += mspd;
        }
        Instance_setSelfVar(inst, g_pt19.varMagnetSpeed, RValue_makeReal(mspd + 1.0));
      }
    }

    inst->imageAlpha = 1.0f;
    inst->maskIndex = g_pt19.sprSausageCollect;
  } else {
    inst->imageAlpha = 0.5f;
    inst->maskIndex = g_pt19.sprMaskNull;
  }

  if (ctx->globalScopeInstance != nullptr) {
    GMLReal cs = RValue_toReal(Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varCollectSound));
    if (cs < 10.0) {
      Instance_setSelfVar(ctx->globalScopeInstance, g_pt19.varCollectSound, RValue_makeReal(cs + 1.0));
    }
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_sync_solid_visible(VMContext *ctx, RValue *args,
                                              int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  bool vis = false;
  if (g_pt19.objDrawController >= 0 && runner->instancesByObject != nullptr &&
      (uint32_t)g_pt19.objDrawController < ctx->dataWin->objt.count) {
    Instance **dclist = runner->instancesByObject[g_pt19.objDrawController];
    ptrdiff_t n = arrlen(dclist);
    for (ptrdiff_t i = 0; i < n; ++i) {
      if (dclist[i] != nullptr && dclist[i]->active && !dclist[i]->destroyed) {
        vis = RValue_toBool(Instance_getSelfVar(dclist[i], g_pt19.varSolidVisible));
        break;
      }
    }
  }
  ctx->currentInstance->visible = vis;
  return RValue_makeUndefined();
}

static RValue builtin_pt19_fire_ray(VMContext *ctx, RValue *args,
                                    int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr ||
      argCount < 4) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  double x0 = RValue_toReal(args[0]);
  double y0 = RValue_toReal(args[1]);
  double x1 = RValue_toReal(args[2]);
  double y1 = RValue_toReal(args[3]);
  double step = (argCount >= 5 && args[4].type != RVALUE_UNDEFINED)
                    ? RValue_toReal(args[4])
                    : 1.0;
  if (step <= 0.0) step = 1.0;
  int32_t ignoreObj = (argCount >= 6 && args[5].type != RVALUE_UNDEFINED)
                          ? RValue_toInt32(args[5])
                          : -4;
  int32_t maskIdx = (argCount >= 8 && args[7].type != RVALUE_UNDEFINED)
                        ? RValue_toInt32(args[7])
                        : g_pt19.spr1x1;

  double dx = x1 - x0;
  double dy = y1 - y0;
  double dist = sqrt(dx * dx + dy * dy);
  double ux = 1.0, uy = 0.0;
  if (dist > 0.0) {
    ux = dx / dist;
    uy = dy / dist;
  }
  double sgnX = (ux > 1e-12) ? 1.0 : ((ux < -1e-12) ? -1.0 : 0.0);
  double sgnY = (uy > 1e-12) ? 1.0 : ((uy < -1e-12) ? -1.0 : 0.0);

  double outX = 0.0, outY = 0.0;
  bool clear = true;

  if (dist > 0.0 && runner->spatialGrid != nullptr) {
    pt19_syncSpatialGridIfNeeded(runner, caller);
    int32_t savedMask = caller->maskIndex;
    float origX = caller->x;
    float origY = caller->y;
    caller->maskIndex = maskIdx;

    Instance *ignoreInst = nullptr;
    bool ignoreIsInst = false;
    if (ignoreObj >= 100000) {
      ignoreIsInst = true;
      uint32_t ignKey = (uint32_t)ignoreObj;
      ignoreInst = hmget(runner->instancesById, ignKey);
    }

    for (double i = 0.0; i < dist; i += step) {
      outX = x0 + ux * i;
      outY = y0 + uy * i;
      clear = true;
      caller->x = (float)outX;
      caller->y = (float)outY;
      float tx = (float)(outX + sgnX);
      float ty = (float)(outY + sgnY);
      if (pt19_scr_solid_at(runner, caller, tx, ty)) {
        bool ignored = false;
        if (ignoreObj != -4) {
          float px = caller->x;
          float py = caller->y;
          caller->x = tx;
          caller->y = ty;
          if (ignoreIsInst) {
            if (ignoreInst != nullptr && ignoreInst->active && !ignoreInst->destroyed) {
              InstanceBBox cb = Collision_computeBBox(runner, caller);
              InstanceBBox ob = Collision_computeBBox(runner, ignoreInst);
              if (cb.valid && ob.valid) {
                ignored = Collision_instancesOverlapPrecise(runner, caller, ignoreInst, cb, ob);
              }
            }
          } else {
            ignored = pt19_placeMeetingObj(runner, caller, ignoreObj);
          }
          caller->x = px;
          caller->y = py;
        }
        if (!ignored) {
          clear = false;
          break;
        }
      }
    }

    caller->maskIndex = savedMask;
    caller->x = origX;
    caller->y = origY;
  }

  Instance *s = Runner_createStruct(runner);
  VM_structSet(ctx, s, "x", RValue_makeReal(outX), -1);
  VM_structSet(ctx, s, "y", RValue_makeReal(outY), -1);
  VM_structSet(ctx, s, "clear", RValue_makeBool(clear), -1);
  return RValue_makeStructAndIncRef(s);
}

static RValue builtin_pt19_string_lpad(MAYBE_UNUSED VMContext *ctx,
                                       RValue *args, int32_t argCount) {
  if (argCount < 2) return RValue_makeString("");
  char *str = RValue_toString(args[0]);
  int32_t targetLen = RValue_toInt32(args[1]);
  char *pad = (argCount >= 3 && args[2].type != RVALUE_UNDEFINED)
                  ? RValue_toString(args[2])
                  : safeStrdup(" ");
  int32_t strByteLen = (int32_t)strlen(str);
  int32_t strCpLen = TextUtils_utf8CodepointCount(str, strByteLen);
  int32_t padding = targetLen - strCpLen;
  if (padding <= 0) {
    free(pad);
    return RValue_makeOwnedString(str);
  }
  int32_t padByteLen = (int32_t)strlen(pad);
  int32_t padCpLen = TextUtils_utf8CodepointCount(pad, padByteLen);
  if (padCpLen <= 0 || padByteLen <= 0) {
    free(pad);
    return RValue_makeOwnedString(str);
  }
  int32_t fullReps = padding / padCpLen;
  int32_t remCps = padding % padCpLen;
  int32_t remBytes = TextUtils_utf8AdvanceCodepoints(pad, padByteLen, remCps);
  size_t outSize = (size_t)fullReps * (size_t)padByteLen + (size_t)remBytes + (size_t)strByteLen;
  char *out = (char *)safeMalloc(outSize + 1);
  char *w = out;
  for (int32_t i = 0; i < fullReps; ++i) {
    memcpy(w, pad, (size_t)padByteLen);
    w += padByteLen;
  }
  if (remBytes > 0) {
    memcpy(w, pad, (size_t)remBytes);
    w += remBytes;
  }
  memcpy(w, str, (size_t)strByteLen);
  w[strByteLen] = '\0';
  free(str);
  free(pad);
  return RValue_makeOwnedString(out);
}

// Fast native string_padzeros(val, digits = 2): called 8x/frame by HUD Draw_64
// and with 1 argument by obj_pizzacoinindicator_Draw_0.
static RValue builtin_pt19_string_padzeros(MAYBE_UNUSED VMContext *ctx,
                                           RValue *args, int32_t argCount) {
  if (argCount < 1)
    return RValue_makeString("");
  char *str = RValue_toString(args[0]);
  int32_t targetLen = (argCount >= 2 && args[1].type != RVALUE_UNDEFINED)
                          ? RValue_toInt32(args[1])
                          : 2;
  int32_t strLen = (int32_t)strlen(str);
  if (targetLen <= strLen || targetLen > 256) {
    return RValue_makeOwnedString(str);
  }
  int32_t padLen = targetLen - strLen;
  char *out = (char *)safeMalloc((size_t)targetLen + 1);
  memset(out, '0', (size_t)padLen);
  memcpy(out + padLen, str, (size_t)strLen);
  out[targetLen] = '\0';
  free(str);
  return RValue_makeOwnedString(out);
}

// Cached native scr_hudroomcheck(): returns asset_has_tags(room, "No HUD", asset_room).
static RValue builtin_pt19_scr_hudroomcheck(VMContext *ctx,
                                            MAYBE_UNUSED RValue *args,
                                            MAYBE_UNUSED int32_t argCount) {
  static Runner *cachedRunner = nullptr;
  static int32_t cachedRoom = -9999;
  static bool cachedResult = false;
  Runner *runner = ctx->runner;
  if (runner == nullptr)
    return RValue_makeBool(false);
  if (runner == cachedRunner && runner->currentRoomIndex == cachedRoom) {
    return RValue_makeBool(cachedResult);
  }
  bool res = false;
  if (runner->dataWin != nullptr && runner->currentRoomIndex >= 0 &&
      (uint32_t)runner->currentRoomIndex < runner->dataWin->room.count) {
    uint32_t targetId = (3U << 24) | ((uint32_t)runner->currentRoomIndex & 0x00FFFFFFU);
    TagsChunk *tags = &runner->dataWin->tags;
    if (tags->assets != nullptr) {
      for (uint32_t i = 0; i < tags->assetCount; ++i) {
        if (tags->assets[i].assetId == targetId) {
          for (uint32_t t = 0; t < tags->assets[i].tagCount; ++t) {
            if (tags->assets[i].tags[t] != nullptr &&
                strcmp(tags->assets[i].tags[t], "No HUD") == 0) {
              res = true;
              break;
            }
          }
          break;
        }
      }
    }
  }
  cachedRunner = runner;
  cachedRoom = runner->currentRoomIndex;
  cachedResult = res;
  return RValue_makeBool(res);
}

typedef enum {
  PT19_PLX_XY = 0,          // x = camX * fx, y = camY * fy
  PT19_PLX_X_ONLY,          // x = camX * fx
  PT19_PLX_SECRET,          // x = secretSpeed, y = secretSpeed
  PT19_PLX_MED_CLOUDS,      // x = camX + secretSpeed, y = camY
  PT19_PLX_HORIZ_ONLY,      // x = camX * 0.25, y = camY - clamp(camY*0.15*(540/roomH), 0, sprH-540)
  PT19_PLX_FARCLAMP,        // x = camX - clamp(camX*fx*(960/roomW), 0, sprH-960), y = camY - clamp(camY*fx*(540/roomH), 0, sprH-540)
  PT19_PLX_FOREGROUND,      // x = camX * 0.25, y = roomH - sprH
} Pt19ParallaxKind;

typedef struct {
  const char *name;
  Pt19ParallaxKind kind;
  float fx;
  float fy;
} Pt19ParallaxDef;

static const Pt19ParallaxDef kPt19ParallaxDefs[] = {
  {"Backgrounds_1", PT19_PLX_XY, 0.25f, 0.25f},
  {"Backgrounds_2", PT19_PLX_XY, 0.15f, 0.15f},
  {"Backgrounds_3", PT19_PLX_XY, 0.05f, 0.05f},
  {"Backgrounds_still", PT19_PLX_XY, 1.0f, 1.0f},
  {"Backgrounds_Ground1", PT19_PLX_X_ONLY, 0.25f, 0.0f},
  {"Backgrounds_Ground2", PT19_PLX_X_ONLY, 0.25f, 0.0f},
  {"Parallax_1", PT19_PLX_XY, 0.65f, 1.0f},
  {"Parallax_2", PT19_PLX_XY, 0.25f, 1.0f},
  {"Backgrounds_sky", PT19_PLX_XY, 0.85f, 0.85f},
  {"Backgrounds_sky5", PT19_PLX_X_ONLY, 0.85f, 0.0f},
  {"Backgrounds_secret", PT19_PLX_SECRET, 0.0f, 0.0f},
  {"backgrounds_medievalclouds", PT19_PLX_MED_CLOUDS, 0.0f, 0.0f},
  {"BBackgrounds_1", PT19_PLX_XY, 0.25f, 0.25f},
  {"Still_BG1", PT19_PLX_XY, 0.25f, 1.0f},
  {"normalT_statue", PT19_PLX_XY, 0.5f, 0.85f},
  {"normalT_parrallax2_3", PT19_PLX_XY, 0.6f, 1.0f},
  {"normalT_parrallax2", PT19_PLX_XY, 0.7f, 1.0f},
  {"normalT_parrallax2_2", PT19_PLX_XY, 0.8f, 1.0f},
  {"normalT_parrallax1", PT19_PLX_XY, 1.0f, 1.0f},
  {"Backgrounds_horizontalonly", PT19_PLX_HORIZ_ONLY, 0.25f, 0.15f},
  {"Backgrounds_far", PT19_PLX_XY, 0.98f, 1.0f},
  {"Backgrounds_far2", PT19_PLX_XY, 0.98f, 0.98f},
  {"Backgrounds_far2_novertical", PT19_PLX_X_ONLY, 0.98f, 0.0f},
  {"Backgrounds_far3", PT19_PLX_X_ONLY, 0.75f, 0.0f},
  {"Backgrounds_far4", PT19_PLX_XY, 0.8f, 1.0f},
  {"Backgrounds_far5", PT19_PLX_XY, 0.98f, 0.8f},
  {"Moon", PT19_PLX_XY, 0.97f, 1.0f},
  {"Backgrounds_farclamp1", PT19_PLX_FARCLAMP, 0.95f, 0.95f},
  {"Backgrounds_farclamp2", PT19_PLX_FARCLAMP, 0.85f, 0.85f},
  {"plains_sky", PT19_PLX_XY, 0.7f, 1.0f},
  {"plains_middleground", PT19_PLX_XY, 0.35f, 1.0f},
  {"plains_foreground", PT19_PLX_XY, 0.15f, 1.0f},
  {"dragonlair_backgrounds2", PT19_PLX_XY, 0.98f, 1.0f},
  {"dragonlair_backgroundrain", PT19_PLX_XY, 1.0f, 1.0f},
  {"Backgrounds_foreground", PT19_PLX_FOREGROUND, 0.25f, 0.0f},
};

typedef struct {
  uint32_t layerId;
  uint8_t defIdx;
  float sprH;
} Pt19ParallaxActive;

static Runner *s_pt19PlxRunner = nullptr;
static int32_t s_pt19PlxRoom = -999;
static ptrdiff_t s_pt19PlxLayerCount = -1;
static Pt19ParallaxActive s_pt19PlxActive[36];
static int32_t s_pt19PlxActiveCount = 0;

static float pt19_layerBgSpriteHeight(Runner *runner, RuntimeLayer *layer) {
  if (runner == nullptr || runner->dataWin == nullptr || layer == nullptr) return 0.0f;
  ptrdiff_t elen = arrlen(layer->elements);
  for (ptrdiff_t i = 0; i < elen; ++i) {
    if (layer->elements[i].type == RuntimeLayerElementType_Background &&
        layer->elements[i].backgroundElement != nullptr) {
      int32_t sprId = layer->elements[i].backgroundElement->spriteIndex;
      if (sprId >= 0 && (uint32_t)sprId < runner->dataWin->sprt.count) {
        return (float)runner->dataWin->sprt.sprites[sprId].height;
      }
      return 0.0f;
    }
  }
  return 0.0f;
}

static inline float pt19_clampf(float v, float lo, float hi) {
  if (hi < lo) { float t = lo; lo = hi; hi = t; }
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static RuntimeLayer *pt19_findLayerByName(Runner *runner, const char *name) {
  if (runner == nullptr || name == nullptr) return nullptr;
  ptrdiff_t n = arrlen(runner->runtimeLayers);
  Room *room = runner->currentRoom;
  for (ptrdiff_t i = 0; i < n; ++i) {
    RuntimeLayer *rl = &runner->runtimeLayers[i];
    const char *lname = nullptr;
    if (rl->dynamic) {
      lname = rl->dynamicName;
    } else if (room != nullptr && (uint32_t)i < room->layerCount) {
      lname = room->layers[i].name;
    }
    if (lname != nullptr && strcmp(lname, name) == 0) {
      return rl;
    }
  }
  return nullptr;
}

static RValue builtin_pt19_scr_parrallax(VMContext *ctx, RValue *args,
                                         int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  bool stepSecret = (argCount >= 1 && args[0].type != RVALUE_UNDEFINED)
                        ? RValue_toBool(args[0])
                        : false;

  GMLCamera *cam = Runner_getCameraForView(runner, 0);
  float camX = (cam != nullptr) ? cam->viewX : 0.0f;
  float camY = (cam != nullptr) ? cam->viewY : 0.0f;

  float secretSpeed = (float)RValue_toReal(Instance_getSelfVar(inst, g_pt19.varSecretSpeed));
  if (stepSecret) {
    secretSpeed += 1.0f;
    Instance_setSelfVar(inst, g_pt19.varSecretSpeed, RValue_makeReal(secretSpeed));
  }

  ptrdiff_t curLayerCount = arrlen(runner->runtimeLayers);
  if (s_pt19PlxRunner != runner || s_pt19PlxRoom != runner->currentRoomIndex ||
      s_pt19PlxLayerCount != curLayerCount) {
    s_pt19PlxRunner = runner;
    s_pt19PlxRoom = runner->currentRoomIndex;
    s_pt19PlxLayerCount = curLayerCount;
    s_pt19PlxActiveCount = 0;
    const size_t nDefs = sizeof(kPt19ParallaxDefs) / sizeof(kPt19ParallaxDefs[0]);
    for (size_t i = 0; i < nDefs; ++i) {
      RuntimeLayer *rl = pt19_findLayerByName(runner, kPt19ParallaxDefs[i].name);
      if (rl != nullptr && s_pt19PlxActiveCount < 36) {
        s_pt19PlxActive[s_pt19PlxActiveCount].layerId = rl->id;
        s_pt19PlxActive[s_pt19PlxActiveCount].defIdx = (uint8_t)i;
        s_pt19PlxActive[s_pt19PlxActiveCount].sprH =
            (kPt19ParallaxDefs[i].kind >= PT19_PLX_HORIZ_ONLY)
                ? pt19_layerBgSpriteHeight(runner, rl)
                : 0.0f;
        s_pt19PlxActiveCount++;
      }
    }
  }

  float roomW = (runner->currentRoom != nullptr && runner->currentRoom->width > 0)
                    ? (float)runner->currentRoom->width
                    : 960.0f;
  float roomH = (runner->currentRoom != nullptr && runner->currentRoom->height > 0)
                    ? (float)runner->currentRoom->height
                    : 540.0f;

  for (int32_t i = 0; i < s_pt19PlxActiveCount; ++i) {
    RuntimeLayer *rl = Runner_findRuntimeLayerById(runner, (int32_t)s_pt19PlxActive[i].layerId);
    if (rl == nullptr) continue;
    const Pt19ParallaxDef *def = &kPt19ParallaxDefs[s_pt19PlxActive[i].defIdx];
    float sprH = s_pt19PlxActive[i].sprH;
    switch (def->kind) {
      case PT19_PLX_XY:
        rl->xOffset = camX * def->fx;
        rl->yOffset = camY * def->fy;
        break;
      case PT19_PLX_X_ONLY:
        rl->xOffset = camX * def->fx;
        break;
      case PT19_PLX_SECRET:
        rl->xOffset = secretSpeed;
        rl->yOffset = secretSpeed;
        break;
      case PT19_PLX_MED_CLOUDS:
        rl->xOffset = camX + secretSpeed;
        rl->yOffset = camY;
        break;
      case PT19_PLX_HORIZ_ONLY:
        rl->xOffset = camX * 0.25f;
        rl->yOffset = camY - pt19_clampf(camY * 0.15f * (540.0f / roomH), 0.0f, sprH - 540.0f);
        break;
      case PT19_PLX_FARCLAMP:
        rl->xOffset = camX - pt19_clampf(camX * def->fx * (960.0f / roomW), 0.0f, sprH - 960.0f);
        rl->yOffset = camY - pt19_clampf(camY * def->fy * (540.0f / roomH), 0.0f, sprH - 540.0f);
        break;
      case PT19_PLX_FOREGROUND:
        rl->xOffset = camX * 0.25f;
        rl->yOffset = roomH - sprH;
        break;
    }
  }
  return RValue_makeUndefined();
}

static Runner *s_pt19RatIdleRunner = nullptr;
static int32_t s_pt19RatIdleRoom = -1;
static int32_t s_pt19RatStoppedIds[32];
static int32_t s_pt19RatStoppedCount = 0;

static RValue builtin_pt19_obj_ratblock_Step_0(VMContext *ctx, RValue *args,
                                               int32_t argCount) {
  (void)args;
  (void)argCount;
  if (ctx == nullptr || ctx->runner == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;

  if (runner != s_pt19RatIdleRunner || runner->currentRoomIndex != s_pt19RatIdleRoom) {
    s_pt19RatIdleRunner = runner;
    s_pt19RatIdleRoom = runner->currentRoomIndex;
    s_pt19RatStoppedCount = 0;
  }

  bool shouldSniff = RValue_toBool(Instance_getSelfVar(inst, g_pt19.varShouldSniff));
  if (shouldSniff) {
    // Mark as active again so the next !shouldSniff frame stops the sniff sound once.
    for (int32_t i = 0; i < s_pt19RatStoppedCount; ++i) {
      if (s_pt19RatStoppedIds[i] == inst->instanceId) {
        s_pt19RatStoppedIds[i] = s_pt19RatStoppedIds[--s_pt19RatStoppedCount];
        break;
      }
    }
  } else {
    bool alreadyStopped = false;
    for (int32_t i = 0; i < s_pt19RatStoppedCount; ++i) {
      if (s_pt19RatStoppedIds[i] == inst->instanceId) {
        alreadyStopped = true;
        break;
      }
    }
    int32_t bumpSpr = RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varBumpSpr));
    bool hasMortProj = false;
    if (g_pt19.objMortProjectile >= 0 && runner->instancesByObject != nullptr &&
        (uint32_t)g_pt19.objMortProjectile < runner->dataWin->objt.count) {
      Instance **mp = runner->instancesByObject[g_pt19.objMortProjectile];
      for (ptrdiff_t i = 0; i < arrlen(mp); ++i) {
        if (mp[i] && mp[i]->active && !mp[i]->destroyed) {
          hasMortProj = true;
          break;
        }
      }
    }
    if (alreadyStopped && !hasMortProj && inst->spriteIndex != bumpSpr) {
      return RValue_makeUndefined();
    }
    if (!alreadyStopped && s_pt19RatStoppedCount < 32) {
      s_pt19RatStoppedIds[s_pt19RatStoppedCount++] = inst->instanceId;
    }
  }

  int32_t codeIdx = g_pt19.codeRatBlockStep0;
  if (codeIdx >= 0 && ctx->methodOverrides != nullptr) {
    BuiltinFunc saved = ctx->methodOverrides[codeIdx];
    ctx->methodOverrides[codeIdx] = nullptr;
    VM_executeCode(ctx, codeIdx);
    ctx->methodOverrides[codeIdx] = saved;
  }
  return RValue_makeUndefined();
}

// Fast native implementation + 4-entry LRU cache for gml_Script_string_wordwrap_width(str, width, brk, split).
// Called twice every frame by obj_npc (Mr. Incognito etc.); GML version is O(N^2) with string_copy per char.
typedef struct {
  int32_t fontId;
  int32_t maxWidth;
  bool split;
  char brk[16];
  char *input;
  char *output;
  uint32_t lastUse;
} Pt19WordwrapCacheEntry;

static Pt19WordwrapCacheEntry g_pt19WrapCache[4];
static uint32_t g_pt19WrapClock = 0;

static RValue builtin_pt19_string_wordwrap_width(VMContext *ctx, RValue *args,
                                                 int32_t argCount) {
  if (argCount < 4 || ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr) {
    return RValue_makeString("");
  }
  const char *inStr = (args[0].type == RVALUE_STRING && args[0].string != nullptr)
                          ? args[0].string
                          : "";
  double maxWidth = RValue_toReal(args[1]);
  const char *brk = "#";
  if (args[2].type == RVALUE_STRING && args[2].string != nullptr) {
    brk = args[2].string;
  }
  bool split = RValue_toBool(args[3]);
  Renderer *r = ctx->runner->renderer;
  int32_t fontId = r->drawFont;
  int32_t maxWi = (int32_t)llround(maxWidth);

  for (int i = 0; i < 4; ++i) {
    Pt19WordwrapCacheEntry *e = &g_pt19WrapCache[i];
    if (e->input != nullptr && e->fontId == fontId && e->maxWidth == maxWi &&
        e->split == split && strcmp(e->brk, brk) == 0 &&
        strcmp(e->input, inStr) == 0) {
      e->lastUse = ++g_pt19WrapClock;
      return RValue_makeOwnedString(safeStrdup(e->output));
    }
  }

  DataWin *dw = ctx->dataWin;
  Font *font = (fontId >= 0 && dw != nullptr && (uint32_t)fontId < dw->font.count)
                   ? &dw->font.fonts[fontId]
                   : nullptr;
  float scaleX = (font != nullptr && font->scaleX > 0.0f) ? font->scaleX : 1.0f;

  size_t inLen = strlen(inStr);
  size_t brkLen = strlen(brk);
  size_t outCap = inLen + 64;
  char *out = (char *)safeMalloc(outCap);
  size_t outLen = 0;

  size_t lineStart = 0;
  size_t cur = 0;
  ssize_t lastSpace = -1;

  while (cur < inLen) {
    size_t step = (size_t)pt19_utf8CharLen((unsigned char)inStr[cur]);
    size_t nextCur = (cur + step <= inLen) ? (cur + step) : inLen;
    // Measure current line prefix [lineStart .. nextCur)
    float w = 0.0f;
    if (font != nullptr) {
      w = TextUtils_measureLineWidth(font, inStr + lineStart,
                                     (int32_t)(nextCur - lineStart)) *
          scaleX;
    } else {
      w = (float)(nextCur - lineStart) * 8.0f;
    }

    if ((double)w > maxWidth) {
      if (lastSpace >= 0) {
        size_t chunkLen = (size_t)lastSpace - lineStart;
        if (outLen + chunkLen + brkLen + 1 > outCap) {
          outCap = (outLen + chunkLen + brkLen + 64) * 2;
          out = (char *)safeRealloc(out, outCap);
        }
        memcpy(out + outLen, inStr + lineStart, chunkLen);
        outLen += chunkLen;
        memcpy(out + outLen, brk, brkLen);
        outLen += brkLen;
        lineStart = (size_t)lastSpace + 1;
        cur = lineStart;
        lastSpace = -1;
        continue;
      } else if (split && cur > lineStart) {
        size_t chunkLen = cur - lineStart;
        if (outLen + chunkLen + brkLen + 1 > outCap) {
          outCap = (outLen + chunkLen + brkLen + 64) * 2;
          out = (char *)safeRealloc(out, outCap);
        }
        memcpy(out + outLen, inStr + lineStart, chunkLen);
        outLen += chunkLen;
        memcpy(out + outLen, brk, brkLen);
        outLen += brkLen;
        lineStart = cur;
        lastSpace = -1;
        continue;
      }
    }

    if (inStr[cur] == ' ') {
      lastSpace = (ssize_t)cur;
    }
    cur = nextCur;
  }

  if (lineStart < inLen) {
    size_t rem = inLen - lineStart;
    if (outLen + rem + 1 > outCap) {
      outCap = outLen + rem + 1;
      out = (char *)safeRealloc(out, outCap);
    }
    memcpy(out + outLen, inStr + lineStart, rem);
    outLen += rem;
  }
  out[outLen] = '\0';

  // Store in LRU cache
  int victim = 0;
  for (int i = 1; i < 4; ++i) {
    if (g_pt19WrapCache[i].input == nullptr ||
        g_pt19WrapCache[i].lastUse < g_pt19WrapCache[victim].lastUse) {
      victim = i;
    }
  }
  free(g_pt19WrapCache[victim].input);
  free(g_pt19WrapCache[victim].output);
  g_pt19WrapCache[victim].fontId = fontId;
  g_pt19WrapCache[victim].maxWidth = maxWi;
  g_pt19WrapCache[victim].split = split;
  snprintf(g_pt19WrapCache[victim].brk, sizeof(g_pt19WrapCache[victim].brk),
           "%s", brk);
  g_pt19WrapCache[victim].input = safeStrdup(inStr);
  g_pt19WrapCache[victim].output = safeStrdup(out);
  g_pt19WrapCache[victim].lastUse = ++g_pt19WrapClock;

  return RValue_makeOwnedString(out);
}

static RValue builtin_pt19_scr_collide_enemy(VMContext *ctx, RValue *args,
                                             int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || ctx->runner->spatialGrid == nullptr) {
    return (g_pt19.codeScrCollideEnemy >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeScrCollideEnemy, args, argCount)
               : RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;

  bool thrown = RValue_toBool(Instance_getSelfVar(caller, g_pt19.varThrown));
  bool parried = RValue_toBool(Instance_getSelfVar(caller, g_pt19.varParried));
  int64_t pummelled =
      RValue_toInt64(Instance_getSelfVar(caller, g_pt19.varPummelled));
  int64_t state = RValue_toInt64(Instance_getSelfVar(caller, g_pt19.varState));
  if (thrown || parried || pummelled != -4 || state == 104) {
    return (g_pt19.codeScrCollideEnemy >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeScrCollideEnemy, args, argCount)
               : RValue_makeUndefined();
  }

  pt19_syncSpatialGridIfNeeded(runner, caller);

  float origX = caller->x;
  float origY = caller->y;
  bool grounded = false;
  double vsp = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varVsp));
  double hsp = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varHsp));
  double grav = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varGrav));
  bool killed = RValue_toBool(Instance_getSelfVar(caller, g_pt19.varKilled));
  double hp = RValue_toReal(Instance_getSelfVar(caller, g_pt19.varHp));

  // Vertical movement
  double vy = vsp;
  int32_t vSteps = (int32_t)ceil(fabs(vy));
  for (int32_t i = 0; i < vSteps; ++i) {
    double v = vy;
    if (v < -1.0) v = -1.0;
    else if (v > 1.0) v = 1.0;
    if (!pt19_scr_solid_at(runner, caller, caller->x, (float)(caller->y + v))) {
      caller->y = (float)(caller->y + v);
      vy -= v;
    } else {
      if (hp <= 0.0) killed = true;
      vsp = 0.0;
      break;
    }
  }

  // Horizontal movement with slope snap (exact 0.25 precision up to 2.75 / down to 3.0)
  double vx = hsp;
  int32_t hSteps = (int32_t)ceil(fabs(vx));
  for (int32_t i = 0; i < hSteps; ++i) {
    double v = vx;
    if (v < -1.0) v = -1.0;
    else if (v > 1.0) v = 1.0;
    bool cDefault =
        pt19_scr_solid_at(runner, caller, (float)(caller->x + v), caller->y);
    bool skipCollision = false;
    const double snapPrecision = 0.25;
    const double maxSnapUp = 2.75;
    const double maxSnapDown = 3.0;
    double snap = 0.0;
    float ogY = caller->y;
    if (cDefault) {
      while (pt19_scr_solid_at(runner, caller, (float)(caller->x + v), caller->y)) {
        skipCollision = true;
        caller->y = (float)(caller->y - snapPrecision);
        snap += snapPrecision;
        if (snap > maxSnapUp) {
          skipCollision = false;
          caller->y = ogY;
          break;
        }
      }
    } else {
      skipCollision = true;
      while (!pt19_scr_solid_at(runner, caller, (float)(caller->x + v),
                                (float)(caller->y + snapPrecision))) {
        caller->y = (float)(caller->y + snapPrecision);
        snap += snapPrecision;
        if (snap > maxSnapDown) {
          caller->y = ogY;
          break;
        }
      }
    }
    if (skipCollision) {
      caller->x = (float)(caller->x + v);
      vx -= v;
    } else {
      if (hp <= 0.0) killed = true;
      hsp = 0.0;
      break;
    }
  }

  if (vsp < 10.0) {
    vsp += grav;
  }
  grounded = grounded ||
             pt19_scr_solid_at(runner, caller, caller->x, caller->y + 1.0f);

  if (caller->x != origX || caller->y != origY) {
    SpatialGrid_markInstanceAsDirty(runner->spatialGrid, caller);
  }
  Instance_setSelfVar(caller, g_pt19.varGrounded, RValue_makeBool(grounded));
  Instance_setSelfVar(caller, g_pt19.varVsp, RValue_makeReal(vsp));
  Instance_setSelfVar(caller, g_pt19.varHsp, RValue_makeReal(hsp));
  Instance_setSelfVar(caller, g_pt19.varKilled, RValue_makeBool(killed));
  return RValue_makeUndefined();
}

static RValue builtin_pt19_pal_swap_set(VMContext *ctx, RValue *args,
                                        int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || argCount < 2) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Renderer *r = runner->renderer;
  DataWin *dw = ctx->dataWin;
  if (g_pt19.shdPalSwapper < 0 || g_pt19.shdPalPremultiply < 0) {
    return RValue_makeUndefined();
  }
  if (g_pt19.palUniformRunner != runner) {
    g_pt19.palUniformRunner = runner;
    g_pt19.uPalNTexel = r->vtable->shaderGetUniform(r, g_pt19.shdPalSwapper, "texel_size");
    g_pt19.uPalNUVs = r->vtable->shaderGetUniform(r, g_pt19.shdPalSwapper, "palette_UVs");
    g_pt19.uPalNIndex = r->vtable->shaderGetUniform(r, g_pt19.shdPalSwapper, "palette_index");
    g_pt19.uPalNTexture = r->vtable->shaderGetSamplerIndex(r, g_pt19.shdPalSwapper, "palette_texture");
    g_pt19.uPalPMTexel = r->vtable->shaderGetUniform(r, g_pt19.shdPalPremultiply, "texel_size");
    g_pt19.uPalPMUVs = r->vtable->shaderGetUniform(r, g_pt19.shdPalPremultiply, "palette_UVs");
    g_pt19.uPalPMIndex = r->vtable->shaderGetUniform(r, g_pt19.shdPalPremultiply, "palette_index");
    g_pt19.uPalPMTexture = r->vtable->shaderGetSamplerIndex(r, g_pt19.shdPalPremultiply, "palette_texture");
  }

  int32_t curTarget = Runner_surfaceGetTarget(runner);
  int32_t guiSurf = -2;
  if (g_pt19.objDrawController >= 0 && runner->instancesByObject != nullptr &&
      (uint32_t)g_pt19.objDrawController < dw->objt.count) {
    Instance **dcList = runner->instancesByObject[g_pt19.objDrawController];
    ptrdiff_t dcLen = arrlen(dcList);
    for (ptrdiff_t i = 0; i < dcLen; ++i) {
      if (dcList[i] != nullptr && dcList[i]->active && !dcList[i]->destroyed) {
        guiSurf = RValue_toInt32(Instance_getSelfVar(dcList[i], g_pt19.varGuiSurf));
        break;
      }
    }
  }
  bool usePremul = (curTarget == guiSurf && curTarget >= 0);
  int32_t palAsset = RValue_toInt32(args[0]);
  float palIdx = (float)RValue_toReal(args[1]);
  bool isSurf = (argCount >= 3) ? RValue_toBool(args[2]) : false;

  // When drawing directly (not into premultiplied guisurf) with palette index 0,
  // shd_pal_swapper is an identity pass-through. Skip binding the shader and
  // palette texture to avoid breaking the active sprite batch.
  if (!usePremul && palIdx < 0.5f) {
    if (r->currentShader >= 0) {
      r->vtable->gpuResetShader(r);
    }
    return RValue_makeUndefined();
  }

  int32_t shd = usePremul ? g_pt19.shdPalPremultiply : g_pt19.shdPalSwapper;
  int32_t uTexel = usePremul ? g_pt19.uPalPMTexel : g_pt19.uPalNTexel;
  int32_t uUVs = usePremul ? g_pt19.uPalPMUVs : g_pt19.uPalNUVs;
  int32_t uIdx = usePremul ? g_pt19.uPalPMIndex : g_pt19.uPalNIndex;
  int32_t uTex = usePremul ? g_pt19.uPalPMTexture : g_pt19.uPalNTexture;

  r->vtable->gpuSetShader(r, shd);

  if (!isSurf) {
    if (palAsset < 0 || (uint32_t)palAsset >= dw->sprt.count)
      return RValue_makeUndefined();
    Sprite *spr = &dw->sprt.sprites[palAsset];
    if (spr->textureCount == 0 || spr->tpagIndices == nullptr)
      return RValue_makeUndefined();
    int32_t tpagIdx = spr->tpagIndices[0];
    if (tpagIdx < 0)
      return RValue_makeUndefined();
    uint32_t tex = r->vtable->spriteGetTexture(r, tpagIdx);
    r->vtable->textureSetStage(r, uTex, tex);
    float tx = r->vtable->textureGetTexelWidth(r, tex);
    float ty = r->vtable->textureGetTexelHeight(r, tex);
    float hx = tx * 0.5f;
    float hy = ty * 0.5f;
    float uvs[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    r->vtable->textureGetUVs(r, tex, uvs);
    r->vtable->shaderSetUniformF(r, uTexel, 2, tx, ty, 0.0f, 0.0f);
    r->vtable->shaderSetUniformF(r, uUVs, 4, uvs[0] + hx, uvs[1] + hy,
                                 uvs[2] + hx, uvs[3] + hy);
    r->vtable->shaderSetUniformF(r, uIdx, 1, palIdx, 0.0f, 0.0f, 0.0f);
  } else {
    uint32_t tex = r->vtable->surfaceGetTexture(r, palAsset);
    r->vtable->textureSetStage(r, uTex, tex);
    float tx = r->vtable->textureGetTexelWidth(r, tex);
    float ty = r->vtable->textureGetTexelHeight(r, tex);
    float hx = tx * 0.5f;
    float hy = ty * 0.5f;
    r->vtable->shaderSetUniformF(r, uTexel, 2, tx, ty, 0.0f, 0.0f);
    r->vtable->shaderSetUniformF(r, uUVs, 4, hx, hy, 1.0f + hx, 1.0f + hy);
    r->vtable->shaderSetUniformF(r, uIdx, 1, palIdx, 0.0f, 0.0f, 0.0f);
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_scr_solid_player(VMContext *ctx, RValue *args,
                                            int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 2) {
    return RValue_makeInt32(0);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  if (runner->spatialGrid == nullptr)
    return RValue_makeInt32(0);

  pt19_syncSpatialGridIfNeeded(runner, caller);

  float oldX = caller->x;
  float oldY = caller->y;
  float testX = (float)RValue_toReal(args[0]);
  float testY = (float)RValue_toReal(args[1]);
  bool movingDown = (testY > oldY);

  RValue stateVal = Instance_getSelfVar(caller, g_pt19.varState);
  int64_t state = (stateVal.type != RVALUE_UNDEFINED) ? RValue_toInt64(stateVal)
                                                      : -1;

  bool checkPlatform = movingDown && (state != 37);
  bool checkInfestedWater = false;
  if (checkPlatform) {
    if (state == 66) {
      checkInfestedWater = true;
    } else {
      RValue spr3 = Instance_getSelfVar(caller, g_pt19.varSprMachSlideBoost3);
      RValue spr3e =
          Instance_getSelfVar(caller, g_pt19.varSprMachSlideBoost3End);
      if ((spr3.type != RVALUE_UNDEFINED &&
           caller->spriteIndex == RValue_toInt32(spr3)) ||
          (spr3e.type != RVALUE_UNDEFINED &&
           caller->spriteIndex == RValue_toInt32(spr3e))) {
        checkInfestedWater = true;
      }
    }
  }
  bool checkGrindSlope = (state == 27);
  bool checkGrindRail = (state == 27) && movingDown;

  caller->x = testX;
  caller->y = testY;
  InstanceBBox callerBBox = Collision_computeBBox(runner, caller);
  if (!callerBBox.valid) {
    caller->x = oldX;
    caller->y = oldY;
    return RValue_makeInt32(0);
  }

  DataWin *dw = runner->dataWin;
  SpatialGridQuery query = SpatialGrid_prepareQuery(
      runner, callerBBox.left, callerBBox.top, callerBBox.right,
      callerBBox.bottom, INSTANCE_ALL);

  bool collided = false;
  for (int32_t gx = query.range.minGridX;
       gx <= query.range.maxGridX && !collided; ++gx) {
    for (int32_t gy = query.range.minGridY;
         gy <= query.range.maxGridY && !collided; ++gy) {
      Instance **cell =
          runner->spatialGrid
              ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
      int32_t cellLen = (int32_t)arrlen(cell);
      for (int32_t ci = 0; ci < cellLen; ++ci) {
        Instance *other = cell[ci];
        if (!other->active || other->destroyed || other == caller)
          continue;
        if (other->lastCollisionQueryId == query.queryId)
          continue;
        other->lastCollisionQueryId = query.queryId;

        int32_t obj = other->objectIndex;
        int kind = 0; // 1=solid, 2=slope, 3=one-way platform
        if (obj == g_pt19.objSolid ||
            VM_isObjectOrDescendant(dw, obj, g_pt19.objSolid)) {
          kind = 1;
        } else if (obj == g_pt19.objSlope ||
                   VM_isObjectOrDescendant(dw, obj, g_pt19.objSlope)) {
          kind = 2;
        } else if (checkPlatform &&
                   (obj == g_pt19.objPlatform ||
                    VM_isObjectOrDescendant(dw, obj, g_pt19.objPlatform))) {
          kind = 3;
        } else if (checkInfestedWater &&
                   (obj == g_pt19.objInfestedWater ||
                    VM_isObjectOrDescendant(dw, obj,
                                            g_pt19.objInfestedWater))) {
          kind = 3;
        } else if (checkGrindSlope &&
                   (obj == g_pt19.objGrindRailSlope ||
                    VM_isObjectOrDescendant(dw, obj,
                                            g_pt19.objGrindRailSlope))) {
          kind = 2;
        } else if (checkGrindRail &&
                   (obj == g_pt19.objGrindRail ||
                    VM_isObjectOrDescendant(dw, obj, g_pt19.objGrindRail))) {
          kind = 3;
        } else {
          continue;
        }

        InstanceBBox otherBBox = Collision_computeBBox(runner, other);
        if (!otherBBox.valid)
          continue;
        if (!Collision_instancesOverlapPrecise(runner, caller, other,
                                               callerBBox, otherBBox))
          continue;

        if (kind == 1) {
          collided = true;
          break;
        } else if (kind == 3) {
          if (pt19_checkOneWayAt(runner, caller, other, otherBBox, testX, oldY,
                                 testY)) {
            collided = true;
            break;
          }
        } else {
          if (pt19_slopeFormula(runner, callerBBox, other, otherBBox)) {
            collided = true;
            break;
          }
        }
      }
    }
  }

  caller->x = oldX;
  caller->y = oldY;
  return RValue_makeInt32(collided ? 1 : 0);
}

static RValue builtin_pt19_check_slope_player(VMContext *ctx, RValue *args,
                                              int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || argCount < 1) {
    return RValue_makeInt32(0);
  }
  Runner *runner = ctx->runner;
  Instance *caller = ctx->currentInstance;
  if (runner->spatialGrid == nullptr)
    return RValue_makeInt32(0);

  int32_t slopeObj = RValue_toInt32(args[0]);
  float oldX = caller->x;
  float oldY = caller->y;
  float testX = (argCount >= 2 && args[1].type != RVALUE_UNDEFINED)
                    ? (float)RValue_toReal(args[1])
                    : oldX;
  float testY = (argCount >= 3 && args[2].type != RVALUE_UNDEFINED)
                    ? (float)RValue_toReal(args[2])
                    : oldY;

  pt19_syncSpatialGridIfNeeded(runner, caller);

  // GML first checks if (!place_meeting(x, y, arg0)) return;
  InstanceBBox curBBox = Collision_computeBBox(runner, caller);
  if (!curBBox.valid)
    return RValue_makeUndefined();

  DataWin *dw = runner->dataWin;
  bool anyAtCurrent = false;
  {
    SpatialGridQuery q0 = SpatialGrid_prepareQuery(
        runner, curBBox.left, curBBox.top, curBBox.right, curBBox.bottom,
        slopeObj);
    for (int32_t gx = q0.range.minGridX;
         gx <= q0.range.maxGridX && !anyAtCurrent; ++gx) {
      for (int32_t gy = q0.range.minGridY;
           gy <= q0.range.maxGridY && !anyAtCurrent; ++gy) {
        Instance **cell =
            runner->spatialGrid
                ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
        int32_t cellLen = (int32_t)arrlen(cell);
        for (int32_t ci = 0; ci < cellLen; ++ci) {
          Instance *other = cell[ci];
          if (!other->active || other->destroyed || other == caller)
            continue;
          if (other->lastCollisionQueryId == q0.queryId)
            continue;
          other->lastCollisionQueryId = q0.queryId;
          if (other->objectIndex != slopeObj &&
              !VM_isObjectOrDescendant(dw, other->objectIndex, slopeObj))
            continue;
          InstanceBBox ob = Collision_computeBBox(runner, other);
          if (ob.valid && Collision_instancesOverlapPrecise(
                              runner, caller, other, curBBox, ob)) {
            anyAtCurrent = true;
            break;
          }
        }
      }
    }
  }
  if (!anyAtCurrent)
    return RValue_makeUndefined();

  // Now check slopes at (testX, testY) using caller's bbox at (oldX, oldY)
  // Note: in GML check_slope_player, instance_place_list(testX, testY, arg0)
  // finds slopes overlapping at (testX, testY), then tests other.bbox_bottom
  // (which is caller at oldX, oldY!) against slope formula.
  caller->x = testX;
  caller->y = testY;
  InstanceBBox testBBox = Collision_computeBBox(runner, caller);
  bool hit = false;
  if (testBBox.valid) {
    SpatialGridQuery q1 = SpatialGrid_prepareQuery(
        runner, testBBox.left, testBBox.top, testBBox.right, testBBox.bottom,
        slopeObj);
    for (int32_t gx = q1.range.minGridX; gx <= q1.range.maxGridX && !hit;
         ++gx) {
      for (int32_t gy = q1.range.minGridY; gy <= q1.range.maxGridY && !hit;
           ++gy) {
        Instance **cell =
            runner->spatialGrid
                ->grid[SpatialGrid_cellIndex(runner->spatialGrid, gx, gy)];
        int32_t cellLen = (int32_t)arrlen(cell);
        for (int32_t ci = 0; ci < cellLen; ++ci) {
          Instance *other = cell[ci];
          if (!other->active || other->destroyed || other == caller)
            continue;
          if (other->lastCollisionQueryId == q1.queryId)
            continue;
          other->lastCollisionQueryId = q1.queryId;
          if (other->objectIndex != slopeObj &&
              !VM_isObjectOrDescendant(dw, other->objectIndex, slopeObj))
            continue;
          InstanceBBox ob = Collision_computeBBox(runner, other);
          if (ob.valid && Collision_instancesOverlapPrecise(
                              runner, caller, other, testBBox, ob)) {
            if (pt19_slopeFormula(runner, curBBox, other, ob)) {
              hit = true;
              break;
            }
          }
        }
      }
    }
  }
  caller->x = oldX;
  caller->y = oldY;
  return RValue_makeInt32(hit ? 1 : 0);
}

// --- Native C Juju Adams Input 7.0 fast-paths ---

static Instance *pt19_getInputGlobal(VMContext *ctx) {
  if (g_pt19.inputGlobalVm == ctx && g_pt19.inputGlobalStruct != nullptr) {
    return g_pt19.inputGlobalStruct;
  }
  if (g_pt19.codeInputGlobal < 0)
    return nullptr;
  RValue res = VM_callCodeIndex(ctx, g_pt19.codeInputGlobal, nullptr, 0);
  if (res.type == RVALUE_STRUCT && res.structInst != nullptr) {
    g_pt19.inputGlobalVm = ctx;
    g_pt19.inputGlobalStruct = res.structInst;
    return res.structInst;
  }
  return nullptr;
}

static inline int32_t pt19_varIdForIntKey(VMContext *ctx, int32_t key) {
  if (key >= 32768 && key < 32832) {
    int32_t cached = g_pt19.gmConstVarIds[key - 32768];
    if (cached >= 0)
      return cached;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", key);
    cached = VM_getOrAllocateVarID(ctx, buf);
    g_pt19.gmConstVarIds[key - 32768] = cached;
    return cached;
  }
  char buf[24];
  snprintf(buf, sizeof(buf), "%d", key);
  return VM_getOrAllocateVarID(ctx, buf);
}

static inline RValue pt19_structGetByName(VMContext *ctx, Instance *st,
                                          const char *name) {
  if (st == nullptr || name == nullptr)
    return RValue_makeUndefined();
  ptrdiff_t slot = shgeti(ctx->varNameMap, (char *)name);
  if (slot < 0)
    return RValue_makeUndefined();
  return Instance_getSelfVar(st, ctx->varNameMap[slot].value);
}

static RValue builtin_pt19_input_gamepad_is_connected(VMContext *ctx,
                                                      RValue *args,
                                                      int32_t argCount) {
  if (ctx == nullptr || argCount < 1 || args[0].type == RVALUE_UNDEFINED)
    return RValue_makeBool(false);
  int32_t idx = RValue_toInt32(args[0]);
  if (idx < 0)
    return RValue_makeBool(false);
  Instance *ig = pt19_getInputGlobal(ctx);
  if (ig == nullptr)
    return RValue_makeBool(false);
  RValue arrVal = Instance_getSelfVar(ig, g_pt19.varGamepadConnsInternal);
  if (arrVal.type != RVALUE_ARRAY || arrVal.array == nullptr)
    return RValue_makeBool(false);
  int32_t len = pt19_arrayLen(arrVal.array);
  if (idx >= len)
    return RValue_makeBool(false);
  return RValue_makeBool(RValue_toBool(pt19_arrayGet(arrVal.array, idx)));
}

static bool pt19_inputCheckSingle(VMContext *ctx, Instance *ig,
                                  Instance *verbDict, RValue verbArg,
                                  double bufferDur, int mode) {
  // mode: 0 = held (input_check), 1 = pressed, 2 = released
  if (verbArg.type == RVALUE_INT32 || verbArg.type == RVALUE_REAL ||
      verbArg.type == RVALUE_INT64) {
    if (RValue_toInt32(verbArg) == -3) {
      RValue basicArr = Instance_getSelfVar(ig, g_pt19.varBasicVerbArray);
      if (basicArr.type != RVALUE_ARRAY || basicArr.array == nullptr)
        return false;
      int32_t n = pt19_arrayLen(basicArr.array);
      for (int32_t i = 0; i < n; ++i) {
        if (pt19_inputCheckSingle(ctx, ig, verbDict,
                                  pt19_arrayGet(basicArr.array, i), bufferDur,
                                  mode))
          return true;
      }
      return false;
    }
  }
  if (verbArg.type == RVALUE_ARRAY && verbArg.array != nullptr) {
    int32_t n = pt19_arrayLen(verbArg.array);
    for (int32_t i = 0; i < n; ++i) {
      if (pt19_inputCheckSingle(ctx, ig, verbDict,
                                pt19_arrayGet(verbArg.array, i), bufferDur,
                                mode))
        return true;
    }
    return false;
  }
  if (verbArg.type != RVALUE_STRING || verbArg.string == nullptr)
    return false;
  RValue vsVal = pt19_structGetByName(ctx, verbDict, verbArg.string);
  if (vsVal.type != RVALUE_STRUCT || vsVal.structInst == nullptr)
    return false;
  Instance *vs = vsVal.structInst;
  if (RValue_toBool(Instance_getSelfVar(vs, g_pt19.varInactive)))
    return false;

  if (bufferDur <= 0.0) {
    if (mode == 0) {
      return RValue_toBool(Instance_getSelfVar(vs, g_pt19.varHeld));
    }
    if (RValue_toBool(Instance_getSelfVar(ig, g_pt19.varCleared)))
      return false;
    int32_t field = (mode == 1) ? g_pt19.varPress : g_pt19.varRelease;
    return RValue_toBool(Instance_getSelfVar(vs, field));
  }
  int32_t timeField = (mode == 0)
                          ? g_pt19.varHeldTime
                          : ((mode == 1) ? g_pt19.varPressTime
                                         : g_pt19.varReleaseTime);
  double tVal = RValue_toReal(Instance_getSelfVar(vs, timeField));
  if (tVal < 0.0 || g_pt19.codeInputGetTime < 0)
    return false;
  double now = RValue_toReal(
      VM_callCodeIndex(ctx, g_pt19.codeInputGetTime, nullptr, 0));
  return (now - tVal) <= bufferDur;
}

static RValue pt19_inputCheckCommon(VMContext *ctx, RValue *args,
                                    int32_t argCount, int mode) {
  if (ctx == nullptr || argCount < 1)
    return RValue_makeBool(false);
  int32_t playerIdx =
      (argCount >= 2 && args[1].type != RVALUE_UNDEFINED)
          ? RValue_toInt32(args[1])
          : 0;
  double bufferDur =
      (argCount >= 3 && args[2].type != RVALUE_UNDEFINED)
          ? RValue_toReal(args[2])
          : 0.0;
  if (playerIdx != 0)
    return RValue_makeUndefined();
  Instance *ig = pt19_getInputGlobal(ctx);
  if (ig == nullptr)
    return RValue_makeBool(false);
  RValue playersVal = Instance_getSelfVar(ig, g_pt19.varPlayers);
  if (playersVal.type != RVALUE_ARRAY || playersVal.array == nullptr ||
      pt19_arrayLen(playersVal.array) <= 0)
    return RValue_makeBool(false);
  RValue p0Val = pt19_arrayGet(playersVal.array, 0);
  if (p0Val.type != RVALUE_STRUCT || p0Val.structInst == nullptr)
    return RValue_makeBool(false);
  RValue vdVal = Instance_getSelfVar(p0Val.structInst, g_pt19.varVerbStateDict);
  if (vdVal.type != RVALUE_STRUCT || vdVal.structInst == nullptr)
    return RValue_makeBool(false);
  return RValue_makeBool(
      pt19_inputCheckSingle(ctx, ig, vdVal.structInst, args[0], bufferDur, mode));
}

static RValue builtin_pt19_input_check(VMContext *ctx, RValue *args,
                                       int32_t argCount) {
  return pt19_inputCheckCommon(ctx, args, argCount, 0);
}

static RValue builtin_pt19_input_check_pressed(VMContext *ctx, RValue *args,
                                               int32_t argCount) {
  return pt19_inputCheckCommon(ctx, args, argCount, 1);
}

static RValue builtin_pt19_input_check_released(VMContext *ctx, RValue *args,
                                                int32_t argCount) {
  return pt19_inputCheckCommon(ctx, args, argCount, 2);
}

static RValue builtin_pt19_input_hotswap_tick(VMContext *ctx, RValue *args,
                                              int32_t argCount) {
  if (ctx != nullptr && ctx->runner != nullptr && g_pt19.codeInputHotswapTick >= 0) {
    Instance *ig = pt19_getInputGlobal(ctx);
    if (ig != nullptr) {
      RValue playersVal = Instance_getSelfVar(ig, g_pt19.varPlayers);
      if (playersVal.type == RVALUE_ARRAY && playersVal.array != nullptr &&
          pt19_arrayLen(playersVal.array) > 0) {
        RValue p0Val = pt19_arrayGet(playersVal.array, 0);
        if (p0Val.type == RVALUE_STRUCT && p0Val.structInst != nullptr) {
          RValue profName =
              Instance_getSelfVar(p0Val.structInst, g_pt19.varProfileName);
          if (profName.type == RVALUE_STRING && profName.string != nullptr &&
              strcmp(profName.string, "gamepad") == 0) {
            // Shrink Input 7.0's __gamepads array from 12 slots down to 1
            // (Vita only has slot 0), cutting 11 empty iterations/frame from
            // __input_system_tick!
            RValue gpsVal = Instance_getSelfVar(ig, g_pt19.varGamepads);
            if (gpsVal.type == RVALUE_ARRAY && gpsVal.array != nullptr &&
                gpsVal.array->type == GML_MODERN_ARRAY &&
                gpsVal.array->modern.length > 1) {
              for (int32_t gi = 1; gi < gpsVal.array->modern.length; ++gi) {
                RValue_free(&gpsVal.array->modern.data[gi]);
              }
              gpsVal.array->modern.length = 1;
            }
            // Player 0 is already on gamepad. Skip expensive per-frame hotswap
            // scanning unless a real keyboard key is pressed.
#if defined(PLATFORM_VITA)
            return RValue_makeUndefined();
#else
            bool anyKey = ctx->runner->keyboard != nullptr &&
                          RunnerKeyboard_check(ctx->runner->keyboard, VK_ANYKEY);
            if (!anyKey) {
              return RValue_makeUndefined();
            }
#endif
          } else if (g_pt19.codeInputSourceSet >= 0) {
            // Force gamepad mode immediately once gamepad 0 is discovered,
            // so even the Disclaimer screen shows PlayStation icons instead of "Z".
            RValue gpsVal = Instance_getSelfVar(ig, g_pt19.varGamepads);
            RValue srcGpsVal = Instance_getSelfVar(ig, g_pt19.varSourceGamepad);
            if (gpsVal.type == RVALUE_ARRAY && gpsVal.array != nullptr &&
                pt19_arrayLen(gpsVal.array) > 0 &&
                srcGpsVal.type == RVALUE_ARRAY && srcGpsVal.array != nullptr &&
                pt19_arrayLen(srcGpsVal.array) > 0) {
              RValue gp0 = pt19_arrayGet(gpsVal.array, 0);
              RValue src0 = pt19_arrayGet(srcGpsVal.array, 0);
              if (gp0.type == RVALUE_STRUCT && gp0.structInst != nullptr &&
                  src0.type == RVALUE_STRUCT && src0.structInst != nullptr) {
                // Report PlayStation ("ps4") icon set while keeping XInput button mapping
                Instance_setSelfVar(gp0.structInst, g_pt19.varSimpleType,
                                    RValue_makeOwnedString(safeStrdup("ps4")));
                Instance_setSelfVar(gp0.structInst, g_pt19.varRawType,
                                    RValue_makeOwnedString(safeStrdup("CommunityPS4")));
                RValue setArgs[3];
                setArgs[0] = src0;
                setArgs[1] = RValue_makeReal(0.0);
                setArgs[2] = RValue_makeBool(true);
                VM_callCodeIndex(ctx, g_pt19.codeInputSourceSet, setArgs, 3);
                if (g_pt19.codeInputGamepadTypeOverrideSet >= 0) {
                  RValue curOv = Instance_getSelfVar(
                      p0Val.structInst, g_pt19.varGamepadTypeOverride);
                  if (curOv.type == RVALUE_UNDEFINED) {
                    RValue ovArgs[2];
                    ovArgs[0] = RValue_makeString("ps4");
                    ovArgs[1] = RValue_makeReal(0.0);
                    VM_callCodeIndex(ctx, g_pt19.codeInputGamepadTypeOverrideSet,
                                     ovArgs, 2);
                  }
                }
                return RValue_makeUndefined();
              }
            }
          }
        }
      }
    }
    return VM_callCodeIndex(ctx, g_pt19.codeInputHotswapTick, args, argCount);
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_input_player_tick_sources(VMContext *ctx,
                                                     RValue *args,
                                                     int32_t argCount) {
  if (ctx == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Instance *player = ctx->currentInstance;
  Instance *ig = pt19_getInputGlobal(ctx);
  if (ig == nullptr) {
    return (g_pt19.codeInputPlayerTickSources >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                                  argCount)
               : RValue_makeUndefined();
  }

  RValue profNameVal = Instance_getSelfVar(player, g_pt19.varProfileName);
  if (profNameVal.type != RVALUE_STRING || profNameVal.string == nullptr ||
      strcmp(profNameVal.string, "gamepad") != 0) {
    return (g_pt19.codeInputPlayerTickSources >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                                  argCount)
               : RValue_makeUndefined();
  }

  RValue profilesDictVal = Instance_getSelfVar(player, g_pt19.varProfilesDict);
  RValue verbDictVal = Instance_getSelfVar(player, g_pt19.varVerbStateDict);
  RValue sourceArrVal = Instance_getSelfVar(player, g_pt19.varSourceArray);
  RValue basicVerbArrVal = Instance_getSelfVar(ig, g_pt19.varBasicVerbArray);
  RValue connsArrVal = Instance_getSelfVar(ig, g_pt19.varGamepadConnsInternal);
  RValue gamepadsArrVal = Instance_getSelfVar(ig, g_pt19.varGamepads);
  if (profilesDictVal.type != RVALUE_STRUCT || profilesDictVal.structInst == nullptr ||
      verbDictVal.type != RVALUE_STRUCT || verbDictVal.structInst == nullptr ||
      sourceArrVal.type != RVALUE_ARRAY || sourceArrVal.array == nullptr ||
      basicVerbArrVal.type != RVALUE_ARRAY || basicVerbArrVal.array == nullptr ||
      connsArrVal.type != RVALUE_ARRAY || connsArrVal.array == nullptr ||
      gamepadsArrVal.type != RVALUE_ARRAY || gamepadsArrVal.array == nullptr) {
    return (g_pt19.codeInputPlayerTickSources >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                                  argCount)
               : RValue_makeUndefined();
  }

  RValue curProfVal =
      pt19_structGetByName(ctx, profilesDictVal.structInst, profNameVal.string);
  if (curProfVal.type != RVALUE_STRUCT || curProfVal.structInst == nullptr) {
    return (g_pt19.codeInputPlayerTickSources >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                                  argCount)
               : RValue_makeUndefined();
  }

  // Verify all sources are gamepad (sourceType == 2) and axis thresholds exist
  // for this player; otherwise fall back cleanly to GML.
  int32_t srcLen = pt19_arrayLen(sourceArrVal.array);
  for (int32_t s = 0; s < srcLen; ++s) {
    RValue sVal = pt19_arrayGet(sourceArrVal.array, s);
    if (sVal.type != RVALUE_STRUCT || sVal.structInst == nullptr)
      return VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                              argCount);
    int64_t sType =
        RValue_toInt64(Instance_getSelfVar(sVal.structInst, g_pt19.varSource));
    if (sType != 2) {
      return VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources, args,
                              argCount);
    }
  }

  RValue axisDictVal =
      Instance_getSelfVar(player, g_pt19.varAxisThresholdsDict);
  Instance *axisDict =
      (axisDictVal.type == RVALUE_STRUCT) ? axisDictVal.structInst : nullptr;
  bool inputAllowed =
      RValue_toBool(Instance_getSelfVar(ig, g_pt19.varGameInputAllowed));
  bool isMultidevice =
      (RValue_toInt64(Instance_getSelfVar(ig, g_pt19.varSourceMode)) == 4) &&
      (RValue_toInt32(Instance_getSelfVar(player, g_pt19.varIndex)) == 0);
  int32_t connsLen = pt19_arrayLen(connsArrVal.array);
  int32_t gamepadsLen = pt19_arrayLen(gamepadsArrVal.array);
  int32_t verbCount = pt19_arrayLen(basicVerbArrVal.array);

  for (int32_t v = 0; v < verbCount; ++v) {
    RValue verbNameVal = pt19_arrayGet(basicVerbArrVal.array, v);
    if (verbNameVal.type != RVALUE_STRING || verbNameVal.string == nullptr)
      continue;
    RValue vsVal =
        pt19_structGetByName(ctx, verbDictVal.structInst, verbNameVal.string);
    if (vsVal.type != RVALUE_STRUCT || vsVal.structInst == nullptr)
      continue;
    Instance *vs = vsVal.structInst;

    double raw = 0.0;
    double value = 0.0;
    bool analogue = false;
    bool rawAnalogue = false;
    double minThresh = 0.0;
    double maxThresh = 1.0;

    if (inputAllowed) {
      RValue vv = Instance_getSelfVar(vs, g_pt19.varVirtualValue);
      RValue vrv = Instance_getSelfVar(vs, g_pt19.varVirtualRawValue);
      RValue va = Instance_getSelfVar(vs, g_pt19.varVirtualAnalogue);
      if (vv.type != RVALUE_UNDEFINED && vrv.type != RVALUE_UNDEFINED &&
          va.type != RVALUE_UNDEFINED) {
        raw = RValue_toReal(vrv);
        value = RValue_toReal(vv);
        analogue = RValue_toBool(va);
        rawAnalogue = analogue;
        minThresh = 0.0;
        maxThresh = 1.0;
        Instance_setSelfVar(vs, g_pt19.varVirtualValue, RValue_makeUndefined());
        Instance_setSelfVar(vs, g_pt19.varVirtualRawValue,
                            RValue_makeUndefined());
        Instance_setSelfVar(vs, g_pt19.varVirtualAnalogue,
                            RValue_makeUndefined());
      }
      RValue fv = Instance_getSelfVar(vs, g_pt19.varForceValue);
      RValue fa = Instance_getSelfVar(vs, g_pt19.varForceAnalogue);
      if (fv.type != RVALUE_UNDEFINED && fa.type != RVALUE_UNDEFINED) {
        raw = RValue_toReal(fv);
        value = raw;
        analogue = RValue_toBool(fa);
        rawAnalogue = analogue;
        minThresh = 0.0;
        maxThresh = 1.0;
        Instance_setSelfVar(vs, g_pt19.varForceValue, RValue_makeUndefined());
        Instance_setSelfVar(vs, g_pt19.varForceAnalogue,
                            RValue_makeUndefined());
      }

      RValue altArrVal =
          pt19_structGetByName(ctx, curProfVal.structInst, verbNameVal.string);
      GMLArray *altArr =
          (altArrVal.type == RVALUE_ARRAY) ? altArrVal.array : nullptr;
      int32_t altLen = (altArr != nullptr) ? pt19_arrayLen(altArr) : 0;
      if (altLen > 2)
        altLen = 2;

      for (int32_t s = 0; s < srcLen; ++s) {
        Instance *srcSt = pt19_arrayGet(sourceArrVal.array, s).structInst;
        int32_t gpIdx =
            RValue_toInt32(Instance_getSelfVar(srcSt, g_pt19.varGamepad));
        if (gpIdx < 0 || gpIdx >= connsLen || gpIdx >= gamepadsLen)
          continue;
        if (!RValue_toBool(pt19_arrayGet(connsArrVal.array, gpIdx)))
          continue;
        RValue gpVal = pt19_arrayGet(gamepadsArrVal.array, gpIdx);
        if (gpVal.type != RVALUE_STRUCT || gpVal.structInst == nullptr)
          continue;
        RValue mapDictVal =
            Instance_getSelfVar(gpVal.structInst, g_pt19.varMappingGmToRaw);
        if (mapDictVal.type != RVALUE_STRUCT ||
            mapDictVal.structInst == nullptr)
          continue;
        Instance *mapDict = mapDictVal.structInst;

        for (int32_t a = 0; a < altLen; ++a) {
          RValue bVal = pt19_arrayGet(altArr, a);
          if (bVal.type != RVALUE_STRUCT || bVal.structInst == nullptr)
            continue;
          Instance *binding = bVal.structInst;
          if (isMultidevice) {
            RValue bGp = Instance_getSelfVar(binding, g_pt19.varGamepadIndex);
            if (bGp.type != RVALUE_UNDEFINED && RValue_toInt32(bGp) != gpIdx)
              continue;
          }
          RValue bTypeVal = Instance_getSelfVar(binding, g_pt19.varType);
          if (bTypeVal.type != RVALUE_STRING || bTypeVal.string == nullptr)
            continue;
          int32_t gmConst =
              RValue_toInt32(Instance_getSelfVar(binding, g_pt19.varValue));
          int32_t gmVarId = pt19_varIdForIntKey(ctx, gmConst);
          RValue mVal = Instance_getSelfVar(mapDict, gmVarId);

          if (strcmp(bTypeVal.string, "gamepad button") == 0) {
            if (mVal.type == RVALUE_STRUCT && mVal.structInst != nullptr &&
                RValue_toBool(
                    Instance_getSelfVar(mVal.structInst, g_pt19.varHeld))) {
              value = 1.0;
              raw = 1.0;
              analogue = false;
              rawAnalogue = false;
            }
          } else if (strcmp(bTypeVal.string, "gamepad axis") == 0) {
            double foundRaw =
                (mVal.type == RVALUE_STRUCT && mVal.structInst != nullptr)
                    ? RValue_toReal(
                          Instance_getSelfVar(mVal.structInst, g_pt19.varValue))
                    : 0.0;
            RValue tMinVal =
                Instance_getSelfVar(binding, g_pt19.varThresholdMin);
            RValue tMaxVal =
                Instance_getSelfVar(binding, g_pt19.varThresholdMax);
            double bMin, bMax;
            if (tMinVal.type == RVALUE_UNDEFINED ||
                tMaxVal.type == RVALUE_UNDEFINED) {
              RValue tsVal = (axisDict != nullptr)
                                 ? Instance_getSelfVar(axisDict, gmVarId)
                                 : RValue_makeUndefined();
              if (tsVal.type == RVALUE_STRUCT && tsVal.structInst != nullptr) {
                bMin = RValue_toReal(
                    Instance_getSelfVar(tsVal.structInst, g_pt19.varMini));
                bMax = RValue_toReal(
                    Instance_getSelfVar(tsVal.structInst, g_pt19.varMaxi));
              } else {
                // Let GML lazily populate __axis_thresholds_dict once.
                return VM_callCodeIndex(ctx, g_pt19.codeInputPlayerTickSources,
                                        args, argCount);
              }
            } else {
              bMin = RValue_toReal(tMinVal);
              bMax = RValue_toReal(tMaxVal);
            }
            if (RValue_toBool(
                    Instance_getSelfVar(binding, g_pt19.varAxisNegative))) {
              foundRaw = -foundRaw;
            }
            double denom = bMax - bMin;
            double foundVal =
                (denom != 0.0) ? ((foundRaw - bMin) / denom) : 0.0;
            if (foundVal < 0.0)
              foundVal = 0.0;
            else if (foundVal > 1.0)
              foundVal = 1.0;
            if (foundRaw > raw) {
              raw = foundRaw;
              rawAnalogue = true;
              minThresh = bMin;
              maxThresh = bMax;
            }
            if (foundVal > value) {
              value = foundVal;
              analogue = true;
            }
          }
        }
      }
    }

    Instance_setSelfVar(vs, g_pt19.varValue, RValue_makeReal(value));
    Instance_setSelfVar(vs, g_pt19.varRaw, RValue_makeReal(raw));
    Instance_setSelfVar(vs, g_pt19.varRawAnalogue, RValue_makeBool(rawAnalogue));
    Instance_setSelfVar(vs, g_pt19.varAnalogue, RValue_makeBool(analogue));
    Instance_setSelfVar(vs, g_pt19.varMinThreshold, RValue_makeReal(minThresh));
    Instance_setSelfVar(vs, g_pt19.varMaxThreshold, RValue_makeReal(maxThresh));
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_gamepad_get_device_count(MAYBE_UNUSED VMContext *ctx,
                                                    MAYBE_UNUSED RValue *args,
                                                    MAYBE_UNUSED int32_t argCount) {
  return RValue_makeInt32(1);
}

static RValue builtin_pt19_verb_state_clear(VMContext *ctx,
                                            MAYBE_UNUSED RValue *args,
                                            MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->currentInstance == nullptr)
    return RValue_makeUndefined();
  Instance *vs = ctx->currentInstance;
  RValue prevVal = Instance_getSelfVar(vs, g_pt19.varValue);
  RValue prevRawAna = Instance_getSelfVar(vs, g_pt19.varRawAnalogue);
  RValue prevTog = Instance_getSelfVar(vs, g_pt19.varToggleValue);
  Instance_setSelfVar(vs, g_pt19.varPreviousValue, prevVal);
  Instance_setSelfVar(vs, g_pt19.varPreviousRawAnalogue, prevRawAna);
  Instance_setSelfVar(vs, g_pt19.varValue, RValue_makeInt32(0));
  Instance_setSelfVar(vs, g_pt19.varRaw, RValue_makeInt32(0));
  Instance_setSelfVar(vs, g_pt19.varPress, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varHeld, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varRelease, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varDoublePress, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varDoubleRelease, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varLongPress, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varLongRelease, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varQuickPress, RValue_makeBool(false));
  Instance_setSelfVar(vs, g_pt19.varTogglePrevValue, prevTog);
  Instance_setSelfVar(vs, g_pt19.varToggleValue, RValue_makeInt32(0));
  return RValue_makeUndefined();
}

// ============================================================================
// v0.20 Pizza Time pointloss leak fix & 1/4-res dark-room lighting overrides
// ============================================================================

static inline float pt19_randRange(float lo, float hi) {
  return lo + ((float)rand() / (float)RAND_MAX) * (hi - lo);
}

static RValue builtin_pt19_obj_pointloss_Draw_64(VMContext *ctx,
                                                 MAYBE_UNUSED RValue *args,
                                                 MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  inst->y -= 1.0f;
  inst->imageAlpha -= 0.02f;
  // Original GML object is persistent=true and never destroys itself, causing
  // hundreds of invisible "-5" instances to accumulate across rooms during
  // Pizza Time (even surviving into rank_room). Destroy once faded out.
  if (inst->imageAlpha <= 0.0f) {
    Runner_destroyInstance(runner, inst, false);
    return RValue_makeUndefined();
  }
  Renderer *r = runner->renderer;
  if (r != nullptr && ctx->globalScopeInstance != nullptr) {
    int32_t fontId = RValue_toInt32(
        Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varThinFont));
    r->drawFont = fontId;
    r->drawValign = 1;
    r->drawHalign = 1;
    float rx = inst->x + pt19_randRange(-2.0f, 2.0f) - 0.01f;
    r->vtable->drawTextColor(r, "-5", rx, inst->y, 1.0f, 1.0f, 0.0f, 255, 255,
                             255, 255, inst->imageAlpha, -1.0f);
  }
  return RValue_makeUndefined();
}

static void pt19_getLightCameraRect(Runner *runner, float *outX, float *outY,
                                    float *outW, float *outH) {
  GMLCamera *cam = Runner_getCameraForView(runner, 1);
  if (cam == nullptr || cam->viewWidth <= 0 || cam->viewHeight <= 0) {
    cam = Runner_getCameraForView(runner, 0);
  }
  if (cam != nullptr && cam->viewWidth > 0 && cam->viewHeight > 0) {
    *outX = cam->viewX;
    *outY = cam->viewY;
    *outW = (float)cam->viewWidth;
    *outH = (float)cam->viewHeight;
  } else {
    *outX = 0.0f;
    *outY = 0.0f;
    *outW = 960.0f;
    *outH = 540.0f;
  }
}

static int32_t pt19_ensureScaledLightSurface(Renderer *r, Instance *inst,
                                             float w, float h, int32_t divisor,
                                             int32_t *outSW, int32_t *outSH) {
  int32_t sw = (int32_t)(w / (float)divisor + 0.5f);
  int32_t sh = (int32_t)(h / (float)divisor + 0.5f);
  if (sw < 1) sw = 1;
  if (sh < 1) sh = 1;
  int32_t surf = RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varSurf));
  if (surf < 0 || !r->vtable->surfaceExists(r, surf)) {
    surf = r->vtable->createSurface(r, sw, sh);
    Instance_setSelfVar(inst, g_pt19.varSurf, RValue_makeInt32(surf));
  } else {
    int32_t curW = (int32_t)r->vtable->getSurfaceWidth(r, surf);
    int32_t curH = (int32_t)r->vtable->getSurfaceHeight(r, surf);
    if (curW != sw || curH != sh) {
      r->vtable->surfaceResize(r, surf, sw, sh);
    }
  }
  *outSW = sw;
  *outSH = sh;
  return surf;
}

static RValue builtin_pt19_obj_lightingchateau_Create_0(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  float x, y, w, h;
  pt19_getLightCameraRect(runner, &x, &y, &w, &h);
  inst->x = x;
  inst->y = y;
  Instance_setSelfVar(inst, g_pt19.varW, RValue_makeReal(w));
  Instance_setSelfVar(inst, g_pt19.varH, RValue_makeReal(h));
  Instance_setSelfVar(inst, g_pt19.varSurf, RValue_makeInt32(-1));
  if (runner->renderer != nullptr) {
    int32_t sw, sh;
    pt19_ensureScaledLightSurface(runner->renderer, inst, w, h, 3, &sw, &sh);
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_lightingchateau_Draw_73(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Renderer *r = runner->renderer;
  Instance *inst = ctx->currentInstance;
  float x, y, w, h;
  pt19_getLightCameraRect(runner, &x, &y, &w, &h);
  inst->x = x;
  inst->y = y;
  Instance_setSelfVar(inst, g_pt19.varW, RValue_makeReal(w));
  Instance_setSelfVar(inst, g_pt19.varH, RValue_makeReal(h));

  int32_t sw = 320, sh = 180;
  int32_t surf = pt19_ensureScaledLightSurface(r, inst, w, h, 3, &sw, &sh);
  if (surf < 0 || !r->vtable->surfaceExists(r, surf)) {
    return RValue_makeUndefined();
  }

  float sx = (float)sw / w;
  float sy = (float)sh / h;
  if (!Runner_surfaceSetTarget(runner, surf)) {
    return RValue_makeUndefined();
  }
  r->vtable->drawRectangle(r, -8.0f, -8.0f, (float)sw + 8.0f, (float)sh + 8.0f,
                           0x000000, 0.4f, false);
  r->vtable->gpuSetBlendMode(r, bm_subtract);
  r->drawColor = 0xFFFFFF;

  if (g_pt19.objPlayer >= 0 && runner->instancesByObject != nullptr &&
      (uint32_t)g_pt19.objPlayer < ctx->dataWin->objt.count) {
    Instance **list = runner->instancesByObject[g_pt19.objPlayer];
    ptrdiff_t len = arrlen(list);
    for (ptrdiff_t i = 0; i < len; ++i) {
      Instance *pl = list[i];
      if (pl == nullptr || !pl->active || pl->destroyed) continue;
      r->drawAlpha = 0.4f;
      Renderer_drawCircle(
          r, (pl->x - x + pt19_randRange(-1.0f, 1.0f)) * sx,
          (pl->y - y + pt19_randRange(-1.0f, 1.0f)) * sy,
          (300.0f + pt19_randRange(-1.0f, 1.0f)) * sx, false);
      r->drawAlpha = 1.0f;
      Renderer_drawCircle(
          r, (pl->x - x + pt19_randRange(-1.0f, 1.0f)) * sx,
          (pl->y - y + pt19_randRange(-1.0f, 1.0f)) * sy,
          (250.0f + pt19_randRange(-1.0f, 1.0f)) * sx, false);
    }
  }
  r->drawAlpha = 1.0f;
  if (g_pt19.objLamp >= 0 && runner->instancesByObject != nullptr &&
      (uint32_t)g_pt19.objLamp < ctx->dataWin->objt.count) {
    Instance **list = runner->instancesByObject[g_pt19.objLamp];
    ptrdiff_t len = arrlen(list);
    for (ptrdiff_t i = 0; i < len; ++i) {
      Instance *lp = list[i];
      if (lp == nullptr || !lp->active || lp->destroyed) continue;
      float lx = lp->x - x - 10.0f;
      float ly = lp->y - y;
      if (lx < -60.0f || lx > w + 60.0f || ly < -60.0f || ly > h + 60.0f)
        continue;
      Renderer_drawCircle(
          r, (lx + pt19_randRange(-1.0f, 1.0f)) * sx,
          (ly + pt19_randRange(-1.0f, 1.0f)) * sy,
          (40.0f + pt19_randRange(-1.0f, 1.0f)) * sx, false);
    }
  }

  r->vtable->gpuSetBlendMode(r, bm_normal);
  Runner_surfaceResetTarget(runner);
  r->drawAlpha = 1.0f;
  r->vtable->drawSurface(r, surf, 0, 0, -1, -1, x, y, w / (float)sw,
                         h / (float)sh, 0.0f, 0xFFFFFFFF, 1.0f);
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_bosslight_Create_0(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  float x, y, w, h;
  pt19_getLightCameraRect(runner, &x, &y, &w, &h);
  inst->x = x;
  inst->y = y;
  Instance_setSelfVar(inst, g_pt19.varW, RValue_makeReal(w));
  Instance_setSelfVar(inst, g_pt19.varH, RValue_makeReal(h));
  Instance_setSelfVar(inst, g_pt19.varSurf, RValue_makeInt32(-1));
  if (runner->renderer != nullptr) {
    int32_t sw, sh;
    pt19_ensureScaledLightSurface(runner->renderer, inst, w, h, 3, &sw, &sh);
  }
  Instance_setSelfVar(inst, g_pt19.varTarget,
                      RValue_makeInt32(g_pt19.objPlayer));
  Instance_setSelfVar(inst, g_pt19.varRadius, RValue_makeInt32(100));
  Instance_setSelfVar(inst, g_pt19.varRadiusGrow, RValue_makeInt32(0));
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_bosslight_Step_2(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *inst = ctx->currentInstance;
  inst->depth = -999;
  float x, y, w, h;
  pt19_getLightCameraRect(runner, &x, &y, &w, &h);
  Instance_setSelfVar(inst, g_pt19.varW, RValue_makeReal(w));
  Instance_setSelfVar(inst, g_pt19.varH, RValue_makeReal(h));
  if (RValue_toBool(Instance_getSelfVar(inst, g_pt19.varRadiusGrow))) {
    float rad =
        (float)RValue_toReal(Instance_getSelfVar(inst, g_pt19.varRadius));
    Instance_setSelfVar(inst, g_pt19.varRadius, RValue_makeReal(rad + 10.0f));
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_bosslight_Draw_73(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Renderer *r = runner->renderer;
  Instance *inst = ctx->currentInstance;
  float x, y, w, h;
  pt19_getLightCameraRect(runner, &x, &y, &w, &h);
  inst->x = x;
  inst->y = y;
  float instW = (float)RValue_toReal(Instance_getSelfVar(inst, g_pt19.varW));
  float instH = (float)RValue_toReal(Instance_getSelfVar(inst, g_pt19.varH));
  if (instW > 0.0f && instH > 0.0f) {
    w = instW;
    h = instH;
  }
  int32_t sw = 320, sh = 180;
  int32_t surf = pt19_ensureScaledLightSurface(r, inst, w, h, 3, &sw, &sh);
  if (surf < 0 || !r->vtable->surfaceExists(r, surf)) {
    return RValue_makeUndefined();
  }
  float sx = (float)sw / w;
  float sy = (float)sh / h;
  float rad = (float)RValue_toReal(Instance_getSelfVar(inst, g_pt19.varRadius));
  int32_t target =
      RValue_toInt32(Instance_getSelfVar(inst, g_pt19.varTarget));

  if (!Runner_surfaceSetTarget(runner, surf)) {
    return RValue_makeUndefined();
  }
  r->vtable->drawRectangle(r, 0.0f, 0.0f, (float)sw, (float)sh, 0x000000, 0.8f,
                           false);
  r->vtable->gpuSetBlendMode(r, bm_subtract);
  r->drawColor = 0xFFFFFF;
  r->drawAlpha = 1.0f;

  if (target >= 100000) {
    uint32_t tid = (uint32_t)target;
    Instance *t = hmget(runner->instancesById, tid);
    if (t != nullptr && t->active && !t->destroyed) {
      Renderer_drawCircle(r, (t->x - x) * sx, (t->y - y) * sy, rad * sx, false);
    }
  } else if (target >= 0 && runner->instancesByObject != nullptr &&
             (uint32_t)target < ctx->dataWin->objt.count) {
    Instance **list = runner->instancesByObject[target];
    ptrdiff_t len = arrlen(list);
    for (ptrdiff_t i = 0; i < len; ++i) {
      Instance *t = list[i];
      if (t == nullptr || !t->active || t->destroyed) continue;
      Renderer_drawCircle(r, (t->x - x) * sx, (t->y - y) * sy, rad * sx, false);
    }
  }

  r->vtable->gpuSetBlendMode(r, bm_normal);
  Runner_surfaceResetTarget(runner);
  r->drawAlpha = 1.0f;
  r->vtable->drawSurface(r, surf, 0, 0, -1, -1, x, y, w / (float)sw,
                         h / (float)sh, 0.0f, 0xFFFFFFFF, 1.0f);
  return RValue_makeUndefined();
}

static inline bool pt19_bboxesMayOverlap(InstanceBBox a, InstanceBBox b) {
  return a.left <= b.right && a.right >= b.left && a.top <= b.bottom &&
         a.bottom >= b.top;
}

static RValue builtin_pt19_obj_lightsource_Step_0(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr || ctx->dataWin == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Instance *light = ctx->currentInstance;
  DataWin *dw = ctx->dataWin;
  if (runner->instancesByObject == nullptr) {
    return RValue_makeUndefined();
  }

  RValue arrVal = Instance_getSelfVar(light, g_pt19.varDarkObjArr);
  if (arrVal.type != RVALUE_ARRAY || arrVal.array == nullptr) {
    return RValue_makeUndefined();
  }
  GMLArray *darkArr = arrVal.array;
  int32_t arrLen = pt19_arrayLen(darkArr);
  if (arrLen <= 0) {
    return RValue_makeUndefined();
  }

  InstanceBBox lightBBox = Collision_computeBBox(runner, light);
  double lightDist =
      RValue_toReal(Instance_getSelfVar(light, g_pt19.varDistance));

  // Pre-collect all active obj_lightsource instances (including descendants
  // such as obj_lightsourceround) and their bboxes once per step.
  Instance *lightsBuf[32];
  InstanceBBox lightBoxes[32];
  int32_t nLights = 0;
  bool lightsOverflow = false;
  if (g_pt19.objLightSource >= 0 &&
      (uint32_t)g_pt19.objLightSource < dw->objt.count) {
    Instance **lsList = runner->instancesByObject[g_pt19.objLightSource];
    ptrdiff_t lsLen = arrlen(lsList);
    for (ptrdiff_t li = 0; li < lsLen; ++li) {
      Instance *ls = lsList[li];
      if (ls == nullptr || !ls->active || ls->destroyed) continue;
      if (ls == light) continue;
      InstanceBBox lb = Collision_computeBBox(runner, ls);
      if (!lb.valid) continue;
      if (nLights < 32) {
        lightsBuf[nLights] = ls;
        lightBoxes[nLights] = lb;
        ++nLights;
      } else {
        lightsOverflow = true;
        break;
      }
    }
  }

  for (int32_t i = 0; i < arrLen; ++i) {
    int32_t objId = RValue_toInt32(pt19_arrayGet(darkArr, i));
    if (objId < 0 || (uint32_t)objId >= dw->objt.count) continue;
    Instance **list = runner->instancesByObject[objId];
    ptrdiff_t len = arrlen(list);
    for (ptrdiff_t k = 0; k < len; ++k) {
      Instance *other = list[k];
      if (other == nullptr || !other->active || other->destroyed ||
          other == light) {
        continue;
      }

      InstanceBBox otherBBox = Collision_computeBBox(runner, other);
      if (!otherBBox.valid) {
        // An instance with no valid bbox never meets any lightsource.
        RValue curA = Instance_getSelfVar(other, g_pt19.varDarkAlpha);
        if (!((curA.type == RVALUE_REAL && curA.real == 1.0) ||
              (curA.type == RVALUE_INT32 && curA.int32 == 1))) {
          Instance_setSelfVar(other, g_pt19.varDarkAlpha, RValue_makeReal(1.0));
        }
        continue;
      }

      if (lightBBox.valid && pt19_bboxesMayOverlap(otherBBox, lightBBox) &&
          Collision_instancesOverlapPrecise(runner, other, light, otherBBox,
                                            lightBBox)) {
        if (lightDist != 0.0) {
          double d = hypot((double)other->x - (double)light->x,
                           (double)other->y - (double)light->y);
          Instance_setSelfVar(other, g_pt19.varDarkAlpha,
                              RValue_makeReal(d / lightDist));
        }
        // Touching `light` guarantees place_meeting(x, y, obj_lightsource) is
        // true, so skip the reset check completely.
        continue;
      }

      // Not touching this light. If darkalpha is already 1, skip scanning
      // other light sources (true for ~95% of instances in dark rooms).
      RValue curA = Instance_getSelfVar(other, g_pt19.varDarkAlpha);
      if ((curA.type == RVALUE_REAL && curA.real == 1.0) ||
          (curA.type == RVALUE_INT32 && curA.int32 == 1)) {
        continue;
      }

      bool meetsAnyLight = false;
      if (!lightsOverflow) {
        for (int32_t li = 0; li < nLights; ++li) {
          if (other == lightsBuf[li]) continue;
          if (pt19_bboxesMayOverlap(otherBBox, lightBoxes[li]) &&
              Collision_instancesOverlapPrecise(runner, other, lightsBuf[li],
                                                otherBBox, lightBoxes[li])) {
            meetsAnyLight = true;
            break;
          }
        }
      } else if (g_pt19.objLightSource >= 0 &&
                 (uint32_t)g_pt19.objLightSource < dw->objt.count) {
        Instance **lsList = runner->instancesByObject[g_pt19.objLightSource];
        ptrdiff_t lsLen = arrlen(lsList);
        for (ptrdiff_t li = 0; li < lsLen; ++li) {
          Instance *ls = lsList[li];
          if (ls == nullptr || !ls->active || ls->destroyed || ls == light ||
              ls == other) {
            continue;
          }
          InstanceBBox lb = Collision_computeBBox(runner, ls);
          if (lb.valid && pt19_bboxesMayOverlap(otherBBox, lb) &&
              Collision_instancesOverlapPrecise(runner, other, ls, otherBBox,
                                                lb)) {
            meetsAnyLight = true;
            break;
          }
        }
      }

      if (!meetsAnyLight) {
        Instance_setSelfVar(other, g_pt19.varDarkAlpha, RValue_makeReal(1.0));
      }
    }
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_obj_disclaimer_Draw_64(
    VMContext *ctx, MAYBE_UNUSED RValue *args, MAYBE_UNUSED int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->runner->renderer == nullptr || ctx->currentInstance == nullptr ||
      ctx->globalScopeInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Runner *runner = ctx->runner;
  Renderer *r = runner->renderer;
  Instance *inst = ctx->currentInstance;

  int32_t fontId = RValue_toInt32(
      Instance_getSelfVar(ctx->globalScopeInstance, g_pt19.varThinFont));
  r->drawFont = fontId;
  r->drawValign = 1;
  r->drawHalign = 1;

  RValue discVal = Instance_getSelfVar(inst, g_pt19.varDiscStr);
  double discAnim = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varDiscAnim));
  double discSpin = RValue_toReal(Instance_getSelfVar(inst, g_pt19.varDiscSpin));
  bool discSquash =
      RValue_toBool(Instance_getSelfVar(inst, g_pt19.varDiscSquash));

  // Auto-fit disclaimer body cleanly inside 960x540 GUI space (mapped to 960x544 Vita)
  // so long PT-BR/EN text never clips at top, bottom, or sides.
  double fitScale = 1.0;
  if (discVal.type == RVALUE_STRING && discVal.string != nullptr &&
      fontId >= 0 && (uint32_t)fontId < runner->dataWin->font.count) {
    Font *font = &runner->dataWin->font.fonts[fontId];
    const char *s = discVal.string;
    int32_t lineCount = 0;
    float maxLineW = 0.0f;
    const char *lineStart = s;
    for (;;) {
      const char *nl = strchr(lineStart, '\n');
      size_t lineLen = nl ? (size_t)(nl - lineStart) : strlen(lineStart);
      while (lineLen > 0 && lineStart[lineLen - 1] == '\r') {
        lineLen--;
      }
      if (lineLen > 0) {
        char lineBuf[256];
        size_t copyLen =
            lineLen < sizeof(lineBuf) - 1 ? lineLen : sizeof(lineBuf) - 1;
        memcpy(lineBuf, lineStart, copyLen);
        lineBuf[copyLen] = '\0';
        float w = pt19_measureTextWidthExt(font, lineBuf, nullptr, 0.0f);
        if (w > maxLineW) maxLineW = w;
      }
      lineCount++;
      if (!nl) break;
      lineStart = nl + 1;
    }
    float totalH =
        (float)lineCount * TextUtils_lineStride(font) * font->scaleY;
    const double maxW = 880.0;
    const double maxH = 344.0;
    if (maxLineW > maxW) {
      double sx = maxW / (double)maxLineW;
      if (sx < fitScale) fitScale = sx;
    }
    if (totalH > maxH) {
      double sy = maxH / (double)totalH;
      if (sy < fitScale) fitScale = sy;
    }
  }

  if (g_pt19.codeDrawTextTransformedHook >= 0) {
    RValue drawArgs[6];
    drawArgs[0] = RValue_makeReal(480.0);
    drawArgs[1] = RValue_makeReal(204.0);
    drawArgs[2] = discVal;
    drawArgs[3] = RValue_makeReal(discAnim * fitScale);
    drawArgs[4] = RValue_makeReal(discAnim * fitScale);
    drawArgs[5] = RValue_makeReal(discSpin);
    VM_callCodeIndex(ctx, g_pt19.codeDrawTextTransformedHook, drawArgs, 6);

    // Draw port credits cleanly below disclaimer body, well above continue prompt
    double credScale = discAnim * 0.85;
    if (credScale > 0.01) {
      r->drawFont = fontId;
      r->drawValign = 1;
      r->drawHalign = 1;
      RValue credArgs[6];
      credArgs[0] = RValue_makeReal(480.0);
      credArgs[1] = RValue_makeReal(428.0);
      credArgs[2] = RValue_makeString("Port by: Wolff     Tester: Silsho");
      credArgs[3] = RValue_makeReal(credScale);
      credArgs[4] = RValue_makeReal(credScale);
      credArgs[5] = RValue_makeReal(0.0);
      VM_callCodeIndex(ctx, g_pt19.codeDrawTextTransformedHook, credArgs, 6);
    }
  }

  if (discAnim == 1.0 && discSquash) {
    r->drawFont = fontId;
    r->drawValign = 1;
    r->drawHalign = 1;
    RValue keyArg = RValue_makeString("menu/disclaimercontinue");
    RValue contStr = (g_pt19.codeStringGet >= 0)
                         ? VM_callCodeIndex(ctx, g_pt19.codeStringGet, &keyArg, 1)
                         : RValue_makeString("Press X to continue");
    RValue fancyArgs[3];
    fancyArgs[0] = RValue_makeReal(480.0);
    fancyArgs[1] = RValue_makeReal(486.0);
    fancyArgs[2] = contStr;
    builtin_pt19_draw_text_fancy(ctx, fancyArgs, 3);
    RValue_free(&contStr);
  }
  return RValue_makeUndefined();
}

static inline double pt19_clampDouble(double v, double lo, double hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static RValue builtin_pt19_verb_state_tick(VMContext *ctx, RValue *args,
                                           int32_t argCount) {
  if (ctx == nullptr || ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Instance *vs = ctx->currentInstance;
  RValue globVal = Instance_getSelfVar(vs, g_pt19.varGlobal);
  if (globVal.type != RVALUE_STRUCT || globVal.structInst == nullptr) {
    return (g_pt19.codeVerbStateTick >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeVerbStateTick, args, argCount)
               : RValue_makeUndefined();
  }
  Instance *glob = globVal.structInst;

  // Rare accessibility modes (toggle-momentary / cooldown) fall back to GML
  if (RValue_toBool(Instance_getSelfVar(glob, g_pt19.varToggleMomentaryState)) ||
      RValue_toBool(Instance_getSelfVar(glob, g_pt19.varCooldownState))) {
    return (g_pt19.codeVerbStateTick >= 0)
               ? VM_callCodeIndex(ctx, g_pt19.codeVerbStateTick, args, argCount)
               : RValue_makeUndefined();
  }

  double timeVal = RValue_toReal(Instance_getSelfVar(glob, g_pt19.varFrame));
  double val = RValue_toReal(Instance_getSelfVar(vs, g_pt19.varValue));
  Instance_setSelfVar(vs, g_pt19.varToggleValue, RValue_makeReal(val));

  bool held = RValue_toBool(Instance_getSelfVar(vs, g_pt19.varHeld));
  if (val > 0.0) {
    double prevVal =
        RValue_toReal(Instance_getSelfVar(vs, g_pt19.varPreviousValue));
    if (prevVal != val) {
      RValue plVal = Instance_getSelfVar(vs, g_pt19.varPlayer);
      if (plVal.type == RVALUE_STRUCT && plVal.structInst != nullptr) {
        Instance_setSelfVar(
            plVal.structInst, g_pt19.varLastInputTime,
            Instance_getSelfVar(glob, g_pt19.varCurrentTime));
      }
    }
    held = true;
    Instance_setSelfVar(vs, g_pt19.varHeld, RValue_makeBool(true));
    Instance_setSelfVar(vs, g_pt19.varHeldTime, RValue_makeReal(timeVal));
    double maxVal = RValue_toReal(Instance_getSelfVar(vs, g_pt19.varMaxValue));
    if (val > maxVal) {
      Instance_setSelfVar(vs, g_pt19.varMaxValue, RValue_makeReal(val));
    }
  }

  bool prevHeld = RValue_toBool(Instance_getSelfVar(vs, g_pt19.varPreviousHeld));
  double pressTime =
      RValue_toReal(Instance_getSelfVar(vs, g_pt19.varPressTime));
  bool doubleHeld =
      RValue_toBool(Instance_getSelfVar(vs, g_pt19.varDoubleHeld));
  bool consumed = RValue_toBool(Instance_getSelfVar(vs, g_pt19.varConsumed));

  if (prevHeld != held) {
    if (held) {
      consumed = false;
      Instance_setSelfVar(vs, g_pt19.varConsumed, RValue_makeBool(false));
      if (timeVal - pressTime < 12.0) {
        Instance_setSelfVar(vs, g_pt19.varDoublePress, RValue_makeBool(true));
        Instance_setSelfVar(vs, g_pt19.varDoublePressTime,
                            RValue_makeReal(timeVal));
        doubleHeld = true;
        Instance_setSelfVar(vs, g_pt19.varDoubleHeld, RValue_makeBool(true));
        Instance_setSelfVar(vs, g_pt19.varDoubleHeldTime,
                            RValue_makeReal(timeVal));
      }
      Instance_setSelfVar(vs, g_pt19.varPress, RValue_makeBool(true));
      pressTime = timeVal;
      Instance_setSelfVar(vs, g_pt19.varPressTime, RValue_makeReal(timeVal));
    } else {
      Instance_setSelfVar(vs, g_pt19.varRelease, RValue_makeBool(true));
      Instance_setSelfVar(vs, g_pt19.varReleaseTime, RValue_makeReal(timeVal));
      Instance_setSelfVar(vs, g_pt19.varMaxValue, RValue_makeReal(0.0));
      if (doubleHeld) {
        doubleHeld = false;
        Instance_setSelfVar(vs, g_pt19.varDoubleHeld, RValue_makeBool(false));
        Instance_setSelfVar(vs, g_pt19.varDoubleRelease, RValue_makeBool(true));
        Instance_setSelfVar(vs, g_pt19.varDoubleReleaseTime,
                            RValue_makeReal(timeVal));
      }
    }
  }

  bool longHeld = RValue_toBool(Instance_getSelfVar(vs, g_pt19.varLongHeld));
  if (held) {
    if (timeVal - pressTime >= 10.0) {
      if (!longHeld) {
        Instance_setSelfVar(vs, g_pt19.varLongPress, RValue_makeBool(true));
        Instance_setSelfVar(vs, g_pt19.varLongPressTime,
                            RValue_makeReal(timeVal));
      }
      longHeld = true;
      Instance_setSelfVar(vs, g_pt19.varLongHeld, RValue_makeBool(true));
      Instance_setSelfVar(vs, g_pt19.varLongHeldTime,
                          RValue_makeReal(timeVal));
    }
  } else {
    if (longHeld) {
      Instance_setSelfVar(vs, g_pt19.varLongRelease, RValue_makeBool(true));
      Instance_setSelfVar(vs, g_pt19.varLongReleaseTime,
                          RValue_makeReal(timeVal));
    }
    longHeld = false;
    Instance_setSelfVar(vs, g_pt19.varLongHeld, RValue_makeBool(false));
  }

  Instance_setSelfVar(vs, g_pt19.varPreviousHeld, RValue_makeBool(held));
  if (doubleHeld) {
    Instance_setSelfVar(vs, g_pt19.varDoubleHeldTime, RValue_makeReal(timeVal));
  }
  if (longHeld) {
    Instance_setSelfVar(vs, g_pt19.varLongHeldTime, RValue_makeReal(timeVal));
  }

  bool argActive = (argCount >= 2) ? RValue_toBool(args[1]) : true;
  bool groupInactive =
      RValue_toBool(Instance_getSelfVar(vs, g_pt19.varGroupInactive));
  bool inactive = groupInactive || consumed || !argActive;
  bool prevInactive =
      RValue_toBool(Instance_getSelfVar(vs, g_pt19.varInactive));
  bool resetHist = false;

  if (inactive) {
    if (!prevInactive) {
      resetHist = true;
    }
  } else {
    bool rawAna = RValue_toBool(Instance_getSelfVar(vs, g_pt19.varRawAnalogue));
    if (rawAna) {
      RValue histVal = Instance_getSelfVar(vs, g_pt19.varRawHistoryArray);
      if (histVal.type == RVALUE_ARRAY && histVal.array != nullptr) {
        GMLArray *ha = histVal.array;
        int32_t hlen = pt19_arrayLen(ha);
        if (hlen >= 4) {
          for (int32_t hi = hlen - 1; hi > 0; --hi) {
            RValue *dst = GMLArray_slot(ha, hi);
            RValue *src = GMLArray_slot(ha, hi - 1);
            if (dst && src) *dst = *src;
          }
          RValue *slot0 = GMLArray_slot(ha, 0);
          if (slot0) {
            *slot0 = Instance_getSelfVar(vs, g_pt19.varRaw);
          }
        }
        double prevVal =
            RValue_toReal(Instance_getSelfVar(vs, g_pt19.varPreviousValue));
        double maxTh =
            RValue_toReal(Instance_getSelfVar(vs, g_pt19.varMaxThreshold));
        if (prevVal < maxTh && val >= maxTh) {
          double minTh =
              RValue_toReal(Instance_getSelfVar(vs, g_pt19.varMinThreshold));
          for (int32_t hi = 1; hi <= 3 && hi < hlen; ++hi) {
            if (RValue_toReal(pt19_arrayGet(ha, hi)) < minTh) {
              Instance_setSelfVar(vs, g_pt19.varQuickPress,
                                  RValue_makeBool(true));
              Instance_setSelfVar(vs, g_pt19.varQuickPressTime,
                                  RValue_makeReal(timeVal));
              break;
            }
          }
        }
      }
    } else {
      bool prevRawAna = RValue_toBool(
          Instance_getSelfVar(vs, g_pt19.varPreviousRawAnalogue));
      if (rawAna != prevRawAna) {
        resetHist = true;
      }
    }
  }

  Instance_setSelfVar(vs, g_pt19.varInactive, RValue_makeBool(inactive));
  if (resetHist) {
    RValue histVal = Instance_getSelfVar(vs, g_pt19.varRawHistoryArray);
    if (histVal.type == RVALUE_ARRAY && histVal.array != nullptr &&
        pt19_arrayLen(histVal.array) == 4) {
      for (int32_t hi = 0; hi < 4; ++hi) {
        RValue *slot = GMLArray_slot(histVal.array, hi);
        if (slot) *slot = RValue_makeReal(0.0);
      }
    } else {
      GMLArray *arr = GMLArray_create(17, 4);
      Instance_setSelfVar(vs, g_pt19.varRawHistoryArray,
                          RValue_makeArray(arr));
    }
  }
  return RValue_makeUndefined();
}

static RValue builtin_pt19_gamepad_mapping_tick(VMContext *ctx, RValue *args,
                                                int32_t argCount) {
  if (ctx == nullptr || ctx->runner == nullptr ||
      ctx->currentInstance == nullptr) {
    return RValue_makeUndefined();
  }
  Instance *m = ctx->currentInstance;
  bool heldPrev = RValue_toBool(Instance_getSelfVar(m, g_pt19.varHeld));
  Instance_setSelfVar(m, g_pt19.varHeldPrevious, RValue_makeBool(heldPrev));

  RValue valPrevR = Instance_getSelfVar(m, g_pt19.varValuePrevious);
  if (valPrevR.type != RVALUE_UNDEFINED) {
    valPrevR = Instance_getSelfVar(m, g_pt19.varValue);
    Instance_setSelfVar(m, g_pt19.varValuePrevious, valPrevR);
  }

  Instance_setSelfVar(m, g_pt19.varValue, RValue_makeReal(0.0));
  Instance_setSelfVar(m, g_pt19.varHeld, RValue_makeBool(false));
  Instance_setSelfVar(m, g_pt19.varPress, RValue_makeBool(false));
  Instance_setSelfVar(m, g_pt19.varRelease, RValue_makeBool(false));

  if (argCount < 2 || !RValue_toBool(args[1])) {
    return RValue_makeUndefined();
  }

  RValue globVal = Instance_getSelfVar(m, g_pt19.varGlobal);
  bool inputAllowed = true;
  if (globVal.type == RVALUE_STRUCT && globVal.structInst != nullptr) {
    inputAllowed = RValue_toBool(
        Instance_getSelfVar(globVal.structInst, g_pt19.varGameInputAllowed));
  }

  bool held = false;
  if (inputAllowed && ctx->runner->gamepads != nullptr) {
    RunnerGamepadState *gp = ctx->runner->gamepads;
    int32_t dev = RValue_toInt32(args[0]);
    int32_t mtype = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varType));
    double val = 0.0;
    switch (mtype) {
    case 0: {
      int32_t raw = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRaw));
      val = RunnerGamepad_buttonCheck(gp, dev, raw) ? 1.0 : 0.0;
      break;
    }
    case 1: {
      int32_t raw = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRaw));
      val = (double)RunnerGamepad_axisValue(gp, dev, raw);
      break;
    }
    case 2: {
      int32_t raw = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRaw));
      int32_t mask = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varHatMask));
      val = ((RunnerGamepad_getHatValue(gp, dev, raw) & mask) > 0) ? 1.0 : 0.0;
      break;
    }
    case 3: {
      int32_t rp = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawPositive));
      int32_t mp =
          RValue_toInt32(Instance_getSelfVar(m, g_pt19.varHatMaskPositive));
      int32_t rn = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawNegative));
      int32_t mn =
          RValue_toInt32(Instance_getSelfVar(m, g_pt19.varHatMaskNegative));
      double pv = ((RunnerGamepad_getHatValue(gp, dev, rp) & mp) > 0) ? 1.0 : 0.0;
      double nv = ((RunnerGamepad_getHatValue(gp, dev, rn) & mn) > 0) ? 1.0 : 0.0;
      val = pv - nv;
      break;
    }
    case 4: {
      int32_t rp = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawPositive));
      int32_t rn = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawNegative));
      double pv = RunnerGamepad_buttonCheck(gp, dev, rp) ? 1.0 : 0.0;
      double nv = RunnerGamepad_buttonCheck(gp, dev, rn) ? 1.0 : 0.0;
      val = pv - nv;
      break;
    }
    case 5: {
      int32_t rp = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawPositive));
      int32_t rn = RValue_toInt32(Instance_getSelfVar(m, g_pt19.varRawNegative));
      double pv = (double)RunnerGamepad_axisValue(gp, dev, rp);
      double nv = (double)RunnerGamepad_axisValue(gp, dev, rn);
      if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varPosClampNeg)))
        pv = pt19_clampDouble(pv, -1.0, 0.0);
      if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varPosClampPos)))
        pv = pt19_clampDouble(pv, 0.0, 1.0);
      if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varNegClampNeg)))
        nv = pt19_clampDouble(nv, -1.0, 0.0);
      if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varNegClampPos)))
        nv = pt19_clampDouble(nv, 0.0, 1.0);
      val = pv - nv;
      break;
    }
    default:
      break;
    }

    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varLimitedRange))) {
      val = 2.0 * val - 1.0;
    }
    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varExtendedRange))) {
      val = 0.5 + 0.5 * val;
    }
    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varReverse))) {
      val = -val;
    }
    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varClampNegative))) {
      val = pt19_clampDouble(val, -1.0, 0.0);
    }
    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varClampPositive))) {
      val = pt19_clampDouble(val, 0.0, 1.0);
    }
    if (RValue_toBool(Instance_getSelfVar(m, g_pt19.varInvert))) {
      val = 1.0 - val;
    }
    double scale = RValue_toReal(Instance_getSelfVar(m, g_pt19.varScale));
    val = pt19_clampDouble(scale * val, -1.0, 1.0);

    double prevV;
    if (valPrevR.type == RVALUE_UNDEFINED) {
      prevV = val;
      Instance_setSelfVar(m, g_pt19.varValuePrevious, RValue_makeReal(val));
    } else {
      prevV = RValue_toReal(valPrevR);
    }
    Instance_setSelfVar(m, g_pt19.varValue, RValue_makeReal(val));
    Instance_setSelfVar(m, g_pt19.varValueDelta, RValue_makeReal(val - prevV));
    held = fabs(val) > 0.2;
    Instance_setSelfVar(m, g_pt19.varHeld, RValue_makeBool(held));
  }

  if (heldPrev != held) {
    if (held) {
      Instance_setSelfVar(m, g_pt19.varPress, RValue_makeBool(true));
    } else {
      Instance_setSelfVar(m, g_pt19.varRelease, RValue_makeBool(true));
    }
  }
  return RValue_makeUndefined();
}
#endif

// ============================================================================
// Registration
// ============================================================================
void PizzaNative_registerBuiltins(VMContext *ctx) {
  // 1. Math fast-paths
  VM_registerBuiltin(ctx, "Approach", builtin_pizza_Approach);
  VM_registerBuiltin(ctx, "gml_Script_Approach", builtin_pizza_Approach);

  VM_registerBuiltin(ctx, "Wave", builtin_pizza_Wave);
  VM_registerBuiltin(ctx, "gml_Script_Wave", builtin_pizza_Wave);
  VM_registerBuiltin(ctx, "wave", builtin_pizza_Wave);
  VM_registerBuiltin(ctx, "gml_Script_wave", builtin_pizza_Wave);

  // 2. Collision / Culling fast-paths
#ifdef PIZZA_19_PLUS
  VM_registerBuiltin(ctx, "bbox_in_camera", builtin_pt19_bbox_in_camera);
  VM_registerBuiltin(ctx, "gml_Script_bbox_in_camera",
                     builtin_pt19_bbox_in_camera);
#else
  VM_registerBuiltin(ctx, "bbox_in_camera", builtin_pizza_bbox_in_camera);
  VM_registerBuiltin(ctx, "gml_Script_bbox_in_camera",
                     builtin_pizza_bbox_in_camera);
#endif
  VM_registerBuiltin(ctx, "point_in_camera", builtin_pizza_point_in_camera);
  VM_registerBuiltin(ctx, "gml_Script_point_in_camera",
                     builtin_pizza_point_in_camera);
  VM_registerBuiltin(ctx, "point_in_camera_ext",
                     builtin_pizza_point_in_camera_ext);
  VM_registerBuiltin(ctx, "gml_Script_point_in_camera_ext",
                     builtin_pizza_point_in_camera_ext);

  // 2b. Full Game hot input/spawn/string fast-paths
  VM_registerBuiltin(ctx, "tdp_input_get", builtin_pizza_tdp_input_get);
  VM_registerBuiltin(ctx, "gml_Script_tdp_input_get",
                     builtin_pizza_tdp_input_get);
  VM_registerBuiltin(ctx, "object_get_depth", builtin_pizza_object_get_depth);
  VM_registerBuiltin(ctx, "gml_Script_object_get_depth",
                     builtin_pizza_object_get_depth);
  VM_registerBuiltin(ctx, "instance_create", builtin_pizza_instance_create);
  VM_registerBuiltin(ctx, "gml_Script_instance_create",
                     builtin_pizza_instance_create);
  VM_registerBuiltin(ctx, "concat", builtin_pizza_concat);
  VM_registerBuiltin(ctx, "gml_Script_concat", builtin_pizza_concat);

  // 3. Render coordinate mappings
  VM_registerBuiltin(ctx, "window_to_gui_x", builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "gml_Script_window_to_gui_x",
                     builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "window_to_gui_y", builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "gml_Script_window_to_gui_y",
                     builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "window_to_gui_xscale", builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "gml_Script_window_to_gui_xscale",
                     builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "window_to_gui_yscale", builtin_pizza_window_to_gui);
  VM_registerBuiltin(ctx, "gml_Script_window_to_gui_yscale",
                     builtin_pizza_window_to_gui);

  VM_registerBuiltin(ctx, "reset_blendmode", builtin_pizza_reset_blendmode);
  VM_registerBuiltin(ctx, "gml_Script_reset_blendmode",
                     builtin_pizza_reset_blendmode);

  // 4. Desktop window chrome & debug logging no-ops
  VM_registerBuiltin(ctx, "gameframe_draw", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_draw", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_update", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_update", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_delayed_update", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_delayed_update",
                     builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_cover_ensure", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_cover_ensure",
                     builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_tools_keyctl_reset", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_tools_keyctl_reset",
                     builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_tools_keyctl_update", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_tools_keyctl_update",
                     builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_log", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_log", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gameframe_button_update", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_gameframe_button_update",
                     builtin_pizza_noop);
#ifdef PLATFORM_VITA
  VM_registerBuiltin(ctx, "trace", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_trace", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "GamepadSetVibration", builtin_pizza_noop);
  VM_registerBuiltin(ctx, "gml_Script_GamepadSetVibration", builtin_pizza_noop);
#if !defined(PIZZA_DEMO_2021) && !defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) &&   \
    !defined(PIZZA_SAGE_2019) && !defined(PIZZA_19_PLUS)
  VM_registerBuiltin(ctx, "scr_draw_granny_texture",
                     builtin_pizza_scr_draw_granny_texture);
  VM_registerBuiltin(ctx, "gml_Script_scr_draw_granny_texture",
                     builtin_pizza_scr_draw_granny_texture);
#endif
#endif

#if defined(PIZZA_19_PLUS)
  // 5a. Pizza Tower '19 Plus SAGE Demo Native C fast-paths
  pt19_initCache(ctx);

  VM_registerBuiltin(ctx, "object_is_parent_or_ancestor",
                     builtin_pt19_object_is_parent_or_ancestor);
  VM_registerBuiltin(ctx, "gml_Script_object_is_parent_or_ancestor",
                     builtin_pt19_object_is_parent_or_ancestor);
  VM_registerBuiltin(ctx, "ext_buffer_pack", builtin_pt19_ext_buffer_pack);
  VM_registerBuiltin(ctx, "gml_Script_ext_buffer_pack",
                     builtin_pt19_ext_buffer_pack);
  VM_registerBuiltin(ctx, "ext_pack_args", builtin_pt19_ext_pack_args);
  VM_registerBuiltin(ctx, "gml_Script_ext_pack_args",
                     builtin_pt19_ext_pack_args);
  VM_registerBuiltin(ctx, "scr_solid", builtin_pt19_scr_solid);
  VM_registerBuiltin(ctx, "gml_Script_scr_solid", builtin_pt19_scr_solid);
  VM_registerBuiltin(ctx, "scr_collide", builtin_pt19_scr_collide);
  VM_registerBuiltin(ctx, "gml_Script_scr_collide", builtin_pt19_scr_collide);
  VM_registerBuiltin(ctx, "scr_collide_enemy", builtin_pt19_scr_collide_enemy);
  VM_registerBuiltin(ctx, "gml_Script_scr_collide_enemy",
                     builtin_pt19_scr_collide_enemy);
  VM_registerBuiltin(ctx, "string_width_fancy",
                     builtin_pt19_string_width_fancy);
  VM_registerBuiltin(ctx, "gml_Script_string_width_fancy",
                     builtin_pt19_string_width_fancy);
  VM_registerCodeOverride(ctx, "gml_Script_string_width_fancy",
                          builtin_pt19_string_width_fancy);
  VM_registerBuiltin(ctx, "draw_text_fancy", builtin_pt19_draw_text_fancy);
  VM_registerBuiltin(ctx, "gml_Script_draw_text_fancy",
                     builtin_pt19_draw_text_fancy);
  VM_registerCodeOverride(ctx, "gml_Script_draw_text_fancy",
                          builtin_pt19_draw_text_fancy);
  VM_registerBuiltin(ctx, "string_wordwrap_width",
                     builtin_pt19_string_wordwrap_width);
  VM_registerBuiltin(ctx, "gml_Script_string_wordwrap_width",
                     builtin_pt19_string_wordwrap_width);
  VM_overrideBuiltin(ctx, "gamepad_get_device_count",
                     builtin_pt19_gamepad_get_device_count);
  VM_registerCodeOverride(
      ctx,
      "gml_Script_anon@1823@__input_class_verb_state___input_class_verb_state",
      builtin_pt19_verb_state_clear);
  VM_registerCodeOverride(
      ctx,
      "gml_Script_anon@2463@__input_class_verb_state___input_class_verb_state",
      builtin_pt19_verb_state_tick);
  VM_registerCodeOverride(
      ctx,
      "gml_Script_anon@1434@__input_class_gamepad_mapping___input_class_gamepad_mapping",
      builtin_pt19_gamepad_mapping_tick);
  VM_registerCodeOverride(ctx, "gml_Object_obj_pointloss_Draw_64",
                          builtin_pt19_obj_pointloss_Draw_64);
  VM_registerCodeOverride(ctx, "gml_Object_obj_lightingchateau_Create_0",
                          builtin_pt19_obj_lightingchateau_Create_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_lightingchateau_Draw_73",
                          builtin_pt19_obj_lightingchateau_Draw_73);
  VM_registerCodeOverride(ctx, "gml_Object_obj_bosslight_Create_0",
                          builtin_pt19_obj_bosslight_Create_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_bosslight_Step_2",
                          builtin_pt19_obj_bosslight_Step_2);
  VM_registerCodeOverride(ctx, "gml_Object_obj_bosslight_Draw_73",
                          builtin_pt19_obj_bosslight_Draw_73);
  VM_registerCodeOverride(ctx, "gml_Object_obj_lightsource_Step_0",
                          builtin_pt19_obj_lightsource_Step_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_disclaimer_Draw_64",
                          builtin_pt19_obj_disclaimer_Draw_64);
  VM_registerBuiltin(ctx, "push_notif", builtin_pt19_push_notif);
  VM_registerBuiltin(ctx, "gml_Script_push_notif", builtin_pt19_push_notif);
  VM_registerCodeOverride(ctx, "gml_Object_obj_destructibleplatform_Step_2",
                          builtin_pt19_obj_destructibleplatform_Step_2);
  VM_registerCodeOverride(ctx, "gml_Object_obj_sagegate_Draw_0",
                          builtin_pt19_obj_sagegate_Draw_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_startgate_Draw_0",
                          builtin_pt19_obj_startgate_Draw_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_collect_Step_0",
                          builtin_pt19_obj_collect_Step_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_escapecollect_Step_0",
                          builtin_pt19_obj_escapecollect_Step_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_solid_Step_0",
                          builtin_pt19_sync_solid_visible);
  VM_registerCodeOverride(ctx, "gml_Object_obj_slope_Step_0",
                          builtin_pt19_sync_solid_visible);
  VM_registerCodeOverride(ctx, "gml_Object_obj_platform_Step_0",
                          builtin_pt19_sync_solid_visible);
  VM_registerCodeOverride(ctx, "gml_Object_obj_secretblock_Step_0",
                          builtin_pt19_sync_solid_visible);
  VM_registerBuiltin(ctx, "fire_ray", builtin_pt19_fire_ray);
  VM_registerBuiltin(ctx, "gml_Script_fire_ray", builtin_pt19_fire_ray);
  VM_registerCodeOverride(ctx, "gml_Script_fire_ray", builtin_pt19_fire_ray);
  VM_registerBuiltin(ctx, "string_lpad", builtin_pt19_string_lpad);
  VM_registerBuiltin(ctx, "gml_Script_string_lpad", builtin_pt19_string_lpad);
  VM_registerCodeOverride(ctx, "gml_Script_string_lpad", builtin_pt19_string_lpad);
  VM_registerBuiltin(ctx, "string_padzeros", builtin_pt19_string_padzeros);
  VM_registerBuiltin(ctx, "gml_Script_string_padzeros", builtin_pt19_string_padzeros);
  VM_registerCodeOverride(ctx, "gml_Script_string_padzeros", builtin_pt19_string_padzeros);
  VM_registerBuiltin(ctx, "scr_hudroomcheck", builtin_pt19_scr_hudroomcheck);
  VM_registerBuiltin(ctx, "gml_Script_scr_hudroomcheck", builtin_pt19_scr_hudroomcheck);
  VM_registerCodeOverride(ctx, "gml_Script_scr_hudroomcheck", builtin_pt19_scr_hudroomcheck);
  VM_registerBuiltin(ctx, "scr_parrallax", builtin_pt19_scr_parrallax);
  VM_registerBuiltin(ctx, "gml_Script_scr_parrallax", builtin_pt19_scr_parrallax);
  VM_registerBuiltin(ctx, "apply_videoglobals", builtin_pt19_apply_videoglobals);
  VM_registerBuiltin(ctx, "gml_Script_apply_videoglobals",
                     builtin_pt19_apply_videoglobals);
  VM_registerCodeOverride(ctx, "gml_Script_apply_videoglobals",
                          builtin_pt19_apply_videoglobals);
  VM_registerCodeOverride(ctx, "gml_Object_obj_optionsmenu_Create_0",
                          builtin_pt19_obj_optionsmenu_Create_0);
  VM_registerCodeOverride(ctx, "gml_Object_obj_ratblock_Step_0",
                          builtin_pt19_obj_ratblock_Step_0);
  VM_registerBuiltin(ctx, "pal_swap_set", builtin_pt19_pal_swap_set);
  VM_registerBuiltin(ctx, "gml_Script_pal_swap_set", builtin_pt19_pal_swap_set);
  VM_registerBuiltin(ctx, "scr_solid_player", builtin_pt19_scr_solid_player);
  VM_registerBuiltin(ctx, "gml_Script_scr_solid_player",
                     builtin_pt19_scr_solid_player);
  VM_registerBuiltin(ctx, "check_slope_player",
                     builtin_pt19_check_slope_player);
  VM_registerBuiltin(ctx, "gml_Script_check_slope_player",
                     builtin_pt19_check_slope_player);
  VM_registerBuiltin(ctx, "fmod_studio_system_set_listener_attributes",
                     builtin_pizza_noop);
  VM_registerBuiltin(
      ctx, "gml_Script_fmod_studio_system_set_listener_attributes",
      builtin_pizza_noop);
  VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_3d_attributes",
                     builtin_pizza_noop);
  VM_registerBuiltin(
      ctx, "gml_Script_fmod_studio_event_instance_set_3d_attributes",
      builtin_pizza_noop);
  VM_registerBuiltin(ctx, "input_gamepad_is_connected",
                     builtin_pt19_input_gamepad_is_connected);
  VM_registerBuiltin(ctx, "gml_Script_input_gamepad_is_connected",
                     builtin_pt19_input_gamepad_is_connected);
  VM_registerBuiltin(ctx, "input_check", builtin_pt19_input_check);
  VM_registerBuiltin(ctx, "gml_Script_input_check", builtin_pt19_input_check);
  VM_registerBuiltin(ctx, "input_check_pressed",
                     builtin_pt19_input_check_pressed);
  VM_registerBuiltin(ctx, "gml_Script_input_check_pressed",
                     builtin_pt19_input_check_pressed);
  VM_registerBuiltin(ctx, "input_check_released",
                     builtin_pt19_input_check_released);
  VM_registerBuiltin(ctx, "gml_Script_input_check_released",
                     builtin_pt19_input_check_released);
  VM_registerBuiltin(ctx, "__input_hotswap_tick",
                     builtin_pt19_input_hotswap_tick);
  VM_registerBuiltin(ctx, "gml_Script___input_hotswap_tick",
                     builtin_pt19_input_hotswap_tick);
  VM_registerBuiltin(ctx, "__input_player_tick_sources",
                     builtin_pt19_input_player_tick_sources);
  VM_registerBuiltin(ctx, "gml_Script___input_player_tick_sources",
                     builtin_pt19_input_player_tick_sources);
#endif

#if defined(PIZZA_DEMO_2021)
  // 5. Demo 2021 Native C collision, particle, secrettile & PlayStation keyname
  // fast-paths
  d21_initCache(ctx);

  VM_registerBuiltin(ctx, "scr_solid", builtin_d21_scr_solid);
  VM_registerBuiltin(ctx, "gml_Script_scr_solid", builtin_d21_scr_solid);
  VM_registerBuiltin(ctx, "scr_solid_player", builtin_d21_scr_solid_player);
  VM_registerBuiltin(ctx, "gml_Script_scr_solid_player",
                     builtin_d21_scr_solid_player);
  VM_registerBuiltin(ctx, "check_slope", builtin_d21_check_slope);
  VM_registerBuiltin(ctx, "gml_Script_check_slope", builtin_d21_check_slope);
  VM_registerBuiltin(ctx, "check_slope_player", builtin_d21_check_slope);
  VM_registerBuiltin(ctx, "gml_Script_check_slope_player",
                     builtin_d21_check_slope);
  VM_registerBuiltin(ctx, "scr_slope", builtin_d21_scr_slope);
  VM_registerBuiltin(ctx, "gml_Script_scr_slope", builtin_d21_scr_slope);
  VM_registerBuiltin(ctx, "scr_solid_slope", builtin_d21_scr_solid_slope);
  VM_registerBuiltin(ctx, "gml_Script_scr_solid_slope",
                     builtin_d21_scr_solid_slope);
  VM_registerBuiltin(ctx, "scr_keyname", builtin_d21_scr_keyname);
  VM_registerBuiltin(ctx, "gml_Script_scr_keyname", builtin_d21_scr_keyname);
#endif
}
