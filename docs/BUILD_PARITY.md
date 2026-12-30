# What the older builds lack of 1.06, and what the port adds

Alienation PC runs three builds: CUSA00062 1.00 (Europe, the release version), CUSA04430 1.00 (Asia/Korea, released later
with the content of update 1.01) and CUSA00062 1.06 (Europe, the last update). 1.06 is the reference here. This page says
what each build has of its own, what the port completes in the older two, and what it cannot bring over.

1.00 does not become 1.06. The port changes values and small pieces of the build's own scripts in memory, only where the
known bytes are found, and never writes to the installed game. No picture, script or executable of one build is copied into
another; the only texts added or changed are the names of the nine leagues and of difficulties four to six, the second difficulty in the Chinese of 1.00, "Remove Core" and "Create Squad", and the menu pictures of the added difficulty levels are glyphs the build already has. Where something is missing, the way to get it is the official update.

## The official updates

From the notes the game carries in its own texts (1.06, English) and from comparing the three builds. The 1.06 texts hold no
notes for 1.03, 1.05 and 1.06 itself, so nothing is attributed to those versions.

| Update | Change | 1.00 | CUSA04430 | 1.06 |
|---|---|---|---|---|
| 1.01 | A respawn beacon has a shield | no | yes | yes |
| 1.01 | A respawn beacon explodes when a new one is activated | by the port | yes | yes |
| 1.01 | Cores can be taken back out of weapons | by the port | yes | yes |
| 1.01 | Kills, shots and accuracy in STATUS, kills of each enemy in the BESTIARY | by the port | yes | yes |
| 1.01 | Squads made on the BATTLES screen | by the port | yes | yes |
| 1.01 | New colours for World Level 2, Mothership difficulty in World Level 1 | no | yes | yes |
| 1.01 | Enemy balance and other fixes | partly, by the port | yes | yes |
| 1.02 | Leagues | by the port | by the port | yes |
| 1.02 | Local co-op, communication messages, ammo colours, new trophies | no | no | yes |
| 1.02 | Difficulties above the third | by the port | by the port | yes |
| 1.02 | Hero level cap +25 | by the port | by the port | yes |
| 1.04 | Weekly missions, collectible armor sets, armor paint | no | no | yes, weekly missions need server data nobody serves |
| 1.04 | Another difficulty | by the port | by the port | yes |
| 1.04 | An option for the World Level 2 look | no | no | yes |
| 1.04 | Hero level cap +25 | by the port | by the port | yes |

## What the port completes

