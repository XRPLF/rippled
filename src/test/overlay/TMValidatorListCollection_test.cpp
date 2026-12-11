#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>

#include <xrpl.pb.h>

#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

// What a peer is charged for a validator list collection, by the result of
// each list in it. The suite UOVPeerGate has the case for a uov publisher.
class TMValidatorListCollection_test : public beast::unit_test::Suite
{
    // A list blob and its signature, as one entry of a collection holds them.
    struct SignedBlob
    {
        std::string blob;
        std::string signature;
    };

    // The base64 list blob of one validator. All times are seconds since the
    // network epoch.
    static std::string
    listBlob(
        std::uint32_t sequence,
        std::uint32_t expiration,
        PublicKey const& validator,
        std::optional<std::uint32_t> effective = std::nullopt)
    {
        std::string json = R"({"sequence":)" + std::to_string(sequence) + R"(,"expiration":)" +
            std::to_string(expiration);
        if (effective)
            json += R"(,"effective":)" + std::to_string(*effective);
        json += R"(,"validators":[{"validation_public_key":")" + strHex(validator) + R"("}]})";
        return base64Encode(json);
    }

    // `blob` with the signature of the key of `signer`, in upper-case hex.
    static SignedBlob
    signBlob(Account const& signer, std::string const& blob)
    {
        return {
            .blob = blob,
            .signature = strHex(sign(signer.pk(), signer.sk(), makeSlice(base64Decode(blob))))};
    }

    // The collection message of `blobs` under the publisher manifest
    // `manifest`.
    static std::shared_ptr<protocol::TMValidatorListCollection>
    collection(
        std::string const& manifest,
        std::uint32_t version,
        std::vector<SignedBlob> const& blobs)
    {
        auto const m = std::make_shared<protocol::TMValidatorListCollection>();
        m->set_manifest(base64Encode(manifest));
        m->set_version(version);
        for (auto const& [blob, signature] : blobs)
        {
            auto& entry = *m->add_blobs();
            entry.set_blob(blob);
            entry.set_signature(signature);
        }
        return m;
    }

