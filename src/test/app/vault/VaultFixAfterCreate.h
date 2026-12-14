#pragma once

#include <test/jtx/Env.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/TER.h>

#include <concepts>
#include <string>

namespace xrpl {

// A Vault created under fixLendingProtocolV1_2 or featureLendingProtocolV1_3 (with
// featureLendingProtocolV1_1 and fixCleanup3_4_0) is FixedPrecision. A test of a Legacy or
// CashBasis Vault with the fix on starts its Env with withoutFixedPrecision(features), creates the
// Vault, then calls enableFixAfterCreate with the same features. This is how an existing Vault
// meets fixLendingProtocolV1_2 on the network. Shared by the vault and lending tests.

[[nodiscard]] inline FeatureBitset
withoutFixedPrecision(FeatureBitset const& features)
{
    return features - fixLendingProtocolV1_2 - featureLendingProtocolV1_3;
}

// The amendments under which 3.5.0 made a Vault FixedPrecision: featureLendingProtocolV1_3 on and
// fixLendingProtocolV1_2 off. Pins 3.5.0 behaviour on such a Vault.
[[nodiscard]] inline FeatureBitset
fixedPrecisionAsIn350(FeatureBitset const& features)
{
    return (features | featureLendingProtocolV1_3) - fixLendingProtocolV1_2;
}

// Checks that the Vault is not FixedPrecision, then enables what withoutFixedPrecision removed
// from features.
inline void
enableFixAfterCreate(
    beast::unit_test::Suite& suite,
    test::jtx::Env& env,
    FeatureBitset const& features,
    Keylet const& vaultKeylet)
{
    if (auto const vault = env.le(vaultKeylet); suite.expect(vault != nullptr, __FILE__, __LINE__))
    {
        suite.expect(getVaultVersion(vault) != VaultVersion::FixedPrecision, __FILE__, __LINE__);
    }
    if (features[fixLendingProtocolV1_2])
        env.enableFeature(fixLendingProtocolV1_2);
    if (features[featureLendingProtocolV1_3])
        env.enableFeature(featureLendingProtocolV1_3);
    if (features[fixLendingProtocolV1_2] || features[featureLendingProtocolV1_3])
        env.close();
}

// Runs scenario(features, expected) as two test cases for an amount that is too large for its
// asset: without fixLendingProtocolV1_2, where building the amount throws and the transaction
// fails with tefEXCEPTION, and with it, where the transaction fails with fixedResult.
template <std::invocable<FeatureBitset const&, TER> Scenario>
void
runWithAndWithoutFix(
    beast::unit_test::Suite& suite,
    std::string const& name,
    FeatureBitset const& features,
    TER fixedResult,
    Scenario const& scenario)
{
    suite.testcase(name + " (pre-fixLendingProtocolV1_2)");
    scenario(features - fixLendingProtocolV1_2, TER{tefEXCEPTION});
    suite.testcase(name + " (post-fixLendingProtocolV1_2)");
    scenario(features, fixedResult);
}

}  // namespace xrpl
