/*
    Regression tests for the Management API of indi_alpaca_server.

    GET /management/v1/description must return an AlpacaDescriptionResponse whose Value is an object with the
    string members ServerName, Manufacturer, ManufacturerVersion and Location (ASCOM Alpaca Management API,
    https://ascom-standards.org/api/?urls.primaryName=ASCOM+Alpaca+Management+API). The server returned the
    plain string "INDI Alpaca Server" as Value, so Alpaca discovery clients (ASCOM Conform Universal, NINA,
    SharpCap) dropped the server after discovery (issue #2517).

    The requests are passed to the device manager directly; no socket is opened.

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <httplib.h>
#ifdef _USE_SYSTEM_JSONLIB
#include <nlohmann/json.hpp>
#else
#include <indijson.hpp>
#endif

#include "indiapi.h"
#include "indilogger.h"
#include "drivers/alpaca/device_manager.h"

namespace
{

nlohmann::json managementRequest(const std::string &endpoint, int clientTransactionID)
{
    httplib::Request req;
    req.method = "GET";
    req.path = "/management/" + endpoint;
    req.params.emplace("ClientID", "1");
    req.params.emplace("ClientTransactionID", std::to_string(clientTransactionID));

    httplib::Response res;
    DeviceManager::getInstance()->handleAlpacaRequest(req, res);

    EXPECT_EQ(res.status, -1) << "the handler set an HTTP error status for " << req.path;
    EXPECT_EQ(res.get_header_value("Content-Type"), "application/json");
    return nlohmann::json::parse(res.body);
}

}

TEST(AlpacaServerManagement, DescriptionValueIsAnObject)
{
    const nlohmann::json response = managementRequest("v1/description", 7);

    ASSERT_TRUE(response.contains("Value"));
    const nlohmann::json &value = response["Value"];
    ASSERT_TRUE(value.is_object()) << "Value must be an object, got: " << value.dump();

    const std::vector<std::string> members = {"ServerName", "Manufacturer", "ManufacturerVersion", "Location"};
    for (const auto &member : members)
    {
        ASSERT_TRUE(value.contains(member)) << "missing " << member << " in " << value.dump();
        EXPECT_TRUE(value[member].is_string()) << member << " must be a string in " << value.dump();
    }
    EXPECT_EQ(value["ServerName"], "INDI Alpaca Server");
    EXPECT_EQ(value["Manufacturer"], "INDI");
    EXPECT_EQ(value["ManufacturerVersion"], INDI_VERSION);

    EXPECT_EQ(response["ClientTransactionID"], 7);
    EXPECT_EQ(response["ErrorNumber"], 0);
    EXPECT_EQ(response["ErrorMessage"], "");
}

TEST(AlpacaServerManagement, ApiVersionsUnchanged)
{
    const nlohmann::json response = managementRequest("apiversions", 8);

    EXPECT_EQ(response["Value"], nlohmann::json::array({1}));
    EXPECT_EQ(response["ClientTransactionID"], 8);
    EXPECT_EQ(response["ErrorNumber"], 0);
}

TEST(AlpacaServerManagement, ConfiguredDevicesIsAnArray)
{
    const nlohmann::json response = managementRequest("v1/configureddevices", 9);

    EXPECT_TRUE(response["Value"].is_array()) << response.dump();
    EXPECT_EQ(response["ClientTransactionID"], 9);
    EXPECT_EQ(response["ErrorNumber"], 0);
}

int main(int argc, char **argv)
{
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
