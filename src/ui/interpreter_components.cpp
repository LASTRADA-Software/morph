// SPDX-License-Identifier: Apache-2.0

// Transfers, component properties and the value helpers lowering shares.

#include <morph/ui/service_client.hpp>

#include "interpreter_detail.hpp"
#include "shown_failure.hpp"

namespace morph::ui::detail {

namespace {

/// @brief A transfer's share of its screen's pending count.
///
/// A transfer is pending from the host accepting it to its settle: its completion carries on the command list that
/// started it, which the close protocol and save-and-close wait for. The count is taken once the host accepts, so a
/// refused transfer never counts, and a host that settles before it returns leaves nothing taken. It is given back
/// once, also when the transfer settles after its scope is gone, but not after the screen itself is gone, since the
/// count went with it.
class TransferHold {
public:
    /// @brief A hold that counts nothing yet.
    /// @param core  The screen whose count it moves.
    /// @param alive Expires with the screen.
    TransferHold(ScreenCore& core, std::weak_ptr<bool> alive) : _core{&core}, _alive{std::move(alive)} {}

    /// @brief Counts the transfer, unless it has already settled.
    void take() {
        if (_state == State::NotTaken) {
            _state = State::Taken;
            _core->addPending(1);
        }
    }

    /// @brief Gives the count back, if one was taken and the screen is still there; the transfer counts no more.
    void release() {
        if (_state == State::Taken && !_alive.expired()) {
            _core->addPending(-1);
        }
        _state = State::Released;
    }

private:
    enum class State : std::uint8_t { NotTaken, Taken, Released };

    ScreenCore* _core;
    std::weak_ptr<bool> _alive;
    State _state = State::NotTaken;
};

}  // namespace

[[nodiscard]] std::string base64Encode(std::string_view bytes) {
    static constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t index = 0; index < bytes.size(); index += 3) {
        std::size_t const left = std::min<std::size_t>(3, bytes.size() - index);
        std::uint32_t group = 0;
        for (std::size_t offset = 0; offset < 3; ++offset) {
            group <<= 8U;
            if (offset < left) {
                group |= static_cast<unsigned char>(bytes.at(index + offset));
            }
        }
        for (std::size_t digit = 0; digit < 4; ++digit) {
            out.push_back(digit <= left ? kAlphabet.at((group >> (18U - (6U * digit))) & 0x3FU) : '=');
        }
    }
    return out;
}

[[nodiscard]] std::optional<std::string> base64Decode(std::string_view text) {
    while (!text.empty() && text.back() == '=') {
        text.remove_suffix(1);
    }
    if (text.size() % 4 == 1) {
        return std::nullopt;
    }
    auto const digitOf = [](char chr) -> int {
        if (chr >= 'A' && chr <= 'Z') {
            return chr - 'A';
        }
        if (chr >= 'a' && chr <= 'z') {
            return chr - 'a' + 26;
        }
        if (chr >= '0' && chr <= '9') {
            return chr - '0' + 52;
        }
        if (chr == '+') {
            return 62;
        }
        return chr == '/' ? 63 : -1;
    };
    std::string out;
    out.reserve((text.size() * 3) / 4);
    std::uint32_t group = 0;
    int bits = 0;
    for (char const chr : text) {
        int const digit = digitOf(chr);
        if (digit < 0) {
            return std::nullopt;
        }
        group = (group << 6U) | static_cast<std::uint32_t>(digit);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((group >> static_cast<std::uint32_t>(bits)) & 0xFFU));
        }
    }
    return out;
}

[[nodiscard]] std::size_t base64Size(std::string_view text) {
    while (!text.empty() && text.back() == '=') {
        text.remove_suffix(1);
    }
    return (text.size() * 3) / 4;
}

[[nodiscard]] std::string sizeText(std::size_t bytes) {
    constexpr std::size_t kKiB = 1024;
    if (bytes < kKiB) {
        return std::to_string(bytes) + " bytes";
    }
    bool const mebi = bytes >= kKiB * kKiB;
    std::size_t const unit = mebi ? kKiB * kKiB : kKiB;
    // One decimal place, rounded half up, and none when it is zero.
    std::size_t const tenths = ((bytes * 10) + (unit / 2)) / unit;
    std::string text = std::to_string(tenths / 10);
    if (tenths % 10 != 0) {
        text += "." + std::to_string(tenths % 10);
    }
    return text + (mebi ? " MiB" : " KiB");
}

[[nodiscard]] std::expected<std::string, std::string> inlineBytes(Value const& value) {
    if (std::string const* const text = value.asString()) {
        if (std::optional<std::string> bytes = base64Decode(*text)) {
            return *std::move(bytes);
        }
        return std::unexpected(std::string{"the text is not base64"});
    }
    if (ValueList const* const list = value.asList()) {
        std::string bytes;
        bytes.reserve(list->size());
        for (Value const& item : *list) {
            std::int64_t const* const byte = item.asInt();
            if (byte == nullptr || *byte < 0 || *byte > 255) {
                return std::unexpected(std::string{"a byte list holds integers 0 to 255"});
            }
            bytes.push_back(static_cast<char>(static_cast<unsigned char>(*byte)));
        }
        return bytes;
    }
    return std::unexpected(std::string{"inline bytes are base64 text or a list of bytes"});
}

