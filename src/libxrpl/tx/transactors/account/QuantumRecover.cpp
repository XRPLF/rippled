#include <xrpl/tx/transactors/account/QuantumRecover.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <boost/thread/thread.hpp>

#include <rs_recover_cxxbridge/lib.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

namespace xrpl {

namespace {

// The stack of the thread each call into the verifier runs on, so the verifier does not depend
// on the stack of the job thread or the coroutine that applies the transaction.
constexpr std::size_t kVerifierStackBytes = 8 * 1024 * 1024;

// The first bytes of the message that the binding is the hash of.
constexpr std::string_view kBindingPrefix = "XRPL-QuantumRecover-v1";

// Run a call into the verifier on a thread with a stack of kVerifierStackBytes and wait for it.
template <class Call>
bool
onVerifierStack(Call const& call)
{
    bool result = false;
    boost::thread::attributes attributes;
    attributes.set_stack_size(kVerifierStackBytes);
    boost::thread thread(attributes, [&result, &call] { result = call(); });
    thread.join();
    return result;
}

// The AccountID that a proof names, or std::nullopt for bytes that are not a proof of the form
// the verifier accepts. The proof's seal is not checked: the answer is what the proof claims.
[[nodiscard]] std::optional<AccountID>
claimedAccount(Slice proof)
{
    AccountID account;
    if (!onVerifierStack([&proof, &account] {
            return rs::recover::read_account(
                {proof.data(), proof.size()}, {account.data(), account.size()});
        }))
        return std::nullopt;
    return account;
}

// The 32 bytes that tie a proof to one transaction: SHA-512-half of the prefix, the server's
// network ID, Owner, Account and the sequence or the ticket sequence of the transaction. The
// prover computes the same bytes, and the proof carries them.
[[nodiscard]] UInt256
bindingOf(STTx const& tx, std::uint32_t networkID)
{
    Serializer message;
    message.addRaw(kBindingPrefix.data(), static_cast<int>(kBindingPrefix.size()));
    message.add32(networkID);
    message.addBitString(tx[sfOwner]);
    message.addBitString(tx[sfAccount]);
    message.add32(tx.getSeqProxy().value());
    return sha512Half(message.slice());
}

// The authority over an account that the holder of a seed has.
enum class Authority { Master, RegularKey };

// The authority over `owner` that the seed of `proven` gives, by the rule of
// Transactor::checkSingleSign: the master key while it is not disabled, or the regular key.
// tefMASTER_DISABLED for the disabled master key, tefBAD_AUTH for each other account.
[[nodiscard]] std::expected<Authority, NotTEC>
authorityOf(SLE const& owner, AccountID const& proven)
{
    bool const isMaster = owner[sfAccount] == proven;
    if (isMaster && !owner.isFlag(lsfDisableMaster))
        return Authority::Master;
    if (owner[~sfRegularKey] == proven)
        return Authority::RegularKey;
    return std::unexpected(isMaster ? NotTEC{tefMASTER_DISABLED} : NotTEC{tefBAD_AUTH});
}

}  // namespace

NotTEC
QuantumRecover::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfOwner] == ctx.tx[sfAccount])
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: Owner is Account.";
        return temMALFORMED;
    }

    if (auto const size = ctx.tx[sfZKProof].size(); size == 0 || size > kMaxRecoveryProofBytes)
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: ZKProof has " << size << " bytes.";
        return temMALFORMED;
    }

    // The authority goes to the key that signs, so that key is one full post-quantum public key.
    // An empty key (a multi-signed or a batch inner transaction) names no key, and an account
    // reference names its account by its own bytes, so preclaim cannot tell from it that the
    // master key of Account signs. A secp256k1 or an ed25519 key does not reach this check:
    // preflight1 gives tefKEY_RETIRED for it, because QuantumSunset enables this transaction.
    if (!enabledPublicKeyType(makeSlice(ctx.tx.getSigningPubKey()), ctx.rules))
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: SigningPubKey is not a post-quantum public key.";
        return temBAD_SIGNATURE;
    }

    return tesSUCCESS;
}

XRPAmount
QuantumRecover::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    // One owner reserve, as AccountDelete pays: the check of a proof costs far more than the
    // check of a signature.
    return calculateOwnerReserveFee(view, tx);
}

TER
QuantumRecover::preclaim(PreclaimContext const& ctx)
{
    // Account becomes the regular key of Owner, and a regular key is an AccountID: the master
    // key of that AccountID signs for Owner. So the master key of Account signs this
    // transaction. With a regular key of Account as the signer, the authority would go to a
    // master key that did not sign, and that key can be a secp256k1 or an ed25519 key.
    if (calcAccountID(PublicKey(makeSlice(ctx.tx.getSigningPubKey()))) != ctx.tx[sfAccount])
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: the master key of Account does not sign.";
        return tefBAD_AUTH;
    }

    auto const sleOwner = ctx.view.read(keylet::account(ctx.tx[sfOwner]));
    if (!sleOwner)
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: Owner does not exist.";
        return tecNO_TARGET;
    }

    Slice const proof = ctx.tx[sfZKProof];
    auto const proven = claimedAccount(proof);
    if (!proven)
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: ZKProof is not a seed proof.";
        return tecBAD_PROOF;
    }

    // Before the proof is checked: a proof for an account with no authority over Owner changes
    // nothing whether or not it holds, and its result takes no fee.
    if (auto const authority = authorityOf(*sleOwner, *proven); !authority)
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: the proven account has no authority over Owner.";
        return authority.error();
    }

    auto const binding = bindingOf(ctx.tx, ctx.registry.get().getNetworkIDService().getNetworkID());
    AccountID verified;
    if (!onVerifierStack([&proof, &binding, &verified] {
            return rs::recover::verify(
                {proof.data(), proof.size()},
                {binding.data(), binding.size()},
                {verified.data(), verified.size()});
        }))
    {
        JLOG(ctx.j.debug()) << "QuantumRecover: ZKProof does not verify.";
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

TER
QuantumRecover::doApply()
{
    auto const sleOwner = view().peek(keylet::account(ctx_.tx[sfOwner]));
    if (!sleOwner)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::QuantumRecover::doApply : Owner is absent");
        JLOG(j_.error()) << "QuantumRecover: Owner does not exist.";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const proven = claimedAccount(ctx_.tx[sfZKProof]);
    if (!proven)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::QuantumRecover::doApply : ZKProof is not a seed proof");
        JLOG(j_.error()) << "QuantumRecover: ZKProof is not a seed proof.";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // The authority is read from the view that this call changes, not taken from preclaim: a
    // caller that changes Owner between the two phases gets the refusal, not a write.
    auto const authority = authorityOf(*sleOwner, *proven);
    if (!authority)
    {
        JLOG(j_.debug()) << "QuantumRecover: the proven account has no authority over Owner.";
        return authority.error();
    }

    sleOwner->at(sfRegularKey) = accountID_;
    if (*authority == Authority::Master)
        sleOwner->setFlag(lsfDisableMaster);
    view().update(sleOwner);

    return tesSUCCESS;
}

void
QuantumRecover::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // The transaction changes two fields of one AccountRoot. No invariant of its own.
}

bool
QuantumRecover::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
