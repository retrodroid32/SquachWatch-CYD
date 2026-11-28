#!/usr/bin/env python3
"""Cumulative R16.1 feature guards: prevent accidental source rollback."""
from pathlib import Path
root=Path(__file__).resolve().parents[1]
markers={
    "src/ui_rawscan.cpp": [
        "\"SCAN.LOG\"",
        "\"RESULTS.LOG\"",
        "\"BLE LIVE\"",
        "\"WIFI LISTENING\"",
        "drawFeed(",
        "drawList(",
        "drawCompactSignal(",
        "scramble(label",
        "NAME_AT",
        "feed::holding",
        "wifiCascadeMs(",
        "eng.rawWifiChannel",
        "Privacy::mac",
        "Privacy::name",
        "uiRawScanHitConfirm",
        "uiRawScanRowAt",
        "drawTargetFlags",
        '"TARGET ACTIONS"',
        '"HOLD FOR ACTIONS"'
    ],
    "src/main.cpp": [
        "InfoCard::feed",
        "s_alertFromTerminal=true",
        "enterAlert(terminalPick,false,true)",
        "uiClearTerminalTouch",
        "!s_alertFromScan &&",
        "InfoCard::tapCloses",
        "enterAlert(copy,false,true)",
        "enterRawScanCached(s_alertScanBle)",
        "s_alertFromScan && state == AppState::ALERT",
        "RawScanConfirmTap::WATCH",
        "RawScanConfirmTap::HUNT",
        "RawScanConfirmTap::IGNORE",
        "InfoPage::EVIDENCE",
        "InfoPage::EXPLAIN",
        "engine.stopRawScan()",
        "if (gestureActive && tp.valid && !rowHoldFired)",
        "rowHoldFired = gestureMoved = true;",
        "rowHoldFired = true;\n                        gestureActive = false;"
    ],
    "src/ui_clear.cpp": ["drawTerminalRows", "uiClearTerminalTouch", "Privacy::mac", "termPicked.mac", "termMoved"],
    "src/december.cpp": ["dateAllows", "Settings::boringMode()", "void back(", "void front(", "void hat(", "HOLIDAY MODE!", "TURN OFF", "KEEP IT", "eng.lifetimeTypeCount(type)", "s*(SEG-1)+i-1", "s_snowStart"],
    "src/notices.cpp": ["December::active(millis())", "once(11)", "winter[random"],
    "src/squachy.cpp": ["December::hat", "hatC=xmas", "bDk=xmas"],
    "src/clock.cpp": ["guessActive", "guessBoots", "XMAS 0", "XMAS 1", "XMAS 2", "epoch >= farFuture()", "last < farFuture()"],
    "src/info_card.cpp": [
        "\"SURE\"",
        "\"LIKELY\"",
        "\"MAYBE\"",
        "\"WHY: %s\"",
        "\"TIP\"",
        "\"SEEN\"",
        "\"PLACES\"",
        "\"FIRST\"",
        "TrailHistory::cache()",
        "tapCloses",
        "hidden"
    ],
    "src/ui_alert.cpp": [
        "OWNER_WITH",
        "OWNER_AWAY",
        "OWNER ?",
        "+%u WAITING",
        "Settings::privacyMode()",
        "context+used",
        "elapsed/1500u",
        "!s_redacted && December::active(now)",
        't.textWidth(" | +255 WAITING")',
        "uiAlertSetSpam"
    ],
    "include/info_card.h": [
        "FREENOVE35_N",
        "SQW_INFO_CARD"
    ],
    "src/theme.cpp": [
        "InfoCard::active(now)",
        "InfoCard::draw"
    ]
}
for path, required in markers.items():
    data=(root/path).read_text(encoding="utf-8")
    for marker in required:
        assert marker in data, f"{path}: missing cumulative feature {marker}"
assert "chNow" not in (root/"src/ui_rawscan.cpp").read_text(), "No fabricated channel progress"
print("PASS: cumulative scanner, tracking, information and alert-card source guards")
