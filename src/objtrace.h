#pragma once
#include <string>

// Live objective tracer: what an open objective still waits for, asked of the game itself.
// data\objscripts.txt (tools\make_objscripts.py) names, per campaign map, the scripts that complete
// each objective, their conditions in words, and the scripts that turn on the flags, timers and
// counters those wait for. The mod evaluates every listed condition with the game's own evaluator
// (ScriptEngine::evaluateCondition 0x6092A9, thiscall on TheScriptEngine, the call 0x60930F makes
// for each condition) on the game thread, then walks from the completing script through the false
// flags and timers to the conditions that are false at the end of the chain.
void ObjTraceInit(const std::wstring& modDir);
// "Не выполнено: уничтожить: Celebrimbor; в зоне ...: войска (вы) не меньше 1." Empty when the tag
// has no data (the old guide words stay then).
std::wstring ObjTraceExplain(const std::string& objectiveTag);
// The place the game waits for now: the first unmet "area" condition (a hero, team or the player's
// units in a trigger area) the walk back from the completing scripts meets, as a point inside the area
// and "дойти до места «...» (Pippin)". The answers are kept 3 s. False when there is none.
bool ObjTraceStep(const std::string& objectiveTag, float& x, float& y, std::wstring& words);
// The same step with what the condition is: enter (NAMED_/TEAM_ENTERED_AREA, true only on the frame the unit
// crosses in: one already standing there must step out and in again), alone (the area is all its clause waits
// for now; false while, e.g., "Minas Tirith - Speech - Stop" is set) and the area's reach from (x, y).
struct ObjTraceStepInfo {
    float x = 0, y = 0;
    std::wstring words;
    bool enter = false, alone = false;
    float reach = 0;
};
bool ObjTraceStepFull(const std::string& objectiveTag, ObjTraceStepInfo& out);
// The same walk from the scripts that lift a shut way (objscripts.txt "G" lines, HUMAN_IMPASSABLE_AREA
// off): 1 and the place they wait for now (the way's own opening place, or what the story needs first:
// Lighting the Beacons' Sixth Level Gate waits for Rath Dinen and the armour before Pippin at Beregond);
// 0 when those scripts are known but none waits for a walk now (fired, or only timers and fights left);
// -1 when the area has no data.
int ObjTraceGateStep(const std::string& area, float& x, float& y, std::wstring& words);
// A new game: the scripts seen active so far belong to the old one.
void ObjTraceForget();
// Whether the running map's script (upper case) is active from the map's start and one-shot (objscripts.txt
// "| once"): off then means it has fired, even when the mod never saw it on (a load, a hot reload).
bool ObjTraceIsOnce(const std::string& upperName);
