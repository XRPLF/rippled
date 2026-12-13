#pragma once

#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/amount.h>

#include <xrpld/app/misc/TxQ.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/PathAsset.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STPathSet.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/tx/paths/detail/Steps.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl::test::jtx {

/**
 * Generic helper class for helper classes that set a field on a JTx.
 *
 * Not every helper will be able to use this because of conversions and other
 * issues, but for classes where it's straightforward, this can simplify things.
 */
template <
    class SField,
    // NOLINTNEXTLINE(readability-redundant-typename): typename required by MSVC
    class StoredValue = typename SField::type::value_type,
    class OutputValue = StoredValue>
struct JTxField
{
    using SF = SField;
    using SV = StoredValue;
    using OV = OutputValue;

protected:
    SF const& sfield_;
    SV value_;

public:
    explicit JTxField(SF const& sfield, SV value) : sfield_(sfield), value_(std::move(value))
    {
    }

    virtual ~JTxField() = default;

    [[nodiscard]] virtual OV
    value() const = 0;

    virtual void
    operator()(Env&, JTx& jt) const
    {
        jt.jv[sfield_.jsonName] = value();
    }
};

template <class SField, class StoredValue>
struct JTxField<SField, StoredValue, StoredValue>
{
    using SF = SField;
    using SV = StoredValue;
    using OV = SV;

protected:
    SF const& sfield_;
    SV value_;

public:
    explicit JTxField(SF const& sfield, SV value) : sfield_(sfield), value_(std::move(value))
    {
    }

    void
    operator()(Env&, JTx& jt) const
    {
        jt.jv[sfield_.jsonName] = value_;
    }
};

struct TimePointField : public JTxField<SF_UINT32, NetClock::time_point, NetClock::rep>
{
    using SF = SF_UINT32;
    using SV = NetClock::time_point;
    using OV = NetClock::rep;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit TimePointField(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        return value_.time_since_epoch().count();
    }
};

struct UInt256Field : public JTxField<SF_UINT256, UInt256, std::string>
{
    using SF = SF_UINT256;
    using SV = UInt256;
    using OV = std::string;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit UInt256Field(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        return to_string(value_);
    }
};

struct AccountIdField : public JTxField<SF_ACCOUNT, AccountID, std::string>
{
    using SF = SF_ACCOUNT;
    using SV = AccountID;
    using OV = std::string;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit AccountIdField(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        return toBase58(value_);
    }
};

struct StAmountField : public JTxField<SF_AMOUNT, STAmount, json::Value>
{
    using SF = SF_AMOUNT;
    using SV = STAmount;
    using OV = json::Value;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit StAmountField(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        return value_.getJson(JsonOptions::Values::None);
    }
};

struct IssueField : public JTxField<SF_ISSUE, Asset, json::Value>
{
    using SF = SF_ISSUE;
    using SV = Asset;
    using OV = json::Value;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit IssueField(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        return toJson(value_);
    }
};

/**
 * Sets an array of sfPriceOracle inner objects from (Owner, OracleDocumentID) pairs.
 */
struct PriceOraclesField
    : public JTxField<SField, std::vector<std::pair<AccountID, std::uint32_t>>, json::Value>
{
    using SF = SField;
    using SV = std::vector<std::pair<AccountID, std::uint32_t>>;
    using OV = json::Value;
    using Base = JTxField<SF, SV, OV>;

protected:
    using Base::value_;

public:
    explicit PriceOraclesField(SF const& sfield, SV const& value) : JTxField(sfield, value)
    {
    }

    [[nodiscard]] OV
    value() const override
    {
        json::Value oracles{json::ValueType::Array};
        for (auto const& [owner, documentID] : value_)
        {
            json::Value oracle;
            oracle[sfPriceOracle.jsonName][sfOwner.jsonName] = toBase58(owner);
            oracle[sfPriceOracle.jsonName][sfOracleDocumentID.jsonName] = documentID;
            oracles.append(oracle);
        }
        return oracles;
    }
};

