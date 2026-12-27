// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/confirmation.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/host_call.hpp>
#include <morph/session/session.hpp>
#include <optional>
#include <string>
#include <utility>

/// @file
/// The caller's side of two-step confirmations: a call sent again with each answer until it asks no more. See
/// `docs/spec/core/confirmations.md`.

namespace morph::model {

/// @brief Takes the answer to a question. Called with an answer, the call is sent again with it; with nothing, the
///        call ends refused with the question. Only its first call counts, and one never called leaves the call
///        pending. Called on the owner of the call.
using Answer = std::function<void(std::optional<std::string> answer)>;

/// @brief Asks a person, or a rule of the program's, a question an action asked. Called on the executor the call's
///        completion is delivered on. One that throws fails the call with what it threw.
using Asker = std::function<void(Question const& question, Answer answer)>;

namespace detail {

/// @brief One call made as many times as it asks questions, settling one completion.
/// @tparam R The call's result.
template <typename R>
class ConfirmedCall : public std::enable_shared_from_this<ConfirmedCall<R>> {
public:
    using Completion = ::morph::async::Completion<R>;
    /// Makes one attempt with the answers so far; what it throws fails the call.
    using Send = std::function<Completion(::morph::session::Answers const&)>;
    /// Tells why the call may not go on once an answer came, or null when it may.
    using Ended = std::function<std::exception_ptr()>;

    /// @brief Makes the call.
    /// @param owner   The executor the completions are delivered on. Borrowed.
    /// @param send    Makes an attempt.
    /// @param ask     Asks.
    /// @param ended   Asked before each attempt after the first.
    /// @param answers The answers the first attempt carries.
    /// @return The call's completion.
    [[nodiscard]] static Completion start(::morph::exec::IExecutor* owner, Send send, Asker ask, Ended ended,
                                          ::morph::session::Answers answers = {}) {
        auto [completion, promise] = Completion::makeSettleable(owner);
        auto const call = std::shared_ptr<ConfirmedCall>{new ConfirmedCall{
            owner, std::move(send), std::move(ask), std::move(ended), std::move(answers), std::move(promise)}};
        call->attempt();
        return std::move(completion);
    }

private:
    ConfirmedCall(::morph::exec::IExecutor* owner, Send send, Asker ask, Ended ended,
                  ::morph::session::Answers answers, typename Completion::Promise promise)
        : _owner{owner},
          _send{std::move(send)},
          _ask{std::move(ask)},
          _ended{std::move(ended)},
          _answers{std::move(answers)},
          _promise{std::move(promise)} {}

    void attempt() {
        auto const self = this->shared_from_this();
        ::morph::async::callHost(*_owner, [&] {
            return _send(_answers);
        }).then([self](R const& reply) {
              self->_promise.resolve(reply);
          }).onError([self](std::exception_ptr const& error) { self->failed(error); });
    }

    void failed(std::exception_ptr const& error) {
        try {
            std::rethrow_exception(error);
        } catch (ConfirmationRequired const& asked) {
            Question const& question = asked.question();
            if (question.answers.empty() || ++_asked > kMaxQuestions) {
                _promise.reject(error);
                return;
            }
            Answer answer = [self = this->shared_from_this(), error, round = _asked,
                             name = question.id](std::optional<std::string> const& given) {
                self->answered(round, name, given, error);
            };
            try {
                _ask(question, std::move(answer));
            } catch (...) {
                ++_asked;  // An answer the asker kept is of no use any more.
                _promise.reject(std::current_exception());
            }
        } catch (...) {
            _promise.reject(error);
        }
    }

    void answered(std::size_t round, std::string const& name, std::optional<std::string> const& given,
                  std::exception_ptr const& question) {
        if (round != _asked || round == _answered) {
            return;
        }
        _answered = round;
        if (!given) {
            _promise.reject(question);
            return;
        }
        if (std::exception_ptr const why = _ended()) {
            _promise.reject(why);
            return;
        }
        _answers.insert_or_assign(name, *given);
        attempt();
    }

    ::morph::exec::IExecutor* _owner;
    Send _send;
    Asker _ask;
    Ended _ended;
    ::morph::session::Answers _answers;
    typename Completion::Promise _promise;
    std::size_t _asked = 0;     // questions so far
    std::size_t _answered = 0;  // the last question answered, counted as `_asked`
};

}  // namespace detail

}  // namespace morph::model
