#include "deskmaster/engine_capi.h"
#include "deskmaster/engine_version.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <array>
#include <string>

TEST(DeskMasterEngineSmoke, CppVersionMetadataIsValid) {
    const auto info = deskmaster::engine::GetVersionInfo();
    EXPECT_EQ(info.major, 1u);
    EXPECT_EQ(info.minor, 0u);
    EXPECT_EQ(info.patch, 0u);
    EXPECT_EQ(info.apiVersion, 1u);
    EXPECT_EQ(info.versionString, "1.0.0");
}

TEST(DeskMasterEngineSmoke, CApiVersionAndErrorHandling) {
    EXPECT_EQ(dm_engine_get_api_version(), 1u);

    std::array<char, 2> tinyBuf{};
    EXPECT_EQ(dm_engine_get_version_string(tinyBuf.data(), static_cast<uint32_t>(tinyBuf.size())),
              DM_ERR_BUFFER_TOO_SMALL);

    std::array<char, 128> errBuf{};
    EXPECT_EQ(dm_engine_get_last_error(errBuf.data(), static_cast<uint32_t>(errBuf.size())), DM_OK);
    EXPECT_FALSE(std::string(errBuf.data()).empty());

    std::array<char, 32> verBuf{};
    EXPECT_EQ(dm_engine_get_version_string(verBuf.data(), static_cast<uint32_t>(verBuf.size())), DM_OK);
    EXPECT_STREQ(verBuf.data(), "1.0.0");
}

TEST(DeskMasterEngineSmoke, SelfCheckVerifiesWilSqliteAndJson) {
    std::array<char, 256> summary{};
    ASSERT_EQ(dm_engine_self_check(summary.data(), static_cast<uint32_t>(summary.size())), DM_OK);

    const auto parsed = nlohmann::json::parse(summary.data());
    EXPECT_EQ(parsed.at("engine").get<std::string>(), "1.0.0");
    EXPECT_EQ(parsed.at("apiVersion").get<uint32_t>(), 1u);
    EXPECT_EQ(parsed.at("status").get<std::string>(), "ok");
    EXPECT_FALSE(parsed.at("sqliteVersion").get<std::string>().empty());
}
