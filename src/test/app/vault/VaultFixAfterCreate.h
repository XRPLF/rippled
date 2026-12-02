#pragma once

#include <test/jtx/Env.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>

namespace xrpl {

// A Vault created under fixCleanup3_5_0 (with featureLendingProtocolV1_1 and fixCleanup3_4_0) is
// FixedPrecision. A test of a Legacy or CashBasis Vault with the fix on starts its Env with
// withoutFixedPrecision(features), creates the Vault, then calls enableFixAfterCreate with the
// same features. This is how an existing Vault meets fixCleanup3_5_0 on the network. Shared by the
// vault and lending tests.

[[nodiscard]] inline FeatureBitset
withoutFixedPrecision(FeatureBitset const& features)
{
    return features - fixCleanup3_5_0;
}

// Checks that the Vault is not FixedPrecision, then enables fixCleanup3_5_0 when features has it.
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
    if (features[fixCleanup3_5_0])
    {
        env.enableFeature(fixCleanup3_5_0);
        env.close();
    }
}

}  // namespace xrpl
