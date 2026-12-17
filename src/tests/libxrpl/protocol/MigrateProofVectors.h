#pragma once

#include <string_view>

/**
 * Test vector of the receipt check of ConfidentialMPTMigrate: one receipt of
 * the program in crates/migrate/guest, base64, and its binding, hex. The
 * receipt is of an input that is not a transaction of a ledger: the binding
 * is the hash of that input's public part.
 */
namespace xrpl::test {

extern std::string_view const kMigrateBindingProof;
extern std::string_view const kMigrateReceiptProof;

}  // namespace xrpl::test
