#pragma once

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/protocol/Units.h>

#include <mpt_protocol.h>
#include <secp256k1_mpt.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace xrpl {

/**
 * Protocol specific constants.
 *
 * This information is, implicitly, part of the protocol.
 *
 * @note Changing these values without adding code to the
 *       server to detect "pre-change" and "post-change"
 *       will result in a hard fork.
 *
 * @ingroup protocol
 */
/**
 * Smallest legal byte size of a transaction.
 */
constexpr std::size_t kTxMinSizeBytes = 32;

/**
 * Largest legal byte size of a transaction.
 */
constexpr std::size_t kTxMaxSizeBytes = megabytes(1);

/**
 * The maximum number of unfunded offers to delete at once
 */
constexpr std::size_t kUnfundedOfferRemoveLimit = 1000;

/**
 * The maximum number of expired offers to delete at once
 */
constexpr std::size_t kExpiredOfferRemoveLimit = 256;

/**
 * The maximum number of metadata entries allowed in one transaction
 */
constexpr std::size_t kOversizeMetaDataCap = 5200;

/**
 * The maximum number of entries per directory page
 */
constexpr std::size_t kDirNodeMaxEntries = 32;

/**
 * The maximum number of pages allowed in a directory
 *
 * Made obsolete by fixDirectoryLimit amendment.
 */
constexpr std::uint64_t kDirNodeMaxPages = 262144;

/**
 * The maximum number of items in an NFT page
 */
constexpr std::size_t kDirMaxTokensPerPage = 32;

/**
 * The maximum number of owner directory entries for account to be deletable
 */
constexpr std::size_t kMaxDeletableDirEntries = 1000;

/**
 * The maximum number of token offers that can be canceled at once
 */
constexpr std::size_t kMaxTokenOfferCancelCount = 500;

/**
 * The maximum number of offers in an offer directory for NFT to be burnable
 */
constexpr std::size_t kMaxDeletableTokenOfferEntries = 500;

/**
 * The maximum token transfer fee allowed.
 *
 * Token transfer fees can range from 0% to 50% and are specified in tenths of
 * a basis point; that is a value of 1000 represents a transfer fee of 1% and
 * a value of 10000 represents a transfer fee of 10%.
 *
 * Note that for extremely low transfer fees values, it is possible that the
 * calculated fee will be 0.
 */
constexpr std::uint16_t kMaxTransferFee = 50000;

/**
 * There are 10,000 basis points (bips) in 100%.
 *
 * Basis points represent 0.01%.
 *
 * Given a value X, to find the amount for B bps,
 * use X * B / bipsPerUnity
 *
 * Example: If a loan broker has 999 XRP of debt, and must maintain 1,000 bps of
 * that debt as cover (10%), then the minimum cover amount is 999,000,000 drops
 * * 1000 / bipsPerUnity = 99,900,00 drops or 99.9 XRP.
 *
 * Given a percentage P, to find the number of bps that percentage represents,
 * use P * bipsPerUnity.
 *
 * Example: 50% is 0.50 * bipsPerUnity = 5,000 bps.
 */
