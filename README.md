# CourtScore (public build)

A DIY multi-sport LED scoreboard: **tennis, pickleball, softball and soccer**, with an
announcer voice, an on-board thumb-wheel menu, and control from an **iPhone and Apple Watch
over Bluetooth**. No Wi-Fi is needed at the court. With Wi-Fi it also shows **live scores**
(NFL, NBA, MLB, NHL, college football and basketball, Premier League, La Liga, Bundesliga,
MLS, Champions League, ATP, WTA) and installs firmware updates from the phone.

## Hardware
- Seengreat RGB Matrix HUB75 S3 board (ESP32-S3-WROOM-1-N16R8, ES8311 audio, wheel, SD slot)
- One 64x32 HUB75 panel, or two chained (128x32)
- A speaker on the board's speaker connector, and a micro-SD card with the voice clips

## Repo layout
| Path | What it is |
|---|---|
| `firmware/CourtScore/` | Arduino sketch. Open `CourtScore.ino`; all the logic is in `scoreboard.cpp`. |
| `firmware/CourtScore/tools/teams.py` | Team names and colours. It generates `teams.h` and `ios/TeamData.swift`. |
| `firmware/CourtScore/tools/make_voice_clips.py` | Generates the announcer WAV clips for the SD card. |
| `ios/` | SwiftUI sources for the iPhone app (`CourtScoreApp.swift`, `TeamData.swift`) and the Watch app (`CourtScoreWatchApp.swift`). |

## Building the firmware
In Arduino IDE, set **Tools** as follows:
- Board: ESP32S3 Dev Module
- Flash: 16MB
- PSRAM: OPI PSRAM
- Partition scheme: 16M Flash (3MB APP/9.9MB FATFS)
- USB CDC On Boot: Enabled

Libraries:
- ESP32 Arduino core 3.x
- ESP32 HUB75 LED MATRIX PANEL DMA Display 3.0.12
- NimBLE-Arduino 2.x
- ArduinoJson 7.x

Flash over USB the first time. After that, use **Sketch > Export Compiled Binary** and
install the `.bin` from the app (Settings > Firmware).

## Team logos (public vs private build)
This public repo has **no team logos**. Logos are trademarks, so the public build draws each
team as its **initials on the team's colours**.

The private copy (`courtscore-private`) has the same code plus `team_logos.h`. When that
file is in the sketch folder, the firmware picks it up by itself (`__has_include`). The app
does the same: it shows a logo if an image named `LEAGUE_ABBR` (for example `NFL_ATL`) is in
its asset catalog, and initials otherwise.

## Names
Player and team names can be up to 12 letters. A name too long for its space on the panel
waits 2 seconds, scrolls slowly to the end, pauses, and scrolls back.
