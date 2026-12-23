// What a page can hold as text. A decoder in the page would replace each refused form with U+FFFD,
// so the bytes would not come back.
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "utilities/utf8.h"

namespace sphanorama {
namespace {

using namespace std::string_view_literals;

TEST(Utf8, TakesTheFirstAndLastCharacterOfEveryLength) {
  for (const std::string_view text :
       {""sv, "\0"sv, "\x7F"sv, "\xC2\x80"sv, "\xDF\xBF"sv, "\xE0\xA0\x80"sv, "\xEF\xBF\xBF"sv,
        "\xF0\x90\x80\x80"sv, "\xF4\x8F\xBF\xBF"sv,
        // Either side of the surrogates.
        "\xED\x9F\xBF"sv, "\xEE\x80\x80"sv,
        // Lengths one after another, and a leading byte order mark, which is a character here.
        "sph\xC3\xA8re \xE5\x85\xA8 \xF0\x9F\x98\x80!"sv,
        "\xEF\xBB\xBF"
        "attic"sv}) {
    EXPECT_TRUE(IsUtf8(text)) << testing::PrintToString(std::string(text));
  }
}

TEST(Utf8, RefusesWhatADecoderWouldReplace) {
  for (const std::string_view bytes :
       {// No first byte: a continuation, and the leads no character has.
        "\x80"sv, "\xA2\x80"sv, "\xF9\x80\x80\x80"sv, "\xFF"sv,
        // Cut short, at the end and by a character that follows.
        "\xC3"sv, "\xE5\x85"sv, "ab\xF0"sv, "\xF0\x9F\x98"sv,
        "\xC3"
        "a"sv,
        "\xE5\x85\xC3\xA8"sv,
        // Longer than the character needs.
        "\xC0\x80"sv, "\xC1\xBF"sv, "\xE0\x9F\xBF"sv, "\xF0\x8F\xBF\xBF"sv,
        // Surrogates, and past the last character.
        "\xED\xA0\x80"sv, "\xED\xBF\xBF"sv, "\xF4\x90\x80\x80"sv, "\xF7\x80\x80\x80"sv}) {
    EXPECT_FALSE(IsUtf8(bytes)) << testing::PrintToString(std::string(bytes));
  }
}

}  // namespace
}  // namespace sphanorama
