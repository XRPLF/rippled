#pragma once

#include <string_view>

/**
 * Test vectors of the ConfidentialMPTMigrate suite. A receipt is the proof of
 * the program in crates/migrate/guest for one ConfidentialMPTMigrate of the
 * suite's setup, base64. A binding is the output of that program, hex: the
 * value of getMigrateBinding for that transaction.
 *
 * The setup of the suite gives the same bytes in each run, so one receipt
 * serves each run. A change of the setup, of the transaction type number or
 * of the program gives another binding, and the receipts must be made again:
 * the manual suite ConfidentialMPTMigrateInputs writes the input of each
 * receipt, and the tool migrate-prove makes a receipt from an input.
 */
namespace xrpl::test {

/**
 * The move of bob: 300 in the spending balance and 200 in the inbox.
 */
extern std::string_view const kMigrateReceiptBob;
extern std::string_view const kMigrateBindingBob;

/**
 * The move of carol: an amount 0.
 */
extern std::string_view const kMigrateReceiptCarol;
extern std::string_view const kMigrateBindingCarol;

}  // namespace xrpl::test
