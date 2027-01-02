#include "deskmaster/ipc_protocol.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <thread>

TEST(IpcProtocolTest, FrameEncodeDecodeAndValidation) {
    const deskmaster::ipc::FrameMessage msg{
        .type = deskmaster::ipc::MsgType::Request,
        .requestId = 42,
        .jsonPayload = R"({"method":"core.getRuntimeState"})",
    };

    const auto bytes = deskmaster::ipc::EncodeFrame(msg);
    ASSERT_EQ(bytes.size(), sizeof(deskmaster::ipc::FrameHeader) + msg.jsonPayload.size());

    deskmaster::ipc::FrameHeader hdr{};
    ASSERT_TRUE(deskmaster::ipc::DecodeHeader(bytes.data(), bytes.size(), hdr));
    EXPECT_EQ(hdr.magic, deskmaster::ipc::kFrameMagic);
    EXPECT_EQ(hdr.version, deskmaster::ipc::kProtocolVersion);
    EXPECT_EQ(hdr.msgType, static_cast<uint8_t>(deskmaster::ipc::MsgType::Request));
    EXPECT_EQ(hdr.requestId, 42u);
    EXPECT_EQ(hdr.payloadLength, msg.jsonPayload.size());

    // Corrupt magic must fail decode
    auto badBytes = bytes;
    badBytes[0] = 0x00;
    EXPECT_FALSE(deskmaster::ipc::DecodeHeader(badBytes.data(), badBytes.size(), hdr));
}

TEST(IpcProtocolTest, SecureNamedPipeRoundTrip) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::wstring pipeName = deskmaster::ipc::BuildDefaultPipeName(L"ut_" + std::to_wstring(ts));

    deskmaster::ipc::IpcPipeServer server(
        pipeName,
        [](const std::string& reqJson, const deskmaster::ipc::ClientContext& ctx) -> std::string {
            const auto req = nlohmann::json::parse(reqJson);
            return nlohmann::json{
                {"ok", true},
                {"echoMethod", req.value("method", "")},
                {"clientPid", ctx.clientPid},
            }
                .dump();
        });

    ASSERT_TRUE(server.Start());
    // Give listener thread a brief moment to post ConnectNamedPipe
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    deskmaster::ipc::IpcPipeClient client(pipeName);
    const auto respOpt = client.SendRequest(R"({"method":"core.getRuntimeState"})", 7);
    ASSERT_TRUE(respOpt.has_value());

    const auto resp = nlohmann::json::parse(*respOpt);
    EXPECT_TRUE(resp.at("ok").get<bool>());
    EXPECT_EQ(resp.at("echoMethod").get<std::string>(), "core.getRuntimeState");
    EXPECT_GT(resp.at("clientPid").get<uint32_t>(), 0u);

    server.Stop();
}

TEST(IpcProtocolTest, HandlerErrorsAreValidJsonAndDoNotTerminateServer) {
    using namespace deskmaster::ipc;
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto pipe = BuildDefaultPipeName(L"errors_" + std::to_wstring(ts));
    IpcPipeServer server(pipe, [](const auto& req, const ClientContext&) -> std::string {
        if (req == "large") {
            return std::string(kMaxPayloadBytes + 1, 'a');
        }
        if (req == "fail") {
            throw std::runtime_error("invalid \"file\"\nC:\\temp");
        }
        return R"({"ok":true})";
    });
    ASSERT_TRUE(server.Start());
    IpcPipeClient client(pipe);
    auto request = [&](const std::string& body) {
        for (int i = 0; i < 50; ++i) {
            if (const auto result = client.SendRequest(body, 44)) {
                return nlohmann::json::parse(*result);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return nlohmann::json{};
    };
    EXPECT_EQ(request("fail")["error"], "invalid \"file\"\nC:\\temp");
    EXPECT_EQ(request("large")["error"], "response_too_large");
    EXPECT_EQ(request("ok")["ok"], true);
    server.Stop();
}
