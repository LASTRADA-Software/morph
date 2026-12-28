// SPDX-License-Identifier: Apache-2.0

#ifdef __EMSCRIPTEN__

#include <emscripten.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <map>
#include <memory>
#include <morph/qt_quick/browser_files.hpp>
#include <utility>

namespace {

/// One chooser that is open: the files read so far, and what to call with them.
struct Pick {
    std::vector<morph::qt_quick::PickedFile> files;
    std::function<void(std::vector<morph::qt_quick::PickedFile>)> done;
};

std::map<int, Pick>& picks() {
    static std::map<int, Pick> open;
    return open;
}

int nextRequest = 1;

}  // namespace

// Declared before they are defined, so the strict warning set finds a prototype for each; the page's script calls
// them by name.
extern "C" {
EMSCRIPTEN_KEEPALIVE void morph_browser_pick_file(int request, char const* name, char const* type, char const* bytes,
                                                  int size);
EMSCRIPTEN_KEEPALIVE void morph_browser_pick_failed(int request, char const* name, char const* type, int tooLarge);
EMSCRIPTEN_KEEPALIVE void morph_browser_pick_done(int request);
}

// Called by the page's script once for each file it read, and `morph_browser_pick_failed` for each it could not, then
// `morph_browser_pick_done`.
extern "C" EMSCRIPTEN_KEEPALIVE void morph_browser_pick_file(int request, char const* name, char const* type,
                                                             char const* bytes, int size) {
    auto const found = picks().find(request);
    if (found == picks().end()) {
        return;
    }
    found->second.files.push_back(morph::qt_quick::PickedFile{
        .name = name, .mediaType = type, .bytes = std::string{bytes, static_cast<std::size_t>(size)}, .failure = {}});
}

extern "C" EMSCRIPTEN_KEEPALIVE void morph_browser_pick_failed(int request, char const* name, char const* type,
                                                               int tooLarge) {
    using morph::qt_quick::PickFailure;
    auto const found = picks().find(request);
    if (found == picks().end()) {
        return;
    }
    found->second.files.push_back(
        morph::qt_quick::PickedFile{.name = name,
                                    .mediaType = type,
                                    .bytes = {},
                                    .failure = tooLarge != 0 ? PickFailure::TooLarge : PickFailure::Unreadable});
}

// The script calls this from a promise continuation, so the completion is queued to the Qt event loop and runs there,
// not inside the script's frame, where it could re-enter the page or the runtime's suspended stack.
extern "C" EMSCRIPTEN_KEEPALIVE void morph_browser_pick_done(int request) {
    auto const found = picks().find(request);
    if (found == picks().end()) {
        return;
    }
    auto pick = std::make_shared<Pick>(std::move(found->second));
    picks().erase(found);
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [pick] {
            if (pick->done) {
                pick->done(std::move(pick->files));
            }
        },
        Qt::QueuedConnection);
}

// The input is made, and clicked, inside the user's click: a browser opens a chooser only then. Each file is read in
// full, then handed over one at a time, so the heap holds one copy at a time. A file that cannot be read is handed
// over as such, and the request ends whatever becomes of its files. `cancel` ends a request with no files.
// NOLINTBEGIN(modernize-use-trailing-return-type)
// EM_JS and EM_JS_DEPS define the `__em_js__*` and `__em_lib_deps_*` marker variables the linker reads, and no header
// can declare them first.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-variable-declarations"
// The script calls into the runtime by these names, and `malloc` and `free` come with them: nothing else in the link
// needs them. Its strings are in double quotes: the body is lexed as C++ before it is script, and a single-quoted
// word would be a multi-character constant.
EM_JS_DEPS(morph_browser_files, "$stringToNewUTF8,$UTF8ToString,malloc,free");

EM_JS(void, morph_browser_pick, (int request, char const* accept, int multiple), {
    const input = document.createElement("input");
    input.type = "file";
    input.accept = UTF8ToString(accept);
    input.multiple = multiple !== 0;
    input.style.display = "none";
    const hand = (file, data, tooLarge) => {
        const name = stringToNewUTF8(file.name);
        const type = stringToNewUTF8(file.type);
        // An empty file still needs an address, which malloc(0) need not give.
        const copy = data === null ? 0 : _malloc(data.length > 0 ? data.length : 1);
        if (copy === 0) {
            _morph_browser_pick_failed(request, name, type, tooLarge);
        } else {
            HEAPU8.set(data, copy);
            _morph_browser_pick_file(request, name, type, copy, data.length);
            _free(copy);
        }
        _free(name);
        _free(type);
    };
    input.addEventListener("change", async () => {
        try {
            for (const file of input.files) {
                // Refused before it is read: no heap holds it beside the copy the program keeps.
                if (file.size > 0x7fffffff) {
                    hand(file, null, 1);
                    continue;
                }
                let data = null;
                try {
                    data = new Uint8Array(await file.arrayBuffer());
                } catch (error) {
                    console.warn("morph: cannot read " + file.name + ": " + error);
                    hand(file, null, 0);
                    continue;
                }
                hand(file, data, 1);
            }
        } finally {
            _morph_browser_pick_done(request);
            input.remove();
        }
    });
    input.addEventListener("cancel", () => {
        _morph_browser_pick_done(request);
        input.remove();
    });
    document.body.appendChild(input);
    input.click();
});

EM_JS(void, morph_browser_save, (char const* name, char const* type, char const* bytes, int size), {
    const mediaType = UTF8ToString(type);
    const blob = new Blob([HEAPU8.slice(bytes, bytes + size)], {type : mediaType || "application/octet-stream"});
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = UTF8ToString(name);
    link.style.display = "none";
    document.body.appendChild(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 0);
});
#pragma clang diagnostic pop
// NOLINTEND(modernize-use-trailing-return-type)

namespace morph::qt_quick {

void pickBrowserFiles(std::string const& accept, bool multiple, std::function<void(std::vector<PickedFile>)> done) {
    int const request = nextRequest++;
    picks().emplace(request, Pick{.files = {}, .done = std::move(done)});
    morph_browser_pick(request, accept.c_str(), multiple ? 1 : 0);
}

void saveBrowserFile(std::string const& name, std::string const& mediaType, std::string const& bytes) {
    morph_browser_save(name.c_str(), mediaType.c_str(), bytes.data(), static_cast<int>(bytes.size()));
}

}  // namespace morph::qt_quick

#endif
