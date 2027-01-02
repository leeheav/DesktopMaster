#include "deskmaster/ipc_protocol.h"

#include <windows.h>
#include <sddl.h>
#include <wil/resource.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace deskmaster::ipc {

namespace {

uint64_t Fnv1a64(const std::wstring& s) noexcept {
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : s) {
        hash ^= static_cast<uint64_t>(ch);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::wstring QueryProcessImagePath(DWORD pid) {
    wil::unique_handle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!proc) {
        return {};
    }
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (QueryFullProcessImageNameW(proc.get(), 0, buf, &len) && len > 0) {
        return std::wstring(buf, len);
    }
    return {};
}

// CancelIoEx only requests cancellation. Keep the OVERLAPPED and its buffer alive
// until Windows reports completion, including when the operation won the race.
void CancelAndDrain(HANDLE pipe, OVERLAPPED& ov) {
    CancelIoEx(pipe, &ov);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, &ov, &ignored, TRUE);
}

bool ReadExactOverlapped(HANDLE pipe, uint8_t* dst, size_t count, HANDLE stopEvent) {
    size_t totalRead = 0;
    wil::unique_event ioEvent;
    ioEvent.create(wil::EventOptions::ManualReset);

    while (totalRead < count) {
        ResetEvent(ioEvent.get());
        OVERLAPPED ov{};
        ov.hEvent = ioEvent.get();

        DWORD bytesRead = 0;
        const DWORD remaining = static_cast<DWORD>(count - totalRead);
        const BOOL ok = ReadFile(pipe, dst + totalRead, remaining, &bytesRead, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {stopEvent, ioEvent.get()};
                const DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (waitRes != WAIT_OBJECT_0 + 1) {
                    CancelAndDrain(pipe, ov);
                    return false;
                }
                if (!GetOverlappedResult(pipe, &ov, &bytesRead, FALSE)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (bytesRead == 0) {
            return false;
        }
        totalRead += bytesRead;
    }
    return true;
}

bool WriteExactOverlapped(HANDLE pipe, const uint8_t* src, size_t count, HANDLE stopEvent) {
    size_t totalWritten = 0;
    wil::unique_event ioEvent;
    ioEvent.create(wil::EventOptions::ManualReset);

    while (totalWritten < count) {
        ResetEvent(ioEvent.get());
        OVERLAPPED ov{};
        ov.hEvent = ioEvent.get();

        DWORD bytesWritten = 0;
        const DWORD remaining = static_cast<DWORD>(count - totalWritten);
        const BOOL ok = WriteFile(pipe, src + totalWritten, remaining, &bytesWritten, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {stopEvent, ioEvent.get()};
                const DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (waitRes != WAIT_OBJECT_0 + 1) {
                    CancelAndDrain(pipe, ov);
                    return false;
                }
                if (!GetOverlappedResult(pipe, &ov, &bytesWritten, FALSE)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (bytesWritten == 0) {
            return false;
        }
        totalWritten += bytesWritten;
    }
    return true;
}

bool ReadExactSync(HANDLE pipe, uint8_t* dst, size_t count) {
    size_t totalRead = 0;
    while (totalRead < count) {
        DWORD bytesRead = 0;
        const DWORD remaining = static_cast<DWORD>(count - totalRead);
        if (!ReadFile(pipe, dst + totalRead, remaining, &bytesRead, nullptr) || bytesRead == 0) {
            return false;
        }
        totalRead += bytesRead;
    }
    return true;
}

bool WriteExactSync(HANDLE pipe, const uint8_t* src, size_t count) {
    size_t totalWritten = 0;
    while (totalWritten < count) {
        DWORD bytesWritten = 0;
        const DWORD remaining = static_cast<DWORD>(count - totalWritten);
        if (!WriteFile(pipe, src + totalWritten, remaining, &bytesWritten, nullptr)) {
            return false;
        }
        if (bytesWritten == 0) {
            return false;
        }
        totalWritten += bytesWritten;
    }
    return true;
}

}  // namespace

std::vector<uint8_t> EncodeFrame(const FrameMessage& msg) {
    if (msg.jsonPayload.size() > kMaxPayloadBytes) {
        throw std::invalid_argument("IPC payload exceeds 4 MB limit.");
    }
    FrameHeader hdr{};
    hdr.magic = kFrameMagic;
    hdr.version = kProtocolVersion;
    hdr.msgType = static_cast<uint8_t>(msg.type);
    hdr.requestId = msg.requestId;
    hdr.payloadLength = static_cast<uint32_t>(msg.jsonPayload.size());

    std::vector<uint8_t> out(sizeof(FrameHeader) + msg.jsonPayload.size());
    std::memcpy(out.data(), &hdr, sizeof(FrameHeader));
    if (!msg.jsonPayload.empty()) {
        std::memcpy(out.data() + sizeof(FrameHeader), msg.jsonPayload.data(), msg.jsonPayload.size());
    }
    return out;
}

bool DecodeHeader(const uint8_t* data, size_t size, FrameHeader& outHeader) noexcept {
    if (data == nullptr || size < sizeof(FrameHeader)) {
        return false;
    }
    FrameHeader hdr{};
    std::memcpy(&hdr, data, sizeof(FrameHeader));
    if (hdr.magic != kFrameMagic || hdr.version != kProtocolVersion) {
        return false;
    }
    if (hdr.payloadLength > kMaxPayloadBytes) {
        return false;
    }
    if (hdr.msgType < static_cast<uint8_t>(MsgType::Request) ||
        hdr.msgType > static_cast<uint8_t>(MsgType::Cancel)) {
        return false;
    }
    outHeader = hdr;
    return true;
}

std::wstring GetCurrentUserSidString() {
    wil::unique_handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }

    DWORD needed = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        return {};
    }

    std::vector<uint8_t> buffer(needed);
    if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), needed, &needed)) {
        return {};
    }

    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sidStr) || sidStr == nullptr) {
        return {};
    }
    auto freeSid = wil::scope_exit([&] { LocalFree(sidStr); });
    return std::wstring(sidStr);
}

