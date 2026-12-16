#include <xrpl/ledger/entries/ManifestEntry.h>

#include <xrpl/protocol/Indexes.h>

#include <gtest/gtest.h>
#include <ledger/EntryTestHelpers.h>

namespace xrpl::test {

TEST(ManifestEntryTests, constructors)
{
    EntryTestEnv e;

    expectKeylet<ManifestEntry>(e, keylet::manifest(e.alice.pk()), "manifest(pk)", e.alice.pk());
}

}  // namespace xrpl::test
