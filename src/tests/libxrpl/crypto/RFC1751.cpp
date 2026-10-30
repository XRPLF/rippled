#include <xrpl/crypto/RFC1751.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

using namespace xrpl;

namespace {

// Number of words in the RFC-1751 dictionary.
constexpr std::uint16_t kDictionarySize = 2048;

// Returns a 128-bit key that is all zeros except its first 11 bits, which
// hold wordIndex, so the key's mnemonic starts with that dictionary word.
std::string
makeKeyStartingWithWord(std::uint16_t wordIndex)
{
    std::string key(16, '\0');
    // Byte 0 holds the top 8 of the 11 bits.
    key[0] = static_cast<char>(wordIndex >> 3);
    // The top 3 bits of byte 1 hold the low 3 of the 11 bits.
    key[1] = static_cast<char>((wordIndex & 0b111) << 5);
    return key;
}

}  // namespace

TEST(RFC1751, every_dictionary_word_decodes)
{
    for (std::uint16_t wordIndex = 0; wordIndex < kDictionarySize; ++wordIndex)
    {
        // Encode a key whose mnemonic starts with this word.
        auto const key = makeKeyStartingWithWord(wordIndex);
        std::string mnemonic;
        RFC1751::getEnglishFromKey(mnemonic, key);

        // Decoding the mnemonic must give back the same key.
        std::string decodedKey;
        EXPECT_EQ(RFC1751::getKeyFromEnglish(decodedKey, mnemonic), 1) << mnemonic;
        EXPECT_EQ(decodedKey, key) << mnemonic;
    }
}
