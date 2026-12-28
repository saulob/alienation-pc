// The Online page without a window: its sections, the connection status built from the live link and the last
// Connection test, the stored test result, friends, invitations and public rooms as the lobby lists them.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "net/connection_test.h"
#include "net/json.h"
#include "online_view.h"

using namespace aln;

namespace {

int g_checks = 0, g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

using Mark = net::ConnectionReport::Mark;

const std::string kBuild100 = "CUSA00062-1.00", kBuild106 = "CUSA00062-1.06", kBuildKr = "CUSA04430-1.00";

net::ConnectionFacts ReadyFacts() {
    net::ConnectionFacts f;
    f.lobby_ok = true;
    f.relay_ok = true;
    f.lobby_latency_ms = 42;
    f.udp_port = 3658;
    f.udp_ok = true;
    f.second_answer = true;
    f.same_mapping = true;
    return f;
}

std::vector<std::string> Labels(const ConnectionStatus& status) {
    std::vector<std::string> labels;
    for (const ConnectionStatusRow& row : status.rows) labels.push_back(row.label);
    return labels;
}

void Sections() {
    CHECK(OnlinePageSections(false, OnlineTab::kSettings, 0) == std::vector<OnlineSection>{OnlineSection::kOnlinePlay});
    const auto settings = OnlinePageSections(true, OnlineTab::kSettings, 0);
    CHECK(settings == (std::vector<OnlineSection>{OnlineSection::kOnlinePlay, OnlineSection::kTabs, OnlineSection::kOnlineName,
                                                      OnlineSection::kUnxCountry, OnlineSection::kUnxStatistics,
                                                  OnlineSection::kHostingPreferences, OnlineSection::kFriendCode, OnlineSection::kConnectionTest}));
    const auto friends = OnlinePageSections(true, OnlineTab::kFriends, 2);
    CHECK(friends.size() >= 4 && friends[2] == OnlineSection::kStatusLine);
    CHECK(std::find(friends.begin(), friends.end(), OnlineSection::kFriendRequests) != friends.end());
    // INV-B4F826: one Lobby list; the visibility switch sits above it and never splits it.
    const auto lobby = OnlinePageSections(true, OnlineTab::kLobby, 0);
    CHECK(lobby == (std::vector<OnlineSection>{OnlineSection::kOnlinePlay, OnlineSection::kTabs, OnlineSection::kStatusLine,
                                               OnlineSection::kLobbyVisibility, OnlineSection::kLobbyList}));
}

void StatusOffline() {
    const ConnectionStatus off = ConnectionStatusOf(false, OnlineLink::kOff, nullptr, false);
    CHECK(off.state == ConnectionState::kOffline && off.rows.empty());
    CHECK(std::string(ConnectionStateText(off.state)) == "Offline");
}

void StatusWithoutTest() {
    const ConnectionStatus connecting = ConnectionStatusOf(true, OnlineLink::kConnecting, nullptr, false);
    CHECK(connecting.state == ConnectionState::kConnecting);
    CHECK(Labels(connecting) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(std::string(connecting.rows[0].status) == "Connecting");
    for (size_t i = 1; i < connecting.rows.size(); ++i) CHECK(std::string(connecting.rows[i].status) == "Not tested");
    const ConnectionStatus up = ConnectionStatusOf(true, OnlineLink::kUp, nullptr, false);
    CHECK(up.state == ConnectionState::kConnected && !up.tested && std::string(up.rows[0].status) == "Ready");
    // Nothing but the live lobby link is ever shown Ready without a measurement.
    for (size_t i = 1; i < up.rows.size(); ++i) CHECK(up.rows[i].mark != Mark::kOk);
    const ConnectionStatus down = ConnectionStatusOf(true, OnlineLink::kUnreachable, nullptr, false);
    CHECK(down.state == ConnectionState::kNotReady && down.rows[0].mark == Mark::kProblem);
    CHECK(down.rows[0].text.find("Lobby unavailable") == 0);
}

void StatusFromTest() {
    const net::ConnectionFacts ready = ReadyFacts();
    const ConnectionStatus ok = ConnectionStatusOf(true, OnlineLink::kUp, &ready, false);
    CHECK(ok.state == ConnectionState::kConnected && ok.tested);
    CHECK(Labels(ok) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(ok.rows[1].mark == Mark::kOk && ok.rows[2].mark == Mark::kOk && ok.rows[4].mark == Mark::kOk);
    CHECK(ok.rows[3].mark == Mark::kNote && ok.rows[3].text.find("not required") != std::string::npos);
    CHECK(ok.headline == "Connected. Ready for online play.");

    // A symmetric NAT: direct is limited, the relay keeps multiplayer working.
    net::ConnectionFacts symmetric = ready;
    symmetric.same_mapping = false;
    const ConnectionStatus relay = ConnectionStatusOf(true, OnlineLink::kUp, &symmetric, false);
    CHECK(relay.state == ConnectionState::kConnected && relay.rows[2].mark == Mark::kNote && relay.rows[4].mark == Mark::kOk);
    CHECK(relay.headline.find("relay") != std::string::npos);

    // No relay and no direct path: limited.
    net::ConnectionFacts closed = symmetric;
    closed.relay_ok = false;
    const ConnectionStatus limited = ConnectionStatusOf(true, OnlineLink::kUp, &closed, false);
    CHECK(limited.state == ConnectionState::kLimited && limited.rows[4].mark == Mark::kProblem);
    CHECK(limited.headline.rfind("Limited", 0) == 0);

    // The UDP port could not be opened.
    net::ConnectionFacts port = ready;
    port.port_open = false;
    const ConnectionStatus blocked = ConnectionStatusOf(true, OnlineLink::kUp, &port, false);
    CHECK(blocked.state == ConnectionState::kLimited && blocked.rows[1].mark == Mark::kProblem);

    // The live link wins over the test's sign-in: an unreachable lobby makes the relay unusable now.
    const ConnectionStatus lost = ConnectionStatusOf(true, OnlineLink::kUnreachable, &ready, false);
    CHECK(lost.state == ConnectionState::kNotReady && lost.rows[4].mark == Mark::kProblem);
    // While the link connects, the test's measurements stand.
    const ConnectionStatus reconnecting = ConnectionStatusOf(true, OnlineLink::kConnecting, &ready, false);
    CHECK(reconnecting.state == ConnectionState::kConnecting && reconnecting.rows[4].mark == Mark::kOk);
    CHECK(ConnectionStatusOf(true, OnlineLink::kUp, &ready, true).headline.find("Testing") != std::string::npos);
}

void FactsCodec() {
    net::ConnectionFacts f = ReadyFacts();
    f.router = net::ConnectionFacts::Router::kMappedBehindNat;
    f.upnp_off = true;
    const std::string text = net::encode_connection_facts(f, 1762900000);
    CHECK(text.find('.') == std::string::npos); // no address of any kind
    net::ConnectionFacts back;
    int64_t when = 0;
    CHECK(net::decode_connection_facts(text, back, when) && when == 1762900000);
    CHECK(back.lobby_ok && back.relay_ok && back.udp_ok && back.second_answer && back.same_mapping && back.upnp_off);
    CHECK(back.router == net::ConnectionFacts::Router::kMappedBehindNat && back.udp_port == 3658 && back.lobby_latency_ms == 42);
    CHECK(net::summarize_connection(back).verdict == net::summarize_connection(f).verdict);
    for (const char* bad : {"", "2:11111111101:3658:1:5", "1:1111111110:3658:1:5", "1:11111111131:3658:1:5",
                            "1:11111111101:70000:1:5", "1:11111111101:3658:1:0", "garbage"}) {
        CHECK(!net::decode_connection_facts(bad, back, when));
    }
    CHECK(TestedAgoText(5) == "Tested just now" && TestedAgoText(300) == "Tested 5 min ago");
    CHECK(TestedAgoText(7200) == "Tested 2 h ago" && TestedAgoText(3 * 86400) == "Tested 3 days ago");
}

net::Json Parse(const char* text) { return *net::Json::parse(text); }

void FriendsAndJoin() {
    const std::string eu = "CUSA00062-1.00";
    const auto friends = ReadOnlinePlayers(Parse(R"([
        {"account":"1","name":"Alpha","online":true,"room":"4096","build":"CUSA00062-1.00","joinable":true,
         "online_protocol":2,"session":"0123abcd-0000-0000-0000-000000000000"},
        {"account":"2","name":"Bravo","online":true,"room":"4097","build":"CUSA00062-1.06","joinable":false,"online_protocol":1},
        {"account":"3","name":"Charlie","online":true,"room":"4098","build":"CUSA00062-1.00","joinable":false,"online_protocol":2},
        {"account":"4","name":"Delta","online":false},
        {"account":"5","name":"Echo","online":true,"online_protocol":2,"build":"CUSA00062-1.00"}])"));
    CHECK(friends.size() == 5);
    CHECK(FriendStatusOf(friends[0], eu).text.rfind("Online, in a joinable room", 0) == 0 && CanJoinFriend(friends[0], eu));
    CHECK(FriendStatusOf(friends[1], eu).incompatible && !CanJoinFriend(friends[1], eu));
    CHECK(FriendStatusOf(friends[2], eu).text.rfind("Online, in a room", 0) == 0 && !CanJoinFriend(friends[2], eu));
    CHECK(FriendStatusOf(friends[3], eu).text == "Offline" && !CanJoinFriend(friends[3], eu));
    CHECK(FriendStatusOf(friends[4], eu).text.rfind("Online", 0) == 0 && !CanJoinFriend(friends[4], eu));
    CHECK(!CanJoinFriend(friends[0], "") && !CanJoinFriend(friends[0], "CUSA00062-1.06"));
    CHECK(!FriendStatusOf(friends[4], eu).incompatible && FriendStatusOf(friends[4], "CUSA04430-1.00").incompatible);
    CHECK(!FriendStatusOf(friends[3], "CUSA04430-1.00").incompatible);
    // Another version of the port that gives the enemies of 1.00 other levels, and 1.06, where nothing changed.
    for (const std::string& build : {kBuild100, kBuildKr, kBuild106})
        for (const int protocol : {0, 1, 2, 3}) {
            OnlinePlayer player = friends[0];
            player.build = build;
            player.online_protocol = protocol;
            const bool together = protocol == (build == kBuild106 ? 1 : 2);
            CHECK(CanJoinFriend(player, build) == together && FriendStatusOf(player, build).incompatible == !together);
        }
    CHECK(FriendSectionTitle("Friends", 2) == "Friends (2)" && FriendSectionTitle("Outgoing requests", 0) == "Outgoing requests (0)");
    const auto requests = ReadOnlinePlayers(Parse(R"([{"account":"9","name":"Bravo","ms":1}])"));
    CHECK(requests.size() == 1 && requests[0].name == "Bravo" && !requests[0].online);

    const auto rooms = ReadPublicRooms(Parse(R"([
        {"host":"Alpha","players":2,"slots":4,"joinable":true,"minutes":3,"session":"s-1"},
        {"host":"Full","players":4,"slots":4,"joinable":false,"minutes":0},
        {"host":"Squad","players":1,"slots":4,"joinable":true,"minutes":12,"session":"s-2","version":"0.2.0",
         "ints":[[76,10],[77,1],[78,40],[79,1]]},
        {"host":"Easy","players":1,"slots":4,"joinable":true,"ints":[[77,0],[79,0]]},
        {"host":"","players":1,"slots":4}])"));
    CHECK(rooms.size() == 4 && rooms[0].session == "s-1" && rooms[1].session.empty());
    CHECK(PublicRoomStatus(rooms[0]) == "2/4 players \xC2\xB7 Joinable \xC2\xB7 3 min");
    CHECK(PublicRoomStatus(rooms[1]) == "4/4 players \xC2\xB7 Full \xC2\xB7 just opened");
    // Attribute 0x4f is the game's world index: 1 is World Level 2, 0 is World Level 1.
    CHECK(rooms[2].game_mode == 1 && rooms[2].world_level == 1);
    CHECK(PublicRoomStatus(rooms[2]) ==
          "1/4 players \xC2\xB7 Joinable \xC2\xB7 Hardcore \xC2\xB7 World level 2 \xC2\xB7 v0.2.0 \xC2\xB7 12 min");
    CHECK(PublicRoomStatus(rooms[3]) ==
          "1/4 players \xC2\xB7 Joinable \xC2\xB7 Normal \xC2\xB7 World level 1 \xC2\xB7 just opened");
    auto unknown = rooms[3];
    unknown.world_level = 3;
    CHECK(PublicRoomStatus(unknown) == "1/4 players \xC2\xB7 Joinable \xC2\xB7 Normal \xC2\xB7 just opened");
}

void Invitations() {
    const std::string eu = "CUSA00062-1.00";
    const auto invitations = ReadSquadInvitations(Parse(R"([
        {"invitation":"aa","session":"s-1","name":"Alpha","build":"CUSA00062-1.00","players":2,"slots":4,"minutes":0,"joinable":true},
        {"invitation":"bb","session":"s-2","name":"Player","display_name":"Player-1A2B","build":"CUSA00062-1.00","players":4,
         "slots":4,"minutes":5,"joinable":false},
        {"invitation":"cc","session":"s-3","name":"Korea","build":"CUSA04430-1.00","players":1,"slots":4,"minutes":2,"joinable":false},
        {"invitation":"","session":"s-4","name":"Broken"}])"));
    CHECK(invitations.size() == 3);
    CHECK(invitations[1].name == "Player-1A2B");
    CHECK(CanAcceptInvitation(invitations[0], eu) && SquadInvitationText(invitations[0], eu) == "2/4 players \xC2\xB7 just now");
    CHECK(!CanAcceptInvitation(invitations[1], eu) && SquadInvitationText(invitations[1], eu) == "The squad is full or closed.");
    CHECK(!CanAcceptInvitation(invitations[2], eu) &&
          SquadInvitationText(invitations[2], eu) == "Another game version or region: CUSA04430-1.00.");
    CHECK(!CanAcceptInvitation(invitations[0], "") && SquadInvitationText(invitations[0], "") == "Install the game to join.");
    const auto sections = OnlinePageSections(true, OnlineTab::kFriends, 1, 2);
    CHECK(sections.size() >= 5 && sections[3] == OnlineSection::kInvitations && sections[4] == OnlineSection::kFriendRequests);
    CHECK(PendingJoinText("s-1", "aa", 1762900000) == "session=s-1\ninvitation=aa\ntime=1762900000\n");
    CHECK(PendingJoinText("s-1", "", 5) == "session=s-1\ninvitation=\ntime=5\n");
}

// INV-D8C742: the invasion state rooms.list carries, the Invade button's reason and the pending join it leaves.
void Invasion() {
    const auto rooms = ReadPublicRooms(Parse(R"([
        {"host":"Open","players":2,"slots":4,"joinable":true,"session":"s-1","ints":[[77,0]],"invasion":"allowed","invadable":true},
        {"host":"Closed","players":2,"slots":4,"joinable":true,"session":"s-2","invasion":"disabled","invadable":false},
        {"host":"Busy","players":3,"slots":4,"joinable":true,"session":"s-3","invasion":"active","invadable":false},
        {"host":"Hard","players":1,"slots":4,"joinable":true,"session":"s-4","ints":[[77,1]],"invasion":"allowed","invadable":true},
        {"host":"Old","players":1,"slots":4,"joinable":true,"session":"s-5"},
        {"host":"Odd","players":1,"slots":4,"joinable":true,"session":"s-6","invasion":"maybe","invadable":true},
        {"host":"Packed","players":4,"slots":4,"joinable":false,"session":"s-7","invasion":"allowed","invadable":false},
        {"host":"Lying","players":1,"slots":4,"joinable":true,"session":"s-8","invasion":"disabled","invadable":true}])"));
    CHECK(rooms.size() == 8);
    CHECK(rooms[0].invasion == "allowed" && rooms[0].invadable);
    CHECK(PublicRoomStatus(rooms[0]) == "2/4 players \xC2\xB7 Joinable \xC2\xB7 Normal \xC2\xB7 Invasion Allowed \xC2\xB7 just opened");
    CHECK(PublicRoomStatus(rooms[1]) == "2/4 players \xC2\xB7 Joinable \xC2\xB7 Invasion Disabled \xC2\xB7 just opened");
    CHECK(PublicRoomStatus(rooms[2]) == "3/4 players \xC2\xB7 Joinable \xC2\xB7 Invasion In Progress \xC2\xB7 just opened");
    CHECK(PublicRoomStatus(rooms[4]) == "1/4 players \xC2\xB7 Joinable \xC2\xB7 just opened");
    CHECK(rooms[5].invasion.empty() && !rooms[5].invadable);
    CHECK(!rooms[7].invadable);

    CHECK(InvadeBlocker(rooms[0], 1, kBuild106).empty());
    CHECK(InvadeBlocker(rooms[0], 0, kBuild106) == "The lobby does not offer Invasion yet.");
    CHECK(InvadeBlocker(rooms[1], 1, kBuild106) == "The host does not allow invasion.");
    CHECK(InvadeBlocker(rooms[2], 1, kBuild106) == "The squad already has an invader.");
    // INV-M4C872: the game offers Invade Mission to Normal characters only, in rooms of their own mode.
    CHECK(InvadeBlocker(rooms[3], 1, kBuild106) == "Hardcore squads cannot be invaded.");
    CHECK(InvadeBlocker(rooms[4], 1, kBuild106) == "The host's game does not say whether it allows invasion.");
    CHECK(InvadeBlocker(rooms[5], 1, kBuild106) == "The host's game does not say whether it allows invasion.");
    CHECK(InvadeBlocker(rooms[6], 1, kBuild106) == "The squad is full or closed.");
    CHECK(InvadeBlocker(rooms[7], 1, kBuild106) == "The host does not allow invasion.");
    PublicRoom hidden = rooms[0];
    hidden.session.clear();
    CHECK(InvadeBlocker(hidden, 1, kBuild106) == "This squad cannot be entered from the launcher.");
    PublicRoom stale = rooms[0];
    stale.invadable = false;
    CHECK(InvadeBlocker(stale, 1, kBuild106) == "This squad cannot be invaded now.");

    CHECK(PendingJoinText("s-1", "", 7, true) == "session=s-1\ninvitation=\ntime=7\nmode=invade\n");
    CHECK(PendingJoinText("s-1", "", 7, false) == "session=s-1\ninvitation=\ntime=7\n");
}

// INV-R6E819: Find Invasion judges every room as Invade does, per build.
void FindInvasion() {
    const auto rooms = ReadPublicRooms(Parse(R"([
        {"host":"Trio","players":3,"slots":4,"joinable":true,"session":"s-1","ints":[[77,0],[79,2]],"invasion":"allowed","invadable":true},
        {"host":"Pair","players":2,"slots":4,"joinable":true,"session":"s-2","ints":[[77,0],[79,2]],"invasion":"allowed","invadable":true},
        {"host":"Solo","players":1,"slots":4,"joinable":true,"session":"s-3","ints":[[77,0],[79,3]],"invasion":"allowed","invadable":true},
        {"host":"Hard","players":1,"slots":4,"joinable":true,"session":"s-4","ints":[[77,1],[79,2]],"invasion":"allowed","invadable":true},
        {"host":"Shut","players":1,"slots":4,"joinable":true,"session":"s-5","ints":[[77,0]],"invasion":"disabled","invadable":false},
        {"host":"Taken","players":2,"slots":4,"joinable":true,"session":"s-6","ints":[[77,0]],"invasion":"active","invadable":false}])"));
    CHECK(rooms.size() == 6);
    // 1.00 and CUSA04430 offer Invade Mission only beside fewer than three players; 1.06 has no such limit.
    const std::string small = "This game version lets an invader enter only a squad of one or two players.";
    CHECK(InvadeBlocker(rooms[0], 1, kBuild100) == small && InvadeBlocker(rooms[0], 1, kBuildKr) == small);
    CHECK(InvadeBlocker(rooms[0], 1, kBuild106).empty());
    CHECK(InvadeBlocker(rooms[1], 1, kBuild100).empty() && InvadeBlocker(rooms[1], 1, kBuildKr).empty());

    // INV-N8F247: the launcher lists the eligible rooms in list order for the player to choose; it never picks one.
    const auto sessions = [](const std::vector<PublicRoom>& list) {
        std::vector<std::string> out;
        for (const PublicRoom& room : list) out.push_back(room.session);
        return out;
    };
    CHECK((sessions(InvadableRooms(rooms, 1, kBuild106)) == std::vector<std::string>{"s-1", "s-2", "s-3"}));
    CHECK((sessions(InvadableRooms(rooms, 1, kBuild100)) == std::vector<std::string>{"s-2", "s-3"}));
    CHECK((sessions(InvadableRooms(rooms, 1, kBuildKr)) == std::vector<std::string>{"s-2", "s-3"}));
    // Nothing eligible, or a lobby without Invasion: an empty list, never a cooperative fallback.
    const std::vector<PublicRoom> none(rooms.begin() + 3, rooms.end());
    CHECK(InvadableRooms(none, 1, kBuild106).empty());
    CHECK(InvadableRooms(rooms, 0, kBuild106).empty());
    CHECK(InvadableRooms({}, 1, kBuild106).empty());

    // The filtered Lobby: only rows hosting an eligible squad, each with its own room (mission, world level, session),
    // the host's listing kept; listed players without a squad and the ineligible squads are not shown.
    const auto players = ReadLobbyPlayers(Parse(R"([
        {"player":"p1","name":"Pair","version":"0.2.2","state":"friend","country":"br"},
        {"player":"p9","name":"Idle","version":"0.2.2","state":"none","country":"pt"}])"));
    std::vector<PublicRoom> listed = rooms;
    listed[1].host_player = "p1";
    const std::vector<LobbyEntry> found = InvasionLobby(players, listed, 1, kBuild106);
    CHECK(found.size() == 3);
    for (const LobbyEntry& entry : found) CHECK(entry.hosting && InvadeBlocker(entry.room, 1, kBuild106).empty());
    const auto pair = std::find_if(found.begin(), found.end(), [](const LobbyEntry& e) { return e.room.session == "s-2"; });
    CHECK(pair != found.end() && pair->player == "p1" && pair->country == "br" && pair->relation == LobbyRelation::kFriend);
    CHECK(std::none_of(found.begin(), found.end(), [](const LobbyEntry& e) { return e.name == "Idle" || e.room.session == "s-6"; }));
    CHECK(InvasionLobby(players, none, 1, kBuild106).empty());
    CHECK(MergeLobby(players, listed).size() == 7);
}

// INV-B4F826: players and public rooms are one list, joined by the host's listing handle and never by the shown name.
void UnifiedLobby() {
    const auto players = ReadLobbyPlayers(Parse(R"([
        {"player":"p1","name":"SauloA","version":"0.2.2","state":"none","country":"br"},
        {"player":"p2","name":"Quiet","version":"0.2.2","state":"friend"},
        {"player":"p3","name":"Asker","version":"","state":"incoming"},
        {"player":"p4","name":"Twin","version":"0.2.2","state":"pending","country":"de"}])"));
    const auto rooms = ReadPublicRooms(Parse(R"([
        {"host":"SauloA","host_player":"p1","players":2,"slots":4,"joinable":true,"session":"s-1","ints":[[77,0]],
         "invasion":"allowed","invadable":true,"version":"0.2.2"},
        {"host":"SauloA","host_player":"p1","players":1,"slots":4,"joinable":true,"session":"s-2"},
        {"host":"Twin","players":1,"slots":4,"joinable":true,"session":"s-3","invasion":"allowed","invadable":true},
        {"host":"Stranger","host_player":"gone","players":3,"slots":4,"joinable":false,"session":"s-4"}])"));
    CHECK(players.size() == 4 && players[0].country.empty() && rooms[0].host_player == "p1" && rooms[2].host_player.empty());

    const auto entries = MergeLobby(players, rooms);
    // 4 players + 4 rooms - the one room merged into its host = 7 entries; SauloA is not listed twice in a row for one room.
    CHECK(entries.size() == 7);
    int sauloa_with_room_and_handle = 0, sauloa_total = 0, twins = 0;
    for (const LobbyEntry& e : entries) {
        if (e.name == "SauloA") {
            ++sauloa_total;
            if (e.hosting && e.player == "p1") ++sauloa_with_room_and_handle;
        }
        if (e.name == "Twin") ++twins;
    }
    // The first room joins the listed host; the second room of the same host stays its own entry (carrying the handle for
    // Add Friend), so no legitimate room is hidden.
    CHECK(sauloa_total == 2 && sauloa_with_room_and_handle == 2);
    // "Twin" the listed player and "Twin" the room whose host is not listed share a name and nothing else: two entries.
    CHECK(twins == 2);

    const LobbyEntry* first = nullptr;
    for (const LobbyEntry& e : entries) if (e.name == "SauloA" && e.room.session == "s-1") first = &e;
    CHECK(first && first->listed && first->hosting && first->country == "br" && first->version == "0.2.2");
    CHECK(LobbyEntryStatus(*first).find("In a squad") == 0 && LobbyEntryStatus(*first).find("Invasion Allowed") != std::string::npos);
    const LobbyEntryActions merged = LobbyEntryActionsOf(*first, 1, kBuild106);
    CHECK(merged.join_blocker.empty() && merged.invade_blocker.empty() && merged.friend_action.enabled);
    CHECK(std::string(merged.friend_action.text) == "Add Friend" && merged.friend_blocker.empty());

    // A listed player without a room: Join and Invade are disabled with a reason, friend actions stay.
    const LobbyEntry* quiet = nullptr;
    for (const LobbyEntry& e : entries) if (e.name == "Quiet") quiet = &e;
    CHECK(quiet && quiet->listed && !quiet->hosting && LobbyEntryStatus(*quiet) == "Online \xC2\xB7 v0.2.2");
    const LobbyEntryActions idle = LobbyEntryActionsOf(*quiet, 1, kBuild106);
    CHECK(!idle.join_blocker.empty() && !idle.invade_blocker.empty() && !idle.friend_action.enabled);
    CHECK(std::string(idle.friend_action.text) == "Friend");

    // A host known only through the room has no handle: no friend request can be sent from the list.
    const LobbyEntry* stranger = nullptr;
    for (const LobbyEntry& e : entries) if (e.name == "Stranger") stranger = &e;
    CHECK(stranger && !stranger->listed && stranger->hosting && stranger->player.empty());
    const LobbyEntryActions blind = LobbyEntryActionsOf(*stranger, 1, kBuild106);
    CHECK(!blind.friend_action.enabled && !blind.friend_blocker.empty());
    CHECK(blind.join_blocker == "The squad is full or closed.");

    // An incoming request keeps Accept and Decline, and sorts first.
    CHECK(entries.front().relation == LobbyRelation::kIncoming && entries.front().name == "Asker");
    const LobbyEntryActions asked = LobbyEntryActionsOf(entries.front(), 1, kBuild106);
    CHECK(asked.friend_action.enabled && asked.friend_action.decline);

    // The lobby does not offer Invasion yet when its version is 0.
    CHECK(!LobbyEntryActionsOf(*first, 0, kBuild106).invade_blocker.empty());

    // Nothing to merge: players alone and rooms alone keep one entry each.
    CHECK(MergeLobby(players, {}).size() == 4 && MergeLobby({}, rooms).size() == 4);
    CHECK(MergeLobby({}, {}).empty());
}

// INV-C9F274: the Lobby entry as two lines: a plain primary line, then coloured indicators; the age is the room's.
void LobbyStatusLines() {
    CHECK(RoomOpenedText(0) == "Room just opened" && RoomOpenedText(1) == "Room opened 1 min ago");
    CHECK(RoomOpenedText(28) == "Room opened 28 min ago" && RoomOpenedText(59) == "Room opened 59 min ago");
    CHECK(RoomOpenedText(60) == "Room opened 1 h ago" && RoomOpenedText(150) == "Room opened 2 h ago");
    CHECK(RoomOpenedText(60 * 24) == "Room opened 1 day ago" && RoomOpenedText(60 * 24 * 3 + 5) == "Room opened 3 days ago");

    LobbyEntry entry;
    entry.name = "Host";
    entry.hosting = true;
    entry.room.players = 1;
    entry.room.slots = 4;
    entry.room.joinable = true;
    entry.room.game_mode = 0;
    entry.room.version = "0.2.2";
    entry.room.minutes = 28;
    entry.room.invasion = "disabled";
    LobbyEntryLines lines = LobbyEntryLinesOf(entry);
    CHECK(lines.primary == "In a squad \xC2\xB7 1/4 players \xC2\xB7 Normal \xC2\xB7 v0.2.2");
    CHECK(lines.indicators.size() == 3);
    CHECK(lines.indicators[0].text == "Joinable" && lines.indicators[0].tone == LobbyTone::kGood);
    CHECK(lines.indicators[1].text == "Invasion Disabled" && lines.indicators[1].tone == LobbyTone::kMuted &&
          lines.indicators[1].mark == LobbyMark::kShield);
    CHECK(lines.indicators[2].text == "Room opened 28 min ago" && lines.indicators[2].tone == LobbyTone::kMuted &&
          lines.indicators[2].mark == LobbyMark::kClock);
    CHECK(LobbyEntryStatus(entry) ==
          "In a squad \xC2\xB7 1/4 players \xC2\xB7 Normal \xC2\xB7 v0.2.2 \xC2\xB7 Joinable \xC2\xB7 Invasion Disabled \xC2\xB7 Room opened 28 min ago");

    entry.room.invasion = "allowed";
    entry.room.game_mode = 1;
    entry.room.world_level = 1;
    lines = LobbyEntryLinesOf(entry);
    CHECK(lines.primary == "In a squad \xC2\xB7 1/4 players \xC2\xB7 Hardcore \xC2\xB7 World level 2 \xC2\xB7 v0.2.2");
    CHECK(lines.indicators[1].text == "Invasion Allowed" && lines.indicators[1].tone == LobbyTone::kGood &&
          lines.indicators[1].mark == LobbyMark::kSwords);

    entry.room.invasion = "active";
    entry.room.joinable = false;
    entry.room.players = 4;
    lines = LobbyEntryLinesOf(entry);
    CHECK(lines.indicators[0].text == "Full" && lines.indicators[0].tone == LobbyTone::kWarn);
    CHECK(lines.indicators[1].text == "Invasion In Progress" && lines.indicators[1].tone == LobbyTone::kDanger);

    // A host's game that does not say shows no invasion indicator; the age of a new room reads just opened.
    entry.room.invasion.clear();
    entry.room.minutes = 0;
    lines = LobbyEntryLinesOf(entry);
    CHECK(lines.indicators.size() == 2 && lines.indicators.back().text == "Room just opened");

    LobbyEntry online;
    online.name = "Idle";
    online.version = "0.2.1";
    lines = LobbyEntryLinesOf(online);
    CHECK(lines.primary == "Online \xC2\xB7 v0.2.1" && lines.indicators.empty());
    online.version.clear();
    CHECK(LobbyEntryLinesOf(online).primary == "Online");
}

// INV-H8D462: automatic Lobby reads never show as Refreshing; the player's Refresh does until its answer.
void LobbyRefreshCadence() {
    LobbyRefresh refresh;
    int reads = 0, refreshing_frames = 0;
    for (double now = 0; now < 2.0 * LobbyRefresh::kAutoSeconds + 1.0; now += 1.0 / 60.0) {
        if (refresh.active() && now - std::floor(now) < 1.0 / 60.0) refresh.Finish();
        if (refresh.Due(now)) {
            refresh.Start(now);
            ++reads;
        }
        refreshing_frames += refresh.manual() ? 1 : 0;
    }
    CHECK(reads == 3 && refreshing_frames == 0);
    LobbyRefresh manual;
    manual.Start(0.0);
    manual.Finish();
    CHECK(!manual.Manual(1.0) && !manual.manual());
    CHECK(manual.Manual(10.0) && manual.manual() && manual.Due(10.0));
    manual.Start(10.0);
    CHECK(manual.manual() && !manual.Manual(10.5));
    manual.Fail(11.0);
    CHECK(!manual.manual() && !manual.active());
    CHECK(manual.Manual(20.0));
    manual.Reset();
    CHECK(!manual.manual());
}

} // namespace

int main() {
    Sections();
    FriendsAndJoin();
    Invitations();
    Invasion();
    UnifiedLobby();
    FindInvasion();
    LobbyStatusLines();
    StatusOffline();
    StatusWithoutTest();
    StatusFromTest();
    FactsCodec();
    LobbyRefreshCadence();
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "online view tests OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
