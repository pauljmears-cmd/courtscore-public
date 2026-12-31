#!/usr/bin/env python3
"""
make_voice_clips.py - builds the announcer clips for CourtScore

Writes every clip the firmware uses as /voice/<name>.wav (16-bit PCM, mono, 22050 Hz).
Copy the resulting "voice" folder to the root of a FAT32 micro-SD card and put it in the board.

Mac (best quality, uses the built-in voices):
    python3 make_voice_clips.py --voice Samantha
    say -v '?'            # lists the voices you can pick from

Linux / Raspberry Pi:
    sudo apt install espeak-ng
    python3 make_voice_clips.py

Player and team names are spoken too. Give the letters shown on the board and how to say them:
    python3 make_voice_clips.py --name PAUL=Paul --name MIKE=Mike \
                                --team HWK=Hawks --team EGL=Eagles
  Tennis players use name_<LETTERS>.wav, softball/soccer teams use team_<LETTERS>.wav.
  Any name without a clip falls back to "player one", "home team", and so on.
"""
import argparse
import os
import platform
import shutil
import subprocess
import sys
import wave

RATE = 22050

ORDINALS = ["first", "second", "third", "fourth", "fifth", "sixth", "seventh",
            "eighth", "ninth", "tenth", "eleventh", "twelfth"]
NUMBER_WORDS = ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
                "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen",
                "seventeen", "eighteen", "nineteen", "twenty"]

CLIPS = {
    # general
    "welcome":        "Scoreboard ready.",
    "tennis":         "Tennis.",
    "softball":       "Softball.",
    "soccer":         "Soccer.",
    "main_menu":      "Main menu.",
    "undo":           "Undone.",
    "new_match":      "New match.",
    "play_ball":      "Play ball!",
    "sound_on":       "Sound on.",
    "match_over":     "The match is over.",
    "game_over":      "The game is over.",
    "to":             "to",
    "win":            "win,",
    # tennis
    "love":           "love",
    "fifteen":        "fifteen",
    "thirty":         "thirty",
    "forty":          "forty",
    "all":            "all",
    "deuce":          "Deuce.",
    "advantage":      "Advantage,",
    "game":           "Game,",
    "game_and_set":   "Game and set,",
    "game_set_match": "Game, set and match,",
    "tiebreak":       "Tiebreak!",
    "player_one":     "player one",
    "player_two":     "player two",
    # pickleball
    "pickleball":     "Pickleball.",
    "side_out":       "Side out.",
    "second_server":  "Second server.",
    "game_point":     "Game point.",
    "game_and_match": "Game and match,",
    "team_one":       "team one",
    "team_two":       "team two",
    # softball
    "ball_1":         "Ball one.",
    "ball_2":         "Ball two.",
    "ball_3":         "Ball three.",
    "ball_four":      "Ball four. Take your base.",
    "strike_1":       "Strike one.",
    "strike_2":       "Strike two.",
    "strike_three":   "Strike three!",
    "foul_ball":      "Foul ball.",
    "one_out":        "One out.",
    "two_outs":       "Two outs.",
    "three_outs":     "Three outs.",
    "side_retired":   "Side retired.",
    "top_of_the":     "Top of the",
    "bottom_of_the":  "Bottom of the",
    "extra_innings":  "Extra innings!",
    "base_hit":       "Base hit!",
    "run_scores":     "Run scores!",
    "ball_game":      "That's the ball game!",
    "tie_game":       "It's a tie game.",
    "visitors":       "the visitors",
    "home_team":      "the home team",
    # soccer
    "kick_off":       "Kick off!",
    "second_half":    "Second half.",
    "goal":           "Goal!",
    "away_team":      "the away team",
    "added_time":     "Added time,",
    "minute":         "minute.",
    "minutes":        "minutes.",
    "half_time":      "Half time.",
    "full_time":      "Full time.",
}
for i, w in enumerate(ORDINALS, 1):
    CLIPS[f"ord_{i}"] = w + "."
for i in range(31):
    CLIPS[f"n{i}"] = NUMBER_WORDS[i] if i < len(NUMBER_WORDS) else str(i)


def tts_mac(text, path, voice):
    cmd = ["say", "-o", path, "--file-format=WAVE", f"--data-format=LEI16@{RATE}"]
    if voice:
        cmd += ["-v", voice]
    subprocess.run(cmd + [text], check=True)


def tts_espeak(text, path, voice):
    exe = shutil.which("espeak-ng") or shutil.which("espeak")
    cmd = [exe, "-s", "150", "-w", path]
    if voice:
        cmd += ["-v", voice]
    subprocess.run(cmd + [text], check=True)          # espeak writes 22050 Hz 16-bit mono already


def check(path):
    with wave.open(path) as w:
        ok = w.getsampwidth() == 2 and w.getframerate() == RATE
        if not ok:
            print(f"  warning: {path} is {w.getframerate()} Hz / {8 * w.getsampwidth()}-bit, expected {RATE} Hz 16-bit")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default="voice", help="output folder (copy it to the SD card root)")
    ap.add_argument("--voice", default="", help="voice name (Mac: Samantha, Daniel, Alex...; espeak: en-us)")
    ap.add_argument("--name", action="append", default=[], help="tennis player, LETTERS=Spoken name")
    ap.add_argument("--team", action="append", default=[], help="softball/soccer team, LETTERS=Spoken name")
    args = ap.parse_args()

    if platform.system() == "Darwin":
        tts = tts_mac
    elif shutil.which("espeak-ng") or shutil.which("espeak"):
        tts = tts_espeak
    else:
        sys.exit("No speech engine found. On a Mac this uses 'say'; elsewhere install espeak-ng.")

    clips = dict(CLIPS)
    for kind, items in (("name", args.name), ("team", args.team)):
        for item in items:
            letters, _, spoken = item.partition("=")
            letters = "".join(c for c in letters.upper() if c.isalnum())
            clips[f"{kind}_{letters}"] = spoken or letters

    os.makedirs(args.out, exist_ok=True)
    for name, text in clips.items():
        path = os.path.join(args.out, name + ".wav")
        tts(text, path, args.voice)
        check(path)
        print(f"{name:16s} {text}")
    print(f"\n{len(clips)} clips written to '{args.out}/'. Copy that folder to the root of the SD card.")


if __name__ == "__main__":
    main()
