# Online play

Alienation's own multiplayer code runs unchanged: the port answers the console services it calls (NpManager, NetCtl,
classic NpMatching2, the NP sessions and invitations of NpWebApi, the Invitation dialog, the session invitation system
event and the DGRAM_P2P socket of libSceNet). Players meet through the Alienation lobby (`server/lobby`); game traffic
goes directly between their PCs over UDP, and through the lobby only for a pair of players who cannot reach each other.
Nothing in the game executable is patched for online play, and with Online play off every import keeps its offline
behaviour (`src/runtime_services.c`).

The design follows Dragon's Crown Pro PC's production online stack (lobby, relay, peer transport, launcher page,
dashboard) as a separate service: its own Worker, namespaces, token, database and game key. Dragon's lobby is never
contacted.

Status: implemented and tested headlessly (backend protocol tests, the game's entry points against a loopback lobby for
rooms of two to four players, NP sessions, invitations and the relay fallback). What has been played by hand is listed
below.

## What has been played

Confirmed in the real game (manual tests, 2026-11-12):

- Online co-op, 2 players: friends, the launcher receiving an invitation before the game runs and Accept and play
  starting the game into the squad, invitations in game, the session resolving to the right Matching2 room, the join,
  P2P over LAN (thousands of datagrams, no resend), mission gameplay together, leaving and joining again.
- Local co-op on CUSA00062 1.06, 2 players with two physical controllers: user 2 logs in and its pad opens, both play a
  mission, and each player's save is mounted and written at once (`/savedata0` for user 1, `/savedata1` for user 2).

- Invasion on CUSA00062 1.06 (manual tests, 2026-12-07, Windows, two independent game instances on one PC): the squad
  listed on the Battles world and regional maps from live `onlineMissionCreated` events, Invade Mission from JOIN OR
  START A NEW MISSION, the lobby's invader admission, a direct P2P link, the PvP match, the Invasion score (board 12) and
  the Defense score (board 13) each stored (`score.record ... ok, stored`), the invader's seat released on leaving, the
  UNX connection opened again afterwards, each controller driving only its own instance, and a cooperative join.
- Not validated by hand: Linux, CUSA00062 1.00, CUSA04430 1.00, DLC content, and an invasion between two PCs over the
  Internet. The other builds and Linux are covered by automated tests only.

Headless only (`tools\test.ps1`: 3 and 4 player rooms and invitations on modelled peers, local co-op with 1 to 4 virtual
gamepads), not yet played: online squads of 3 and 4 and local co-op with 3 or 4 controllers; local co-op on CUSA00062
1.00 and CUSA04430 1.00 is not available there (see Local co-op).

## Playing online

1. In the launcher's **Online** page, turn **Online play** On. The rest of the page appears only then. No environment
   variable is needed: the game reads the same setting (`online_enabled` in `alienation.ini`).
2. Choose your **Online name** (up to 16 letters, digits, `-` or `_`). It is your in-game online id. Left at `Player`, the
   id becomes `Player-` and six hex digits of your account, so two profiles never share one.
3. Share **Your friend code** (`XXXX-XXXX`, **Copy**). On the **Friends** tab, enter a friend's code and **Send request**;
   requests appear at the top of the page with **Accept** and **Decline**; **Remove** ends a friendship. A friend shows
   Online, Offline, "Online, in a room" or "Online, in a joinable room" (public, a free seat, your game build), and
   **Incompatible** when their room is of another game build or online version.
4. **Connection status** (Settings tab, and one line on the other tabs) shows Offline, Connecting, Connected, Limited or
   Not ready. Its Lobby row is the launcher's own link as it is now; Public, Direct, Router and Relay come from the last
   finished **Connection test** (kept in `alienation.ini` with when it ran, never assumed: until a test has run they
   read "Not tested"). Ready with Direct limited and the relay available still plays: players who cannot connect
   directly play through the relay. **Connection test** > **Run test** (PLAY waits for one finished test while Online
   play is on) reports:

   | Row | Ready | Limited | Not ready |
   |---|---|---|---|
   | Lobby | signed in, with the round trip | | service or identity unavailable |
   | Public | a STUN server saw this PC's public UDP endpoint | symmetric NAT, or STUN off | the UDP port cannot open, or no STUN answer |
   | Direct | other players can probably connect directly (or UPnP opened the port) | some players may not | no UDP port |
   | Router | UPnP mapped the port | UPnP off, unavailable or behind another router (not required) | the port is not open |
   | Relay | the service offers the relay and the port opened | | not offered, or no service |

   Every row comes from a measurement of this test (sign-in, two STUN servers from the game's UDP port, a UPnP probe,
   the service's relay capability); nothing is assumed from settings. Each real peer path is verified when joining.
5. The **Lobby** tab is one list. Each entry is a player: a player who hosts a public squad of your game build appears
   once, with the room (players and seats, Normal or Hardcore, world level, invasion state, host version, age) and
   **Join**, **Invade** and **Add Friend** beside it, each disabled with its reason on hover when it cannot be used. Public
   squads are listed for everyone; **Show me in Lobby** (above the list) additionally lists your Online name, so you see
   the other listed players and they can send you a friend request. A listed host and the room they host are joined by
   the host's listing handle, never by the shown name; a host who is not listed stays visible through the room alone
   (no Add Friend, since they chose not to be listed). A country flag shows only for a player who shares statistics. The
   each entry has a primary status line and a compact second line (room age as "Room just opened" or "Room opened 28 min ago", invasion, game mode) with the same icons as Rankings; the header carries **Refresh lobby** and when the list was last updated; the lists also refresh by themselves (friend
   events at once, every 15 to 30 s while shown).
6. Press **Play**, then use the game's own squad menus: Create Squad, Join Squad, Friends only, Invite only, and
   **Invite friends** (the game's Invitation dialog shows your online friends of the same game build in a list).
7. **Invitations**: a friend's invitation appears in game as a prompt (**Join squad** / **Decline**; closing it keeps it
   for later), and in the launcher's Friends tab with **Accept and play** and **Decline**. **Join** on a friend in a
   joinable squad, or on a public room, starts the game and enters that squad. Either way the game joins through its
   own path: the launcher leaves `online_join.ini` in the profile, the game reads it at start (ignored after ten
   minutes) and receives it as a session invitation event, exactly as a PS4 game started from an invitation.

Only the same game build plays together: CUSA00062 1.00 (EUR), CUSA00062 1.06 (EUR, updated) and CUSA04430 1.00
(ASIA/KR) never meet each other, because the game's lockstep simulation needs the same executable on every PC. A complete 1.06
package runs as CUSA00062 1.06 (same executable and game data).

CUSA00062 1.00 and CUSA04430 also need the same port generation: since the port gives them the difficulty levels and
corrections of 1.06, the same mission has other enemies than with v0.3.0 or earlier. These two builds therefore report online
protocol 2 and do not meet players of an earlier port version, who are shown as **Incompatible**. The number says what is
really in place: 3 when only the corrections could be installed, 4 when only the difficulty levels, and 1 when neither, which is
the unchanged game of v0.3.0. The link to the lobby therefore starts after the scripts were patched. CUSA00062 1.06 keeps
protocol 1 and plays with v0.3.0. The lobby service lets only equal numbers meet and needs no change.

## Bug reports

The launcher's Bug Report page sends a report only when the player presses Send report (`incident.file` on a short lobby
session with `presence: false`, so Online play does not have to be on). The Worker stores it as received and answers a
`ticket` (`ALN-XXXXXX`) and a **receipt**: 256 random bits, a capability for that one report. The launcher keeps the
receipt in its own report history file, never in `alienation.ini` or a log; the Worker stores only a salted SHA-256 of it.
The log text is at most 128 KiB of UTF-8 (`logBytes`); its frame may be up to 288 Ki characters (`frameChars`), room for
every byte escaped plus the other fields, and only `incident.file` may use a frame that large. A lobby from before 0.2.2
takes 64 KiB: the 0.2.2 launcher sends the 64 KiB text once more when such a lobby answers `too_large`, so deploy the
Worker before releasing the launcher.

A session that crashed leaves `alienation_NNN.dmp` beside `alienation_NNN.log`. The Bug Report page marks such a log
"Crash detected" and, for the selected one, offers **Attach crash report** (on by default). Only the log's own dump is ever
sent: exactly that name, in the same folder, a regular file written within two minutes of the log's last line, 32 bytes to
8 MiB (the largest real dump is 2.9 MB) and starting with `MDMP`; a log never pairs with a dump of another number or run,
and a new log never takes a number that has a dump. With the box checked the same `incident.file` carries `dump_file` and
`dump_bytes`, and the answer says `dump: "expected"`. The bytes then follow on the same socket as binary messages
(`"DI"`, version 1, type 1, up to 64 KiB each): `incident.dump` {ticket, receipt} starts or resumes at the first byte the
Worker does not hold, `incident.dump_end` closes the upload and the Worker keeps it only when the announced size arrived and
it begins like a minidump. The dump lives in the Durable Object's SQLite as 64 KiB rows (never in JSON), beside its report
and under its Report ID, at most the newest 100 are kept, and an upload nobody finished is dropped after a day. The
dashboard shows "Crash report" among the report's facts and a **Download minidump** button beside **Download log**. When the
report is filed but the dump does not arrive, the page says so and offers **Retry crash report upload**, which resumes with
the receipt and never files a second report.

