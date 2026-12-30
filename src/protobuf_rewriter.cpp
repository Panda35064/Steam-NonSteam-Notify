#include "protobuf_rewriter.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kProtoMask = 0x80000000u;
constexpr uint32_t kEMsgMask = 0x7FFFFFFFu;
constexpr uint32_t kEMsgClientGamesPlayedNoDataBlob = 715u;
constexpr uint32_t kEMsgClientGamesPlayed = 742u;
constexpr uint32_t kEMsgClientGamesPlayedWithDataBlob = 5410u;

inline bool IsGamesPlayedEMsg(uint32_t eMsg) {
    return eMsg == kEMsgClientGamesPlayedNoDataBlob ||
           eMsg == kEMsgClientGamesPlayed ||
           eMsg == kEMsgClientGamesPlayedWithDataBlob;
}

inline uint32_t ReadU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t ReadU64LE(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    return v;
}

inline void WriteU64LE(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

bool ReadVarint(const uint8_t* buf, size_t end, size_t& pos, uint64_t& out) {
    out = 0;
    unsigned shift = 0;
    for (int i = 0; i < 10; ++i) {
        if (pos >= end) {
            return false;
        }
        uint8_t b = buf[pos++];
        if (i == 9 && (b & 0xFEu) != 0) {
            return false;
        }
        out |= static_cast<uint64_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            return true;
        }
        shift += 7;
    }
    return false;
}

bool SkipField(const uint8_t* buf, size_t end, size_t& pos, uint32_t wireType) {
    switch (wireType) {
        case 0: { // varint
            uint64_t dummy = 0;
            return ReadVarint(buf, end, pos, dummy);
        }
        case 1: { // 64-bit
            if (end - pos < 8) return false;
            pos += 8;
            return true;
        }
        case 2: { // length-delimited
            uint64_t len = 0;
            if (!ReadVarint(buf, end, pos, len)) return false;
            if (len > static_cast<uint64_t>(end - pos)) return false;
            pos += static_cast<size_t>(len);
            return true;
        }
        case 5: { // 32-bit
            if (end - pos < 4) return false;
            pos += 4;
            return true;
        }
        default:
            // Unsupported/deprecated wire types (3/4 groups, 6/7 invalid)
            return false;
    }
}

struct ParsedGamePlayed {
    bool hasGameId = false;
    size_t gameIdOffset = 0;
    uint64_t gameIdValue = 0;
    std::string gameExtraInfo;
};

bool ParseGamePlayed(
    const uint8_t* frame,
    size_t msgStart,
    size_t msgEnd,
    ParsedGamePlayed& out) {
    out = ParsedGamePlayed{};

    size_t pos = msgStart;
    while (pos < msgEnd) {
        uint64_t tag = 0;
        if (!ReadVarint(frame, msgEnd, pos, tag)) {
            return false;
        }
        uint32_t fieldNum = static_cast<uint32_t>(tag >> 3);
        uint32_t wireType = static_cast<uint32_t>(tag & 0x7u);
        if (fieldNum == 0) {
            return false;
        }

        if (fieldNum == 2) {
            if (wireType == 1) {
                if (msgEnd - pos < 8) return false;
                out.hasGameId = true;
                out.gameIdOffset = pos;
                out.gameIdValue = ReadU64LE(frame + pos);
                pos += 8;
            } else {
                if (!SkipField(frame, msgEnd, pos, wireType)) return false;
            }
        } else if (fieldNum == 7) {
            if (wireType == 2) {
                uint64_t len = 0;
                if (!ReadVarint(frame, msgEnd, pos, len)) return false;
                if (len > static_cast<uint64_t>(msgEnd - pos)) return false;
                out.gameExtraInfo.assign(
                    reinterpret_cast<const char*>(frame + pos),
                    static_cast<size_t>(len));
                pos += static_cast<size_t>(len);
            } else {
                if (!SkipField(frame, msgEnd, pos, wireType)) return false;
            }
        } else {
            if (!SkipField(frame, msgEnd, pos, wireType)) return false;
        }
    }

    return true;
}