struct BlobField : public JTxField<SF_VL, std::string>
{
    using SF = SF_VL;
    using SV = std::string;
    using Base = JTxField<SF, SV, SV>;

    using JTxField::JTxField;

    explicit BlobField(SF const& sfield, Slice const& cond) : JTxField(sfield, strHex(cond))
    {
    }

    template <size_t N>
    explicit BlobField(SF const& sfield, std::array<std::uint8_t, N> const& c)
        : BlobField(sfield, makeSlice(c))
    {
    }
};

template <class SField, class UnitTag, class ValueType>
struct ValueUnitField : public JTxField<SField, unit::ValueUnit<UnitTag, ValueType>, ValueType>
{
    using SF = SField;
    using SV = unit::ValueUnit<UnitTag, ValueType>;
    using OV = ValueType;
    using Base = JTxField<SF, SV, OV>;

    static_assert(std::is_same_v<OV, typename SField::type::value_type>);

protected:
    using Base::value_;

public:
    using JTxField<SF, SV, OV>::JTxField;

    [[nodiscard]] OV
    value() const override
    {
        return value_.value();
    }
};

template <class JTxField>
struct JTxFieldWrapper
{
    using JF = JTxField;
    using SF = JF::SF;
    using SV = JF::SV;

protected:
    SF const& sfield_;

public:
    explicit JTxFieldWrapper(SF const& sfield) : sfield_(sfield)
    {
    }

    JF
    operator()(SV const& value) const
    {
        return JTxField(sfield_, value);
    }
};

template <>
struct JTxFieldWrapper<BlobField>
{
    using JF = BlobField;
    using SF = JF::SF;
    using SV = JF::SV;

protected:
    SF const& sfield_;

public:
    explicit JTxFieldWrapper(SF const& sfield) : sfield_(sfield)
    {
    }

    JF
    operator()(SV const& cond) const
    {
        return JF(sfield_, makeSlice(cond));
    }

    JF
    operator()(Slice const& cond) const
    {
        return JF(sfield_, cond);
    }

    template <size_t N>
    JF
    operator()(std::array<std::uint8_t, N> const& c) const
    {
        return operator()(makeSlice(c));
    }
};

// NOLINTNEXTLINE(readability-redundant-typename): typename required by MSVC
template <class SField, class UnitTag, class ValueType = typename SField::type::value_type>
using ValueUnitWrapper = JTxFieldWrapper<ValueUnitField<SField, UnitTag, ValueType>>;

// NOLINTNEXTLINE(readability-redundant-typename): typename required by MSVC
template <class SField, class StoredValue = typename SField::type::value_type>
using SimpleField = JTxFieldWrapper<JTxField<SField, StoredValue>>;

/**
 * General field definitions, or fields used in multiple transaction namespaces
 */
auto const kData = JTxFieldWrapper<BlobField>(sfData);

auto const kAmount = JTxFieldWrapper<StAmountField>(sfAmount);

// Functions used in debugging
json::Value
getAccountOffers(Env& env, AccountID const& acct, bool current = false);

inline json::Value
getAccountOffers(Env& env, Account const& acct, bool current = false)
{
    return getAccountOffers(env, acct.id(), current);
}

json::Value
getAccountLines(Env& env, AccountID const& acctId);

inline json::Value
getAccountLines(Env& env, Account const& acct)
{
    return getAccountLines(env, acct.id());
}

template <typename... IOU>
json::Value
getAccountLines(Env& env, AccountID const& acctId, IOU... ious)
{
    auto jrr = getAccountLines(env, acctId);
    json::Value res;
    for (auto const& line : jrr[jss::lines])
    {
        for (auto const& iou : {ious...})
        {
            if (line[jss::currency].asString() == to_string(iou.currency))
            {
                json::Value v;
                v[jss::currency] = line[jss::currency];
                v[jss::balance] = line[jss::balance];
                v[jss::limit] = line[jss::limit];
                v[jss::account] = line[jss::account];
                res[jss::lines].append(v);
            }
        }
    }
    if (!res.isNull())
        return res;
    return jrr;
}

