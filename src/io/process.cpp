#include "process.hpp"
#ifdef _WIN32
#include <qt_windows.h>
#include <qfuturewatcher.h>
#include "hyprctl_request.hpp"
#endif
#include <csignal> // NOLINT
#include <utility>

#include <qdir.h>
#include <qhash.h>
#include <qlist.h>
#include <qlogging.h>
#include <qobject.h>
#include <qprocess.h>
#include <qqmlinfo.h>
#include <qtmetamacros.h>
#include <qtypes.h>
#include <qvariant.h>

#include "../core/localpath.hpp"
#include "../core/generation.hpp"
#include "../core/qmlglobal.hpp"
#include "../core/reload.hpp"
#include "datastream.hpp"
#include "processcore.hpp"

Process::Process(QObject* parent): PostReloadHook(parent) {
	QObject::connect(
	    QuickshellSettings::instance(),
	    &QuickshellSettings::workingDirectoryChanged,
	    this,
	    &Process::onGlobalWorkingDirectoryChanged
	);
}

Process::~Process() {
	if (this->process != nullptr && this->process->processId() != 0) {
		// Deleting after the process finishes hides the process destroyed warning in logs
		QObject::connect(this->process, &QProcess::finished, [p = this->process] { delete p; });

		this->process->setParent(nullptr);
		this->process->kill();
	}
}

void Process::onPostReload() { this->startProcessIfReady(); }

bool Process::isRunning() const {
#ifdef _WIN32
	if (this->answering) return true;
#endif
	return this->process != nullptr;
}

void Process::setRunning(bool running) {
	this->targetRunning = running;
	if (running) this->startProcessIfReady();
	else if (this->process != nullptr) this->process->terminate();
}

QVariant Process::processId() const {
	if (this->process == nullptr) return QVariant::fromValue(nullptr);
	return QVariant::fromValue(this->process->processId());
}

QList<QString> Process::command() const { return this->mCommand; }

void Process::setCommand(QList<QString> command) {
	if (this->mCommand == command) return;
	this->mCommand = std::move(command);

	emit this->commandChanged();
	this->startProcessIfReady();
}

QString Process::workingDirectory() const {
	if (this->mWorkingDirectory.isEmpty()) return QDir::current().absolutePath();
	else return this->mWorkingDirectory;
}

void Process::setWorkingDirectory(const QString& workingDirectory) {
	auto absolute =
	    workingDirectory.isEmpty() ? workingDirectory : QDir(qs::localPath(workingDirectory)).absolutePath();
	if (absolute == this->mWorkingDirectory) return;
	this->mWorkingDirectory = absolute;
	emit this->workingDirectoryChanged();
}

void Process::onGlobalWorkingDirectoryChanged() {
	if (this->mWorkingDirectory.isEmpty()) {
		emit this->workingDirectoryChanged();
	}
}

QHash<QString, QVariant> Process::environment() const { return this->mEnvironment; }

void Process::setEnvironment(QHash<QString, QVariant> environment) {
	if (environment == this->mEnvironment) return;
	this->mEnvironment = std::move(environment);
	emit this->environmentChanged();
}

bool Process::environmentCleared() const { return this->mClearEnvironment; }

void Process::setEnvironmentCleared(bool cleared) {
	if (cleared == this->mClearEnvironment) return;
	this->mClearEnvironment = cleared;
	emit this->environmentClearChanged();
}

DataStreamParser* Process::stdoutParser() const { return this->mStdoutParser; }

void Process::setStdoutParser(DataStreamParser* parser) {
	if (parser == this->mStdoutParser) return;

	if (this->mStdoutParser != nullptr) {
		QObject::disconnect(this->mStdoutParser, nullptr, this, nullptr);

		if (this->process != nullptr) {
			this->process->closeReadChannel(QProcess::StandardOutput);
			this->process->readAllStandardOutput(); // discard
			this->stdoutBuffer.clear();
		}
	}

	this->mStdoutParser = parser;

	if (parser != nullptr) {
		QObject::connect(parser, &QObject::destroyed, this, &Process::onStdoutParserDestroyed);
	}

	emit this->stdoutParserChanged();

	if (parser != nullptr && !this->stdoutBuffer.isEmpty()) {
		parser->parseBytes(this->stdoutBuffer, this->stdoutBuffer);
	}
}

void Process::onStdoutParserDestroyed() {
	this->mStdoutParser = nullptr;
	emit this->stdoutParserChanged();
}

DataStreamParser* Process::stderrParser() const { return this->mStderrParser; }

