# Fork changes — `execute_editor_python`

This fork adds a single new MCP tool to the upstream [flopperam/unreal-engine-mcp](https://github.com/flopperam/unreal-engine-mcp):

## `execute_editor_python(code: str)`

Executes arbitrary Python code inside the running Unreal Editor via the engine's
`PythonScriptPlugin` (`IPythonScriptPlugin::ExecPythonCommandEx`). Gives the MCP
client access to the full `unreal` Python module — every editor API Epic exposes:
create assets, import FBX, create Widget/Animation Blueprints, set component
properties, edit Input Mappings, spawn actors, iterate the scene, etc.

Runs synchronously on the UE Game Thread. Output (info / warning / error) is
captured from the Python log and returned to the MCP client.

### Why
The curated tool surface (create_blueprint, add_node, create_variable, …) covers
the 80% case but has gaps: Animation Blueprints, Widget/HUD Blueprints, Behavior
Trees, Input Mappings, FBX import, skeletal mesh assignment, collision profile
edits, Niagara, sound cues, etc. One generic Python bridge unlocks ~95% of the
editor in a single tool.

### Example

```python
# Get the current level name and count all actors
execute_editor_python("""
import unreal
world = unreal.EditorLevelLibrary.get_editor_world()
actors = unreal.EditorLevelLibrary.get_all_level_actors()
unreal.log(f'Level: {world.get_name()} ({len(actors)} actors)')
""")
```

## `setup_auto_combat(blueprint_name, target_class_name, target_hp_variable, damage_per_second=50, range_uu=250, defeat_message="...")`

Wires a full distance-based damage Tick loop into a Blueprint's event graph in a single call.
Given an attacker BP and a target class + HP variable, builds:

```
Event Tick ──> GetActorOfClass(TargetClass) ──> Cast to TargetClass
            ──> GetDistanceTo(self, target) ──> Branch (distance < range)
            ──> true: targetHP -= DamagePerSec * DeltaSeconds
            ──> Branch (targetHP <= 0)
            ──> true: Destroy target + PrintString(defeat_message)
```

Call it twice for a two-way fight: once on BP_A (targets class B), once on BP_B (targets class A).
The wire-up is idempotent — re-running the tool purges previously-generated combat nodes (including
any stale ReceiveTick events) before reconstructing, so it's safe to re-run after tuning damage/range.

### Example

```python
setup_auto_combat(
    blueprint_name="BP_Knight",
    target_class_name="BP_DemonBoss_C",
    target_hp_variable="BossHP",
    damage_per_second=100,
    range_uu=250,
    defeat_message="VICTORY! The demon falls.",
)
setup_auto_combat(
    blueprint_name="BP_DemonBoss",
    target_class_name="BP_Knight_C",
    target_hp_variable="PlayerHP",
    damage_per_second=40,
    range_uu=250,
    defeat_message="DEFEAT — the knight has fallen.",
)
```

## Files changed vs upstream

| File | Change |
|---|---|
| `UnrealMCP/UnrealMCP.uplugin` | Declare `PythonScriptPlugin` dep |
| `UnrealMCP/Source/UnrealMCP/UnrealMCP.Build.cs` | Add `PythonScriptPlugin` to private deps (editor block) |
| `UnrealMCP/Source/UnrealMCP/Private/EpicUnrealMCPBridge.cpp` | Include `IPythonScriptPlugin.h` + `AutoCombat.h`; dispatcher cases for `execute_editor_python` and `setup_auto_combat` |
| `UnrealMCP/Source/UnrealMCP/Private/Commands/BlueprintGraph/AutoCombat.cpp` | **New.** Builds the combat Tick graph in one pass (nodes + pin connections + compile). |
| `UnrealMCP/Source/UnrealMCP/Public/Commands/BlueprintGraph/AutoCombat.h` | **New.** Header for `FAutoCombat::SetupDistanceDamage`. |
| `FlopperamUnrealMCP/FlopperamUnrealMCP.uproject` | Enable PythonScriptPlugin |
| `FlopperamUnrealMCP/Plugins/UnrealMCP/*` | Mirror of the four plugin-source changes above |
| `Python/unreal_mcp_server_advanced.py` | New `@mcp.tool() execute_editor_python` and `@mcp.tool() setup_auto_combat` |

## Requirements

- Unreal Engine 5.5+ (5.7 tested) with **Python Editor Script Plugin** enabled
  — the `.uproject` + `.uplugin` changes do this automatically on first load.
- Visual Studio 2022 17.14+ with **Game development with C++** workload and
  **MSVC v14.44+** toolset (required by UE 5.7; 5.5/5.6 may accept older).

## Build

Same as upstream — open the `.uproject`, accept rebuild prompt, or via UBT:

```powershell
& "C:\Program Files\Epic Games\UE_5.X\Engine\Build\BatchFiles\Build.bat" `
  FlopperamUnrealMCPEditor Win64 Development `
  -Project="path/to/FlopperamUnrealMCP.uproject" -WaitMutex
```

## Credits

Upstream: [flopperam/unreal-engine-mcp](https://github.com/flopperam/unreal-engine-mcp) — all the heavy lifting (TCP bridge, command dispatch, Blueprint graph tooling) is theirs.