[[nodiscard]] bool
checkArraySize(json::Value const& val, unsigned int size);

/**
 * Reports whether @p reply carries the version 2 envelope: `jsonrpc` equal to
 * rpc::kJsonRpcVersion and `ripplerpc` equal to rpc::kRippleRpcVersion2, both
 * present.
 *
 * @param reply The reply to inspect.
 * @return True when both members are present with those values.
 */
[[nodiscard]]
inline bool
hasEnvelope2(json::Value const& reply)
{
    return reply.isMember(jss::jsonrpc) && reply[jss::jsonrpc] == rpc::kJsonRpcVersion &&
        reply.isMember(jss::ripplerpc) && reply[jss::ripplerpc] == rpc::kRippleRpcVersion2;
}

/**
 * Sets the version 2 envelope on @p request: `jsonrpc` to rpc::kJsonRpcVersion
 * and `ripplerpc` to rpc::kRippleRpcVersion2.
 *
 * @param request The request to stamp.
 */
inline void
setEnvelope2(json::Value& request)
{
    request[jss::jsonrpc] = rpc::kJsonRpcVersion;
    request[jss::ripplerpc] = rpc::kRippleRpcVersion2;
}

// Helper function that returns the owner count on an account.
std::uint32_t
ownerCount(test::jtx::Env const& env, test::jtx::Account const& account);

/* Token (IOU/MPT) Locking */
/******************************************************************************/
uint64_t
mptEscrowed(jtx::Env const& env, jtx::Account const& account, jtx::MPT const& mpt);

uint64_t
issuerMPTEscrowed(jtx::Env const& env, jtx::MPT const& mpt);

jtx::PrettyAmount
issuerBalance(jtx::Env& env, jtx::Account const& account, Issue const& issue);

jtx::PrettyAmount
issuerEscrowed(jtx::Env& env, jtx::Account const& account, Issue const& issue);

// Helper function that returns the sponsored owner count on an account.
std::uint32_t
sponsoredOwnerCount(test::jtx::Env const& env, test::jtx::Account const& account);

// Helper function that returns the sponsoring owner count on an account.
std::uint32_t
sponsoringOwnerCount(test::jtx::Env const& env, test::jtx::Account const& account);

// Helper function that returns the sponsoring account count on an account.
std::uint32_t
sponsoringAccountCount(test::jtx::Env const& env, test::jtx::Account const& account);

[[nodiscard]]
inline bool
checkVL(Slice const& result, std::string const& expected)
{
    Serializer s;
    s.addRaw(result);
    return s.getString() == expected;
}

[[nodiscard]]
inline bool
checkVL(SLE::ConstRef sle, SField const& field, std::string const& expected)
{
    return strHex(expected) == strHex(sle->getFieldVL(field));
}

/* Path finding */
/******************************************************************************/
void
stpathAppendOne(STPath& st, Account const& account);

template <class T>
void
stpathAppendOne(STPath& st, T const& t)
    requires(std::is_constructible_v<Account, T>)
{
    stpathAppendOne(st, Account{t});
}

void
stpathAppendOne(STPath& st, STPathElement const& pe);

template <class T, class... Args>
void
stpathAppend(STPath& st, T const& t, Args const&... args)
{
    stpathAppendOne(st, t);
    if constexpr (sizeof...(args) > 0)
        stpathAppend(st, args...);
}

template <class... Args>
void
stpathsetAppend(STPathSet& st, STPath const& p, Args const&... args)
{
    st.pushBack(p);
    if constexpr (sizeof...(args) > 0)
        stpathsetAppend(st, args...);
}

bool
equal(STAmount const& sa1, STAmount const& sa2);

template <class... Args>
STPath
stpath(Args const&... args)
{
    STPath st;
    stpathAppend(st, args...);
    return st;
}

