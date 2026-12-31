#!/usr/bin/env python3
"""
teams.py - one team list for the board and the app.

Generates:
  CourtScore/teams.h          (firmware: names, colours, ESPN abbreviation aliases)
  ios/TeamData.swift          (iPhone app: the same table for the favourites picker)

Run after editing the lists below:  python3 tools/teams.py
Abbreviations match make_team_logos.py, so a logo and a colour badge share the same key
(e.g. NFL_ATL). Colours are each club's primary/secondary colours, approximate.
"""
from pathlib import Path

# abbreviation | full name | primary | secondary
TEAMS = {
"NFL": """
ARI|Arizona Cardinals|97233F|FFB612
ATL|Atlanta Falcons|A71930|A5ACAF
BAL|Baltimore Ravens|241773|9E7C0C
BUF|Buffalo Bills|00338D|C60C30
CAR|Carolina Panthers|0085CA|BFC0BF
CHI|Chicago Bears|0B162A|C83803
CIN|Cincinnati Bengals|FB4F14|000000
CLE|Cleveland Browns|311D00|FF3C00
DAL|Dallas Cowboys|003594|869397
DEN|Denver Broncos|FB4F14|002244
DET|Detroit Lions|0076B6|B0B7BC
GB|Green Bay Packers|203731|FFB612
HOU|Houston Texans|03202F|A71930
IND|Indianapolis Colts|002C5F|A2AAAD
JAX|Jacksonville Jaguars|006778|D7A22A
KC|Kansas City Chiefs|E31837|FFB81C
LV|Las Vegas Raiders|000000|A5ACAF
LAC|Los Angeles Chargers|0080C6|FFC20E
LAR|Los Angeles Rams|003594|FFA300
MIA|Miami Dolphins|008E97|FC4C02
MIN|Minnesota Vikings|4F2683|FFC62F
NE|New England Patriots|002244|C60C30
NO|New Orleans Saints|D3BC8D|101820
NYG|New York Giants|0B2265|A71930
NYJ|New York Jets|125740|FFFFFF
PHI|Philadelphia Eagles|004C54|A5ACAF
PIT|Pittsburgh Steelers|FFB612|101820
SF|San Francisco 49ers|AA0000|B3995D
SEA|Seattle Seahawks|002244|69BE28
TB|Tampa Bay Buccaneers|D50A0A|FF7900
TEN|Tennessee Titans|0C2340|4B92DB
WAS|Washington Commanders|5A1414|FFB612
""",
"NBA": """
ATL|Atlanta Hawks|E03A3E|C1D32F
BOS|Boston Celtics|007A33|BA9653
BKN|Brooklyn Nets|000000|FFFFFF
CHA|Charlotte Hornets|1D1160|00788C
CHI|Chicago Bulls|CE1141|000000
CLE|Cleveland Cavaliers|860038|FDBB30
DAL|Dallas Mavericks|00538C|B8C4CA
DEN|Denver Nuggets|0E2240|FEC524
DET|Detroit Pistons|C8102E|1D42BA
GSW|Golden State Warriors|1D428A|FFC72C
HOU|Houston Rockets|CE1141|C4CED4
IND|Indiana Pacers|002D62|FDBB30
LAC|LA Clippers|C8102E|1D428A
LAL|Los Angeles Lakers|552583|FDB927
MEM|Memphis Grizzlies|5D76A9|12173F
MIA|Miami Heat|98002E|F9A01B
MIL|Milwaukee Bucks|00471B|EEE1C6
MIN|Minnesota Timberwolves|0C2340|78BE20
NOP|New Orleans Pelicans|0C2340|C8102E
NYK|New York Knicks|006BB6|F58426
OKC|Oklahoma City Thunder|007AC1|EF3B24
ORL|Orlando Magic|0077C0|C4CED4
PHI|Philadelphia 76ers|006BB6|ED174C
PHX|Phoenix Suns|1D1160|E56020
POR|Portland Trail Blazers|E03A3E|000000
SAC|Sacramento Kings|5A2D81|63727A
SAS|San Antonio Spurs|C4CED4|000000
TOR|Toronto Raptors|CE1141|000000
UTA|Utah Jazz|753BBD|000000
WAS|Washington Wizards|002B5C|E31837
""",
"NHL": """
ANA|Anaheim Ducks|F47A38|B9975B
BOS|Boston Bruins|FFB81C|000000
BUF|Buffalo Sabres|003087|FFB81C
CGY|Calgary Flames|C8102E|F1BE48
CAR|Carolina Hurricanes|CE1126|000000
CHI|Chicago Blackhawks|CF0A2C|000000
COL|Colorado Avalanche|6F263D|236192
CBJ|Columbus Blue Jackets|002654|CE1126
DAL|Dallas Stars|006847|8F8F8C
DET|Detroit Red Wings|CE1126|FFFFFF
EDM|Edmonton Oilers|041E42|FF4C00
FLA|Florida Panthers|C8102E|041E42
LAK|Los Angeles Kings|111111|A2AAAD
MIN|Minnesota Wild|154734|A6192E
MTL|Montreal Canadiens|AF1E2D|192168
NSH|Nashville Predators|FFB81C|041E42
NJD|New Jersey Devils|CE1126|000000
NYI|New York Islanders|00539B|F47D30
NYR|New York Rangers|0038A8|CE1126
OTT|Ottawa Senators|C52032|C2912C
PHI|Philadelphia Flyers|F74902|000000
PIT|Pittsburgh Penguins|FCB514|000000
SJS|San Jose Sharks|006D75|EA7200
SEA|Seattle Kraken|001628|99D9D9
STL|St. Louis Blues|002F87|FCB514
TBL|Tampa Bay Lightning|002868|FFFFFF
TOR|Toronto Maple Leafs|00205B|FFFFFF
UTA|Utah Mammoth|6CACE4|000000
VAN|Vancouver Canucks|00205B|00843D
VGK|Vegas Golden Knights|B4975A|333F42
WSH|Washington Capitals|C8102E|041E42
WPG|Winnipeg Jets|041E42|004C97
""",
"MLB": """
ARI|Arizona Diamondbacks|A71930|E3D4AD
ATH|Athletics|003831|EFB21E
ATL|Atlanta Braves|CE1141|13274F
BAL|Baltimore Orioles|DF4601|000000
BOS|Boston Red Sox|BD3039|0C2340
CHC|Chicago Cubs|0E3386|CC3433
CWS|Chicago White Sox|27251F|C4CED4
CIN|Cincinnati Reds|C6011F|000000
CLE|Cleveland Guardians|00385D|E50022
COL|Colorado Rockies|333366|C4CED4
DET|Detroit Tigers|0C2340|FA4616
HOU|Houston Astros|002D62|EB6E1F
KC|Kansas City Royals|004687|BD9B60
LAA|Los Angeles Angels|BA0021|003263
LAD|Los Angeles Dodgers|005A9C|EF3E42
MIA|Miami Marlins|00A3E0|EF3340
MIL|Milwaukee Brewers|12284B|FFC52F
MIN|Minnesota Twins|002B5C|D31145
NYM|New York Mets|002D72|FF5910
NYY|New York Yankees|0C2340|C4CED3
PHI|Philadelphia Phillies|E81828|002D72
PIT|Pittsburgh Pirates|FDB827|27251F
SD|San Diego Padres|2F241D|FFC425
SF|San Francisco Giants|FD5A1E|27251F
SEA|Seattle Mariners|0C2C56|005C5C
STL|St. Louis Cardinals|C41E3A|0C2340
TB|Tampa Bay Rays|092C5C|8FBCE6
TEX|Texas Rangers|003278|C0111F
TOR|Toronto Blue Jays|134A8E|E8291C
WSH|Washington Nationals|AB0003|14225A
""",
"MLS": """
ATL|Atlanta United|80000A|A19060
ATX|Austin FC|00B140|000000
CLT|Charlotte FC|1A85C8|000000
CHI|Chicago Fire|AF2626|7CCDEF
CIN|FC Cincinnati|F05323|263B80
COL|Colorado Rapids|960A2C|9CC2EA
CLB|Columbus Crew|FEDD00|000000
DC|D.C. United|000000|EF3E42
DAL|FC Dallas|BF0D3E|00205B
HOU|Houston Dynamo|FF6B00|101820
SKC|Sporting Kansas City|91B0D5|002F65
LA|LA Galaxy|00245D|FFD200
LAFC|LAFC|000000|C39E6D
MIA|Inter Miami|F7B5CD|231F20
MIN|Minnesota United|8CD2F4|231F20
MTL|CF Montreal|0033A1|000000
NSH|Nashville SC|ECE83A|1F1646
NE|New England Revolution|0A2240|CE0E2D
RBNY|New York Red Bulls|ED1E36|23326A
NYC|New York City FC|6CACE4|F15524
ORL|Orlando City|633492|FDE192
PHI|Philadelphia Union|071B2C|B19B69
POR|Portland Timbers|004812|D69A00
RSL|Real Salt Lake|B30838|013A81
SD|San Diego FC|00205B|A2AAAD
SJ|San Jose Earthquakes|0067B1|000000
SEA|Seattle Sounders|5D9741|005595
STL|St. Louis City SC|DD004A|0A1E2C
TOR|Toronto FC|B81137|455560
VAN|Vancouver Whitecaps|00245E|9DC2EA
""",
"EPL": """
ARS|Arsenal|EF0107|FFFFFF
AVL|Aston Villa|670E36|95BFE5
BOU|AFC Bournemouth|DA291C|000000
BRE|Brentford|E30613|FFFFFF
BHA|Brighton & Hove Albion|0057B8|FFFFFF
CHE|Chelsea|034694|FFFFFF
COV|Coventry City|6CABDD|FFFFFF
CRY|Crystal Palace|1B458F|C4122E
EVE|Everton|003399|FFFFFF
FUL|Fulham|FFFFFF|000000
HUL|Hull City|F18A01|000000
IPS|Ipswich Town|0044A9|FFFFFF
LEE|Leeds United|FFFFFF|1D428A
LIV|Liverpool|C8102E|F6EB61
MCI|Manchester City|6CABDD|1C2C5B
MUN|Manchester United|DA291C|FBE122
NEW|Newcastle United|241F20|FFFFFF
NFO|Nottingham Forest|DD0000|FFFFFF
SUN|Sunderland|EB172B|FFFFFF
TOT|Tottenham Hotspur|132257|FFFFFF
""",
"LALIGA": """
ALA|Deportivo Alaves|0761AF|FFFFFF
ATH|Athletic Club|EE2523|FFFFFF
ATM|Atletico Madrid|CB3524|272E61
BAR|FC Barcelona|A50044|004D98
BET|Real Betis|0BB363|FFFFFF
CEL|Celta Vigo|8AC3EE|FFFFFF
DEP|Deportivo La Coruna|0060A8|FFFFFF
ELC|Elche|05642C|FFFFFF
ESP|Espanyol|007FC8|FFFFFF
GET|Getafe|005999|FFFFFF
LEV|Levante|B4053F|004494
MGA|Malaga|0089D0|FFFFFF
OSA|Osasuna|D91A21|0A346F
RAC|Racing Santander|00A650|FFFFFF
RAY|Rayo Vallecano|E53027|FFFFFF
RMA|Real Madrid|FFFFFF|00529F
RSO|Real Sociedad|0067B1|FFFFFF
SEV|Sevilla|D4011D|FFFFFF
VAL|Valencia|F18E00|000000
VIL|Villarreal|FFE667|005187
""",
"BUNDESLIGA": """
AUG|FC Augsburg|BA3733|46714D
B04|Bayer Leverkusen|E32221|000000
BAY|Bayern Munich|DC052D|0066B2
BMG|Borussia Monchengladbach|000000|00A650
BVB|Borussia Dortmund|FDE100|000000
ELV|SV Elversberg|000000|FFFFFF
FCU|Union Berlin|EB1923|FFFFFF
HSV|Hamburger SV|0A3F86|FFFFFF
KOE|FC Koln|ED1C24|FFFFFF
M05|Mainz 05|C3141E|FFFFFF
RBL|RB Leipzig|DD0741|001F47
S04|Schalke 04|004D9D|FFFFFF
SCF|SC Freiburg|E2001A|000000
SCP|SC Paderborn|005CA9|000000
SGE|Eintracht Frankfurt|E1000F|000000
SVW|Werder Bremen|1D9053|FFFFFF
TSG|TSG Hoffenheim|1961B5|FFFFFF
VFB|VfB Stuttgart|E32219|FFFFFF
""",
}

