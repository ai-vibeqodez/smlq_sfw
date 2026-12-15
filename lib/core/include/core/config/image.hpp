/** @file image.hpp ImageConfig — the ComfyUI server the image generator calls, and the two directories it reads a
    workflow template from and writes a finished picture to */

#ifndef CORE_CONFIG_IMAGE_HPP
#define CORE_CONFIG_IMAGE_HPP

#include "core/config/address.hpp"

#include <cstdint>
#include <string>

namespace aw::smlq_sfw::core {

/* What the image generator reads (docs/LLM.md § Drawing: the image generator): where ComfyUI listens inside Compose,
   the directory its versioned workflow templates live in, and the one a finished picture is written to before the
   channel uploads it. There is no off switch: a picture is asked for by a tool, and until one asks nothing is
   submitted. */
struct ImageConfig {
    /* parse() rejects the built-in default if it is ever edited into something invalid, which config_test.cpp
       pins: the throw is a programming error, not an operator one. */
    Endpoint endpoint = Endpoint::parse("http://comfyui:8188").value();
    /* Non-empty. The shared workflow volume (`comfyui-shared`), mounted read-only into the bot: a template is read on
       each request, so a new version is used without a restart. */
    std::string workflow_dir = "/var/lib/smlq/comfyui/workflows";
    /* Non-empty. Made owner-only on first use, because what is written there is the husband's alone to see. */
    std::string output_dir = "/var/lib/smlq/user";
    /* One submit's grace, in seconds. The default is the client's own thirty; a dev GPU swap raises it so a cold
       ComfyUI container can start. */
    std::int64_t submit_timeout_sec = 30;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_IMAGE_HPP