void ScreenCore::runTransfer(Command const& command, CommandCtx const& ctx, Done done) {
    Value const file = evalIn(*ctx.scope, ctx.bindings.get(), command.value);
    if (command.kind == CommandKind::Download) {
        runDownload(command, ctx, file, std::move(done));
    } else {
        runUpload(command, ctx, file, std::move(done));
    }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a download and an upload, each settled.
void ScreenCore::runDownload(Command const& command, CommandCtx const& ctx, Value const& file, Done done) {
    Value const name = evalIn(*ctx.scope, ctx.bindings.get(), command.extra);
    auto const hold = std::make_shared<TransferHold>(*this, _alive);
    bool const preview = command.option == "preview";
    std::uint64_t serial = 0;
    StateSlot* overtaken = nullptr;
    if (NameRef const* const found = preview ? ctx.scope->find(command.target) : nullptr;
        found != nullptr && found->category == NameCategory::State) {
        serial = ++found->state->previews;
        overtaken = found->state;
    }
    // A preview that is never asked for overtakes no other.
    auto const notSent = [&] {
        if (overtaken != nullptr && overtaken->previews == serial) {
            --overtaken->previews;
        }
        done(false);
    };
    auto const settled = [this, weak = std::weak_ptr<RtScope>{ctx.scope}, target = command.target, path = command.path,
                          preview, serial, done, hold](std::expected<Value, std::string> const& reply) {
        auto const held = weak.lock();
        if (!held) {
            hold->release();
            return;
        }
        runtime().batch([&] {
            bool const succeeded = reply.has_value();
            NameRef const* const found = succeeded && preview ? held->find(target) : nullptr;
            // A preview overtaken by a later one into the same state is not written: the later one is shown.
            if (found != nullptr && found->category == NameCategory::State && found->state->previews == serial) {
                StateSlot& slot = *found->state;
                initState(*slot.scope, slot);
                if (std::optional<Value> next = admittedWrite(slot.decl->type, slot.value->peek(), {}, *reply)) {
                    session.noteWrite();
                    slot.value->set(*std::move(next));
                } else {
                    report(path, "a preview writes a reference that is not a " + slot.decl->type.name());
                }
            }
            done(succeeded);
            hold->release();
        });
    };
    if (command.bytes) {
        std::optional<InlineFile> const inlined = inlineDownload(command, ctx, file, name);
        if (!inlined) {
            notSent();
            return;
        }
        if (host == nullptr || !host->saveFile(*inlined, command.option, settled)) {
            unsupported(command, "`download`");
            notSent();
            return;
        }
        hold->take();
        return;
    }
    if (host == nullptr || !host->download(file, command.option, name, settled)) {
        unsupported(command, "`download`");
        notSent();
        return;
    }
    hold->take();
}

// Inline bytes are checked before the host is asked: content over the cap, or that does not decode, never reaches it.
std::optional<InlineFile> ScreenCore::inlineDownload(
    Command const& command, CommandCtx const& ctx,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the command's `file` and `name`, in its order.
    Value const& file, Value const& name) {
    std::size_t const cap = session.options().maxInlineFileBytes;
    std::size_t size = 0;
    if (std::string const* const text = file.asString()) {
        size = base64Size(*text);
    } else if (ValueList const* const list = file.asList()) {
        size = list->size();
    }
    std::expected<std::string, std::string> bytes = size > cap ? std::unexpected(std::string{}) : inlineBytes(file);
    if (size > cap || (bytes && bytes->size() > cap)) {
        report(command.path, "download: " + sizeText(bytes ? bytes->size() : size) + " is over the " + sizeText(cap) +
                                 " inline cap; serve it through the file store");
        return std::nullopt;
    }
    if (!bytes) {
        report(command.path, "download: " + bytes.error());
        return std::nullopt;
    }
    return InlineFile{
        .name = textOf(name, ctx.scope->formatting()),
        .mediaType = command.mediaType
                         ? textOf(evalIn(*ctx.scope, ctx.bindings.get(), command.mediaType), ctx.scope->formatting())
                         : std::string{},
        .bytes = *std::move(bytes),
    };
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one branch per outcome an upload can have.
void ScreenCore::runUpload(Command const& command, CommandCtx const& ctx, Value const& file, Done done) {
    RtScope const& scope = *ctx.scope;
    std::weak_ptr<RtScope> const weak = ctx.scope;
    auto const hold = std::make_shared<TransferHold>(*this, _alive);
    NameRef const* const transferName = command.transfer.empty() ? nullptr : scope.find(command.transfer);
    TransferState* const transfer =
        transferName != nullptr && transferName->category == NameCategory::Transfer ? transferName->transfer : nullptr;
    auto const progress = [weak, transfer](Value fraction) {
        if (weak.lock() && transfer != nullptr) {
            transfer->progress.set(std::move(fraction));
        }
    };
    // The body and the instance are the command's moment, as a `run`'s are: the screen may show another record by the
    // time the file has been sent.
    NameRef const* const target = scope.find(command.target);
    MutationRuntime const* const attaching =
        target != nullptr && target->category == NameCategory::Mutation ? target->mutation : nullptr;
    Value const base = attaching == nullptr ? Value{} : attaching->declaredBody(*ctx.bindings);
    std::optional<RunTarget> const instance = attaching == nullptr ? std::nullopt : std::optional{attaching->target()};
    // Settles with the members the mutation's body gets beside its own (the reference or the inline
    // file), or the failure. One-shot: a host that throws after it answered, or answers twice,
    // settles the transfer once.
    auto const settled = [this, weak, kept = detached(ctx), transfer, command = &command, done, base, instance, hold,
                          over = std::make_shared<bool>(false)](std::expected<ValueRecord, std::string> reply) {
        if (std::exchange(*over, true)) {
            return;
        }
        auto const held = weak.lock();
        if (!held) {
            hold->release();
            return;
        }
        if (!reply && reply.error() == kUndelivered) {
            reply = std::unexpected(shownInternalFailure(reply.error(), session.formatting()));
        }
        runtime().batch([&] {
            if (transfer != nullptr) {
                transfer->pending.set(false);
                transfer->error.set(reply ? Value{} : Value{reply.error()});
            }
            if (!reply) {
                done(false);
                hold->release();
                return;
            }
            NameRef const* const found = held->find(command->target);
            // The mutation's body cannot name the reference (a body is checked where the mutation is declared),
            // so the reference is added to it under `as`, `file` by default.
            MutationRuntime& mutation = *found->mutation;
            // An exclusive mutation still running would refuse the run, leaving the file uploaded with nothing
            // referring to it: that is reported, not dropped.
            if (mutation.decl().concurrency == Concurrency::Exclusive && mutation.pending()) {
                std::string const why = "upload: `" + command->target +
                                        "` is still running, so the uploaded file "
                                        "is not attached";
                report(command->path, why);
                if (transfer != nullptr) {
                    transfer->error.set(Value{why});
                }
                done(false);
                hold->release();
                return;
            }
            ValueRecord fields = base.asRecord() == nullptr ? ValueRecord{} : *base.asRecord();
            for (auto& [member, value] : *reply) {
                fields.insert_or_assign(member, std::move(value));
            }
            // The run takes its own count before this one is given back, so pending never reads zero in between.
            mutation.run(
                Value{std::move(fields)}, std::make_shared<Bindings const>(*kept.bindings),
                [done](bool succeeded, Value const&) { done(succeeded); }, instance);
            hold->release();
        });
    };
    if (host == nullptr) {
        unsupported(command, "`upload`");
        done(false);
        return;
    }
    // One transfer state follows one upload: a second one into it would share its `pending` and its outcome.
    if (transfer != nullptr && transfer->pending.peek()) {
        report(command.path, "upload: `" + command.transfer + "` is still uploading");
        done(false);
        return;
    }
    if (transfer != nullptr) {
        transfer->pending.set(true);
        transfer->progress.set(Value{std::int64_t{0}});
        transfer->error.set(Value{});
    }
    UploadRequest request{.file = file, .modelType = {}, .action = {}};
    if (attaching != nullptr) {
        request.modelType = attaching->typeId();
        request.action = attaching->decl().action;
    }
    std::string const member = command.binding.empty() ? std::string{"file"} : command.binding;
    bool started = false;
    // The host's own text may name what the user has no use for, or no right to.
    auto const threw = [&] {
        ::morph::log::logWarn("[ui] the host failed on an upload: {}", failureText(std::current_exception()));
        hold->take();
        settled(std::unexpected(std::string{"the file could not be sent"}));
    };
    if (command.bytes) {
        std::size_t const cap = session.options().maxInlineFileBytes;
        auto const taken = [this, weak, settled, progress, cap, member,
                            command = &command](std::expected<InlineFile, std::string> read) {
            // The screen, and the document the command is in, may be gone by the time the host answers.
            auto const held = weak.lock();
            if (!held) {
                settled(std::unexpected(std::string{"the screen is closed"}));
                return;
            }
            if (!read) {
                settled(std::unexpected(read.error()));
                return;
            }
            if (read->bytes.size() > cap) {
                // The host should have refused it; the cap holds whether or not it did.
                std::string why = "upload: " + sizeText(read->bytes.size()) + " is over the " + sizeText(cap) +
                                  " inline cap; send it through the file store";
                report(command->path, why);
                settled(std::unexpected(std::move(why)));
                return;
            }
            progress(Value{std::int64_t{1}});
            ValueRecord added;
            added.insert_or_assign(member, Value{base64Encode(read->bytes)});
            if (!command->nameAs.empty()) {
                added.insert_or_assign(command->nameAs, Value{read->name});
            }
            if (!command->typeAs.empty()) {
                added.insert_or_assign(command->typeAs, Value{read->mediaType});
            }
            settled(std::move(added));
        };
        try {
            started = host->readFile(file, cap, taken);
        } catch (...) {
            threw();
            return;
        }
    } else {
        auto const sent = [settled, member](std::expected<Value, std::string> reference) {
            if (!reference) {
                settled(std::unexpected(reference.error()));
                return;
            }
            ValueRecord added;
            added.insert_or_assign(member, *std::move(reference));
            settled(std::move(added));
        };
        try {
            started = host->uploadFor(request, progress, sent);
        } catch (...) {
            threw();
            return;
        }
    }
    if (!started) {
        if (transfer != nullptr) {
            transfer->pending.set(false);
            transfer->progress.set(Value{});
        }
        unsupported(command, "`upload`");
        done(false);
        return;
    }
    hold->take();
}

// --- Lowering --------------------------------------------------------------------------------------------------

[[nodiscard]] bool boolOf(Value const& value, FormatContext const& format) {
    static_cast<void>(format);
    bool const* const flag = value.asBool();
    return flag != nullptr && *flag;
}

[[nodiscard]] std::string stringOf(Value const& value, FormatContext const& format) { return textOf(value, format); }

namespace {

/// @brief A value in JSON form with every exact number a plain one.
/// @param value The value.
/// @return The JSON value.
// NOLINTNEXTLINE(misc-no-recursion): a list or a record is written element by element, as deep as the value nests.
[[nodiscard]] Json plainJson(Value const& value) {
    Json out;
    if (Decimal const* const decimal = value.asDecimal()) {
        out.data = realOf(decimal->value);
    } else if (Quantity const* const quantity = value.asQuantity()) {
        Json::object_t object;
        object.insert({"value", Json(realOf(quantity->value))});
        object.insert({"unit", Json(quantity->unit)});
        out.data = std::move(object);
    } else if (ValueList const* const items = value.asList()) {
        Json::array_t array;
        array.reserve(items->size());
        for (Value const& item : *items) {
            array.push_back(plainJson(item));
        }
        out.data = std::move(array);
    } else if (ValueRecord const* const fields = value.asRecord()) {
        Json::object_t object;
        for (auto const& [name, field] : *fields) {
            object.insert({name, plainJson(field)});
        }
        out.data = std::move(object);
    } else {
        out = valueToJson(value);
    }
    return out;
}

}  // namespace

[[nodiscard]] std::string dataJson(Value const& value) {
    return ::morph::json::write(plainJson(value)).value_or(std::string{"null"});
}

[[nodiscard]] std::string componentText(Value const& value, std::string_view type, FormatContext const& format) {
    if (type == "json") {
        return canonicalJson(value);
    }
    if (type == "data") {
        return dataJson(value);
    }
    if (type == "int" || type == "exact") {
        if (std::int64_t const* const whole = value.asInt()) {
            return std::to_string(*whole);
        }
        // A value that cannot be rounded at its own places is written as its exact JSON, never clamped.
        if (Decimal const* const number = value.asDecimal()) {
            return detail::decimalText(number->value, static_cast<std::uint32_t>(number->value.decimalPlaces.value))
                .value_or(canonicalJson(value));
        }
        if (Quantity const* const quantity = value.asQuantity()) {
            auto const text =
                detail::decimalText(quantity->value, static_cast<std::uint32_t>(quantity->value.decimalPlaces.value));
            return text ? *text + " " + quantity->unit : canonicalJson(value);
        }
    }
    return textOf(value, format);
}

[[nodiscard]] double realOf(math::Rational const& value) noexcept {
    return static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
}

[[nodiscard]] double componentNumber(Value const& value) {
    if (std::int64_t const* const whole = value.asInt()) {
        return static_cast<double>(*whole);
    }
    if (Decimal const* const number = value.asDecimal()) {
        return realOf(number->value);
    }
    if (Quantity const* const quantity = value.asQuantity()) {
        return realOf(quantity->value);
    }
    return 0.0;
}

[[nodiscard]] Value componentPayload(std::string const& payload, Type const* type) {
    std::string_view const text{payload};
    if (text.starts_with("i:")) {
        std::int64_t whole = 0;
        std::string_view const digits = text.substr(2);
        char const* const last = std::to_address(digits.end());
        auto const [end, error] = std::from_chars(std::to_address(digits.begin()), last, whole);
        if (error == std::errc{} && end == last) {
            return Value{whole};
        }
    }
    if (text.starts_with("s:")) {
        return Value{std::string{text.substr(2)}};
    }
    if (auto json = parseJson(text); json && type != nullptr) {
        if (auto value = valueFromJson(*json, *type)) {
            return std::move(*value);
        }
    }
    return Value{payload};
}

[[nodiscard]] std::int64_t intOf(Value const& value, std::int64_t fallback) {
    if (std::int64_t const* const number = value.asInt()) {
        return *number;
    }
    if (Decimal const* const number = value.asDecimal()) {
        // Integer division truncates toward zero, and reads the exact value rather than one rounded to its places.
        return number->value.numerator / number->value.denominator;
    }
    return fallback;
}

[[nodiscard]] std::optional<TextRole> roleNamed(std::string_view name) {
    if (name == "normal") {
        return TextRole::Normal;
    }
    if (name == "muted") {
        return TextRole::Muted;
    }
    if (name == "heading" || name == "title") {
        return TextRole::Heading;
    }
    if (name == "section") {
        return TextRole::Section;
    }
    if (name == "error") {
        return TextRole::Error;
    }
    if (name == "success") {
        return TextRole::Success;
    }
    if (name == "mono") {
        return TextRole::Mono;
    }
    if (name == "display") {
        return TextRole::Display;
    }
    if (name == "small") {
        return TextRole::Small;
    }
    if (name == "overline") {
        return TextRole::Overline;
    }
    if (name == "caption") {
        return TextRole::Caption;
    }
    if (name == "label") {
        return TextRole::Label;
    }
    if (name == "headline") {
        return TextRole::Headline;
    }
    return std::nullopt;
}

[[nodiscard]] TextRole roleOf(Value const& value, FormatContext const& format) {
    return roleNamed(textOf(value, format)).value_or(TextRole::Normal);
}

[[nodiscard]] Tone toneOf(Value const& value, FormatContext const& format) {
    std::string const text = textOf(value, format);
    if (text == "info") {
        return Tone::Info;
    }
    if (text == "ok" || text == "success") {
        return Tone::Ok;
    }
    if (text == "warn" || text == "warning") {
        return Tone::Warn;
    }
    if (text == "err" || text == "error") {
        return Tone::Err;
    }
    return Tone::Neutral;
}

[[nodiscard]] std::optional<Tone> toneNamed(Value const& value) {
    if (value.isNull()) {
        return Tone::Neutral;
    }
    static constexpr std::array<std::pair<std::string_view, Tone>, 5> kTones = {
        {
            {"neutral", Tone::Neutral},
            {"info", Tone::Info},
            {"ok", Tone::Ok},
            {"warn", Tone::Warn},
            {"err", Tone::Err},
        },
    };
    if (std::string const* const text = value.asString()) {
        // A loop, not std::ranges::find: an array's iterator is a pointer on some standard libraries and not on
        // others, so `auto` there reads differently to each.
        for (auto const& [name, tone] : kTones) {
            if (name == *text) {
                return tone;
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::vector<TextSpan> spansOf(Value const& value, FormatContext const& format, bool& dropped,
                                            bool* badTone) {
    std::vector<TextSpan> spans;
    if (value.isNull()) {
        return spans;
    }
    ValueList const* const runs = value.asList();
    if (runs == nullptr) {
        dropped = true;
        return spans;
    }
    auto const flag = [](Value const* field) {
        bool const* const set = field != nullptr ? field->asBool() : nullptr;
        return set != nullptr && *set;
    };
    for (Value const& run : *runs) {
        if (run.asRecord() == nullptr) {
            if (run.isNull() || run.asList() != nullptr) {
                dropped = true;
            } else {
                spans.push_back(TextSpan{.text = textOf(run, format)});
            }
            continue;
        }
        Value const* const text = run.field("text");
        if (text == nullptr) {
            dropped = true;
            continue;
        }
        Tone tone = Tone::Neutral;
        if (Value const* const named = run.field("tone")) {
            if (std::optional<Tone> const known = toneNamed(*named)) {
                tone = *known;
            } else if (badTone != nullptr) {
                *badTone = true;
            }
        }
        spans.push_back(TextSpan{
            .text = textOf(*text, format),
            .strong = flag(run.field("strong")),
            .mono = flag(run.field("mono")),
            .tone = tone,
            .action = flag(run.field("action")),
        });
    }
    return spans;
}

[[nodiscard]] bool declaresNames(ScopeDecl const& scope) noexcept {
    return !(scope.models.empty() && scope.state.empty() && scope.lets.empty() && scope.queries.empty() &&
             scope.mutations.empty() && scope.watches.empty() && scope.checks.empty());
}

[[nodiscard]] std::optional<std::vector<int>> splitterSizesOf(Value const& value) {
    ValueList const* const items = value.asList();
    if (items == nullptr) {
        return std::nullopt;
    }
    std::vector<int> sizes;
    sizes.reserve(items->size());
    for (Value const& item : *items) {
        if (item.asInt() == nullptr && item.asDecimal() == nullptr) {
            return std::nullopt;
        }
        sizes.push_back(static_cast<int>(intOf(item, 0)));
    }
    return sizes;
}

[[nodiscard]] Sizing sizingOf(Value const& value) {
    // A computed amount above what a size holds is the largest there is.
    auto const amount = [](Value const& given, std::int64_t fallback) {
        return static_cast<int>(
            std::clamp<std::int64_t>(intOf(given, fallback), 0, std::numeric_limits<std::int32_t>::max()));
    };
    if (Value const* const fixed = value.field("fixed")) {
        return Sizing::fixed(amount(*fixed, 0));
    }
    if (Value const* const percent = value.field("percent")) {
        return Sizing::percent(static_cast<int>(intOf(*percent, 1)));
    }
    if (Value const* const stretch = value.field("stretch")) {
        return Sizing::stretch(amount(*stretch, 1));
    }
    return Sizing::content();
}

[[nodiscard]] bool isSizing(Value const& value) {
    if (std::string const* const text = value.asString()) {
        return *text == "content";
    }
    ValueRecord const* const record = value.asRecord();
    if (record == nullptr || record->size() != 1 || record->begin()->second.asInt() == nullptr) {
        return false;
    }
    if (record->contains("percent")) {
        std::int64_t const share = *record->begin()->second.asInt();
        return share >= 1 && share <= 100;
    }
    return record->contains("fixed") || record->contains("stretch");
}

[[nodiscard]] Align alignOf(std::string_view name) {
    if (name == "start") {
        return Align::Start;
    }
    if (name == "center") {
        return Align::Center;
    }
    if (name == "end") {
        return Align::End;
    }
    return Align::Stretch;
}

[[nodiscard]] std::optional<Align> cellPlaceNamed(std::string_view name) {
    if (name == "start") {
        return Align::Start;
    }
    if (name == "center") {
        return Align::Center;
    }
    if (name == "end") {
        return Align::End;
    }
    return std::nullopt;
}

[[nodiscard]] Justify justifyOf(std::string_view name) {
    if (name == "center") {
        return Justify::Center;
    }
    if (name == "end") {
        return Justify::End;
    }
    if (name == "between") {
        return Justify::Between;
    }
    return Justify::Start;
}

[[nodiscard]] Axis axisOf(Value const& value, bool* unknown) {
    std::string const* const text = value.asString();
    if (text != nullptr && *text == "horizontal") {
        return Axis::Horizontal;
    }
    if ((text == nullptr || *text != "vertical") && unknown != nullptr) {
        *unknown = true;
    }
    return Axis::Vertical;
}

[[nodiscard]] StepState stepStateOf(std::string_view name, bool* unknown) {
    if (name == "active") {
        return StepState::Active;
    }
    if (name == "done") {
        return StepState::Done;
    }
    if (name == "failed") {
        return StepState::Failed;
    }
    if (!name.empty() && name != "pending" && unknown != nullptr) {
        *unknown = true;
    }
    return StepState::Pending;
}

[[nodiscard]] std::vector<SelectOption> selectOptions(Value const& options, FormatContext const& format) {
    std::vector<SelectOption> out;
    if (ValueList const* const items = options.asList()) {
        for (Value const& option : *items) {
            Value const key = optionKey(option);
            Value const* const label = option.field("label");
            auto const text = [&](std::string_view name) {
                Value const* const member = option.field(name);
                return member == nullptr || member->isNull() ? std::string{} : textOf(*member, format);
            };
            out.push_back(SelectOption{.key = keyOf(key),
                                       .label = textOf(label != nullptr ? *label : key, format),
                                       .group = text("group"),
                                       .detail = text("detail")});
        }
    }
    return out;
}

[[nodiscard]] Value optionValue(Value const& options, Key const& key) {
    if (ValueList const* const items = options.asList()) {
        for (Value const& option : *items) {
            if (Value value = optionKey(option); keyOf(value) == key) {
                return value;
            }
        }
    }
    return valueOfKey(key);
}

[[nodiscard]] std::vector<Key> chosenKeys(Value const& selected) {
    std::vector<Key> keys;
    if (ValueList const* const items = selected.asList()) {
        for (Value const& item : *items) {
            if (Key key = keyOf(item); !std::ranges::contains(keys, key)) {
                keys.push_back(std::move(key));
            }
        }
    } else if (!selected.isNull()) {
        keys.push_back(keyOf(selected));
    }
    return keys;
}

[[nodiscard]] Value chosenValues(Value const& options, std::vector<Key> const& keys, Value const& selected) {
    ValueList values;
    values.reserve(keys.size());
    for (Key const& key : keys) {
        ValueList const* const before = selected.asList();
        auto const held = before == nullptr
                              ? ValueList::const_iterator{}
                              : std::ranges::find_if(*before, [&](Value const& value) { return keyOf(value) == key; });
        values.push_back(before != nullptr && held != before->end() ? *held : optionValue(options, key));
    }
    return Value{std::move(values)};
}

[[nodiscard]] LayoutHints layoutHintsOf(Node const& node) {
    if (!node) {
        return {};
    }
    return std::visit(
        [](auto const& spec) -> LayoutHints {
            if constexpr (requires { spec.common.layout; }) {
                return spec.common.layout;
            } else {
                return {};
            }
        },
        node->kind);
}

[[nodiscard]] Node withWidth(Node const& node, Sizing width) {
    if (!node) {
        return node;
    }
    auto copy = std::make_shared<NodeData>(*node);
    std::visit(
        [&width](auto& spec) {
            if constexpr (requires { spec.common.layout; }) {
                spec.common.layout.width = width;
            }
        },
        copy->kind);
    return copy;
}

[[nodiscard]] Sizing holderSizing(std::span<Sizing const> sizings) {
    int weight = 0;
    for (Sizing const& sizing : sizings) {
        if (sizing.kind == Sizing::Kind::Stretch) {
            weight = std::max(weight, sizing.amount);
        }
    }
    return weight > 0 ? Sizing::stretch(weight) : Sizing::content();
}

namespace {

/// @brief The column that holds a node list. It stretches along an axis when one of its children does, so the
///        content means what its nodes would mean written inline in the holder's parent.
/// @param children The content.
/// @param gap      The spacing step between children.
/// @return The column; bounds and `alignSelf` stay unset, because they belong to a child.
[[nodiscard]] Column listColumn(std::vector<Node> children, int gap = 0) {
    std::vector<Sizing> widths;
    std::vector<Sizing> heights;
    for (Node const& child : children) {
        LayoutHints const hints = layoutHintsOf(child);
        widths.push_back(hints.width);
        heights.push_back(hints.height);
    }
    // A lone child's share of its row is the holder's, and the child fills the holder, so the share is taken once.
    if (children.size() == 1 && widths.front().kind == Sizing::Kind::Percent) {
        Sizing const share = widths.front();
        children.front() = withWidth(children.front(), Sizing::stretch(1));
        Column column{.children = std::move(children), .gap = gap};
        column.common.layout.width = share;
        column.common.layout.height = holderSizing(heights);
        return column;
    }
    Column column{.children = std::move(children), .gap = gap};
    column.common.layout.width = holderSizing(widths);
    column.common.layout.height = holderSizing(heights);
    return column;
}

}  // namespace

[[nodiscard]] Node lazy(std::function<Node()> build, LayoutHints const& hints) {
    Common common;
    common.layout = hints;
    return ui::forEach<int>([] { return std::vector<int>{0}; }, [](int const&) { return Key{std::int64_t{0}}; },
                            [build = std::move(build)](reactive::Signal<int> const&) { return build(); },
                            Axis::Vertical, 0, common);
}

[[nodiscard]] Node holding(std::vector<Node> children, std::shared_ptr<RtScope> scope, std::vector<KeyBinding> keys,
                           int gap) {
    Column column = listColumn(std::move(children), gap);
    column.common.visible = Prop<bool>{[held = std::move(scope)] { return held != nullptr; }};
    column.common.keys = std::move(keys);
    return ui::column(std::move(column));
}

[[nodiscard]] Node keeping(Node node, std::shared_ptr<RtScope> scope) {
    if (node == nullptr) {
        return holding({}, std::move(scope));
    }
    auto copy = std::make_shared<NodeData>(*node);
    bool const kept = std::visit(
        [&scope](auto& spec) {
            if constexpr (requires { spec.common.visible; }) {
                spec.common.visible = Prop<bool>{
                    [held = scope, shown = spec.common.visible] { return held != nullptr && shown.evaluate(); }};
                return true;
            } else {
                return false;
            }
        },
        copy->kind);
    return kept ? Node{std::move(copy)} : holding({std::move(node)}, std::move(scope));
}

// NOLINTBEGIN(misc-no-recursion): an expression nests its arguments and fields, and a document nests its nodes; the
// walks follow them.
[[nodiscard]] bool readsAny(ExprPtr const& expr, std::set<std::string, std::less<>> const& names) {
    if (!expr) {
        return false;
    }
    if (!expr->name.empty() && names.contains(expr->name)) {
        return true;
    }
    return std::ranges::any_of(expr->args, [&](ExprPtr const& arg) { return readsAny(arg, names); }) ||
           std::ranges::any_of(expr->fields, [&](auto const& field) { return readsAny(field.second, names); });
}

void collectIds(DocNode const& node, std::set<std::string, std::less<>>& out) {
    if (!node.id.empty()) {
        out.insert(node.id);
    }
    for (auto const* group : {&node.children, &node.parts}) {
        for (auto const& [key, list] : *group) {
            for (DocNodePtr const& child : list) {
                collectIds(*child, out);
            }
        }
    }
}
// NOLINTEND(misc-no-recursion)

// NOLINTNEXTLINE(misc-no-recursion): lowering a node lowers its children, which come back through here.
Node ScreenCore::lowerAll(std::span<DocNodePtr const> nodes, LowerCtx const& ctx, int gap) {
    LowerCtx listCtx = ctx;
    listCtx.listGap = gap;
    if (nodes.size() == 1) {
        return lower(*nodes.front(), listCtx);
    }
    std::vector<Node> children;
    children.reserve(nodes.size());
    for (DocNodePtr const& child : nodes) {
        children.push_back(lower(*child, listCtx));
    }
    // Several nodes share a holder, and a share of a row is not a share of a holder: each is reported and takes its
    // content size.
    for (auto&& [child, written] : std::views::zip(children, nodes)) {
        if (layoutHintsOf(child).width.kind == Sizing::Kind::Percent) {
            report(written->path,
                   "a percent among several nodes is a share of their holder; " + std::string{kPercentPlaces});
            child = withWidth(child, Sizing::content());
        }
    }
    Column holder = listColumn(std::move(children), gap);
    // The column is the mount's, not the document's: a child that bleeds reaches past the padding of the container
    // the document names, so the column passes that padding on instead of hiding it.
    holder.holder = true;
    return ui::column(std::move(holder));
}

namespace {

/// @brief How many image fetches a screen runs at once; the rest wait in the order they were first asked for.
constexpr std::size_t kMaxImageFetches = 4;

/// @brief A picture that could not be had.
/// @param reason Why.
/// @return The source.
[[nodiscard]] ImageSource failedSource(std::string reason) {
    ImageSource source;
    source.state = ImageSource::State::Failed;
    source.reason = std::move(reason);
    return source;
}

/// @brief A picture that has arrived.
/// @param bytes     The encoded picture.
/// @param mediaType Its media type; empty when not known.
/// @return The source.
[[nodiscard]] ImageSource readySource(std::string bytes, std::string mediaType) {
    ImageSource source;
    source.state = ImageSource::State::Ready;
    source.bytes = imageBytes(std::move(bytes));
    source.mediaType = std::move(mediaType);
    return source;
}

}  // namespace

ImageClaim::~ImageClaim() { follow({}); }

void ImageClaim::follow(std::string const& reference) {
    if (reference == _held) {
        return;
    }
    // A claim outliving its screen has nothing to give back to.
    bool const live = !_alive.expired();
    std::string const previous = std::exchange(_held, reference);
    if (!live) {
        return;
    }
    if (!reference.empty()) {
        _core->claimImage(reference);
    }
    if (!previous.empty()) {
        _core->releaseImage(previous);
    }
}

void ScreenCore::claimImage(std::string const& reference) {
    auto const found = _images.find(reference);
    if (found != _images.end()) {
        ++found->second.claims;
    }
}

void ScreenCore::releaseImage(std::string const& reference) {
    auto const found = _images.find(reference);
    if (found == _images.end() || found->second.claims == 0) {
        return;
    }
    --found->second.claims;
    if (found->second.claims != 0) {
        return;
    }
    // Dropped on the owner's next turn: the image that gave the reference up may be mid-teardown, with its binding
    // still reading the state, and a later claim in the same turn keeps it.
    try {
        runtime().owner().post([this, alive = std::weak_ptr<bool>{_alive}, reference] {
            if (!alive.lock()) {
                return;
            }
            auto const entry = _images.find(reference);
            if (entry != _images.end() && entry->second.claims == 0) {
                _images.erase(entry);
            }
        });
    } catch (...) {
        // Kept until the screen goes: a failed post costs memory, never a wrong picture.
        morph::log::logError("morph::ui: an image's file could not be released; it is kept until the screen closes");
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the media type of inline bytes, then the path of the `file` key
ImageSource ScreenCore::imageSourceOf(Value const& file, bool bytes, std::string const& mediaType,
                                      std::string const& path, ImageClaim& claim) {
    auto const failed = [this, &path, &claim](std::string const& reason) {
        claim.follow({});
        report(path, "image: " + reason);
        return failedSource(reason);
    };
    if (file.isNull()) {
        claim.follow({});
        return {};
    }
    if (bytes) {
        claim.follow({});
        std::size_t const cap = session.options().maxInlineFileBytes;
        std::size_t size = 0;
        if (std::string const* const text = file.asString()) {
            size = base64Size(*text);
        } else if (ValueList const* const list = file.asList()) {
            size = list->size();
        }
        if (size > cap) {
            return failed(sizeText(size) + " is over the " + sizeText(cap) +
                          " inline cap; serve it through the file store");
        }
        std::expected<std::string, std::string> decoded = inlineBytes(file);
        if (!decoded) {
            return failed(decoded.error());
        }
        return readySource(*std::move(decoded), mediaType);
    }
    std::string const* const ref = file.asString();
    if (ref == nullptr) {
        return failed("`file` is the text of a file reference; `from: \"bytes\"` takes inline bytes");
    }
    auto found = _images.find(*ref);
    if (found == _images.end()) {
        ImageFetch fetch;
        fetch.source = std::make_unique<reactive::Signal<ImageSource>>(runtime(), ImageSource{});
        fetch.path = path;
        found = _images.emplace(*ref, std::move(fetch)).first;
        _imageQueue.push_back(*ref);
        // A fetch the lost connection failed is made again once it is back.
        if (_imagesReconnect == nullptr) {
            _imagesReconnect = session.onReconnected([this] { runtime().batch([&] { fetchImagesAgain(); }); });
        }
        // Started from the owner's next turn, not from the slot that asked: a host may answer at once, and the answer
        // writes the state the slot is reading.
        try {
            runtime().owner().post([this, alive = std::weak_ptr<bool>{_alive}] {
                if (alive.lock()) {
                    pumpImages();
                }
            });
        } catch (std::exception const& error) {
            morph::log::logError(std::string{"morph::ui: an image fetch could not be scheduled: "} + error.what());
            ImageSource const lost = failedSource("the fetch could not be scheduled");
            report(path, "image: " + lost.reason);
            runtime().untracked([&] { found->second.source->set(lost); });
        }
    }
    claim.follow(*ref);
    return found->second.source->get();
}

void ScreenCore::fetchImagesAgain() {
    for (auto& [ref, fetch] : _images) {
        if (fetch.claims == 0 || fetch.source->peek().state != ImageSource::State::Failed ||
            std::ranges::contains(_imageQueue, ref)) {
            continue;
        }
        fetch.source->set(ImageSource{});
        _imageQueue.push_back(ref);
    }
    pumpImages();
}

void ScreenCore::pumpImages() {
    while (_imagesFetching < kMaxImageFetches && !_imageQueue.empty()) {
        std::string const ref = std::move(_imageQueue.front());
        _imageQueue.pop_front();
        auto const found = _images.find(ref);
        if (found == _images.end()) {
            continue;
        }
        ++_imagesFetching;
        // One-shot: a host that answers twice, or answers and then reports it could not, settles the fetch once.
        auto const settled = std::make_shared<bool>(false);
        auto const settle = [this, ref](std::expected<InlineFile, std::string> reply) {
            auto const entry = _images.find(ref);
            if (entry == _images.end()) {
                return;
            }
            if (!reply) {
                report(entry->second.path, "image: " + reply.error());
            }
            ImageSource source = reply ? readySource(std::move(reply->bytes), std::move(reply->mediaType))
                                       : failedSource(std::move(reply.error()));
            runtime().batch([&] { entry->second.source->set(std::move(source)); });
        };
        auto const answered = [this, alive = std::weak_ptr<bool>{_alive}, settled,
                               settle](std::expected<InlineFile, std::string> reply) {
            if (*settled || !alive.lock()) {
                return;
            }
            *settled = true;
            --_imagesFetching;
            settle(std::move(reply));
            pumpImages();
        };
        std::string refused = "this client cannot fetch files";
        bool started = false;
        try {
            started = host != nullptr && host->fetchFile(Value{ref}, kMaxImageFileBytes, answered);
        } catch (...) {
            // The host's own text may name what the user has no use for, or no right to.
            refused = "the file could not be fetched";
        }
        if (!started && !*settled) {
            *settled = true;
            --_imagesFetching;
            settle(std::unexpected(std::move(refused)));
        }
    }
}

}  // namespace morph::ui::detail
