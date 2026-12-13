#include <test/jtx/Env.h>
#include <test/jtx/TrustedPublisherServer.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/BasicApp.h>
#include <xrpld/app/misc/ValidatorKeys.h>
#include <xrpld/app/misc/ValidatorSite.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class ValidatorRPC_test : public beast::unit_test::Suite
{
    using Validator = TrustedPublisherServer::Validator;

public:
    void
    testPrivileges()
    {
        using namespace test::jtx;

        for (bool const isAdmin : {true, false})
        {
            for (std::string const cmd : {"validators", "validator_list_sites"})
            {
                Env env{*this, isAdmin ? envconfig() : envconfig(noAdmin)};
                env.setRetries(isAdmin ? 5 : 0);
                auto const jrr = env.rpc(cmd)[jss::result];
                if (isAdmin)
                {
                    BEAST_EXPECT(!jrr.isMember(jss::error));
                    BEAST_EXPECT(jrr[jss::status] == "success");
                }
                else
                {
                    // The current HTTP/S ServerHandler returns an HTTP 403
                    // error code here rather than a noPermission JSON error.
                    // The JSONRPCClient just eats that error and returns null
                    // result.
                    BEAST_EXPECT(jrr.isNull());
                }
            }

            {
                Env env{*this, isAdmin ? envconfig() : envconfig(noAdmin)};
                auto const jrr = env.rpc("server_info")[jss::result];
                BEAST_EXPECT(jrr[jss::status] == "success");
                BEAST_EXPECT(jrr[jss::info].isMember(jss::validator_list) == isAdmin);
            }

            {
                Env env{*this, isAdmin ? envconfig() : envconfig(noAdmin)};
                auto const jrr = env.rpc("server_state")[jss::result];
                BEAST_EXPECT(jrr[jss::status] == "success");
                BEAST_EXPECT(jrr[jss::state].isMember(jss::validator_list_expires) == isAdmin);
            }
        }
    }

    void
    testStaticUNL()
    {
        using namespace test::jtx;

        std::set<std::string> const keys = {
            "n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7",
            "n9MD5h24qrQqiyBC8aeqqCWvpiBiYQ3jxSr91uiDvmrkyHRdYLUj",
        };
        Env env{
            *this,
            envconfig([&keys](std::unique_ptr<Config> cfg) {
                for (auto const& key : keys)
                    cfg->section(Sections::kValidators).append(key);
                return cfg;
            }),
        };

        // Server info reports maximum expiration since not dynamic
        {
            auto const jrr = env.rpc("server_info")[jss::result];
            BEAST_EXPECT(jrr[jss::info][jss::validator_list][jss::expiration] == "never");
        }
        {
            auto const jrr = env.rpc("server_state")[jss::result];
            BEAST_EXPECT(
                jrr[jss::state][jss::validator_list_expires].asUInt() ==
                NetClock::time_point::max().time_since_epoch().count());
        }
        // All our keys are in the response
        {
            auto const jrr = env.rpc("validators")[jss::result];
            BEAST_EXPECT(jrr[jss::validator_list][jss::expiration] == "never");
            BEAST_EXPECT(jrr[jss::validation_quorum].asUInt() == keys.size());
            BEAST_EXPECT(jrr[jss::trusted_validator_keys].size() == keys.size());
            BEAST_EXPECT(jrr[jss::publisher_lists].size() == 0);
            BEAST_EXPECT(jrr[jss::local_static_keys].size() == keys.size());
            for (auto const& jKey : jrr[jss::local_static_keys])
            {
                BEAST_EXPECT(keys.count(jKey.asString()) == 1);
            }
            BEAST_EXPECT(jrr[jss::signing_keys].size() == 0);
        }
        // No validator sites configured
        {
            auto const jrr = env.rpc("validator_list_sites")[jss::result];
            BEAST_EXPECT(jrr[jss::validator_sites].size() == 0);
        }
        // Negative UNL empty
        {
            auto const jrr = env.rpc("validators")[jss::result];
            BEAST_EXPECT(jrr[jss::NegativeUNL].isNull());
        }
        // Negative UNL update
        {
            HashSet<PublicKey> disabledKeys;
            auto const k1 = randomKeyPair(KeyType::Dilithium).first;
            auto const k2 = randomKeyPair(KeyType::Dilithium).first;
            disabledKeys.insert(k1);
            disabledKeys.insert(k2);
            env.app().getValidators().setNegativeUNL(disabledKeys);

            auto const jrr = env.rpc("validators")[jss::result];
            auto& jrrnUnl = jrr[jss::NegativeUNL];
            auto const jrrnUnlSize = jrrnUnl.size();
            BEAST_EXPECT(jrrnUnlSize == 2);
            for (std::uint32_t x = 0; x < jrrnUnlSize; ++x)
            {
                auto parsedKey =
                    parseBase58<PublicKey>(TokenType::NodePublic, jrrnUnl[x].asString());
                BEAST_EXPECT(parsedKey);
                if (parsedKey)
                    BEAST_EXPECT(disabledKeys.contains(*parsedKey));
            }

            disabledKeys.clear();
            env.app().getValidators().setNegativeUNL(disabledKeys);
            auto const jrrUpdated = env.rpc("validators")[jss::result];
            BEAST_EXPECT(jrrUpdated[jss::NegativeUNL].isNull());
        }
    }

    void
    testDynamicUNL()
    {
        using namespace test::jtx;

        auto const toStr = [](PublicKey const& publicKey) {
            return toBase58(TokenType::NodePublic, publicKey);
        };

        // Validator keys that will be in the published list
        std::vector<Validator> const validators = {
            TrustedPublisherServer::randomValidator(),
            TrustedPublisherServer::randomValidator(),
        };
        std::set<std::string> expectedKeys;
        for (auto const& val : validators)
            expectedKeys.insert(toStr(val.masterPublic));

        // Manage single-thread io_context for server.
        BasicApp worker{1};
        using namespace std::chrono_literals;
        NetClock::time_point const validUntil{3600s};
        NetClock::time_point const validFrom2{validUntil - 60s};
        NetClock::time_point const validUntil2{validFrom2 + 3600s};
        auto server = makeTrustedPublisherServer(
            worker.getIoContext(),
            validators,
            validUntil,
            {{validFrom2, validUntil2}},
            false,
            1,
            false);

        //----------------------------------------------------------------------
        // Publisher list site unavailable v1
        {
            // Publisher site information
            using namespace std::string_literals;
            std::string siteURI = "http://"s + getEnvLocalhostAddr() + ":1234/validators";

            Env env{
                *this,
                envconfig([&](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListSites).append(siteURI);
                    cfg->section(Sections::kValidatorListKeys)
                        .append(strHex(server->publisherPublic()));
                    return cfg;
                }),
            };

            env.app().getValidatorSites().start();
            env.app().getValidatorSites().join();

            {
                auto const jrr = env.rpc("server_info")[jss::result];
                BEAST_EXPECT(jrr[jss::info][jss::validator_list][jss::expiration] == "unknown");
            }
            {
                auto const jrr = env.rpc("server_state")[jss::result];
                BEAST_EXPECT(jrr[jss::state][jss::validator_list_expires].asInt() == 0);
            }
            {
                auto const jrr = env.rpc("validators")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::validation_quorum].asUInt() ==
                    std::numeric_limits<std::uint32_t>::max());
                BEAST_EXPECT(jrr[jss::local_static_keys].size() == 0);
                BEAST_EXPECT(jrr[jss::trusted_validator_keys].size() == 0);
                BEAST_EXPECT(jrr[jss::validator_list][jss::expiration] == "unknown");

                if (BEAST_EXPECT(jrr[jss::publisher_lists].size() == 1))
                {
                    auto jp = jrr[jss::publisher_lists][0u];
                    BEAST_EXPECT(jp[jss::available] == false);
                    BEAST_EXPECT(jp[jss::list].size() == 0);
                    BEAST_EXPECT(!jp.isMember(jss::seq));
                    BEAST_EXPECT(!jp.isMember(jss::expiration));
                    BEAST_EXPECT(!jp.isMember(jss::version));
                    BEAST_EXPECT(jp[jss::pubkey_publisher] == strHex(server->publisherPublic()));
                }
                BEAST_EXPECT(jrr[jss::signing_keys].size() == 0);
            }
            {
                auto const jrr = env.rpc("validator_list_sites")[jss::result];
                if (BEAST_EXPECT(jrr[jss::validator_sites].size() == 1))
                {
                    auto js = jrr[jss::validator_sites][0u];
                    BEAST_EXPECT(js[jss::refresh_interval_min].asUInt() == 5);
                    BEAST_EXPECT(js[jss::uri] == siteURI);
                    BEAST_EXPECT(js.isMember(jss::last_refresh_time));
                    BEAST_EXPECT(js[jss::last_refresh_status] == "invalid");
                }
            }
        }
        // Publisher list site unavailable v2
        {
            // Publisher site information
            using namespace std::string_literals;
            std::string siteURI = "http://"s + getEnvLocalhostAddr() + ":1234/validators2";

            Env env{
                *this,
                envconfig([&](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListSites).append(siteURI);
                    cfg->section(Sections::kValidatorListKeys)
                        .append(strHex(server->publisherPublic()));
                    return cfg;
                }),
            };

            env.app().getValidatorSites().start();
            env.app().getValidatorSites().join();

            {
                auto const jrr = env.rpc("server_info")[jss::result];
                BEAST_EXPECT(jrr[jss::info][jss::validator_list][jss::expiration] == "unknown");
            }
            {
                auto const jrr = env.rpc("server_state")[jss::result];
                BEAST_EXPECT(jrr[jss::state][jss::validator_list_expires].asInt() == 0);
            }
            {
                auto const jrr = env.rpc("validators")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::validation_quorum].asUInt() ==
                    std::numeric_limits<std::uint32_t>::max());
                BEAST_EXPECT(jrr[jss::local_static_keys].size() == 0);
                BEAST_EXPECT(jrr[jss::trusted_validator_keys].size() == 0);
                BEAST_EXPECT(jrr[jss::validator_list][jss::expiration] == "unknown");

                if (BEAST_EXPECT(jrr[jss::publisher_lists].size() == 1))
                {
                    auto jp = jrr[jss::publisher_lists][0u];
                    BEAST_EXPECT(jp[jss::available] == false);
                    BEAST_EXPECT(jp[jss::list].size() == 0);
                    BEAST_EXPECT(!jp.isMember(jss::seq));
                    BEAST_EXPECT(!jp.isMember(jss::expiration));
                    BEAST_EXPECT(!jp.isMember(jss::version));
                    BEAST_EXPECT(jp[jss::pubkey_publisher] == strHex(server->publisherPublic()));
                }
                BEAST_EXPECT(jrr[jss::signing_keys].size() == 0);
            }
            {
                auto const jrr = env.rpc("validator_list_sites")[jss::result];
                if (BEAST_EXPECT(jrr[jss::validator_sites].size() == 1))
                {
                    auto js = jrr[jss::validator_sites][0u];
                    BEAST_EXPECT(js[jss::refresh_interval_min].asUInt() == 5);
                    BEAST_EXPECT(js[jss::uri] == siteURI);
                    BEAST_EXPECT(js.isMember(jss::last_refresh_time));
                    BEAST_EXPECT(js[jss::last_refresh_status] == "invalid");
                }
            }
        }
        //----------------------------------------------------------------------
        // Publisher list site available
        server->start();
        // Publisher list site available v1
        {
            std::stringstream uri;
            uri << "http://" << server->localEndpoint() << "/validators";
            auto siteURI = uri.str();

            Env env{
                *this,
                envconfig([&](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListSites).append(siteURI);
                    cfg->section(Sections::kValidatorListKeys)
                        .append(strHex(server->publisherPublic()));
                    return cfg;
                }),
            };

            env.app().getValidatorSites().start();
            env.app().getValidatorSites().join();
            HashSet<NodeID> startKeys;
            for (auto const& val : validators)
                startKeys.insert(calcNodeID(val.masterPublic));

            env.app().getValidators().updateTrusted(
                startKeys,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            {
                auto const jrr = env.rpc("server_info")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::info][jss::validator_list][jss::expiration] == to_string(validUntil));
            }
            {
                auto const jrr = env.rpc("server_state")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::state][jss::validator_list_expires].asUInt() ==
                    validUntil.time_since_epoch().count());
            }
            {
                auto const jrr = env.rpc("validators")[jss::result];
                BEAST_EXPECT(jrr[jss::validation_quorum].asUInt() == 2);
                BEAST_EXPECT(jrr[jss::validator_list][jss::expiration] == to_string(validUntil));
                BEAST_EXPECT(jrr[jss::local_static_keys].size() == 0);

                BEAST_EXPECT(jrr[jss::trusted_validator_keys].size() == expectedKeys.size());
                for (auto const& jKey : jrr[jss::trusted_validator_keys])
                {
                    BEAST_EXPECT(expectedKeys.count(jKey.asString()) == 1);
                }

                if (BEAST_EXPECT(jrr[jss::publisher_lists].size() == 1))
                {
                    auto jp = jrr[jss::publisher_lists][0u];
                    BEAST_EXPECT(jp[jss::available] == true);
                    if (BEAST_EXPECT(jp[jss::list].size() == 2))
                    {
                        // check entries
                        std::set<std::string> foundKeys;
                        for (auto const& k : jp[jss::list])
                        {
                            foundKeys.insert(k.asString());
                        }
                        BEAST_EXPECT(foundKeys == expectedKeys);
                    }
                    BEAST_EXPECT(jp[jss::seq].asUInt() == 1);
                    BEAST_EXPECT(jp[jss::pubkey_publisher] == strHex(server->publisherPublic()));
                    BEAST_EXPECT(jp[jss::expiration] == to_string(validUntil));
                    BEAST_EXPECT(jp[jss::version] == 1);
                }
                auto jsk = jrr[jss::signing_keys];
                BEAST_EXPECT(jsk.size() == 2);
                for (auto const& val : validators)
                {
                    BEAST_EXPECT(jsk.isMember(toStr(val.masterPublic)));
                    BEAST_EXPECT(jsk[toStr(val.masterPublic)] == toStr(val.signingPublic));
                }
            }
            {
                auto const jrr = env.rpc("validator_list_sites")[jss::result];
                if (BEAST_EXPECT(jrr[jss::validator_sites].size() == 1))
                {
                    auto js = jrr[jss::validator_sites][0u];
                    BEAST_EXPECT(js[jss::refresh_interval_min].asUInt() == 5);
                    BEAST_EXPECT(js[jss::uri] == siteURI);
                    BEAST_EXPECT(js[jss::last_refresh_status] == "accepted");
                    // The actual time of the update will vary run to run, so
                    // just verify the time is there
                    BEAST_EXPECT(js.isMember(jss::last_refresh_time));
                }
            }
        }
        // Publisher list site available v2
        {
            std::stringstream uri;
            uri << "http://" << server->localEndpoint() << "/validators2";
            auto siteURI = uri.str();

            Env env{
                *this,
                envconfig([&](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListSites).append(siteURI);
                    cfg->section(Sections::kValidatorListKeys)
                        .append(strHex(server->publisherPublic()));
                    return cfg;
                }),
            };

            env.app().getValidatorSites().start();
            env.app().getValidatorSites().join();
            HashSet<NodeID> startKeys;
            for (auto const& val : validators)
                startKeys.insert(calcNodeID(val.masterPublic));

            env.app().getValidators().updateTrusted(
                startKeys,
                env.timeKeeper().now(),
                env.app().getOPs(),
                env.app().getOverlay(),
                env.app().getHashRouter());

            {
                auto const jrr = env.rpc("server_info")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::info][jss::validator_list][jss::expiration] == to_string(validUntil2));
            }
            {
                auto const jrr = env.rpc("server_state")[jss::result];
                BEAST_EXPECT(
                    jrr[jss::state][jss::validator_list_expires].asUInt() ==
                    validUntil2.time_since_epoch().count());
            }
            {
                auto const jrr = env.rpc("validators")[jss::result];
                BEAST_EXPECT(jrr[jss::validation_quorum].asUInt() == 2);
                BEAST_EXPECT(jrr[jss::validator_list][jss::expiration] == to_string(validUntil2));
                BEAST_EXPECT(jrr[jss::local_static_keys].size() == 0);

                BEAST_EXPECT(jrr[jss::trusted_validator_keys].size() == expectedKeys.size());
                for (auto const& jKey : jrr[jss::trusted_validator_keys])
                {
                    BEAST_EXPECT(expectedKeys.count(jKey.asString()) == 1);
                }

                if (BEAST_EXPECT(jrr[jss::publisher_lists].size() == 1))
                {
                    auto jp = jrr[jss::publisher_lists][0u];
                    BEAST_EXPECT(jp[jss::available] == true);
                    if (BEAST_EXPECT(jp[jss::list].size() == 2))
                    {
                        // check entries
                        std::set<std::string> foundKeys;
                        for (auto const& k : jp[jss::list])
                        {
                            foundKeys.insert(k.asString());
                        }
                        BEAST_EXPECT(foundKeys == expectedKeys);
                    }
                    BEAST_EXPECT(jp[jss::seq].asUInt() == 1);
                    BEAST_EXPECT(jp[jss::pubkey_publisher] == strHex(server->publisherPublic()));
                    BEAST_EXPECT(jp[jss::expiration] == to_string(validUntil));
                    BEAST_EXPECT(jp[jss::version] == 2);
                    if (BEAST_EXPECT(jp.isMember(jss::remaining)) &&
                        BEAST_EXPECT(jp[jss::remaining].isArray()) &&
                        BEAST_EXPECT(jp[jss::remaining].size() == 1))
                    {
                        auto const& r = jp[jss::remaining][0u];
                        if (BEAST_EXPECT(r[jss::list].size() == 2))
                        {
                            // check entries
                            std::set<std::string> foundKeys;
                            for (auto const& k : r[jss::list])
                            {
                                foundKeys.insert(k.asString());
                            }
                            BEAST_EXPECT(foundKeys == expectedKeys);
                        }
                        BEAST_EXPECT(r[jss::seq].asUInt() == 2);
                        BEAST_EXPECT(r[jss::effective] == to_string(validFrom2));
                        BEAST_EXPECT(r[jss::expiration] == to_string(validUntil2));
                    }
                }
                auto jsk = jrr[jss::signing_keys];
                BEAST_EXPECT(jsk.size() == 2);
                for (auto const& val : validators)
                {
                    BEAST_EXPECT(jsk.isMember(toStr(val.masterPublic)));
                    BEAST_EXPECT(jsk[toStr(val.masterPublic)] == toStr(val.signingPublic));
                }
            }
            {
                auto const jrr = env.rpc("validator_list_sites")[jss::result];
                if (BEAST_EXPECT(jrr[jss::validator_sites].size() == 1))
                {
                    auto js = jrr[jss::validator_sites][0u];
                    BEAST_EXPECT(js[jss::refresh_interval_min].asUInt() == 5);
                    BEAST_EXPECT(js[jss::uri] == siteURI);
                    BEAST_EXPECT(js[jss::last_refresh_status] == "accepted");
                    // The actual time of the update will vary run to run, so
                    // just verify the time is there
                    BEAST_EXPECT(js.isMember(jss::last_refresh_time));
                }
            }
        }
    }

    void
    testValidationCreate()
    {
        using namespace test::jtx;
        Env env{*this};
        auto result = env.rpc("validation_create");
        BEAST_EXPECT(result.isMember(jss::result) && result[jss::result][jss::status] == "success");
        result =
            env.rpc("validation_create", "BAWL MAN JADE MOON DOVE GEM SON NOW HAD ADEN GLOW TIRE");
        BEAST_EXPECT(result.isMember(jss::result) && result[jss::result][jss::status] == "success");
    }

    void
    testValidationCreateKeyType()
    {
        testcase("validation_create key_type");
        using namespace test::jtx;
        Env env{*this};
        std::string const secret = "BAWL MAN JADE MOON DOVE GEM SON NOW HAD ADEN GLOW TIRE";

        auto const create = [&env, &secret](std::optional<std::string> const& keyType) {
            json::Value params;
            params[jss::secret] = secret;
            if (keyType)
                params[jss::key_type] = *keyType;
            return env.rpc("json", "validation_create", to_string(params))[jss::result];
        };
        auto const keyTypeOf = [](json::Value const& result) {
            auto const pk = parseBase58<PublicKey>(
                TokenType::NodePublic, result[jss::validation_public_key].asString());
            return pk ? publicKeyType(*pk) : std::nullopt;
        };

        {
            // the default is secp256k1, and its seed in [validation_seed] gives the reported key
            auto const result = create(std::nullopt);
            BEAST_EXPECT(keyTypeOf(result) == KeyType::Secp256k1);
            BEAST_EXPECT(result[jss::key_type] == "secp256k1");

            Config c;
            c.section(Sections::kValidationSeed).append(result[jss::validation_seed].asString());
            ValidatorKeys const k{c, env.journal};
            BEAST_EXPECT(
                k.keys &&
                toBase58(TokenType::NodePublic, k.keys->publicKey) ==
                    result[jss::validation_public_key].asString());
        }
        {
            auto const result = create(std::string("secp256k1"));
            BEAST_EXPECT(keyTypeOf(result) == KeyType::Secp256k1);
            BEAST_EXPECT(result[jss::key_type] == "secp256k1");
        }
        {
            auto const result = create(std::string("dilithium"));
            BEAST_EXPECT(keyTypeOf(result) == KeyType::Dilithium);
            BEAST_EXPECT(result[jss::key_type] == "dilithium");
        }
        {
            // A uov key has no Base58 form: the public key is the validator
            // reference and the private key the 32 byte seed, in hex. Values
            // from pqov fac2ec1 (harness gen_uov_vectors) for the seed
            // SHA-512-half of the family seed's bytes.
            json::Value params;
            params[jss::secret] = "snMwVWs2hZzfDUF3p2tHZ3EgmyhFs";
            params[jss::key_type] = "uov";
            auto const result =
                env.rpc("json", "validation_create", to_string(params))[jss::result];
            BEAST_EXPECTS(result[jss::key_type] == "uov", to_string(result));
            BEAST_EXPECT(
                result[jss::validation_public_key] ==
                "F24F4AB92DC0CFD20EFA6E75655861C6CAF9F7DFAF444ACC7E18308A112AE1D4F4");
            BEAST_EXPECT(
                result[jss::validation_private_key] ==
                "77AAED2698D56D6676323629160F4EEF21CFD9EE3D0745CC78FA291461F98278");
            BEAST_EXPECT(result[jss::validation_seed] == "snMwVWs2hZzfDUF3p2tHZ3EgmyhFs");
            auto const keyForm = result[jss::key_form].asString();
            BEAST_EXPECT(keyForm.size() == 2 * 46'593 && keyForm.starts_with("F001"));
        }
        {
            auto const result = create(std::string("falcon"));
            BEAST_EXPECT(keyTypeOf(result) == KeyType::Falcon);
            BEAST_EXPECT(result[jss::key_type] == "falcon");
        }
        {
            // a SHRINCS key is the validator signing role's, and [validation_seed] with
            // [validator_key_type] shrincs gives the reported key
            auto const result = create(std::string("shrincs"));
            BEAST_EXPECT(keyTypeOf(result) == KeyType::Shrincs);
            BEAST_EXPECT(result[jss::key_type] == "shrincs");

            Config c;
            c.section(Sections::kValidationSeed).append(result[jss::validation_seed].asString());
            c.section(Sections::kValidatorKeyType).append("shrincs");
            ValidatorKeys const k{c, env.journal};
            BEAST_EXPECT(
                k.keys &&
                toBase58(TokenType::NodePublic, k.keys->publicKey) ==
                    result[jss::validation_public_key].asString());
        }
        {
            auto const result = create(std::string("ed25519"));
            BEAST_EXPECT(result[jss::error] == "badKeyType");
        }
        {
            // an ML-DSA-65 key is an account key only
            auto const result = create(std::string("ml-dsa-65"));
            BEAST_EXPECT(result[jss::error] == "badKeyType");
        }
        {
            auto const result = create(std::string("bogus"));
            BEAST_EXPECT(result[jss::error] == "badKeyType");
        }
        // a key_type that is not a string
        for (auto const type : {json::ValueType::Object, json::ValueType::Array})
        {
            json::Value params;
            params[jss::secret] = secret;
            params[jss::key_type] = json::Value(type);
            auto const result =
                env.rpc("json", "validation_create", to_string(params))[jss::result];
            BEAST_EXPECTS(result[jss::error] == "invalidParams", to_string(result));
        }
    }

    void
    testUovPublisher()
    {
        testcase("validators prints a uov publisher's reference");
        using namespace test::jtx;
        using namespace std::chrono_literals;

        std::vector<Validator> const validators = {
            TrustedPublisherServer::randomValidator(),
            TrustedPublisherServer::randomValidator(),
        };
        BasicApp worker{1};
        NetClock::time_point const validUntil{3600s};
        auto const server = makeTrustedPublisherServer(
            worker.getIoContext(), validators, validUntil, {}, false, 1, true, 1, KeyType::UOV);
        std::stringstream uri;
        uri << "http://" << server->localEndpoint() << "/validators";
        auto const siteURI = uri.str();
        auto const reference = strHex(server->publisherPublic());

        Env env{
            *this,
            envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidatorListSites).append(siteURI);
                cfg->section(Sections::kValidatorListKeys).append(reference);
                return cfg;
            }),
        };
        env.app().getValidatorSites().start();
        env.app().getValidatorSites().join();

        {
            auto const jrr = env.rpc("validators")[jss::result];
            if (BEAST_EXPECT(jrr[jss::publisher_lists].size() == 1))
            {
                auto const jp = jrr[jss::publisher_lists][0u];
                BEAST_EXPECT(jp[jss::pubkey_publisher] == reference);
                BEAST_EXPECT(jp[jss::pubkey_publisher].asString().size() == 66);
                BEAST_EXPECT(jp[jss::available] == true);
                BEAST_EXPECT(jp[jss::list].size() == validators.size());
            }
        }
        {
            auto const jrr = env.rpc("validator_list_sites")[jss::result];
            if (BEAST_EXPECT(jrr[jss::validator_sites].size() == 1))
            {
                auto const js = jrr[jss::validator_sites][0u];
                BEAST_EXPECT(js[jss::uri] == siteURI);
                BEAST_EXPECT(js[jss::last_refresh_status] == "accepted");
            }
        }
    }

    void
    testUovSigningKey()
    {
        testcase("validators prints a uov signing key's reference");
        using namespace test::jtx;

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = randomUOVValidatorKey();
        auto const masterKey = toBase58(TokenType::NodePublic, master.first);
        Env env{
            *this,
            envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidators).append(masterKey);
                return cfg;
            }),
        };
        auto m = deserializeManifest(uovValidatorManifest(master, signing, 1));
        BEAST_EXPECT(m);
        if (!m)
            return;
        BEAST_EXPECT(
            env.app().getValidatorManifests().applyManifest(
                std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);

        auto const jrr = env.rpc("validators")[jss::result];
        BEAST_EXPECTS(
            jrr[jss::signing_keys][masterKey] == strHex(signing.reference),
            to_string(jrr[jss::signing_keys]));
    }

    void
    run() override
    {
        testPrivileges();
        testStaticUNL();
        testDynamicUNL();
        testValidationCreate();
        testValidationCreateKeyType();
        testUovPublisher();
        testUovSigningKey();
    }
};

BEAST_DEFINE_TESTSUITE(ValidatorRPC, rpc, xrpl);

}  // namespace xrpl::test
