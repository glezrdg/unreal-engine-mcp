#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class FAutoCombat
{
public:
    // Wires a distance-based damage Tick into a Blueprint's event graph.
    // Expected params:
    //   blueprint_name        (string, required) — BP to wire (e.g. "BP_Knight")
    //   target_class_name     (string, required) — target BP class name (e.g. "BP_DemonBoss_C" or "BP_DemonBoss")
    //   target_hp_variable    (string, required) — float variable on target (e.g. "BossHP")
    //   damage_per_second     (number, default 50) — damage per second while in range
    //   range_uu              (number, default 250) — Unreal units
    //   defeat_message        (string, default "Target defeated!") — PrintString on death
    static TSharedPtr<FJsonObject> SetupDistanceDamage(const TSharedPtr<FJsonObject>& Params);
};