`incident.status` and `incident.read` take no `hello` and accept only a ticket with its receipt, so a lookup never involves
the account. My reports shows the status the developer set in `/admin` (New, Investigating, Awaiting player test, Fixed,
Cannot reproduce, Duplicate, Not a bug, Closed). An account may file 2 accepted reports per rolling hour and 10 per 24 hours;
the Worker alone decides.

### Replies, test requests and the player's answer

- **Status and message are separate.** A new or changed developer message shows as **New reply** (a marker on the report's
  row, the sidebar dot and "A report has a new reply" with **Show**); a status change without a new message shows only
  **Updated**. Show opens the report with a reply first, then the most recently updated one; opening a report marks only
  that report seen, and the next one is shown after it. The message has its own panel, "Message from developer".
- **Awaiting player test** means a possible fix waits for the player's confirmation; the developer's message holds the
  test instructions. Only then does the open report ask **Did this fix the issue?** with **Yes, fixed** and **No, still
  happening**. Nothing changes the status on its own: Fixed stays the developer's decision, and only Fixed carries a fixed
  version.
- **The request's revision is its `status_updated_at`.** Every saved change moves it forward (at least one millisecond, so
  two saves never share it), so a changed message asks again. The launcher sends the revision it showed; an answer to any
  other revision is `stale_request` and stores nothing, and the page checks again and shows the new instructions.
- **`incident.feedback`** {ticket, receipt, revision, result: `fixed` | `not_fixed`, launcher_version, game_build} takes no
  `hello`, no account and no free text; an unknown field, another result or a malformed value is `bad_request` naming the
  field. Answers: `ok` with {ticket, revision, test_feedback, test_feedback_at}, `stale_request`, `already_answered`,
  `not_found` (a wrong receipt and an unknown report read the same) and `limit` (its own per-address budget, 10 then one
  per 30 s; it never uses the report quota). The first answer to a revision is final: the same answer again is `ok` and
  changes nothing (a safe retry), the other one is `already_answered`. The Worker keeps one answer per report (the last
  one, with its revision, time, launcher version and game build) and no address.
- **What the launcher shows.** After Yes: "You confirmed that this issue is fixed". After No: "You reported that the issue
  is still happening" and **Send a new report**, which scrolls to the form and lists the logs again (the newest gameplay
  log is chosen; nothing is sent and the text already typed stays). The buttons are disabled while an answer is on its
  way. When the reply is lost (the connection dropped after the Worker took the answer) the next status check brings the
  stored answer back, for the revision it belongs to; `user/bug_reports.json` keeps `test_feedback` and
  `test_feedback_revision`, so a restart never asks the same request again.
- **Deleted reports.** A report deleted in `/admin` (log, status, receipt hash, answer, dump and its chunks) is left out of
  the next status answer; My reports keeps its last known state and marks it **No longer available**. Automatic checks no
  longer ask about it; **Refresh** does.
- **Compatibility.** The Worker change is additive (five columns added to `incident_tracking` with defaults; old rows read as
  never answered). A launcher from before Lote 11 shows an Awaiting player test report with its previous status and
  ignores the new fields. A Worker from before Lote 11 never sends that status, and refuses `incident.feedback` without
  naming a field, which the launcher reports as "cannot take answers yet". `bug_reports.json` saves Awaiting player test as
  `"status": "investigating"` with `"current_status": "awaiting_player_test"`: an older launcher, which drops a report
  whose status it does not know (receipt included), keeps it as Investigating, and this launcher gets the real status and
  any answer back from the Worker's next answer.
- **Nothing is sent automatically:** not a report, not an answer, not a log, not a dump; an answer carries no log or dump.

## Settings

| Key (`alienation.ini`) | Variable | Default | Meaning |
|---|---|---|---|
| `online_enabled` | `ALN_ONLINE` | 0 | Online play on |
| `online_name` | `ALN_ONLINE_NAME` | `Player` | Online name (in-game id rules above) |
| `online_udp_port` | `ALN_UDP_PORT` | 0 | 0: the game's port 3658, or any free one when it is taken |
| `online_stun` | `ALN_STUN` | `stun.cloudflare.com:3478,stun.l.google.com:19302` | STUN servers; `off` disables |
| `online_connection_test_port` | - | 0 | UDP port of the last finished Connection test |
| `online_connection_test_result` | - | - | what that test measured and when, for the Connection status (no addresses) |
| `show_in_lobby` | - | 0 | list the Online name in the public Lobby |
| `hosting_visibility` | - | `game` | Hosting Preferences > Default Visibility: `game`, `public`, `friends` or `invite` (saved only, see below) |
| `hosting_invasion` | - | `game` | Hosting Preferences > Allow Invasion: `game`, `on` or `off` (saved only, see below) |
| `unx_enabled` | `ALN_UNX` | 1 | the original UNX services of docs/UNX.md, effective with Online play on |
| `unx_statistics` | - | 1 | other players may see this player's name, country, armor and levels |
| `unx_country` | `ALN_UNX_COUNTRY` | empty | two letters the player chose; never taken from the game or the address |
| - | `ALN_LOBBY` | `wss://alienation-lobby.saulobenigno.workers.dev` | developer override of the production lobby |
| - | `ALN_UPNP` | 1 | `0` leaves the router alone |
| - | `ALN_JOIN_CODE` | - | the game's room search returns only the room with this code (diagnostics) |
| - | `ALN_GAME_BUILD` | - | pins a test instance to one prepared build |

Environment variables are debug and test overrides only. The lobby address is `aln::net::kDefaultLobbyUrl`
(`src/net/online_config.h`), the only place it is written.

### Hosting Preferences

**Online > Settings > Hosting Preferences**: **Default Visibility** (Use Game Setting, Public, Friends Only, Invite Only) and
**Allow Invasion** (Use Game Setting, On, Off) are the player's starting choice for the missions they start. Use Game Setting
is the default: with both choices on it no hosting site is trapped and the game runs exactly as without the feature. A saved
value that is not one of the choices counts as Use Game Setting. The preferences apply only with Online play on.

How the game holds them (Stated bytecode, all three builds; `tests/hosting_static_tests.py` checks every site):

