#pragma once
#include <Windows.h>

namespace dingosdk::exit_watch {
// The game sometimes never finishes closing: its window goes (or stops answering) and the
// process stays, holding the game's files and Steam's "running" state. Once the player has
// asked the game to close, this gives it a few seconds and then ends the process.
// Called from the game window's procedure with each message of that window.
void note_window_message(HWND window, UINT message, WPARAM wp) noexcept;
// Called, on the watch's own thread, each time the player asks the game to close, before the
// close is watched: for what has to be sent before the process goes. It may take a few seconds.
using CloseNotice = void (*)() noexcept;
void when_closing(CloseNotice notice) noexcept;

// Early process-wide exit interception (ExitProcess, TerminateProcess, RtlExitUserProcess,
// NtTerminateProcess, RaiseFailFastException) and Vectored Exception Handler to record full call stack
// diagnostics into ReSkate.log / ReSkate_Guest.log before the process exits.
void install_exit_diagnostics() noexcept;
}