std::wstring BuildDefaultPipeName(const std::wstring& extraSuffix) {
    DWORD sessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
    const std::wstring sid = GetCurrentUserSidString();
    const uint64_t sidHash = Fnv1a64(sid.empty() ? L"default" : sid);

    std::wostringstream oss;
    oss << L"\\\\.\\pipe\\DeskMaster_IPC_v1_" << sessionId << L"_" << std::hex << std::setw(16) << std::setfill(L'0')
        << sidHash;
    if (!extraSuffix.empty()) {
        oss << L"_" << extraSuffix;
    }
    return oss.str();
}

struct IpcPipeServer::Impl {
    std::wstring pipeName;
    RequestHandler handler;
    wil::unique_event stopEvent;
    std::thread workerThread;
    std::atomic<bool> running{false};

    wil::unique_handle CreateSecurePipeInstance() const {
        const std::wstring userSid = GetCurrentUserSidString();
        const std::wstring sddl = userSid.empty()
            ? L"D:(A;;GA;;;SY)(A;;GA;;;BA)"
            : (L"D:(A;;GA;;;SY)(A;;GA;;;" + userSid + L")");

        PSECURITY_DESCRIPTOR rawSd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &rawSd, nullptr)) {
            return {};
        }
        auto freeSd = wil::scope_exit([&] { LocalFree(rawSd); });

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = rawSd;
        sa.bInheritHandle = FALSE;

        constexpr DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
        constexpr DWORD pipeMode =
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;

        wil::unique_handle hPipe(CreateNamedPipeW(
            pipeName.c_str(),
            openMode,
            pipeMode,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            &sa));
        if (hPipe.get() == INVALID_HANDLE_VALUE) {
            hPipe.release();
            return {};
        }
        return hPipe;
    }

    void ServeConnection(HANDLE hPipe) const {
        ClientContext ctx{};
        ULONG clientPid = 0;
        if (GetNamedPipeClientProcessId(hPipe, &clientPid)) {
            ctx.clientPid = clientPid;
            ctx.clientImagePath = QueryProcessImagePath(clientPid);
        }

        while (WaitForSingleObject(stopEvent.get(), 0) != WAIT_OBJECT_0) {
            uint8_t headerBuf[sizeof(FrameHeader)]{};
            if (!ReadExactOverlapped(hPipe, headerBuf, sizeof(headerBuf), stopEvent.get())) {
                break;
            }

            FrameHeader hdr{};
            if (!DecodeHeader(headerBuf, sizeof(headerBuf), hdr) ||
                hdr.msgType != static_cast<uint8_t>(MsgType::Request)) {
                break;
            }

            std::string payload(hdr.payloadLength, '\0');
            if (hdr.payloadLength > 0) {
                if (!ReadExactOverlapped(
                        hPipe,
                        reinterpret_cast<uint8_t*>(payload.data()),
                        hdr.payloadLength,
                        stopEvent.get())) {
                    break;
                }
            }

            std::string responseJson;
            try {
                responseJson = handler ? handler(payload, ctx) : R"({"ok":false,"error":"no_handler"})";
            } catch (const std::exception& ex) {
                responseJson = nlohmann::json{{"ok", false}, {"error", ex.what()}}
                    .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            } catch (...) {
                responseJson = R"({"ok":false,"error":"internal_error"})";
            }

            if (responseJson.size() > kMaxPayloadBytes) {
                responseJson = R"({"ok":false,"error":"response_too_large"})";
            }
            const auto encoded = EncodeFrame(FrameMessage{
                .type = MsgType::Response,
                .requestId = hdr.requestId,
                .jsonPayload = std::move(responseJson),
            });
            if (!WriteExactOverlapped(hPipe, encoded.data(), encoded.size(), stopEvent.get())) {
                break;
            }
        }
    }

    void RunLoop() {
        wil::unique_event connectEvent;
        connectEvent.create(wil::EventOptions::ManualReset);

        while (running.load()) {
            auto hPipe = CreateSecurePipeInstance();
            if (!hPipe) {
                WaitForSingleObject(stopEvent.get(), 100);
                continue;
            }

            ResetEvent(connectEvent.get());
            OVERLAPPED ov{};
            ov.hEvent = connectEvent.get();

            bool connected = false;
            if (ConnectNamedPipe(hPipe.get(), &ov)) {
                connected = true;
            } else {
                const DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (err == ERROR_IO_PENDING) {
                    // Pure kernel block: 0.00% CPU while idle
                    HANDLE waits[2] = {stopEvent.get(), connectEvent.get()};
                    const DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (waitRes != WAIT_OBJECT_0 + 1) {
                        CancelAndDrain(hPipe.get(), ov);
                        break;
                    }
                    DWORD dummy = 0;
                    if (GetOverlappedResult(hPipe.get(), &ov, &dummy, FALSE)) {
                        connected = true;
                    }
                }
            }

            if (connected && running.load()) {
                ServeConnection(hPipe.get());
                // Closing the instance releases the connection without blocking on a client flush.
            }
        }
    }
};

