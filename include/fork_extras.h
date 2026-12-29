// SquachWatch-CYD — the fork's extras (TRIAL-43), their settings and the bits
// of logic loop() asks about. Settings > FORK EXTRAS (ui_extras.h) sets them.
//
//   IT'S FOLLOWING YOU  a fresh card when a device turns FOLLOWING (trail.h:
//                       three of your stops, a quarter hour, every stop
//                       between), once per device per power-on
//   HOME QUIET          a device only ever heard at HOME (places.h: a saved
//                       WiFi network in earshot) does not alert while you are
//                       at HOME; heard anywhere else, it does. Police gear,
//                       watched and ALWAYS ALERT devices always do.
//   DAILY RECAP         a card at the hour picked: the last 24 hours by kind
//   CLOSER BUZZ         a watched device whose arrow turns to CLOSER buzzes
//                       (WATCH TARGETS, target_roster.h), at most every 2 minutes
//   BACKGROUND SHUFFLE  a different background every hour, or at every boot
//   EXPORT MAP          every sighting with a place on it, and the squad's
//                       pins, to /squachwatch-sightings.kml on the card (the
//                       wipe takes it with the log)
//
// And HUNT TARGETS kept across restarts (the list, not the gauge).
#pragma once
#include <stdint.h>
#include "state.h"

class DetectionEngine;
class SdLog;

namespace ForkExtras {

void begin();                       // after Settings and the watch list
void tick(uint32_t now);            // saves HUNT TARGETS when they change

bool    followAlert();   void toggleFollowAlert();
bool    homeQuiet();     void toggleHomeQuiet();
uint8_t recapHour();     void cycleRecapHour();     // 0 off, else the hour (18..22)
bool    closerBuzz();    void toggleCloserBuzz();
uint8_t bgShuffle();     void cycleBgShuffle();     // 0 off, 1 hourly, 2 each boot
const char* recapLabel();
const char* shuffleLabel();

// HOME QUIET's question, for the alert gate.
bool homeQuieted(const Detection& d);
bool atHome();

// A row that has turned FOLLOWING and not been told yet; null if none. The
// caller raises its card, then followTold() so it is once per power-on.
const Detection* newFollower(const DetectionEngine& eng);
void followTold(const uint8_t* mac);

// The recap's hour has come and today has not had one. Marks it shown.
bool recapDue();

// A watched device (its WatchList index) whose arrow has just turned to
// CLOSER, or -1.
int closerDue(uint32_t now);

// Every hour, or once at boot: a new background.
void shuffleTick(uint32_t now);

// The KML file. Returns the placemarks written, or -1 with no card.
int exportMap(DetectionEngine& eng);
const char* exportPath();

}  // namespace ForkExtras
