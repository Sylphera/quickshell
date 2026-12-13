import QtQml
import Quickshell
import Quickshell.Io
import Quickshell.Windows as QSWin

QtObject {
    id: root

    property bool active: false
    property string config: "login"
    property string configDirectory: "/etc/pam.d"
    property string user: ""
    property string message: ""
    property bool messageIsError: false
    property bool responseRequired: false
    readonly property bool responseVisible: false

    property bool _verifying: false
    property int _failures: 0
    readonly property int _maxFailures: 3
    readonly property bool _biometric: /fprint|howdy|visage|face|u2f|yubi/i.test(root.config)

    signal completed(int result)
    signal error(int error)
    signal pamMessage()

    property Timer _unavailable: Timer {
        interval: 50
        onTriggered: root._finish(PamResult.Error)
    }

    property Timer _prompt: Timer {
        interval: 0
        onTriggered: {
            if (!root.active) return;
            root.message = "Password: ";
            root.messageIsError = false;
            root.responseRequired = true;
            root.pamMessage();
        }
    }

    property Timer _verifyTimeout: Timer {
        interval: 15000
        onTriggered: {
            if (!root._verifying) return;
            root._resetState();
            root.error(PamError.TryAuthFailed);
            root.completed(PamResult.Error);
        }
    }

    property Connections _session: Connections {
        target: QSWin.Session
        function onUserVerified(verified, result) {
            if (!root._verifying) return;
            root._verifying = false;
            root._verifyTimeout.stop();
            if (verified) {
                root._failures = 0;
                root._finish(PamResult.Success);
                return;
            }
            root._failures += 1;
            if (root._failures >= root._maxFailures) root._windowsLock.running = true;
            root._finish(PamResult.Failed);
        }
    }

    property Process _windowsLock: Process {
        command: ["riceport-session", "lock-and-wait"]
        onExited: (exitCode, exitStatus) => {
            if (exitCode !== 0) return;
            root._failures = 0;
            root.abort();
            root.completed(PamResult.Success);
        }
    }

    function _resetState() {
        root._unavailable.stop();
        root._prompt.stop();
        root._verifyTimeout.stop();
        root._verifying = false;
        root.message = "";
        root.messageIsError = false;
        root.responseRequired = false;
        root.active = false;
    }

    function _finish(result) {
        root._resetState();
        root.completed(result);
    }

    function start() {
        if (root.active || root._windowsLock.running) return false;
        root.responseRequired = false;
        root.message = "";
        root.messageIsError = false;
        root._verifying = false;
        root.active = true;
        if (root._biometric) root._unavailable.start();
        else root._prompt.start();
        return true;
    }

    function abort() {
        root._resetState();
    }

    function respond(response) {
        if (!root.active || !root.responseRequired || root._verifying) {
            console.warn("PamContext response was ignored as this context does not require one.");
            return;
        }
        root._verifying = true;
        root._verifyTimeout.restart();
        QSWin.Session.verifyPassword(response);
    }
}