IpcPipeServer::IpcPipeServer(std::wstring pipeName, RequestHandler handler)
    : m_pipeName(std::move(pipeName)), m_impl(std::make_unique<Impl>()) {
    m_impl->pipeName = m_pipeName;
    m_impl->handler = std::move(handler);
}

IpcPipeServer::~IpcPipeServer() {
    Stop();
}

bool IpcPipeServer::Start() {
    if (m_impl->running.load()) {
        return true;
    }
    m_impl->stopEvent.create(wil::EventOptions::ManualReset);
    m_impl->running.store(true);
    m_impl->workerThread = std::thread([this] { m_impl->RunLoop(); });
    return true;
}

void IpcPipeServer::Stop() {
    if (!m_impl || !m_impl->running.exchange(false)) {
        return;
    }
    if (m_impl->stopEvent) {
        m_impl->stopEvent.SetEvent();
    }
    if (m_impl->workerThread.joinable()) {
        m_impl->workerThread.join();
    }
}

IpcPipeClient::IpcPipeClient(std::wstring pipeName) : m_pipeName(std::move(pipeName)) {}

std::optional<std::string> IpcPipeClient::SendRequest(
    const std::string& requestJson,
    uint32_t requestId,
    uint32_t timeoutMs) const {
    wil::unique_hfile hPipe;
    for (int attempt = 0; attempt < 2; ++attempt) {
        HANDLE raw = CreateFileW(
            m_pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (raw != INVALID_HANDLE_VALUE) {
            hPipe.reset(raw);
            break;
        }
        if (GetLastError() == ERROR_PIPE_BUSY) {
            if (!WaitNamedPipeW(m_pipeName.c_str(), timeoutMs)) {
                return std::nullopt;
            }
        } else {
            return std::nullopt;
        }
    }

    if (!hPipe) {
        return std::nullopt;
    }

    const auto encoded = EncodeFrame(FrameMessage{
        .type = MsgType::Request,
        .requestId = requestId,
        .jsonPayload = requestJson,
    });
    if (!WriteExactSync(hPipe.get(), encoded.data(), encoded.size())) {
        return std::nullopt;
    }

    uint8_t headerBuf[sizeof(FrameHeader)]{};
    if (!ReadExactSync(hPipe.get(), headerBuf, sizeof(headerBuf))) {
        return std::nullopt;
    }

    FrameHeader hdr{};
    if (!DecodeHeader(headerBuf, sizeof(headerBuf), hdr) ||
        hdr.msgType != static_cast<uint8_t>(MsgType::Response) || hdr.requestId != requestId) {
        return std::nullopt;
    }

    std::string response(hdr.payloadLength, '\0');
    if (hdr.payloadLength > 0) {
        if (!ReadExactSync(hPipe.get(), reinterpret_cast<uint8_t*>(response.data()), hdr.payloadLength)) {
            return std::nullopt;
        }
    }
    return response;
}

}  // namespace deskmaster::ipc
