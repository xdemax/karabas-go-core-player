// The saved state of the player, kept by the firmware in /config/musicplayer.ini:
// [player] dir=... file=... volume=...  (kgo2 core settings, SD1).
#pragma once

int settings_load(int *spec_style, int *chan_style, int *volume);
int settings_save(int spec_style, int chan_style, int volume);
