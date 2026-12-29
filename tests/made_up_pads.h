//
// Pads that are not there, for the checks: a script says what is plugged in and what it
// sends. Not in the shipped bridge.
#pragma once

#include "pad_in.h"

// Takes the place of the PC's own pads where the variable BRIDGE_PADS names a file. Lines may
// be added to it while the bridge runs:
//   feature <key> <id> <hex>              what the pad answers when it is asked for that report
//   plug <key> usb|bluetooth <product>    a pad of Sony's
//   held <key> usb|bluetooth <product>    the same, but another program keeps it
//   <key> <hex>                           the report it sends from now on, every 4 ms
//   <key> silent                          it sends nothing any more
//   unplug <key>
//   xbox <buttons>                        an XInput pad with these pressed (hex)
//   unplug xbox
// What the bridge sends to the pads is added to <file>.out: <key> <hex>.
void MadeUpPads(PadIn::Source *s);
