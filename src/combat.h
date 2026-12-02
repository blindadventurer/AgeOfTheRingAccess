#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// Combat events for the heroes the player keeps alive. ActiveBody::attemptDamage (0x8C3FA3,
// thiscall on the body interface, one DamageInfo*; Ghidra 2026-11-25) is hooked at its first
// instruction: the damaged object is [body - 8], DamageInfo +8 the source object's id, +0x10 the
// damage type. The hook only compares the object with the watched heroes and queues a hit; the
// mod's thread names the attacker and speaks "<hero>: атакует <attacker>" once per fight (a new
// fight after 15 s without hits). Deaths of watched heroes are told from the object's dead bit.
// Install on the game thread after the version gate.
void CombatInstallHook();
// From the scanner's scan, about once a second: the heroes to watch (object addresses with their
// names) and every object id's name, for naming attackers.
void CombatWatch(const std::vector<std::pair<uint32_t, std::wstring>>& heroes, std::map<uint32_t, std::wstring>&& names);
void CombatTick();  // often; works every 300 ms
// A new game or the end of a battle: the heroes watched belong to the old map, their objects are freed
// ("Погиб: Burôdapân, Gimli" at the load of a War of the Ring battle, log 2026-12-02 01:53:47). Silent.
void CombatForget();
