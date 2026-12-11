#pragma once

#include <optional>

#include <qbytearray.h>
#include <qfuture.h>
#include <qlist.h>
#include <qstring.h>

namespace qs::io::hyprctl {

struct Reply {
	// False when riceport-wm could not be reached: the program itself should then be run.
	bool asked = false;
	int exitCode = 0;
	QByteArray output;
	QByteArray error;
};

/// What hyprctl would send for these arguments, or nothing if it would answer by itself (help, bad usage).
[[nodiscard]] std::optional<QByteArray> requestFor(const QList<QString>& args);

/// The exit code hyprctl gives a reply.
[[nodiscard]] int exitCodeFor(const QByteArray& reply);

/// Asks riceport-wm what hyprctl would ask it, without running hyprctl. Dots run it several times for each change
/// of workspace or window: on Windows every one is a new process, which the antivirus goes through as well.
[[nodiscard]] QFuture<Reply> ask(const QByteArray& request);

} // namespace qs::io::hyprctl
