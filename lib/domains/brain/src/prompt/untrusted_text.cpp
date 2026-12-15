/** @file untrusted_text.cpp The sanitizing of an untrusted block, the frame it is rendered in and the production
    nonce its tags carry */

#include "untrusted_text.hpp"

#include "prompt/token_budget.hpp"

#include <fmt/format.h>

#include <array>
#include <cstddef>
#include <random>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::brain::detail {

namespace {

/* The control tokens of the deployed Qwen4 reply template: text a forged one can pass for a turn boundary, a tool
   call or a reasoning block, so it is removed rather than shown escaped. */
constexpr std::array<std::string_view, 19> kControlTokens{
    "<|im_start|>",  "<|im_end|>",      "<tools>",          "</tools>",       "<tool_call>",
    "</tool_call>",  "<function>",      "</function>",      "<parameter>",    "</parameter>",
    "<think>",       "</think>",        "<|vision_start|>", "<|vision_end|>", "<|image_pad|>",
    "<|video_pad|>", "<|audio_start|>", "<|audio_pad|>",    "<|audio_end|>"};

/* The length of the control token `text` opens with at `index`, or zero. A loop and not a `ranges::find_if`, whose
   result is a raw pointer under libc++ and a class iterator under MSVC — no single `auto` spelling fits both. */
std::size_t control_token_at(std::string_view text, std::size_t index) {
    for (const auto token : kControlTokens) {
        if (text.substr(index).starts_with(token)) return token.size();
    }
    return 0;
}

} // namespace

std::string sanitize(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size();) {
        const auto byte = static_cast<unsigned char>(text.at(index));
        /* C0 controls other than newline and tab are dropped: a transcript or a page never carries a frame's line
           structure in them. */
        if (byte < 0x20U && byte != '\n' && byte != '\t') {
            ++index;
            continue;
        }
        if (byte == '<') {
            const std::size_t token = control_token_at(text, index);
            if (token > 0) {
                index += token;
                continue;
            }
        }
        switch (byte) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        default:
            out += static_cast<char>(byte);
            break;
        }
        ++index;
    }
    return out;
}

std::string fence(std::string_view text, std::string_view nonce, std::optional<std::size_t> cap) {
    std::string shown = sanitize(text);
    if (cap.has_value()) shown = truncate_tail(shown, *cap);
    return fmt::format("{}\n<untrusted_data_{}>\n{}\n</untrusted_data_{}>", kUntrustedRule, nonce, shown, nonce);
}

nonce_fn make_random_nonce_fn() {
    return [] {
        std::random_device device;
        return fmt::format("{:08x}{:08x}{:08x}{:08x}", device(), device(), device(), device());
    };
}

} // namespace aw::smlq_sfw::brain::detail