# ESPN abbreviations that differ from ours: league | ESPN | ours
ALIASES = """
NFL|WSH|WAS
NBA|GS|GSW
NBA|NY|NYK
NBA|SA|SAS
NBA|NO|NOP
NBA|UTAH|UTA
NBA|WSH|WAS
NHL|TB|TBL
NHL|NJ|NJD
NHL|LA|LAK
NHL|SJ|SJS
NHL|UTAH|UTA
MLB|CHW|CWS
MLS|NY|RBNY
MLS|KC|SKC
MLS|NYCFC|NYC
EPL|MNC|MCI
EPL|MAN|MUN
EPL|NOT|NFO
EPL|NOTT|NFO
BUNDESLIGA|LEV|B04
BUNDESLIGA|MGL|BMG
BUNDESLIGA|BMG|BMG
BUNDESLIGA|DOR|BVB
BUNDESLIGA|MUN|BAY
BUNDESLIGA|UNB|FCU
BUNDESLIGA|HAM|HSV
BUNDESLIGA|KOL|KOE
BUNDESLIGA|MAI|M05
BUNDESLIGA|SCH|S04
BUNDESLIGA|FRE|SCF
BUNDESLIGA|PAD|SCP
BUNDESLIGA|FRA|SGE
BUNDESLIGA|SGE|SGE
BUNDESLIGA|BRE|SVW
BUNDESLIGA|HOF|TSG
BUNDESLIGA|STU|VFB
"""

