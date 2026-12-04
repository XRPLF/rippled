#pragma once

#include <xrpl/beast/core/SemanticVersion.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

#include <cstddef>
#include <string_view>
#include <type_traits>
#include <utility>

namespace xrpl {

/**
 * The `api_version` numbers this server serves.
 *
 * A request naming a version in [kApiMinimumSupportedVersion,
 * kApiMaximumSupportedVersion] is served. With `[beta_rpc_api]` set to `1` in
 * the config the range extends to kApiBetaVersion.
 *
 * A request naming no version is served at kApiVersionIfUnspecified, which is 1
 * because a request wanting any later version states it. A WebSocket message
 * names it at its top level. A JSON-RPC request names a version below
 * kApiMinimumSpecVersion in its parameters, and a version from
 * kApiMinimumSpecVersion at its top level only.
 */

namespace rpc {

template <unsigned int Version>
static constexpr std::integral_constant<unsigned, Version> kApiVersion = {};

static constexpr auto kApiInvalidVersion = kApiVersion<0>;
static constexpr auto kApiMinimumSupportedVersion = kApiVersion<1>;
static constexpr auto kApiMaximumSupportedVersion = kApiVersion<2>;
static constexpr auto kApiVersionIfUnspecified = kApiVersion<1>;
static constexpr auto kApiCommandLineVersion = kApiVersion<1>;  // TODO Bump to 2 later
static constexpr auto kApiBetaVersion = kApiVersion<3>;
static constexpr auto kApiMaximumValidVersion = kApiBetaVersion;

/**
 * The first API version that a JSON-RPC request names at its top level. From
 * this version a reply follows the JSON-RPC 2.0 specification. It is not
 * kApiBetaVersion, which is the version that needs [beta_rpc_api].
 */
static constexpr auto kApiMinimumSpecVersion = kApiVersion<3>;

/**
 * Returns whether a reply at @p apiVersion follows the JSON-RPC 2.0
 * specification.
 *
 * @param apiVersion The version that a request is served at.
 * @return True for kApiMinimumSpecVersion and above.
 */
[[nodiscard]] constexpr bool
isSpecVersion(unsigned apiVersion) noexcept
{
    return apiVersion >= kApiMinimumSpecVersion;
}

static_assert(kApiInvalidVersion < kApiMinimumSupportedVersion);
static_assert(
    kApiVersionIfUnspecified >= kApiMinimumSupportedVersion &&
    kApiVersionIfUnspecified <= kApiMaximumSupportedVersion);
static_assert(
    kApiCommandLineVersion >= kApiMinimumSupportedVersion &&
    kApiCommandLineVersion <= kApiMaximumSupportedVersion);
static_assert(kApiMaximumSupportedVersion >= kApiMinimumSupportedVersion);
static_assert(kApiBetaVersion >= kApiMaximumSupportedVersion);
static_assert(kApiMaximumValidVersion >= kApiMaximumSupportedVersion);

/**
 * Values accepted in the `ripplerpc` request field, which selects the shape of
 * the JSON-RPC reply envelope. Distinct from `kJsonRpcVersion` in JsonRpc.h,
 * which names the JSON-RPC protocol itself, and from the `api_version`
 * constants above, which select the content of the response.
 */
inline constexpr std::string_view kRippleRpcVersion1{"1.0"};
inline constexpr std::string_view kRippleRpcVersion2{"2.0"};
inline constexpr std::string_view kRippleRpcVersion3{"3.0"};

inline void
setVersion(json::Value& parent, unsigned int apiVersion, bool betaEnabled)
{
    XRPL_ASSERT(apiVersion != kApiInvalidVersion, "xrpl::rpc::setVersion : input is valid");

    auto& retObj = parent[jss::version] = json::ValueType::Object;

    if (apiVersion == kApiVersionIfUnspecified)
    {
        // API version numbers used in API version 1
        static beast::SemanticVersion const kFirstVersion{"1.0.0"};
        static beast::SemanticVersion const kGoodVersion{"1.0.0"};
        static beast::SemanticVersion const kLastVersion{"1.0.0"};

        retObj[jss::first] = kFirstVersion.print();
        retObj[jss::good] = kGoodVersion.print();
        retObj[jss::last] = kLastVersion.print();
    }
    else
    {
        retObj[jss::first] = kApiMinimumSupportedVersion.value;
        retObj[jss::last] = betaEnabled ? kApiBetaVersion : kApiMaximumSupportedVersion;
    }
}

/**
 * Retrieve the api version number from the json value
 *
 * Note that APIInvalidVersion will be returned if
 * 1) the version number field has a wrong format
 * 2) the version number retrieved is out of the supported range
 * 3) the version number is unspecified and
 *    APIVersionIfUnspecified is out of the supported range
 *
 * @param jv a Json value that may or may not specify
 *        the api version number
 * @param betaEnabled if the beta API version is enabled
 * @return the api version number
 */
inline unsigned int
getAPIVersionNumber(json::Value const& jv, bool betaEnabled)
{
    static json::Value const kMinVersion(rpc::kApiMinimumSupportedVersion);
    json::Value const maxVersion(
        betaEnabled ? rpc::kApiBetaVersion : rpc::kApiMaximumSupportedVersion);

    if (!jv.isObject() || !jv.isMember(jss::api_version))
        return rpc::kApiVersionIfUnspecified;

    try
    {
        auto const& rawVersion = jv[jss::api_version];
        switch (rawVersion.type())
        {
            case json::ValueType::Int:
                if (rawVersion.asInt() < 0)
                    return rpc::kApiInvalidVersion;
                [[fallthrough]];
            case json::ValueType::UInt: {
                auto const apiVersion = rawVersion.asUInt();
                if (apiVersion < kMinVersion || apiVersion > maxVersion)
                    return rpc::kApiInvalidVersion;
                return apiVersion;
            }
            default:
                return rpc::kApiInvalidVersion;
        }
    }
    catch (...)
    {
        return rpc::kApiInvalidVersion;
    }
}

/**
 * Returns whether an `api_version` member names an integer of
 * kApiMinimumSpecVersion or above.
 *
 * @param named The value of the member, or null for an absent member.
 * @return True for an integer of kApiMinimumSpecVersion or above. False for
 *         each other value, also for a string or a real number.
 * @note The result does not tell whether the server serves that version.
 */
[[nodiscard]] inline bool
namesSpecVersion(json::Value const& named)
{
    return (named.isUInt() || (named.isInt() && named.asInt() > 0)) &&
        named.asUInt() >= kApiMinimumSpecVersion;
}

}  // namespace rpc

template <unsigned MinVer, unsigned MaxVer, typename Fn, typename... Args>
void
forApiVersions(Fn const& fn, Args&&... args)
    requires                                         //
    (MaxVer >= MinVer) &&                            //
    (MinVer >= rpc::kApiMinimumSupportedVersion) &&  //
    (rpc::kApiMaximumValidVersion >= MaxVer) && requires {
        fn(std::integral_constant<unsigned int, MinVer>{}, std::forward<Args>(args)...);
        fn(std::integral_constant<unsigned int, MaxVer>{}, std::forward<Args>(args)...);
    }
{
    static constexpr auto kSize = MaxVer + 1 - MinVer;
    [&]<std::size_t... Offset>(std::index_sequence<Offset...>) {
        // NOLINTBEGIN(bugprone-use-after-move)
        (((void)fn(
             std::integral_constant<unsigned int, MinVer + Offset>{}, std::forward<Args>(args)...)),
         ...);
        // NOLINTEND(bugprone-use-after-move)
    }(std::make_index_sequence<kSize>{});
}

template <typename Fn, typename... Args>
void
forAllApiVersions(Fn const& fn, Args&&... args)
    requires requires {
        forApiVersions<rpc::kApiMinimumSupportedVersion, rpc::kApiMaximumValidVersion>(
            fn, std::forward<Args>(args)...);
    }
{
    forApiVersions<rpc::kApiMinimumSupportedVersion, rpc::kApiMaximumValidVersion>(
        fn, std::forward<Args>(args)...);
}

}  // namespace xrpl