    void
    testDispositions()
    {
        testcase("The charge for a validator list collection follows its lists");

        Account const publisher{"publisher"};
        Account const signing{"signing"};
        Account const stranger{"stranger"};
        Account const strangerSigning{"strangerSigning"};

        // The log text is not checked. The sink is at Debug so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{
            *this,
            envconfig([&publisher](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidatorListKeys).append(strHex(publisher.pk()));
                return cfg;
            }),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Debug};
        auto const& validators = env.app().getValidators();
        auto const manifest = makeManifest(publisher, signing, 1);

        // Each message comes from a new peer, as a new message of a connected
        // peer starts with no charge. It returns what the peer is charged.
        auto const send = [&env](std::shared_ptr<protocol::TMValidatorListCollection> const& m) {
            auto const peer = makeCapturePeer(env);
            peer->onMessage(m);
            return peer->feeCharge().toString();
        };
        auto const key = [] { return randomKeyPair(KeyType::Secp256k1).first; };

        // The clock is at 10'000 seconds.
        env.timeKeeper().set(NetClock::time_point{NetClock::duration{10'000}});

        // No list: a peer that follows the protocol never sends this.
        {
            auto const fee = send(collection(manifest, 2, {}));
            BEAST_EXPECTS(fee == resource::kFeeHeavyBurdenPeer.toString(), fee);
        }

        // Sequence 1 is new: it is applied with no charge.
        auto const first = key();
        auto const firstList = signBlob(signing, listBlob(1, 20'000, first));
        {
            auto const fee = send(collection(manifest, 2, {firstList}));
            BEAST_EXPECTS(fee == resource::kFeeTrivialPeer.toString(), fee);
            BEAST_EXPECT(validators.listed(first));
        }

        // The same message again is a duplicate.
        {
            auto const fee = send(collection(manifest, 2, {firstList}));
            BEAST_EXPECTS(fee == resource::kFeeUselessData.toString(), fee);
        }

        // Sequence 1 with its signature in lower-case hex is another message
        // for the list that is current.
        {
            auto lower = firstList;
            for (auto& c : lower.signature)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            auto const fee = send(collection(manifest, 2, {lower}));
            BEAST_EXPECTS(fee == resource::kFeeUselessData.toString(), fee);
            BEAST_EXPECT(validators.listed(first));
        }

        // Sequence 2 becomes effective at 11'000 seconds, so it is kept for
        // later. The current sequence 1 in the same message sets the charge.
        auto const second = key();
        auto const secondList = signBlob(signing, listBlob(2, 20'000, second, 11'000));
        {
            auto const fee = send(collection(manifest, 2, {firstList, secondList}));
            BEAST_EXPECTS(fee == resource::kFeeUselessData.toString(), fee);
            BEAST_EXPECT(validators.listed(first));
            BEAST_EXPECT(!validators.listed(second));
        }

        // Another list with sequence 2, while the first one waits.
        {
            auto const other = key();
            auto const fee = send(
                collection(manifest, 2, {signBlob(signing, listBlob(2, 20'000, other, 11'000))}));
            BEAST_EXPECTS(fee == resource::kFeeUselessData.toString(), fee);
            BEAST_EXPECT(!validators.listed(other));
        }

        // The clock is at 12'000 seconds: sequence 2 is effective and replaces
        // sequence 1.
        env.timeKeeper().set(NetClock::time_point{NetClock::duration{12'000}});
        {
            auto const fee = send(collection(manifest, 2, {secondList}));
            BEAST_EXPECTS(fee == resource::kFeeTrivialPeer.toString(), fee);
            BEAST_EXPECT(validators.listed(second));
            BEAST_EXPECT(!validators.listed(first));
        }

        // A list with sequence 1 is older than the current list.
        {
            auto const other = key();
            auto const fee =
                send(collection(manifest, 2, {signBlob(signing, listBlob(1, 21'000, other))}));
            BEAST_EXPECTS(fee == resource::kFeeInvalidData.toString(), fee);
            BEAST_EXPECT(!validators.listed(other));
            BEAST_EXPECT(validators.listed(second));
        }

        // Sequence 3 expired at 11'999 seconds. It is the newest list, so it
        // replaces sequence 2 with no charge.
        {
            auto const third = key();
            auto const fee =
                send(collection(manifest, 2, {signBlob(signing, listBlob(3, 11'999, third))}));
            BEAST_EXPECTS(fee == resource::kFeeTrivialPeer.toString(), fee);
            BEAST_EXPECT(validators.listed(third));
            BEAST_EXPECT(!validators.listed(second));
        }

        // A publisher that the config does not name.
        {
            auto const other = key();
            auto const fee = send(collection(
                makeManifest(stranger, strangerSigning, 1),
                2,
                {signBlob(strangerSigning, listBlob(1, 20'000, other))}));
            BEAST_EXPECTS(fee == resource::kFeeUselessData.toString(), fee);
            BEAST_EXPECT(!validators.listed(other));
        }

        // A list signed by the publisher's master key, not by its signing key.
        {
            auto const other = key();
            auto const fee =
                send(collection(manifest, 2, {signBlob(publisher, listBlob(4, 20'000, other))}));
            BEAST_EXPECTS(fee == resource::kFeeInvalidSignature.toString(), fee);
            BEAST_EXPECT(!validators.listed(other));
        }

        // A version that the server does not support.
        {
            auto const other = key();
            auto const fee =
                send(collection(manifest, 3, {signBlob(signing, listBlob(4, 20'000, other))}));
            BEAST_EXPECTS(fee == resource::kFeeInvalidData.toString(), fee);
            BEAST_EXPECT(!validators.listed(other));
        }
    }

    void
    run() override
    {
        testDispositions();
    }
};

BEAST_DEFINE_TESTSUITE(TMValidatorListCollection, overlay, xrpl);

}  // namespace xrpl::test
