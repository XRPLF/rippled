#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/CredentialEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STVector256.h>
#include <xrpl/protocol/TER.h>

#include <memory>
#include <set>
#include <utility>

namespace xrpl {
namespace credentials {

// These function will be used by the code that use DepositPreauth / Credentials
// (and any future pre-authorization modes) as part of authorization (all the
// transfer funds transactions)

/**
 * @brief Check whether a credential's sfExpiration has passed.
 *
 * @param sleCredential Credential entry to check.
 * @param closed Ledger close time to compare against, normally the parent
 *        close time.
 * @return true if the credential has an expiration at or before `closed`;
 *         false if it has no expiration or has not expired yet.
 */
bool
checkExpired(CredentialEntryR const& sleCredential, NetClock::TimePoint const& closed);

/**
 * Options for deleteSLE().
 */
struct DeleteSLEOptions
{
    EraseMode eraseMode = EraseMode::Normal;
};

/**
 * @brief Remove a credential from the ledger.
 *
 * Deletes the credential from the issuer's and subject's owner directories,
 * adjusts owner counts, and erases the entry.
 *
 * @param sleCredential Credential entry to remove. Its view is used for all
 *        changes.
 * @param j Journal for diagnostics.
 * @param options Erase mode. With EraseMode::Persistent the erase survives a
 *        tec reset of the view.
 * @return tesSUCCESS on success; tecNO_ENTRY if the entry does not exist;
 *         tecINTERNAL if an owner account is missing; tefBAD_LEDGER if the
 *         entry is not in an owner directory.
 */
[[nodiscard]] TER
deleteSLE(CredentialEntryW& sleCredential, beast::Journal j, DeleteSLEOptions options = {});

// Amendment and parameters checks for sfCredentialIDs field
NotTEC
checkFields(STTx const& tx, Rules const& rules, beast::Journal j);

/**
 * @brief Check that the credentials in a transaction exist, belong to `src`,
 * and are accepted.
 *
 * Do not use in doApply (only in preclaim), since it does not remove expired
 * credentials. If you call it in preclaim, you must also call
 * verifyDepositPreauth in doApply.
 *
 * @param tx Transaction containing optional sfCredentialIDs.
 * @param view Read-only ledger view.
 * @param src Account that must be the subject of every credential.
 * @param j Journal for diagnostics.
 * @return tesSUCCESS if all credentials are valid; tecBAD_CREDENTIALS if one
 *         does not exist, does not belong to `src`, or is not accepted;
 *         tecINTERNAL if an ID is zero.
 */
TER
valid(STTx const& tx, ReadView const& view, AccountID const& src, beast::Journal j);

// Check if subject has any credential matching the given domain. If you call it
// in preclaim and it returns tecEXPIRED, you should call verifyValidDomain in
// doApply. This will ensure that expired credentials are deleted.
TER
validDomain(ReadView const& view, UInt256 domainID, AccountID const& subject);

// This function is only called when we are about to return tecNO_PERMISSION
// because all the checks for the DepositPreauth authorization failed.
TER
authorizedDepositPreauth(ReadView const& view, STVector256 const& ctx, AccountID const& dst);

// Sort credentials array, return empty set if there are duplicates
std::set<std::pair<AccountID, Slice>>
makeSorted(STArray const& credentials);

// Check credentials array passed to DepositPreauth/PermissionedDomainSet
// transactions
NotTEC
checkArray(STArray const& credentials, unsigned maxSize, beast::Journal j);

}  // namespace credentials

// Check expired credentials and for credentials matching DomainID of the ledger
// object
TER
verifyValidDomain(ApplyView& view, AccountID const& account, UInt256 domainID, beast::Journal j);

/**
 * @brief Check whether src is authorized to deposit to dst.
 *
 * @param tx Transaction containing optional credential IDs.
 * @param view Read-only ledger view.
 * @param src Source account.
 * @param dst Destination account.
 * @param sleDst Destination AccountRoot, if it exists.
 * @param j Journal for diagnostics.
 * @return tesSUCCESS if the deposit is allowed, otherwise an authorization
 *         error.
 */
TER
checkDepositPreauth(
    STTx const& tx,
    ReadView const& view,
    AccountID const& src,
    AccountID const& dst,
    std::shared_ptr<SLE const> const& sleDst,
    beast::Journal j);

/**
 * @brief Remove expired credentials referenced by the transaction.
 *
 * @param tx Transaction containing optional sfCredentialIDs.
 * @param view Mutable ledger view.
 * @param j Journal for diagnostics.
 * @return tesSUCCESS if no referenced credentials expired, tecEXPIRED if any
 *         were removed, or an error from credential deletion.
 */
TER
cleanupExpiredCredentials(STTx const& tx, ApplyView& view, beast::Journal j);

// Check expired credentials and for existing DepositPreauth ledger object
TER
verifyDepositPreauth(
    STTx const& tx,
    ApplyView& view,
    AccountID const& src,
    AccountID const& dst,
    SLE::ConstRef sleDst,
    beast::Journal j);

}  // namespace xrpl
