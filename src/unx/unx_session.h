// The server side of one original UNX connection (docs/UNX.md): the 12-byte handshake, AES-256-CTR frames with optional
// raw deflate, and one reply per request. It is pure bytes in, bytes out; where the answers come from is the handler's
// business (a lobby Worker call in the game, a fake in tests).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "unx/aes256.h"
#include "unx/unx_value.h"

namespace aln::unx {

// Answers one request table. nullopt sends nothing (the original server never answered the client's own pings); a table
// without `seq` gets the request's.
using RequestHandler = std::function<std::optional<Value>(const Value& request)>;

class Session {
public:
    // `server_nonce` fixes the handshake's server bytes for tests; empty draws them at random.
    explicit Session(RequestHandler handler, const std::string& server_nonce = std::string());

    // Consumes bytes the client wrote and returns what the server writes back. A malformed stream ends the session.
    std::vector<uint8_t> feed(const uint8_t* data, size_t size);
    // A server-initiated message (an event); empty before the handshake.
    std::vector<uint8_t> push(const Value& message);

    bool failed() const { return failed_; }
    const std::string& failure() const { return failure_; }

private:
    std::vector<uint8_t> frame(const Value& message);
    bool take_frames(std::vector<uint8_t>& out);
    void fail(const char* why) { failed_ = true; failure_ = why; }

    RequestHandler handler_;
    uint8_t server_nonce_[8];
    std::vector<uint8_t> inbox_;
    bool handshaken_ = false;
    bool failed_ = false;
    std::string failure_;
    std::unique_ptr<AesCtr> in_, out_;
};

// The client's side, for tests and the headless client: the same codec with the roles swapped.
class ClientCodec {
public:
    ClientCodec(const uint8_t nonce[8]);
    std::vector<uint8_t> hello() const;
    // After the server's 12-byte reply has been read.
    bool accept_reply(const uint8_t* reply, size_t size);
    std::vector<uint8_t> frame(const Value& message);
    // Appends bytes; returns every complete message read so far.
    std::vector<Value> read(const uint8_t* data, size_t size);
    bool failed() const { return failed_; }

private:
    uint8_t nonce_[8];
    std::unique_ptr<AesCtr> out_, in_;
    std::vector<uint8_t> inbox_;
    bool failed_ = false;
};

// The ping the game's Pinger thread queues every 30 s: {req: "ping", seq: 0}.
Value ping_message();

} // namespace aln::unx