constexpr Bips32 kBipsPerUnity(100 * 100);
static_assert(kBipsPerUnity == Bips32{10'000});
constexpr TenthBips32 kTenthBipsPerUnity(kBipsPerUnity.value() * 10);
static_assert(kTenthBipsPerUnity == TenthBips32(100'000));

constexpr Bips32
percentageToBips(std::uint32_t percentage)
{
    return Bips32(percentage * kBipsPerUnity.value() / 100);
}
constexpr TenthBips32
percentageToTenthBips(std::uint32_t percentage)
{
    return TenthBips32(percentage * kTenthBipsPerUnity.value() / 100);
}
template <typename T, class TBips>
constexpr T
bipsOfValue(T value, Bips<TBips> bips)
{
    return value * bips.value() / kBipsPerUnity.value();
}
template <typename T, class TBips>
constexpr T
tenthBipsOfValue(T value, TenthBips<TBips> bips)
{
    return value * bips.value() / kTenthBipsPerUnity.value();
}

/**
 * The longest inactivity period a beneficiary designation may require, ten
 * years in seconds. Long enough for the intended use and short enough that the
 * value still means something.
 */
constexpr std::uint32_t kMaxBeneficiaryTimeLock = 10 * 365 * 24 * 60 * 60;

namespace lending {
/**
 * The maximum management fee rate allowed by a loan broker in 1/10 bips.
 *
 * Valid values are between 0 and 10% inclusive.
 */
constexpr TenthBips16 kMaxManagementFeeRate(
    unsafeCast<std::uint16_t>(percentageToTenthBips(10).value()));
static_assert(kMaxManagementFeeRate == TenthBips16(std::uint16_t(10'000u)));

/**
 * The maximum coverage rate required of a loan broker in 1/10 bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxCoverRate = percentageToTenthBips(100);
static_assert(kMaxCoverRate == TenthBips32(100'000u));

/**
 * The maximum overpayment fee on a loan in 1/10 bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxOverpaymentFee = percentageToTenthBips(100);
static_assert(kMaxOverpaymentFee == TenthBips32(100'000u));

/**
 * Annualized interest rate of the Loan in 1/10 bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxInterestRate = percentageToTenthBips(100);
static_assert(kMaxInterestRate == TenthBips32(100'000u));

/**
 * The maximum premium added to the interest rate for late payments on a loan
 * in 1/10 bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxLateInterestRate = percentageToTenthBips(100);
static_assert(kMaxLateInterestRate == TenthBips32(100'000u));

/**
 * The maximum close interest rate charged for repaying a loan early in 1/10
 * bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxCloseInterestRate = percentageToTenthBips(100);
static_assert(kMaxCloseInterestRate == TenthBips32(100'000u));

/**
 * The maximum overpayment interest rate charged on loan overpayments in 1/10
 * bips.
 *
 * Valid values are between 0 and 100% inclusive.
 */
constexpr TenthBips32 kMaxOverpaymentInterestRate = percentageToTenthBips(100);
static_assert(kMaxOverpaymentInterestRate == TenthBips32(100'000u));

/**
 * LoanPay transaction cost will be one base fee per X combined payments
 *
 * The number of payments is estimated based on the Amount paid and the Loan's
 * Fixed Payment size. Overpayments (indicated with the tfLoanOverpayment flag)
 * count as one more payment.
 *
 * This number was chosen arbitrarily, but should not be changed once released
 * without an amendment
 */
static constexpr int kLoanPaymentsPerFeeIncrement = 5;

/**
 * Maximum number of combined payments that a LoanPay transaction will process
 *
 * This limit is enforced during the loan payment process, and thus is not
 * estimated. If the limit is hit, no further payments or overpayments will be
 * processed, no matter how much of the transaction Amount is left, but the
 * transaction will succeed with the payments that have been processed up to
 * that point.
 *
 * This limit is independent of loanPaymentsPerFeeIncrement, so a transaction
 * could potentially be charged for many more payments than actually get
 * processed. Users should take care not to submit a transaction paying more
 * than loanMaximumPaymentsPerTransaction * Loan.PeriodicPayment. Because
 * overpayments are charged as a payment, if submitting
 * loanMaximumPaymentsPerTransaction * Loan.PeriodicPayment, users should not
 * set the tfLoanOverpayment flag.
 *
 * Even though they're independent, loanMaximumPaymentsPerTransaction should be
 * a multiple of loanPaymentsPerFeeIncrement.
 *
 * This number was chosen arbitrarily, but should not be changed once released
 * without an amendment
 */
static constexpr int kLoanMaximumPaymentsPerTransaction = 100;

/**
 * The maximum sfLiquidationBonus of a loan broker in 1/10 bips.
 *
 * Valid values are between 0 and 15% inclusive.
 */
constexpr TenthBips32 kMaxLiquidationBonus = percentageToTenthBips(15);
static_assert(kMaxLiquidationBonus == TenthBips32(15'000u));

/**
 * The maximum number of entries in a loan broker's sfPriceOracles.
 */
constexpr std::size_t kMaxPriceOracles = 5;
}  // namespace lending

/**
 * The maximum length of a URI inside an NFT
 */
constexpr std::size_t kMaxTokenUriLength = 256;

/**
 * The maximum length of a Data element inside a DID
 */
constexpr std::size_t kMaxDidDocumentLength = 256;

/**
 * The maximum length of a URI inside a DID
 */
constexpr std::size_t kMaxDidUriLength = 256;

/**
 * The maximum length of an Attestation inside a DID
 */
constexpr std::size_t kMaxDidDataLength = 256;

/**
 * The maximum length of a domain
 */
constexpr std::size_t kMaxDomainLength = 256;

/**
 * The maximum length of a URI inside a Credential
 */
constexpr std::size_t kMaxCredentialUriLength = 256;

/**
 * The maximum length of a CredentialType inside a Credential
 */
constexpr std::size_t kMaxCredentialTypeLength = 64;

/**
 * The maximum number of credentials can be passed in array
 */
constexpr std::size_t kMaxCredentialsArraySize = 8;

/**
 * The maximum number of credentials can be passed in array for permissioned
 * domain
 */
constexpr std::size_t kMaxPermissionedDomainCredentialsArraySize = 10;

/**
 * The maximum length of MPTokenMetadata
 */
constexpr std::size_t kMaxMpTokenMetadataLength = 1024;

/**
 * The maximum amount of MPTokenIssuance
 */
constexpr std::uint64_t kMaxMpTokenAmount = 0x7FFF'FFFF'FFFF'FFFFull;
static_assert(Number::kMaxRep >= kMaxMpTokenAmount);

/**
 * The maximum length of Data payload
 */
constexpr std::size_t kMaxDataPayloadLength = 256;

/**
 * The maximum length of a structured-data Schema
 */
constexpr std::size_t kMaxSchemaLength = 256;

/**
 * Vault withdrawal policies
 */
constexpr std::uint8_t kVaultStrategyFirstComeFirstServe = 1;

/**
 * Vault interest recognition methods.
 *
 * Legacy recognizes a loan's whole-life interest at origination and is the
 * implicit method for vaults created before featureLendingProtocolV1_1. Cash
 * recognizes interest as it is collected; accrual recognizes it continuously
 * as it is earned. Fixed at VaultCreate: changing it would reprice every
 * outstanding share in a single step.
 */
constexpr std::uint8_t kVaultAccountingLegacy = 0;
constexpr std::uint8_t kVaultAccountingCash = 1;
constexpr std::uint8_t kVaultAccountingAccrual = 2;

/**
 * Default IOU scale factor for a Vault
 */
constexpr std::uint8_t kVaultDefaultIouScale = 6;

/**
 * Maximum number of debt share classes (tranches) a Vault may declare
 */
constexpr std::size_t kMaxVaultTranches = 6;

/**
 * Maximum Scale for a Vault created before featureLendingProtocolV1_2.
 * Chosen so 1 IOU can always convert to shares:
 * 10^19 > maxMPTokenAmount (2^64-1) > 10^18.
 */
constexpr std::uint8_t kLegacyVaultMaximumIouScale = 18;

/**
 * Maximum Scale for a Vault created under featureLendingProtocolV1_2.
 */
constexpr std::uint8_t kFixedPrecisionVaultMaximumIouScale = 10;

/**
 * Largest deposit or redemption fee a vault may charge, in 1/10 bips.
 *
 * Matches kMaxTransferFee: half of what is moved is the most any fee may
 * retain.
 */
constexpr std::uint32_t kMaxVaultFee = 50'000;

/**
 * Vault ledger-entry schema versions, persisted as sfLEVersion.
 *
 * LEVersion records which protocol a Vault was created under so later
 * amendments can change the rules for new Vaults without rewriting
 * existing ones. VaultCreate writes it from the then-active lending
 * amendments; later transactions do not update it. A Vault created
 * under an older amendment keeps that amendment's behaviour for its
 * lifetime, even after a newer lending amendment activates.
 *
 * Absent sfLEVersion is implicit Legacy (version 0): instant interest
 * recognition and a dynamic AssetsTotal scale. CashBasis (V1.1) uses
 * cash-basis recognition on the same dynamic scale. FixedPrecision
 * (V1.2) keeps cash-basis recognition and adds the lifetime base grid.
 */
enum class VaultVersion : uint8_t {
    Legacy = 0,
    CashBasis,
    FixedPrecision,
};

// Code compares VaultVersion values with < and >= (e.g. "CashBasis or later"),
// so each later version must stay numerically larger than the one before.
static_assert(
    VaultVersion::Legacy < VaultVersion::CashBasis &&
    VaultVersion::CashBasis < VaultVersion::FixedPrecision);

/**
 * Vault kind. Distinguishes closed-ended and rolling vaults from the default
 * open-ended kind. Persisted as sfVaultKind (UINT8); absent means OpenEnded.
 *
 * A rolling vault deals in a window that reopens every sfDealingInterval
 * seconds and stays open for sfDealingWindow of them.
 */
enum class VaultKind : std::uint8_t {
    OpenEnded = 0,
    ClosedEnded = 1,
    Rolling = 2,
};

/**
 * Lifecycle phase of a vault. Open-ended vaults are always NoPhase; the other
 * three values are the phases of a closed-ended vault.
 */
enum class VaultPhase : std::uint8_t {
    NoPhase = 0,
    Subscription,
    Investment,
    Redemption,
};

/**
 * Minimum gap between a closed-ended loan's final scheduled payment and the
 * vault's RedemptionDate. LoanSet rejects a schedule whose final payment is
 * fewer than this many seconds before RedemptionDate.
 */
constexpr std::uint32_t kLoanRedemptionBuffer = std::chrono::seconds{60}.count();

/**
 * Bounds on the length of a closed-ended vault's Investment phase
 * (RedemptionDate - SubscriptionDate). At vault creation the gap must satisfy
 * kMinInvestmentPeriod <= gap < kMaxInvestmentPeriod.
 *
 * 180s is enough to originate a loan that uses the minimum payment interval
 * and kLoanRedemptionBuffer after StartDate, which is strictly after
 * SubscriptionDate. The interval and buffer need not be equal; only their
 * sum plus one second must fit in this floor.
 */
constexpr std::uint32_t kMinInvestmentPeriod = std::chrono::seconds{180}.count();
// This is 946708560 seconds which 30 x 365.2425 days (the average length of a Gregorian year).
constexpr std::uint32_t kMaxInvestmentPeriod = std::chrono::seconds{std::chrono::years{30}}.count();

/**
 * Maximum entries in a vault manager's mandate. Bounds the open positions of
 * a managed vault and so the positions read made by every pricing transaction.
 */
constexpr std::size_t kMaxMandateEntries = 16;

/**
 * Maximum recursion depth for vault shares being put as an asset inside
 * another vault; counted from 0
 */
constexpr std::uint8_t kMaxAssetCheckDepth = 5;

/**
 * Maximum length of a Data field in Escrow object that can be updated by WASM code.
 */
constexpr std::size_t kMaxWasmDataLength = 1 * 1024;  // 1KB

/**
 * Maximum MaximumAmount of a TokenIssuance, in base units (10^15). Bounded
 * to what Number/STAmount arithmetic represents exactly, so the supply-cap
 * comparison can never be affected by mantissa rounding.
 */
constexpr std::uint64_t kMaxTokenIssuanceAmount = 1'000'000'000'000'000ull;
static_assert(kMaxTokenIssuanceAmount <= kMaxMpTokenAmount);

/**
 * Maximum TokenScale of a TokenIssuance: 10^scale must stay in exact int64
 * range. 10^19 > 2^63-1 > 10^18
 */
constexpr std::uint8_t kMaxTokenIssuanceScale = 18;

/**
 * Maximum amount of data transfer across hostfunction<->wasm border.
 */
constexpr std::size_t kWasmTransferLimit = 1 << 20;  // 1MB

/**
 * A ledger index.
 */
using LedgerIndex = std::uint32_t;

constexpr std::uint32_t kFlagLedgerInterval = 256;

/**
 * Returns true if the given ledgerIndex is a voting ledgerIndex
 */
bool
isVotingLedger(LedgerIndex seq);

/**
 * Returns true if the given ledgerIndex is a flag ledgerIndex
 */
bool
isFlagLedger(LedgerIndex seq);

/**
 * A transaction identifier.
 * The value is computed as the hash of the
 * canonicalized, serialized transaction object.
 */
using TxID = UInt256;

/**
 * The maximum number of trustlines to delete as part of AMM account
 * deletion cleanup.
 */
constexpr std::uint16_t kMaxDeletableAmmTrustLines = 512;

/**
 * The maximum length of a URI inside an Oracle
 */
constexpr std::size_t kMaxOracleUri = 256;

/**
 * The maximum length of a Provider inside an Oracle
 */
constexpr std::size_t kMaxOracleProvider = 256;

/**
 * The maximum size of a data series array inside an Oracle
 */
constexpr std::size_t kMaxOracleDataSeries = 10;

/**
 * The maximum length of a SymbolClass inside an Oracle
 */
constexpr std::size_t kMaxOracleSymbolClass = 16;

/**
 * The maximum allowed time difference between lastUpdateTime and the time
 * of the last closed ledger
 */
constexpr std::size_t kMaxLastUpdateTimeDelta = 300;

/**
 * The maximum price scaling factor
 */
constexpr std::size_t kMaxPriceScale = 20;

/**
 * The maximum percentage of outliers to trim
 */
constexpr std::size_t kMaxTrim = 25;

/**
 * The maximum number of delegate permissions an account can grant
 */
constexpr std::size_t kPermissionMaxSize = 10;

/**
 * The maximum number of transactions that can be in a batch.
 */
constexpr std::size_t kMaxBatchTxCount = 8;

/**
 * The maximum number of batch signers.
 */
constexpr std::size_t kMaxBatchSigners = kMaxBatchTxCount * 3;

/**
 * Length of a secp256k1 scalar in bytes.
 */
constexpr std::size_t kEcScalarLength = kMPT_SCALAR_SIZE;

/**
 * Length of EC point (compressed)
 */
constexpr std::size_t kCompressedEcPointLength = 33;

/**
 * Length of one compressed EC point component in an EC ElGamal ciphertext.
 */
constexpr std::size_t kEcCiphertextComponentLength = kMPT_ELGAMAL_CIPHER_SIZE;

/**
 * EC ElGamal ciphertext length: two compressed EC points concatenated.
 */
constexpr std::size_t kEcGamalEncryptedTotalLength = kMPT_ELGAMAL_TOTAL_SIZE;

/**
 * Length of EC public key (compressed)
 */
constexpr std::size_t kEcPubKeyLength = kMPT_PUBKEY_SIZE;

/**
 * Length of EC private key in bytes
 */
constexpr std::size_t kEcPrivKeyLength = kMPT_PRIVKEY_SIZE;

/**
 * Length of the EC blinding factor in bytes
 */
constexpr std::size_t kEcBlindingFactorLength = kMPT_BLINDING_FACTOR_SIZE;

/**
 * Length of Schnorr ZKProof for public key registration (compact form) in bytes
 */
constexpr std::size_t kEcSchnorrProofLength = kMPT_SCHNORR_PROOF_SIZE;

/**
 * Length of Pedersen Commitment (compressed)
 */
constexpr std::size_t kEcPedersenCommitmentLength = kMPT_PEDERSEN_COMMIT_SIZE;

/**
 * Length of single bulletproof (range proof for 1 commitment) in bytes
 */
constexpr std::size_t kEcSingleBulletproofLength = kMPT_SINGLE_BULLETPROOF_SIZE;

/**
 * Length of double bulletproof (range proof for 2 commitments) in bytes
 */
constexpr std::size_t kEcDoubleBulletproofLength = kMPT_DOUBLE_BULLETPROOF_SIZE;

/**
 * Length of the compact sigma proof component for ConfidentialMPTSend.
 */
constexpr std::size_t kEcSendSigmaProofLength = SECP256K1_COMPACT_STANDARD_PROOF_SIZE;

/**
 * 192 bytes compact sigma proof + 754 bytes double bulletproof.
 */
constexpr std::size_t kEcSendProofLength = kEcSendSigmaProofLength + kEcDoubleBulletproofLength;

/**
 * Length of the compact sigma proof component for ConfidentialMPTConvertBack.
 */
constexpr std::size_t kEcConvertBackSigmaProofLength = SECP256K1_COMPACT_CONVERTBACK_PROOF_SIZE;

/**
 * 128 bytes compact sigma proof + 688 bytes single bulletproof.
 */
constexpr std::size_t kEcConvertBackProofLength =
    kEcConvertBackSigmaProofLength + kEcSingleBulletproofLength;

/**
 * Length of the ZKProof for ConfidentialMPTClawback.
 */
constexpr std::size_t kEcClawbackProofLength = SECP256K1_COMPACT_CLAWBACK_PROOF_SIZE;

/**
 * Length of compact equality proof.
 */
constexpr std::size_t kEcEqualityProofLength = 128;

/**
 * Extra base fee multiplier charged to confidential MPT transactions.
 */
constexpr std::uint32_t kConfidentialFeeMultiplier = 9;

/**
 * Under ConfidentialTransferLattice, the largest number of fresh ciphertexts
 * summed into a holder's balance whose sum still decrypts (Lether's t).
 */
constexpr std::uint8_t kLatticeMaxAdds = 23;

/**
 * Under ConfidentialTransferLattice, the largest confidential amount: a
 * lattice ciphertext holds 32 bits.
 */
constexpr std::uint64_t kLatticeMaxAmount = std::numeric_limits<std::uint32_t>::max();

/**
 * Under ConfidentialTransferLattice, the length of an encrypted amount field
 * that holds one part only, the c being in another field: one polynomial.
 */
constexpr std::size_t kLatticePartLength = 352;

/**
 * Under ConfidentialTransferLattice, the length of the message that follows
 * the proof in a Clawback's sfZKProof: one byte a coefficient.
 */
constexpr std::size_t kLatticeMessageLength = 64;

/**
 * Under ConfidentialTransferLattice, the largest proof.
 */
constexpr std::size_t kLatticeMaxProofLength = 49'152;

/**
 * Under ConfidentialTransferLattice, the extra base fee multiplier of a
 * transaction with a lattice proof (Send, ConvertBack, Clawback, and
 * MergeInbox with a refresh), priced at the dearest verify.
 */
constexpr std::uint32_t kLatticeFeeMultiplier = 34;

/**
 * Maximum value a confidential MPT key epoch may reach.
 */
constexpr std::uint32_t kMaxKeyEpoch = std::numeric_limits<std::uint32_t>::max();

/**
 * Compressed EC point prefix for even y-coordinate
 */
constexpr std::uint8_t kEcCompressedPrefixEvenY = 0x02;

/**
 * Compressed EC point prefix for odd y-coordinate
 */
constexpr std::uint8_t kEcCompressedPrefixOddY = 0x03;

/**
 * First byte of a Falcon-512 public key: the Falcon header 0x00 + log2(512)
 */
constexpr std::uint8_t kFalconPublicKeyHeader = 0x09;

/**
 * First byte of a SLH-DSA-SHA2-128s public key, before PK.seed and PK.root
 */
constexpr std::uint8_t kSphincsPublicKeyHeader = 0xF5;

/**
 * First byte of a SHRINCS public key, before the 48-byte SHRINCS public key
 */
constexpr std::uint8_t kShrincsPublicKeyHeader = 0xF7;

}  // namespace xrpl
