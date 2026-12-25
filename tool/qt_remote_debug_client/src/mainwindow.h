#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QStringList>

class QCloseEvent;
class QEvent;
class QJsonObject;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QLabel;
class QTimer;
class MqttClient;

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onConnectButton();
    void onLogoutButton();
    void onDisconnectButton();
    void onSendCommand();
    void onStopCommand();
    void onMqttConnected();
    void onMqttDisconnected();
    void onMqttSubscribed(quint16 packetId);
    void onMqttMessage(const QString &topic, const QByteArray &payload);
    void onMqttError(const QString &message);
    void onDeviceNoChanged(const QString &text);
    void onClearTerminal();

private:
    void buildUi();
    void loadSettings();
    void saveSettings();
    void updateAccountName();
    void resetSessionUi();
    void setLoggedIn(bool loggedIn);
    void appendTerminal(const QString &text);
    void appendStatusLine(const QString &text);
    void appendCommandLine(const QString &command);
    void sendLogin();
    void sendLogout();
    QString makeReqId(const QString &role);
    QString deviceTag() const;
    QString commandTopic() const;
    QString replyTopic() const;
    void handleSessionResponse(const QJsonObject &obj);
    void handleDebugFrame(const QJsonObject &obj);

    MqttClient *mqtt_;
    QLineEdit *hostEdit_;
    QSpinBox *portSpin_;
    QLineEdit *brokerUserEdit_;
    QLineEdit *brokerPasswordEdit_;
    QLineEdit *deviceNoEdit_;
    QLineEdit *accountEdit_;
    QLineEdit *debugPasswordEdit_;
    QSpinBox *ttlSpin_;
    QPushButton *connectButton_;
    QPushButton *logoutButton_;
    QPushButton *disconnectButton_;
    QPlainTextEdit *terminal_;
    QLineEdit *commandEdit_;
    QPushButton *stopButton_;
    QPushButton *sendButton_;
    QLabel *statusLabel_;

    bool loggedIn_ = false;
    QString sessionId_;
    QString loginReqId_;
    quint32 nextChunk_ = 1;
    quint32 lastChunk_ = 0;
    QString logoutReqId_;
    quint64 reqCounter_ = 0;
    QStringList commandHistory_;
    int historyIndex_ = 0;
};

#endif // MAINWINDOW_H