template <class... Args>
bool
same(STPathSet const& st1, Args const&... args)
{
    STPathSet st2;
    stpathsetAppend(st2, args...);
    if (st1.size() != st2.size())
        return false;

    return std::ranges::all_of(
        st2, [&st1](auto const& p) { return std::ranges::find(st1, p) != st1.end(); });
}

json::Value
rpf(jtx::Account const& src,
    jtx::Account const& dst,
    STAmount const& dstAmount,
    std::optional<STAmount> const& sendMax = std::nullopt,
    std::optional<PathAsset> const& srcAsset = std::nullopt,
    std::optional<AccountID> const& srcIssuer = std::nullopt);

jtx::Env
pathTestEnv(beast::unit_test::Suite& suite);

class Gate
{
private:
    std::condition_variable cv_;
    std::mutex mutex_;
    bool signaled_ = false;

public:
    // Thread safe, blocks until signaled or period expires.
    // Returns `true` if signaled.
    template <class Rep, class Period>
    bool
    waitFor(std::chrono::duration<Rep, Period> const& relTime)
    {
        std::unique_lock<std::mutex> lk(mutex_);
        auto const b = cv_.wait_for(lk, relTime, [this] { return signaled_; });
        signaled_ = false;
        return b;
    }

    void
    signal()
    {
        std::scoped_lock const lk(mutex_);
        signaled_ = true;
        cv_.notify_all();
    }
};

json::Value
findPathsRequest(
    jtx::Env& env,
    jtx::Account const& src,
    jtx::Account const& dst,
    STAmount const& saDstAmount,
    std::optional<STAmount> const& saSendMax = std::nullopt,
    std::optional<PathAsset> const& srcAsset = std::nullopt,
    std::optional<AccountID> const& srcIssuer = std::nullopt,
    std::optional<UInt256> const& domain = std::nullopt);

std::tuple<STPathSet, STAmount, STAmount>
findPaths(
    jtx::Env& env,
    jtx::Account const& src,
    jtx::Account const& dst,
    STAmount const& saDstAmount,
    std::optional<STAmount> const& saSendMax = std::nullopt,
    std::optional<PathAsset> const& srcAsset = std::nullopt,
    std::optional<AccountID> const& srcIssuer = std::nullopt,
    std::optional<UInt256> const& domain = std::nullopt);

std::tuple<STPathSet, STAmount, STAmount>
findPathsByElement(
    jtx::Env& env,
    jtx::Account const& src,
    jtx::Account const& dst,
    STAmount const& saDstAmount,
    std::optional<STAmount> const& saSendMax = std::nullopt,
    std::optional<STPathElement> const& srcElement = std::nullopt,
    std::optional<AccountID> const& srcIssuer = std::nullopt,
    std::optional<UInt256> const& domain = std::nullopt);

/******************************************************************************/

XRPAmount
txFee(Env const& env, std::uint16_t n);

PrettyAmount
xrpMinusFee(Env const& env, std::int64_t xrpAmount);

bool
expectHolding(
    Env const& env,
    AccountID const& account,
    STAmount const& value,
    bool defaultLimits = false);

template <typename... Amts>
bool
expectHolding(Env const& env, AccountID const& account, STAmount const& value, Amts const&... amts)
{
    return expectHolding(env, account, value, false) && expectHolding(env, account, amts...);
}

bool
expectHolding(Env const& env, AccountID const& account, None const& value);

bool
expectMPT(Env const& env, AccountID const& account, STAmount const& value);

bool
expectOffers(
    Env const& env,
    AccountID const& account,
    std::uint16_t size,
    std::vector<Amounts> const& toMatch = {});

/**
 * Return the ledger entries in an account's owner directory.
 */
std::vector<SLE::const_pointer>
ownerDirEntries(ReadView const& view, AccountID const& account);

json::Value
ledgerEntryRoot(Env& env, Account const& acct);

