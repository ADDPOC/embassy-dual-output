/*
 * Remote control for other programs on this PC (Embassy Group Streamer).
 *
 * Registers an obs-websocket "vendor" called "embassy-dual-output". Programs
 * that are already connected to OBS's WebSocket server can then call
 * CallVendorRequest with these request types:
 *
 *   GetStatus          -> version, both groups, destinations (never the keys)
 *   Start / Stop       {group: "portrait" | "landscape" | "all"}
 *   SetDestination     {group, index, enabled?, name?, server?, key?}
 *   AddDestination     {group, name, server?, key?}
 *   RemoveDestination  {group, index}
 *   SetGroup           {group, followMainStream?, videoBitrate?}
 *   SetPortraitScene   {scene}
 *
 * Stream keys can be written but are never sent back out. Every request runs
 * on OBS's UI thread so it can't race the "Multi Output Streams" dock.
 */
#pragma once

void RemoteControlRegister();
