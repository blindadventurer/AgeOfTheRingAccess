// Helm's Deep, the culvert in the Deeping Wall. A mine carrier walks to it; once the mine stands
// there, a torchbearer runs at it every 10-25 s until the wall falls by the story, and one that
// reaches the mine loses the mission. The guard tells each carrier and torchbearer with its distance
// to the mine and orders every own unit near the culvert that can hit it from where it stands to
// attack it (their own AI, the player's selection stays). On whenever the map holds the culvert.
#pragma once

void CulvertGuardTick();  // every loop pass; works about every 400 ms
bool CulvertGuardOn();
void CulvertGuardToggle();  // speaks the result; on at every launch