LEAGUE_NAMES = {"NFL": "NFL", "NBA": "NBA", "NHL": "NHL", "MLB": "MLB", "MLS": "MLS",
                "EPL": "Premier League", "LALIGA": "La Liga", "BUNDESLIGA": "Bundesliga"}


def rows():
    for league, block in TEAMS.items():
        for line in block.strip().splitlines():
            abbr, name, p, s = line.split("|")
            yield league, abbr, name, p, s


def aliases():
    for line in ALIASES.strip().splitlines():
        yield line.split("|")


def write_header(path):
    out = ["// Generated by tools/teams.py. Edit the lists there, not this file.",
           "#pragma once", "#include <stdint.h>", "#include <string.h>", "#include <ctype.h>", "",
           "struct TeamInfo { const char *league, *abbr, *name; uint32_t primary, secondary; };",
           "static const TeamInfo TEAMS[] = {"]
    out += [f'  {{"{l}", "{a}", "{n}", 0x{p}, 0x{s}}},' for l, a, n, p, s in rows()]
    out += ["};", "static const size_t TEAM_COUNT = sizeof(TEAMS) / sizeof(TEAMS[0]);", "",
            "struct TeamAlias { const char *league, *espn, *abbr; };",
            "static const TeamAlias TEAM_ALIASES[] = {"]
    out += [f'  {{"{l}", "{e}", "{a}"}},' for l, e, a in aliases()]
    out += ["};", "static const size_t TEAM_ALIAS_COUNT = sizeof(TEAM_ALIASES) / sizeof(TEAM_ALIASES[0]);", "",
            "// case-insensitive: does `hay` contain `needle`?",
            "static inline bool teamNameHas(const char *hay, const char *needle) {",
            "  size_t n = strlen(needle);",
            "  if (n < 3) return false;",
            "  for (; *hay; hay++) {",
            "    size_t i = 0;",
            "    while (i < n && hay[i] && toupper((unsigned char)hay[i]) == toupper((unsigned char)needle[i])) i++;",
            "    if (i == n) return true;",
            "  }",
            "  return false;",
            "}", "",
            "// Finds a team from ESPN's abbreviation (aliases applied), falling back to its short name.",
            "static inline const TeamInfo *findTeam(const char *league, const char *abbr, const char *name = nullptr) {",
            "  const char *want = abbr;",
            "  for (size_t i = 0; i < TEAM_ALIAS_COUNT; i++)",
            "    if (!strcmp(TEAM_ALIASES[i].league, league) && !strcmp(TEAM_ALIASES[i].espn, abbr)) { want = TEAM_ALIASES[i].abbr; break; }",
            "  for (size_t i = 0; i < TEAM_COUNT; i++)",
            "    if (!strcmp(TEAMS[i].league, league) && !strcmp(TEAMS[i].abbr, want)) return &TEAMS[i];",
            "  if (name && *name)",
            "    for (size_t i = 0; i < TEAM_COUNT; i++)",
            "      if (!strcmp(TEAMS[i].league, league) && teamNameHas(TEAMS[i].name, name)) return &TEAMS[i];",
            "  return nullptr;",
            "}", ""]
    path.write_text("\n".join(out))


