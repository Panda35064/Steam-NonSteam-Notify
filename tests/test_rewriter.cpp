#include "pattern_resolver.h"
#include "protobuf_rewriter.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

void AppendVarint(std::vector<uint8_t>& out, uint64_t v) {
    while (v >= 0x80) {
        out.push_back(static_cast<uint8_t>((v & 0x7Fu) | 0x80u));
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

void AppendU32LE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void AppendU64LE(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

uint64_t ReadU64LE(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    return v;
}

void AppendFieldTag(std::vector<uint8_t>& out, uint32_t fieldNum, uint32_t wireType) {
    AppendVarint(out, (static_cast<uint64_t>(fieldNum) << 3) | wireType);
}

void AppendStringField(std::vector<uint8_t>& out, uint32_t fieldNum, const std::string& s) {
    AppendFieldTag(out, fieldNum, 2);
    AppendVarint(out, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void AppendBytesField(std::vector<uint8_t>& out, uint32_t fieldNum, const std::vector<uint8_t>& b) {
    AppendFieldTag(out, fieldNum, 2);
    AppendVarint(out, b.size());
    out.insert(out.end(), b.begin(), b.end());
}

void AppendFixed64Field(std::vector<uint8_t>& out, uint32_t fieldNum, uint64_t v) {
    AppendFieldTag(out, fieldNum, 1);
    AppendU64LE(out, v);
}

void AppendVarintField(std::vector<uint8_t>& out, uint32_t fieldNum, uint64_t v) {
    AppendFieldTag(out, fieldNum, 0);
    AppendVarint(out, v);
}

std::vector<uint8_t> BuildGamePlayed(
    uint64_t gameId,
    const std::string& extraInfo,
    bool includeUnknownFields = false) {
    std::vector<uint8_t> msg;
    if (includeUnknownFields) {
        AppendVarintField(msg, 3, 0x0100007Fu);     // game_ip_address
        AppendFieldTag(msg, 12, 5);                 // dummy fixed32 field
        AppendU32LE(msg, 0xDEADBEEFu);
    }
    AppendFixed64Field(msg, 2, gameId);
    if (!extraInfo.empty()) {
        AppendStringField(msg, 7, extraInfo);
    }
    if (includeUnknownFields) {
        AppendStringField(msg, 99, "preserve-me");
    }
    return msg;
}

std::vector<uint8_t> BuildFrame(
    uint32_t eMsg,
    const std::vector<std::vector<uint8_t>>& gamesPlayed,
    bool includeOuterUnknown = false) {
    std::vector<uint8_t> header = {0x08, 0x01}; // fake CMsgProtoBufHeader
    std::vector<uint8_t> body;
    for (const auto& gp : gamesPlayed) {
        AppendBytesField(body, 1, gp);
    }
    if (includeOuterUnknown) {
        AppendVarintField(body, 2, 1234); // client_os_type
    }

    std::vector<uint8_t> frame;
    AppendU32LE(frame, eMsg | 0x80000000u);
    AppendU32LE(frame, static_cast<uint32_t>(header.size()));
    frame.insert(frame.end(), header.begin(), header.end());
    frame.insert(frame.end(), body.begin(), body.end());
    return frame;
}

// Extracts all field 2 (fixed64) values from each field 1 submessage for assertion.
std::vector<uint64_t> ExtractGameIds(const uint8_t* frame, uint32_t frameLen) {
    std::vector<uint64_t> ids;
    uint32_t hdrLen = static_cast<uint32_t>(frame[4])
                    | (static_cast<uint32_t>(frame[5]) << 8)
                    | (static_cast<uint32_t>(frame[6]) << 16)
                    | (static_cast<uint32_t>(frame[7]) << 24);
    size_t pos = 8 + hdrLen;
    auto readVar = [&](size_t& p, size_t end) -> uint64_t {
        uint64_t out = 0;
        unsigned sh = 0;
        while (p < end) {
            uint8_t b = frame[p++];
            out |= static_cast<uint64_t>(b & 0x7Fu) << sh;
            if ((b & 0x80u) == 0) return out;
            sh += 7;
        }
        return 0;
    };
    while (pos < frameLen) {
        uint64_t tag = readVar(pos, frameLen);
        uint32_t f = static_cast<uint32_t>(tag >> 3);
        uint32_t w = static_cast<uint32_t>(tag & 7);
        if (w == 0) {
            (void)readVar(pos, frameLen);
        } else if (w == 1) {
            pos += 8;
        } else if (w == 5) {
            pos += 4;
        } else if (w == 2) {
            uint64_t len = readVar(pos, frameLen);
            size_t end = pos + static_cast<size_t>(len);
            if (f == 1) {
                size_t sp = pos;
                while (sp < end) {
                    uint64_t stag = readVar(sp, end);
                    uint32_t sf = static_cast<uint32_t>(stag >> 3);
                    uint32_t sw = static_cast<uint32_t>(stag & 7);
                    if (sf == 2 && sw == 1) {
                        ids.push_back(ReadU64LE(frame + sp));
                        sp += 8;
                    } else if (sw == 0) {
                        (void)readVar(sp, end);
                    } else if (sw == 1) {
                        sp += 8;
                    } else if (sw == 5) {
                        sp += 4;
                    } else if (sw == 2) {
                        uint64_t sl = readVar(sp, end);
                        sp += static_cast<size_t>(sl);
                    }
                }
            }
            pos = end;
        }
    }
    return ids;
}

void TestSingleShortcut() {
    auto frame = BuildFrame(742, {BuildGamePlayed(0xE1E3ADFD02000000ULL, "Minecraft")});
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(ok);
    assert(summary == "Minecraft");
    auto ids = ExtractGameIds(out.data(), static_cast<uint32_t>(out.size()));
    assert(ids.size() == 1 && ids[0] == 480ULL);
    // Ensure game_extra_info bytes still intact
    std::string outStr(reinterpret_cast<const char*>(out.data()), out.size());
    assert(outStr.find("Minecraft") != std::string::npos);
    std::cout << "[PASS] Case 1: Single non-Steam shortcut (EMsg 742)\n";
}

void TestMixedSteamAndShortcut() {
    auto frame = BuildFrame(5410, {
        BuildGamePlayed(730ULL, "Counter-Strike 2"),
        BuildGamePlayed(0xE1E3ADFD02000000ULL, "Minecraft"),
        BuildGamePlayed(0xAABBCCDD02000000ULL, "原神"),
    });
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(ok);
    assert(summary == "Minecraft, 原神");
    auto ids = ExtractGameIds(out.data(), static_cast<uint32_t>(out.size()));
    assert(ids.size() == 3);
    assert(ids[0] == 730ULL);
    assert(ids[1] == 480ULL);
    assert(ids[2] == 480ULL);
    std::cout << "[PASS] Case 2: Mixed Steam + non-Steam shortcuts (EMsg 5410)\n";
}

void TestRegularSteamGameOnly() {
    auto frame = BuildFrame(742, {BuildGamePlayed(570ULL, "Dota 2")});
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(!ok);
    assert(summary.empty());
    std::cout << "[PASS] Case 3: Regular Steam game untouched\n";
}

void TestEmptyList() {
    auto frame = BuildFrame(742, {});
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(!ok);
    std::cout << "[PASS] Case 4: Empty games_played list untouched\n";
}

void TestEmptyNameShortcut() {
    auto frame = BuildFrame(742, {BuildGamePlayed(0xE1E3ADFD02000000ULL, "")});
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(!ok);
    std::cout << "[PASS] Case 5: Empty-name shortcut skipped\n";
}

void TestUnknownFieldsPreserved() {
    auto frame = BuildFrame(742, {BuildGamePlayed(0xE1E3ADFD02000000ULL, "Minecraft", true)}, true);
    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(ok);
    assert(summary == "Minecraft");
    auto ids = ExtractGameIds(out.data(), static_cast<uint32_t>(out.size()));
    assert(ids.size() == 1 && ids[0] == 480ULL);
    // Verify only the 8 bytes of game_id differed
    size_t diffCount = 0;
    for (size_t i = 0; i < frame.size(); ++i) {
        if (frame[i] != out[i]) ++diffCount;
    }
    assert(diffCount > 0 && diffCount <= 8);
    std::string outStr(reinterpret_cast<const char*>(out.data()), out.size());
    assert(outStr.find("preserve-me") != std::string::npos);
    std::cout << "[PASS] Case 6: Unknown fields preserved (diff bytes=" << diffCount << ")\n";
}

void TestNoDataBlob715AndDescribe() {
    auto frame = BuildFrame(715, {BuildGamePlayed(0xE1E3ADFD02000000ULL, "Minecraft")});
    std::string desc;
    assert(DescribeGamesPlayedFrame(frame.data(), static_cast<uint32_t>(frame.size()), desc));
    assert(desc.find("eMsg=715") != std::string::npos);
    assert(desc.find("0xE1E3ADFD02000000") != std::string::npos);
    assert(desc.find("Minecraft") != std::string::npos);

    std::vector<uint8_t> out(frame.size());
    std::string summary;
    bool ok = RewriteGamesPlayedFrame(
        frame.data(), static_cast<uint32_t>(frame.size()), 480,
        out.data(), static_cast<uint32_t>(out.size()), summary);
    assert(ok);
    assert(summary == "Minecraft");
    auto ids = ExtractGameIds(out.data(), static_cast<uint32_t>(out.size()));
    assert(ids.size() == 1 && ids[0] == 480ULL);
    std::cout << "[PASS] Case 7: EMsg 715 rewrite & describe (" << desc << ")\n";
}

void TestRealTomlParse() {
    static constexpr const char* kTomlFixture = R"TOML(
# MACHINE-GENERATED by tools/resolve_patterns.py - do not hand-edit

[0x82428E37]
name = "BBuildAndAsyncSendFrame"
rva = "0xE31A50"
sig = "48 8B C4 55 48 8D 68 A1 48 81 EC C0 00 00 00 48 89 70 18 49 8B F0 48 89"

[0x836FF9F0]
name = "RecvPkt"
rva = "0x68D2C0"
sig = "48 8B C4 55 48 8D A8 E8 FB FF FF 48 81 EC 10 05 00 00 48 89 58 08 48 8B"
)TOML";
    uint32_t rva = 0;
    std::string sig;
    bool ok = ParseTargetFromToml(kTomlFixture, rva, sig);
    assert(ok);
    assert(rva == 0xE31A50u);
    assert(!sig.empty());
    std::string bytes, mask;
    assert(ParseSignaturePattern(sig, bytes, mask));
    assert(bytes.size() == 24);
    std::cout << "[PASS] Real TOML parse: rva=0x" << std::hex << rva << std::dec
              << ", sig_len=" << bytes.size() << "\n";
}

} // namespace

int main() {
    TestSingleShortcut();
    TestMixedSteamAndShortcut();
    TestRegularSteamGameOnly();
    TestEmptyList();
    TestEmptyNameShortcut();
    TestUnknownFieldsPreserved();
    TestNoDataBlob715AndDescribe();
    TestRealTomlParse();
    std::cout << "ALL REWRITER & TOML TESTS PASSED.\n";
    return 0;
}
