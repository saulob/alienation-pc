# UNX Global Matrix

Alienation's own online services ("UNX Global Matrix": assignments, missions, bounties, leagues, statistics) ran on
Housemarque's servers, `prod.alienation.online.scee.com:5555`, which are gone. The PC port serves the part of that
protocol it can verify from the game itself, inside the game process, backed by the Alienation lobby Worker. Nothing is
ever sent to the original hosts or to Sony.

Status: implemented and tested headlessly (protocol, router, virtual endpoint, Worker, integrity bookkeeping, and the
real game entry points against a loopback lobby). Country statistics, leagues, mission statistics and the Ark Ship and
Invasion boards are served. Played by hand so far: the Battles map's online missions and the storing of the Invasion and
Defense scores (CUSA00062 1.06, Windows, two instances on one PC; docs/ONLINE.md, What has been played). The ranking
screens are listed under "Manual validation".

**CONFIRMED** below means read from the game's code or scripts (executables and `stream.dat` of all three builds, checked
by `tests/unx_static_tests.py`); **ASSUMED** is an inference.

## What the original client is

- Script side (CONFIRMED): one state machine, `AN.Menu.Network`, owns the connection. It resolves a host, opens a
  connection, sends request tables with `server_send` and reads replies and events with `server_receive`. The natives are
  `server_connection_new` / `server_connection_new_dns`, `server_send`, `server_receive`, `server_is_connected` and
  `server_request_auth_code` (+ `_is_ready`, `_is_error`, `_get_result`). A request is `{req, seq, data}`; the reply is
  `{seq, status: "ok" | "bad_req", result}`; the server may also push `{event, data}`. Unanswered requests time out in
  script (`RESPONSE_TIMEOUT`).
- Engine side (CONFIRMED): the natives drive a TCP client with Transmitter, Receiver, Pinger and Janitor threads over
  libSceNet (`sceNetResolverStartNtoa`, `sceNetSocket`, `sceNetConnect`, `sceNetSend`, `sceNetRecv`). There is no retry in
  the engine; a script that wants a new connection creates one. A failed connect only shows as `server_is_connected`
  turning false. All three builds have identical netcode (1.06 `0x13d22c0`, 1.00 `0x13cd140`, KR `0x13ce3c0`).
- Wire format (CONFIRMED from disassembly, never run against the original server):
  - Handshake: client sends `00 00 00 08` + 8 random bytes, server answers `00 00 00 08` + 8 bytes; IV = client || server.
  - Every later frame: `u32 length` (plain, 4..0xffff) and an AES-256-CTR body (key in the executable, one continuous
    keystream per direction). The body is `u32 inflated size` (0: stored) and the value, raw deflate when the value is
    at least 0x400 bytes.
  - Values (big-endian): `0` int u32, `1` float, `2` bool (0xff/0x00), `3` string (u32 length), `4` table (u16 count,
    entries of a u32 key and a value), `5` list (u16 count). Table keys are hashes of the field names, the string-table
    hashes of the Stated bytecode; `src/unx/unx_names.inc` holds the ones this port uses and the test checks them in
    every build.
  - Ping: every 30 s the Pinger sends the fixed table `{req: "ping", seq: 0}`; the original server never answered.
- Authentication (CONFIRMED): the game asks NpAuth for an authorization code (client id
  `03eb6ace-3ae0-4d01-a399-c2d9ba8a409a`, scope `psn:s2s`) and the script puts it into its login request
  (`auth_code`, `issuer_id`, `session_id`, `account_id`). The native code never sends it. The original server
  presumably exchanged it with PSN (ASSUMED).
- Connection order (CONFIRMED): a load balancer host answers `getServerIP` with the game server's four octets, then the
  script opens a second connection to that address, port 5555, and sends `login`. Hosts: `prod`, `prod-qa` and `qa`, each
  also `.show`, `.beta`, `.nonprod`, all under `.alienation.online.scee.com`.

## Features and what this port serves

| Feature | Original requests | Served | Notes |
|---|---|---|---|
| Connection, load balancer | `getServerIP` | yes, locally | answers the virtual endpoint |
| Login, player id | `login` | yes (Worker) | result `{id}`; the game keeps it as its player id |
| Player data (level, paragon) | `updateOwnPlayerData` | yes | the logged-in character's level and paragon level |
| Other players | `getOtherPlayerData` | yes | name, country, armor, level of players who share statistics; in a room, of the character its connection signed in with |
| Global statistics | `getGlobalStats` | yes, but never asked | the 1.06 scripts handle the answer and never send the request |
| Friends, blocked users | `submitFriends`, `submitBlockedUsers` | answered `ok` locally, dropped | friends stay with the lobby and nothing served uses the game's list; it never travels to the Worker, and the answer stops the script's upload retries |
| UNX assignments / bounties | `getBounties` | yes (replacement rotation, see Assignments) | the original catalogue lived on the discontinued server |
| Server info | `getServerInfo` | no (`bad_req`) | only sets the game's secure clock |
| Global and weekly missions | `getGlobalMissions`, `startGlobalMission`, `completeGlobalMission` | no | same |
| Online missions | `createOnlineMission`, `updateOnlineMission`, `joinOnlineMission`, `leaveOnlineMission`, `startViewingOnlineMissions`, `stopViewingOnlineMissions`, events `onlineMissionAvailable/Created/Updated/Deleted` | yes (Worker) | one record per public lobby room, see Online missions; `getOnlineMissions` and the mission statistics are not served |
| Country ranking | `subscribeToCountryStatsReports`, `unsubscribeFromCountryStatsReports`, event `countryStatsReport` | yes (Worker) | totals of the missions players submitted, per chosen country |
| Leagues | `getCurrentLeagueGroupData`, `joinLeague`, `submitMissionEndStats` | yes (Worker) | groups of ten, seven-day rounds on the Worker's clock, ranked by the XP of finished missions |
| Ark Ship and Invasion boards (NpScore) | `sceNpScoreRecordScoreAsync`, `...GetRankingByRangeAsync`, `...GetFriendsRankingAsync`, `...GetRankingByNpIdAsync`, `...GetBoardInfoAsync`, request and poll calls | yes (Worker) | `src/score/np_score.cpp`; the two game-data calls are still answered "signed out" |
| TSS configuration | `sceNpTssGetDataAsync` | no | |

A refused request is answered `bad_req` exactly as the original server refused a bad request: the script logs a warning
and carries on. No feature is ever reported as working that is not. Reset periods, reward values, challenge
definitions and ranking categories live on the original server and were not invented.

