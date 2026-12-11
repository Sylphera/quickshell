#include "hyprctl_request.hpp"
#include <array>
#include <memory>
#include <utility>

#include <qbytearray.h>
#include <qbytearrayview.h>
#include <qfuture.h>
#include <qlist.h>
#include <qpromise.h>
#include <qstring.h>
#include <qstringliteral.h>
#include <qthreadpool.h>
#include <qt_windows.h>
#include <sddl.h>

namespace qs::io::hyprctl {

namespace {

constexpr qsizetype MOST_BYTES = 8192;
constexpr DWORD CONNECT_MS = 2000;

// The name riceport-wm gives its request pipe (runtime/pipes.cpp).
const QString& pipeName() {
	static const auto name = [] {
		auto sid = QStringLiteral("unknown");
		HANDLE token = nullptr;
		if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
			DWORD size = 0;
			GetTokenInformation(token, TokenUser, nullptr, 0, &size);
			auto buffer = QByteArray(static_cast<qsizetype>(size), '\0');
			LPWSTR text = nullptr;
			if (size != 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)
			    && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text))
			{
				sid = QString::fromWCharArray(text);
				LocalFree(text);
			}
			CloseHandle(token);
		}
		DWORD session = 0;
		ProcessIdToSessionId(GetCurrentProcessId(), &session);
		return QStringLiteral(R"(\\.\pipe\riceport-wm.%1.%2.socket)").arg(sid).arg(session);
	}();
	return name;
}

HANDLE connect() {
	const auto* name = reinterpret_cast<const wchar_t*>(pipeName().utf16());
	const auto deadline = GetTickCount64() + CONNECT_MS;
	for (;;) {
		auto* pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if (pipe != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) return pipe;
		const auto now = GetTickCount64();
		if (now >= deadline) return INVALID_HANDLE_VALUE;
		WaitNamedPipeW(name, static_cast<DWORD>(deadline - now));
	}
}

Reply exchange(const QByteArray& request) {
	auto* pipe = connect();
	if (pipe == INVALID_HANDLE_VALUE) return {};
	Reply reply {.asked = true};
	for (qsizetype sent = 0; sent < request.size();) {
		DWORD written = 0;
		if (!WriteFile(pipe, request.constData() + sent, static_cast<DWORD>(request.size() - sent), &written, nullptr)) {
			CloseHandle(pipe);
			reply.exitCode = 1;
			reply.error = "hyprctl: could not write request\n";
			return reply;
		}
		sent += written;
	}
	std::array<char, 4096> buffer {};
	DWORD bytes = 0;
	while (ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, nullptr) && bytes > 0)
		reply.output.append(buffer.data(), static_cast<qsizetype>(bytes));
	CloseHandle(pipe);
	reply.exitCode = exitCodeFor(reply.output);
	if (!reply.output.isEmpty() && !reply.output.endsWith('\n')) reply.output.append('\n');
	return reply;
}

} // namespace

std::optional<QByteArray> requestFor(const QList<QString>& args) {
	auto json = false;
	auto batch = false;
	auto options = true;
	QString command;
	for (const auto& arg: args) {
		if (options && arg == QStringLiteral("--")) {
			options = false;
		} else if (options && arg == QStringLiteral("-j")) {
			json = true;
		} else if (options && arg == QStringLiteral("--batch")) {
			batch = true;
		} else if (options && (arg == QStringLiteral("-h") || arg == QStringLiteral("--help"))) {
			return std::nullopt;
		} else {
			if (!command.isEmpty()) command += u' ';
			command += arg;
		}
	}
	if (command.isEmpty()) return std::nullopt;
	if (batch) command.prepend(QStringLiteral("[[BATCH]]"));
	if (json) command.prepend(QStringLiteral("j/"));
	auto request = command.toUtf8();
	if (request.size() > MOST_BYTES) return std::nullopt;
	return request;
}

int exitCodeFor(const QByteArray& reply) {
	static constexpr std::array<QByteArrayView, 6> ERRORS {
	    "shell not connected", "shell did not answer", "shell not ready",
	    "unknown request",     "no such option",       R"({"error": "no such option"})",
	};
	static constexpr std::array<QByteArrayView, 4> STARTS {"invalid ", "missing ", "unknown hyprsunset", "could not "};
	for (const auto& error: ERRORS)
		if (reply == error) return 1;
	for (const auto& start: STARTS)
		if (reply.startsWith(start)) return 1;
	return 0;
}

QFuture<Reply> ask(const QByteArray& request) {
	// Its own threads: the global pool may be full of work, and these only wait for the answer.
	static auto* pool = [] {
		auto* threads = new QThreadPool(); // NOLINT
		threads->setMaxThreadCount(6);
		return threads;
	}();
	auto promise = std::make_shared<QPromise<Reply>>();
	// Started here, not in its thread: until then the future passes for one with nothing to wait for.
	promise->start();
	auto future = promise->future();
	pool->start([promise, request] {
		promise->addResult(exchange(request));
		promise->finish();
	});
	return future;
}

} // namespace qs::io::hyprctl
