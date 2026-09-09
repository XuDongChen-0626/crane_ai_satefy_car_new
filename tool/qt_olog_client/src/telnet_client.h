#ifndef TELNET_CLIENT_H
#define TELNET_CLIENT_H

#include <QObject>
#include <QTcpSocket>

class QTimer;

/* Minimal Zephyr shell (telnet) client.
 *
 * - connects to the device shell over TCP
 * - strips Telnet IAC negotiation bytes
 * - sendCommand() waits until the next "mcu>" prompt (or a timeout) and then
 *   emits the captured output, which makes it easy to run olog commands.
 */
class TelnetClient : public QObject
{
    Q_OBJECT
public:
    explicit TelnetClient(QObject *parent = nullptr);

    bool isConnected() const;
    QString deviceKey() const; /* host:port for messages */

public slots:
    void openConnection(const QString &host, quint16 port);
    void closeConnection();
    void sendCommand(const QString &command, int timeoutMs = 6000);

signals:
    void connectionChanged(bool connected);
    void errorMessage(const QString &text);
    void commandOutput(const QString &text, bool timedOut);

private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onTimeout();

private:
    void appendDecoded(const QByteArray &raw);
    int promptCount() const;

    QTcpSocket *socket_;
    QTimer *timer_;
    QString decoded_;
    int cmdStart_ = 0;
    int targetPrompts_ = -1;
    bool awaiting_ = false;
    int escapeState_ = 0; /* 0 none / 1 ESC / 2 CSI / 3 OSC / 4 charset */
    QString deviceKey_;
};

#endif /* TELNET_CLIENT_H */