void Process::setStderrParser(DataStreamParser* parser) {
	if (parser == this->mStderrParser) return;

	if (this->mStderrParser != nullptr) {
		QObject::disconnect(this->mStderrParser, nullptr, this, nullptr);

		if (this->process != nullptr) {
			this->process->closeReadChannel(QProcess::StandardError);
			this->process->readAllStandardError(); // discard
			this->stderrBuffer.clear();
		}
	}

	this->mStderrParser = parser;

	if (parser != nullptr) {
		QObject::connect(parser, &QObject::destroyed, this, &Process::onStderrParserDestroyed);
	}

	emit this->stderrParserChanged();

	if (parser != nullptr && !this->stderrBuffer.isEmpty()) {
		parser->parseBytes(this->stderrBuffer, this->stderrBuffer);
	}
}

void Process::onStderrParserDestroyed() {
	this->mStderrParser = nullptr;
	emit this->stderrParserChanged();
}

bool Process::stdinEnabled() const { return this->mStdinEnabled; }

void Process::setStdinEnabled(bool enabled) {
	if (enabled == this->mStdinEnabled) return;
	this->mStdinEnabled = enabled;

	if (!enabled && this->process != nullptr) {
		this->process->closeWriteChannel();
	}

	emit this->stdinEnabledChanged();
}

void Process::startProcessIfReady() {
	if (this->isRunning() || !this->isPostReload || !this->targetRunning
	    || this->mCommand.isEmpty())
		return;

	this->targetRunning = false;
#ifdef _WIN32
	if (this->answerHyprctl()) return;
#endif

	auto cmd = this->mCommand.first();
	if (cmd.startsWith("root://")) {
		cmd = cmd.sliced(7);
		auto& root = EngineGeneration::findObjectGeneration(this)->rootPath;
		cmd = root.filePath(cmd.startsWith('/') ? cmd.sliced(1) : cmd);
	} else {
		cmd = qs::localPath(cmd);
	}

	this->startProcess(cmd, this->mCommand.sliced(1));
}

#ifdef _WIN32
bool Process::answerHyprctl() {
	if (this->mCommand.first() != QStringLiteral("hyprctl") || this->mStdinEnabled) return false;
	const auto request = qs::io::hyprctl::requestFor(this->mCommand.sliced(1));
	if (!request.has_value()) return false;

	using Watcher = QFutureWatcher<qs::io::hyprctl::Reply>;
	auto* watcher = new Watcher(this);
	this->answering = true;
	this->stdoutBuffer.clear();
	this->stderrBuffer.clear();
	const auto command = this->mCommand;
	QObject::connect(watcher, &Watcher::finished, this, [this, watcher, command]() {
		const auto reply = watcher->result();
		watcher->deleteLater();
		if (!reply.asked) {
			// riceport-wm is not there: hyprctl itself waits for it and says so.
			this->answering = false;
			this->startProcess(command.first(), command.sliced(1));
			return;
		}
		emit this->runningChanged();
		emit this->started();
		if (this->mStdoutParser != nullptr && !reply.output.isEmpty()) {
			auto output = reply.output;
			this->mStdoutParser->parseBytes(output, this->stdoutBuffer);
		}
		if (this->mStderrParser != nullptr && !reply.error.isEmpty()) {
			auto error = reply.error;
			this->mStderrParser->parseBytes(error, this->stderrBuffer);
		}
		this->answering = false;
		if (this->mStdoutParser != nullptr) this->mStdoutParser->streamEnded(this->stdoutBuffer);
		if (this->mStderrParser != nullptr) this->mStderrParser->streamEnded(this->stderrBuffer);
		this->stdoutBuffer.clear();
		this->stderrBuffer.clear();
		emit this->exited(reply.exitCode, QProcess::NormalExit);
		emit this->runningChanged();
		this->startProcessIfReady(); // for `running = false; running = true`
	});
	watcher->setFuture(qs::io::hyprctl::ask(*request));
	return true;
}
#endif

void Process::startProcess(QString cmd, QList<QString> args) {
	this->process = new QProcess(this);

	// clang-format off
	QObject::connect(this->process, &QProcess::started, this, &Process::onStarted);
	QObject::connect(this->process, &QProcess::finished, this, &Process::onFinished);
	QObject::connect(this->process, &QProcess::errorOccurred, this, &Process::onErrorOccurred);
	QObject::connect(this->process, &QProcess::readyReadStandardOutput, this, &Process::onStdoutReadyRead);
	QObject::connect(this->process, &QProcess::readyReadStandardError, this, &Process::onStderrReadyRead);
	// clang-format on

	this->stdoutBuffer.clear();
	this->stderrBuffer.clear();

	if (this->mStdoutParser == nullptr) this->process->closeReadChannel(QProcess::StandardOutput);
	if (this->mStderrParser == nullptr) this->process->closeReadChannel(QProcess::StandardError);
	if (!this->mStdinEnabled) this->process->closeWriteChannel();

	this->setupEnvironment(this->process);
#ifdef _WIN32
	this->process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
		args->flags &= ~static_cast<DWORD>(CREATE_NEW_CONSOLE);
		args->flags |= CREATE_NO_WINDOW;
	});
	qs::prepareLinuxCommand(*this->process, cmd, args);
