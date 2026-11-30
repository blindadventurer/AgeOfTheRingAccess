#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Command panel mode (battle only). The buttons of the selected unit or building (its
// template's CommandSet in commandset.ini: abilities, training, upgrades, buildings) and of
// the player's spell book, read from the mod's INI, spoken with name, hotkey, cost, target
// and autocast. A button is pressed with its own hotkey (the letter after '&' in its label,
// sent as a key press); spell book buttons, which have none, with a click on the palantir's
// SpellBookUI button. An ability that needs a target offers the nearest fitting one.
// Keys:
//   '  (apostrophe, the Russian Э key)  mode on / off; while choosing a target: cancel; inside a
//                                menu button's list: back
//   PageDown / PageUp            next / previous button (while aiming: next / previous target)
//   Ctrl+PageDown / PageUp       the groups in a ring: each selected object (one per template, the
//                                one the game's panel shows first), then the spell book; a button of
//                                another selected object selects it alone before the press
//   Home                         repeat; Shift+Home: what the button does (its tooltip)
//   End                          press the button (while aiming: use it on the target). A menu
//                                button (a fortress's Heroes, Fortress Upgrades) opens its own
//                                list; its entries are pressed on the palantir's ring
//   Shift+End                    autocast on / off (a right click on the palantir ring button)
// The scanner keys are off while the mode is on. Arrows keep moving the camera: the game
// reads them itself.
void CommandsKeys(bool gameFocused);
bool CommandsActive();
// The CommandButton of the selection's command panel window showing that button (its name in
// commandbutton.ini, "Command_CaptureBuilding"), 0 when the panel has none.
uint32_t CommandsButtonPointer(const char* name);

// The mission assistant's abilities (2026-11-30): a hero's special powers that are ready now (its timer
// at 0), with what command mode's quick cast would aim them at.
struct CommandsReadyPower {
    uint32_t hero = 0;
    std::string button;   // commandbutton.ini name
    std::wstring label;   // the button's spoken label
    bool helps = false;   // aimed at allies or oneself (heals, buffs)
    bool heals = false;   // a heal (AI type HEAL, or HEAL / ATHELAS / KINGSFOIL in the name)
    bool aimed = false;   // waits for a target or a place
};
std::vector<CommandsReadyPower> CommandsReadyPowers(uint32_t hero);
// Selects the hero alone, presses the button as command mode's quick cast (Ctrl+End) does and gives it
// the nearest fitting target; the selection before is put back. False: not selected or no such button.
bool CommandsCastReady(uint32_t hero, const std::string& button);
