#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/TrustedPublisherServer.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>
#include <test/jtx/batch.h>
#include <test/jtx/domain.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/escrow.h>
#include <test/jtx/fee.h>
#include <test/jtx/mpt.h>
#include <test/jtx/noop.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>  // IWYU pragma: keep
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_dex.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/tags.h>
#include <test/jtx/token.h>
#include <test/jtx/txflags.h>

#include <xrpld/app/main/LoadManager.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class Subscribe_test : public beast::unit_test::Suite
{
public:
    void
    testServer()
    {
        using namespace std::chrono_literals;
        using namespace jtx;
        Env env{*this, singleThreadIo(envconfig())};
        auto wsc = makeWSClient(env.app().config());
        json::Value stream;

        {
            // RPC subscribe to server stream
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("server");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        // here we forcibly stop the load manager because it can (rarely but
        // every-so-often) cause fees to raise or lower AFTER we've called the
        // first findMsg but BEFORE we unsubscribe, thus causing the final
        // findMsg check to fail since there is one unprocessed ws msg created
        // by the loadmanager
        env.app().getLoadManager().stop();
        {
            // Raise fee to cause an update
            auto& feeTrack = env.app().getFeeTrack();
            for (int i = 0; i < 5; ++i)
                feeTrack.raiseLocalFee();
            env.app().getOPs().reportFeeChange();

            // Check stream update
            BEAST_EXPECT(
                wsc->findMsg(5s, [&](auto const& jv) { return jv[jss::type] == "serverStatus"; }));
        }

        {
            // RPC unsubscribe
            auto jv = wsc->invoke("unsubscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            // Raise fee to cause an update
            auto& feeTrack = env.app().getFeeTrack();
            for (int i = 0; i < 5; ++i)
                feeTrack.raiseLocalFee();
            env.app().getOPs().reportFeeChange();

            // Check stream update
            auto jvo = wsc->getMsg(10ms);
            BEAST_EXPECTS(!jvo, "getMsg: " + to_string(jvo.value()));
        }
    }

    void
    testLedger()
    {
        using namespace std::chrono_literals;
        using namespace jtx;
        Env env{*this, singleThreadIo(envconfig())};
        auto wsc = makeWSClient(env.app().config());
        json::Value stream;

        {
            // RPC subscribe to ledger stream
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("ledger");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::result][jss::ledger_index] == 2);
            BEAST_EXPECT(
                jv[jss::result][jss::network_id] == env.app().getNetworkIDService().getNetworkID());
        }

        {
            // Accept a ledger
            BEAST_EXPECT(env.syncClose());

            // Check stream update
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::ledger_index] == 3 &&
                    jv[jss::network_id] == env.app().getNetworkIDService().getNetworkID();
            }));
        }

        {
            // Accept another ledger
            BEAST_EXPECT(env.syncClose());

            // Check stream update
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::ledger_index] == 4 &&
                    jv[jss::network_id] == env.app().getNetworkIDService().getNetworkID();
            }));
        }

        // RPC unsubscribe
        auto jv = wsc->invoke("unsubscribe", stream);
        if (wsc->version() == 2)
        {
            BEAST_EXPECT(hasEnvelope2(jv));
            BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
        }
        BEAST_EXPECT(jv[jss::status] == "success");
    }

    void
    testTransactionsAPIv1()
    {
        using namespace std::chrono_literals;
        using namespace jtx;
        Env env(*this, singleThreadIo(envconfig()));
        auto baseFee = env.current()->fees().base.drops();
        auto wsc = makeWSClient(env.app().config());
        json::Value stream;

        {
            // RPC subscribe to transactions stream
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("transactions");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            env.fund(XRP(10000), "alice");
            BEAST_EXPECT(env.syncClose());

            // Check stream update for payment transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][1u]["CreatedNode"]["NewFields"]
                         [jss::Account] == Account("alice").human() &&
                    jv[jss::transaction][jss::TransactionType] == jss::Payment &&
                    jv[jss::transaction][jss::DeliverMax] ==
                    std::to_string(10000000000 + baseFee) &&
                    jv[jss::transaction][jss::Fee] == std::to_string(baseFee) &&
                    jv[jss::transaction][jss::Sequence] == 1;
            }));

            // Check stream update for accountset transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][0u]["ModifiedNode"]["FinalFields"]
                         [jss::Account] == Account("alice").human();
            }));

            env.fund(XRP(10000), "bob");
            BEAST_EXPECT(env.syncClose());

            // Check stream update for payment transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][1u]["CreatedNode"]["NewFields"]
                         [jss::Account]  //
                    == Account("bob").human() &&
                    jv[jss::transaction][jss::TransactionType]  //
                    == jss::Payment &&
                    jv[jss::transaction][jss::DeliverMax]  //
                    == std::to_string(10000000000 + baseFee) &&
                    jv[jss::transaction][jss::Fee]  //
                    == std::to_string(baseFee) &&
                    jv[jss::transaction][jss::Sequence]  //
                    == 2;
            }));

            // Check stream update for accountset transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][0u]["ModifiedNode"]["FinalFields"]
                         [jss::Account] == Account("bob").human();
            }));
        }

        {
            // RPC unsubscribe
            auto jv = wsc->invoke("unsubscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            // RPC subscribe to accounts stream
            stream = json::ValueType::Object;
            stream[jss::accounts] = json::ValueType::Array;
            stream[jss::accounts].append(Account("alice").human());
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            // Transaction that does not affect stream
            env.fund(XRP(10000), "carol");
            BEAST_EXPECT(env.syncClose());
            BEAST_EXPECT(!wsc->getMsg(10ms));

            // Transactions concerning alice
            env.trust(Account("bob")["USD"](100), "alice");
            BEAST_EXPECT(env.syncClose());

            // Check stream updates
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][1u]["ModifiedNode"]["FinalFields"]
                         [jss::Account] == Account("alice").human();
            }));

            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][1u]["CreatedNode"]["NewFields"]["LowLimit"]
                         [jss::issuer] == Account("alice").human();
            }));
        }

        // RPC unsubscribe
        auto jv = wsc->invoke("unsubscribe", stream);
        if (wsc->version() == 2)
        {
            BEAST_EXPECT(hasEnvelope2(jv));
            BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
        }
        BEAST_EXPECT(jv[jss::status] == "success");
    }

    void
    testTransactionsAPIv2()
    {
        testcase("transactions API version 2");

        using namespace std::chrono_literals;
        using namespace jtx;
        Env env(*this, envconfig([](std::unique_ptr<Config> cfg) {
            cfg->fees.referenceFee = 10;
            cfg = singleThreadIo(std::move(cfg));
            return cfg;
        }));
        auto wsc = makeWSClient(env.app().config());
        json::Value stream{json::ValueType::Object};

        {
            // RPC subscribe to transactions stream
            stream[jss::api_version] = 2;
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("transactions");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            env.fund(XRP(10000), "alice");
            BEAST_EXPECT(env.syncClose());

            // Check stream update for payment transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][1u]["CreatedNode"]["NewFields"]
                         [jss::Account]  //
                    == Account("alice").human() &&
                    jv[jss::close_time_iso]  //
                    == "2000-01-01T00:00:10Z" &&
                    jv[jss::validated] == true &&  //
                    jv[jss::ledger_hash] ==
                    "5CC95BD8BA54A009A4F5BA437867BBFCF18F5A9CFB7F68FE7816258D164C1516" &&  //
                    !jv[jss::inLedger] &&
                    jv[jss::ledger_index] == 3 &&           //
                    jv[jss::tx_json][jss::TransactionType]  //
                    == jss::Payment &&
                    jv[jss::tx_json][jss::DeliverMax]  //
                    == "10000000010" &&
                    !jv[jss::tx_json].isMember(jss::Amount) &&
                    jv[jss::tx_json][jss::Fee]  //
                    == "10" &&
                    jv[jss::tx_json][jss::Sequence]  //
                    == 1;
            }));

            // Check stream update for accountset transaction
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::meta]["AffectedNodes"][0u]["ModifiedNode"]["FinalFields"]
                         [jss::Account] == Account("alice").human();
            }));
        }

        {
            // RPC unsubscribe
            auto jv = wsc->invoke("unsubscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }
    }

    void
    testManifests()
    {
        using namespace jtx;
        Env env(*this, singleThreadIo(envconfig()));
        auto wsc = makeWSClient(env.app().config());
        json::Value stream;

        {
            // RPC subscribe to manifests stream
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("manifests");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        // RPC unsubscribe
        auto jv = wsc->invoke("unsubscribe", stream);
        if (wsc->version() == 2)
        {
            BEAST_EXPECT(hasEnvelope2(jv));
            BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
        }
        BEAST_EXPECT(jv[jss::status] == "success");
    }

    void
    testValidations(FeatureBitset features = test::jtx::testableAmendments())
    {
        using namespace jtx;

        // doValidation only writes a fee field when its target differs from the
        // ledger's current value, so a node with nothing to change emits
        // nothing. Vote for limits other than the ones already in force, so
        // the extension fields actually appear on the flag ledger.
        auto const voteDifferentLimits = [](std::unique_ptr<Config> cfg) {
            auto& voting = cfg->section(Sections::kVoting);
            voting.set(Keys::kGasLimit, std::to_string(kDefaultGasLimit - 1000));
            voting.set(Keys::kBytecodeSizeLimit, std::to_string(kDefaultBytecodeSizeLimit - 1000));
            voting.set(Keys::kGasPrice, std::to_string(kDefaultGasPrice - 1000));

            return cfg;
        };
        Env env{*this, singleThreadIo(voteDifferentLimits(envconfig(validator, ""))), features};
        auto& cfg = env.app().config();
        if (!BEAST_EXPECT(cfg.section(Sections::kValidationSeed).empty()))
            return;
        auto const parsedseed =
            parseBase58<Seed>(cfg.section(Sections::kValidationSeed).values()[0]);
        if (BEAST_EXPECT(parsedseed); not parsedseed.has_value())
            return;

        std::string const valPublicKey = toBase58(
            TokenType::NodePublic,
            derivePublicKey(
                KeyType::Secp256k1, generateSecretKey(KeyType::Secp256k1, *parsedseed)));

        auto wsc = makeWSClient(env.app().config());
        json::Value stream;

        {
            // RPC subscribe to validations stream
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("validations");
            auto jv = wsc->invoke("subscribe", stream);
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(hasEnvelope2(jv));
                BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
            }
            BEAST_EXPECT(jv[jss::status] == "success");
        }

        {
            // Lambda to check ledger validations from the stream.
            auto const validValidationFields = [&env, &valPublicKey](json::Value const& jv) {
                if (jv[jss::type] != "validationReceived")
                    return false;

                if (jv[jss::validation_public_key].asString() != valPublicKey)
                    return false;

                if (jv[jss::ledger_hash] != to_string(env.closed()->header().hash))
                    return false;

                if (jv[jss::ledger_index] != std::to_string(env.closed()->header().seq))
                    return false;

                if (jv[jss::flags] != (kVfFullyCanonicalSig | kVfFullValidation))
                    return false;

                if (jv[jss::full] != true)
                    return false;

                if (jv.isMember(jss::load_fee))
                    return false;

                if (!jv.isMember(jss::signature))
                    return false;

                if (!jv.isMember(jss::signing_time))
                    return false;

                if (!jv.isMember(jss::cookie))
                    return false;

                if (!jv.isMember(jss::validated_hash))
                    return false;

                uint32_t const netID = env.app().getNetworkIDService().getNetworkID();
                if (!jv.isMember(jss::network_id) || jv[jss::network_id] != netID)
                    return false;

                // Certain fields are only added on a flag ledger.
                bool const isFlagLedger = (env.closed()->header().seq + 1) % 256 == 0;

                if (jv.isMember(jss::server_version) != isFlagLedger)
                    return false;

                if (jv.isMember(jss::reserve_base) != isFlagLedger)
                    return false;

                if (jv.isMember(jss::reserve_inc) != isFlagLedger)
                    return false;

                if (env.closed()->rules().enabled(featureSmartEscrow))
                {
                    if (jv.isMember(jss::gas_limit) != isFlagLedger)
                        return false;

                    if (jv.isMember(jss::bytecode_size_limit) != isFlagLedger)
                        return false;

                    if (jv.isMember(jss::gas_price) != isFlagLedger)
                        return false;
                }
                else
                {
                    if (jv.isMember(jss::gas_limit))
                        return false;

                    if (jv.isMember(jss::bytecode_size_limit))
                        return false;

                    if (jv.isMember(jss::gas_price))
                        return false;
                }
                return true;
            };

            // Check stream update.  Look at enough stream entries so we see
            // at least one flag ledger.
            while (env.closed()->header().seq < 300)
            {
                BEAST_EXPECT(env.syncClose());
                using namespace std::chrono_literals;
                BEAST_EXPECT(wsc->findMsg(5s, validValidationFields));
            }
        }

        // RPC unsubscribe
        auto jv = wsc->invoke("unsubscribe", stream);
        if (wsc->version() == 2)
        {
            BEAST_EXPECT(hasEnvelope2(jv));
            BEAST_EXPECT(jv.isMember(jss::id) && jv[jss::id] == 5);
        }
        BEAST_EXPECT(jv[jss::status] == "success");
    }

    void
    testSubByUrl()
    {
        using namespace jtx;
        testcase("Subscribe by url");
        Env env{*this, singleThreadIo(envconfig())};

        json::Value jv;
        jv[jss::url] = "http://localhost/events";
        jv[jss::url_username] = "admin";
        jv[jss::url_password] = "password";
        jv[jss::streams] = json::ValueType::Array;
        jv[jss::streams][0u] = "validations";
        auto jr = env.rpc("json", "subscribe", to_string(jv))[jss::result];
        BEAST_EXPECT(jr[jss::status] == "success");

        jv[jss::streams][0u] = "ledger";
        jr = env.rpc("json", "subscribe", to_string(jv))[jss::result];
        BEAST_EXPECT(jr[jss::status] == "success");
        BEAST_EXPECT(jr[jss::network_id] == env.app().getNetworkIDService().getNetworkID());

        jr = env.rpc("json", "unsubscribe", to_string(jv))[jss::result];
        BEAST_EXPECT(jr[jss::status] == "success");

        jv[jss::streams][0u] = "validations";
        jr = env.rpc("json", "unsubscribe", to_string(jv))[jss::result];
        BEAST_EXPECT(jr[jss::status] == "success");
    }

    void
    testSubErrors(bool subscribe)
    {
        using namespace jtx;
        auto const method = subscribe ? "subscribe" : "unsubscribe";
        testcase << "Error cases for " << method;

        Env env{*this, singleThreadIo(envconfig())};
        auto wsc = makeWSClient(env.app().config());

        {
            auto const jr = env.rpc("json", method, "{}")[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::url] = "not-a-url";
            jv[jss::username] = "admin";
            jv[jss::password] = "password";
            auto const jr = env.rpc("json", method, to_string(jv))[jss::result];
            if (subscribe)
            {
                BEAST_EXPECT(jr[jss::error] == "invalidParams");
                BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jr[jss::error_message] == "Failed to parse url.");
            }
            // else TODO: why isn't this an error for unsubscribe ?
            // (findRpcSub returns null)
        }

        {
            json::Value jv;
            jv[jss::url] = "ftp://scheme.not.supported.tld";
            auto const jr = env.rpc("json", method, to_string(jv))[jss::result];
            if (subscribe)
            {
                BEAST_EXPECT(jr[jss::error] == "invalidParams");
                BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jr[jss::error_message] == "Only http and https is supported.");
            }
        }

        {
            Env envNonadmin{*this, singleThreadIo(noAdmin(envconfig()))};
            json::Value jv;
            jv[jss::url] = "no-url";
            auto const jr = envNonadmin.rpc("json", method, to_string(jv))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "noPermission");
            BEAST_EXPECT(jr[jss::error_code] == RpcNoPermission);
            BEAST_EXPECT(jr[jss::error_message] == "You don't have permission for this command.");
        }

        std::initializer_list<json::Value> const nonArrays{
            json::ValueType::Null,
            json::ValueType::Int,
            json::ValueType::UInt,
            json::ValueType::Real,
            "",
            json::ValueType::Boolean,
            json::ValueType::Object,
        };

        for (auto const& f : {jss::accounts_proposed, jss::accounts})
        {
            for (auto const& nonArray : nonArrays)
            {
                json::Value jv;
                jv[f] = nonArray;
                auto const jr = wsc->invoke(method, jv)[jss::result];
                BEAST_EXPECT(jr[jss::error] == "invalidParams");
                BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
            }

            {
                json::Value jv;
                jv[f] = json::ValueType::Array;
                auto const jr = wsc->invoke(method, jv)[jss::result];
                BEAST_EXPECT(jr[jss::error] == "actMalformed");
                BEAST_EXPECT(jr[jss::error_code] == RpcActMalformed);
                BEAST_EXPECT(jr[jss::error_message] == "Account malformed.");
            }
        }

        for (auto const& nonArray : nonArrays)
        {
            json::Value jv;
            jv[jss::mpt_issuances] = nonArray;
            auto jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::mpt_issuances] = json::ValueType::Array;
            jv[jss::mpt_issuances][0u] = 1;
            auto jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::mpt_issuances] = json::ValueType::Array;
            jv[jss::mpt_issuances][0u] = "not-an-mpt-issuance-id";
            auto jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::mpt_issuances] = json::ValueType::Array;
            jv[jss::mpt_issuances][0u] = "0123456789ABCDEF";
            auto jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        for (auto const& nonArray : nonArrays)
        {
            json::Value jv;
            jv[jss::books] = nonArray;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = 1;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_gets] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] = json::ValueType::Object;
            auto const jr = wsc->invoke(method, jv)[jss::result];

            BEAST_EXPECT(jr[jss::error] == "srcCurMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcSrcCurMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Source currency is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_gets] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays][jss::currency] = "ZZZZ";
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "srcCurMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcSrcCurMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Source currency is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_gets] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays][jss::currency] = "USD";
            jv[jss::books][0u][jss::taker_pays][jss::issuer] = 1;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "srcIsrMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcSrcIsrMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Source issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_gets] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays][jss::currency] = "USD";
            jv[jss::books][0u][jss::taker_pays][jss::issuer] = Account{"gateway"}.human() + "DEAD";
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "srcIsrMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcSrcIsrMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Source issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            jv[jss::books][0u][jss::taker_gets] = json::ValueType::Object;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            // NOTE: this error is slightly incongruous with the equivalent source currency error
            BEAST_EXPECT(jr[jss::error] == "dstAmtMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcDstAmtMalformed);
            BEAST_EXPECT(
                jr[jss::error_message] == "Destination amount/currency/issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            jv[jss::books][0u][jss::taker_gets][jss::currency] = "ZZZZ";
            auto const jr = wsc->invoke(method, jv)[jss::result];
            // NOTE: this error is slightly incongruous with the
            // equivalent source currency error
            BEAST_EXPECT(jr[jss::error] == "dstAmtMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcDstAmtMalformed);
            BEAST_EXPECT(
                jr[jss::error_message] == "Destination amount/currency/issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            jv[jss::books][0u][jss::taker_gets][jss::currency] = "USD";
            jv[jss::books][0u][jss::taker_gets][jss::issuer] = 1;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "dstIsrMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcDstIsrMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Destination issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            jv[jss::books][0u][jss::taker_gets][jss::currency] = "USD";
            jv[jss::books][0u][jss::taker_gets][jss::issuer] = Account{"gateway"}.human() + "DEAD";
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "dstIsrMalformed");
            BEAST_EXPECT(jr[jss::error_code] == RpcDstIsrMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Destination issuer is malformed.");
        }

        {
            json::Value jv;
            jv[jss::books] = json::ValueType::Array;
            jv[jss::books][0u] = json::ValueType::Object;
            jv[jss::books][0u][jss::taker_pays] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            jv[jss::books][0u][jss::taker_gets] =
                Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "badMarket");
            BEAST_EXPECT(jr[jss::error_code] == RpcBadMarket);
            BEAST_EXPECT(jr[jss::error_message] == "No such market.");
        }

        for (auto const& nonArray : nonArrays)
        {
            json::Value jv;
            jv[jss::streams] = nonArray;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
        }

        {
            json::Value jv;
            jv[jss::streams] = json::ValueType::Array;
            jv[jss::streams][0u] = 1;
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "malformedStream");
            BEAST_EXPECT(jr[jss::error_code] == RpcStreamMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Stream malformed.");
        }

        {
            json::Value jv;
            jv[jss::streams] = json::ValueType::Array;
            jv[jss::streams][0u] = "not_a_stream";
            auto const jr = wsc->invoke(method, jv)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "malformedStream");
            BEAST_EXPECT(jr[jss::error_code] == RpcStreamMalformed);
            BEAST_EXPECT(jr[jss::error_message] == "Stream malformed.");
        }

        if (subscribe)
        {
            // invalid taker - not a string
            {
                json::Value jv;
                jv[jss::books] = json::ValueType::Array;
                jv[jss::books][0u] = json::ValueType::Object;
                jv[jss::books][0u][jss::taker_pays] =
                    Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
                jv[jss::books][0u][jss::taker_gets][jss::currency] = "XRP";
                jv[jss::books][0u][jss::taker] = 1;
                auto const jr = wsc->invoke(method, jv)[jss::result];
                BEAST_EXPECTS(jr[jss::error] == "actMalformed", jr.toStyledString());
                BEAST_EXPECT(jr[jss::error_code] == RpcActMalformed);
                BEAST_EXPECT(jr[jss::error_message] == "Account malformed.");
            }

            // invalid taker - malformed account string
            {
                json::Value jv;
                jv[jss::books] = json::ValueType::Array;
                jv[jss::books][0u] = json::ValueType::Object;
                jv[jss::books][0u][jss::taker_pays] =
                    Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
                jv[jss::books][0u][jss::taker_gets][jss::currency] = "XRP";
                jv[jss::books][0u][jss::taker] = "not_an_account";
                auto const jr = wsc->invoke(method, jv)[jss::result];
                BEAST_EXPECTS(jr[jss::error] == "actMalformed", jr.toStyledString());
                BEAST_EXPECT(jr[jss::error_code] == RpcActMalformed);
                BEAST_EXPECT(jr[jss::error_message] == "Account malformed.");
            }

            // invalid taker - account string with extra characters
            {
                json::Value jv;
                jv[jss::books] = json::ValueType::Array;
                jv[jss::books][0u] = json::ValueType::Object;
                jv[jss::books][0u][jss::taker_pays] =
                    Account{"gateway"}["USD"](1).value().getJson(JsonOptions::Values::IncludeDate);
                jv[jss::books][0u][jss::taker_gets][jss::currency] = "XRP";
                jv[jss::books][0u][jss::taker] = Account{"alice"}.human() + "DEAD";
                auto const jr = wsc->invoke(method, jv)[jss::result];
                BEAST_EXPECTS(jr[jss::error] == "actMalformed", jr.toStyledString());
                BEAST_EXPECT(jr[jss::error_code] == RpcActMalformed);
                BEAST_EXPECT(jr[jss::error_message] == "Account malformed.");
            }
        }
    }

    void
    testHistoryTxStream()
    {
        testcase("HistoryTxStream");

        using namespace std::chrono_literals;
        using namespace jtx;
        using IdxHashVec = std::vector<std::tuple<int, std::string, bool, int>>;

        Account const alice("alice");
        Account const bob("bob");
        Account const carol("carol");
        Account const david("david");
        ///////////////////////////////////////////////////////////////////

        /*
         * return true if the subscribe or unsubscribe result is a success
         */
        auto const goodSubRPC = [](json::Value const& subReply) -> bool {
            return subReply.isMember(jss::result) && subReply[jss::result].isMember(jss::status) &&
                subReply[jss::result][jss::status] == jss::success;
        };

        /*
         * try to receive txns from the tx stream subscription via the WSClient.
         * return {true, true} if received numReplies replies and also
         * received a tx with the account_history_tx_first == true
         */
        auto const getTxHash = [](WSClient& wsc,
                                  IdxHashVec& v,
                                  int numReplies,
                                  std::chrono::milliseconds timeout =
                                      std::chrono::milliseconds{5000}) -> std::pair<bool, bool> {
            bool firstFlag = false;

            for (int i = 0; i < numReplies; ++i)
            {
                std::uint32_t idx{0};
                auto reply = wsc.getMsg(timeout);
                if (reply)
                {
                    auto r = *reply;
                    if (r.isMember(jss::account_history_tx_index))
                        idx = r[jss::account_history_tx_index].asInt();
                    if (r.isMember(jss::account_history_tx_first))
                        firstFlag = true;
                    bool const boundary = r.isMember(jss::account_history_boundary);
                    int const ledgerIdx = r[jss::ledger_index].asInt();
                    if (r.isMember(jss::transaction) && r[jss::transaction].isMember(jss::hash))
                    {
                        auto t{r[jss::transaction]};
                        v.emplace_back(idx, t[jss::hash].asString(), boundary, ledgerIdx);
                        continue;
                    }
                }
                return {false, firstFlag};
            }

            return {true, firstFlag};
        };

        /*
         * send payments between the two accounts a and b,
         * and close ledgersToClose ledgers
         */
        auto sendPayments = [this](
                                Env& env,
                                Account const& a,
                                Account const& b,
                                int newTxns,
                                std::uint32_t ledgersToClose,
                                int numXRP = 10) {
            env.memoize(a);
            env.memoize(b);
            for (int i = 0; i < newTxns; ++i)
            {
                auto& from = (i % 2 == 0) ? a : b;
                auto& to = (i % 2 == 0) ? b : a;
                env(pay(from, to, jtx::XRP(numXRP)),
                    jtx::Seq(jtx::kAutofill),
                    jtx::Fee(jtx::kAutofill),
                    jtx::Sig(jtx::kAutofill));
            }
            for (int i = 0; i < ledgersToClose; ++i)
                BEAST_EXPECT(env.syncClose());
            return newTxns;
        };

        /*
         * Check if txHistoryVec has every item of accountVec,
         * and in the same order.
         * If sizeCompare is false, txHistoryVec is allowed to be larger.
         */
        auto const hashCompare = [](IdxHashVec const& accountVec,
                                    IdxHashVec const& txHistoryVec,
                                    bool sizeCompare) -> bool {
            if (accountVec.empty() || txHistoryVec.empty())
                return false;
            if (sizeCompare && accountVec.size() != txHistoryVec.size())
                return false;

            HashMap<std::string, int> txHistoryMap;
            for (auto const& tx : txHistoryVec)
            {
                txHistoryMap.emplace(std::get<1>(tx), std::get<0>(tx));
            }

            auto const getHistoryIndex = [&](std::size_t i) -> std::optional<int> {
                if (i >= accountVec.size())
                    return {};
                auto const it = txHistoryMap.find(std::get<1>(accountVec[i]));
                if (it == txHistoryMap.end())
                    return {};
                return it->second;
            };

            auto firstHistoryIndex = getHistoryIndex(0);
            if (!firstHistoryIndex)
                return false;
            for (std::size_t i = 1; i < accountVec.size(); ++i)
            {
                if (auto idx = getHistoryIndex(i); !idx || *idx != *firstHistoryIndex + i)
                    return false;
            }
            return true;
        };

        // example of vector created from the return of `subscribe` rpc
        // with jss::accounts
        // boundary == true on last tx of ledger
        // ------------------------------------------------------------
        // (0, "E5B8B...", false, 4
        // (0, "39E1C...", false, 4
        // (0, "14EF1...", false, 4
        // (0, "386E6...", false, 4
        // (0, "00F3B...", true,  4
        // (0, "1DCDC...", false, 5
        // (0, "BD02A...", false, 5
        // (0, "D3E16...", false, 5
        // (0, "CB593...", false, 5
        // (0, "8F28B...", true,  5
        //
        // example of vector created from the return of `subscribe` rpc
        // with jss::account_history_tx_stream.
        // boundary == true on first tx of ledger
        // ------------------------------------------------------------
        // (-1, "8F28B...", false, 5
        // (-2, "CB593...", false, 5
        // (-3, "D3E16...", false, 5
        // (-4, "BD02A...", false, 5
        // (-5, "1DCDC...", true,  5
        // (-6, "00F3B...", false, 4
        // (-7, "386E6...", false, 4
        // (-8, "14EF1...", false, 4
        // (-9, "39E1C...", false, 4
        // (-10, "E5B8B...", true, 4

        auto const checkBoundary = [](IdxHashVec const& vec, bool /* forward */) {
            size_t const numTx = vec.size();
            for (size_t i = 0; i < numTx; ++i)
            {
                auto [idx, hash, boundary, ledger] = vec[i];
                if ((i + 1 == numTx || ledger != std::get<3>(vec[i + 1])) != boundary)
                    return false;
            }
            return true;
        };

        ///////////////////////////////////////////////////////////////////

        {
            /*
             * subscribe to an account twice with same WS client,
             * the second should fail
             *
             * also test subscribe to the account before it is created
             */
            Env env(*this, singleThreadIo(envconfig()));
            auto wscTxHistory = makeWSClient(env.app().config());
            json::Value request;
            request[jss::account_history_tx_stream] = json::ValueType::Object;
            request[jss::account_history_tx_stream][jss::account] = alice.human();
            auto jv = wscTxHistory->invoke("subscribe", request);
            if (!BEAST_EXPECT(goodSubRPC(jv)))
                return;

            jv = wscTxHistory->invoke("subscribe", request);
            BEAST_EXPECT(!goodSubRPC(jv));

            /*
             * unsubscribe history only, future txns should still be streamed
             */
            request[jss::account_history_tx_stream][jss::stop_history_tx_only] = true;
            jv = wscTxHistory->invoke("unsubscribe", request);
            if (!BEAST_EXPECT(goodSubRPC(jv)))
                return;

            sendPayments(env, env.master, alice, 1, 1, 123456);

            IdxHashVec vec;
            auto r = getTxHash(*wscTxHistory, vec, 1);
            if (!BEAST_EXPECT(r.first && r.second))
                return;

            /*
             * unsubscribe, future txns should not be streamed
             */
            request[jss::account_history_tx_stream][jss::stop_history_tx_only] = false;
            jv = wscTxHistory->invoke("unsubscribe", request);
            BEAST_EXPECT(goodSubRPC(jv));

            sendPayments(env, env.master, alice, 1, 1);
            r = getTxHash(*wscTxHistory, vec, 1, 10ms);
            BEAST_EXPECT(!r.first);
        }
        {
            /*
             * subscribe genesis account tx history without txns
             * subscribe to bob's account after it is created
             */
            Env env(*this, singleThreadIo(envconfig()));
            auto wscTxHistory = makeWSClient(env.app().config());
            json::Value request;
            request[jss::account_history_tx_stream] = json::ValueType::Object;
            request[jss::account_history_tx_stream][jss::account] =
                "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh";
            auto jv = wscTxHistory->invoke("subscribe", request);
            if (!BEAST_EXPECT(goodSubRPC(jv)))
                return;
            IdxHashVec genesisFullHistoryVec;
            BEAST_EXPECT(env.syncClose());
            if (!BEAST_EXPECT(!getTxHash(*wscTxHistory, genesisFullHistoryVec, 1, 10ms).first))
                return;

            /*
             * create bob's account with one tx
             * the two subscriptions should both stream it
             */
            sendPayments(env, env.master, bob, 1, 1, 654321);

            auto r = getTxHash(*wscTxHistory, genesisFullHistoryVec, 1);
            if (!BEAST_EXPECT(r.first && r.second))
                return;

            request[jss::account_history_tx_stream][jss::account] = bob.human();
            jv = wscTxHistory->invoke("subscribe", request);
            if (!BEAST_EXPECT(goodSubRPC(jv)))
                return;
            IdxHashVec bobFullHistoryVec;
            BEAST_EXPECT(env.syncClose());
            r = getTxHash(*wscTxHistory, bobFullHistoryVec, 1);
            if (!BEAST_EXPECT(r.first && r.second))
                return;
            BEAST_EXPECT(
                std::get<1>(bobFullHistoryVec.back()) == std::get<1>(genesisFullHistoryVec.back()));

            /*
             * unsubscribe to prepare next test
             */
            jv = wscTxHistory->invoke("unsubscribe", request);
            if (!BEAST_EXPECT(goodSubRPC(jv)))
                return;
            request[jss::account_history_tx_stream][jss::account] =
                "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh";
            jv = wscTxHistory->invoke("unsubscribe", request);
            BEAST_EXPECT(goodSubRPC(jv));

            /*
             * add more txns, then subscribe bob tx history and
             * genesis account tx history. Their earliest txns should match.
             */
            sendPayments(env, env.master, bob, 30, 300);
            wscTxHistory = makeWSClient(env.app().config());
            request[jss::account_history_tx_stream][jss::account] = bob.human();
            jv = wscTxHistory->invoke("subscribe", request);

            bobFullHistoryVec.clear();
            BEAST_EXPECT(getTxHash(*wscTxHistory, bobFullHistoryVec, 31).second);
            jv = wscTxHistory->invoke("unsubscribe", request);

            request[jss::account_history_tx_stream][jss::account] =
                "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh";
            jv = wscTxHistory->invoke("subscribe", request);
            genesisFullHistoryVec.clear();
            BEAST_EXPECT(env.syncClose());
            BEAST_EXPECT(getTxHash(*wscTxHistory, genesisFullHistoryVec, 31).second);
            jv = wscTxHistory->invoke("unsubscribe", request);

            BEAST_EXPECT(
                std::get<1>(bobFullHistoryVec.back()) == std::get<1>(genesisFullHistoryVec.back()));
        }

        {
            /*
             * subscribe account and subscribe account tx history
             * and compare txns streamed
             */
            Env env(*this, singleThreadIo(envconfig()));
            auto wscAccount = makeWSClient(env.app().config());
            auto wscTxHistory = makeWSClient(env.app().config());

            std::array<Account, 2> const accounts = {alice, bob};
            env.fund(XRP(222222), accounts);
            BEAST_EXPECT(env.syncClose());

            // subscribe account
            json::Value stream = json::ValueType::Object;
            stream[jss::accounts] = json::ValueType::Array;
            stream[jss::accounts].append(alice.human());
            auto jv = wscAccount->invoke("subscribe", stream);

            sendPayments(env, alice, bob, 5, 1);
            sendPayments(env, alice, bob, 5, 1);
            IdxHashVec accountVec;
            if (!BEAST_EXPECT(getTxHash(*wscAccount, accountVec, 10).first))
                return;

            // subscribe account tx history
            json::Value request;
            request[jss::account_history_tx_stream] = json::ValueType::Object;
            request[jss::account_history_tx_stream][jss::account] = alice.human();
            jv = wscTxHistory->invoke("subscribe", request);

            // compare historical txns
            IdxHashVec txHistoryVec;
            if (!BEAST_EXPECT(getTxHash(*wscTxHistory, txHistoryVec, 10).first))
                return;
            if (!BEAST_EXPECT(hashCompare(accountVec, txHistoryVec, true)))
                return;

            // check boundary tags
            // only account_history_tx_stream has ledger boundary information.
            if (!BEAST_EXPECT(checkBoundary(txHistoryVec, false)))
                return;

            {
                // take out all history txns from stream to prepare next test
                IdxHashVec initFundTxns;
                if (!BEAST_EXPECT(getTxHash(*wscTxHistory, initFundTxns, 10).second) ||
                    !BEAST_EXPECT(checkBoundary(initFundTxns, false)))
                    return;
            }

            // compare future txns
            sendPayments(env, alice, bob, 10, 1);
            if (!BEAST_EXPECT(getTxHash(*wscAccount, accountVec, 10).first))
                return;
            if (!BEAST_EXPECT(getTxHash(*wscTxHistory, txHistoryVec, 10).first))
                return;
            if (!BEAST_EXPECT(hashCompare(accountVec, txHistoryVec, true)))
                return;

            // check boundary tags
            // only account_history_tx_stream has ledger boundary information.
            if (!BEAST_EXPECT(checkBoundary(txHistoryVec, false)))
                return;

            wscTxHistory->invoke("unsubscribe", request);
            wscAccount->invoke("unsubscribe", stream);
        }

        {
            /*
             * alice issues USD to carol
             * mix USD and XRP payments
             */
            Env env(*this, singleThreadIo(envconfig()));
            auto const usdA = alice["USD"];

            std::array<Account, 2> const accounts = {alice, carol};
            env.fund(XRP(333333), accounts);
            env.trust(usdA(20000), carol);
            BEAST_EXPECT(env.syncClose());

            auto const mixedPayments = [&] -> int {
                sendPayments(env, alice, carol, 1, 0);
                env(pay(alice, carol, usdA(100)));
                BEAST_EXPECT(env.syncClose());
                return 2;
            };

            // subscribe
            json::Value request;
            request[jss::account_history_tx_stream] = json::ValueType::Object;
            request[jss::account_history_tx_stream][jss::account] = carol.human();
            auto ws = makeWSClient(env.app().config());
            auto const jv = ws->invoke("subscribe", request);
            BEAST_EXPECT(env.syncClose());
            {
                // take out existing txns from the stream
                IdxHashVec tempVec;
                getTxHash(*ws, tempVec, 100, 1000ms);
            }

            auto const count = mixedPayments();
            IdxHashVec vec1;
            if (!BEAST_EXPECT(getTxHash(*ws, vec1, count).first))
                return;
            ws->invoke("unsubscribe", request);
        }

        {
            /*
             * long transaction history
             */
            Env env(*this, singleThreadIo(envconfig()));
            std::array<Account, 2> const accounts = {alice, carol};
            env.fund(XRP(444444), accounts);
            BEAST_EXPECT(env.syncClose());

            // many payments, and close lots of ledgers
            auto const oneRound = [&](int numPayments) {
                return sendPayments(env, alice, carol, numPayments, 300);
            };

            // subscribe
            json::Value request;
            request[jss::account_history_tx_stream] = json::ValueType::Object;
            request[jss::account_history_tx_stream][jss::account] = carol.human();
            auto wscLong = makeWSClient(env.app().config());
            auto const jv = wscLong->invoke("subscribe", request);
            BEAST_EXPECT(env.syncClose());
            {
                // take out existing txns from the stream
                IdxHashVec tempVec;
                getTxHash(*wscLong, tempVec, 100, 1000ms);
            }

            // repeat the payments many rounds
            for (int kk = 2; kk < 10; ++kk)
            {
                auto const count = oneRound(kk);
                IdxHashVec vec1;
                if (!BEAST_EXPECT(getTxHash(*wscLong, vec1, count).first))
                    return;

                // another subscribe, only for this round
                auto wscShort = makeWSClient(env.app().config());
                auto const jv = wscShort->invoke("subscribe", request);
                IdxHashVec vec2;
                if (!BEAST_EXPECT(getTxHash(*wscShort, vec2, count).first))
                    return;
                if (!BEAST_EXPECT(hashCompare(vec1, vec2, true)))
                    return;
                wscShort->invoke("unsubscribe", request);
            }
        }
    }

    void
    testSubBookChanges()
    {
        testcase("SubBookChanges");
        using namespace jtx;
        using namespace std::chrono_literals;
        FeatureBitset const all{
            jtx::testableAmendments() | featurePermissionedDomains | featureCredentials |
                featurePermissionedDEX,
        };

        Env env(*this, singleThreadIo(envconfig()), all);
        PermissionedDEX const permDex(env);
        auto const alice = permDex.alice;
        auto const bob = permDex.bob;
        auto const carol = permDex.carol;
        auto const domainID = permDex.domainID;
        auto const gw = permDex.gw;
        auto const usd = permDex.usd;

        auto wsc = makeWSClient(env.app().config());

        json::Value streams;
        streams[jss::streams] = json::ValueType::Array;
        streams[jss::streams][0u] = "book_changes";

        auto jv = wsc->invoke("subscribe", streams);
        if (!BEAST_EXPECT(jv[jss::status] == "success"))
            return;
        env(offer(alice, XRP(10), usd(10)), Domain(domainID), Txflags(tfHybrid));
        BEAST_EXPECT(env.syncClose());

        env(pay(bob, carol, usd(5)), Path(~usd), Sendmax(XRP(5)), Domain(domainID));
        BEAST_EXPECT(env.syncClose());

        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            if (jv[jss::changes].size() != 1)
                return false;

            auto const jrOffer = jv[jss::changes][0u];
            return (jv[jss::changes][0u][jss::domain]).asString() == strHex(domainID) &&
                jrOffer[jss::currency_a].asString() == "XRP_drops" &&
                jrOffer[jss::volume_a].asString() == "5000000" &&
                jrOffer[jss::currency_b].asString() == "rHUKYAZyUFn8PCZWbPfwHfbVQXTYrYKkHb/USD" &&
                jrOffer[jss::volume_b].asString() == "5";
        }));
    }

    void
    testNFToken(FeatureBitset features)
    {
        // `nftoken_id` is added for `transaction` stream in the `subscribe`
        // response for NFTokenMint and NFTokenAcceptOffer.
        //
        // `nftoken_ids` is added for `transaction` stream in the `subscribe`
        // response for NFTokenCancelOffer
        //
        // `offer_id` is added for `transaction` stream in the `subscribe`
        // response for NFTokenCreateOffer
        //
        // The values of these fields are dependent on the NFTokenID/OfferID
        // changed in its corresponding transaction. We want to validate each
        // response to make sure the synthetic fields hold the right values.

        testcase("Test synthetic fields from Subscribe response");

        using namespace test::jtx;
        using namespace std::chrono_literals;

        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const broker{"broker"};

        Env env{*this, singleThreadIo(envconfig()), features};
        env.fund(XRP(10000), alice, bob, broker);
        BEAST_EXPECT(env.syncClose());

        auto wsc = test::makeWSClient(env.app().config());
        json::Value stream;
        stream[jss::streams] = json::ValueType::Array;
        stream[jss::streams].append("transactions");
        auto const jv = wsc->invoke("subscribe", stream);

        // Verify `nftoken_id` value equals to the NFTokenID that was
        // changed in the most recent NFTokenMint or NFTokenAcceptOffer
        // transaction
        auto const verifyNFTokenID = [&](UInt256 const& actualNftID) {
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                UInt256 nftID;
                BEAST_EXPECT(nftID.parseHex(jv[jss::meta][jss::nftoken_id].asString()));
                return nftID == actualNftID;
            }));
        };

        // Verify `nftoken_ids` value equals to the NFTokenIDs that were
        // changed in the most recent NFTokenCancelOffer transaction
        auto const verifyNFTokenIDsInCancelOffer = [&](std::vector<UInt256> actualNftIDs) {
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                std::vector<UInt256> metaIDs;
                std::transform(
                    jv[jss::meta][jss::nftoken_ids].begin(),
                    jv[jss::meta][jss::nftoken_ids].end(),
                    std::back_inserter(metaIDs),
                    [this](json::Value id) {
                        UInt256 nftID;
                        BEAST_EXPECT(nftID.parseHex(id.asString()));
                        return nftID;
                    });
                // Sort both array to prepare for comparison
                std::ranges::sort(metaIDs);
                std::ranges::sort(actualNftIDs);

                // Make sure the expect number of NFTs is correct
                BEAST_EXPECT(metaIDs.size() == actualNftIDs.size());

                // Check the value of NFT ID in the meta with the
                // actual values
                for (size_t i = 0; i < metaIDs.size(); ++i)
                {
                    BEAST_EXPECT(metaIDs[i] == actualNftIDs[i]);
                }
                return true;
            }));
        };

        // Verify `offer_id` value equals to the offerID that was
        // changed in the most recent NFTokenCreateOffer tx
        auto const verifyNFTokenOfferID = [&](UInt256 const& offerID) {
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                UInt256 metaOfferID;
                BEAST_EXPECT(metaOfferID.parseHex(jv[jss::meta][jss::offer_id].asString()));
                return metaOfferID == offerID;
            }));
        };

        // Check new fields in tx meta when for all NFTtransactions
        {
            // Alice mints 2 NFTs
            // Verify the NFTokenIDs are correct in the NFTokenMint tx meta
            UInt256 const nftId1{token::getNextID(env, alice, 0u, tfTransferable)};
            env(token::mint(alice, 0u), Txflags(tfTransferable));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId1);

            UInt256 const nftId2{token::getNextID(env, alice, 0u, tfTransferable)};
            env(token::mint(alice, 0u), Txflags(tfTransferable));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId2);

            // Alice creates one sell offer for each NFT
            // Verify the offer indexes are correct in the NFTokenCreateOffer tx
            // meta
            UInt256 const aliceOfferIndex1 =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::createOffer(alice, nftId1, drops(1)), Txflags(tfSellNFToken));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(aliceOfferIndex1);

            UInt256 const aliceOfferIndex2 =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::createOffer(alice, nftId2, drops(1)), Txflags(tfSellNFToken));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(aliceOfferIndex2);

            // Alice cancels two offers she created
            // Verify the NFTokenIDs are correct in the NFTokenCancelOffer tx
            // meta
            env(token::cancelOffer(alice, {aliceOfferIndex1, aliceOfferIndex2}));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenIDsInCancelOffer({nftId1, nftId2});

            // Bobs creates a buy offer for nftId1
            // Verify the offer id is correct in the NFTokenCreateOffer tx meta
            auto const bobBuyOfferIndex =
                keylet::nftokenOffer(bob, SeqProxy::rawSequence(env.seq(bob))).key;
            env(token::createOffer(bob, nftId1, drops(1)), token::Owner(alice));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(bobBuyOfferIndex);

            // Alice accepts bob's buy offer
            // Verify the NFTokenID is correct in the NFTokenAcceptOffer tx meta
            env(token::acceptBuyOffer(alice, bobBuyOfferIndex));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId1);
        }

        // Check `nftoken_ids` in brokered mode
        {
            // Alice mints a NFT
            UInt256 const nftId{token::getNextID(env, alice, 0u, tfTransferable)};
            env(token::mint(alice, 0u), Txflags(tfTransferable));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId);

            // Alice creates sell offer and set broker as destination
            UInt256 const offerAliceToBroker =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::createOffer(alice, nftId, drops(1)),
                token::Destination(broker),
                Txflags(tfSellNFToken));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(offerAliceToBroker);

            // Bob creates buy offer
            UInt256 const offerBobToBroker =
                keylet::nftokenOffer(bob, SeqProxy::rawSequence(env.seq(bob))).key;
            env(token::createOffer(bob, nftId, drops(1)), token::Owner(alice));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(offerBobToBroker);

            // Check NFTokenID meta for NFTokenAcceptOffer in brokered mode
            env(token::brokerOffers(broker, offerBobToBroker, offerAliceToBroker));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId);
        }

        // Check if there are no duplicate nft id in Cancel transactions where
        // multiple offers are cancelled for the same NFT
        {
            // Alice mints a NFT
            UInt256 const nftId{token::getNextID(env, alice, 0u, tfTransferable)};
            env(token::mint(alice, 0u), Txflags(tfTransferable));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenID(nftId);

            // Alice creates 2 sell offers for the same NFT
            UInt256 const aliceOfferIndex1 =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::createOffer(alice, nftId, drops(1)), Txflags(tfSellNFToken));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(aliceOfferIndex1);

            UInt256 const aliceOfferIndex2 =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::createOffer(alice, nftId, drops(1)), Txflags(tfSellNFToken));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(aliceOfferIndex2);

            // Make sure the metadata only has 1 nft id, since both offers are
            // for the same nft
            env(token::cancelOffer(alice, {aliceOfferIndex1, aliceOfferIndex2}));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenIDsInCancelOffer({nftId});
        }

        if (features[featureNFTokenMintOffer])
        {
            UInt256 const aliceMintWithOfferIndex1 =
                keylet::nftokenOffer(alice, SeqProxy::rawSequence(env.seq(alice))).key;
            env(token::mint(alice), token::Amount(XRP(0)));
            BEAST_EXPECT(env.syncClose());
            verifyNFTokenOfferID(aliceMintWithOfferIndex1);
        }
    }

    // ----- Subscription limit / teardown verification ----------------------
    //
    // The helpers and tests below exercise:
    //   * the per-connection subscription cap + proportional charge enforced
    //     in doSubscribe (Subscribe.cpp), and
    //   * the asynchronous, chunked teardown of a disconnecting connection's
    //     account subscriptions (~InfoSub -> scheduleAccountCleanup -> JobQueue).
    //
    // The cap-exceeded error is rpcINVALID_PARAMS with the message "Too many
    // subscriptions for this connection."; the tests assert that exactly.
    //
    // There is no public accessor for the server-side per-connection count, so
    // the async cleanup is verified behaviorally: publishing still flows to a
    // live subscriber, rather than by reading a count to zero.

    // Build `count` distinct, valid, base58-encoded account strings cheaply by
    // incrementing an AccountID. parseAccountIds dedups into a HashSet, so the
    // strings MUST be distinct for the cap arithmetic to be exact; incrementing
    // guarantees distinctness without deriving `count` keypairs.
    static std::vector<std::string>
    makeAccountStrings(std::size_t count, std::uint32_t seed = 1)
    {
        std::vector<std::string> out;
        out.reserve(count);
        // Start at `seed` so separate calls produce non-overlapping ranges,
        // letting a test subscribe disjoint batches across requests.
        AccountID id{static_cast<std::uint64_t>(seed)};
        for (std::size_t i = 0; i < count; ++i)
        {
            out.push_back(toBase58(id));
            ++id;
        }
        return out;
    }

    // Append the given account strings as a jss::accounts array onto a fresh
    // subscribe request object.
    static json::Value
    accountsRequest(std::vector<std::string> const& accts)
    {
        json::Value jv{json::ValueType::Object};
        jv[jss::accounts] = json::ValueType::Array;
        for (auto const& a : accts)
            jv[jss::accounts].append(a);
        return jv;
    }

    // Append the given account strings as a jss::accounts_proposed array onto a
    // fresh subscribe request object.
    static json::Value
    accountsProposedRequest(std::vector<std::string> const& accts)
    {
        json::Value jv{json::ValueType::Object};
        jv[jss::accounts_proposed] = json::ValueType::Array;
        for (auto const& a : accts)
            jv[jss::accounts_proposed].append(a);
        return jv;
    }

    // Build `count` distinct, valid MPT issuance id strings the same cheap way
    // as makeAccountStrings: by incrementing an MPTID. doSubscribe only parses
    // these (it does not require the issuances to exist in the ledger), and
    // parseMPTIssuanceIDs dedups into a HashSet, so distinctness is what makes
    // the cap arithmetic exact.
    static std::vector<std::string>
    makeMPTIssuanceStrings(std::size_t count, std::uint32_t seed = 1)
    {
        std::vector<std::string> out;
        out.reserve(count);
        // Start at `seed` so separate calls produce non-overlapping ranges.
        MPTID id{static_cast<std::uint64_t>(seed)};
        for (std::size_t i = 0; i < count; ++i)
        {
            out.push_back(to_string(id));
            ++id;
        }
        return out;
    }

    // Append the given issuance ids as a jss::mpt_issuances array onto a fresh
    // subscribe request object.
    static json::Value
    mptIssuancesRequest(std::vector<std::string> const& mptIDs)
    {
        json::Value jv{json::ValueType::Object};
        jv[jss::mpt_issuances] = json::ValueType::Array;
        for (auto const& id : mptIDs)
            jv[jss::mpt_issuances].append(id);
        return jv;
    }

    // A single, valid XRP/USD order book request, as one entry of a
    // jss::books array.
    static json::Value
    oneBookRequest()
    {
        using namespace jtx;
        json::Value jv{json::ValueType::Object};
        jv[jss::books] = json::ValueType::Array;
        json::Value& book = jv[jss::books][0u];
        book[jss::taker_gets] = json::ValueType::Object;
        book[jss::taker_gets][jss::currency] = "XRP";
        book[jss::taker_pays] = json::ValueType::Object;
        book[jss::taker_pays][jss::currency] = "USD";
        book[jss::taker_pays][jss::issuer] = Account("alice").human();
        return jv;
    }

    // A single account_history_tx_stream subscribe request for `acct`.
    static json::Value
    accountHistoryRequest(std::string const& acct)
    {
        json::Value jv{json::ValueType::Object};
        jv[jss::account_history_tx_stream] = json::ValueType::Object;
        jv[jss::account_history_tx_stream][jss::account] = acct;
        return jv;
    }

    // An envconfig modifier that lowers the per-connection subscription cap to
    // `cap`, so the cap logic in doSubscribe can be driven without subscribing
    // the production default (100'000) entries. (Env is non-movable, so this
    // returns the config modifier rather than a ready-made Env.)
    static auto
    cappedConfig(std::size_t cap)
    {
        return [cap](std::unique_ptr<Config> cfg) {
            cfg->maxSubscriptionsPerConnection = cap;
            return jtx::singleThreadIo(std::move(cfg));
        };
    }

    void
    testSubscriptionCapRejects()
    {
        // A request that alone exceeds the cap is rejected with the exact
        // cap error, before any state is recorded. Baseline negative path.
        testcase("subscription cap rejects an over-cap request");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        // Six accounts against a cap of five: rejected.
        auto const jr =
            wsc->invoke("subscribe", accountsRequest(makeAccountStrings(6)))[jss::result];
        BEAST_EXPECT(jr[jss::error] == "invalidParams");
        BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
        BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
    }

    void
    testReSubscribeNotOvercounted()
    {
        // Re-subscribing accounts already held by this connection adds no new
        // tracked state, so it must be admitted even at the cap. The cap check
        // must count only NET-NEW accounts, not the raw request size.
        testcase("re-subscribe at the cap is not over-counted");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        // Fill the cap exactly with five distinct accounts.
        auto const five = makeAccountStrings(5);
        {
            auto const r = wsc->invoke("subscribe", accountsRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // Re-subscribe the same five: net-new is zero, so it stays within the
        // cap and must succeed. (Pre-fix this was wrongly rejected.)
        {
            auto const r = wsc->invoke("subscribe", accountsRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }
    }

    void
    testBooksCapIndependentOfAccounts()
    {
        // Book subscriptions are tracked separately (OrderBookDB) and are not
        // part of totalSubscriptionCount(). An account set at the cap must not
        // block an unrelated book subscription.
        testcase("books cap is independent of account count");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        BEAST_EXPECT(env.syncClose());

        auto wsc = makeWSClient(env.app().config());

        // Fill the account cap exactly.
        {
            auto const r = wsc->invoke("subscribe", accountsRequest(makeAccountStrings(5)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // A single book subscription must still be admitted: it does not count
        // against the account cap. (Pre-fix this was wrongly rejected.)
        {
            auto const r = wsc->invoke("subscribe", oneBookRequest());
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }
    }

    void
    testMultiFieldNoPartialSubscribe()
    {
        // A single request mixing fields must be all-or-nothing: if a later
        // field trips the cap, an earlier field must NOT have subscribed. The
        // leak is detected through the cap arithmetic itself - a follow-up
        // request succeeds only if no state leaked from the rejected one.
        testcase("multi-field subscribe does not partially subscribe");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        // accounts_proposed (3, evaluated first, would subscribe) +
        // accounts (3): combined 6 exceeds the cap of 5, so the request is
        // rejected. The proposed branch must not have leaked its 3 entries.
        json::Value req = accountsProposedRequest(makeAccountStrings(3, 1));
        for (auto const& a : makeAccountStrings(3, 100))
            req[jss::accounts].append(a);
        {
            auto const jr = wsc->invoke("subscribe", req)[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
        }

        // If the rejected request leaked its 3 proposed subscriptions, the
        // connection's count is already 3 and this 3-account request would be
        // rejected (3 + 3 > 5). With no leak the count is 0 and it succeeds.
        {
            auto const r = wsc->invoke("subscribe", accountsRequest(makeAccountStrings(3, 200)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }
    }

    void
    testHistoryReSubscribeNotOvercounted()
    {
        // An account_history_tx_stream subscribe is charged against the cap only
        // when it is net-new, matching the account branches. Re-subscribing an
        // account-history already held on this connection adds no tracked entry,
        // so it must NOT be rejected at the cap. The two rejection causes are
        // told apart by their exact error_message: the cap check yields "Too
        // many subscriptions for this connection."; a duplicate that gets past
        // the cap and is rejected downstream by subAccountHistory yields the
        // generic "Invalid parameters.".
        testcase("account_history re-subscribe at the cap is not over-counted");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(1))};
        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        BEAST_EXPECT(env.syncClose());

        auto wsc = makeWSClient(env.app().config());

        // First account-history subscribe is net-new: charge 1 fills the cap of
        // 1 exactly, so it is admitted. Positive path.
        {
            auto const r = wsc->invoke("subscribe", accountHistoryRequest(alice.human()));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // Re-subscribe the same account-history while sitting exactly at the
        // cap. Net-new is zero, so the cap check must pass; the request is then
        // rejected by subAccountHistory as a duplicate, NOT by the cap. Proven
        // by the exact message: it is the duplicate error, not the cap error.
        // (Pre-fix, the flat charge of 1 made the cap check reject this with the
        // cap message instead.)
        {
            auto const jr =
                wsc->invoke("subscribe", accountHistoryRequest(alice.human()))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Invalid parameters.");
            BEAST_EXPECT(jr[jss::error_message] != "Too many subscriptions for this connection.");
        }
    }

    void
    testHistoryCapRejectsNetNew()
    {
        // A genuinely net-new account-history subscribe on a connection already
        // at the cap IS rejected, with the cap error. Negative path, and the
        // counterpart to testHistoryReSubscribeNotOvercounted: it confirms the
        // net-new charge still rejects when the entry really is new.
        testcase("account_history net-new subscribe is rejected at the cap");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(1))};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10000), alice, bob);
        BEAST_EXPECT(env.syncClose());

        auto wsc = makeWSClient(env.app().config());

        // Fill the cap of 1 with alice's account-history.
        {
            auto const r = wsc->invoke("subscribe", accountHistoryRequest(alice.human()));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // A different account-history (bob) is net-new: charge 1 over a cap of 1
        // already full, so it is rejected with the cap error.
        {
            auto const jr =
                wsc->invoke("subscribe", accountHistoryRequest(bob.human()))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
        }
    }

    void
    testMPTCapRejects()
    {
        // MPT issuance subscriptions are per-connection tracked state, so they
        // are bounded by the same cap as the account branches. A request that
        // alone exceeds the cap is rejected with the cap error, and nothing is
        // recorded. (Pre-fix the mpt_issuances branch skipped the cap check
        // entirely, so a client could hold unbounded issuance subscriptions.)
        testcase("mpt_issuances cap rejects an over-cap request");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        // Six issuances against a cap of five: rejected.
        {
            auto const jr = wsc->invoke(
                "subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(6)))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
        }

        // The rejected request reserved nothing: a five-issuance request (the
        // cap exactly) still fits. If the rejected one had leaked entries this
        // would be rejected too.
        {
            auto const r = wsc->invoke("subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(5)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }
    }

    void
    testMPTReSubscribeNotOvercounted()
    {
        // Like the account branches, the MPT charge counts only NET-NEW
        // issuances: re-subscribing issuances already held adds no tracked
        // state, so it must be admitted even sitting exactly at the cap.
        testcase("mpt_issuances re-subscribe at the cap is not over-counted");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        // Fill the cap exactly with five distinct issuances.
        auto const five = makeMPTIssuanceStrings(5);
        {
            auto const r = wsc->invoke("subscribe", mptIssuancesRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // Re-subscribe the same five: net-new is zero, so it stays within the
        // cap and must succeed.
        {
            auto const r = wsc->invoke("subscribe", mptIssuancesRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // A single net-new issuance on top of a full cap IS rejected.
        {
            auto const jr = wsc->invoke(
                "subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(1, 100)))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
        }
    }

    void
    testMPTSharesCapWithAccounts()
    {
        // The cap is one budget over all tracked kinds, so MPT issuances and
        // accounts consume the same allowance in either order.
        testcase("mpt_issuances and accounts share one cap");

        using namespace jtx;

        // Accounts first, then MPTs: 3 + 3 over a cap of 5 is rejected.
        {
            Env env{*this, envconfig(cappedConfig(5))};
            auto wsc = makeWSClient(env.app().config());

            auto const r = wsc->invoke("subscribe", accountsRequest(makeAccountStrings(3)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));

            auto const jr = wsc->invoke(
                "subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(3)))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");

            // Two more issuances do fit the remaining allowance.
            auto const r2 =
                wsc->invoke("subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(2)));
            BEAST_EXPECTS(r2[jss::status] == "success", to_string(r2));
        }

        // MPTs first, then accounts: the tally MPTs contribute is what rejects
        // the accounts, proving mptSubscriptions_ is part of the count and not
        // just checked against it.
        {
            Env env{*this, envconfig(cappedConfig(5))};
            auto wsc = makeWSClient(env.app().config());

            auto const r = wsc->invoke("subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(5)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));

            auto const jr =
                wsc->invoke("subscribe", accountsRequest(makeAccountStrings(1)))[jss::result];
            BEAST_EXPECT(jr[jss::error] == "invalidParams");
            BEAST_EXPECT(jr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jr[jss::error_message] == "Too many subscriptions for this connection.");
        }
    }

    void
    testMPTUnsubscribeFreesCap()
    {
        // Unsubscribing releases the allowance: after dropping the issuances,
        // the same connection can subscribe a fresh batch. Guards against a
        // reserve that is never given back (which would turn the cap into a
        // permanent per-connection budget).
        testcase("mpt_issuances unsubscribe frees cap allowance");

        using namespace jtx;
        Env env{*this, envconfig(cappedConfig(5))};
        auto wsc = makeWSClient(env.app().config());

        auto const five = makeMPTIssuanceStrings(5);
        {
            auto const r = wsc->invoke("subscribe", mptIssuancesRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        {
            auto const r = wsc->invoke("unsubscribe", mptIssuancesRequest(five));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // The cap is free again, so a disjoint batch of five is admitted.
        {
            auto const r =
                wsc->invoke("subscribe", mptIssuancesRequest(makeMPTIssuanceStrings(5, 100)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }
    }

    void
    testAsyncTeardownDoesNotStall()
    {
        // Test C (core regression): disconnecting a connection with many
        // account subscriptions must NOT block subsequent operations or
        // publishing. The teardown is now posted to a JobQueue job
        // (scheduleAccountCleanup), so it runs off the disconnect thread.
        testcase("async teardown does not stall publishing");

        using namespace std::chrono_literals;
        using namespace jtx;
        Env env{*this, singleThreadIo(envconfig())};

        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        BEAST_EXPECT(env.syncClose());

        // A second, long-lived subscriber to alice that must keep receiving
        // publishes after the first connection disconnects.
        auto wscLive = makeWSClient(env.app().config());
        {
            json::Value jv{json::ValueType::Object};
            jv[jss::accounts] = json::ValueType::Array;
            jv[jss::accounts].append(alice.human());
            auto const r = wscLive->invoke("subscribe", jv);
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // A connection that subscribes to many accounts, then disconnects. A
        // few thousand entries is enough to be a real teardown while still
        // running fast in CI.
        constexpr std::size_t kBulk = 3000;
        {
            auto wscBulk = makeWSClient(env.app().config());
            auto const r =
                wscBulk->invoke("subscribe", accountsRequest(makeAccountStrings(kBulk, 10)));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
            // Destroying the client closes the WS connection, which destroys
            // the server-side InfoSub and posts the chunked async cleanup job.
            // WSClient exposes no explicit close(); resetting the owning
            // unique_ptr is the disconnect path.
            wscBulk.reset();
        }

        // Immediately after the disconnect, an unrelated operation completes
        // promptly (it would block for seconds with inline teardown). This is a
        // cheap liveness check; the publish assertion below is the real proof.
        {
            auto const info = env.app().getOPs().getServerInfo(false, true, false);
            BEAST_EXPECT(info.isMember(jss::server_state));
        }

        // The live subscriber still receives a published transaction for alice
        // within a short timeout, proving account-publishing was not stalled by
        // the concurrent teardown.
        {
            env(pay(env.master, alice, XRP(100)));
            BEAST_EXPECT(env.syncClose());
            BEAST_EXPECT(wscLive->findMsg(5s, [&](auto const& jv) {
                return jv.isMember(jss::transaction) &&
                    jv[jss::transaction][jss::TransactionType] == jss::Payment &&
                    jv[jss::transaction][jss::Destination] == alice.human();
            }));
        }

        wscLive->invoke("unsubscribe", accountsRequest({alice.human()}));
    }

    void
    testResubscribeAfterDisconnect()
    {
        // Test D (Phase 3 correctness): connection A subscribes to account X
        // and disconnects (async cleanup pending, keyed on A's seq). A new
        // connection B subscribes to X and MUST still receive publishes for X -
        // A's deferred, seq-keyed cleanup must not remove B's subscription.
        testcase("re-subscribe after disconnect still delivers");

        using namespace std::chrono_literals;
        using namespace jtx;
        Env env{*this, singleThreadIo(envconfig())};

        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        BEAST_EXPECT(env.syncClose());

        // Connection A subscribes to alice, then disconnects. A also subscribes
        // to a bulk set so its deferred cleanup is non-trivial and races with B.
        {
            auto wscA = makeWSClient(env.app().config());
            auto bulk = makeAccountStrings(2000, 10);
            bulk.push_back(alice.human());
            auto const r = wscA->invoke("subscribe", accountsRequest(bulk));
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
            // Disconnect A by destroying its client (no explicit close()).
            wscA.reset();
        }

        // Connection B (a new InfoSub with a distinct seq) subscribes to alice.
        auto wscB = makeWSClient(env.app().config());
        {
            json::Value jv{json::ValueType::Object};
            jv[jss::accounts] = json::ValueType::Array;
            jv[jss::accounts].append(alice.human());
            auto const r = wscB->invoke("subscribe", jv);
            BEAST_EXPECTS(r[jss::status] == "success", to_string(r));
        }

        // A publish for alice must reach B. If A's seq-keyed cleanup had wrongly
        // removed the shared alice entry, B would receive nothing.
        {
            env(pay(env.master, alice, XRP(100)));
            BEAST_EXPECT(env.syncClose());
            BEAST_EXPECT(wscB->findMsg(5s, [&](auto const& jv) {
                return jv.isMember(jss::transaction) &&
                    jv[jss::transaction][jss::TransactionType] == jss::Payment &&
                    jv[jss::transaction][jss::Destination] == alice.human();
            }));
        }

        wscB->invoke("unsubscribe", accountsRequest({alice.human()}));
    }

    /**
     * A `subscribe` request for one stream.
     *
     * @param stream The stream to name.
     * @param apiVersion The `api_version` to name, or none.
     * @return The request parameters.
     */
    static json::Value
    streamRequest(char const* stream, std::optional<unsigned> apiVersion = std::nullopt)
    {
        json::Value jv;
        jv[jss::streams] = json::ValueType::Array;
        jv[jss::streams].append(stream);
        if (apiVersion)
            jv[jss::api_version] = *apiVersion;
        return jv;
    }

    /**
     * A predicate that selects a message by its type, or a notification by
     * its method.
     *
     * @param type The `type` to match.
     * @return The predicate, for `findMsg`.
     */
    static std::function<bool(json::Value const&)>
    ofType(char const* type)
    {
        return [type](json::Value const& jv) { return legacyForm(jv)[jss::type] == type; };
    }

    /**
     * Asserts that a `subscribe` reply is the refusal of a second API version.
     *
     * @param reply The reply, as `WSClient::invoke` returns it.
     * @param message The expected `error_message`.
     * @param location The caller, for a failure.
     */
    void
    expectVersionConflict(
        json::Value const& reply,
        std::string const& message,
        std::source_location const location = std::source_location::current())
    {
        // `invoke` nests an error reply under `result`.
        checkErrorValue(
            *this,
            memberOf(reply, jss::result),
            "apiVersionConflict",
            RpcApiVersionConflict,
            message,
            location);
    }

    /**
     * The message of the refusal on a connection.
     *
     * @param fixed The version of the connection.
     * @return The `error_message`.
     */
    static std::string
    connectionConflict(unsigned fixed)
    {
        return std::format(
            "Subscriptions on this connection are served at api_version {}; use a new connection.",
            fixed);
    }

    /**
     * The message of the refusal for a webhook url.
     *
     * @param fixed The version of the url.
     * @return The `error_message`.
     */
    static std::string
    urlConflict(unsigned fixed)
    {
        return std::format("Subscriptions on this url are served at api_version {}.", fixed);
    }

    /**
     * Sends a `subscribe` request through Env::rpc.
     *
     * @param env The server.
     * @param request The parameters of the request.
     * @return The payload of the reply, as rpcPayload() gives it.
     */
    static json::Value
    subscribeByRpc(jtx::Env& env, json::Value const& request)
    {
        return rpcPayload(env.rpc("json", "subscribe", to_string(request)));
    }

    void
    testPathFindStatusAtApiVersion3()
    {
        testcase("A path_find status reply has no status member at API version 3");

        using namespace jtx;

        Env env{*this, singleThreadIo(envconfig())};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10000), alice, bob);
        env.close();

        // `path_find` is the one handler that writes `status` into its result. invokeRaw() returns
        // the message as it arrived.
        for (auto const apiVersion : {2u, 3u})
        {
            auto wsc = makeWSClient(env.app().config(), true, 2, {}, apiVersion);
            json::Value create;
            create[jss::subcommand] = "create";
            create[jss::source_account] = alice.human();
            create[jss::destination_account] = bob.human();
            create[jss::destination_amount] = "100000000";
            BEAST_EXPECT(wsc->invokeRaw("path_find", create));

            json::Value status;
            status[jss::subcommand] = "status";
            // A null value stands for no reply.
            auto const reply = wsc->invokeRaw("path_find", status).value_or(json::Value{});
            auto const label = to_string(reply);
            auto const& result = memberOf(reply, jss::result);
            BEAST_EXPECTS(result.isMember(jss::alternatives), label);
            BEAST_EXPECTS(memberOf(reply, jss::type) == jss::response, label);
            if (rpc::isSpecVersion(apiVersion))
            {
                BEAST_EXPECTS(memberOf(reply, jss::jsonrpc) == rpc::kJsonRpcVersion, label);
                BEAST_EXPECTS(!memberOf(reply, jss::id).isNull(), label);
                BEAST_EXPECTS(!reply.isMember(jss::status), label);
                BEAST_EXPECTS(!result.isMember(jss::status), label);
            }
            else
            {
                BEAST_EXPECTS(memberOf(reply, jss::status) == jss::success, label);
            }
        }
    }

    void
    testOneApiVersionPerConnection()
    {
        testcase("A connection subscribes at one API version only");

        using namespace std::chrono_literals;
        using namespace jtx;

        Env env{*this, singleThreadIo(envconfig())};

        // A second request at another version is refused, and the first subscription publishes.
        // A request with no version names version 1.
        struct Pair
        {
            std::optional<unsigned> first;
            unsigned second = 0;
        };
        for (auto const& [first, second] : {
                 Pair{.first = 3u, .second = 1u},
                 Pair{.first = 1u, .second = 2u},
                 Pair{.first = std::nullopt, .second = 2u},
             })
        {
            auto wsc = makeWSClient(env.app().config());

            auto const accepted = wsc->invoke("subscribe", streamRequest("ledger", first));
            BEAST_EXPECTS(accepted[jss::status] == jss::success, to_string(accepted));

            expectVersionConflict(
                wsc->invoke("subscribe", streamRequest("transactions", second)),
                connectionConflict(first.value_or(1u)));

            // The transaction events of a ledger follow its `ledgerClosed` event. So when the
            // event of the second ledger is here, each event of the first ledger is here too.
            env(noop(env.master));
            for (auto ledger = 0; ledger < 2; ++ledger)
            {
                BEAST_EXPECT(env.syncClose());
                BEAST_EXPECT(wsc->findMsg(5s, ofType("ledgerClosed")));
            }
            BEAST_EXPECT(!wsc->findMsg(0s, ofType("transaction")));
        }

        // The version stays when the connection has no subscription left. The `unsubscribe`
        // names another version and is served.
        {
            auto wsc = makeWSClient(env.app().config());
            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("ledger", 3u))[jss::status] == jss::success);

            auto const unsubscribed = wsc->invoke("unsubscribe", streamRequest("ledger", 1u));
            BEAST_EXPECTS(unsubscribed[jss::status] == jss::success, to_string(unsubscribed));

            expectVersionConflict(
                wsc->invoke("subscribe", streamRequest("ledger", 1u)), connectionConflict(3u));
        }

        // Two streams at one version on one connection are both served.
        {
            auto wsc = makeWSClient(env.app().config());
            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("ledger", 3u))[jss::status] == jss::success);
            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("transactions", 3u))[jss::status] ==
                jss::success);
        }

        // A request that is not a `subscribe` is answered at the version that it names.
        {
            auto wsc = makeWSClient(env.app().config());
            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("ledger", 3u))[jss::status] == jss::success);

            // `tx_history` runs at version 1 and writes `index`. Version 2 does not have it.
            auto const txHistory = [](unsigned apiVersion) {
                json::Value jv;
                jv[jss::start] = 0u;
                jv[jss::api_version] = apiVersion;
                return jv;
            };
            auto const atV1 = wsc->invoke("tx_history", txHistory(1u));
            BEAST_EXPECTS(atV1[jss::status] == jss::success, to_string(atV1));
            BEAST_EXPECTS(atV1[jss::result].isMember(jss::index), to_string(atV1));

            auto const atV2 = wsc->invoke("tx_history", txHistory(2u));
            BEAST_EXPECTS(atV2[jss::error] == "unknownCmd", to_string(atV2));

            json::Value atV3;
            atV3[jss::api_version] = 3u;
            BEAST_EXPECT(wsc->invoke("ledger_closed", atV3)[jss::status] == jss::success);
        }

        // Requests at two versions on a connection with no subscription set no version.
        {
            auto wsc = makeWSClient(env.app().config());

            json::Value atV1;
            atV1[jss::api_version] = 1u;
            BEAST_EXPECT(wsc->invoke("ledger_closed", atV1)[jss::status] == jss::success);

            json::Value atV3;
            atV3[jss::api_version] = 3u;
            BEAST_EXPECT(wsc->invoke("ledger_closed", atV3)[jss::status] == jss::success);

            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("ledger", 1u))[jss::status] == jss::success);
        }

        // A `path_find` request fixes no version.
        {
            auto wsc = makeWSClient(env.app().config());

            json::Value status;
            status[jss::subcommand] = "status";
            status[jss::api_version] = 2u;
            auto const noRequest = wsc->invoke("path_find", status);
            BEAST_EXPECTS(noRequest[jss::error] == "noPathRequest", to_string(noRequest));

            BEAST_EXPECT(
                wsc->invoke("subscribe", streamRequest("ledger", 1u))[jss::status] == jss::success);
        }
    }

    /**
     * A `subscribe` request for one stream of a webhook.
     *
     * @param url The url of the webhook.
     * @param apiVersion The `api_version` to name.
     * @param stream The stream to name.
     * @return The request parameters.
     */
    static json::Value
    urlRequest(std::string const& url, unsigned apiVersion, char const* stream = "ledger")
    {
        json::Value jv = streamRequest(stream, apiVersion);
        jv[jss::url] = url;
        return jv;
    }

    void
    testAFailedSubscribeFixesTheVersion()
    {
        testcase("A subscribe that fails fixes the API version of the connection");

        using namespace jtx;

        {
            // No admin role, and room for two subscriptions on a connection.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->maxSubscriptionsPerConnection = 2;
                        return singleThreadIo(noAdmin(std::move(cfg)));
                    })};

            auto const atVersion1 = [](json::Value request) {
                request[jss::api_version] = 1u;
                return request;
            };

            struct Case
            {
                char const* label;
                json::Value request;
                char const* error;
            };
            for (auto const& [label, request, error] : {
                     Case{
                         .label = "unknown stream",
                         .request = streamRequest("ledgr", 1u),
                         .error = "malformedStream",
                     },
                     Case{
                         .label = "peer_status with no admin role",
                         .request = streamRequest("peer_status", 1u),
                         .error = "noPermission",
                     },
                     Case{
                         .label = "malformed account",
                         .request = atVersion1(accountsRequest({"x"})),
                         .error = "actMalformed",
                     },
                     Case{
                         .label = "more MPT issuances than the cap",
                         .request = atVersion1(mptIssuancesRequest(makeMPTIssuanceStrings(3))),
                         .error = "invalidParams",
                     },
                     Case{
                         .label = "malformed account history",
                         .request = atVersion1(accountHistoryRequest("x")),
                         .error = "invalidParams",
                     },
                 })
            {
                auto wsc = makeWSClient(env.app().config());

                auto const failed = wsc->invoke("subscribe", request);
                BEAST_EXPECTS(
                    failed[jss::error] == error, std::format("{} {}", label, to_string(failed)));

                expectVersionConflict(
                    wsc->invoke("subscribe", streamRequest("transactions", 2u)),
                    connectionConflict(1u));
            }
        }

        // A request that fails before its subscriber is found fixes no version.
        StandInHttpServer const webhook;
        Env env{*this, withAdminCredentials(envconfig())};
        auto const subscribe = [&env](json::Value const& request) {
            return post(env, makeRequest("subscribe", request));
        };
        auto const withLogin = [](json::Value request) {
            request[jss::admin_user] = kConfiguredUser;
            request[jss::admin_password] = kConfiguredPassword;
            return request;
        };

        // A request over HTTP has no connection, so it must name a `url`.
        auto const noSubscriber = subscribe(withLogin(streamRequest("ledger", 1u)));
        BEAST_EXPECTS(
            memberOf(noSubscriber.json, jss::result)[jss::error] == "invalidParams",
            noSubscriber.body);

        // A `url` with no admin role is refused. The `url` then accepts another version.
        auto const noRole = subscribe(urlRequest(webhook.url(), 1u));
        BEAST_EXPECTS(
            memberOf(noRole.json, jss::result)[jss::error] == "noPermission", noRole.body);
        auto const served = subscribe(withLogin(urlRequest(webhook.url(), 2u)));
        BEAST_EXPECTS(memberOf(served.json, jss::result)[jss::status] == jss::success, served.body);

        // A `url` that makes no subscriber gets the same refusal at each version.
        for (auto const apiVersion : {1u, 2u})
        {
            auto const refused = subscribe(withLogin(urlRequest("not a url", apiVersion)));
            BEAST_EXPECTS(
                memberOf(refused.json, jss::result)[jss::error] == "invalidParams",
                std::format("{} {}", apiVersion, refused.body));
        }
    }

    void
    testOneApiVersionPerUrl()
    {
        testcase("A webhook url subscribes at one API version only");

        using namespace jtx;

        // Receives each post of the subscription.
        StandInHttpServer const webhook;
        Env env{*this};
        auto const url = webhook.url();
        auto const expectUrlConflict = [&](json::Value const& reply, unsigned fixed) {
            checkErrorValue(
                *this, reply, "apiVersionConflict", RpcApiVersionConflict, urlConflict(fixed));
        };

        // A request that fails after the subscriber of the url exists fixes its version.
        auto const failed = subscribeByRpc(env, urlRequest(url, 1u, "ledgr"));
        BEAST_EXPECTS(failed[jss::error] == "malformedStream", to_string(failed));
        expectUrlConflict(subscribeByRpc(env, urlRequest(url, 3u)), 1u);

        // An `unsubscribe` of the url removes the subscriber, and its version with it.
        env.rpc("json", "unsubscribe", to_string(urlRequest(url, 1u)));

        auto const first = subscribeByRpc(env, urlRequest(url, 3u));
        BEAST_EXPECTS(first[jss::status] == jss::success, to_string(first));
        expectUrlConflict(subscribeByRpc(env, urlRequest(url, 1u)), 3u);

        env.rpc("json", "unsubscribe", to_string(urlRequest(url, 1u)));

        auto const again = subscribeByRpc(env, urlRequest(url, 1u));
        BEAST_EXPECTS(again[jss::status] == jss::success, to_string(again));
    }

    void
    testARefusedSubscribeKeepsTheWebhookLogin()
    {
        testcase("A refused subscribe does not change the login of a webhook");

        using namespace jtx;

        // Receives each post of the subscription.
        StandInHttpServer webhook;
        Env env{*this, singleThreadIo(envconfig())};

        json::Value make = urlRequest(webhook.url(), 1u);
        make[jss::url_username] = "a";
        make[jss::url_password] = "p1";
        auto const made = subscribeByRpc(env, make);
        BEAST_EXPECTS(made[jss::status] == jss::success, to_string(made));

        // A request for the same url with another login.
        auto const change = [&webhook](unsigned apiVersion) {
            json::Value request = urlRequest(webhook.url(), apiVersion);
            request[jss::username] = "b";
            request[jss::password] = "p2";
            return request;
        };
        checkErrorValue(
            *this,
            subscribeByRpc(env, change(2u)),
            "apiVersionConflict",
            RpcApiVersionConflict,
            urlConflict(1u));

        // The event of the next ledger has the login of the first request.
        BEAST_EXPECT(env.syncClose());
        auto const afterRefusal = webhook.requests(1);
        if (BEAST_EXPECT(!afterRefusal.empty()))
        {
            BEAST_EXPECTS(
                afterRefusal.back().authorization == basicAuthorization("a:p1"),
                afterRefusal.back().authorization);
        }

        // A request at the version of the url changes the login.
        auto const accepted = subscribeByRpc(env, change(1u));
        BEAST_EXPECTS(accepted[jss::status] == jss::success, to_string(accepted));

        BEAST_EXPECT(env.syncClose());
        auto const afterChange = webhook.requests(afterRefusal.size() + 1);
        if (BEAST_EXPECT(afterChange.size() > afterRefusal.size()))
        {
            BEAST_EXPECTS(
                afterChange.back().authorization == basicAuthorization("b:p2"),
                afterChange.back().authorization);
        }
    }

    void
    testASubscribeChangesTheWebhookLoginByVersion()
    {
        testcase("A subscribe changes the login of a webhook with the fields of its API version");

        using namespace jtx;

        // From rpc::kApiMinimumSpecVersion `url_username` and `url_password` change the login of
        // the subscriber of a url. Below that version only `username` and `password` change it.
        struct Case
        {
            unsigned apiVersion;
            // The fields of the second request that hold the login `b:p2`.
            json::StaticString username;
            json::StaticString password;
            // The login that the stand-in receives after the second request.
            char const* received;
        };
        for (auto const& [apiVersion, username, password, received] : {
                 Case{
                     .apiVersion = 1u,
                     .username = jss::url_username,
                     .password = jss::url_password,
                     .received = "a:p1",
                 },
                 Case{
                     .apiVersion = 1u,
                     .username = jss::username,
                     .password = jss::password,
                     .received = "b:p2",
                 },
                 Case{
                     .apiVersion = 2u,
                     .username = jss::url_username,
                     .password = jss::url_password,
                     .received = "a:p1",
                 },
                 Case{
                     .apiVersion = 2u,
                     .username = jss::username,
                     .password = jss::password,
                     .received = "b:p2",
                 },
                 Case{
                     .apiVersion = 3u,
                     .username = jss::url_username,
                     .password = jss::url_password,
                     .received = "b:p2",
                 },
             })
        {
            // Receives each post of the subscription.
            StandInHttpServer webhook;
            Env env{*this, singleThreadIo(envconfig())};

            auto const label = [&](std::string const& text) {
                return std::format("{} {}: {}", apiVersion, username.cStr(), text);
            };

            json::Value make = urlRequest(webhook.url(), apiVersion);
            make[jss::url_username] = "a";
            make[jss::url_password] = "p1";
            auto const made = subscribeByRpc(env, make);
            BEAST_EXPECTS(made[jss::status] == jss::success, label(to_string(made)));

            BEAST_EXPECT(env.syncClose());
            auto const first = webhook.requests(1);
            if (BEAST_EXPECTS(!first.empty(), label("no post")))
            {
                BEAST_EXPECTS(
                    first.back().authorization == basicAuthorization("a:p1"),
                    label(first.back().authorization));
            }

            // A request for the same url with another login.
            json::Value change = urlRequest(webhook.url(), apiVersion);
            change[username] = "b";
            change[password] = "p2";
            auto const changed = subscribeByRpc(env, change);
            BEAST_EXPECTS(changed[jss::status] == jss::success, label(to_string(changed)));

            BEAST_EXPECT(env.syncClose());
            auto const second = webhook.requests(first.size() + 1);
            if (BEAST_EXPECTS(second.size() > first.size(), label("no post")))
            {
                BEAST_EXPECTS(
                    second.back().authorization == basicAuthorization(received),
                    label(second.back().authorization));
            }
        }
    }

    void
    testProposedStreamsFollowTheConnectionVersion()
    {
        testcase("transactions_proposed and accounts_proposed publish at the connection's version");

        using namespace std::chrono_literals;
        using namespace jtx;

        Account const alice{"alice"};

        for (auto const apiVersion : {1u, 2u, 3u})
        {
            auto const label = std::to_string(apiVersion);

            Env env{*this, singleThreadIo(envconfig())};
            env.fund(XRP(10000), alice);
            BEAST_EXPECT(env.syncClose());

            // One connection for each subscription, so that each message has one publisher.
            auto stream = makeWSClient(env.app().config());
            auto const streamReply =
                stream->invoke("subscribe", streamRequest("transactions_proposed", apiVersion));
            BEAST_EXPECTS(streamReply[jss::status] == jss::success, to_string(streamReply));

            auto account = makeWSClient(env.app().config());
            json::Value accountRequest;
            accountRequest[jss::accounts_proposed] = json::ValueType::Array;
            accountRequest[jss::accounts_proposed].append(alice.human());
            accountRequest[jss::api_version] = apiVersion;
            auto const accountReply = account->invoke("subscribe", accountRequest);
            BEAST_EXPECTS(accountReply[jss::status] == jss::success, to_string(accountReply));

            // Version 1 nests the transaction under `transaction` with its hash inside. A later
            // version nests it under `tx_json` and has `hash` at the top level.
            // From version 3 the message is a notification with the members of version 2.
            auto const hasShape = [apiVersion](json::Value const& received, bool validated) {
                if (isNotification(received) != rpc::isSpecVersion(apiVersion))
                    return false;
                auto const jv = legacyForm(received);
                if (jv[jss::type] != "transaction" || jv[jss::validated].asBool() != validated)
                    return false;
                if (apiVersion == 1)
                {
                    return jv[jss::transaction][jss::TransactionType] == jss::AccountSet &&
                        jv[jss::transaction].isMember(jss::hash) && !jv.isMember(jss::tx_json) &&
                        !jv.isMember(jss::hash);
                }
                return jv[jss::tx_json][jss::TransactionType] == jss::AccountSet &&
                    jv.isMember(jss::hash) && !jv.isMember(jss::transaction);
            };

            auto const subscribers = std::to_array<std::pair<std::string, WSClient*>>(
                {{"transactions_proposed", stream.get()}, {"accounts_proposed", account.get()}});

            env(noop(alice));

            // The proposed transaction, on each subscription.
            for (auto const& [name, wsc] : subscribers)
            {
                auto const proposed = wsc->getMsg(5s);
                BEAST_EXPECTS(
                    proposed && hasShape(*proposed, false),
                    std::format(
                        "{} {} {}", label, name, proposed ? to_string(*proposed) : "no message"));
            }

            BEAST_EXPECT(env.syncClose());

            // The validated transaction, on each subscription.
            for (auto const& [name, wsc] : subscribers)
            {
                auto const validated = wsc->getMsg(5s);
                BEAST_EXPECTS(
                    validated && hasShape(*validated, true),
                    std::format(
                        "{} {} {}", label, name, validated ? to_string(*validated) : "no message"));
            }
        }
    }

    void
    testConsensusNeedsNoAdminRole()
    {
        testcase("consensus accepts a subscription with no admin role");

        using namespace test::jtx;

        Env env{*this, singleThreadIo(noAdmin(envconfig()))};

        auto wsc = makeWSClient(env.app().config());
        auto const accepted = wsc->invoke("subscribe", streamRequest("consensus"));
        BEAST_EXPECTS(accepted[jss::result][jss::status] == jss::success, to_string(accepted));
    }

    void
    testSubMPT()
    {
        // subscribe to multiple MPTs
        testcase("SubMPT");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env(*this);

        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};
        Account const dan{"dan"};

        auto wsc = makeWSClient(env.app().config());

        MPTTester mptAlice(env, alice, {.holders = {bob}});
        MPTTester mptCarol(env, carol, {.holders = {dan}});

        // Transfer fee is 10%
        mptAlice.create(
            {.transferFee = 10'000, .ownerCount = 1, .flags = tfMPTCanTransfer | tfMPTCanLock});
        mptCarol.create({.ownerCount = 1, .flags = tfMPTCanTransfer});

        json::Value stream;
        stream = json::ValueType::Object;
        stream[jss::mpt_issuances] = json::ValueType::Array;
        stream[jss::mpt_issuances].append(to_string(mptAlice.issuanceID()));
        stream[jss::mpt_issuances].append(to_string(mptCarol.issuanceID()));
        auto jv = wsc->invoke("subscribe", stream);
        BEAST_EXPECT(jv[jss::status] == "success");

        // bob create MPToken
        mptAlice.authorize({.account = bob});
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == bob.human() &&
                jv[jss::transaction][jss::Flags] == 0 &&
                jv[jss::transaction][sfMPTokenIssuanceID.jsonName] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::TransactionType] == "MPTokenAuthorize" &&
                jv[jss::type] == "transaction";
        }));

        // dan create MPToken
        mptCarol.authorize({.account = dan});
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == dan.human() &&
                jv[jss::transaction][jss::Flags] == 0 &&
                jv[jss::transaction][sfMPTokenIssuanceID.jsonName] ==
                to_string(mptCarol.issuanceID()) &&
                jv[jss::transaction][jss::Sequence] == 5 &&
                jv[jss::transaction][jss::TransactionType] == "MPTokenAuthorize" &&
                jv[jss::type] == "transaction";
        }));

        // subscribe stream sees alice's MPT
        mptAlice.pay(alice, bob, 2000);
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == alice.human() &&
                jv[jss::transaction][jss::Amount][jss::mpt_issuance_id] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::Amount][jss::value] == "2000" &&
                jv[jss::transaction][jss::DeliverMax][jss::mpt_issuance_id] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::DeliverMax][jss::value] == "2000" &&
                jv[jss::transaction][jss::Destination] == bob.human() &&
                jv[jss::transaction][jss::Flags] == tfFullyCanonicalSig &&
                jv[jss::transaction][jss::TransactionType] == "Payment" &&
                jv[jss::type] == "transaction";
        }));

        // subscribe stream sees carol's MPT
        mptCarol.pay(carol, dan, 1000);
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == carol.human() &&
                jv[jss::transaction][jss::Amount][jss::mpt_issuance_id] ==
                to_string(mptCarol.issuanceID()) &&
                jv[jss::transaction][jss::Amount][jss::value] == "1000" &&
                jv[jss::transaction][jss::DeliverMax][jss::mpt_issuance_id] ==
                to_string(mptCarol.issuanceID()) &&
                jv[jss::transaction][jss::DeliverMax][jss::value] == "1000" &&
                jv[jss::transaction][jss::Destination] == dan.human() &&
                jv[jss::transaction][jss::Flags] == tfFullyCanonicalSig &&
                jv[jss::transaction][jss::Sequence] == 6 &&
                jv[jss::transaction][jss::TransactionType] == "Payment" &&
                jv[jss::type] == "transaction";
        }));

        // subscribe stream sees alice's MPT lock
        mptAlice.set({.account = alice, .flags = tfMPTLock});
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == alice.human() &&
                jv[jss::transaction][jss::Flags] == tfMPTLock &&
                jv[jss::transaction][sfMPTokenIssuanceID.jsonName] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::TransactionType] == "MPTokenIssuanceSet" &&
                jv[jss::type] == "transaction";
        }));

        // subscribe stream sees alice's MPT unlock
        mptAlice.set({.account = alice, .flags = tfMPTUnlock});
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == alice.human() &&
                jv[jss::transaction][jss::Flags] == tfMPTUnlock &&
                jv[jss::transaction][sfMPTokenIssuanceID.jsonName] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::TransactionType] == "MPTokenIssuanceSet" &&
                jv[jss::type] == "transaction";
        }));

        // unsub alice's MPT from the stream
        json::Value unsubStream;
        unsubStream = json::ValueType::Object;
        unsubStream[jss::mpt_issuances] = json::ValueType::Array;
        unsubStream[jss::mpt_issuances].append(to_string(mptAlice.issuanceID()));
        auto unsubJv = wsc->invoke("unsubscribe", unsubStream);
        BEAST_EXPECT(unsubJv[jss::status] == "success");

        // bob pays alice, this txn should no longer be sent by the stream
        mptAlice.pay(bob, alice, 500);

        // we don't expect to find alice's mpt in the stream
        BEAST_EXPECT(!wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::transaction][jss::Amount][jss::mpt_issuance_id] ==
                to_string(mptAlice.issuanceID()) &&
                jv[jss::transaction][jss::Amount][jss::value] == "500";
        }));

        // this txn should be seen
        mptCarol.pay(dan, carol, 100);

        // only carol's MPT txn will be seen
        BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
            return jv[jss::engine_result] == "tesSUCCESS" &&
                jv[jss::transaction][jss::Account] == dan.human() &&
                jv[jss::transaction][jss::Amount][jss::mpt_issuance_id] ==
                to_string(mptCarol.issuanceID()) &&
                jv[jss::transaction][jss::Amount][jss::value] == "100" &&
                jv[jss::transaction][jss::DeliverMax][jss::mpt_issuance_id] ==
                to_string(mptCarol.issuanceID()) &&
                jv[jss::transaction][jss::DeliverMax][jss::value] == "100" &&
                jv[jss::transaction][jss::Destination] == carol.human() &&
                jv[jss::transaction][jss::Flags] == tfFullyCanonicalSig &&
                jv[jss::transaction][jss::TransactionType] == "Payment" &&
                jv[jss::type] == "transaction";
        }));
    }

    void
    testSubMPTBatch()
    {
        // MPTs destroyed by the inner transactions of a Batch are still seen by
        // the stream. An MPTokenIssuance entry does not carry its own issuance
        // id, so this exercises deriving the id from the metadata.
        testcase("SubMPT batch");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env(*this);

        Account const alice{"alice"};

        auto wsc = makeWSClient(env.app().config());

        // A Batch requires at least two inner transactions, so destroy two
        // issuances at once.
        MPTTester mptAlice1(env, alice, MPTInit{});
        mptAlice1.create({.ownerCount = 1});
        auto const mptID1 = mptAlice1.issuanceID();

        MPTTester mptAlice2(env, alice, MPTInit{.fund = false});
        mptAlice2.create({.ownerCount = 2});
        auto const mptID2 = mptAlice2.issuanceID();

        json::Value stream;
        stream = json::ValueType::Object;
        stream[jss::mpt_issuances] = json::ValueType::Array;
        stream[jss::mpt_issuances].append(to_string(mptID1));
        stream[jss::mpt_issuances].append(to_string(mptID2));
        auto const jv = wsc->invoke("subscribe", stream);
        BEAST_EXPECT(jv[jss::status] == "success");

        // destroy both issuances from inside a Batch
        auto const seq = env.seq(alice);
        auto const batchFee = batch::calcBatchFee(env, 0, 2);
        env(batch::outer(alice, seq, batchFee, tfAllOrNothing),
            batch::Inner(mptAlice1.destroyJV({.issuer = alice, .id = mptID1}), seq + 1),
            batch::Inner(mptAlice2.destroyJV({.issuer = alice, .id = mptID2}), seq + 2));
        env.close();

        // each inner transaction is published on the stream for its own issuance
        for (auto const& mptID : {mptID1, mptID2})
        {
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::engine_result] == "tesSUCCESS" &&
                    jv[jss::transaction][jss::Account] == alice.human() &&
                    jv[jss::transaction][sfMPTokenIssuanceID.jsonName] == to_string(mptID) &&
                    jv[jss::transaction][jss::TransactionType] == "MPTokenIssuanceDestroy" &&
                    jv[jss::type] == "transaction";
            }));
        }

        // the outer Batch transaction is not itself published on the stream;
        // only the inner transactions touch the issuances
        BEAST_EXPECT(!wsc->findMsg(1s, [](auto const& jv) {
            return jv[jss::transaction][jss::TransactionType] == "Batch";
        }));

        json::Value unsubStream;
        unsubStream = json::ValueType::Object;
        unsubStream[jss::mpt_issuances] = json::ValueType::Array;
        unsubStream[jss::mpt_issuances].append(to_string(mptID1));
        unsubStream[jss::mpt_issuances].append(to_string(mptID2));
        BEAST_EXPECT(wsc->invoke("unsubscribe", unsubStream)[jss::status] == "success");
    }

    void
    testSubMPTAmountFields()
    {
        testcase("SubMPT amount fields");
        using namespace jtx;
        using namespace std::chrono_literals;

        Env env(*this);
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};

        MPTTester mpt(env, alice, {.holders = {bob, carol}});
        mpt.create({.pay = {{{bob}, 100}}, .flags = kMptDexFlags | tfMPTCanEscrow});

        auto wsc = makeWSClient(env.app().config());
        auto const subscribed =
            wsc->invoke("subscribe", mptIssuancesRequest({to_string(mpt.issuanceID())}));
        BEAST_EXPECT(subscribed[jss::status] == "success");

        auto const expectTransaction = [&](std::string const& type) {
            BEAST_EXPECT(wsc->findMsg(5s, [&](auto const& jv) {
                return jv[jss::engine_result] == "tesSUCCESS" &&
                    jv[jss::transaction][jss::TransactionType] == type &&
                    jv[jss::type] == "transaction";
            }));
        };

        // Created offers carry the issuance only inside their amount fields.
        env(offer(bob, XRP(10), mpt(10)));
        env.close();
        expectTransaction("OfferCreate");

        env(offer(carol, mpt(5), XRP(10)));
        env.close();
        expectTransaction("OfferCreate");

        // Escrow entries similarly carry the issuance in sfAmount.
        auto const baseFee = env.current()->fees().base;
        env(escrow::create(bob, carol, mpt(10)),
            escrow::kFinishTime(env.now() + 1s),
            Fee(baseFee * 150));
        env.close();
        expectTransaction("EscrowCreate");
    }

    /**
     * Makes a manifest of sequence 1 with new keys.
     *
     * @return The manifest, or nullopt when it does not deserialize.
     */
    static std::optional<Manifest>
    makeManifest()
    {
        auto const masterSecret = randomSecretKey();
        auto const masterPublic = derivePublicKey(KeyType::Ed25519, masterSecret);
        auto const [signingPublic, signingSecret] = randomKeyPair(KeyType::Secp256k1);
        return deserializeManifest(base64Decode(
            TrustedPublisherServer::makeManifestString(
                masterPublic, masterSecret, signingPublic, signingSecret, 1)));
    }

    /**
     * Makes the argument of `pubPeerStatus` for one action.
     *
     * @param action The `action` of the event.
     * @return A function that returns the event.
     */
    static std::function<json::Value()>
    peerStatus(char const* action)
    {
        return [action] {
            json::Value jv(json::ValueType::Object);
            jv[jss::action] = action;
            return jv;
        };
    }

    void
    testManifestAndPeerStatusPublish()
    {
        testcase("manifests and peer_status publish one message per subscriber");

        using namespace std::chrono_literals;
        using namespace test::jtx;

        Env env{*this, singleThreadIo(envconfig())};

        auto atV1 = makeWSClient(env.app().config());
        auto atV3 = makeWSClient(env.app().config());
        for (auto const* stream : {"manifests", "peer_status"})
        {
            BEAST_EXPECTS(
                atV1->invoke("subscribe", streamRequest(stream, 1u))[jss::status] == jss::success,
                stream);
            BEAST_EXPECTS(
                atV3->invoke("subscribe", streamRequest(stream, 3u))[jss::status] == jss::success,
                stream);
        }

        auto const manifest = makeManifest();
        if (!manifest)
        {
            fail("The manifest does not deserialize.");
            return;
        }

        auto& ops = env.app().getOPs();
        ops.pubManifest(*manifest);
        ops.pubPeerStatus(peerStatus("CLOSING_LEDGER"));

        // A marker event after the two events. When a connection has the marker, it has each
        // event that the server sent before it.
        ops.pubPeerStatus(peerStatus("ACCEPTED_LEDGER"));
        // Each predicate reads a notification in the form of version 2.
        auto const isMarker = [](json::Value const& received) {
            auto const jv = legacyForm(received);
            return jv[jss::type] == "peerStatusChange" && jv[jss::action] == "ACCEPTED_LEDGER";
        };

        auto const masterKey = toBase58(TokenType::NodePublic, manifest->masterKey);
        auto const isManifest = [&](json::Value const& received) {
            auto const jv = legacyForm(received);
            return jv[jss::type] == "manifestReceived" && jv[jss::master_key] == masterKey &&
                jv[jss::seq] == 1;
        };
        auto const isPeerStatus = [](json::Value const& received) {
            auto const jv = legacyForm(received);
            return jv[jss::type] == "peerStatusChange" && jv[jss::action] == "CLOSING_LEDGER";
        };

        // Each connection receives each event one time.
        for (auto const& [label, wsc] : {
                 std::pair{"version 1", atV1.get()},
                 std::pair{"version 3", atV3.get()},
             })
        {
            BEAST_EXPECTS(wsc->findMsg(5s, isMarker), label);
            BEAST_EXPECTS(wsc->findMsg(0s, isManifest), label);
            BEAST_EXPECTS(wsc->findMsg(0s, isPeerStatus), label);
            BEAST_EXPECTS(!wsc->findMsg(0s, ofType("manifestReceived")), label);
            BEAST_EXPECTS(!wsc->findMsg(0s, ofType("peerStatusChange")), label);
        }
    }

    /**
     * The members of a message, each with the kind of its value, in the order
     * of the names.
     *
     * @param message A stream message.
     * @return For example `ledger_index:number type:string`.
     */
    static std::string
    memberKinds(json::Value const& message)
    {
        if (!message.isObject())
            return "not an object";

        auto const kind = [](json::Value const& value) -> std::string_view {
            if (value.isString())
                return "string";
            if (value.isBool())
                return "bool";
            if (value.isArray())
                return "array";
            if (value.isObject())
                return "object";
            if (value.isNull())
                return "null";
            return "number";
        };

        std::string kinds;
        for (auto const& name : message.getMemberNames())
        {
            if (!kinds.empty())
                kinds += ' ';
            kinds += std::format("{}:{}", name, kind(message[name]));
        }
        return kinds;
    }

    /**
     * Reports whether a message is a JSON-RPC 2.0 notification.
     *
     * @param message A message of a subscription.
     * @return True for an object with exactly `jsonrpc` "2.0", a string
     *         `method` and an object `params`.
     */
    static bool
    isNotification(json::Value const& message)
    {
        return memberKinds(message) == "jsonrpc:string method:string params:object" &&
            message[jss::jsonrpc] == rpc::kJsonRpcVersion;
    }

    /**
     * Returns a notification in the form of API version 2: its `params` with
     * its `method` as the `type`.
     *
     * @param message A message of a subscription.
     * @return The form of version 2, or @p message when it has no `method`
     *         and no object `params`.
     */
    static json::Value
    legacyForm(json::Value const& message)
    {
        if (!message.isObject() || !message.isMember(jss::method) ||
            !message[jss::params].isObject())
            return message;

        json::Value legacy = message[jss::params];
        legacy[jss::type] = message[jss::method];
        return legacy;
    }

    /**
     * A predicate that selects a transaction message, or the notification of
     * one.
     *
     * @param transactionType The `TransactionType` to match.
     * @param validated The `validated` member to match.
     * @return The predicate, for `findMsg`.
     */
    static std::function<bool(json::Value const&)>
    ofTransaction(std::string const& transactionType, bool validated)
    {
        return [transactionType, validated](json::Value const& received) {
            auto const jv = legacyForm(received);
            // The transaction is in `transaction` at version 1 and in `tx_json` from version 2.
            auto const& tx = jv.isMember(jss::tx_json) ? jv[jss::tx_json] : jv[jss::transaction];
            return jv[jss::type] == "transaction" && jv[jss::validated] == validated &&
                tx[jss::TransactionType] == transactionType;
        };
    }

    void
    testStreamMessages()
    {
        testcase(
            "A stream message has the members of its API version, and is a notification from "
            "version 3");

        using namespace std::chrono_literals;
        using namespace jtx;

        // The test publishes one message or more on each stream. The whole member list of a
        // message, with the kind of each value, is the contract. A member that a publisher adds
        // or removes fails the test. A subscriber at version 3 must get a notification whose
        // `method` and `params` have the members of the version 2 message. Each stream has two
        // subscribers at version 3, which get the notification of one publish call.

        // A validator publishes a validation for each ledger that it closes.
        Env env{*this, singleThreadIo(envconfig(validator, ""))};
        // The load manager can change the fee, which publishes a `serverStatus` message.
        env.app().getLoadManager().stop();

        Account const gw{"gw"};
        Account const alice{"alice"};
        MPTTester mpt(env, gw, {.holders = {alice}});
        mpt.create({.ownerCount = 1, .flags = tfMPTCanTransfer});
        BEAST_EXPECT(env.syncClose());

        // One connection for each subscription and version, so that each message on a
        // connection has one publisher.
        struct Subscriber
        {
            std::string name;
            unsigned version = 0;
            std::unique_ptr<WSClient> client;
        };
        std::vector<Subscriber> subscribers;
        auto const subscribe = [&](std::string const& name, json::Value const& items) {
            for (auto const version : {3u, 1u, 3u, 2u})
            {
                auto request = items;
                request[jss::api_version] = version;
                auto client = makeWSClient(env.app().config());
                auto const reply = client->invoke("subscribe", request);
                BEAST_EXPECTS(
                    reply[jss::status] == jss::success,
                    std::format("{} {} {}", name, version, to_string(reply)));
                subscribers.emplace_back(name, version, std::move(client));
            }
        };

        for (auto const* stream : {
                 "ledger",
                 "transactions",
                 "transactions_proposed",
                 "validations",
                 "book_changes",
                 "server",
                 "manifests",
                 "peer_status",
             })
        {
            subscribe(stream, streamRequest(stream));
        }
        for (auto const& name : {jss::accounts, jss::accounts_proposed})
        {
            json::Value request;
            request[name] = json::ValueType::Array;
            request[name].append(gw.human());
            subscribe(name.cStr(), request);
        }
        {
            json::Value request;
            auto& book = request[jss::books][0u];
            book[jss::taker_pays][jss::currency] = "USD";
            book[jss::taker_pays][jss::issuer] = gw.human();
            book[jss::taker_gets][jss::currency] = "XRP";
            subscribe("books", request);
        }
        {
            json::Value request;
            request[jss::mpt_issuances][0u] = to_string(mpt.issuanceID());
            subscribe("mpt_issuances", request);
        }
        {
            json::Value request;
            request[jss::account_history_tx_stream][jss::account] = gw.human();
            subscribe("account_history_tx_stream", request);
        }

        // Asserts the members of the message that `select` finds, for each version of `name`.
        // After the first message that does not arrive, the calls that follow do nothing, so a
        // failure does not wait for each later message.
        bool missing = false;
        auto const expectMembers = [&](std::string const& name,
                                       std::string const& event,
                                       std::function<bool(json::Value const&)> const& select,
                                       std::string const& version1,
                                       std::string const& version2) {
            for (auto const& subscriber : subscribers)
            {
                if (subscriber.name != name || missing)
                    continue;
                // With no message the value is null, which has no members. A notification is
                // read in the form of version 2.
                auto const received =
                    subscriber.client->findMsg(5s, select).value_or(json::Value{});
                missing = received.isNull();
                BEAST_EXPECTS(
                    isNotification(received) == rpc::isSpecVersion(subscriber.version),
                    std::format(
                        "{} {} v{}: {}", name, event, subscriber.version, to_string(received)));
                auto const kinds = memberKinds(legacyForm(received));
                BEAST_EXPECTS(
                    kinds == (subscriber.version == 1 ? version1 : version2),
                    std::format("{} {} v{}: {}", name, event, subscriber.version, kinds));
            }
        };

        // The members of a transaction message. Version 1 has the transaction in `transaction`,
        // version 2 has it in `tx_json` with its `hash` beside it.
        std::string const proposed1 =
            "engine_result:string engine_result_code:number engine_result_message:string "
            "ledger_current_index:number status:string transaction:object type:string "
            "validated:bool";
        std::string const proposed2 =
            "engine_result:string engine_result_code:number engine_result_message:string "
            "hash:string ledger_current_index:number status:string tx_json:object type:string "
            "validated:bool";
        std::string const validated1 =
            "close_time_iso:string ctid:string engine_result:string engine_result_code:number "
            "engine_result_message:string ledger_hash:string ledger_index:number meta:object "
            "status:string transaction:object type:string validated:bool";
        std::string const validated2 =
            "close_time_iso:string ctid:string engine_result:string engine_result_code:number "
            "engine_result_message:string hash:string ledger_hash:string ledger_index:number "
            "meta:object status:string tx_json:object type:string validated:bool";

        // The history job sends the transactions of the account before the subscription. The
        // oldest one has `account_history_tx_first`.
        std::string const backfill =
            "account_history_boundary:bool account_history_tx_first:bool "
            "account_history_tx_index:number ";
        expectMembers(
            "account_history_tx_stream",
            "backfill",
            [](json::Value const& jv) {
                return legacyForm(jv).isMember(jss::account_history_tx_first);
            },
            std::format("{}{}", backfill, validated1),
            std::format("{}{}", backfill, validated2));

        auto& feeTrack = env.app().getFeeTrack();
        for (int i = 0; i < 5; ++i)
            feeTrack.raiseLocalFee();
        auto& ops = env.app().getOPs();
        ops.reportFeeChange();
        std::string const server =
            "base_fee:number load_base:number load_factor:number "
            "load_factor_fee_escalation:number load_factor_fee_queue:number "
            "load_factor_fee_reference:number load_factor_server:number server_status:string "
            "type:string";
        expectMembers("server", "fee change", ofType("serverStatus"), server, server);

        auto const manifest = makeManifest();
        if (!manifest)
        {
            fail("The manifest does not deserialize.");
            return;
        }
        ops.pubManifest(*manifest);
        std::string const manifestMembers =
            "manifest:string master_key:string master_signature:string seq:number "
            "signature:string signing_key:string type:string";
        expectMembers(
            "manifests", "manifest", ofType("manifestReceived"), manifestMembers, manifestMembers);

        ops.pubPeerStatus(peerStatus("CLOSING_LEDGER"));
        std::string const peerStatusMembers = "action:string type:string";
        expectMembers(
            "peer_status",
            "status",
            ofType("peerStatusChange"),
            peerStatusMembers,
            peerStatusMembers);

        // One transaction that each transaction stream publishes: an offer of the account.
        env(offer(gw, XRP(10), gw["USD"](10)));
        auto const proposed = ofTransaction("OfferCreate", false);
        expectMembers("transactions_proposed", "proposed", proposed, proposed1, proposed2);
        expectMembers("accounts_proposed", "proposed", proposed, proposed1, proposed2);

        BEAST_EXPECT(env.syncClose());
        auto const validated = ofTransaction("OfferCreate", true);
        std::string const ledger =
            "bytecode_size_limit:number fee_base:number gas_limit:number gas_price:number "
            "ledger_hash:string ledger_index:number ledger_time:number network_id:number "
            "reserve_base:number reserve_inc:number txn_count:number type:string "
            "validated_ledgers:string";
        expectMembers("ledger", "close", ofType("ledgerClosed"), ledger, ledger);
        std::string const bookChanges =
            "changes:array ledger_hash:string ledger_index:number ledger_time:number "
            "type:string validated:bool";
        expectMembers("book_changes", "close", ofType("bookChanges"), bookChanges, bookChanges);
        // Version 1 has the `ledger_index` of a validation as a string.
        auto const validation = [](std::string_view ledgerIndex) {
            return std::format(
                "cookie:string data:string flags:number full:bool ledger_hash:string "
                "ledger_index:{} load_fee:number network_id:number signature:string "
                "signing_time:number type:string validated_hash:string "
                "validation_public_key:string",
                ledgerIndex);
        };
        expectMembers(
            "validations",
            "close",
            ofType("validationReceived"),
            validation("string"),
            validation("number"));
        expectMembers("transactions", "validated", validated, validated1, validated2);
        expectMembers("transactions_proposed", "validated", validated, validated1, validated2);
        expectMembers("accounts", "validated", validated, validated1, validated2);
        expectMembers("books", "validated", validated, validated1, validated2);
        std::string const history =
            "account_history_boundary:bool account_history_tx_index:number ";
        expectMembers(
            "account_history_tx_stream",
            "validated",
            validated,
            std::format("{}{}", history, validated1),
            std::format("{}{}", history, validated2));

        mpt.authorize({.account = alice});
        BEAST_EXPECT(env.syncClose());
        expectMembers(
            "mpt_issuances",
            "validated",
            ofTransaction("MPTokenAuthorize", true),
            validated1,
            validated2);
    }

    void
    testConsensusPhaseMessages()
    {
        testcase("The consensus stream publishes each change of the phase");

        using namespace std::chrono_literals;
        using namespace jtx;

        // With a quorum of no peers, the heartbeat of the server runs the consensus round.
        Env env{*this, singleThreadIo(envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->networkQuorum = 0;
                    return cfg;
                }))};

        auto const versions = {1u, 2u, 3u};
        std::vector<std::pair<unsigned, std::unique_ptr<WSClient>>> clients;
        clients.reserve(versions.size());
        for (auto const version : versions)
        {
            auto client = makeWSClient(env.app().config());
            auto const reply = client->invoke("subscribe", streamRequest("consensus", version));
            BEAST_EXPECTS(
                reply[jss::status] == jss::success,
                std::format("version {}: {}", version, to_string(reply)));
            clients.emplace_back(version, std::move(client));
        }

        // A ledger whose parent closed more than ten minutes ago closes at the next heartbeat,
        // and the phase changes from open to establish. The heartbeat runs each second.
        env.timeKeeper().set(env.now() + 11min);
        env.app().getOPs().setStateTimer();

        for (auto const& [version, client] : clients)
        {
            // With no message the value is null, which has no members. A notification is read
            // in the form of version 2.
            auto const received =
                client->findMsg(10s, ofType("consensusPhase")).value_or(json::Value{});
            auto const label = std::format("version {}: {}", version, to_string(received));
            BEAST_EXPECTS(isNotification(received) == rpc::isSpecVersion(version), label);
            auto const message = legacyForm(received);
            BEAST_EXPECTS(memberKinds(message) == "consensus:string type:string", label);
            BEAST_EXPECTS(memberOf(message, jss::consensus) == "establish", label);
            // A later client does not wait for a message that did not arrive here.
            if (received.isNull())
                break;
        }
    }

    void
    testPathFindUpdateHasTheVersionOfItsRequest()
    {
        testcase("A path_find update has the shape of the API version of its request");

        using namespace std::chrono_literals;
        using namespace jtx;

        struct Case
        {
            unsigned streamVersion;
            unsigned pathVersion;
            // With 2 each request of the client has an `id`, with 1 it has none.
            unsigned rpcVersion;
        };
        auto const cases = std::to_array<Case>({
            {.streamVersion = 1u, .pathVersion = 3u, .rpcVersion = 2u},
            {.streamVersion = 3u, .pathVersion = 1u, .rpcVersion = 2u},
            {.streamVersion = 3u, .pathVersion = 3u, .rpcVersion = 1u},
            {.streamVersion = 2u, .pathVersion = 2u, .rpcVersion = 2u},
        });
        for (auto const& [streamVersion, pathVersion, rpcVersion] : cases)
        {
            auto const what = [&](json::Value const& value) {
                return std::format(
                    "stream {} path {} rpc {}: {}",
                    streamVersion,
                    pathVersion,
                    rpcVersion,
                    to_string(value));
            };

            Env env{*this, singleThreadIo(envconfig())};
            Account const alice{"alice"};
            env.fund(XRP(10000), alice);
            BEAST_EXPECT(env.syncClose());

            // One connection has the `ledger` subscription and the path request.
            auto wsc = makeWSClient(env.app().config(), true, rpcVersion);
            auto const subscribed =
                wsc->invoke("subscribe", streamRequest("ledger", streamVersion));
            BEAST_EXPECTS(subscribed[jss::status] == jss::success, what(subscribed));

            json::Value create;
            create[jss::api_version] = pathVersion;
            create[jss::subcommand] = "create";
            create[jss::source_account] = alice.human();
            create[jss::destination_account] = alice.human();
            create[jss::destination_amount] = "1000000";
            auto const created = wsc->invoke("path_find", create);
            BEAST_EXPECTS(!created.isMember(jss::error), what(created));

            BEAST_EXPECT(env.syncClose());

            // The update is a notification from version 3 of its request. With no message the
            // value is null.
            auto const update = wsc->findMsg(5s, ofType("path_find")).value_or(json::Value{});
            BEAST_EXPECTS(isNotification(update) == rpc::isSpecVersion(pathVersion), what(update));
            // The rest of the test needs the update.
            if (update.isNull())
                return;
            auto const content = legacyForm(update);
            BEAST_EXPECTS(content.isMember(jss::full_reply), what(update));
            // The `id` of the request is in the update, in `params` from version 3.
            BEAST_EXPECTS(content.isMember(jss::id) == (rpcVersion == 2), what(update));

            // The stream message has the version of the subscription.
            auto const closed = wsc->findMsg(5s, ofType("ledgerClosed")).value_or(json::Value{});
            BEAST_EXPECTS(
                isNotification(closed) == rpc::isSpecVersion(streamVersion), what(closed));
            BEAST_EXPECTS(legacyForm(closed).isMember(jss::ledger_index), what(closed));
        }
    }

    void
    testAFailedPathFindUpdateHasItsErrorInTheUpdate()
    {
        testcase("A path_find update that fails has the error members of its API version");

        using namespace std::chrono_literals;
        using namespace jtx;

        for (auto const version : {2u, 3u})
        {
            auto const what = [&](json::Value const& value) {
                return std::format("version {}: {}", version, to_string(value));
            };

            Env env{*this, singleThreadIo(envconfig())};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10000), alice, bob);
            BEAST_EXPECT(env.syncClose());

            auto wsc = makeWSClient(env.app().config());
            json::Value create;
            create[jss::api_version] = version;
            create[jss::subcommand] = "create";
            create[jss::source_account] = alice.human();
            create[jss::destination_account] = bob.human();
            create[jss::destination_amount] = "1000000";
            auto const created = wsc->invoke("path_find", create);
            BEAST_EXPECTS(!created.isMember(jss::error), what(created));

            // A search with no source currency in the request fails when the source account
            // can send more than `kMaxAutoSrcCur` assets. XRP is one of them.
            for (int i = 0; i < rpc::tuning::kMaxAutoSrcCur; ++i)
                env.trust(alice[std::to_string(i + 100)](100), bob);
            BEAST_EXPECT(env.syncClose());

            auto const failed = [](json::Value const& jv) {
                auto const update = legacyForm(jv);
                return update[jss::type] == "path_find" && update.isMember(jss::error);
            };
            // With no message the value is null.
            auto const received = wsc->findMsg(5s, failed).value_or(json::Value{});
            BEAST_EXPECTS(isNotification(received) == rpc::isSpecVersion(version), what(received));
            // The error members are the members of the update, in `params` from version 3.
            auto const update = legacyForm(received);
            BEAST_EXPECTS(
                memberKinds(update) ==
                    "error:string error_code:number error_message:string type:string",
                what(received));
            BEAST_EXPECTS(memberOf(update, jss::error) == "internal", what(received));
            BEAST_EXPECTS(memberOf(update, jss::error_code) == RpcInternal, what(received));
        }
    }

    void
    testAccountHistoryIndexAtApiVersion3()
    {
        testcase("Each account history subscriber at API version 3 gets its own index");

        using namespace std::chrono_literals;
        using namespace jtx;

        Env env{*this, singleThreadIo(envconfig())};
        Account const alice{"alice"};
        env.fund(XRP(10000), alice);
        BEAST_EXPECT(env.syncClose());

        json::Value request;
        request[jss::account_history_tx_stream][jss::account] = alice.human();
        request[jss::api_version] = 3u;
        auto const subscribe = [&] {
            auto client = makeWSClient(env.app().config());
            auto const reply = client->invoke("subscribe", request);
            BEAST_EXPECTS(reply[jss::status] == jss::success, to_string(reply));
            return client;
        };

        // The first subscriber gets one transaction before the second one subscribes.
        auto first = subscribe();
        env(pay(env.master, alice, XRP(10)));
        BEAST_EXPECT(env.syncClose());

        auto second = subscribe();
        env(pay(env.master, alice, XRP(10)));
        auto const hash = to_string(env.tx()->getTransactionID());
        BEAST_EXPECT(env.syncClose());

        // The message of the second payment. One publish call sends it to the two subscribers.
        auto const indexOf = [&](WSClient& client) {
            auto const message = client
                                     .findMsg(
                                         5s,
                                         [&](json::Value const& jv) {
                                             auto const& params = memberOf(jv, jss::params);
                                             return memberOf(params, jss::hash) == hash &&
                                                 memberOf(params, jss::validated) == true;
                                         })
                                     .value_or(json::Value{});
            BEAST_EXPECTS(isNotification(message), to_string(message));
            return memberOf(memberOf(message, jss::params), jss::account_history_tx_index);
        };
        auto const firstIndex = indexOf(*first);
        auto const secondIndex = indexOf(*second);
        BEAST_EXPECTS(firstIndex == 1, to_string(firstIndex));
        BEAST_EXPECTS(secondIndex == 0, to_string(secondIndex));
    }

    void
    testAUrlSubscriberGetsTheEventCallAtApiVersion3()
    {
        testcase("A url subscriber at API version 3 gets the event call");

        using namespace jtx;

        // Receives each post of the subscription.
        StandInHttpServer webhook;
        Env env{*this, singleThreadIo(envconfig())};

        auto const reply = rpcPayload(
            env.rpc("json", "subscribe", to_string(urlRequest(webhook.url(), 3u, "ledger"))));
        BEAST_EXPECTS(reply[jss::status] == jss::success, to_string(reply));

        BEAST_EXPECT(env.syncClose());
        auto const posted = webhook.requests(1);
        if (!BEAST_EXPECT(!posted.empty()))
            return;

        // The body is a request with the method `event`. Its `params` is the message as the
        // publisher built it, with a `seq` member.
        auto const& body = posted.front().body;
        json::Value event;
        BEAST_EXPECTS(json::Reader{}.parse(body, event), body);
        BEAST_EXPECTS(memberOf(event, jss::method) == "event", body);
        auto const& message = memberOf(event, jss::params);
        BEAST_EXPECTS(memberOf(message, jss::type) == "ledgerClosed", body);
        BEAST_EXPECTS(message.isObject() && message.isMember(jss::seq), body);
        BEAST_EXPECTS(message.isObject() && !message.isMember(jss::jsonrpc), body);
        BEAST_EXPECTS(message.isObject() && !message.isMember(jss::params), body);
    }

    void
    run() override
    {
        using namespace test::jtx;
        FeatureBitset const all{testableAmendments()};

        testServer();
        testLedger();
        testTransactionsAPIv1();
        testTransactionsAPIv2();
        testManifests();
        testValidations(all - featureSmartEscrow);
        testValidations(all);
        testSubErrors(true);
        testSubErrors(false);
        testSubByUrl();
        testHistoryTxStream();
        testSubBookChanges();
        testNFToken(all);
        testNFToken(all - featureNFTokenMintOffer);
        testSubMPT();
        testSubMPTBatch();
        testSubMPTAmountFields();
        testAsyncTeardownDoesNotStall();
        testResubscribeAfterDisconnect();
        testSubscriptionCapRejects();
        testReSubscribeNotOvercounted();
        testBooksCapIndependentOfAccounts();
        testMultiFieldNoPartialSubscribe();
        testHistoryReSubscribeNotOvercounted();
        testHistoryCapRejectsNetNew();
        testMPTCapRejects();
        testMPTReSubscribeNotOvercounted();
        testMPTSharesCapWithAccounts();
        testMPTUnsubscribeFreesCap();
        testPathFindStatusAtApiVersion3();
        testOneApiVersionPerConnection();
        testAFailedSubscribeFixesTheVersion();
        testOneApiVersionPerUrl();
        testARefusedSubscribeKeepsTheWebhookLogin();
        testASubscribeChangesTheWebhookLoginByVersion();
        testProposedStreamsFollowTheConnectionVersion();
        testConsensusNeedsNoAdminRole();
        testManifestAndPeerStatusPublish();
        testStreamMessages();
        testConsensusPhaseMessages();
        testPathFindUpdateHasTheVersionOfItsRequest();
        testAFailedPathFindUpdateHasItsErrorInTheUpdate();
        testAccountHistoryIndexAtApiVersion3();
        testAUrlSubscriberGetsTheEventCallAtApiVersion3();
    }
};

BEAST_DEFINE_TESTSUITE(Subscribe, rpc, xrpl);

}  // namespace xrpl::test