1.00 and the KR build use the same protocol and field hashes; they lack `league_tier` (weekly missions, `tss_*` and the league
XP reward arrived with 1.06's free update).

**Leagues in each build** (CONFIRMED in the scripts). All three builds hold the League screens, the League row, the three
requests above and the submission of a mission's XP, so players of every build are in a league on the Worker and in the
launcher's Leagues tab.

| Build | In-game League screens | Why |
|---|---|---|
| CUSA00062 1.06 | available: the League tab of the rankings and the screen after a mission, while signed in to the online services | no switch in the scripts; the update's patch notes list leagues as added |
| CUSA00062 1.00 | available with the port, as in 1.06 | the scripts register `global_settings.enable_league = false`, their only assignment of it; the port makes it true |
| CUSA04430 1.00 | available with the port, as in 1.06 | the same switch |

With the switch off the scripts skip the league request after signing in, the League tab and the screen after a mission. With
Online Play on, `launcher/build_parity_script.c` sets it in the script block in memory. In 1.00 it also makes the open League
screen ask at once instead of after 30 seconds, keeps the `Summary` parameter when that screen closes and lets the map read its
new focus after it, as the later builds do. The log says `Leagues: switched on in this build`. The Worker knows no
difference between the builds. Checked on the scripts of each build and a local lobby, not by playing
([BUILD_PARITY.md](BUILD_PARITY.md)).

## Connection lifecycle (CONFIRMED in the 1.06 scripts)

- States of `AN.Menu.Network`: `Init` (waits for the NP login and the authorization code), `LB` (dials a host, sends
  `{req: "getServerIP", seq: 0}`, accepts `{status: "ok", result: {ip: [a, b, c, d]}}` with at least four numbers, then
  connects to that address on port 5555), `Login` (sends `login`, expects `seq` 0, `status` and a table `result`) and
  `Connected`.
- The login request: `data = {account_id, user_id, country, platform, nat_type, client_version, character: {id, armor, level,
  paragon_level, game_mode, last_login}, auth_code, issuer_id, session_id}`. The character is nested under `character`; the
  Worker reads it from there. `status: "bad_req"` shows LOGIN FAILURE and the script retries on its login delay with a new
  connection pair, which is what a refused login looks like in the log.
- After `Connected` the script asks for `getServerInfo`, `getGlobalMissions`, `getCurrentLeagueGroupData` and `getBounties` and
  uploads the friend list. A non-ok answer is logged by the script and never drops the connection. A new connection starts
  only when the socket is lost, a message has neither `seq` nor `event`, or a request is unanswered after the script's
  `RESPONSE_TIMEOUT`. The log shows every served request, its answer and why a connection ended (`UNX:` lines).
- The original server never answered the client's own `ping` (every 30 s).

## Country ranking

The Country screen sends `subscribeToCountryStatsReports` and reads `countryStatsReport` events: `data = {current_stats:
{created_at, stats: [...]}, previous_stats?: {...}}`, `created_at` an RFC 3339 time, each stat `{country,
score_high_bits, score_low_bits, score_ratio, total_aliens_killed_high_bits, total_aliens_killed_low_bits}` (64-bit
totals split in two 32-bit words; the screen orders by `score_ratio`, then country). The port pushes one report right after
the answer and then every minute while the game stays subscribed. The Worker totals the `score` and `aliens_killed` of every
accepted mission by the country the player chose (`unx_country`); a player without a country counts for the league only.
The table's AVERAGE XP column prints `score` and the ranking sorts by `score_ratio`, so the Worker sends both as the average
XP per counted player (`score` rounded down); only the kill totals are sums. `score_ratio` as an average is a replacement
rule: its original definition is not in the client. `previous_stats` is the newest snapshot at least five minutes old; snapshots are taken at most every ten minutes.

A report does not read every mission. The Worker keeps the sums of each country and character (`server/lobby/src/country_totals.js`,
in `unx_country_players`, with the last `unx_runs` row summed in `meta` as `country_runs`) and adds only the missions after that
row, then shares the finished rows with every subscriber until a mission arrives or a player begins or ceases to take part. The
figures are the same as from all missions, at once and not after a delay. The first report after a deploy sums the whole history,
in steps that are each kept; missions a Worker of 0.3.0 stored meanwhile are added the same way.

### Country map selection

The Country screen does not compute a country from the cursor's position. Its render script draws the map into a
material target, and the engine's `Node_Read_Pixel` copies the 4 bytes under the cursor with a command processor DMA from
that target's tiled guest address (CONFIRMED in the executables and scripts of all three builds). The value is the 1-based
position in the screen's own list of 60 countries (the order of `src/net/countries.cpp`), which gives the name, flag,
highlight and ranking row; China has no highlight in the original. The rendered contents exist only in the host image, so
the GPU layer answers such a copy from it (`TextureCache::ReadTargetTexel`); copied from guest memory, the value was
stale and named another country. Only the one texel is copied, and the render target keeps it unless a buffer wrote
that memory after the target's last draw. The log names each value change (`GPU: render target texel read ...`) and each
copy inside a render target that was not answered from it (`... not read from its image: <reason>`).

The map is informational: the screen takes the left stick, the right stick (zoom) and the directional pad, and neither
Cross / A nor Square / X does anything on it, as in the original (CONFIRMED in the scripts of all three builds).

Checked statically and headlessly (`tests/country_map_static_tests.py`, `tests/texel_readback_tests.cpp`). Selection
worked in a running game at 2560x1440 before any mission; after missions it named wrong countries at 1280x720, and the
correction for that is **not yet verified in a running game**. Dark patches and lines seen on the map in the same run are
not explained.

## Mission statistics and leagues

- `submitMissionEndStats` `{score, aliens_killed, league_group_id}` is sent by the result screen of a mission with valid
  statistics that paid XP or killed at least one alien; `score` is the XP the mission paid. Nothing else of the mission is
  sent or asked: not its difficulty, World Level, mode or whether it was completed, so a mission that was left or failed
  sends its XP too (CONFIRMED in the scripts of all three builds). Only that screen sends it, and until then the XP is only in
  the running game: a mission whose game ends before the result screen (closed, crashed, the computer switched off) is in no
  league and no country statistic, as in the original. The hero keeps the levels of its last autosave. The answer is the
  league data below. The scripts never send `joinLeague`: playing a mission joins a round.
- **Limits.** The scripts add a mission's XP up in a signed 32-bit number and stop at 2,147,483,647, and that is the most the
  Worker accepts (`MISSION_LIMITS`, `server/lobby/src/rankings.js`), with as many kills
  (0.3.0's Worker: 100,000). There is no lower limit in the scripts to use instead: an enemy's XP grows with its level and is
  multiplied, and an Ark Ship run has no last floor. The Worker of 0.3.0 and earlier refused more than 10,000,000 XP, which long missions of high-level characters pass on any difficulty. The difficulty itself
  (the last digit of the matchmaking value: in 1.06 0 ROOKIE, 1 PROFESSIONAL, 2 VETERAN, 3 EXPERT, 4 MASTER, 5 LEGEND; on the
  Ark Ship 0 VETERAN and any other LEGEND; 1.00 and KR as released have only the first three, as EASY, NORMAL and HARD) only decides the level of the enemies,
  whose XP grows with it. A league's stored sums go on (they are exact up to 2^53 - 1, where the queries stop them): places,
  ties, promotions and the log's note use the whole sum, and the League screen shows it whole.
- **League XP past 2,147,483,647.** The script VM's integers are signed 32-bit numbers and the wire's have 32 bits, but the
  scripts have long integers as well: decimal texts, made by `longint_new({high, low})` and `longint_add` and printed by
  `pretty_format_number` with the separators of the language. The country statistics use them, and so does the League row of
  every prepared build: it hands `score` to `pretty_format_number` when it is made and to `longint_add` while it counts up.
  The scripts have no limit for a league's sum; how the original server sent one above 31 bits is not known. So a row's `score` stops at
  2,147,483,647, and a sum that reaches it is also sent as `score_high_bits` and `score_low_bits`, the names of the country
  statistics. The Router gives the scripts such a sum as its decimal text (`src/unx/league_score.h`), in the
  running and in ended rounds and after a mission; the launcher's Leagues tab reads the same words. Every other row stays a
  plain number. This is automatic and only a matter of display: places, ties, promotions, rewards, the limit of a mission,
  levels, saves and the database are as before.
- **The place of the XP in a row.** The row draws the XP to the left from its right edge, next to the name. 1.06 and CUSA04430
  shrink the name and the XP to their boxes when a row is made, but not again while the XP counts up after a mission; 1.00
  does neither, and its two boxes overlap a little. A long XP then ran into a long name. The port calls the game's own fitting
  routine in those places (`launcher/league_row_script.c`), in every build. An XP that fits keeps its size. The largest sum,
  9,007,199,254,740,991, fits beside the longest name: at 0.46 to 0.86 of the size, depending on the font (a line of at least 13
  pixels at 720p and 20 at 1080p); ten digits are drawn at 0.75 or more. The menus are laid out in units of the screen's height,
  so this holds at every resolution and aspect ratio. There is no setting for it. The tests lay the row out and measure it; they draw no picture.
- **Older versions.** A client of 0.3.0 knows the two names, ignores them in a row and keeps showing 2,147,483,647. An updated
  client with an older Worker shows what that sends: 2,147,483,647, or up to 4,294,967,295 from the Worker of 0.3.0. It
  cannot know the sum behind such a number and leaves it as it is; the log then says `capped by an older lobby`. Words that do
  not fit their `score`, or a sum above 2^53 - 1, are ignored. The Worker can be rolled back at any time: nothing is stored
  differently.
- **Mission identity.** The script sends a refused submission again after five seconds, up to three times with `retry_count`
  raised, and then gives the mission up (CONFIRMED in the bytecode). The game port gives each first submission a random
  128-bit run id and reuses it for the resends, over a new connection and between the resends of another mission too
  (`MissionRuns`, `src/unx/mission_runs.h`); the Worker keeps `(account, run)` unique in `unx_runs`. The statistics never
  identify a mission: two missions with the same score and kills count twice, a resend counts once.
- **Character.** The port names the `character` of a mission, a level and a board score beside the game's request; a resend
  names the one that finished the mission, whoever is signed in by then. Without a name (0.3.0) it is the character the
  connection signed in with. That login is stored with the connection's room seat (`members.admission`), so the connection that
  retakes the seat, or gives up the invader join it was taken with, has it, also after the Worker was evicted or deployed. Without a login it is the only character the account
  has ever had. The Worker never takes the account's last one: where neither decides, or a resend may be
  older than a change of the character on that connection, the mission is refused with `login_required`, and a level is
  answered with the code `link_lost`, on which the client ends the UNX connection and the game signs in again. A name has to
  be a character that signed in with the same account. A stored mission stays with its character whoever sends it again.
- **A lobby that does not answer.** The scripts forget a mission whose connection ends, so the port reports a mission without
  an answer as refused while attempts are left, and the game sends it again under the same id; the connection ends with the last.
- **What the Worker cannot know.** XP, kills, level and the integrity marks come from the player's computer, and the request
  has no level, difficulty or duration. The Worker checks their type and range, the attempt (the scripts make four), that a
  mission has XP or kills, the account, the character, its marks, the identity of the mission and the request rate. A modified
  client that reports possible figures is not told apart; only a server that plays or observes the mission could do that. The
  /admin page counts what such a client may cause: missions sent again with other figures, refused, and without a known character.
  They are totals for a person to look at; nothing is refused or removed because of them.
- **Answers.** Beside `status` and `result`, which the game reads, the Worker's answer has a `reason` for the port's log and a
  `note` in words. Accepted: `counted`, `counted_without_xp`, `duplicate_submission`, `character_not_verified`,
  `duplicate_mismatch` (a stored mission sent again with other figures; the first ones stay), `character_modified`, `before_recovery`,
  `start_unknown`, `mark_unsettled`, `statistics_private`. Refused (`bad_req`): `missing_data`, `missing_run`, `invalid_run`,
  `missing_field`, `invalid_field_type`, `invalid_xp`, `invalid_kills`, `invalid_retry`, `empty_mission`, `no_login`,
  `login_required`, `unknown_character`, `rate_limited`.
- League data: `{current?: {id, tier_index, starts_at, end_time, members_promote, members_remain, members_demote},
  concluded: [...]}`; a member is `{id, score}` (the player id of the login), names come from `getOtherPlayerData`. The
  1.06 client shows each zone in the order received (its `sort` comes from the position, not from the score) and adds the promotion rewards itself (weekly XP multiplier and bullet colour), so the
  Worker sends no rewards and invents none. The result carries no `current` for a player who is not in a league, which the
  game shows as NO ACTIVE LEAGUE with its "play a mission to join" text.
- A league member row is `{id, user_id, country, score}`, with `score_high_bits` and `score_low_bits` from 2,147,483,647 XP on (`rankings.js` `leagueView`): the row renderer
  (`AN.Menu.Items.League_Item`) prints `data.user_id` as the name, `data.country` as the flag (a 16-bit region as for the profile,
  or a string; 0 is the unknown flag) and `data.score` as the XP, and `data.rewards` only when present. A row without `user_id`
  and `country` was the 0.2.2 answer.
- **Confirmed original rules** (localization and scripts): a group competes for one week (7 days); ten players; the player(s)
  with the most XP collected during the round are promoted; "play a mission to join the next league round"; nine tiers
  exist (`menu__league__tier0` to `tier8`, and a `LEAGUE0` to `LEAGUE8` style and title for each; their English names are only
  "TIER0" to "TIER8" in the game, so no division names such as Bronze to Diamond are in the client or its scripts). The League
  screen builds five `RANK0` to `RANK4` boxes and shows the tier below and above the player's own as the demotion and promotion
  zones (`tier_index` - 1 and + 1); how those five boxes map to the nine tiers is not recoverable from the client, and the
  Worker keeps nine tiers (a player alone always sits in tier 0); promotion rewards are an XP multiplier and bullet colours, computed by the client.
- **Replacement rules** (not recoverable from the client; `DEFAULT_POLICY` in `server/lobby/src/rankings.js`, every value
  overridable by the Worker variable `ALN_RANKING_POLICY`, a JSON object, out-of-range values ignored): rounds start on a
  fixed Monday 00:00 UTC; a mission joins the round that is running (the original text suggests the next one); a group
  holds at most ten players and the first player after a full group opens another; the top 30 % of a group (rounded down)
  rise one tier, the bottom 30 % fall one, never below the first or above the ninth; nobody without XP is promoted;
  players tied across the edge of a zone stay where they are; so a player alone in a group, or in a group below four,
  never moves; a player who sat rounds out keeps the outcome of the last round they played. Reward amounts, DLC
  entitlements and ammunition colours are never granted by the Worker.

## Assignments

The original "UNX ASSIGNMENTS" (the scripts call them bounties) need only one request. Recovered from the scripts of
1.06 (the 1.00 and KR tables carry the same names):

- The game asks `getBounties` after `Connected` and at the end of a mission; the answer's `result` is a list. The server can
  also push the event `bountiesUpdated` (see Daily refresh below).
- Each entry the screen reads: `id` (kept and handed back when the player claims it), `slot` (the list is sorted by it, then
  the field is deleted), `difficulty` and `difficulty_cap_max` (their ratio, clamped to 0.2..1, scales the rewards), `expires_at`
  (an RTC time: the countdown "New assignments available in approximately ..." is the time to the earliest) and `spec`:
  `command` (`defeat`), `objective` (`any` or an enemy id of the screen's icon list), `weapon` (`any`, `primary`, `secondary`,
  `heavy`, `melee`, or the names `boomerang`, `mine`, `grenade`), `location` (`any` or a story mission group id), `amount` and
  `extra`. **`extra` is required**: the screen builds its description with an unguarded read of it and the progress tracking
  reads it for every kill, so an entry without it shows its artwork but no description, objective, reward or Accept action and
  would never count (a missing field aborts the script handler silently). `without_dying` resets the progress when the player
  dies; any other string means no extra, and a JSON `null` anywhere makes the port refuse the whole answer.
- **Rewards are made by the game**, not sent: for each entry it adds `rewards` of one `metal0`..`metal4` item and one
  `core1_3`..`core4_3`-style item, with values from the difficulty ratio and the armour's upgrade level.
- Taking, abandoning, progress, completion and claiming are the game's own messages (`take_bounty`, `cancel_bounty`,
  `claim_bounty`, `bounty_ingame_update`) on its save (`stats.bounties_claimed`); no request carries them, so the Worker cannot
  see or store them. The "Complete 20 assignments" trophy counts the save's own `bounties_claimed`. The unlock (World Level) and
  the number of active assignments (`take` refuses at five) are checked by the scripts; the Worker does not gate them. The
  screen has three Active and three Available slots: of the six served entries, `new_bounties` drops the ones the character
  already took (its `used` list) and only the first three of the rest are shown, so the others appear as the player takes some.
- Replacement policy (`server/lobby/src/bounties.js`): six assignments per UTC day, the same for every player, made once,
  kept in `unx_bounty_rotations` and expiring at the next UTC midnight. The catalogue is a list of verified templates, an
  objective and weapon pair each, not independent values: `any` enemy or one of six enemies a character meets in its first
  missions (`bombcorn`, `bombcorn_volatile`, `popcorn_insect`, `creeper`, `scout`, `shooter`), with weapon `any`, `primary`
  (bullets), `secondary` (fuel cells) or `melee`, an amount from the template's own list (5 to 100) and the extra `none` or
  `without_dying` (up to 40 kills). Every pair has its text in the scripts (`defeat_any_aliens` or `defeat_named_aliens`, with
  `_melee` or `_weapon`) and its own progress test. Even slots are "any enemy", odd slots name an enemy, three different ones a
  day, and the six templates of a day are distinct. Locations are always `any`; a location needs the player to select that story
  mission, and which missions a character has unlocked is not known to the Worker. `heavy` (rockets), `grenade`, `boomerang` and
  `mine` are valid in the scripts but not offered, because when a character first owns them is not in the scripts; arch_vile
  and brute2 have boss texts, alien_spawner is a hazard, popcorn_insect_phasing has no plural name, and the other 17 enemies
  have an unknown first mission. The original catalogue, its amounts and its reward tables are not known.
- Catalogue versions: `CATALOGUE_VERSION` is stored with each rotation. A rotation of an older version, or one with an entry
  the checker refuses, is checked again when it is next served: every valid entry stays as issued (same id, same definition),
  each invalid one is made again for its own slot under the same id `<day>-<slot>`, and the row is saved, so a deployment fixes
  the current day at once and never changes what a player took (a taken id is in the character's `used` list and is not offered
  twice). The `getBounties` note lists the rotation, the catalogue version and, per slot, objective/weapon/location, amount and
  extra with the validation result, plus the slots replaced and why; the game's log prints it once per connection.
- Checked in the scripts of all three builds: `id` is only compared for equality (a string is fine); `expires_at` must be an
  RFC 3339 string, because the countdown passes it to `rtc_seconds_until`, which parses it with `sceRtcParseRFC3339` (the
  Worker's `2026-12-03T00:00:00.000Z` is accepted by the port's own parser); `difficulty_cap_max` must not be zero; nothing
  caps the rewards by world level. A new list never touches the assignments a character has taken: `new_bounties` rewrites
  only the available list. Claiming adds items or resources and `stats.bounties_claimed`; it grants no experience and the
  scripts do not submit a ranking score for it. The dashboard reports the rotation, lists served and rotations made; active,
  completed and claimed assignments are not reported because the game never sends them.

## Unlock UNX Assignments Early

BATTLES > UNX ASSIGNMENTS (the Assignments tab) exists only from world level 1, which a character reaches by finishing the
campaign once (World Level 2) or by starting with the Veteran Heroes Pack. The launcher's Gameplay setting **Unlock UNX
Assignments Early** (`unlock_unx_assignments_early`, Off by default) lowers exactly those world level checks in the game's own
scripts when the game starts. It is a supported quality-of-life setting, not a cheat: it never marks a character, changes no
save, character level, world level, experience or item, and it adds no content.

The checks are `character.world_level` compared with a constant (`launcher/unx_assignments_script.c`; the offsets are the
`int8` operand byte, from the code base):

| Check | What it decides | Original | With the setting |
|---|---|---|---|
| main screens | the Missions group gets the Assignments tab | `world_level < 1` hides it | `< 0`, never true |
| Assignments entry (1.06 only) | "player world level too low to access bounties" | `world_level < 1` | `< 0`, never true |
| network machine | `getBounties` is requested after Connected | only if `world_level > 0` | `> -1`, always |
| network machine | a pushed `bountiesUpdated` is handled | only if `world_level > 0` | `> -1`, always |

Everything else that reads the world level (enemy modifiers, Veteran Heroes, rooms, the Player screen, mission end) uses its own
copy of the getter and is not touched. 1.00 EU and 1.00 KR have the main screens, `getBounties` and `bountiesUpdated` checks; 1.06
has all four. The patch verifies each site (a window unique in the build's code, the compare opcodes, the jump targets and the
`Bounties`, `getBounties`, `new_bounties` and error string constants) before it writes the three or four bytes; any difference keeps the game's
own requirement and the game log says so (`UNX Assignments: early unlock ...`). The assignments still come from the Worker, so
Online play must be On and the account signed in; with it Off the screen has nothing to show.

Not changed: taking, abandoning, progress, completion and claiming stay the game's own handlers on its save, with at most the
game's own limit of active assignments; rewards are earned by killing the objective. Character integrity (below) is untouched:
the setting is not a cheat, so it adds no mark and no "unknown", and a character that is verified stays eligible for rankings.

## Daily refresh (`bountiesUpdated`)

Recovered from the network machine of all three builds (`tests/unx_static_tests.py` finds it independently of the port's tables):

- The event is `{event: "bountiesUpdated", data: <list>}`. `data` is the list itself, in the shape of the answer to `getBounties`
  (read with `getq`, accepted only if it is a list); the game does not ask again. After the world level check it takes the same
  path as that answer: rewards are made for each entry, then the `new_bounties` message goes to the Data machine, which replaces
  the character's `available` list, keeps the `used` ids that are still in the new list, remembers the old ids as
  `previously_available` (the NEW marks) and sends `new_bounties_available` to the screens. `current` (active, completed and
  unclaimed assignments) is never touched, so an assignment of an earlier rotation stays completable and claimable.
- The countdown on the screen is the time to the earliest `expires_at` of `available`, shown in days, hours or minutes (never
  seconds), so a new list resets it.
- The Worker cannot push on its own: the port holds the game's connection. When the game's own `getBounties` answered, the router
  remembers the boundary (`expires_at`, as a distance from the Worker's `now`, so the player's clock is never used), asks the
  Worker again 300 ms after it, and delivers a different list as the event over the same connection (`src/unx/bounty_refresh.h`,
  `RefreshAssignments` in `src/runtime_unx.cpp`). A list the game already has is ignored and asked again after 1, 2, 4, 8, 16
  and 32 seconds, a Worker that does not answer the same way, then nothing until the game asks itself (a reconnect, the end of a
  mission); no connection is ended for it. A connection opened after the boundary, or a game started after it, just gets the new
  rotation from its own `getBounties`. There is no polling: one timer per connection, one request per boundary. The refresh
  logs `UNX: assignments refresh scheduled in N s`, `assignment rotation boundary reached`, `bountiesUpdated sent` or
  `ignored` and the retry lines once per event. An older Worker that sends no `now` never schedules a refresh.
- The world level check in front of the event is lowered together with the others by Unlock UNX Assignments Early, so a character
  that unlocked the screen early also gets the refresh; without the setting a world level 0 character never asked for the list
  and never receives the event.

### Pushed lists in 1.06

The 1.06 network machine hands a pushed `bountiesUpdated` list to the Data machine with `var .user; get .idx`, but no script sets or
tests a `user` variable and the executable holds no such name, so the read fails, the VM ends the handler silently and the list is
dropped (1.00 and KR send no user; the `getBounties` answer path reads `var .user_idx`). `unx_assignments_event_patch`
(`ALN_SCRIPT_UNX_EVENT`, checked by a unique window) makes 1.06 read `var .user_idx` too. With it the pushed list reaches the Data
machine, the screen rebuilds its grid with the original NEW marks and the countdown takes the new deadline (seen in the game with a
temporary test rotation, since removed).

A save keeps the `available`, `previously_available` and `used` lists, so saves written while that test existed may hold its
entries (ids `t9dddddd-d`, or a table with the field `0x50524556`). When a save folder is mounted `src/unx/save_preview.cpp` removes
them from any list: the rest is copied byte for byte, the file keeps its size, its checksum is made again, a file the walker does not
fully understand is never touched, and the first change keeps a copy as `savedata.dat.aln-preview-backup` (the only way back from
a wrong edit of a file the game owns). The log says `Save: N preview assignment entries removed`; a clean save is not written.

### Connection lifetime

Connections of the game end after 40 to 120 s in several logs. The game's script has no inactivity or response timeout in its
connected state (`RESPONSE_TIMEOUT` is used only while finding the game server and logging in), so only the engine's Janitor,
Receiver or Pinger threads can mark the socket dead, and the port ends a connection only after a Worker failure or a bad frame, which
it logs. The cause is not established. Every shutdown or abort the game makes logs `UNX: the game shut down connection N after X ms:
Y ms since it last wrote, Z ms since the port last wrote, R requests, P pings`, which separates an inactivity limit from a fixed age.
Rotation refresh does not depend on a connection staying open: each connection schedules its own refresh from its own `getBounties`.

In the 2026-12-07 invasion test (INV-C7A946) every abort followed a Matching2 room change of that client (an invader
admitted, the room left after `leaveOnlineMission`, a new room created), 0.9 to 28.9 s after the game's last write, so it
is neither an inactivity limit nor a fixed age. The game handles it itself: its reset clears the connection, the login
phase and the queues and marks the map as not viewing, then it reconnects, logs in, empties its online-mission list and
views again. The port adds no ping reply, timeout or keepalive. Missions stay registered by room, not by connection, so
the Worker neither duplicates nor drops one.

The game's reset keeps the missions UNX had listed until the next login, while its room search, which it accepts again as
soon as the connection counts as offline, lists the same squads under their owners' names. A script patch
(`launcher/room_leave_script.c`) makes the reset of a logged-in connection send Data the
`remove_all_online_missions` that a login sends, so the map holds one source at a time. A retry that never logged in
sends nothing and leaves the room search's list alone.

## Online missions

How the Battles map lists other players' squads while UNX is online (the same code in 1.00, 1.06 and KR, except the text
of the error the game prints for a broken record).

- **Host.** After creating its Matching2 room the host's game sends `createOnlineMission {Data}`: `host_platform`,
  `base_type`, `base_id` (a string), `max_members`, `random_seed`, `difficulty`, `world_level`, `current_level`,
  `level_phase`, `active_challenges` (a bit mask), `invasion_allowed`, `friends_only`, `is_private`, `matchmaking_value`
  and `metadata` (the room description, `test_mode` and `owner_id`). The answer's `{id}` names the mission in the host's
  later `updateOnlineMission {id, current_level, level_phase, random_seed}` and `leaveOnlineMission`.
- **Viewer.** The map sends `startViewingOnlineMissions {matchmaking_value, world_level}` and `stopViewingOnlineMissions`
  when it leaves. The server answers with `onlineMissionAvailable` for each record it lists, then `onlineMissionCreated`,
  `onlineMissionUpdated` and `onlineMissionDeleted {id}` as squads change.
- **What the game needs in a record** (its event helper, run in the game's own interpreter): `id`, `base_type`, `base_id`,
  `metadata`, `host_platform` equal to the viewer's platform, `metadata.test_mode` equal to its own, and `host_player_id`.
  Missing `id`, `metadata`, `host_platform` or `host_player_id` prints "broken online mission..." and drops the record;
  missing `base_type` or `base_id`, another platform or another `test_mode` drops it silently. The helper turns
  `host_player_id`/`host_user_id` into `host_id {id, login}` and each member `{player_id, user_id}` into `{id, login}`
  (other member fields stay), reduces `difficulty` to its last digit (when `world_level` is absent it is the tens) and makes
  `base_id` a number for story missions. Data then ignores an id already listed for the same `base_type`, refuses a mission
  when more than 50 of its base mission are listed, and refuses a record marked `psn` while UNX is online. Only a record
  with `lifetime` ages out; a server record has none and stays until `onlineMissionDeleted`.
- **Player ids are strings** (INV-F8C293). Data's add path, the squad list and Invade Mission look the host up with
  `player_info_get(known_players, host_id.id)`, and that native accepts only a string key: a number is a native error that
  silently ends the handler before the mission is listed (no log line of the game's own). The Worker therefore sends
  `host_player_id` and each member's `player_id` as decimal strings, and `getOtherPlayerData` (whose answer the game stores
  with `player_info_add` under each `id`) takes ids as strings or numbers and answers string ids.
- **Joining** uses the record's `metadata` (the host's room description) for the game's own room join; the
  `joinOnlineMission {id, is_invader}` it also sends is only acknowledged.
- **The Worker** (`server/lobby/src/online_missions.js`) keeps one record per room, created by the room's owner, never for
  a private squad, and replaced when the owner creates again. Identity, host, members (`is_invader` for the invader),
  seats and Friends Only are read from the room each time. The host is `host_id` only: `members` are the other players
  (INV-C7A946), because the squad screens seat the host from `host_id` and offer Join only while `members` has fewer than
  three entries (1.06 0x551774, 1.00 0x6d477c, KR 0x6e6aff), and Invade Mission counts the invader among `members`. A
  host listed among them showed twice, counted 2/4 alone and closed a squad of three to a fourth player. Invasion Allowed
  is the room description's bit: the host's Network_Manager admits an invader by `help_call.invasion_allowed` (1.06 and
  KR) and rewrites the description from it after every option change, while `createOnlineMission` sent one copy of
  `help_call` and `updateOnlineMission` sends only `id`, `current_level`, `level_phase` and `random_seed`. The copy is
  used only while the room has no description. The lobby's invader admission and `rooms.list` read the same bit. The stored part is only what the host's game
  sent, without the fields the server owns (`id`, `host_player_id`, `host_user_id`, `members`, `psn`, `lifetime`). A
  viewer is sent the public, not full, compatible rooms of its own game mode and requested world level (a Friends Only
  room only to friends), never its own, at most 50. The mission ends when the host leaves it, the room closes or the
  room's owner changes (a host who drops keeps it through the lobby's reconnect grace). Events are differences per
  viewer, sent after the answer to the request that caused them. A view belongs to one game connection, as on the
  original server: when the game ends a connection that was viewing, the port tells the Worker, and the next
  `startViewingOnlineMissions` gets the whole list again (log: `UNX: connection N ended while viewing online missions`).
  A successful UNX login also starts the next view from the whole list: the game's login reply handler sends Data
  `remove_all_online_missions` (1.06 0x6276, 1.00 0x5279, KR 0x5280), so the differences kept for the earlier view would
  leave the new list empty.
