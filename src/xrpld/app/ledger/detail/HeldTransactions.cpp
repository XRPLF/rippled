#include <xrpld/app/ledger/HeldTransactions.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/tx/Transactor.h>

#include <cstddef>
#include <expected>
#include <memory>
#include <utility>

namespace xrpl {

std::expected<SignerCheckedTx, NotTEC>
SignerCheckedTx::check(ReadView const& view, std::shared_ptr<STTx const> tx, beast::Journal j)
{
    if (NotTEC const result = Transactor::checkSignerAuthorization(view, *tx, j);
        !isTesSuccess(result))
        return std::unexpected(result);

    return SignerCheckedTx{std::move(tx)};
}

bool
HeldTransactions::tryInsert(SignerCheckedTx const& tx, bool const local, ReadView const& openLedger)
{
    auto txSet = txSet_.lock();
    auto const account = tx.tx()->getAccountID(sfAccount);
    if (!local)
    {
        if (std::size_t const heldCount = txSet->accountTxCount(account);
            heldCount >= maxPerAccount_)
        {
            // TxQ applies queued transactions at close but leaves their held copies, which
            // replaying would only discard.
            std::size_t const erased = txSet->eraseAccountTxsIf(account, [&](STTx const& held) {
                NotTEC const result = Transactor::checkSeqProxy(
                    openLedger, held, beast::Journal{beast::Journal::getNullSink()});
                return result == tefPAST_SEQ || result == tefNO_TICKET;
            });
            if (heldCount - erased >= maxPerAccount_)
                return false;
        }
    }

    txSet->insert(tx.tx());
    return true;
}

CanonicalTXSet
HeldTransactions::take(LedgerHash const& salt)
{
    CanonicalTXSet taken{salt};
    std::swap(*txSet_.lock(), taken);
    return taken;
}

std::shared_ptr<STTx const>
HeldTransactions::popAcctTransaction(std::shared_ptr<STTx const> const& tx)
{
    return txSet_.lock()->popAcctTransaction(tx);
}

std::size_t
HeldTransactions::size() const
{
    return txSet_.lock()->size();
}

}  // namespace xrpl