json::Value
ledgerEntryState(Env& env, Account const& acctA, Account const& acctB, std::string const& currency);

json::Value
ledgerEntryOffer(jtx::Env& env, jtx::Account const& acct, std::uint32_t offerSeq);

json::Value
ledgerEntryMPT(jtx::Env& env, jtx::Account const& acct, MPTID const& mptID);

json::Value
getBookOffers(jtx::Env& env, Asset const& takerPays, Asset const& takerGets);

json::Value
accountBalance(Env& env, Account const& acct);

[[nodiscard]] bool
expectLedgerEntryRoot(Env& env, Account const& acct, STAmount const& expectedValue);

/* Crossing Limits */
/******************************************************************************/

void
nOffers(Env& env, std::size_t n, Account const& account, STAmount const& in, STAmount const& out);

/* Pay Strand */
/***************************************************************/

struct DirectStepInfo
{
    AccountID src;
    AccountID dst;
    Currency currency;
};

struct MPTEndpointStepInfo
{
    AccountID src;
    AccountID dst;
    MPTID mptid;
};

struct XRPEndpointStepInfo
{
    AccountID acc;
};

// Currency/MPTID path element
STPathElement
cpe(PathAsset const& pa);

// Currency/MPTID and issuer path element
STPathElement
ipe(Asset const& asset);

// Issuer path element
STPathElement
iape(AccountID const& account);

// Account path element
STPathElement
ape(AccountID const& a);

// All path element
STPathElement
allPathElements(AccountID const& a, Asset const& asset);

bool
equal(std::unique_ptr<Step> const& s1, DirectStepInfo const& dsi);

bool
equal(std::unique_ptr<Step> const& s1, MPTEndpointStepInfo const& dsi);

bool
equal(std::unique_ptr<Step> const& s1, XRPEndpointStepInfo const& xrpStepInfo);

bool
equal(std::unique_ptr<Step> const& s1, xrpl::Book const& bsi);

template <class Iter>
bool
strandEqualHelper(Iter i)
{
    // base case. all args processed and found equal.
    return true;
}

template <class Iter, class StepInfo, class... Args>
bool
strandEqualHelper(Iter i, StepInfo&& si, Args&&... args)
{
    if (!jtx::equal(*i, std::forward<StepInfo>(si)))
        return false;
    return strandEqualHelper(++i, std::forward<Args>(args)...);
}

template <class... Args>
bool
equal(Strand const& strand, Args&&... args)
{
    if (strand.size() != sizeof...(Args))
        return false;
    if (strand.empty())
        return true;
    return strandEqualHelper(strand.begin(), std::forward<Args>(args)...);
}

/***************************************************************/

/* Check */
/***************************************************************/
namespace check {

/**
 * Create a check.
 */
template <typename A>
    requires std::is_same_v<A, AccountID>
json::Value
create(A const& account, A const& dest, STAmount const& sendMax)
{
    json::Value jv;
    jv[sfAccount.jsonName] = to_string(account);
    jv[sfSendMax.jsonName] = sendMax.getJson(JsonOptions::Values::None);
    jv[sfDestination.jsonName] = to_string(dest);
    jv[sfTransactionType.jsonName] = jss::CheckCreate;
    return jv;
}

inline json::Value
create(jtx::Account const& account, jtx::Account const& dest, STAmount const& sendMax)
{
    return create(account.id(), dest.id(), sendMax);
}

}  // namespace check

inline constexpr FeeLevel64 kBaseFeeLevel{TxQ::kBaseLevel};
inline constexpr FeeLevel64 kMinEscalationFeeLevel = kBaseFeeLevel * 500;

inline UInt256
getCheckIndex(AccountID const& account, std::uint32_t const sequence)
{
    return keylet::check(account, SeqProxy::rawSequence(sequence)).key;
}

