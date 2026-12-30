#pragma once

#include <cstdint>
#include <string>

// Formats a diagnostic summary for an outbound ClientGamesPlayed* protobuf frame
// (EMsg 715 / 742 / 5410), listing each entry's hex game_id and game_extra_info.
// Returns true if the frame is a matching ClientGamesPlayed* message.
bool DescribeGamesPlayedFrame(
    const uint8_t* frame,
    uint32_t frameLen,
    std::string& outDescription);

// Rewrites non-Steam shortcut entries in an outbound Steam WebSocket protobuf frame
// (EMsg.ClientGamesPlayedNoDataBlob = 715, EMsg.ClientGamesPlayed = 742, or
// EMsg.ClientGamesPlayedWithDataBlob = 5410) in-place, replacing each matching
// shortcut's fixed64 game_id (field 2) with targetAppId while keeping frame length
// and all other bytes (including game_extra_info) unchanged.
//
// Returns true if at least one shortcut entry was rewritten and written to outBuf.
// Returns false if the frame is not a matching message, is malformed, needs no rewrite,
// or exceeds outCap.
bool RewriteGamesPlayedFrame(
    const uint8_t* frame,
    uint32_t frameLen,
    uint64_t targetAppId,
    uint8_t* outBuf,
    uint32_t outCap,
    std::string& rewrittenSummary);