def write_swift(path):
    out = ["// Generated by CourtScore/tools/teams.py. Edit the lists there, not this file.",
           "import Foundation", "",
           "struct TeamInfo: Identifiable, Hashable {",
           "    let league: String, abbr: String, name: String",
           "    let primary: UInt32, secondary: UInt32",
           "    var id: String { \"\\(league):\\(abbr)\" }",
           "    /// Asset name of the logo image in the private build (e.g. \"NFL_ATL\").",
           "    var logoName: String { \"\\(league)_\\(abbr)\" }",
           "}", "",
           "let teamLeagues: [(key: String, name: String)] = ["]
    out += [f'    ("{k}", "{v}"),' for k, v in LEAGUE_NAMES.items()]
    out += ["]", "", "let allTeams: [TeamInfo] = ["]
    out += [f'    TeamInfo(league: "{l}", abbr: "{a}", name: "{n}", primary: 0x{p}, secondary: 0x{s}),'
            for l, a, n, p, s in rows()]
    out += ["]", ""]
    path.write_text("\n".join(out))


if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    write_header(here.parent / "teams.h")
    write_swift(here.parent.parent.parent / "ios" / "TeamData.swift")   # repo layout: firmware/CourtScore/tools
    print(f"{sum(1 for _ in rows())} teams, {sum(1 for _ in aliases())} aliases written")
