// SquachWatch-CYD — SD FILES (fork extra): the card's folders and files, a
// text preview, deleting one file, and WIPE ALL (two confirmations; the FAT
// stays, every file and folder goes). Every card operation is one the user
// asked for, under the SD log's lock, which it never waits for. Drawing uses
// what was last read; it never polls a card that may have gone.
#pragma once
#include <TFT_eSPI.h>
class SdLog;
namespace SdBrowser {
    bool begin(SdLog& sd);
    void end();
    bool reloadMountedCard();   // back to the root of a card that was just remounted
    void draw(TFT_eSPI& t, int physicalW=0, int physicalH=0);
    bool tap(int x, int y, int screenW, int screenH);   // true: leave the screen
}