- The mission screen keeps three fields on the selected mission: `friends_only`, `is_private` and `invasion_allowed`.
  Public is friends off and private off, Friends Only is friends on, Invite Only is private on with friends off and invasion
  off (the screen's own transition). `03` is false and `04` is true in the bytecode.
- The player's last choice is the screen's saved options (`menu_mission_select`, `savedata`: `is_private`, `friends_only`,
  `invasion_allowed`, written by the game when the player changes an option). Each time the screen opens it copies them into the
  selected mission, with invasion off when there is no saved value, and then clears invasion for a private mission itself.
- The squad the screen creates through `stop_scan` builds its message from the saved options, the room's attributes then come from
  that message. 1.06 and KR have this path; 1.00 gets it from the port (docs/BUILD_PARITY.md), without a change of the room, the
  protocol or the lobby service.
- The invasion switch row is built only when `Data.game_mode == 'normal'`, so Hardcore has no switch.

What is trapped (`kHostingSites` in `src/script_hook.cpp`, group `SCRIPT_HOSTING_BIT`, same trap mechanism and loader walk
neutrality as the other script hooks): the three stores of the restore, the three stores of the squad message and the stores of
the player's own change (four visibility stores, one invasion store). Counts per build: 1.00 has 8 sites, 1.06 and the Asian
build 11. The three stores of the squad message the port adds to 1.00 are found in that code after it is written and trapped too, all or
none (`script_squad_sites_add`). The group is installed only when a preference is not Use Game Setting, and only when every site verifies exactly.

When the preferences are applied: at the mission screen's restore and at the squad message, until the player changes that
option in the game. The first change of visibility (or of invasion) in the game marks it as the player's own for the rest of the
session; from then on the game's value stays, however often the screen opens. A saved choice never overwrites the game's saved
options: the game writes them itself when the player changes an option. The next game start applies the preferences again. A
private squad never starts with invasion on outside Hardcore; Hardcore invasion cannot be turned off, so an explicit choice
there starts it allowed, and a game mode the screen does not name never starts invasion off.

Nothing here changes what the Worker admits: the room attributes come from the game's own `is_private`, `friends_only` and
`invasion_allowed`, so the room the Worker receives carries the starting choice. Hidden rooms are not listed and not joinable
from the Lobby, invite-only and friends-only squads cannot be invaded. No Worker deployment is needed for this feature.
Validation is static and with synthetic VM tests; the mission screen in a running game has not been observed.

## Profiles and saves

A profile is a user folder: settings (`alienation.ini`), saves, trophies and the online identity. The default profile is
`user\`; `--user <dir> --logs <dir>` selects another one and the launcher passes both to the game process.
`tools\online-instance.ps1 -Name alpha` uses `user\test-client-alpha` and `build\logs\test-client-alpha`, copying the
settings and saves of `user\` on first start; two instances never share a save, identity or log folder.

The game keeps one save, `savedata` with `savedata.dat` (20-byte header `AYE!`, checksum, sizes, version; a Stated-
serialized payload), under `<profile>/savedata/1/<title id>/`. Writable mounts are committed at unmount, as on the
console: the guest works on `savedata.in-use.aln-work`, the unmount flushes it, names it `savedata.aln-work`, writes `savedata.aln-commit` and renames it over
`savedata`. At the next mount a work copy with the commit mark is swapped in, one without it (the game stopped before
unmounting) is dropped. `tests/savedata_tests.c` covers it.

Multiplayer and saves: every PC saves only its own player's progression, loot and mission completion, through its own
profile, exactly as on the console; no save data crosses the network. A disconnect, a drop-out or leaving a room changes
nothing in this path: a save interrupted by a crash or a lost connection is either the previous committed save or the
next, never a mix. The online layer never touches the save payload.

## Online identity

`online_identity.ini` in the profile folder holds a random 63-bit account id and a 32-byte secret (`src/net/identity.cpp`,
shared with the launcher), made on first use and never overwritten. The lobby stores only the secret's SHA-256 and
refuses a known account with another secret; the secret is never logged. No Sony account, e-mail or password exists.

The SceNpId the game signs in with (`src/runtime_np.c`) carries the online id and the account in its opt bytes. The
lobby refuses to seat two members with the same online id in one room (`name_taken`): the game finds its own player
among the members with `sceNpCmpOnlineId`.

## How the game goes online

1. **Network and sign-in** (`src/runtime_np.c`): NetCtl state 3 (IP obtained), NAT type 2 for every player (so any two
   can meet; the relay covers what NAT would stop), the NP state callback "signed in" delivered from
   `sceNpCheckCallback`, then the account checks (`CheckNpAvailability`, `GetParentalControlInfo`, `CheckPlus`) answered
   for the profile's own online id.
2. **The network status box** (bottom right of the menus) shows Alienation PC's online state. In the original game it
   showed the login to "UNX Global Matrix", Housemarque's own server (`prod.alienation.online.scee.com:5555`) for UNX
   assignments, online and global missions, bounties, leagues and global statistics. That server is gone and squads
   never needed it: the first real Alpha/Bravo test formed a squad, joined it over P2P and reached a mission while that
   login never got past "connecting". The box belongs to the status machine `AN.Menu.Network`; the `server_*` natives
   are called only there, and only after its NP authorization code. That code is issued only when the lobby offers the UNX service (`sceNpAuthPollAsync`
   stays "running" until then), so with Online play off, an old lobby or no lobby the machine waits in WAITING_PSN: no
   server connection, no Server_Connection threads, no traffic. With the service the connection is served inside the
   game process and never leaves the PC (docs/UNX.md). The machine paints its text only from some of its states (the LB state's login checks, the CONNECTED
   entry) and clears or hides it on several paths (the LB entry, the CONNECTED fade, the helper when the menu hud is
   missing, `layout_box_set_visible(false)` on a server error or disconnect), while its dot is updated on every tick in
   every state. The script patch (`launcher/online_status_script.c`, sites found by their code in every build) makes
   that tick own the text. While the dot (`Network_Icon`) exists, the text is the current state's: repainted through
   the machine's own helper whenever the text box (`Menu_Main/Network_Status`) or its tag is gone or the state changed
   (asked from `server_request_auth_code` with magic arguments, hooked in `src/online_status.c`), and never faded.
   Without the dot (the Options screen, for one) the text is hidden and its tag cleared, so the box is kept and the
   dot's return paints the same box again: no duplicate box, nothing left floating. The helper paints the current
   state's tag whatever its caller passed, shows the text only while the dot exists, and a paint made without the dot
   is marked so that the dot's arrival paints again; it no longer hides the text after `Network_Manager`'s error
   dialog, and the error and disconnect paths no longer hide the box. The game colours the text only green or red (by
   a flag per call) and the dot from two `online` flags, so the patch also redirects both choices: the dot takes the
   colour of the state the text names (the current state when there is no text) and the text the dot's own colour,
   applied through the dot's colour code (green 0.5/1/0.5, amber 1/1/0.5, red 1.1/0.3/0.3). `vec4` and other math/list
   natives are `ret` stubs outside the block's code range (the game makes them intrinsics only inside it), so the
   appended code never calls them:

   | Shown | Machine state | Text and dot | When |
   |---|---|---|---|
   | Online Connecting | WAITING_PSN / LOGIN | amber | Online Play on, the stack not ready yet (lobby link, NP sign-in, Matching2 context) |
   | Online Connected | CONNECTED | green | lobby signed in, NP signed in, the game's Matching2 context started |
   | Online Unavailable | GENERIC_ERROR | red | the lobby went down past its reconnect grace, or did not answer within 45 s; back to Connected when it returns |
   | Online Off | NETWORK_OFFLINE / USER_OFFLINE | amber | Online Play off (the user's choice, not a failure: never red, and not "offline" or "disconnected"; the box has no neutral colour) |

   A peer is not needed for Connected. The texts are the box's own localization keys (`menu__network__no_matching`,
   `login_wait_prompt`, `connected`, `error_general`, `platform_offline`, `user_offline`), answered by a hook on the two
   lookups of the game's localize helper in all 18 languages (`src/online_status_text.inc`; every character occurs in
   that language's own texts, so its font has it). No localization block is rewritten: the CJK and Russian blocks do
   not fit their units once recompressed. Only the UNX features docs/UNX.md lists are served. Log lines:
   `Online status: connecting|connected|unavailable|off (why)` on each change. The Matching2 context: `ContextStart` opens the lobby link and 0x6f02 follows the lobby's hello answer;
   `GetWorldInfoList` answers world 1; with the lobby unreachable the context starts over (0x6f01, 0x80550d02).
3. **Rooms** (classic Matching2 over the lobby, `src/runtime_matching2.cpp`): `CreateJoinRoom` (hidden at first, flags
   0x14000000), `SetRoomDataInternal` to make it public (0x04000000) or keep it hidden (invitations), `SetRoomDataExternal`
   for the 0x70-byte room description (attr 0x55), `SearchRoom` with the game's flag filter and int filters on attrs
   0x4d..0x53, `JoinRoom` checking the compatibility byte (internal attr 0x57), `LeaveRoom`,
   `GetRoomDataExternalList`, `GetRoomMemberDataExternalList`, `SignalingGetPingInfo`.
   The room's `world` field is the character's **World Level**, not a fixed matching world: 0 is World Level 1 and 1 is
   World Level 2. Searchable attribute 0x4f carries the same value, and the lobby stores it as the room world even when
   a launcher before 0.3.0 sent 1 while carrying 0x4f 0. `SetRoomDataExternal` updates the room world with the attribute;
   leaving and creating a new room publishes the current level from its first answer. `Join_Invite` still refuses a
   room of another World Level with the game's own `GAME JOIN FAILED: WORLD LEVEL %d GAME REQUIRED.`
4. **Peers**: the game polls `SignalingGetConnectionStatus` for each member until it is active, then sends to the address
   and port it got; it attributes every received datagram by an exact match of that address and port.

Matching2 callbacks run only from `sceNpCheckCallback` (every frame, EU 0x1439ae0), never inside a Matching2 call and
never with a port lock held: the game marks a request pending only after the call returns and takes its own locks in the
callbacks. With Online play on, the lobby link opens when the game starts (friends see the player online and invitations
arrive) and stays open; a link that drops is opened again every 30 s.

## Sessions and invitations

Every squad the game creates gets an NP session, and every join goes through one (identical in 1.00, 1.06 and the KR
build): creating runs CreateJoinRoom, then `POST /v1/sessions`, then SetRoomDataInternal and SetRoomDataExternal with
the session id at +0x40 of the 0x70-byte description (attr 0x55); joining (by invitation, by friend, by room list or by
quick match) runs `POST /v1/sessions/{id}/members`, then `GET /v1/sessions/{id}/sessionData`, whose first 8 bytes are
the Matching2 room id JoinRoom takes. A failed step ends the game's request queue, so without these answers no squad
forms. `src/runtime_webapi.cpp` answers them through the lobby, on the game's WebApi thread (the link's answers are
read there while no pump runs; game callbacks still run only from `sceNpCheckCallback`):

| Game request (apiGroup) | Lobby op | Answer |
|---|---|---|
| `POST /v1/sessions` (sessionInvitation), multipart: JSON request, image, 16 bytes of session data | `session.create` {private, max, data} | 200 `{"sessionId"}` (36 characters) |
| `POST /v1/sessions/{id}/members` | `session.join` | 204, or 403 / 404 (other build, full, private and not invited or a friend, gone) |
| `GET /v1/sessions/{id}/sessionData` | `session.data` | 200, the 16 bytes: room id u64, world level u32, server u16, seats u8, one byte |
| `PUT /v1/sessions/{id}` `{"sessionPrivacy"}` | `session.update` | 204 (a name or status update: 204, kept locally) |
| `DELETE /v1/sessions/{id}`, `.../members/{onlineId}` | `session.leave` | 204 (the owner's ends the session) |
| `PUT /v1/users/{id}/invitations/{id}` `{"usedFlag":true}` | `invite.used` | 204 |
| `GET /v1/users/{id}/friendList?...` (userProfile) | `friends.list` | `totalResults`, `friendList[]` {`npId` (hex SceNpId, read back by `sceNpWebApiUtilityParseNpId`), `presence.onlineStatus`} |
| `GET .../presence`, `.../profile`, `.../blockList`; `PUT .../presence/gameStatus` | - | online status from the friends, an empty profile and block list, 204 |

The session data is opaque to the lobby; the room the session belongs to is the caller's own room. Friends-only and
invite-only squads are hidden rooms with a private session: the lobby lets the owner's friends and the invited players
join it, and the game's host still applies its own checks (friends only: the joiner is in its friend list, now the
lobby's friends; invite only: the joiner came through an accepted invitation). Push events are registered and never
called: the game only counts pushed invitations and its scripts never read that count.

**Invitation dialog** (`sceInvitationDialogOpen`, param 0x90: mode @0x34, data @0x48 {message @0, session id @8, max
@0x18}): send mode shows the player's online friends of the same build in the overlay list ("Bravo · online", "Bravo ·
in a squad"; the title adds the counts) and sends `invite.send` for the one picked; with nobody to list its one row
says why: no friends added, a friend request still waiting, friends online on another game version, or no friend
online. Friends are only players who accepted a friend request; sharing a squad or the public lobby makes nobody a
friend. The game's own friend list (userProfile `friendList`) is the lobby's `friends.list`, all friends with their
presence; `Friend: list for the game: ...` logs it when it changes. Receive mode lists the pending invitations. GetResult writes the error @8, cancelled @0xc and the number
sent through the pointer @0x10.

**Accepting**: the lobby's `invite.received` event becomes an in-game prompt (never over the menu or another list); Join
squad answers `invite.answer` and queues `SCE_SYSTEM_SERVICE_EVENT_SESSION_INVITATION` (0x10000002: session id @4,
invitation id @0x34, flag 1 @0x74, user id of local user 0 @0x90). A Join from the launcher is the same event with no
invitation id and flag 0, which the game treats as "joined from the system menu". `sceSystemServiceGetStatus` reports
the event only once the game's user manager has polled UserService, since the game drops an invitation for a user it
does not know yet; the game then shows its own Join_Invite screen and joins through the session.

### Classic Matching2 structures

Offsets in bytes, EU addresses of the guest code that writes or reads them.

| Call (event) | Request | Response or event data |
|---|---|---|
| CreateContext (0x2dff10) | {own SceNpId* @0, comm id @8, passphrase @0x10, service label @0x18} | ctx id 1 |
| ContextStart (0x2dff3a) | (ctx, timeout) | context callback 0x6f02 / 0x6f01 / 0x6f03 |
| GetServerId (0x1510684) | (ctx, u16*) synchronous | server 1 |
| GetWorldInfoList (0x1510a1b, 0x0002) | {server u16} | {World* @0, u64 count @8}; World 0x28: id @8, rooms @0x18, members @0x1c |
| CreateJoinRoom (0x150b34b, 0x0101) | max slots u16 @0, flags @8, world level @0xc, internal bin attrs @0x60/@0x68, searchable ints @0x70/@0x78, external bin attrs @0x90/@0x98, member bin attrs @0xa0/@0xa8 | {RoomDataInternal* @0, members @8, count @0x10, me @0x18, owner @0x20} |
| JoinRoom (0x150da16, 0x0102) | room @0, member bin attrs @0x18/@0x20 | as CreateJoinRoom |
| LeaveRoom (0x150e26b, 0x0103) | room @0 | {room @0} |
| SearchRoom (0x150f334, 0x0106) | option u8 @0 (0x10 random, 0x08 NAT filter), world @4, start @0x10, max @0x14, flag filter @0x18, flag attr @0x1c, int filters @0x20/@0x28 (op u8 @0, attr u16 @8, value u32 @0xc) | {start @0, total @4, count @8, RoomDataExternal* @0x10} |
| SetRoomDataInternal (0x150c14e, 0x0109) | room @0, flag filter @8, flag attr @0xc, bin attrs @0x10/@0x18 | - |
| SetRoomDataExternal (0x150c295, 0x0004) | room @0, ints @8/@0x10, bin attrs @0x28/@0x30 | - (unchanged repeats answered locally) |
| GetRoomDataExternalList (0x150c614, 0x0005) | room ids @0/@8 | {RoomDataExternal* @0, count @8} |
| GetRoomMemberDataExternalList (0x150cae6, 0x0003) | room @0 | {list @0, count @8}; entry: next @0, SceNpId @0x10, role u8 @0x34 (2 owner) |
| SignalingGetPingInfo (0x150c9c3, 0x0e01) | room @0 | {server @0, world level @4, room @8, rtt us @0x10} (worst peer link) |
| SignalingGetConnectionStatus (0x1501b62) | (ctx, room, member, status*, addr*, port*) | status 1 pending / 2 active; address and port in network order |

- RoomDataInternal (0x80): max slots u16 @8, server u16 @0xa, world level @0xc, room @0x18, flags @0x40, bin attrs @0x48/@0x50
  (element 0x28: update date @0, member @8, id @0x10, data @0x18, size @0x20).
- RoomMemberDataInternal (0x58): next @0, join date @8, SceNpId @0x10, member id u16 @0x38, bin attrs @0x48/@0x50 (element
  0x20: update date @0, id @8, data @0x10, size @0x18).
- RoomDataExternal (0xa0): next @0, max slots @8, members u16 @0xa, server @0x10, world level @0x14, room @0x20, owner SceNpId*
  @0x40, ints @0x58/@0x60 (attrs 0x4d..0x53 in order), bin attrs @0x78/@0x80.
- Room events: 0x1101 member joined and 0x1102 member left {RoomMemberDataInternal* @0}; 0x1103 kicked and 0x1104
  destroyed {cause u8 @0}. Signaling: 0x5102 established when the member's P2P link connects, 0x5101 dead when it leaves.
- Errors the game tells apart: 0x80550d13 no such room (also another build), 0x80550d15 room gone, 0x80550d19 full,
  0x80550d02 service unavailable, 0x80550d03 busy (rate limited); 0x80550cxx are the port's own.
- Member ids are opaque to the game: 0x10, 0x20, 0x30, 0x40. Rooms have at most 4 seats.

## Peer-to-peer socket

The game opens one `sceNetSocket("udpp2p_socket", AF_INET, SCE_NET_SOCK_DGRAM_P2P)` (EU 0x1504b3c), sets SO_NBIO and two
PS4 crypto options (accepted and ignored), binds port 3658 with its vport (1872), and on its network thread polls a new
epoll per pass, sends only while the socket is writable (`sendto` with the member's address and its own vport, up to
6144 bytes) and reads with `recvfrom` until EAGAIN (0x80410123). Shutdown is abort, shutdown, close.

`src/runtime_p2p.cpp` maps that socket onto one host UDP socket (`net::PeerSocket`):

- Every room member has one room-wide virtual endpoint, `127.65.76.78` with the member id as the port, the same on every
  PC of the room. `SignalingGetConnectionStatus` reports it, `sendto` routes it to that member's link and `recvfrom`
  reports it as the source, so the game's exact address match holds whatever the real path is (LAN, public, UPnP,
  relay, or a NAT that changes ports). A real address never reaches the game.
- Each datagram is one PeerSocket message, unchanged: the game's packets are never parsed or translated. Links are
  authenticated (HMAC of the room key), ordered and retransmitted; a datagram to a member whose link is not connected yet
  is dropped as UDP would drop it, and the game resends.
- The socket is always writable while bound (EPOLLOUT); readable when any member's link holds a datagram; hang-up after
  abort or close. Other socket types (debug consoles, HTTP) stay unreachable, as offline.
- A second instance on one PC gets a free UDP port when 3658 is taken; the lobby tells peers the real port.

## Signaling, NAT traversal and the relay

The game's P2P layer sits on Dragon's Crown Pro PC's proven peer transport (`src/net/peer_socket.cpp`, same revision):

- **Endpoint report** (`udp`): once the socket is bound, STUN (RFC 5389 from the game's own socket) and UPnP get up to
  5 s; then the client reports the endpoint peers should dial: the local port when the lobby is on the LAN, else the UPnP
  mapping when the router's WAN address is public, else the STUN port, else the local port. A client the lobby sees over
  IPv6 also reports the public IPv4 it found (`public_ip`); IPv6 is never turned into `0.0.0.0`.
- **Candidates**: the public endpoint, plus up to four LAN candidates (loopback and private IPv4, local port). The lobby
  validates them (private, loopback or link-local IPv4 only) and passes LAN candidates only to members behind the same
  observed address; endpoints go only to members of the same room. Duplicates and unchanged reports are dropped.
- **Linking**: a member's link starts once its endpoint is known and stable for 0.5 s and ours reached the lobby (or 8 s
  passed); both ends punch and send HELLOs to every candidate (100 ms, then 250 ms, for 15 s). The member becomes
  "active" for the game only when its link is connected.
- **UPnP**: SSDP discovery, AddPortMapping (UDP, 1 h lease renewed, next ports on conflict), removed when the socket
  closes; tried automatically, never required. `ALN_UPNP=0` disables it.
- **Relay**: direct is tried alone for 2.5 s, then the lobby's relay is offered beside it; the first authenticated path
  wins. A direct link that turns critical later moves to the relay without the game noticing. Relay frames carry the
  same datagrams byte for byte ("DR", version, type, room token, member, sequence, length; payload <= 1200 bytes); the
  lobby forwards only between live members of the same room and build that asked for it, writes the sender's member
  itself, and enforces per-connection and per-room budgets.

## Leaving a squad and the timers

Every value is read from the code (`server/lobby/src/lobby.js` `LIMITS`, `src/net/lobby_link.h`, `src/net/peer_socket.h`).

| What | Behaviour |
|---|---|
| Clean exit (Exit Game, window closed, guest exit) | `runtime_online_leave` sends `room.leave` and closes the lobby link, waiting at most 1 s for the answer: the member is removed at once (`room.member_left`, why `leave`, and `peer.gone`), its seat is free and friends see it offline. A leave of the held seat never counts against the socket's room operation limit, so it is not refused after many room operations. Without it a closing process only closes its socket and the seat waits out the grace period. |
| Friend presence | Ends when the account's last present socket closes: `friend.offline` at once, for a clean close or a killed process (the OS closes the socket). There is no presence TTL. The lobby has no idle timer of its own: a socket that goes silent without closing is ended by the player's own link (a keepalive `ping` every 20 s, dead after 45 s without any frame, then 25 s of reconnects) or by the hosting platform. |
| Room seat after a closed socket | Held for `LIMITS.graceMs` = 30 s (the player may `room.resume`); then removed with why `disconnect`, with `peer.gone`, `room.member_left` and owner migration. A held seat still counts: the room stays full for 30 s. A room whose members all dropped is deleted 30 s later. |
| NP session | One per room, no member list of its own; it is deleted when the room's last member goes, or when its owner ends it. |
| Invitations | Expire after `LIMITS.inviteMs` = 30 min (checked when invitations are used) and are deleted with their room. |
| Public Lobby listing | An entry with no keepalive for `LIMITS.lobbyStaleMs` = 75 s is left out of the list. |
| Peer link (P2P) | A direct or relay path with no traffic for 10 s (`PeerSocket::Options::idle_timeout_ms`) is logged as timed out and dialled again; a link that does not connect in 15 s fails. A dead peer link alone never removes a member: only the lobby does, after the times above. |

`tests/online_hle_tests.cpp` (clean exit) and `server/lobby/test/cleanup.test.js` (fake clock) cover these.

## Lobby protocol (version 1)

One WebSocket per process, JSON text frames (`{"op", "seq", ...}` answered `{"re", "code", ...}`, events `{"ev", ...}`),
binary frames for the relay, `ping`/`pong` every 20 s. The full Dragon protocol applies (`server/lobby/src/lobby.js`),
with these differences:

| op | Alienation |
|---|---|
| `hello` | `game` must be `Alienation` (else `wrong_game`); `build` (`CUSA00062-1.00`) required for rooms; the answer adds `backend` |
| `room.create` / `room.search` / `room.join` | need a build; other builds are left out (`incompatible` count) or refused (`incompatible` with `build`); a duplicate online id is refused (`name_taken`) |
| `room.external` | `rooms` (1-20 ids): RoomDataExternal of the own room or findable rooms |
| `room.members` | `room`: `members [{id, name, owner}]` |
| `rooms.list` | the launcher's public rooms of its build: `rooms [{host, players, slots, joinable, version, minutes}]`, `total`, `incompatible`, `rev`; a listed reader also gets `host_player` (the host's current listing handle) on the rooms of other listed hosts, which is how the launcher shows one entry per host |
| `friends.list` | rows add `build`, `joinable`, and `session` when the viewer may join that squad from the friend list |
| `session.create` / `.join` / `.data` / `.update` / `.leave` | NP sessions (table above); one per room, gone with its room |
| `invite.send` / `.list` / `.answer` / `.used` | invitations to a session, to friends only, 30 minutes; events `invite.received`, `invite.answered` |
| `rooms.list` | a joinable public room adds its `session` (what the game's own room list joins through); a room whose description (attr 0x55) the game wrote adds `invasion` (`allowed`, `disabled`, `active`) and `invadable` |
| `room.join` | optional `role`: absent or `cooperative`, or `invader` (Invasion, below); any other value is `bad_request` |
| `party.report` | not supported |

## Invasion

Invasion is the game's own player versus player join; nothing of it is reimplemented. State: played by hand on CUSA00062
1.06 with two instances on one PC (What has been played); the other builds and Linux are verified headlessly only.

- The game: the host's room description (attr 0x55, packed by the game's `network_room_compress_binary_attribute`) holds
  version 2, then bit 0 friends only, bit 1 invasion allowed and bits 2-3 the invader count. In game, Square (X with Xbox
  prompts) on a squad of JOIN OR START A NEW MISSION, the mission details screen, is Invade Mission; the Network_Manager
  stores the message's `join_invader` in `join_game_invader`, and the join permission request to the host carries it as
  `is_invader`. The host refuses a second invader in every build, and an invader while invasion is not allowed only from
  1.06 (and KR); 1.00 has no such check.
- Invade Mission's own conditions (INV-M4C872, the Square handler and the guide line of Missions.Mission_Details in all
  three builds): no confirm dialog open, a mission selected, not a squad member, `Data.game_mode == 'normal'` (the
  character's mode), the squad's room-list entry allows invasion and has no invader among its members, and a world level
  equal to the player's own when the entry has one (otherwise an error sound and the world level flashes). 1.00 and KR
  also need fewer than 3 members; 1.06 instead needs the host's player info and the invader's armour upgrade level at most
  the host's plus one. The squads listed are the game's own room search: same game mode, same world level, matchmaking
  value at least 0, attr 0x4c 10, and no flag of mask 0x60000000 (the lobby's `room.search` applies these and never lists
  closed or hidden rooms). The store is `selected_online_mission = copy(entry); selected_online_mission.invade = true`;
  the menu manager then sends `stop_scan` with `join_game` set to the entry's room metadata (a table, not a session) and
  `join_invader` true, and the Network_Manager joins it with `network_manager_join_room`, which opens the squad's NP
  session itself (`members`, `sessionData`, then the room). Neither the launcher intent nor `online_join.ini` is involved.
- The traps: online only, `src/script_hook.cpp`. The role is read where the game chooses it, the `setf join_invader` of
  the three `stop_scan` builders of the mission screens (the same instructions in all three builds, and the only stores
  of that field; `tests/invasion_static_tests.py`), before any session or room request. The Network_Manager's later copy
  of the field into `join_game_invader` is not trapped: read from the message's own machine, the value carries the VM's
  foreign-read bit (bit 56), and the trap once there could never match it. This is not a cheat site. An invitation passes
  no mission screen, so the launcher's Invade is decided at the `room.join`. The game's own Invade is admitted by the
  lobby under the same rules as the launcher's; the admission was confirmed by hand for a squad listed by UNX.
  Log: `Invasion: ...`. Invade Mission names no session, so its decision binds the next Matching2 `room.join`
  (`Invasion: the game's Invade Mission joins room N`), which carries `role: "invader"`. A failure of that join is bound
  to its room (or, when it failed before any join, to the room joined next): the game's retries of it are refused, other
  rooms and sessions are untouched, Square again is a new attempt, and Enter Mission (`join_invader` false) or an
  accepted invitation to that squad is the player's own cooperative choice and ends it.
- The invitation path: accepting an invitation (or the launcher's Invade) reaches the game by two routes. The game's own
  invitation handling starts an NpWebApi `/v1/sessions/{id}/members` join by itself, before any script and before the
  character is logged in; the script-driven join (Join_Invite, `stop_scan`, then a second `members` join) follows. That
  `stop_scan` message carries no `join_invader`. The first real two-instance test showed the consequence of the earlier design: the early join was refused, that refusal
  cleared the Invade, and the second join then found nothing to judge and was admitted as a cooperative member.
- The decision point: the invitation route passes no mission screen, and the request that reaches the host is built with
  `is_invader` false. The decision therefore happens at the Matching2 `room.join` (`take_role`), from the launcher's
  intent and the session's room, and a trap on the game's `client_join_game_request` (`SCRIPT_ACTION_INVADER_REQUEST`,
  per-build window verified in all three builds, all-or-nothing with the other sites) sets the request's `is_invader` for
  the decided room only. An explicit Invade that cannot be carried out ends as a refusal with a short notice, never as a
  cooperative join; an explicit Join is untouched.
- The session id and its lifecycle (`runtime_invasion.cpp`): the Invade from the launcher is an *intent* tied to the
  36-character session id (kept for 10 minutes before the game starts the join, 60 seconds after). The early native join
  passes (logged once) and changes nothing. The `room.join` of the room that session names is then the invader join. A
  refusal (character not eligible, mismatch, expiry) becomes a *failed squad* for two minutes instead of clearing the
  intent: the squad's `members` joins answer 403 and `take_role` refuses its room, so the automatic retry that follows a
  refusal (session join, then the Matching2 `room.join`) can never be admitted cooperatively. A new Invade, a mission
  screen's Enter Mission (`join_invader` false), the player's cooperative request of that squad (next item) or the two
  minutes end the failure. Another squad's joins are never touched. For a decision already made, a room that is not
  the decided one is refused. `Invasion: admitted ...` and `Invasion: the invader slot is released` close an invasion in the log; the first
  `Invasion:` lines name the intent, the early join, the decision and the refusal reason.
- The player's cooperative request (`runtime_invasion_cooperative_request`): every session invitation event is a join the
  player asked for (accepting the in-game prompt or the invitation list, or the launcher's Join, which starts a new game
  process), while the game's retries create none. It is reported before the event is queued. For that squad it ends a
  failed or unfinished invasion, and for 60 seconds, renewed when the session names its room, that room is never refused
  for an earlier invasion. An unfinished Invade of another squad is dropped without a notice and its retries stay refused.
- An unanswered invader join that is no longer wanted: the lobby may have seated it before the game hears of it. The
  runtime sends `room.leave` with `cancel` set to that `room.join`'s request number, on the same socket, so it is handled
  right after the join and before anything sent later (a cooperative join of the same or another squad is admitted at
  once). It does so before any other room join or create, when the game leaves that room, stops its Matching2 context or
  exits, and when the invasion stops waiting (another request of the player, or its 60 s limit). The late answer is not
  applied: the game gets the refused-join error for that request, no room is adopted and no peer is dialled. When the
  game gives up itself (leave, context stop, creating a squad) its retries stay refused. The host may see the invader
  arrive and leave. When the connection drops with the join (or its cancel) unanswered, the next socket sends
  `room.leave` with `abandoned` set to the join's request number before anything else; without a reconnect the seat ends
  with the usual 30 s grace.
- Eligibility and the character: the character the game plays is the one of its last UNX login, which happens before the
  script-driven join; the launcher's Invade never picks or alters it (the game's own character selection runs as usual).
  Cheat in this session, an unknown character (this PC did not see it created) or a character marked modified is refused
  on the client with a notice in the game (the game's own choice list: the reason and "use a verified character"), never as
  a silent cooperative join; the Worker repeats the check from the stored character (`integrity` 0 required, or what the one
  recovery of version 0.3.0's marks made of it, see [UNX.md](UNX.md#recovery-of-the-marks-of-version-030)). No login seen
  yet is not blocked on the client: the Worker decides. Integrity protection is untouched and saves are never changed.
- The guest invader flag, the session, the Matching2 member role and the Worker admission role must agree: the room join
  carries `role: "invader"` only when the intent, the native decision and the session's room match; the Worker seats an
  invader only through that role, and a cooperative `room.join` of a room that has an Invade intent is refused client-side
  (`Invasion: ... refused here`) and, for a member already seated, never created.
- Hardcore (settled in INV-M4C872): the PlayStation manual states that in Hardcore mode invasion cannot be set to "not
  allowed" (https://playstation-doc.net/j/alienation/mission.html: ハードコアモードでは、侵略を「許可しない」設定にすることは
  できません), and the INVADE_OPTION row of the mission screen is built only when `Data.game_mode == 'normal'`, so a
  Hardcore host's description always reads allowed. The invader side decides it: Invade Mission and its Square prompt
  exist only when `Data.game_mode == 'normal'`, and the room search lists only squads of the player's own mode. A Hardcore
  character therefore never invades, and a Hardcore squad is never invaded. The Worker refuses a Hardcore invader
  (`not_normal`) and a Normal invader of a Hardcore room (`mode_mismatch`), and marks Hardcore rooms not invadable in
  `rooms.list`; the launcher disables Invade on them ("Hardcore squads cannot be invaded."). Cooperative Hardcore play is
  unchanged.
- The invader request (INV-F6A283, static review of the three builds): `is_invader` of the Join_Invite request is the one flag
  the join sends. Its readers are the host's admission (`is_invader` of the request, then the refusal when `help_call.
  invasion_allowed` is not true, 1.06 and KR), the member list the host keeps for every member (`is_invader` copied when the
  member is added) and the `join_game_invader` variable that feeds the `joinOnlineMission` request and the `game_server_id`
  message. The trap writes the request's flag, so the request, the host's member entry and the Worker's role agree; an
  invitation leaves the `join_game_invader` variable as the game made it (the Worker only acknowledges `joinOnlineMission`). The mission screen's own flag `selected_mission.invade` is read by the mission list's join request, the
  summary/XP code and the level start (which turns it into `extra_params.invade`, and the spawn of a Player_Character copies
  `extra_params.invade == true` into its `is_invader`). The Join_Invite screen never assigns it; see the next item for why
  the invitation path needs it after all.
- The fourth real test (INV-P8D641): Worker admission and the P2P join succeeded, but the guest then played the host's
  mission cooperatively. Joining a host that is already in a mission, Join_Invite builds a mission from the room's filters
  (`is_invited` true, no `invade`) and sends `run_game` to the menu manager, which copies it into `selected_mission`. Its
  join request (`is_invader = selected_mission.invade`), the level start (`extra_params.invade`, so every level's
  Add_Players spawns the local Player_Character with `is_invader`), the encounter handling (kills, deaths, `invader_points`)
  and the summary all read that flag, so all of them stayed cooperative. The Join_Invite request trap of INV-C9F274 sits on
  the other builder, the one that runs only after the host's game is over, which is why it never ran. Natively an invader
  of a host whose game is over is aborted by the game itself, so that trap is kept but cannot start an invasion. A trap on
  run_game's copy (`SCRIPT_ACTION_INVADER_MISSION`, the same window in all three builds) now runs the game's own Invade
  Mission store (`selected_mission.invade = true`, the instructions of Missions.Mission_Details) for an invitation's
  mission without `invade`, and only while this process holds a room it was admitted to as the invader; every other
  mission, and every mission of a process that is not the admitted invader, is untouched. Prerequisites stay native:
  Join_Invite still refuses an invitation of the other game mode or world level before run_game, and the host still
  refuses a second invader and (1.06, KR) an invader while invasion is not allowed.
- Native diagnostics (online only, all-or-nothing with the other Invasion sites, bounded to 8 lines per step):
  `Invasion: room N: the invitation's mission becomes the game's Invade ...` (or `... is left as it is`), and
  `Invasion: native: ...` for the menu manager's join request (`is_invader`), the level start (`selected_mission.invade`,
  the local character's role), the host's admission test and refusals, the `host_permission` result, the kill counters
  (`inc_killed_invaders`, `inc_killed_defenders`) and the deaths. Values of ordinary cooperative joins are logged only
  while this process is an admitted invader. The loader's `Invasion:` line counts the verified sites.
- The lobby: the game's next `room.join` sends `role: "invader"`. `server/lobby/src/invasion.js` seats the invader only in a
  public Normal room whose whole description (at least the 0x3c bytes of the structure, version 2) allows invasion, has no
  invader (described or seated), is of the invader's game mode and has a free seat, and only for an account whose UNX
  character is verified (`integrity` 0) and Normal; a short or malformed description is never admitted
  (`invasion_unknown`). Whether invasion is allowed is the description's bit, never the UNX online mission's copy
  (INV-C7A946): the host's admission checks its Network_Manager's `help_call.invasion_allowed`, and the Network_Manager
  rewrites the description from that same value after every option change, while `createOnlineMission` carried one copy
  of it when the room was created and `updateOnlineMission` never carries it again. Refusals: `not_public`, `invasion_unknown`, `invasion_disabled`, `invader_present`, `not_normal`,
  `mode_mismatch`, `not_eligible` (and `full`); the game sees a refused join, the log names the reason. Invade Mission's
  per-build rules are applied by the lobby too (INV-R6E819), so the launcher's Invade and Find Invasion follow them:
  `squad_size` refuses an invader of a 1.00 or KR room that already has three or more members; in a 1.06 room the host's
  UNX character (each side's is the one its own connection signed in with) must be known (`host_unknown`) and the invader's level at most the host's plus one (`level_gap`).
  For a side that has not signed in on its connection every character of the account has to pass, never the last one used.
  The lobby compares the levels stored from each side's UNX login, which is the value the game compares (the armour's
  upgrade level); the game's own Invade Mission still applies its rule before it joins. A Durable Object runs one
  message to the end, so two invaders asking at once are judged one after the other. The seat is freed like any other
  (leave, or the 30 s reconnect grace).
- The squad's description after a member leaves (INV-N8F247): the host's Network_Manager republishes its room
  description (invasion allowed, invader count, members) only when it gets its own `update_room_filters` message, which
  the game sends when a member's info arrives but not when a member leaves. A departed invader therefore stayed in the
  description and the squad was refused as `invader_present` until something else republished it. The port's script
  patch (`launcher/room_leave_script.c`, online only, all three builds) makes the host's Leave branch send that same
  message through the join path's own helper, so the game recomputes the description from its member list once the
  Leave is processed. A dropped connection is not a Leave: the lobby keeps the seat for its grace period and the
  squad stays invaded until then. Log line: `Squad description: ...`.
- Admission is one storage transaction (INV-H8D462): the seat, the invader and defender encounters and the room's counters
  are written together or not at all, and the host hears `room.member_joined` (and the peers their endpoints) only after
  the answer went out. A failure leaves no seat, no encounter and no peer event; the joiner gets `internal` and can try
  again. A `room.join` from a socket that already holds a seat is refused (`in_room`) and changes nothing. The Worker log
  names the operation, the stage, the schema step and whether anything was stored; the dashboard counts `internal_errors`.
- An admission stays revocable until the squad's own game counts the invader: the host publishes a room description
  with one invader after it processed the invader's join request (seen in the 1.06 two-instance logs), and republishes
  zero when the invader leaves. The lobby takes that count only from the owner's `room.set_external`, never from the
  invader, and counts it even when the write budget refuses the update. From then on no cancel, release or disconnect
  takes anything back. The record is kept with the seat (`members.admission`, schema step 19), so it survives a dropped
  connection and a restart.
- Giving up a revocable admission takes back the encounters it wrote (earlier ones return to their own time), including
  the Defense encounter of a player seated beside that invader meanwhile. That happens on `room.leave` with `cancel` or
  `abandoned` naming that join, or when the seat ends by disconnect, in each case within 20 s of the admission (for a
  held seat, counted to when its connection was lost). `abandoned` releases only the invader seat of the same account
  and request number. A plain leave or a kick takes nothing back, as before, so released clients are unaffected. A
  cancel that arrives before the host's announcement counts as unannounced, even if the host's game had just let the
  invader in.
- Schema step 16 rebuilds `invasion_encounters` when a database still has the first version of step 15 (one row per
  account, no side): every encounter write failed there, which was the `internal` refusal of the third real attempt. Step
  16 copied each old row to both sides; step 17 (INV-K7E392) turns those copies, and any row whose side is not known, into
  side `unknown`, which keeps its time and opens neither the Invasion nor the Defense board. Encounters recorded with a
  side keep it. Each step runs in one transaction, so a step that fails leaves the database and its schema number as they
  were.
- After a failed invader join the game log follows what the game does next for two minutes (`Invasion: the game stops its
  Matching2 context, 9.1 s after the invader join failed`): its Matching2 context, room joins, NP session joins and
  leaves.
- Leaving the joining screen (INV-M4C872): a `room.join` refused on the client is answered through the request callback
  with the same error as a lobby refusal (it used to fail synchronously), so the Network_Manager's own room error handling
  runs: three retries 3 s apart (each refused again), then `too many join_room retries, giving up`. The Join_Invite screen
  (invitation and launcher Invade) never reads that error; it leaves only through its own `invitation join timeout`
  (`45 < join_wait`: FAILED TO JOIN GAME, then a Network_Manager `reset` with `scan_games`). A trap on that comparison
  (`SCRIPT_ACTION_INVITE_TIMEOUT`, one window in all three builds) makes it true at once while the screen's `session_id`
  is the session whose invader join failed, so the game takes its own failure branch: back to the menu, online kept, a new
  Invade or a cooperative Join possible. No input is simulated. Log: `Invasion: the invitation screen ends its wait ...`.
  Whether the mission details screen recovers by itself after Invade Mission's give-up has not been seen in game.
- The launcher: the Lobby list shows each public room's invasion state (Invasion Allowed, Disabled or In Progress) and
  offers **Invade** (compact, red) beside **Join** when the lobby has the `invasion` capability and the room is invadable;
  the button's tooltip names what blocks it (also "Hardcore squads cannot be invaded."). Invade writes `mode=invade` into
  `online_join.ini`. If the game cannot trap
  the invader join (Online off, an unknown build, a changed block), the join is cancelled with `Invasion: Invade
  cancelled ...`, never turned into a cooperative join.
- The notice: a refused invasion shows a small window in the game (text wrapped to its content, **OK**; Enter or the
  confirm button accepts, Escape or the back button dismisses; one at a time) with a player-facing sentence, never the
  internal reason. It does not hold the loading screen: the join has already been refused when it opens. Since INV-R6E819
  it is shown only for what the game cannot say itself: the character's eligibility (`not_eligible`, `not_normal`), the
  build's rules (`squad_size`, `host_unknown`, `level_gap`), an expiry, or a service error. A squad that stopped being
  invadable since it was listed (`invasion_unknown`, `invasion_disabled`, `invader_present`, `mode_mismatch`,
  `not_public`, `full`, `closed`, `not_found`) gets only the game's own FAILED TO JOIN GAME, so the player never sees two
  messages for one failure; the log line ends with `(the game's own failed-join screen tells the player)`.
- Scores: the game submits Invasion (board 12) and Defense (board 13) itself through NpScore (docs/UNX.md); the Worker
  keeps the best, so a repeated cumulative total changes nothing. A score is recorded only from an account that took
  part in an invasion on the matching side within the last 24 hours: board 12 (Invasion) needs an encounter as the
  invader, board 13 (Defense) one as a defender (the host or a member of the squad that had the invader). Being in some
  invasion on the other side proves nothing for the board (`invasion_encounters`, side column, schema step 15), and the
  character must not be marked modified. The client's checks are safeguards; the Worker's (role admission, integrity,
  mode, encounter side) are the validation. The encounter is still recorded at admission (one given up before the host
  announced the invader is taken back, above); the game's own proof that the
  invader really fought (its kill counters and deaths above) is logged on the clients only and is not sent to the Worker.
  A submission without an eligible encounter is still answered `ok`, with `recorded: false`; the client log says which
  (`NpScore: score.record board 12 -> ok, stored` or `ok, not stored: ...`). Both boards stored a score in the
  2026-12-07 manual test.
- Finding a squad to invade is the game's own: no build has a global or quick search (the manual lists only the Battles
  map's games of other players, Invade Mission on a listed game and the visibility filter). The squads come from the
  map's own discovery (below); the player chooses one on the mission's squad list and confirms Invade Mission. The port
  adds no in-game prompt, walk, cursor movement, confirm override, search request or dialog (the earlier Find Invasion
  experiment, INV-R6E819 to INV-S4B782, was removed in INV-R9F624).
  - Repeated invasions: `launcher/room_leave_script.c` makes the host's room description rebuild when the invader
    leaves, so the squad lists as invadable again.
  - The launcher (INV-N8F247): **Find Invasion** beside **Refresh lobby** in the Lobby header (**Stop search** while it
    waits) asks for the public rooms once, then the Lobby lists only the squads Invade can be chosen for, until **Show
    all squads** is pressed; the periodic room reads keep that list current. Nothing is chosen, joined or started by
    itself: the player presses the row's own **Invade**. The launcher does not know the character, its game mode or
    world level, so the game's Join_Invite and the lobby's admission check those. Status lines under the list:
    "Searching for an invasion...", "Squads you can invade. Choose one and press Invade.", "No eligible missions
    found.", "Could not read the public rooms.".

## Squads on the Battles map

While UNX is online the map lists other players' public squads from the original UNX online-mission service, which
this port serves from the lobby Worker (docs/UNX.md, Online missions): the host's game registers its squad with
`createOnlineMission` once its room exists, the map asks with `startViewingOnlineMissions` and the Worker pushes
`onlineMissionAvailable/Created/Updated/Deleted`. Each record is one public lobby room of the same game build and online
version, game mode and world level (Friends Only rooms only to friends, private rooms never), with its host, members,
invader read from the room, and Invasion Allowed from the room description (the host's live `help_call`; the
registration's copy only while a room has no description); player ids are sent as strings, the only key the game's player cache takes. The game's own event code and Data list it on the mission's JOIN OR START
A NEW MISSION screen, and joining is the game's own room join with the host's room description. When UNX is offline the
game's own Matching2 room search lists the squads instead; the port does not change the game's choice between the two.
The log names each online-mission event and its connection (`UNX: onlineMissionCreated 7 (host Alice) sent over connection
1 (612 bytes)`), each mission the game lists or refuses, and a summary when the map stops viewing. The game's own
handling of an event is observed, never changed: `Invasion: UNX online mission <id>: <stage>, <what the game read>` follows
it from the script's receive through the dispatcher, the platform and test_mode checks, Data and the map screen, names
every silent drop, and `Invasion: UNX online mission path so far: ...` counts the stages reached. Squads appeared on both
maps in the 2026-12-07 manual test. The host is the record's `host_id` and `members` are the other players only, as the
game's squad screens count them (Join needs fewer than three members): the host is never listed twice (INV-C7A946). UNX
connections the game ends and opens again around a squad's room changes are the game's own (docs/UNX.md, Connection
lifetime); each new login empties the game's list and its next view gets the whole current list again.

## Local co-op

CUSA00062 1.06 adds local co-op; 1.00 and the KR build have none (`tests/patch_site_tests.py` checks each
build's menu bytecode). Up to four players: each controller is a local user, and the game's user manager opens a pad for
every user it hears of (the initial user at start, then each LOGIN event). Another player joins by pressing OPTIONS on
their controller ("Join Local Co-op" on the squad screen, "Switch Player" on the player screen); each local player has
their own class, gear, save (per user) and trophies. The port gives the first gamepad (or the keyboard) to player 1 and
each further gamepad, in the order they connect, to players 2 to 4 (user ids 1-4, "Player N", the PS4 colours); a
disconnected controller keeps its user, and its slot takes the next controller that connects; the light bar follows
the game's player colours on gamepads that have one.

Local and online do not combine: the game creates its online context for local user 0 only and switches to offline when
a local player joins ("You have switched to a local co-op game and are now offline"). Local guests never need an online
identity.

How 1.06 holds local players: they are members of `Network_Manager`'s room (`room_member_list`,
`network_room_get_local_player_index`), so the room's four seats are the limit for local players as for online ones; the
network status machine runs per local player (its `player` variable) and only player 0 paints the status box. Each
player saves through their own user: the game mounts the same directory name, `savedata`, once per user, and the port
keeps each user's copy apart (`<profile>/savedata/<user id>/<title>/savedata`, mount points `/savedata0`, `/savedata1`,
and so on in mount order; `tests/savedata_tests.c` mounts users 1 to 4 at once).

Why 1.00 and CUSA04430 lack it: besides the menus, their executables do not register 27 (KR: 22) engine natives that the
1.06 scripts call, among them `online_user_set_active`, `persistence_is_save_queued`, `controller_reset_light_bar`,
`wwise_sound_new_controller` and `wwise_trigger_event_for_controller` (per-controller audio). Moving the 1.06 scripts onto
those builds would need these engine features rebuilt in the port, so CUSA00062 owners get local co-op from the 1.06
update (Install Update), and the KR build has no known update that adds it.

Where a later telemetry report can count players: local users from `libSceUserService` logins (`runtime_users.c`), room
members and their names from Matching2 member events (`runtime_matching2.cpp`), the party size as the room's member
count; per-member binary attribute 0x59 is passed through and not decoded, so a player's class is not known to the port
yet.

## Testing

Headless (no game, no window):

```
cd server\lobby; node --test "test/*.test.js"     # protocol, builds, rooms, friends, relay, limits, dashboard
tools\test.ps1                                     # everything headless, with a loopback lobby for aln-online-hle-tests
tools\test.ps1 -Filter ALN-8SBSF3                  # the World Level rejection, room metadata and Worker regressions
```

`aln-online-hle-tests` calls the classic Matching2, NpWebApi, Invitation dialog and libSceNet entry points as the game
does while other players use the lobby protocol and connect over UDP: the unreachable-service path (0x6f01), context
start, world list, room create (hidden, then public), the member join event with its SceNpId and attribute 0x59,
endpoint exchange, signaling pending then active at the virtual endpoint, epoll writability, datagrams both ways (6000
bytes, exact source match, EAGAIN when empty), member and room external reads, a KR room invisible and refused from the
EU build, member leave (0x1102, 0x5101), leave, search; squads of four (the game as the fourth member, a fifth refused,
a member leaving and taking the same seat again), two and three seats, a full room (0x80550d19) and a vanished one
(0x80550d13); a guest no direct path reaches connected through the relay; the session of a hosted squad (the game's
multipart POST) joined by another player; privacy changes; the friend list and its npId; the Invitation dialog sending to
a friend; an invitation received, prompted, accepted and delivered as SESSION_INVITATION, then the join through POST
members, GET sessionData and JoinRoom; a declined invitation; the launcher's Join file, fresh and too old; the launcher's
Accept and play (the launcher's own online client receives the invitation while no game runs, accepts it and writes the
Join file with the invitation, which is delivered as an accepted invitation, then the session's room joined);
the game inviting three friends at once (independent invitations, one declined, the others accepted out of order, a new
invitation to the one who declined, the room full at four, a guest leaving, another player taking the seat and the
first one refused until it is free again); rooms of two, three and four players hosted by the game, each with its
session, a search that finds it and hides it when full, the seats, the member events and the external member list, and
the full mesh: every pair of players (1, 3 and 6 pairs) linked through its own peer socket, a datagram each way over
every pair, then a guest leaving, its seat taken by another player and the first one rejoining with the mesh restored;
socket abort/shutdown/close and context stop. The game asks Matching2 for a full mesh (`network_topology_full_mesh`), so
every member links every other one: six links for four players, each instance making its own three.

`aln-local-pad-tests` drives SDL3 virtual gamepads (physical backends off) through libScePad and libSceUserService:
enumeration at start, two, three and four local controllers with their LOGIN events and pad handles, OPTIONS on the
second player's pad, a fifth controller ignored, a disconnect and reconnect keeping the user, names, colours and the
light bar. `aln-online-view-tests` checks the Online page model: the connection status from the live link and the
stored test, friends (Join only for a compatible, joinable squad), invitations, public rooms and the Join file.

Instances on one PC (each its own profile, saves, identity, logs and UDP port; the Online name is the callsign):

```
tools\online-instance.ps1 -Name alpha                       # terminal 1, online as Alpha
tools\online-instance.ps1 -Name bravo                       # terminal 2, online as Bravo
tools\online-instance.ps1 -Players 4                        # Alpha, Bravo, Charlie and Delta at once
tools\online-instance.ps1 -Name alpha -Build CUSA00062-1.06 # pinned to one prepared build
tools\online-instance.ps1 -Players 2 -Lobby ws://127.0.0.1:8790/  # with tools\online-lobby.ps1 in another window
tools\online-instance.ps1 -Players 2 -Friends               # then Alpha sends Bravo a friend request, Bravo accepts
```

Three or four full games on one PC can exhaust Windows commit and video memory (a real 4-instance run reached 105862 of
106257 MiB commit, then DirectSound and a 1920x1080 Vulkan image failed in the fourth process). With `-Players 3` or
`4` (or `-Resources Light`) every instance but Alpha runs a light profile written into its own `alienation.ini`:
windowed 1280x720, render resolution 720p (`-LightResolution 480p` is the lowest the launcher offers), SMAA, FSR 1 and
RCAS off, texture filtering from the game, and `ALN_AUDIO=none` (silent timer sink) for its process. Windows stay
visible and playable. `-Players 2`, a single `-Name` and `-Resources Normal` keep the settings as they are, and an
instance that was light gets its earlier values back (a value it no longer has at the light value is kept). The
guest's own memory (5056 MiB direct pool and the mapped ranges) does not depend on these settings; what shrinks is the
video memory that scales with render resolution (720p is 44 % of the 1080p pixels, 480p 20 %) and the audio device.

Two instances are not friends until one accepts the other's request. `-Friends` does that through the lobby with the
normal protocol (`tools\online-friends.mjs`, each instance signed in with its own identity and presence off); against
the development lobby `tools\online-lobby.ps1 -SeedTestFriends` seeds the same friendship. By hand: Online page, Friends
tab, enter the other instance's friend code, Send request, and Accept on the other one.

What to look for in each instance's log: `Online: on as ...`, `Matching2: signed in to the lobby`, `Online status:
connected`, `Friend: Bravo is now your friend`, `Friend: Invite dialog: ...`, `Matching2: created
room N` / `joined room N` with the room's world and the game's World Level, `Session: created ...` (host) or
`Session: joining ...` and `Session: ... leads to room N`
(joiner), `Net: P2P socket ... bound`, `Matching2: endpoint reported`, `Matching2: member 0x20 linking`, `P2P: link N ...
connected via LAN / public / the relay`, `Matching2: member 0x20 established`, `Friend: invite sent to ...`, `Friend: ...
invited you`, `Friend: invite accepted`, `Runtime: system event 0x10000002 delivered`, and at the end the `P2P: member
0x20 ...` line with datagram counts. A `WebApi: ... is not provided` line names a request the port does not answer.

Two instances on one PC connect through their LAN candidates; NAT traversal needs two PCs on different Internet
connections (see the manual A/B test in the delivery notes).

## Deploying the lobby

See [server/lobby/README.md](../server/lobby/README.md): `wrangler secret put ALN_DASHBOARD_TOKEN`, then
`.\tools\worker.ps1 -DryRun` and `.\tools\worker.ps1` from the repository root. Deploy the Worker before releasing a
launcher that relies on a Worker change; Lote 11 needs no order (an older launcher keeps working with the new Worker).
League XP above 2,147,483,647, up to 9,007,199,254,740,991, is shown whole once both sides are updated: the Worker that sends it
and a client newer than 0.3.0. Either side may be updated first; with an older one the capped number is shown as before. The
limit of a single mission stays 2,147,483,647 XP. There is no migration, and rolling the Worker back only brings the capped number
back (docs/UNX.md).
The League screens of CUSA00062 1.00 and CUSA04430 are opened by the client alone: no Worker change, no migration and no order of
updates ([BUILD_PARITY.md](BUILD_PARITY.md)).
ALN-8SBSF3 needs the 0.3.0 Worker first: it accepts room world 0 and corrects rooms created by 0.2.2 launchers from
attribute 0x4f, so their World Level 1 squads stop requiring World Level 2.

## Known limits

- Friends-only and invite-only squads are private: Join from the friend list is offered for a friend's private squad,
  and the game's host refuses a player who was not invited to an invite-only one (the lobby cannot tell the two apart).
- The block list is always empty; the weekly missions (TSS) still fail cleanly. Of the UNX Global Matrix features the
  Worker serves login, player data, country statistics, leagues, mission statistics, the Ark Ship and Invasion boards
  (NpScore), the assignment rotation and the online missions the Battles map lists (docs/UNX.md), and the launcher's
  Rankings page reads the same data; UNX global missions are refused as a bad request. The original server is never contacted.
- The in-game prompt for an invitation pauses the game's input like any overlay list while it is open.
- The searchable int attributes and the room description (attr 0x55) are passed through unchanged. The launcher shows
  only what the game's own filter names prove: 0x4d game_mode (bit 0 Hardcore) and 0x4f world_level; mission and
  difficulty are packed in the description and not shown.
- Peer datagrams travel on a reliable, ordered link: a lost packet delays the ones behind it by about one round trip
  instead of being lost.
