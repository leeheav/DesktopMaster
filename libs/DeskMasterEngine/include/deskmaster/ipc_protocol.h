#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deskmaster::ipc {

inline constexpr uint16_t kFrameMagic = 0x444D;  // "DM"
inline constexpr uint8_t kProtocolVersion = 1;
inline constexpr uint32_t kMaxPayloadBytes = 4u * 1024u * 1024u;  // 4 MB

enum class MsgType : uint8_t {
    Request = 1,
    Response = 2,
    Event = 3,
    Cancel = 4,
};

#pragma pack(push, 1)
struct FrameHeader {
    uint16_t magic = kFrameMagic;
    uint8_t version = kProtocolVersion;
    uint8_t msgType = static_cast<uint8_t>(MsgType::Request);
    uint32_t requestId = 0;
    uint32_t payloadLength = 0;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 12, "IPC FrameHeader must be exactly 12 bytes.");

struct FrameMessage {
    MsgType type = MsgType::Request;
    uint32_t requestId = 0;
    std::string jsonPayload;
};

[[nodiscard]] std::vector<uint8_t> EncodeFrame(const FrameMessage& msg);
[[nodiscard]] bool DecodeHeader(const uint8_t* data, size_t size, FrameHeader& outHeader) noexcept;

// Builds a per-user, per-session local pipe name: \\.\pipe\DeskMaster_IPC_v1_<SessionId>_<SidHash>
[[nodiscard]] std::wstring BuildDefaultPipeName(const std::wstring& extraSuffix = {});

// Returns the current user's SID string (e.g. "S-1-5-21-...") for ACL binding.
[[nodiscard]] std::wstring GetCurrentUserSidString();

struct ClientContext {
    uint32_t clientPid = 0;
    std::wstring clientImagePath;
};

using RequestHandler = std::function<std::string(const std::string& requestJson, const ClientContext& client)>;

class IpcPipeServer {
public:
    IpcPipeServer(std::wstring pipeName, RequestHandler handler);
    ~IpcPipeServer();

    IpcPipeServer(const IpcPipeServer&) = delete;
    IpcPipeServer& operator=(const IpcPipeServer&) = delete;

    [[nodiscard]] bool Start();
    void Stop();

    [[nodiscard]] const std::wstring& GetPipeName() const noexcept { return m_pipeName; }

private:
    struct Impl;
    std::wstring m_pipeName;
    std::unique_ptr<Impl> m_impl;
};

class IpcPipeClient {
public:
    explicit IpcPipeClient(std::wstring pipeName);

    [[nodiscard]] std::optional<std::string> SendRequest(
        const std::string& requestJson,
        uint32_t requestId = 1,
        uint32_t timeoutMs = 3000) const;

private:
    std::wstring m_pipeName;
};

}  // namespace deskmaster::ipc