The five groups are automatic, have no setting and are the same on Windows and Linux. The game log names them at every start
(`Leagues:`, `Official fixes:`, `Difficulty levels:`, `Status page counters:` and `Squads:`). A script that is not exactly the known one is left as it is, and the log says why.
Each group is checked and written by itself, so one that does not fit its build leaves the others in place; see [What depends on what](#what-depends-on-what).

### Leagues

1.00 and CUSA04430 contain the whole League: the request after signing in, the League tab of the rankings, the screen after a
mission, the rows, places, zones and timers. One setting in their scripts, `enable_league`, keeps it closed. With Online Play on
the port opens it, as in 1.06.

1.00 also needed five small corrections in the same screens, all as in the later builds:

- The screen asked for the league only after 30 seconds. It now asks at once, then every minute.
- Leaving the League screen after a mission forgot that a mission had ended, so the map did not point at a new World Level or
  battleship.
- The map accepted that hint only from the mission summary, not from the League screen that follows it.
- After the results of an ended round 1.00 showed the ended league until its next request, up to a minute later. It now asks for the
  new league as soon as the results come.
- It then ignored the new league's answer while the old one was shown. It now takes it.

1.00 names its leagues TIER0 to TIER8, by a number in every language. The port gives them the names Bronze to Elite in all 18 text blocks
of the build, in memory. CUSA04430 keeps its own names, Recruit to Elite. Dutch and Norwegian show the short name ("GOUD") where the
other languages say "gold league", because the longer one does not fit the block.

The division's XP multiplier of 1.06 (0, 1, 2, 3 and 4 for Bronze, Silver, Gold, Platinum, and Diamond or higher) is added in the older builds with 1.06's formula, for the
player's own character and on the HUD. It follows the league the service last sent and stores nothing. The
bullet colours of 1.06 are not given: the older executables and data have none.

Players of the three builds are in the same leagues on the online service, with the same rounds, places, promotions and demotions, and
League XP above 2,147,483,647 is shown whole in each. The service never asks which build a player has, so it needed no change.
Rooms are another matter: a squad still needs the same build on every PC.

Differences that remain:

- The bullet colours of a promotion exist in 1.06 only.
- With Online Play off no build shows a League.

### Official fixes

What the later builds changed and means the same in the older one:

| What | 1.00 | CUSA04430 | 1.06 | With the port, every build |
|---|---|---|---|---|
| Distance at which cores and keys are collected | 1.5 | 2.5 | 2.5 | 2.5 |
| Distance at which weapons are pulled in | 1.5 | 2.5 | 2.5 | 2.5 |
| How far mortar plants lead their target, at most | 0.3 | 0.35 | 0.35 | 0.35 |
| Speed of the phasing Leaper's jump attack | 0.85 | 0.8 | 0.8 | 0.8 |
| Slowdown inside the poison cone | 0.7 | 0.7 | 0.6 | 0.6 |
| Shortest pause between the Sniper's shots | 2 | 2.6 | 2.6 | 2.6 |
| Radius in which a flamethrower turret notices players | 1 | 0.5 | 0.5 | 0.5 |
| Aim assist around the Blob | 0.1 | 0.5 | 0.5 | 0.5 |
| Seconds a teleporting enemy can still be hit before it is gone | 0.2 | 0.5 | 0.5 | 0.5 |
| Trophy for a mission without a shot | also for a mission left at once | after more than 5 seconds | after more than 5 seconds | after more than 5 seconds |
| Weapon perks that work when an enemy is hit | also when a squad mate is hit | not for a squad mate | not for a squad mate | not for a squad mate |
| Pause before and length of the Arch Vile's attack | 2 and 3.4 | 3 and 5.4 | 3 and 5.4 | 3 and 5.4 |
| Range of the Arch Vile's attack | 17 | 20 | 20 | 20 |
| Chance of a weapon's second upgrade, at its first rarity | 0.5 | 0.5 | 0.75 | 0.75 |
| Hive boss when many enemies wait to appear | waits its turn | waits its turn | comes first | comes first |
| Brute's rush while something slows it | full speed | full speed | slowed | slowed |
| A Wraith's target without a place in the world | followed | followed | left out | left out |
| Hive in which no alien is left | no way out | no way out | opens | opens after ten seconds |
| Melee kills in the statistics | counted once | counted twice | counted once | counted once |
| Size at which a shield is hit | that of its aim assist | that of its aim assist | that of its body | that of its body |
| Collision layer of five kinds of scenery | 5 | 2 | 2 | 2 |
| Effect that belongs to no player | can lose its camera | can lose its camera | first camera | first camera |
| Second flick of the stick in a menu | waits | waits | moves at once | moves at once |
| Background behind a fading text | missing, by a misspelt name | missing | shown | shown |
| Unlocked place on the map | after two seconds | at once | at once | at once |
| Distance of the menu focus from its row | 0.01 | 0.02 | 0.02 | 0.02 |
| Highest hero level above the 30th | 249 | 249 | 299 | 299 |
| Damage of explosions above level 35 | keeps growing by 14% a level | keeps growing by 14% a level | stays at that of level 35 | stays at that of level 35 |
| Fewest corners of an area circle, in 41 places | 6 | 300 | 300 | 300 |
| Trophy for 20 aliens with one explosive | counts every alien it hits | counts every alien it hits | counts those it kills | counts those it kills |
| Sound of an empty weapon | at every attempt | at every attempt | at most every 0.2 seconds | at most every 0.2 seconds |
| Prompt to use something | also for a dead player | also for a dead player | living players only | living players only |
| Captains of Havre after a restart | stay | stay | leave | leave |
| Negative bonus of an item | no limit | no limit | no more than its value | no more than its value |
| Combat music | any target with a configuration | any target with a configuration | aliens | aliens |
| Reward room outside a UFO mission | gives no reward | gives no reward | gives its reward | gives its reward |
| Poison cloud | hurts at every step of the game | hurts at every step of the game | hurts every 0.25 seconds | hurts every 0.25 seconds, as much in a second |
| Toxic pool, how far below and above it a player is hurt | 0.3 and 0.3 | 0.3 and 0.3 | 0.6 and 0.3 | 0.6 and 0.3 |
| A lasting toxic pool far from the players | goes on working | goes on working | sleeps from 40 away, its effect shows within 30 | sleeps from 40 away, its effect shows within 30 |
| Recoil of another player's weapon | not seen | not seen | seen | seen |
| Rewards of the second level of the Ark Ship | those of the first | those of the first | its own | its own |
| Flame and smoke of the mortar boss's shells | the effect's own colours | the effect's own colours | red and dark grey | red and dark grey |
| What the executable keeps of a player who left | stays in its list of remote objects | stays | is taken out | is taken out |
| When the Arch Vile can end its attack early | after half of it | after a quarter | after a quarter | after a quarter, or 0.2 seconds after the target is back in range |

The XP a level needs follows the same formula in the three builds, so the higher level cap needed no new curve. The limit of a bonus and the change of the music were found in the scripts; no
item and no target of the older builds that shows the difference is known.

The last but one is a hook in the executable's own function for a player who leaves, at the call it always ends with, and it takes out the same entries
as 1.06's code. All the others are changes of the scripts.

### Cores, statistics and beacons of 1.00

- **Cores**: Square on a slot of the core page takes the core out, free of charge as in CUSA04430. The slots behind it that need it are
  emptied too, and every core goes back to the resources. The line of buttons shows it where it is possible, in the 18 text languages.
  This is not about the colours of a weapon: ammo colours and armor paint are add-on content of 1.02 and 1.04.
- **STATUS** lists the kills (shot and by melee), the shots and the accuracy of the character below its paragon level. 1.00 always
  counted and saved them, so they start with the character's real numbers. The bounties already had their line; the challenges and hitmen
  of the later builds are not counted by 1.00 and are not shown.
- **BESTIARY**: the page of an enemy begins with how many of it were killed. An enemy with no count has no such line, and which enemies
  the list has does not change.
- **Respawn beacon**: an active beacon explodes when another one is activated, with the explosion, damage and delay 1.00 already has for a beacon
  that is shot. The players' bonus for shooting one down is not given for it.

The names, texts and numbers are those 1.00 already has, except the words for taking out a core, which are the port's own.

### Squads on the BATTLES screen of 1.00

With Online Play on, Triangle (Y with Xbox prompts) on BATTLES makes a squad that has no mission yet, as in the later builds. The squad row offers it,
says that the room is being made and then lists the players. The players choose the mission together, and the squad stays when it ends.

- It is the game's own room: 1.00's network part already makes and joins rooms without a mission, so the squad has the same life, lobby
  entry, NP session and protocol as one made with a mission, and the online service needed no change.
- While the room is being made, a second press does nothing and neither a region nor a mission can be chosen. If the room is refused, the connection
  is lost or the squad is left, the offer comes back.
- Who may join follows the game's saved squad options and the launcher's Hosting Preferences, as with every other squad.
- "Create Squad" is the port's own text in the 18 text blocks; while waiting 1.00 shows its own words for a room being made. If a language has no
  room for the words, that language stays as released, the offer is left out in all of them, and the log names it.

They change no save layout. A weapon found with the new chance is an ordinary weapon in every build.

## Saves of 1.00 and 1.06

Both use one save folder, and the game itself keeps a character in one form only. A character saved by 1.06 has slot version 51; 1.00 knows
up to 47 and shows such a slot as empty, so on its own it would write a new character over it. The port prevents that without
anything to do or to set:

- The save file always holds the form 1.06 reads. A second file in the same folder, `aln-characters.dat`, holds what each of the two forms
  of a character was last.
- When 1.00 opens the save, it gets its own last state of each character and free slots for the rest. When it writes, the characters
  of 1.06 go back to where they were.
- A character of 1.00 opens in 1.06 as on a PS4. What is played in 1.00 later goes on in 1.06 only if 1.06 has not played that character
  since; otherwise each build keeps its own progress. XP earned in 1.00 meanwhile is not added to the state of 1.06, and
  nothing is ever counted twice.
- A character is the same one in both: same identity for leagues, rankings and integrity, and never in the list twice.
- Deleting a character counts for the build it is deleted in. A hardcore death counts in both.
- With more than ten characters between the two builds, a build shows its own first; the others stay in the second file and come back when
  a slot is free.

The second file is made only once a character has been played in 1.06. A save that cannot be read is first copied to
`savedata.not-readable-when-opened.aln-kept`, and the characters of the second file come back. If the second file is the
damaged one, the copy is `savedata.characters-not-readable.aln-kept`. A later, different damage gets a copy of its own; the first and the
three latest of each kind stay. If a copy cannot be made, nothing is written. A slot the port does not understand is never used for another character. The first time this version of the port writes a save of an earlier one, it keeps
that save as `savedata.from-earlier-version.aln-kept`. Only one running game uses a profile's save at a time, to read, write or delete it; another one waits, and is refused after a while. In a folder that takes no lock file the save is only read. What a program without the lock, such as version 0.3.0, saves meanwhile is kept as `savedata.other-game-1.aln-kept` to `-4`: the first and the three latest. If the disk is full or the file is
read-only, the game is told that saving failed and the last save stays.

CUSA04430 has a save folder of its own and does not take part. An earlier version of the port, or a game on another program, sees the 1.06 form and works as it did
before; it does not know the second file, so characters should not be moved between builds there.

## Difficulties

1.06 has six difficulty levels, the older builds three. The port adds the other three to 1.00 and CUSA04430:

| | 1.00 | CUSA04430 | 1.06 |
|---|---|---|---|
| Names of the first three as released | Rookie, Professional, Veteran; the Chinese text calls the second "Normal" | Rookie, Professional, Veteran | Rookie, Professional, Veteran |
| Names with the port, in every language | Rookie, Professional, Veteran, Expert, Master, Legend | the same | the game's own |
| Added enemy levels | 0, 2, 4, 8, 14, 20 | the same | 0, 2, 4, 8, 14, 20 |
| Ark Ship | 4, 20 | the same | 4, 20 |

- Expert opens when the Mothership is completed, Master with the mission's Expert and Legend with its Master, as in 1.06. The Ark Ship asks for a hero of level 30 and the Mothership has one floor, as in 1.06. The second
  level of the Ark Ship opens with its first. Each mission counts on its own. A locked level is in the list, says what opens it and
  cannot be chosen.
- The level counts in the mission itself, not only in the menu: the enemies get the added levels, and what depends on their level, such as XP,
  follows by the game's own formulas.
- Which levels a character completed is saved in that character's slot, in the form 1.06 uses, and goes with it from 1.00 to 1.06. A
  character created in the slot of a deleted one starts without them. The level chosen last is focused again until the game is closed, as in 1.06.
- The first three names are the build's own texts. Expert, Master and Legend are written into the texts in memory, each language worded as in
  1.06 (whose German calls both the second and the fourth "Experte"), and so is the second level of the Chinese of 1.00. The names of the
  divisions are not used for them: most languages of CUSA04430 name its divisions differently. The pictures are the build's own glyphs
  in the colours of 1.06, with a lock on a locked level.

If the menu layout or the scripts are not exactly the known ones, the build keeps its three levels and the log says why.

An earlier version of the port reads such a save but does not know the added levels, and a character it saves from 1.00 or CUSA04430
loses their completion in the save. The port therefore keeps the completed levels of each character in `aln-characters.dat` as well, and puts them back
the next time it opens the save. It does so only for the same character, in the same World Level, with no less XP than before, and only in missions
that are still completed; where that is not certain, the save is taken as it is.

1.06 empties the XP collected within the current level of a hero from an older version that has 249 or more levels above the 30th: at the old limit
XP was collected without end. The port's older builds go on to 299, so that XP is now real progress. With the port, 1.06 empties it only where it
is not: when it is as much as the next level costs, or more. At 299 it is kept as it is. The levels, the total XP, the league and the mark of an
altered character are not touched.

Online, 1.00 and CUSA04430 tell the lobby which of the port's changes are really in place: protocol 2 with the corrections and the difficulty
levels, 3 with the corrections alone, 4 with the levels alone, 1 with neither. Only equal numbers meet, because the enemies differ otherwise. 1.06 is not changed and
stays at 1.

## What the port has in every build

Frame rates, resolutions, ultrawide, the renderer's corrections, crash and bug reports, controller prompts, mouse aiming, cheats, Exit Game,
Skip Intro, early UNX Assignments, Invasion, squads, rankings and the integrity of characters work in the three builds, each on its own
checked addresses. [GAME_BUILDS.md](GAME_BUILDS.md#feature-parity) has the table, with how strongly each entry is verified, and
[LINUX.md](LINUX.md) the one of the platforms.

Regional differences that are no defect: CUSA04430 keeps its own save folder, has 18 text languages and confirms with Circle on an Asian
console; 1.00 has 15 languages.

## What stays exclusive

| Feature | Build | Why it is not there |
|---|---|---|
| Local co-op | 1.06 | 11 engine functions take the user as one more argument only there, 25 exist only there, among them signing a second user in, and more than 500 places of the scripts and a HUD of its own go with them |
| European DLC, armor sets, armor paint | 1.06 | content, pictures and entitlement checks came with the update |
| Bullet colours of the leagues | 1.06 | the older executables have no function for them and the data no colours |
| Weekly missions | 1.06 | they need data from PlayStation's servers; not available in 1.06 either |
| Communication messages, ammo colours, laser weapons | 1.06 | menu, texts and assets are missing |
| Shield of a respawn beacon | CUSA04430, 1.06 | see below; the explosion of the old beacon does not need it and is in place |
| Harder Ark Ship layouts | 1.06 | at its second difficulty 1.06 builds the Ark Ship with four rooms, `fire_hazard_room_05` to `08`, whose outline, gameplay and geometry are in no data block of the older builds. They keep the normal layouts |
| Vortex grenade | 1.06 | a weapon of the add-ons. CUSA04430 has an earlier form of it with other values, 1.00 only an unfinished definition no player can get |

**The shield of a beacon.** In the later builds the active beacon opens a dome of 5 metres: who stands in it cannot be hurt or seen and
cannot shoot, a ring of one-way walls keeps aliens out, and a held button switches it off, for a squad with a message to the others. 1.00 lacks

- the dome's scene, `Alien_Tech.respawn_beacon_dome_01`. It has only the dome of an alien shield, which would tell the player something else;
- the object that switches weapons off, made with the world and asked at six places of the player's code;
- two engine functions in the list its scripts can call (`havok_shape_new_triangle`, `rigidbody_set_one_sided`). The executable has both, but the list
  is full and would have to move;
- any use of the two collision layers of the walls, so it is not known what they stop there. A wrong answer locks players in or out.

The room left in the scripts is not what blocks it. A shield without the dome, or one that leaves out the ban on shooting, would be an advantage no build has. It stays out until those points are proved.

Two settings the older scripts also hold stay off on purpose: `enable_global_missions` (its server data does not exist for any build) and
`enable_suit_colors` of CUSA04430 (an unfinished form of the armor paint of 1.04, whose colours carry perks; no released build switched it on).

## What depends on what

| Change | Needs | Without it |
|---|---|---|
| Leagues | Online Play, the known scripts | League stays closed; nothing else changes |
| League names of 1.00 | room in the text block of the language | TIER0 to TIER8 in that language |
| Full league XP in a row | the known row code | the build's own row |
| Official fixes, with the XP multiplier, hero levels, cores, BESTIARY kills, beacon explosion | the known scripts, all places | the build's own values, and another online protocol |
| Difficulty levels | the known scripts and the boxes of the difficulty screen | three levels, and another online protocol |
| STATUS counters of 1.00 | the known scripts and the boxes of the status page | the page as released |
| Squads on BATTLES of 1.00 | Online Play, the known scripts, "Create Squad" in every language | a squad is made with a mission only |
| Hosting Preferences in those squads | the squads, the sites of the preferences | the game's saved options |
| Rarity of gear in the added difficulties | the known function in the executable | gear as rare as on the third level; the online protocol stays |
| Entries of a player who left | the known function in the executable | they stay in the list; the online protocol stays |
| Saves of 1.00 and 1.06, integrity of characters, timing, mouse, cheats, ultrawide | nothing of the above | |

The official fixes are one group on purpose. They change enemies, damage and rewards, and two players may meet only if all of them are equal; the
online protocol can say "all" or "none", not which.

STATUS and the difficulty levels each look for their own boxes in the menu layout; an unknown page keeps only its own change away.

## What was compared

The comparison of CUSA04430 with 1.06 leaves 79 blocks of the scripts that differ. In 45 every difference is explained. Block 52 holds the state machines; 66 of
them differ, and each was read and assigned to the reasons below, most of them to more than one. For the other 33 blocks, among them the weekly modifiers, the add-on weapons and the panels of
the map, the reason is known from what the code is for, not from every single value.

| Reason | Machines | Brought over |
|---|---|---|
| Local co-op: lists of players, controllers and data for each user | menus, HUD, tutorials, collectibles, mission manager, prompts, start of 18 missions and test levels | no, see above |
| Weekly modifiers, all 1 without the weekly data | damage of enemies, turrets, crates and shields | no effect |
| Add-on content: vortex grenade, bullet colours, laser and sphere weapons, armor sets, new trophies | explosions, bullets, ragdolls, gear, texts | no |
| Balance and corrections | explosions, shields, Brute, hive, turrets, menus, fading text, UFO keys | yes, in the tables above |
| The same thing written another way: save every 30 seconds, sound of a hit, warning for low ammunition, list positions below zero | menus, enemies, weapons | not needed |
| Debug output and renamed fields | most | no effect |

This is a reading of the code, not a proof that nothing was overlooked. Later comparisons found the height of the toxic pool, the recoil seen by others
and the rewards of the Ark Ship, now in the table above; see
[what was read last](RELEASE_040_PARITY_AUDIT.md#what-was-read-last).

## Numbers of enemies, hazards and gear

These are not in the scripts but in tables of their own. The port changes the older build's own table in memory, by the curves of 1.06; no file is written.

| What | 1.00 | CUSA04430 | 1.06 | With the port |
|---|---|---|---|---|
| Health of hazards, turrets, spawners and beacons above level 34 | 25% more each level, without an end | the same | grows by a fixed amount a level | as 1.06 |
| XP of enemies above level 30 | another curve | another curve | own curve, whole points | as 1.06 |
| Damage of a toxic pool a second, at most | 160 | 8 | 8 | 8 |
| Damage of the Sniper, first level | 45 | 27 | 27 | 27 |
| Health and damage of Brutes, Xenohumans, Blobs, mortar plants | other values | as 1.06 | | as 1.06 |
| Damage of a whole Arch Vile attack, first level | about 70 in 3.4 seconds | 69 in 5.4 | 69 in 5.4 | 69 in 5.4 |
| Waves of a massive horde from level 15 | 4 | 5 | 5 | 5 |
| Soldiers put in place of others in some missions | a weak one and a Sniper | a flame and a strong one | a flame and a strong one | a flame and a strong one |
| Rooms with a reward in a battleship | 0 | 0 | 1 | 1 |
| Rarity of gear at difficulties 4 to 6 | no such levels | no such levels | better with each | as 1.06 |

The tables go in together with the official fixes: if one is not the known one, neither they nor the fixes are used, and the online protocol says so. The
rarity is given where the game picks it, because its table has no room for three more rows.

| Table | Room in 1.00 | Left | Room in CUSA04430 | Left |
|---|---|---|---|---|
| Aliens | 64,016 | 5,063 | 67,088 | 6,056 |
| Hazards | 17,296 | 1,711 | 19,920 | 2,044 |
| Rooms | 1,360 | 9 | 1,360 | 9 |
| Soldiers put in place of others | 1,360 | 49 | not changed | |

These were worked out with zlib 1.3.2 outside of the port. The 9 bytes do not vary: the original table is checked by its CRC and the port carries its own zlib, also on
Linux. `aln-balance-parity-tests` packs the tables as the port does, prints what is left and fails if one does not fit. If a table did not go in although the
scripts did, the game does not start and says why.

## Room for the changes

The scripts lie in one compressed block of `stream.dat` with a fixed place, and 1.00 had 257 bytes left in it. The scripts hold hundreds of
routines more than once, byte for byte (279 in 1.00, 274 in CUSA04430, 286 in 1.06). Where the block would not fit, the port turns the later copies into a jump to the
first, in memory. A routine is shared only if it is still the same after every other change, no other code enters it in the
middle, and none of the port's hooks lies in it. Every patch together then leaves this much:

| | Block | Free |
|---|---|---|
| 1.00 | 2,673,496 | 1,973, measured before the calls were numbered and before the toxic pools, the recoil and the Ark Ship rewards |
| CUSA04430 | 2,701,656 | 3,356, measured before the same changes |
| 1.06 (nothing had to be shared) | 2,800,920 | 136 (measured) |

If a block still did not fit, nothing would be changed and the log would say so.

45 natives of the scripts, among them `delta_t`, `time_in_state`, `vec4` and `list_get`, are instructions of the interpreter; the functions
behind their names are empty. The game writes the instruction over each call while it loads the scripts, but only inside the code the block
declares. The new code lies behind that, so the port writes the instruction itself. The number of each is the same in the three executables.

## Tests

```
tools\test.ps1 -Filter GameBuildParity       # everything on this page, Windows and Linux
tools\test.ps1 -Filter LeagueBuildParity     # the leagues alone
tools\test.ps1 -Filter Release040Parity      # every change since v0.3.0 that differs by build or platform
```

They run without a window on the scripts of the prepared builds. `aln-build-parity-tests` reads every value above through the game's own code before and after the port's
change, runs the script patches of a game start on each installed `stream.dat` with and without Online Play, and checks the settings and difficulties of each build. `aln-build-parity-behaviour-tests` runs the same piece of code in the three builds and compares what it does, among it cores taken out, the beacon that explodes, the kills in the BESTIARY and a squad made on BATTLES from the button to its end, and compares the league names of all 18 languages with those of 1.06. It checks too that the difficulty screen asks for the names of the six levels, not for those of divisions, and that they are worded as in 1.06. It also runs the poison cloud beside the one of 1.06 for up to a minute, with the steps grouped as they are from 10 to 240 FPS. `aln-six-difficulties-tests` compares the added levels, what opens them, rows, icons, names, completion, saving and the menu layout with 1.06, and the counters of STATUS with CUSA04430. `aln-level-cap-tests` takes heroes through every place that knows the highest level, up to 299 above the 30th (300 on the screen), checks the XP a hero of an older build keeps in 1.06, and prints how much XP the last levels ask, with modelled, not measured, hours. `aln-departed-player-tests` runs the function of the older executables for a player who leaves beside the code of 1.06. `aln-save-builds-tests` moves made-up saves between the builds, damages them and stops at every step of a save. `aln-league-parity-tests` runs the login, rankings, summary, League screen and map of
each build, then puts players of the three builds in one group of a local online service. `league_build_parity.test.js` plays three rounds with
mixed builds and compares them with rounds of a single build. Each suite also runs copies of the port's code with one deliberate mistake and fails
if one goes unnoticed. Nothing here was confirmed by playing.