#endif
	this->process->start(cmd, args);
}

void Process::exec(QList<QString> command) {
	this->exec(qs::io::process::ProcessContext(std::move(command)));
}

void Process::exec(const qs::io::process::ProcessContext& context) {
	this->setRunning(false);
	if (context.commandSet) this->setCommand(context.command);
	if (context.environmentSet) this->setEnvironment(context.environment);
	if (context.clearEnvironmentSet) this->setEnvironmentCleared(context.clearEnvironment);
	if (context.workingDirectorySet) this->setWorkingDirectory(context.workingDirectory);

	if (this->mCommand.isEmpty()) {
		qmlWarning(this) << "Cannot start process as command is empty.";
		return;
	}

	this->setRunning(true);
}

void Process::startDetached() {
	if (this->mCommand.isEmpty()) {
		qmlWarning(this) << "Cannot start process as command is empty.";
		return;
	}

	auto cmd = this->mCommand.first();
	auto args = this->mCommand.sliced(1);

	QProcess process;

	this->setupEnvironment(&process);
#ifdef _WIN32
	qs::prepareLinuxCommand(process, cmd, args);
#endif
	process.setProgram(cmd);
	process.setArguments(args);

	process.setStandardInputFile(QProcess::nullDevice());
	process.setStandardOutputFile(QProcess::nullDevice());
	process.setStandardErrorFile(QProcess::nullDevice());

	qs::io::process::disownHandles(&process);
	process.startDetached();
}

void Process::setupEnvironment(QProcess* process) {
	if (!this->mWorkingDirectory.isEmpty()) {
		process->setWorkingDirectory(this->mWorkingDirectory);
	}

	qs::io::process::setupProcessEnvironment(process, this->mClearEnvironment, this->mEnvironment);
}

void Process::onStarted() {
	emit this->processIdChanged();
	emit this->runningChanged();
	emit this->started();
}

void Process::onFinished(qint32 exitCode, QProcess::ExitStatus exitStatus) {
	QObject::disconnect(this->process, nullptr, this, nullptr);
	this->process->deleteLater();
	this->process = nullptr;
	if (this->mStdoutParser) this->mStdoutParser->streamEnded(this->stdoutBuffer);
	if (this->mStderrParser) this->mStderrParser->streamEnded(this->stderrBuffer);
	this->stdoutBuffer.clear();
	this->stderrBuffer.clear();

	emit this->exited(exitCode, exitStatus);
	emit this->runningChanged();
	emit this->processIdChanged();

	this->startProcessIfReady(); // for `running = false; running = true`
}

void Process::onErrorOccurred(QProcess::ProcessError error) {
	if (error == QProcess::FailedToStart) { // other cases should be covered by other events
		qWarning() << "Process failed to start, likely because the binary could not be found. Command:"
		           << this->mCommand;
		QObject::disconnect(this->process, nullptr, this, nullptr);
		this->process->deleteLater();
		this->process = nullptr;
		emit this->runningChanged();
	}
}

void Process::onStdoutReadyRead() {
	if (this->mStdoutParser == nullptr) return;
	auto buf = this->process->readAllStandardOutput();
	this->mStdoutParser->parseBytes(buf, this->stdoutBuffer);
}

void Process::onStderrReadyRead() {
	if (this->mStderrParser == nullptr) return;
	auto buf = this->process->readAllStandardError();
	this->mStderrParser->parseBytes(buf, this->stderrBuffer);
}

void Process::signal(qint32 signal) {
	if (this->process == nullptr) return;

#ifdef _WIN32
	switch (signal) {
	case 1:
	case 2:
	case 15:
		this->process->terminate();
		break;
	case 9:
		this->process->kill();
		break;
	default:
		qmlWarning(this) << "Signal " << signal << " cannot be sent to a process on Windows.";
		break;
	}
#else
	kill(static_cast<qint32>(this->process->processId()), signal); // NOLINT
#endif
}

void Process::write(const QString& data) {
	if (this->process == nullptr) return;
	this->process->write(data.toUtf8());
}
