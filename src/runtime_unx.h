// The original UNX connection over the game's libSceNet TCP calls (src/runtime_unx.cpp). runtime_p2p.cpp routes the
// calls on a socket this module owns here; every other socket stays unreachable.
#pragma once

#include <cstdint>

#include <string>

#include "net/json.h"

namespace aln::online {

// The integrity flags of a character id as this PC knows them, -1 unknown (runtime_integrity.cpp).
void unx_set_integrity_source(int (*flags)(const std::string& character));
// What a login says of a character's mark, and what the Worker decided about it (unx_router.h ClientFacts).
void unx_set_integrity_recovery(std::string (*mark)(const std::string& character),
                                void (*decided)(const std::string& character, const net::Json& recovery));

// An online-mission event the lobby pushed ("unx.event"): queued for every connection whose Battles map is viewing online
// missions and sent to the game, in order, by that connection's thread.
void unx_mission_event(const std::string& event, const net::Json& data);

// True once Online play is on, the lobby is signed in and its hello offers the "unx" service (runtime_matching2.cpp).
bool unx_service_ready();

// The character the game signed in with last; empty before its first login.
std::string unx_character();

// Installs the NpScore hooks (runtime_score.cpp).
void score_install();

bool unx_owns(int32_t fd);
int32_t unx_socket();
int32_t unx_connect(int32_t fd, const uint8_t* address, uint32_t size);
int64_t unx_send(int32_t fd, const void* data, uint64_t size);
int64_t unx_recv(int32_t fd, void* buffer, uint64_t size);
int32_t unx_setsockopt(int32_t fd, int32_t level, int32_t option, const void* value, uint32_t size);
int32_t unx_getsockinfo(int32_t fd, uint8_t* info);
int32_t unx_abort(int32_t fd);
int32_t unx_shutdown(int32_t fd);
int32_t unx_close(int32_t fd);
__attribute__((sysv_abi)) int32_t unx_resolve_ntoa(int32_t resolver, const char* host, uint8_t* address, int32_t timeout, int32_t retry, int32_t flags);

} // namespace aln::online