- **Evidence.** The event helper, Data's add path and their refusals were run in Unicorn on the real bytecode of all three
  builds with Worker-shaped records (development only). INV-F8C293 also ran the game's own story-mission builder (22
  missions; 1201 is `Barrow_M01`, `TITLE_21`) and Data's lookup, insertion and the `new_mission` send with the production
  record, and the real x86 `player_info_get` on a number and a string key. Simulated there: string constants, natives
  other than that one, new tables, the integer remainder and list growth; not run there: the map's drawing.
- **Log lines for one squad.** The host logs `createOnlineMission data from the game` (field names, wire types and short values);
  the viewer logs `onlineMission... sent over connection N (bytes, ms after the Worker's event): {fields}` and then
  `... read by the game's recv` when the game's own recv took the last byte of that frame (or `was never read` when the
  connection closed first). `Invasion: the game lists online mission` and `the game refused an online mission` come from the
  game's own add path; a record dropped silently by the event helper (another `host_platform` or `test_mode`, no `base_type`
  or `base_id`) leaves none of them.
- Seen live on CUSA00062 1.06 (manual test, 2026-12-07, Windows, two instances on one PC): the map listed the other
  instance's squad and Invade Mission entered it. The Worker needs its schema 18.

## Character integrity

A character is **verified** (marked clean by the PC that watched it being made, no cheat since), **unknown** (every save from
before the integrity record: nobody can vouch for it) or **modified** (a cheat or an editor touched it). The login carries the
flags (`unx_characters.integrity`: 1 cheat, 2 editor, 4 unknown). Modified marks are only ever added, except those of version
0.3.0, which are recovered once (`unx_recoveries`, [below](#recovery-of-the-marks-of-version-030)); unknown is a lack of
knowledge, so a later login that reports the character clean lifts it, and a verified character is never made unknown again by a
PC that did not see it created (`mergeIntegrity` in `unx.js`).

- The original screens cannot show who is verified, so they show only verified results. A modified character's results are
  never stored for the rankings (its missions are counted in `stats_excluded`); an unknown character's missions and scores
  are stored apart (`unx_runs`, `unx_scores`) and counted as unverified on the dashboard, but they are not in any league,
  country total or board. An unknown character becomes verified only when a PC that watched it being created reports it clean;
  its stored missions then count and, for the running round, the league membership is created at that login (`adopt`). The Worker policy `includeUnverified` (default false) lets a deployment show unknown characters in
  the rankings; modified ones are excluded whatever it says.
- Every figure is computed from the stored runs and scores joined with the character's integrity **as it is now**, so a
  character marked modified after the fact disappears from the league standings (past rounds too), the country totals and
  every board at once. Nothing is deleted and no promotion already granted is taken back. After a recovery only what is newer
  than it counts.
- A player who keeps `unx_statistics` off takes no part: their missions and scores are not stored for the rankings, and
  anything stored before is hidden. Offline play, local trophies and ordinary multiplayer are not touched.
- Limits of client-side tracking: the marks come from the player's own PC. A save edited outside the game, a modified
  executable or a forged login defeats them, and the Worker cannot tell a lying client from an honest one; it only checks
  ranges, identities and ownership.

## Country selection

The launcher's Online page (Settings tab) has a Country selector (the 60 countries of the original map, `src/net/countries.cpp`;
"Not shared" by default) and a Share statistics switch, stored as `unx_country` and `unx_statistics`. The country is only
what the player picked, never taken from the connection, and it is read as two lowercase letters whatever case the ini
holds. Each mission keeps the country it was played under, so changing the country does not move earlier missions.

How the game learns its own country (CONFIRMED in the executable and the scripts; it needs no mission, ranking entry or
verified character):

- `online_user_get_country` returns a 16-bit value the engine builds from the **`region` of the player's own NpWebApi
  profile** (`GET /v1/users/<me>/profile`, a top-level `region` string): its first two characters, `x` `x` when it is
  missing or shorter than two, **without any case change**.
- The scripts turn the value back into a two-character string and use it as is: the Country screen's YOUR COUNTRY row finds the
  country's entry by comparing that string with the report's `country`, looks the flag up by the same string in the game's flag
  list and the name as `_<code>` in `strings_menu_country`, all lowercase codes. A country that is empty or not on the map
  shows as `??(xx)`, no flag, an unknown rank (`?`) and 0 XP, which is the original look for a country without an entry.
- The port answers the profile request with the account's country from the Worker (`src/runtime_webapi.cpp`): a `profile.get`
  to the lobby on the request's own thread (3 s at most, never the render or game thread). The request comes after the
  lobby sign-in, so the answer is the signed-in account's own. When the Worker does not answer, the last answer for this
  account is used, else the launcher's copy. Before this was done the answer was an empty `region`, so the game always showed
  `xx`.
- The log says where the country came from and what the game gets (`UNX: country ... returned to the game as its profile
  region`, `UNX: no country chosen`), and names a country that is not on the map.

### The account profile (Worker)

The Worker's `unx_players.country` is the player's country; the launcher and the game only read and propose it.

- `profile.get` and `profile.set {country}` are lobby operations of a signed-in account; the `hello` answer carries
  `profile: {country, chosen}` too. `country` is two lowercase letters or `''`; anything else is `bad_request`.
- **Only an explicit choice changes or clears it** (`profile.set`, `chosen` becomes true). A UNX login never clears or changes
  a country; it only fills the country of an account whose profile has never been chosen, which carries the launcher's earlier
  choice over (a login with an empty country used to overwrite the stored one).
- The launcher saves a change made on the Online page with `profile.set`, shows the country the Worker confirmed, and on every
  sign-in takes the Worker's country into its own copy (`unx_country`). An account without a stored country takes the
  launcher's copy once; one the player cleared stays cleared. Reinstalling with the same online account brings the country
  back; the country is never taken from the IP address or the system language.
- Missions keep the country of the profile when they were played (`unx_runs.country`), so a change moves nothing.
- The game's reading of a mission is logged with its reason (`UNX: submitMissionEndStats -> ok (..); counted: league round N,
  country br`, `not counted: the character is marked as modified`, `saved but not counted: the character is not verified...`,
  `not counted: statistics are not shared`, `already counted (a resend)`), its XP, kills, attempt and `reason`. A line
  `UNX missions so far: ...` follows whenever a mission is counted, first refused or given up: missions finished, counted, lost
  and open, submissions, XP counted and not counted, and how often each reason came. A bug report keeps the newest one, also
  when its log is cut.
- The localized names exist in all three builds for the 60 codes (`tests/unx_static_tests.py`).

## Score boards (NpScore)

- The Leaderboard screen has 14 boards: `0..5` normal and `6..11` hardcore (solo with each of the three armors, then two,
  three and four players), `12` and `13` Invasion. A run is recorded with the score and a compressed game-info blob
  (country, armor, level, paragon level, version) that the screen expands to show each row. `all` and `friends` are the two
  filters. The screen asks for the board's `entry_count` and `own_index`, then each row's rank, display rank, date, name,
  game info and score.
- **Request object (0x1c8 bytes per request, identical code in 1.06, 1.00 and KR):** type at +0x10 (0 record, 1 by player
  id, 2 range, 3 friends, 4 game data), state at +0x14, request id at +0x18, start serial rank at +0x44, score at +0x50,
  `tmpRank` at +0x58, rank array at +0xa8 (128 bytes per entry), player-rank array at +0x90 (136 bytes), game-info array at
  +0xc0 (200 bytes), game info to record at +0xe8, total at +0xe0, friends hits at +0x1b0, last sort date at +0x1b8.
- **Rank entry (128 bytes), as the game reads it:** online id `char[16]` at +0x00; serial rank `s32` at +0x5c; rank `s32` at
  +0x60; score `s64` at +0x70; record date `u64` tick (microseconds since 0001-01-01) at +0x78. Nothing else is read, so
  nothing else is written. A player-rank entry is a `s32` hasData, padding, then a rank entry at +8. Game info is a `u64`
  size and up to 189 data bytes. Range uses `start + index` as the shown rank, friends and by-player use the serial rank.
- **Call contract:** the wrappers call `RecordScore(req, board, score, comment=0, gameInfo, &tmpRank, 0, 0)`, `GetRankingByRange(req,
  board, startSerial, ranks, size, 0, 0, infos, size, count, &lastSort, &total, 0)` (at most 100 entries), the friends call
  with an option `{u64 0x18, &startSerial, &hits}`, `GetRankingByNpId` with 36-byte ids and `GetBoardInfo(req, board, info,
  0)`.
- **Completion contract** (the manager's update loop): `sceNpScorePollAsync(req, &result)` returns 0 when the request has
  finished, with `result` its outcome; a positive value while it runs; a negative value is a failure. A negative `result` is
  a failure except `0x80550812` (no such record: the original answer for an empty board, which this port returns for an empty
  page) and, for a record, `0x80550815` (not a better score). A finished range or friends request returns its entry count.
  Aborting or deleting a request waits for its Worker call and discards it.
- The Worker keeps each player's best score per board (an assumption: the original board settings are not in the client;
  `GetBoardInfo` answers rank limit 1000, keep best, highest first), ties share a rank, the friends filter is the lobby's
  friends plus the player, and entries of players who keep statistics private or whose character is not verified are not
  listed. The calls are made with the player's lobby account; nothing goes to Sony.
- Not verified on 1.00 and KR: the request manager's poll loop and the result callback (the entry converter and the call
  setup are byte-identical in all three builds, checked). The two game-data calls are not served.
- Invasion: the mission screen's `INVASION: Allowed` is the original PvP setting. The invader's join is the game's own
  (docs/ONLINE.md, Invasion); the lobby judges it and the two Invasion leaderboards are served. In the 2026-12-07 manual
  test (CUSA00062 1.06, Windows, two instances on one PC) an invasion was played and boards 12 and 13 each stored a
  score. Other builds, Linux and two PCs have not been played.

## How the port serves it

1. **Gate.** With Online play on, the lobby's `hello` offers `capabilities.unx`. Only then does `sceNpAuthPollAsync`
   finish the game's authorization request (with a local marker, never a PSN credential); until then it stays pending, so
   Online play off, an old lobby or no lobby never starts a login and no request is made. `unx_enabled = 0` in
   `alienation.ini` (or `ALN_UNX=0`) turns the service off while multiplayer keeps working.
2. **Virtual endpoint** (`src/runtime_unx.cpp`, only with Online play on). The original host names resolve to the
   in-process address `127.65.76.79`; any other name, address or port is refused. The game's own Transmitter and
   Receiver threads then talk to `unx::Session` over `sceNetSend`/`sceNetRecv`. Sends return at once; requests are
   handled on a worker thread; a blocked read wakes on abort, shutdown or close. A Worker that cannot be reached ends the
   connection, which the game's own login retry handles; the service comes back by itself when the lobby does.
3. **Router** (`src/unx/unx_router.cpp`). `getServerIP` and the friend and block uploads are answered here, supported
   requests (at most 16 KiB) go to the Worker as the lobby op `unx.request` {req, data, client, build}, every other
   request the game knows is refused. A subscription to country reports makes the connection's worker thread push an event
   now and every minute. The auth code,
   issuer, session and account id are removed before forwarding.
4. **Worker** (`server/lobby/src/unx.js` and `rankings.js`, tables `unx_players`, `unx_characters` (migration 7), the
   ranking tables of migration 8 (`unx_league_groups`, `unx_league_members`, `unx_scores`, `unx_country_snapshots`,
   `unx_country_players`, `unx_counters`) and `unx_runs` of migration 9; nothing is altered or dropped.
   Schema 20 adds an index of the league members by account, so that finding a player's past leagues does not read those
   of everyone. `unx_country_totals`,
   `unx_submissions` and the score column of `unx_league_members` are superseded and no longer
   used). One player per lobby
   account, one row per `(account, character id)`. Requests are limited per account and per address; a limited request
   answers `bad_req` with `limited` and never closes the lobby socket that carries rooms and invitations.
5. **Status box.** Unchanged: it shows Alienation PC's own online state (docs/ONLINE.md).

## Privacy and country

- A player's name, country, armor and levels are visible to others only with `unx_statistics = 1` (the default).
- The country is exactly `unx_country` in `alienation.ini` (two letters) or `ALN_UNX_COUNTRY`; empty means none, shown as
  `xx`. It is never taken from the game, the system or the IP address. The Worker keeps no address and no account id in
  anything another player can read.

## Character integrity

Competitive services need to know that a character was not touched by cheats. The host keeps per-character marks in
`<profile>/unx_integrity.json` (`src/unx/unx_integrity.cpp`, `src/runtime_integrity.cpp`):

- A character is identified by the id string the game stores in its save slot (`<number>-<ISO time>-<online name>`),
  never by the save as a whole, so one modified character does not invalidate the others.
- After every save commit the host reads the save (CRC checked; anything it does not fully understand is refused) and
  fingerprints each character slot. A cheat that took effect (a cheat hook that changed the game) marks the characters whose
  slot changed in that save, and characters created in that session. Passing a cheat hook with the cheats off changes
  nothing and marks nothing, and neither does mouse aiming, which only reads where the player stands. An unreadable save in a cheating session marks every
  character this PC vouched for.
- A character first seen being created while the PC watched, with no cheat, is **clean**. Every other character, such as
  all saves from before this feature, is **unknown**: history is not proof. Cheat marks are only ever added, except those of
  version 0.3.0 (below).
- "Watched" means the save was read at the mount of this process: its characters are the baseline, a save that does not exist
  yet is an empty baseline, and a read that fails keeps the earlier baseline. The save format has two array tags (0x10 and
  0x11); a save with a tag the parser does not know is not read at all, no character in it can be verified, and the log says
  so once (`Integrity: the save cannot be read (...)`).
- The log names a character by eight hex digits (`short_id`, an FNV-1a of the id, also computed by the Worker): `baseline of
  this save`, `character X verified`, `character X marked modified`, `character X stays unknown`, `character X is sent to the
  Worker as ...`, and the Worker's answer to the login (`UNX: login -> ok; character X is verified, so its missions count`).
- Beside a mark the record keeps what caused it, once per character: `"marks": {"<id>": {"by": 2, "version", "cause", "was"}}`.
  `cause` is the setting of the cheat (`cheat_no_clip`), `menu_action` or `unreadable_save`; `was` is `verified`, `unknown` or
  `modified` (an older mark without a cause); `by` counts up when what makes a mark changes. The first cause stays, a damaged
  one is ignored. The flags alone say that a character is modified; a cause only says that the mark is not one of version 0.3.0.
  The file stays version 1, so version 0.3.0 reads the flags of it and drops the causes when it writes it again; they are kept in
  `unx_integrity_history.json` too and put back. The log has the cause too (`a cheat took effect (cheat_no_clip)`,
  `sent to the Worker as modified (cheat_no_clip, version ...)`). The cause stays on this PC; the login says only that there is one (`mark`).
- Several games of one profile take turns at both files (`unx_integrity.json.aln-lock`): each reads what the others wrote before it writes, so
  no mark, cause or recovery is lost. A game that waits for more than a second, or whose folder takes no lock, writes a new mark to a file of its
  own, `unx_integrity_pending-<16 digits>.json`; every game reads those, and the next one with a turn takes them into the record and removes them. Other
  changes wait for the next save, login or the end of the game. Each write reaches the disk before it takes the place of the last one. A history that cannot be read is copied to
  `unx_integrity_history.json.not-readable.aln-kept` before a new one is written; one of a newer version is left alone.
- The login carries the flags (`clean`, `cheat`, `unknown`); the Worker merges them (see above) and `competitive(flags)` is true only
  for a character with no mark at all. Cheats are still locked off while Online play is on, and nothing here bans or
  blocks offline play.
- This is bookkeeping for future ranked services, not anti-cheat: a player who edits files outside the game defeats it.
  The server can also not tell a lying client from an honest one; ranked services must keep validating their input
  (ids, ranges, replays and clocks are checked in the Worker, never trusted from the client).

### Recovery of the marks of version 0.3.0

Version 0.3.0, the first with marks, noted a cheat whenever the game passed a cheat hook with Online play off, also with every
cheat off. The next save marked each character it changed, and the character was out of the rankings for good. With Online play
on, or without a save, nothing was marked.

Nothing tells such a mark from a deserved one: the record, the save and the login are byte for byte the same
(`tests/integrity_released_tests.cpp`), and that Worker kept no cause, time or client version. So the marks without a cause are
recovered **once per character**, whoever deserved one included. A mark with a cause, which every newer version writes, is never
recovered.

How it goes (`server/lobby/src/recovery.js`):

1. An updated client says so in its login (`integrity_rule` 2) and names the mark: `legacy` (no cause), `cheat` (a cause) or
   `late` (made by version 0.3.0 after this computer knew of the recovery).
2. The Worker decides, in the login's own transaction, and keeps the decision in `unx_recoveries`, one row per account and
   character. The player cannot ask for it, and the client only states what its mark is.
3. The answer has `recovery: {state, verified}`. Only `recovered` makes the client lift its mark, and only while that is still
   `legacy`. An answer that is lost is given again at the next login, and every later login of an updated client gets it too, so
   that each computer writes down that it knows.

| Flags before | After the recovery |
|---|---|
| 0 verified | unchanged |
| 1 cheat | verified when that can be shown (below), else unknown |
| 2 editor, 6 editor and unknown | unchanged |
| 3 cheat and editor | editor: still modified |
| 4 unknown | unchanged |
| 5 cheat and unknown | unknown |
| 7 all three | editor and unknown: still modified |
| any flag this version does not know | that flag stays: still modified |

- **Verified** needs a proof the Worker already has from before the login that asks: the character is stored without a mark and
  without the unknown flag, or missions or scores of it were counted while it had neither. What a computer says of itself, and
  the date in the id, prove nothing. Without a proof the character goes back to unknown, which stays: no later report makes a
  recovered character verified. That is every character from before version 0.3.0, every one the Worker first hears of with its
  mark, and one that was marked before it had a counted mission.
- **Which characters.** Those the Worker already knew when this rule first ran on it (`recovery_opened`, written once by the
  migration), and those whose id is dated up to that day. Later ones are refused, whatever file or version they come with. There
  is no deadline: a character may come back years later.
- **Once.** After the decision an old mark of the same character changes nothing. A cheat that took effect marks it again, and
  that mark stays, in whatever order the computers sign in. If a cheat with a cause is reported first, the character is never
  recovered.
- **Several computers.** Each computer with the old mark is told of the one decision at its first login with an updated client,
  however late, and lifts its own mark. Nothing is granted again: the date, the flags and the hidden missions stay. A new
  installation, a lost or damaged record, and a copy from before the recovery of `unx_integrity.json` or of the whole profile
  folder take the same way.
- **A computer that runs version 0.3.0 again** after it knew of the recovery gets a new mark at the first mission it plays and
  saves with Online play off. With a cheat and without one that version writes and sends the same bytes
  (`tests/integrity_released_tests.cpp`), so the mark stays (`late`): the character keeps its place, but missions played from that
  computer are not counted (`mark_unsettled`), also after it is updated again. The character's other computers are not affected.
- **A client of version 0.3.0** never says when a mission began, and what it sends for a mission from before the recovery is byte
  for byte what it sends for one from after it. So missions and scores of a recovered character count only from an updated
  client; version 0.3.0 is answered `start_unknown`. Offline play, co-op, invasions and every other character are as before.
- **Nothing comes back.** Missions finished while the character was marked were never stored. What was stored before and hidden
  by the mark stays hidden (`runs_after`, `scores_from`), in the league, the country totals and the score boards. No XP, league
  place or promotion is given. A character whose mark never reached the Worker was never hidden, so its missions stay as they are.
- **A mission that began before the recovery** and arrives after it is answered `before_recovery`; one that began after it counts at
  once, however long it takes and whatever happens to the connection, the login or the Worker meanwhile. The game's own main
  script says when a mission begins and ends: it enters `Game_Init` for a mission and again for each of its levels, and leaves a
  mission only through `Shutdown_Game`, whether it was finished, abandoned, lost or disconnected. Two traps on these states
  (`kMissionSites`, `src/script_hook.cpp`), the same in the three builds, set the clock of `src/unx/mission_clock.h`. Pauses, the
  inventory, the map, cutscenes, deaths and an unfocused window change neither state, and no timeout is involved.
- The answer to a login has the Worker's `time`. The client sends each mission and score with `began` by that clock, a resend
  with the same one, or with its `age` while no login was answered yet. A slow answer can only make a mission look older, by
  the time the answer took.
- **Characters played offline** are recovered at their first login with Online play on. Until then nothing changes.
- **On the computer** `unx_integrity.json` gets one more entry among its characters, `recovered <id>`, which version 0.3.0 keeps
  when it writes the record: a mark beside it is newer than the recovery, a record without it is a copy from before.
  `unx_integrity_history.json` keeps the causes, which that version drops. A cause is written there first and counts whatever becomes
  of the record: lost, damaged, older or of a later version. An older copy therefore neither lifts a cheat's mark nor makes an
  old mark new. Saves, levels and equipment are never touched.
- The log says `was recovered from its mark of version 0.3.0, once, and is verified` (or `unknown`), `keeps a mark of version
  0.3.0 made after its recovery` or `keeps its mark`. The ranking statistics of the
  admin API count `character_recovered` and `character_unsettled`; the page has no card for them.
- **Limits.** The record is a file on the player's computer: someone who edits it, or uses a modified client, defeats this as
  they defeat the marks themselves. A character that really used a cheat in version 0.3.0 is recovered too. Deleting both files
  loses a cheat that was never sent to the Worker. A cheat used in version 0.3.0 on a computer that never knew of the recovery,
  or whose record was deleted since, looks like an old mark there and goes the same way.

## DLC and trophies (investigation)

- No UNX request depends on paid DLC, and nothing here unlocks or checks DLC; the ownership model (docs/DLC.md) is
  untouched. Players with different DLC meet online as before. The scripts say league promotions grant bullet colours
  and weekly missions grant suit paints, items that are also sold as add-ons; those rewards are not served.
- UNX-related trophies of the 1.06 set: 028 (20 assignments with one character), 031 (100 challenge events), 036 and 037
  (weekly missions and modifiers). The Level Up and XP cheats can reach 008, 009-011, 026 and 032. The trophy
  notification system is a separate phase; its integration point is `TrophyService::UnlockTrophy`
  (`src/trophies/trophy_service.cpp`), which has only a notice queue today.

## Settings

| Key (`alienation.ini`) | Variable | Default | Meaning |
|---|---|---|---|
| `unx_enabled` | `ALN_UNX` | 1 | the original UNX services, effective with Online play on |
| `unx_statistics` | - | 1 | other players may see this player's name, country, armor and levels |
| `unx_country` | `ALN_UNX_COUNTRY` | empty | two letters the player chose |

## Testing

```
cd server\lobby; node --test "test/*.test.js"          # Worker, including test/unx.test.js
tools\test.ps1 -Build -Filter aln-unx-tests            # protocol, router, endpoint, saves, integrity
tools\test.ps1 -Build -Filter aln-rankings-tests       # launcher Rankings page model and request cache
tools\test.ps1 -Build -Filter unx_static               # key, ping frame, hashes against the three prepared builds
tools\test.ps1 -Build -Filter aln-online-hle-tests     # the game's calls against a real lobby, UNX connection included
tools\test.ps1 -Filter BugReports04                    # league XP from the game's scripts to the Worker and back, Windows and Linux
tools\test.ps1 -Filter BugReports07                    # league XP above 2,147,483,647 from the Worker to the League row's text, Windows and Linux
tools\test.ps1 -Filter LeagueBuildParity               # the leagues of the three builds: screens, one group for all, promotions, Windows and Linux
tools\test.ps1 -Filter BugReports05                    # missions on LEGEND that end without a result, the ones after them, and the lost device
tools\test.ps1 -Filter CharacterIntegrityRecovery      # characters version 0.3.0 marked as modified, Windows and Linux
tools\test.ps1 -Filter CharacterIntegrityAmnesty       # their one recovery, from the record on the PC to the Worker
tools\test.ps1 -Filter WorkerFinal                     # the whole Worker and what talks to it, before a deploy, Windows and Linux
```

## Rankings page

The launcher's Rankings page (`launcher/rankings_page.cpp`, model and request cache in `launcher/rankings_model.cpp`) shows
the in-game ranking screens from the same Worker data. It adds no service, table or calculation: every ranking read is the
game's own `unx.request` over the launcher's existing lobby link (`countryStatsReport`, `getCurrentLeagueGroupData`,
`score.range`, `score.board`), so the same filters give the same rows. Nothing it sends can change a score, a league or
a character's integrity; `score.record`, `submitMissionEndStats`, `login` and `joinLeague` are never sent by the launcher.

- **Layout**: the page follows the Sons of Sparta Leaderboards page (summary cards, pill tabs with Updated and Refresh on their
  row, compact filter combos in one row, medal and star rows, Show Me, a pager) in Alienation's own theme. The cards use answers the
  page already reads (`countryStatsReport`, `getCurrentLeagueGroupData`, `rankings.me`): there is no online-player count or total
  of ranked players in those answers, so no such card exists. On the Leagues tab the standings take 70 % and the ladder 30 % from a
  content width of 600 logical pixels, and the ladder moves above the standings below it. `aln-launcher-ui-tests` draws the real page
  headless at 900x560 and 1280x720 and at 100 %, 150 % and 225 % from canned answers and checks the geometry; the visual result is
  judged by hand.
- **Original strings** (from the 1.06 Leaderboard screen script; `menu__leaderboard__table0_name` to `table5_name`): the six
  squad types are "1 Bio-specialist", "1 Tank", "1 Saboteur", "2 Players", "3 Players", "4 Players"; the two Invasion
  tables (`..._invasion`) are "Invasion" and "Defense". The game mode is Normal or Hardcore; the filters are SQUAD TYPE (TYPE
  for Invasion), GAME MODE and FRIENDS ONLY, and the player's own row is YOUR CURRENT RANKING. The score column heading is
  "ROUNDS CLEARED" and the Ark Ship board title "MOTHERSHIP ROUNDS CLEARED"; the launcher's column heading is "Score", as in the
  original screen. A board is `squad type + 6` in Hardcore; the
  order of the three armors inside it is checked in the scripts of all three builds: the score submit code adds 6 when the mission is
  not `normal` to the squad index (one player: `health_regen` 0, `shield_armor` 1, any other armor 2; two players 3; three 4;
  four 5), the Leaderboard screen shows table name `TABLE%d_NAME` for the board modulo 6 and switches mode by 6, and cycles the
  Invasion boards over 12 and 13 (`wrap_range_closed`, names Invasion and Defense). All three builds submit Invasion scores
  (`[INVASION/DEFENSE] Score ... submit to board`): a defender killing the invader adds 1 to the save's cumulative
  `INVADERS_KILLED` and submits it to board 13 (Defense); the invader killing a defender adds the kill's points to
  `DEFENDERS_KILLED` and submits it to board 12 (Invasion). The scores are cumulative, so a repeated submit of the same
  total changes nothing under keep-best.
- **Leagues**: the nine tiers are `tier_index` 0 to 8 (a promotion adds 1, a new player starts at 0). The league texts are
  localization strings looked up by key, not script literals: the Stated block only holds the defaults "TIER0" to "TIER8", and
  the English localization block of each build (a RAWD block of `stream.dat`: CUSA00062 1.06 at 0x3cac1840, CUSA04430 1.00 at
  0x3c09dfc0) holds the real ones, sorted by key. The 18 keys sorting between `menu__league__submit_failed` and
  `menu__league__tier_title_finished_suffix` are `tier0`, `tier0_title` to `tier8`, `tier8_title`, and the 18 entries between
  "Failed to submit mission results to the game server." and "FINAL RESULTS" alternate name and "NAME LEAGUE":
  1.06 Bronze, Silver, Gold, Platinum, Diamond, Warrior, Expert, Master, Elite; the Asian build Recruit, Trainee, Grunt, Fighter,
  Soldier, Warrior, Expert, Master, Elite; CUSA00062 1.00 has only TIER0 to TIER8, in every language, and gets the names of 1.06 from the port (`launcher/league_names.c`). "STAYING IN %s" takes the `_title` text
  ("STAYING IN BRONZE LEAGUE"). The key hash is not recomputed: the mapping rests on the key order of the table, checked by
  `tests/ranking_resource_tests.py`. Rewards are computed by the game; in the two older builds the port adds the XP multiplier. The launcher shows none. The league emblem
  (`LEAGUE_RANK_ICON_%d` is formatted and passed to a generated HUD mesh) was not traced to a texture, so none is shown.
- **Flags**: the 61 countries of the game's map have a flag from the MIT-licensed flag-icons set (`assets/launcher/flags`, notice in
  `packaging/licenses/THIRD-PARTY-LICENSES.txt`), embedded in the launcher and drawn at the needed size; the game's own flag
  artwork is not used or shipped. Ten files had `<use>` elements the launcher's SVG rasterizer does not draw; `tools/flatten-flag-svgs.py`
  resolves them (artwork unchanged), and `aln-launcher-ui-tests` samples the decoded pixels of the Chinese, Indian, Argentine, New
  Zealand, Portuguese and Japanese flags. A code with no flag shows its two-letter code. League emblems are not shown.
- **Own standing**: the lobby operation `rankings.me` (read-only, one account's own state) answers `{known, participating,
  counted, integrity, country, player_id}` from the same rows the rankings use. `integrity` is verified, unknown, modified
  or none; the character is never named. A Worker without it answers `bad_request` and the page says the service does not
  offer it yet; the other tabs are unaffected. No schema change.
- **Participation**: the existing Online page switch "Share statistics" (`unx_statistics`, the game's login `statistics` flag)
  already means other players may see the player's name, country, armor and level, and the Worker already kept such a player
  out of every ranking before the page existed; no meaning was added. Off hides the player's rows from every board and league
  table (stored rows are kept and return when it is on). The game sends it at login; a launcher that is online also sends a
  change at once with `profile.set {statistics}`, which updates only an account the game has already registered, never
  creates one, and is never sent at start-up, only when the switch changes. An older Worker answers `bad_request` and the
  game's next login applies it.
- **Requests**: one at a time, only for the visible tab, answers kept by request key for 60 s, a timeout of 15 s, one automatic
  retry, the Worker's own pause honoured. A late answer fills only its own key, so it can never show on another tab or
  filter. Opening the page or pressing Refresh reads again; nothing polls.
- **Countdown**: the Worker's clock from the lobby greeting plus the launcher's monotonic clock; the league is read again
  when the round ends (at most every 15 s).

## Manual validation

1. Deploy the Worker (below), set **Online play** On, start the game. The log shows `UNX: connection 1 ...` (load balancer),
   `connection 2` (game server), `UNX: login -> ok`, and then the connection stays: no `connection 3` appears within a
   minute.
2. Use a **verified** character: create a new one in this session (an older save is unknown and is kept apart, see
   Character integrity). Set the Country in the launcher's Online page first.
3. Open RANKINGS > COUNTRY, ARK SHIP, INVASION and LEAGUES. Empty boards finish loading and show their empty state;
   LEAGUES shows NO ACTIVE LEAGUE. The log shows `NpScore: score.range board N -> ok` lines for the boards. On the
   COUNTRY map, the cursor over a country shows that country's name and flag.
4. Finish one normal mission with at least one alien killed. `UNX: submitMissionEndStats -> ok` appears and LEAGUES shows you
   alone with your XP; COUNTRY shows your country. A mission that failed to submit is resent with the same identity and
   counts once. Finish an Ark Ship run: `NpScore: score.record board N -> ok`, and the board lists your score; Friends Only
   lists you too.
5. Turn Online play off: no `UNX:` or `NpScore:` line appears. Set `unx_enabled = 0`: multiplayer works, no `UNX:` line.

## Deploying

The schema migrations run by themselves on the first request after a deploy (`meta.schema` 6 to 20: new tables, added columns with
defaults, and the invasion encounter table rebuilt in place by steps 16 and 17; existing rows are kept). `ALN_RANKING_POLICY` (optional) overrides the league and ranking rules. Deploy the Worker before releasing a client that offers the service; an old Worker simply does not offer it.

Deploy this Worker before the client that recovers characters. An updated client on an older Worker keeps its marks and is
recovered at the first login after the deploy. A client of version 0.3.0 works as before and recovers nobody until it is updated.
Release that client soon after: characters that version 0.3.0 makes and marks after this first deploy are not recovered.

The Worker of 0.3.0 can be deployed again over this one: it ignores what schema 20 adds (the table `unx_recoveries` and the
index `unx_league_members_account`) and the two read each other's rows (`test/worker_rollback.test.js` runs them in turns on one database). `unx_characters.integrity` keeps the old
mark, so the older Worker counts no recovered character meanwhile, and missions it refuses are not counted later. The decisions
are still there when this Worker comes back, and nobody is recovered twice. Do not empty or remove `unx_recoveries`: without its
row a character could be recovered again. The older Worker also refuses more than 10,000,000 XP, and a mission a
client gave up meanwhile is not sent later. That test reads the Worker of 0.3.0 from the git history, so it needs git and a full clone.

```
.\tools\test.ps1 -Filter WorkerFinal
.\tools\worker.ps1 -DryRun
.\tools\worker.ps1
```
