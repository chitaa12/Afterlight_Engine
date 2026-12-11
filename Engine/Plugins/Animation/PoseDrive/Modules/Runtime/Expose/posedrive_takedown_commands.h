// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_takedown_sessions.h"

#include <functional>
#include <memory>
#include <string>

namespace AE::PoseDrive {

// The commands the game gives PoseDrive's takedowns, as JSON in and JSON out (the plugin registers them under
// "ae.posedrive.takedown.<command>" on `ae.commands.v1`). This class reads the arguments strictly and answers
// `{"ok":true,...}` or `{"ok":false,"error":"..."}`; the sessions do the work. It knows nothing of the engine.
//
//   start      {"set":"id","row":"id"?,"attacker":<entity>,"victim":<entity>,"library":"path"?}
//              -> {"ok":true,"id":N,"row":"id"}
//   interrupt  {"id":N,"reason":"text"?}                -> {"ok":true}
//   state      {"id":N}                                 -> {"ok":true,"state":"...","finished":bool,"reason":"...",...}
//              {}                                       -> {"ok":true,"active":N}
//   recording  {"id":N}  -> {"ok":true,"recording":{...}}  what the takedown saw and did, to replay it (`ReplayTakedown`)
//   explain    {"id":N}  -> {"ok":true,"lines":["..."]}    the same, as lines to read
//
// A character is named by its entity id (a whole number or its decimal text); `library` is the animation library, as a
// path from the project's content root, whose clip names the set's roles use. It is optional: without it the library the
// set itself names (`TakedownSet::library`, chosen in the Takedown Editor) is used.

/// Called before a start with the set, the library path the caller gave (empty: the set's own) and the two characters;
/// it makes the clips of that library playable on them. Returns the problem, or empty.
using PrepareLibraryFn =
    std::function<std::string(const std::string& set, const std::string& library, const std::string& attacker, const std::string& victim)>;

class TakedownCommands final {
public:
    static constexpr std::size_t kMaximumArgumentBytes = 16U * 1024U;

    TakedownCommands(std::shared_ptr<TakedownSessions> sessions, PrepareLibraryFn prepare);

    /// The names of the commands, as the plugin registers them.
    [[nodiscard]] static const char* const* Names(std::size_t& count) noexcept;

    /// Runs `command` ("start", "interrupt" or "state") with its arguments; the answer is always one JSON object.
    [[nodiscard]] std::string Run(const std::string& command, const std::string& argumentsJson);
    /// Canonical Interaction commands use initiator, recipient and variant instead of legacy argument names.
    [[nodiscard]] std::string RunInteraction(const std::string& command, const std::string& argumentsJson);

private:
    [[nodiscard]] std::string RunWithNames(const std::string& command, const std::string& argumentsJson, bool interaction);

    std::shared_ptr<TakedownSessions> m_sessions;
    PrepareLibraryFn m_prepare;
};

} // namespace AE::PoseDrive
