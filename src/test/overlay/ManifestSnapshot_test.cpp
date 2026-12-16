#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/detail/OverlayImpl.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

/**
 * Coverage for the connect-time manifest snapshot built by
 * OverlayImpl::getManifestsMessages().
 *
 * Probation entries are local-only: the snapshot must omit them, and each
 * transition that makes a key eligible (promotion by validation, listing)
 * must invalidate the cached message so the next call includes it.
 */
class ManifestSnapshot_test : public beast::unit_test::Suite
{
    struct Validator
    {
        SecretKey masterSecret = randomSecretKey();
        PublicKey masterPublic = derivePublicKey(KeyType::Ed25519, masterSecret);
        SecretKey signingSecret = randomSecretKey();
        PublicKey signingPublic = derivePublicKey(KeyType::Secp256k1, signingSecret);

        /**
         * Serialized manifest for `seq`, signed by both keys.
         */
        [[nodiscard]] std::string
        manifest(std::uint32_t seq) const
        {
            STObject st(sfGeneric);
            st[sfSequence] = seq;
            st[sfPublicKey] = masterPublic;
            st[sfSigningPubKey] = signingPublic;
            sign(st, HashPrefix::Manifest, KeyType::Secp256k1, signingSecret);
            sign(st, HashPrefix::Manifest, KeyType::Ed25519, masterSecret, sfMasterSignature);

            Serializer s;
            st.add(s);
            return std::string(static_cast<char const*>(s.data()), s.size());
        }
    };

    // Returns Invalid if the test's own manifest does not deserialize.
    static ManifestDisposition
    apply(ManifestCache& cache, std::string const& serialized)
    {
        if (auto m = deserializeManifest(serialized))
            return cache.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Capped);
        return ManifestDisposition::Invalid;
    }

    /**
     * Serialized manifests in the current snapshot, or empty if none.
     */
    static std::vector<std::string>
    snapshot(Env& env)
    {
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        // The snapshot is split over one or more messages.
        std::vector<std::string> out;
        for (auto const& message : overlay.getManifestsMessages())
        {
            // Skip the 6-byte message header (4 for size, 2 for type).
            auto const& buffer = message->getBuffer(compression::Compressed::Off);
            protocol::TMManifests tm;
            if (buffer.size() > 6 && tm.ParseFromArray(buffer.data() + 6, buffer.size() - 6))
            {
                for (auto const& e : tm.list())
                    out.push_back(e.stobject());
            }
        }
        return out;
    }

    static bool
    contains(std::vector<std::string> const& list, std::string const& serialized)
    {
        return std::ranges::find(list, serialized) != list.end();
    }

    void
    testTierFilterAndInvalidation()
    {
        testcase("Probation omitted; transitions invalidate snapshot");

        Env env(*this);
        auto& cache = env.app().getValidatorManifests();
        auto const baseline = snapshot(env).size();

        // A probation key is stored but not advertised.
        Validator const probation;
        auto const probationManifest = probation.manifest(0);
        BEAST_EXPECT(apply(cache, probationManifest) == ManifestDisposition::AcceptedProbation);
        {
            auto const list = snapshot(env);
            BEAST_EXPECT(list.size() == baseline);
            BEAST_EXPECT(!contains(list, probationManifest));
        }

        // A key that validated before its manifest arrived enters live and is
        // advertised at once.
        Validator const live;
        auto const liveManifest = live.manifest(0);
        BEAST_EXPECT(!cache.noteKeyUse(live.signingPublic).has_value());
        BEAST_EXPECT(apply(cache, liveManifest) == ManifestDisposition::Accepted);
        {
            auto const list = snapshot(env);
            BEAST_EXPECT(list.size() == baseline + 1);
            BEAST_EXPECT(contains(list, liveManifest));
            BEAST_EXPECT(!contains(list, probationManifest));
        }

        // Validation promotes the probation key; the snapshot is rebuilt.
        BEAST_EXPECT(cache.noteKeyUse(probation.signingPublic).has_value());
        {
            auto const list = snapshot(env);
            BEAST_EXPECT(list.size() == baseline + 2);
            BEAST_EXPECT(contains(list, probationManifest));
        }

        // Listing a probation key also rebuilds the snapshot.
        Validator const listed;
        auto const listedManifest = listed.manifest(0);
        BEAST_EXPECT(apply(cache, listedManifest) == ManifestDisposition::AcceptedProbation);
        BEAST_EXPECT(!contains(snapshot(env), listedManifest));
        cache.promoteToTrusted(listed.masterPublic);
        {
            auto const list = snapshot(env);
            BEAST_EXPECT(list.size() == baseline + 3);
            BEAST_EXPECT(contains(list, listedManifest));
        }
    }

    void
    run() override
    {
        testTierFilterAndInvalidation();
    }
};

BEAST_DEFINE_TESTSUITE(ManifestSnapshot, overlay, xrpl);

}  // namespace xrpl::test