template <class Suite>
void
checkMetrics(
    Suite& test,
    jtx::Env& env,
    std::size_t expectedCount,
    std::optional<std::size_t> expectedMaxCount,
    std::size_t expectedInLedger,
    std::size_t expectedPerLedger,
    std::uint64_t expectedMinFeeLevel = kBaseFeeLevel.fee(),
    std::uint64_t expectedMedFeeLevel = kMinEscalationFeeLevel.fee(),
    std::source_location const location = std::source_location::current())
{
    int const line = location.line();
    char const* file = location.file_name();
    FeeLevel64 const expectedMin{expectedMinFeeLevel};
    FeeLevel64 const expectedMed{expectedMedFeeLevel};
    auto const metrics = env.app().getTxQ().getMetrics(*env.current());
    using namespace std::string_literals;

    metrics.referenceFeeLevel == kBaseFeeLevel
        ? test.pass()
        : test.fail(
              "reference: "s + std::to_string(metrics.referenceFeeLevel.value()) + "/" +
                  std::to_string(kBaseFeeLevel.value()),
              file,
              line);

    metrics.txCount == expectedCount
        ? test.pass()
        : test.fail(
              "txCount: "s + std::to_string(metrics.txCount) + "/" + std::to_string(expectedCount),
              file,
              line);

    metrics.txQMaxSize == expectedMaxCount
        ? test.pass()
        : test.fail(
              "txQMaxSize: "s + std::to_string(metrics.txQMaxSize.value_or(0)) + "/" +
                  std::to_string(expectedMaxCount.value_or(0)),
              file,
              line);

    metrics.txInLedger == expectedInLedger
        ? test.pass()
        : test.fail(
              "txInLedger: "s + std::to_string(metrics.txInLedger) + "/" +
                  std::to_string(expectedInLedger),
              file,
              line);

    metrics.txPerLedger == expectedPerLedger
        ? test.pass()
        : test.fail(
              "txPerLedger: "s + std::to_string(metrics.txPerLedger) + "/" +
                  std::to_string(expectedPerLedger),
              file,
              line);

    metrics.minProcessingFeeLevel == expectedMin
        ? test.pass()
        : test.fail(
              "minProcessingFeeLevel: "s + std::to_string(metrics.minProcessingFeeLevel.value()) +
                  "/" + std::to_string(expectedMin.value()),
              file,
              line);

    metrics.medFeeLevel == expectedMed
        ? test.pass()
        : test.fail(
              "medFeeLevel: "s + std::to_string(metrics.medFeeLevel.value()) + "/" +
                  std::to_string(expectedMed.value()),
              file,
              line);

    auto const expectedCurFeeLevel = expectedInLedger > expectedPerLedger
        ? expectedMed * expectedInLedger * expectedInLedger /
            (expectedPerLedger * expectedPerLedger)
        : metrics.referenceFeeLevel;

    metrics.openLedgerFeeLevel == expectedCurFeeLevel
        ? test.pass()
        : test.fail(
              "openLedgerFeeLevel: "s + std::to_string(metrics.openLedgerFeeLevel.value()) + "/" +
                  std::to_string(expectedCurFeeLevel.value()),
              file,
              line);
}

/* LoanBroker */
/******************************************************************************/

namespace loan_broker {

json::Value
set(AccountID const& account, UInt256 const& vaultId, std::uint32_t flags = 0);

// Use "del" because "delete" is a reserved word in C++.
json::Value
del(AccountID const& account, UInt256 const& brokerID, std::uint32_t flags = 0);

json::Value
coverDeposit(
    AccountID const& account,
    UInt256 const& brokerID,
    STAmount const& amount,
    std::uint32_t flags = 0);

json::Value
coverWithdraw(
    AccountID const& account,
    UInt256 const& brokerID,
    STAmount const& amount,
    std::uint32_t flags = 0);

// Must specify at least one of loanBrokerID or amount.
json::Value
coverClawback(AccountID const& account, std::uint32_t flags = 0);

auto const kLoanBrokerId = JTxFieldWrapper<UInt256Field>(sfLoanBrokerID);

auto const kManagementFeeRate =
    ValueUnitWrapper<SF_UINT16, unit::TenthBipsTag>(sfManagementFeeRate);

auto const kDebtMaximum = SimpleField<SF_NUMBER>(sfDebtMaximum);

auto const kCoverRateMinimum = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfCoverRateMinimum);

