#include <Fixtures.h>

#include <tools/validator-keys/Commands.h>
#include <tools/validator-keys/ListSigning.h>
#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <istream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

// A stdin that makes each line when it is asked for one, so a test can sign
// bytes the command has only just printed.
class LineSource : public std::streambuf
{
    std::function<std::string()> next_;
    std::string line_;

public:
    explicit LineSource(std::function<std::string()> next) : next_(std::move(next))
    {
    }

protected:
    int_type
    underflow() override
    {
        line_ = next_() + "\n";
        setg(line_.data(), line_.data(), line_.data() + line_.size());
        return traits_type::to_int_type(line_.front());
    }
};

}  // namespace

Answer
signedBy(SigningKeys const& holder)
{
    return [&holder](std::string const& bytesHex) { return signHex(holder, bytesHex); };
}

Run
run(std::string const& command,
    std::vector<std::string> const& args,
    ToolOptions const& options,
    std::vector<Answer> const& answers)
{
    std::ostringstream out;
    std::ostringstream err;
    std::size_t asked = 0;
    // The bytes are the first line the command printed.
    LineSource source([&] {
        if (asked >= answers.size())
            return std::string();
        auto const printed = out.str();
        return answers[asked++](printed.substr(0, printed.find('\n')));
    });
    std::istream in(&source);
    int const rc = runCommand(command, args, options, in, out, err);
    return {.rc = rc, .out = out.str(), .err = err.str()};
}

std::string
errorOf(std::function<void()> const& f)
{
    try
    {
        f();
    }
    catch (std::runtime_error const& e)
    {
        return e.what();
    }
    return {};
}

ToolOptions
optionsFor(std::filesystem::path const& keyFile)
{
    ToolOptions options;
    options.keyFile = keyFile;
    return options;
}

void
writeFile(std::filesystem::path const& file, std::string const& text)
{
    std::error_code ec;
    writeFileContents(ec, file, text);
    if (ec)
        throw std::runtime_error("Cannot write " + file.string() + ": " + ec.message());
}

std::string
readFile(std::filesystem::path const& file)
{
    std::error_code ec;
    auto const text = getFileContents(ec, file);
    EXPECT_FALSE(ec) << file;
    return text;
}

namespace {

std::string
serialized(STObject const& st)
{
    Serializer s;
    st.add(s);
    return std::string(static_cast<char const*>(s.data()), s.size());
}

}  // namespace

std::string
signHex(SigningKeys const& holder, std::string const& hex)
{
    auto const bytes = required(strUnHex(hex));
    return holder.sign(std::string(bytes.begin(), bytes.end()));
}

Signer
signerOf(SigningKeys const& holder)
{
    return [&holder](Slice bytes) {
        return required(strUnHex(holder.sign(std::string(bytes.begin(), bytes.end()))));
    };
}

std::string
signList(UnsignedList const& list, PublicKey const& signingKey, SecretKey const& signingSecret)
{
    return strHex(sign(signingKey, signingSecret, makeSlice(list.bytes)));
}

std::string
makeManifest(
    PublicKey const& masterKey,
    SecretKey const& masterSecret,
    PublicKey const& signingKey,
    SecretKey const& signingSecret,
    std::uint32_t sequence)
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = masterKey;
    st[sfSigningPubKey] = signingKey;
    xrpl::sign(st, HashPrefix::Manifest, required(publicKeyType(signingKey)), signingSecret);
    xrpl::sign(
        st,
        HashPrefix::Manifest,
        required(publicKeyType(masterKey)),
        masterSecret,
        sfMasterSignature);
    return serialized(st);
}

std::string
makeRevocation(PublicKey const& masterKey, SecretKey const& masterSecret)
{
    STObject st(sfGeneric);
    st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
    st[sfPublicKey] = masterKey;
    xrpl::sign(
        st,
        HashPrefix::Manifest,
        required(publicKeyType(masterKey)),
        masterSecret,
        sfMasterSignature);
    return serialized(st);
}

Publisher::Publisher()
    : token(keys.createToken(KeyType::Ed25519))
    , manifest(required(deserializeManifest(base64Decode(token.manifest))))
    , signingKey(required(manifest.signingKey))
{
}

std::vector<ValidatorToken>
makeValidators(std::size_t count)
{
    std::vector<ValidatorToken> validators;
    for (std::size_t i = 0; i < count; ++i)
    {
        SigningKeys keys(KeyType::Ed25519);
        validators.push_back(keys.createToken(KeyType::Secp256k1));
    }
    return validators;
}

std::string
unsignedListText(
    std::vector<ValidatorToken> const& validators,
    std::uint32_t sequence,
    std::uint32_t expiration,
    std::optional<std::uint32_t> effective)
{
    std::string text = std::format("{{\n  \"sequence\": {}", sequence);
    if (effective)
        text += std::format(",\n  \"effective\": {}", *effective);
    text += std::format(",\n  \"expiration\": {},\n  \"validators\": [", expiration);
    char const* separator = "\n";
    for (auto const& v : validators)
    {
        auto const m = required(deserializeManifest(base64Decode(v.manifest)));
        text += std::format(
            R"({}    {{"validation_public_key": "{}", "manifest": "{}"}})",
            separator,
            strHex(m.masterKey),
            v.manifest);
        separator = ",\n";
    }
    text += "\n  ]\n}\n";
    return text;
}

}  // namespace xrpl::tools::test
