#pragma once

#include "stream-group.hpp"

/* Two stream groups: portrait canvas and extra landscape destinations */
StreamGroup &PortraitGroup();
StreamGroup &LandscapeGroup();

/* Writes stream settings (destinations, bitrates) to the plugin config file */
void SaveStreamSettings();

/* Re-reads both groups into the "Multi Output Streams" dock after a change made
 * from outside the dock (remote control). Call on the UI thread. */
void ReloadStreamsDock();
