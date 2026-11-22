// Helm's Deep, the main gate (eased trials). After the Deeping Wall the gate must stand 240 s
// ("Helms Deep - Main Gate - Timer Start" sets PlyrCreeps "Flag - Gate Hold" = 1, "Timer Expired"
// sets it back to 0); the gate destroyed while the flag is 1 loses the mission (Lose Condition
// clause 14). While the eased trials are on, the mod makes the gate Indestructible for exactly that
// time and gives it back when the flag drops, as the map's own "Debug - Gate Cheat" does. Then the
// final rams break it by the story and the keep begins. Before that, while "Flag - Gate Attack
// Started" is 0 (the causeway rams during the Deeping Wall fight), the gate destroyed loses too
// (clause 10): the mod keeps it Indestructible then as well, and leaves it to the map when the gate
// cinematic starts the attack (the cinematic makes it Indestructible itself until "Vulnerable").
#pragma once

void GateHoldTick();  // every loop pass; works about once a second
