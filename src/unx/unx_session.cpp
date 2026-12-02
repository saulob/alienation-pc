#include "unx/unx_session.h"

#include <zlib.h>

#include <cstring>

#include "net/crypto.h"

namespace aln::unx {
namespace {

// The original client's connection key, read from the game executable (identical in every supported build).
constexpr uint8_t kKey[32] = {0x78, 0xb7, 0xe4, 0x30, 0x51, 0x9a, 0x89, 0x51, 0x7b, 0x8d, 0xbe, 0x78, 0x27, 0x0b, 0x5c, 0xcb,
                              0x28, 0x48, 0xf6, 0xfd, 0x99, 0x1f, 0x2f, 0x3b, 0xb2, 0xe1, 0x35, 0x76, 0x42, 0x3a, 0x34, 0xce};
constexpr size_t kHandshake = 12;
constexpr size_t kCompressFrom = 0x400;
constexpr uint32_t kMaxFrame = 0xffff;
constexpr size_t kMaxInbox = 0x20000 + 4;

void Put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}

uint32_t Get32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

bool Deflate(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
    z_stream z{};
    if (deflateInit2(&z, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&z, uLong(in.size())));
    z.next_in = const_cast<Bytef*>(in.data());
    z.avail_in = uInt(in.size());
    z.next_out = out.data();
    z.avail_out = uInt(out.size());
    const int r = deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

bool Inflate(const uint8_t* in, size_t size, size_t expected, std::vector<uint8_t>& out) {
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return false;
    out.resize(expected);
    z.next_in = const_cast<Bytef*>(in);
    z.avail_in = uInt(size);
    z.next_out = out.data();
    z.avail_out = uInt(out.size());
    const int r = inflate(&z, Z_FINISH);
    const bool exact = r == Z_STREAM_END && z.total_out == expected;
    inflateEnd(&z);
    return exact;
}

// length, then the encrypted body: the inflated size (0: stored as is) and the marshalled value.
bool Frame(const Value& message, AesCtr& cipher, std::vector<uint8_t>& out) {
    std::vector<uint8_t> payload;
    if (!marshal(message, payload)) return false;
    std::vector<uint8_t> body;
    uint32_t usize = 0;
    if (payload.size() >= kCompressFrom) {
        std::vector<uint8_t> packed;
        if (!Deflate(payload, packed)) return false;
        usize = uint32_t(payload.size());
        payload = std::move(packed);
    }
    Put32(body, usize);
    body.insert(body.end(), payload.begin(), payload.end());
    if (body.size() > kMaxFrame) return false;
    cipher.apply(body.data(), body.size());
    Put32(out, uint32_t(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return true;
}

enum class Take { kNeedMore, kMessage, kBad };

// Takes one frame off the front of `inbox`. A frame the game would refuse (length outside 4..0xffff, a bad inflate size)
// is bad, and so is a stream that cannot become valid.
Take Unframe(std::vector<uint8_t>& inbox, AesCtr& cipher, Value& message) {
    if (inbox.size() < 4) return Take::kNeedMore;
    const uint32_t length = Get32(inbox.data());
    if (length < 4 || length > kMaxFrame) return Take::kBad;
    if (inbox.size() < 4 + size_t(length)) return Take::kNeedMore;
    std::vector<uint8_t> body(inbox.begin() + 4, inbox.begin() + 4 + length);
    inbox.erase(inbox.begin(), inbox.begin() + 4 + length);
    cipher.apply(body.data(), body.size());
    const uint32_t usize = Get32(body.data());
    if (usize > kMaxFrame) return Take::kBad;
    std::vector<uint8_t> payload;
    if (usize == 0) payload.assign(body.begin() + 4, body.end());
    else if (!Inflate(body.data() + 4, body.size() - 4, usize, payload)) return Take::kBad;
    auto value = unmarshal(payload.data(), payload.size());
    if (!value) return Take::kBad;
    message = std::move(*value);
    return Take::kMessage;
}

void MakeCtr(const uint8_t client[8], const uint8_t server[8], std::unique_ptr<AesCtr>& a, std::unique_ptr<AesCtr>& b) {
    uint8_t iv[16];
    std::memcpy(iv, client, 8);
    std::memcpy(iv + 8, server, 8);
    a = std::make_unique<AesCtr>(kKey, iv);
    b = std::make_unique<AesCtr>(kKey, iv);
}

} // namespace

Session::Session(RequestHandler handler, const std::string& server_nonce) : handler_(std::move(handler)) {
    if (server_nonce.size() >= 8) std::memcpy(server_nonce_, server_nonce.data(), 8);
    else net::random_bytes(server_nonce_, 8);
}

std::vector<uint8_t> Session::frame(const Value& message) {
    std::vector<uint8_t> out;
    if (out_ && !Frame(message, *out_, out)) out.clear();
    return out;
}

std::vector<uint8_t> Session::push(const Value& message) { return failed_ ? std::vector<uint8_t>() : frame(message); }

std::vector<uint8_t> Session::feed(const uint8_t* data, size_t size) {
    std::vector<uint8_t> out;
    if (failed_) return out;
    inbox_.insert(inbox_.end(), data, data + size);
    if (inbox_.size() > kMaxInbox + kHandshake) return fail("the stream outgrew a frame"), out;
    if (!handshaken_) {
        if (inbox_.size() < kHandshake) return out;
        if (Get32(inbox_.data()) != 8) return fail("the handshake is not 8 bytes"), out;
        MakeCtr(inbox_.data() + 4, server_nonce_, in_, out_);
        inbox_.erase(inbox_.begin(), inbox_.begin() + kHandshake);
        Put32(out, 8);
        out.insert(out.end(), server_nonce_, server_nonce_ + 8);
        handshaken_ = true;
    }
    for (;;) {
        Value message;
        const Take take = Unframe(inbox_, *in_, message);
        if (take == Take::kNeedMore) break;
        if (take == Take::kBad) return fail("a frame the game would refuse"), out;
        if (message.tag != Tag::kTable) continue;
        const uint32_t seq_key = *name_hash("seq");
        const Value* seq = message.find(seq_key);
        std::optional<Value> reply = handler_(message);
        if (!reply) continue;
        if (reply->tag == Tag::kTable && seq && !reply->find(seq_key)) reply->set(seq_key, *seq);
        const std::vector<uint8_t> bytes = frame(*reply);
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

ClientCodec::ClientCodec(const uint8_t nonce[8]) { std::memcpy(nonce_, nonce, 8); }

std::vector<uint8_t> ClientCodec::hello() const {
    std::vector<uint8_t> out;
    Put32(out, 8);
    out.insert(out.end(), nonce_, nonce_ + 8);
    return out;
}

bool ClientCodec::accept_reply(const uint8_t* reply, size_t size) {
    if (size != kHandshake || Get32(reply) != 8) return failed_ = true, false;
    MakeCtr(nonce_, reply + 4, out_, in_);
    return true;
}

std::vector<uint8_t> ClientCodec::frame(const Value& message) {
    std::vector<uint8_t> out;
    if (out_ && !Frame(message, *out_, out)) out.clear();
    return out;
}

std::vector<Value> ClientCodec::read(const uint8_t* data, size_t size) {
    std::vector<Value> messages;
    inbox_.insert(inbox_.end(), data, data + size);
    for (;;) {
        Value message;
        const Take take = in_ ? Unframe(inbox_, *in_, message) : Take::kNeedMore;
        if (take == Take::kBad) failed_ = true;
        if (take != Take::kMessage) break;
        messages.push_back(std::move(message));
    }
    return messages;
}

Value ping_message() {
    Value v = Value::Table();
    v.set(*name_hash("req"), Value::String("ping"));
    v.set(*name_hash("seq"), Value::Int(0));
    return v;
}

} // namespace aln::unx
