// SPDX-License-Identifier: Apache-2.0
//
// A Qt server writes its screens with the builders, so the builders compile after Qt's headers: Qt defines `emit`,
// `signals`, `slots` and `foreach` as macros unless QT_NO_KEYWORDS is set, and a public name spelled like one of them
// stops compiling here. The include order below is the point of this file.

#include <QObject>
#include <catch2/catch_test_macros.hpp>
#include <latch>
#include <morph/core/executor.hpp>
#include <morph/forms/forms.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/chat/client.hpp>
#include <morph/ui/chat/dictation.hpp>
#include <morph/ui/chat/panel.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/chat/transcriber.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/table_rows.hpp>

namespace ui = morph::ui::author;

TEST_CASE("The builders and the UI service compile after Qt's keyword macros", "[qt][keywords]") {
    auto const written = ui::screen("keywords.home", [](ui::Scope&) { return ui::spacer(); }).write();
    REQUIRE(written.has_value());
    CHECK(written->text.contains(R"("id":"keywords.home")"));
}

// The worker pool's queue holds its tasks in blocks of cells, and none of its names is one of Qt's keywords.
TEST_CASE("The worker pool compiles after Qt's keyword macros and runs what it is given", "[qt][keywords]") {
    std::latch ran{1};
    {
        morph::exec::ThreadPoolExecutor pool{1};
        pool.post([&ran] { ran.count_down(); });
        ran.wait();
    }
    CHECK(ran.try_wait());
}
