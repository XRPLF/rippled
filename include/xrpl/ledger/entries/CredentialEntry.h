#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <limits>

namespace xrpl {

template <typename ViewT>
class CredentialEntry : public SLEBase<ViewT, ltCREDENTIAL>
{
public:
    using Base = SLEBase<ViewT, ltCREDENTIAL>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit CredentialEntry(
        AccountID const& subject,
        AccountID const& issuer,
        Slice const& credType,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::credential(subject, issuer, credType), view, j)
    {
    }

    explicit CredentialEntry(
        UInt256 const& credentialID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::credential(credentialID), view, j)
    {
    }

    /**
     * @brief Check whether the credential's sfExpiration has passed.
     *
     * @param closed Ledger close time to compare against, normally the parent
     *        close time.
     * @return true if the credential has an expiration at or before `closed`;
     *         false if it has no expiration or has not expired yet.
     */
    [[nodiscard]] bool
    isExpired(NetClock::time_point const& closed) const
    {
        std::uint32_t const exp =
            this->sleRef().at(~sfExpiration).value_or(std::numeric_limits<std::uint32_t>::max());
        std::uint32_t const now = closed.time_since_epoch().count();
        return now > exp;
    }

    /**
     * @brief Remove this credential from the ledger.
     *
     * Deletes the credential from the issuer's owner directory and, unless the
     * subject is the issuer, the subject's owner directory. Then adjusts owner
     * counts and erases the entry.
     *
     * @param eraseMode With EraseMode::Persistent the erase survives a tec
     *        reset of the view.
     * @return tesSUCCESS on success; tecNO_ENTRY if the entry does not exist;
     *         tecINTERNAL if an owner account is missing; tefBAD_LEDGER if the
     *         entry is not in an owner directory.
     * @throws STObject::FieldErr if sfIssuer, sfSubject, or the directory page
     *         field for a directory the entry must be in is missing.
     */
    [[nodiscard]] TER
    removeFromLedger(EraseMode eraseMode = EraseMode::Normal)
        requires Base::kIsWritable;

    /**
     * @brief Check whether this credential belongs to `src` and is accepted.
     *
     * Expiration is checked separately by isExpired().
     *
     * @param src Account that must be the subject of the credential.
     * @return tesSUCCESS if the credential belongs to `src` and is accepted;
     *         tecBAD_CREDENTIALS otherwise.
     * @throws STObject::FieldErr if sfSubject is missing.
     */
    [[nodiscard]] TER
    isValid(AccountID const& src) const
    {
        if (this->sleRef().at(sfSubject) != src)
        {
            JLOG(this->journal().trace())
                << "CredentialEntry::isValid: credential doesn't belong to the source account. "
                   "Cred: "
                << this->key();
            return tecBAD_CREDENTIALS;
        }

        if (!this->sleRef().isFlag(lsfAccepted))
        {
            JLOG(this->journal().trace())
                << "CredentialEntry::isValid: credential isn't accepted. Cred: " << this->key();
            return tecBAD_CREDENTIALS;
        }

        return tesSUCCESS;
    }
};

using CredentialEntryR = CredentialEntry<ReadView>;
using CredentialEntryW = CredentialEntry<ApplyView>;

}  // namespace xrpl
