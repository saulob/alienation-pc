// A synthetic player of the online suites: the UNX connection of the game over the port's own sockets to a loopback lobby.
// The suite defines aln::online::lobby_call, which decides what becomes of a request.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "net/identity.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "unx/unx_integrity.h"
#include "unx/unx_router.h"
#include "unx/unx_session.h"

inline aln::online::Settings g_settings;
inline std::string g_build;
inline aln::net::LobbySession* g_lobby = nullptr; // of the player whose turn it is
inline int g_integrity = aln::unx::kIntegrityClean;

namespace aln::online {
const Settings& settings() { return g_settings; }
std::string own_build() { return g_build; }
bool unx_service_ready() { return true; }
} // namespace aln::online

namespace aln {

inline uint32_t H(const char* name) {
    return unx::name_hash(name).value();
}

class Player {
public:
    Player(const std::string& url, const std::filesystem::path& folder, const char* build_, int integrity_ = unx::kIntegrityClean)
        : build{build_}, integrity{integrity_} {
        static int number = 0;
        character = std::to_string(++number) + "-synthetic-character";
        const std::filesystem::path own = folder / std::to_string(number);
        std::filesystem::create_directories(own);
        identity = net::load_identity(own);
        Relink(url);
        SignIn();
    }
    /// Another character of the same account, on a second computer.
    Player(const std::string& url, const Player& same, const char* suffix, int integrity_)
        : build{same.build}, character{same.character + suffix}, integrity{integrity_}, identity{same.identity} {
        Relink(url);
        SignIn();
    }
    ~Player() { online::unx_close(fd); }
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    /// A new socket to the lobby, of which the game's UNX connection notices nothing.
    void Relink(const std::string& url) {
        lobby.close();
        std::string error;
        const net::Json hello = net::hello_body(identity, net::online_id("Player", identity.account), net::kOnlineGame, true, true, false, build);
        if (!lobby.open(url, hello, nullptr, &error)) throw std::runtime_error("the lobby refused the player: " + error);
    }
    void ChangeCharacter(const Player& to) {
        character = to.character;
        integrity = to.integrity;
        SignIn();
    }
    /// A level gained in play; false when the game's connection ended over it.
    bool LevelUp() {
        unx::Value own = unx::Value::Table(), data = unx::Value::Table();
        own.set(H("level"), unx::Value::Int(30));
        own.set(H("paragon_level"), unx::Value::Int(96));
        data.set(H("character"), std::move(own));
        try {
            return Accepted(Ask("updateOwnPlayerData", std::move(data)));
        } catch (const std::runtime_error&) {
            return false;
        }
    }

    /// A new connection of the game to the UNX server, and its login.
    void SignIn() {
        if (fd >= 0) online::unx_close(fd);
        fd = online::unx_socket();
        uint8_t address[16] = {16, 2, uint8_t(unx::kEndpointPort >> 8), uint8_t(unx::kEndpointPort & 255)};
        for (int i = 0; i < 4; ++i) address[4 + i] = uint8_t(unx::kEndpointAddress >> (24 - 8 * i));
        if (online::unx_connect(fd, address, sizeof(address)) != 0) throw std::runtime_error("no UNX connection");
        const uint8_t nonce[8] = {1, 3, 3, 7, 4, 2, 4, 2};
        codec = std::make_unique<unx::ClientCodec>(nonce);
        Send(codec->hello());
        const std::vector<uint8_t> reply = Receive(12);
        if (!codec->accept_reply(reply.data(), reply.size())) throw std::runtime_error("no UNX handshake");

        unx::Value own = unx::Value::Table();
        own.set(H("id"), unx::Value::String(character));
        own.set(H("armor"), unx::Value::String("health_regen"));
        own.set(H("level"), unx::Value::Int(30));
        own.set(H("paragon_level"), unx::Value::Int(95));
        own.set(H("game_mode"), unx::Value::String("normal"));
        unx::Value login = unx::Value::Table();
        login.set(H("character"), std::move(own));
        const unx::Value answer = Ask("login", std::move(login));
        const unx::Value* me = Accepted(answer) && answer.find(H("result")) ? answer.find(H("result"))->find(H("id")) : nullptr;
        if (me == nullptr) throw std::runtime_error("the login was refused");
        id = me->integer;
    }

    unx::Value Ask(const std::string& request, std::optional<unx::Value> data = std::nullopt) {
        g_lobby = &lobby;
        g_build = build;
        g_integrity = integrity;
        unx::Value message = unx::Value::Table();
        message.set(H("req"), unx::Value::String(request));
        message.set(H("seq"), unx::Value::Int(++sequence));
        if (data) message.set(H("data"), std::move(*data));
        Send(codec->frame(message));
        std::vector<uint8_t> bytes = Receive(4);
        const std::vector<uint8_t> body = Receive(size_t(bytes[0]) << 24 | size_t(bytes[1]) << 16 | size_t(bytes[2]) << 8 | bytes[3]);
        bytes.insert(bytes.end(), body.begin(), body.end());
        std::vector<unx::Value> messages = codec->read(bytes.data(), bytes.size());
        if (messages.size() != 1) throw std::runtime_error("no answer to " + request);
        return std::move(messages[0]);
    }

    static bool Accepted(const unx::Value& answer) {
        const unx::Value* status = answer.find(H("status"));
        return status != nullptr && status->text == "ok";
    }

    /// What the league the game shows has for this player; nothing when the player is in none.
    std::optional<int64_t> LeagueXp() {
        const unx::Value answer = Ask("getCurrentLeagueGroupData");
        const unx::Value* result = answer.find(H("result"));
        const unx::Value* current = result != nullptr ? result->find(H("current")) : nullptr;
        for (const char* zone : {"members_promote", "members_remain", "members_demote"}) {
            const unx::Value* members = current != nullptr ? current->find(H(zone)) : nullptr;
            if (members == nullptr) continue;
            for (const unx::Value& member : members->list) {
                if (member.find(H("id"))->integer != id) continue;
                const unx::Value& score = *member.find(H("score"));
                return score.tag == unx::Tag::kString ? std::stoll(score.text) : score.integer;
            }
        }
        return std::nullopt;
    }

    int64_t Id() const { return id; }

private:
    void Send(const std::vector<uint8_t>& bytes) {
        if (online::unx_send(fd, bytes.data(), bytes.size()) != int64_t(bytes.size())) throw std::runtime_error("the UNX connection is closed");
    }
    std::vector<uint8_t> Receive(size_t size) {
        std::vector<uint8_t> bytes(size);
        for (size_t got = 0; got < size;) {
            const int64_t more = online::unx_recv(fd, bytes.data() + got, size - got);
            if (more <= 0) throw std::runtime_error("the UNX connection ended");
            got += size_t(more);
        }
        return bytes;
    }

    std::string build, character;
    int integrity;
    net::Identity identity;
    net::LobbySession lobby;
    int32_t fd = -1;
    std::unique_ptr<unx::ClientCodec> codec;
    int64_t id = 0;
    int64_t sequence = 0;
};

} // namespace aln