auto const kCoverRateLiquidation =
    ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfCoverRateLiquidation);

auto const kDestination = JTxFieldWrapper<AccountIdField>(sfDestination);

auto const kDomainId = JTxFieldWrapper<UInt256Field>(sfDomainID);

auto const kCollateralAsset = JTxFieldWrapper<IssueField>(sfCollateralAsset);

auto const kPriceOracles = JTxFieldWrapper<PriceOraclesField>(sfPriceOracles);

auto const kPriceMaxAge = SimpleField<SF_UINT32>(sfPriceMaxAge);

auto const kLtvInitial = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfLTVInitial);

auto const kLtvMaintenance = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfLTVMaintenance);

auto const kLtvLiquidation = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfLTVLiquidation);

auto const kMarginCallPeriod = SimpleField<SF_UINT32>(sfMarginCallPeriod);

auto const kLiquidationBonus = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfLiquidationBonus);

}  // namespace loan_broker

/* Firewall */
/******************************************************************************/
namespace firewall {

/**
 * Create a firewall. The counterparty and backup are required on creation.
 */
json::Value
set(AccountID const& account, AccountID const& counterparty, AccountID const& backup);

/**
 * Update the firewall named by firewallID. Needs a counterparty signature.
 */
json::Value
set(AccountID const& account, UInt256 const& firewallID);

/**
 * Delete a firewall. Needs a counterparty signature.
 */
json::Value
del(AccountID const& account, UInt256 const& firewallID);

/**
 * Preauthorize a destination. Needs a counterparty signature.
 */
json::Value
authorize(AccountID const& account, UInt256 const& firewallID, AccountID const& authorized);

/**
 * Remove a preauthorized destination. Needs a counterparty signature.
 */
json::Value
unauthorize(AccountID const& account, UInt256 const& firewallID, AccountID const& unauthorized);

/**
 * Create or update the account's limit on the amount's asset.
 */
json::Value
limitSet(AccountID const& account, STAmount const& limitAmount, std::uint32_t period);

/**
 * Delete the account's limit on an asset.
 */
json::Value
limitDelete(AccountID const& account, Asset const& asset);

auto const kCounterparty = JTxFieldWrapper<AccountIdField>(sfCounterparty);

auto const kBackup = JTxFieldWrapper<AccountIdField>(sfBackup);

// For `CounterpartySignature`, use `Sig(sfCounterpartySignature, ...)`

}  // namespace firewall

/* Loan */
/******************************************************************************/
namespace loan {

json::Value
set(AccountID const& account,
    UInt256 const& loanBrokerID,
    Number principalRequested,
    std::uint32_t flags = 0);

auto const kCounterparty = JTxFieldWrapper<AccountIdField>(sfCounterparty);

// For `CounterPartySignature`, use `Sig(sfCounterpartySignature, ...)`

auto const kLoanOriginationFee = SimpleField<SF_NUMBER>(sfLoanOriginationFee);

auto const kLoanServiceFee = SimpleField<SF_NUMBER>(sfLoanServiceFee);

auto const kLatePaymentFee = SimpleField<SF_NUMBER>(sfLatePaymentFee);

auto const kClosePaymentFee = SimpleField<SF_NUMBER>(sfClosePaymentFee);

auto const kOverpaymentFee = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfOverpaymentFee);

auto const kInterestRate = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfInterestRate);

auto const kLateInterestRate = ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfLateInterestRate);

auto const kCloseInterestRate =
    ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfCloseInterestRate);

auto const kOverpaymentInterestRate =
    ValueUnitWrapper<SF_UINT32, unit::TenthBipsTag>(sfOverpaymentInterestRate);

