// SPDX-License-Identifier: Apache-2.0
// screen_tools.hpp opens morph::ui::chat::detail. Included first, that namespace exists while every other chat header
// is read, so an unqualified detail:: in one of them that means morph::ui::detail finds the chat one instead and fails
// to compile. Built into the runtime unit tests, so a header that depends on its include order breaks the build.
// clang-format off
#include <morph/ui/chat/screen_tools.hpp>
// clang-format on

#include <morph/ui/chat/client.hpp>
#include <morph/ui/chat/config.hpp>
#include <morph/ui/chat/conversations.hpp>
#include <morph/ui/chat/dictation.hpp>
#include <morph/ui/chat/extra_tool.hpp>
#include <morph/ui/chat/panel.hpp>
#include <morph/ui/chat/panel_id.hpp>
#include <morph/ui/chat/propose_screen.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/chat/provider.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/chat/transcriber.hpp>
