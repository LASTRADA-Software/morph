// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cstddef>
#include <morph/core/action_refusal.hpp>
#include <morph/session/session.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

/// @file
/// Two-step confirmations: an action that needs the user's answer before it can finish refuses with a question, and
/// the same call is sent again with the answer beside its payload. See `docs/spec/core/confirmations.md`.

namespace morph::model {

/// @brief The most questions one call may ask: the bound on the attempts of a call whose every attempt asks another.
inline constexpr std::size_t kMaxQuestions = 16;

/// @brief A question an action asks before it can finish.
struct Question {
    /// @brief Names the question within the action: the key its answer comes back under. The same question about
    ///        another fact is another id (`renumber.7`), or an earlier answer is taken for it.
    std::string id;
    /// @brief The catalogue code its text is worded by, as an `ActionRefusal`'s is. An answer's caption is worded by
    ///        the code followed by `.answer.` and the answer.
    std::string code;
    /// @brief The named arguments of the text.
    std::vector<RefusalArg> args;
    /// @brief The allowed answers, in the order to show them; one at least.
    std::vector<std::string> answers;
    /// @brief The answer to suggest; empty for none. Nothing takes it unasked.
    std::string suggested;
    /// @brief The question in a sentence for logs and tests, never shown to a person by a client that words the code.
    std::string message;
};

/// @brief The refusal an unanswered `Question` is: a client that does not know confirmations shows it as any other.
class ConfirmationRequired : public ActionRefusal {
public:
    /// @brief A question to answer.
    /// @param question The question.
    explicit ConfirmationRequired(Question question)
        : ActionRefusal{question.code, question.args, question.message}, _question{std::move(question)} {}

    /// @brief The question.
    /// @return It.
    [[nodiscard]] Question const& question() const noexcept { return _question; }

private:
    Question _question;
};

/// @brief The answer the caller gave to @p question, for an action to call where it needs one.
///
/// Throws the question when the call carries no answer to it, or one that is not among `Question::answers`, as when
/// the data changed what may be answered. The action's next attempt runs from its start with the answers so far, so
/// an action must change nothing it cannot take back before its last question is answered.
///
/// Reads `session::current()`, so it is called on the action's own strand turn: in a `Task` handler, too, after each
/// `co_await`.
/// @param question The question.
/// @return One of `question.answers`.
/// @throws ConfirmationRequired when the call holds no answer to it.
/// @throws ActionRefusal with code `morph.confirm.tooMany` when the call already carries `kMaxQuestions` answers.
/// @throws std::invalid_argument for a question with no id, no code or no answers, or a suggestion that is no answer.
inline std::string askUser(Question question) {
    if (question.id.empty() || question.code.empty() || question.answers.empty()) {
        throw std::invalid_argument{"askUser: a question needs an id, a code and at least one answer"};
    }
    if (!question.suggested.empty() && !std::ranges::contains(question.answers, question.suggested)) {
        throw std::invalid_argument{"askUser: `" + question.suggested + "` is no answer to `" + question.id + "`"};
    }
    auto const* const session = ::morph::session::current();
    if (session != nullptr && session->answers) {
        if (auto const given = session->answers->find(question.id); given != session->answers->end()) {
            if (std::ranges::contains(question.answers, given->second)) {
                return given->second;
            }
        } else if (session->answers->size() >= kMaxQuestions) {
            throw ActionRefusal{"morph.confirm.tooMany", {}, "the action asks more questions than one call may"};
        }
    }
    throw ConfirmationRequired{std::move(question)};
}

}  // namespace morph::model