auto const kPaymentTotal = SimpleField<SF_UINT32>(sfPaymentTotal);

auto const kPaymentInterval = SimpleField<SF_UINT32>(sfPaymentInterval);

auto const kGracePeriod = SimpleField<SF_UINT32>(sfGracePeriod);

auto const kCollateralAmount = JTxFieldWrapper<StAmountField>(sfCollateralAmount);

auto const kDeliverMin = JTxFieldWrapper<StAmountField>(sfDeliverMin);

json::Value
manage(AccountID const& account, UInt256 const& loanID, std::uint32_t flags);

json::Value
del(AccountID const& account, UInt256 const& loanID, std::uint32_t flags = 0);

json::Value
pay(AccountID const& account,
    UInt256 const& loanID,
    STAmount const& amount,
    std::uint32_t flags = 0);

json::Value
transfer(
    AccountID const& account,
    uint256 const& loanID,
    uint256 const& brokerID,
    std::uint32_t flags = 0);

}  // namespace loan

/**
 * Set Expiration on a JTx.
 */
class Expiration
{
private:
    std::uint32_t const expiry_;

public:
    explicit Expiration(NetClock::time_point const& expiry)
        : expiry_{expiry.time_since_epoch().count()}
    {
    }

    void
    operator()(Env&, JTx& jt) const
    {
        jt[sfExpiration.jsonName] = expiry_;
    }
};

/**
 * Set SourceTag on a JTx.
 */
class SourceTag
{
private:
    std::uint32_t const tag_;

public:
    explicit SourceTag(std::uint32_t tag) : tag_{tag}
    {
    }

    void
    operator()(Env&, JTx& jt) const
    {
        jt[sfSourceTag.jsonName] = tag_;
    }
};

/**
 * Set DestinationTag on a JTx.
 */
class DestTag
{
private:
    std::uint32_t const tag_;

public:
    explicit DestTag(std::uint32_t tag) : tag_{tag}
    {
    }

    void
    operator()(Env&, JTx& jt) const
    {
        jt[sfDestinationTag.jsonName] = tag_;
    }
};

struct IssuerArgs
{
    jtx::Env& env;
    // 3-letter currency if Issue, ignored if MPT
    std::string token;
    jtx::Account issuer;
    std::vector<jtx::Account> holders = {};  // NOLINT(readability-redundant-member-init)
    // trust-limit if Issue, maxAmount if MPT
    std::optional<std::uint64_t> limit = std::nullopt;
    // 0-50'000 (0-50%)
    std::uint16_t transferFee = 0;
};

namespace detail {

IOU
issueHelperIOU(IssuerArgs const& args);

MPT
issueHelperMPT(IssuerArgs const& args);

}  // namespace detail

template <typename TTester>
void
testHelper2TokensMix(TTester&& tester)
{
    tester(detail::issueHelperMPT, detail::issueHelperMPT);
    tester(detail::issueHelperIOU, detail::issueHelperMPT);
    tester(detail::issueHelperMPT, detail::issueHelperIOU);
}

template <typename TTester>
void
testHelper3TokensMix(TTester&& tester)
{
    tester(detail::issueHelperMPT, detail::issueHelperMPT, detail::issueHelperMPT);
    tester(detail::issueHelperMPT, detail::issueHelperMPT, detail::issueHelperIOU);
    tester(detail::issueHelperMPT, detail::issueHelperIOU, detail::issueHelperMPT);
    tester(detail::issueHelperMPT, detail::issueHelperIOU, detail::issueHelperIOU);
    tester(detail::issueHelperIOU, detail::issueHelperMPT, detail::issueHelperMPT);
    tester(detail::issueHelperIOU, detail::issueHelperMPT, detail::issueHelperIOU);
    tester(detail::issueHelperIOU, detail::issueHelperIOU, detail::issueHelperMPT);
}

}  // namespace xrpl::test::jtx