bool ParseGamesPlayedFrame(
    const uint8_t* frame,
    uint32_t frameLen,
    uint32_t& outEMsg,
    std::vector<ParsedGamePlayed>& outEntries) {
    outEMsg = 0;
    outEntries.clear();

    if (!frame || frameLen < 8) {
        return false;
    }

    uint32_t rawEMsg = ReadU32LE(frame);
    if ((rawEMsg & kProtoMask) == 0) {
        return false;
    }
    uint32_t eMsg = rawEMsg & kEMsgMask;
    if (!IsGamesPlayedEMsg(eMsg)) {
        return false;
    }

    uint32_t headerLen = ReadU32LE(frame + 4);
    if (headerLen > frameLen - 8) {
        return false;
    }

    size_t bodyStart = static_cast<size_t>(8) + headerLen;
    size_t bodyEnd = frameLen;

    size_t pos = bodyStart;
    while (pos < bodyEnd) {
        uint64_t tag = 0;
        if (!ReadVarint(frame, bodyEnd, pos, tag)) {
            return false;
        }
        uint32_t fieldNum = static_cast<uint32_t>(tag >> 3);
        uint32_t wireType = static_cast<uint32_t>(tag & 0x7u);
        if (fieldNum == 0) {
            return false;
        }

        if (fieldNum == 1 && wireType == 2) {
            uint64_t len = 0;
            if (!ReadVarint(frame, bodyEnd, pos, len)) {
                return false;
            }
            if (len > static_cast<uint64_t>(bodyEnd - pos)) {
                return false;
            }
            size_t subStart = pos;
            size_t subEnd = pos + static_cast<size_t>(len);
            pos = subEnd;

            ParsedGamePlayed entry;
            if (!ParseGamePlayed(frame, subStart, subEnd, entry)) {
                return false;
            }
            outEntries.push_back(std::move(entry));
        } else {
            if (!SkipField(frame, bodyEnd, pos, wireType)) {
                return false;
            }
        }
    }

    outEMsg = eMsg;
    return true;
}

} // namespace

bool DescribeGamesPlayedFrame(
    const uint8_t* frame,
    uint32_t frameLen,
    std::string& outDescription) {
    outDescription.clear();

    uint32_t eMsg = 0;
    std::vector<ParsedGamePlayed> entries;
    if (!ParseGamesPlayedFrame(frame, frameLen, eMsg, entries)) {
        return false;
    }

    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "eMsg=%u entries=%zu", eMsg, entries.size());
    outDescription = hdr;

    for (size_t i = 0; i < entries.size(); ++i) {
        char item[96];
        std::snprintf(
            item,
            sizeof(item),
            "%s[game_id=0x%llX name=\"",
            (i == 0 ? " " : ", "),
            static_cast<unsigned long long>(entries[i].gameIdValue));
        outDescription += item;
        outDescription += entries[i].gameExtraInfo;
        outDescription += "\"]";
    }
    return true;
}

bool RewriteGamesPlayedFrame(
    const uint8_t* frame,
    uint32_t frameLen,
    uint64_t targetAppId,
    uint8_t* outBuf,
    uint32_t outCap,
    std::string& rewrittenSummary) {
    rewrittenSummary.clear();

    if (!frame || !outBuf || frameLen < 8 || frameLen > outCap) {
        return false;
    }

    uint32_t eMsg = 0;
    std::vector<ParsedGamePlayed> entries;
    if (!ParseGamesPlayedFrame(frame, frameLen, eMsg, entries)) {
        return false;
    }

    std::vector<const ParsedGamePlayed*> patches;
    for (const auto& entry : entries) {
        if (entry.hasGameId && ((entry.gameIdValue >> 24) & 0xFFu) == 2u && !entry.gameExtraInfo.empty()) {
            patches.push_back(&entry);
        }
    }

    if (patches.empty()) {
        return false;
    }

    std::memcpy(outBuf, frame, frameLen);
    for (size_t i = 0; i < patches.size(); ++i) {
        WriteU64LE(outBuf + patches[i]->gameIdOffset, targetAppId);
        if (i > 0) {
            rewrittenSummary += ", ";
        }
        rewrittenSummary += patches[i]->gameExtraInfo;
    }
    return true;
}
