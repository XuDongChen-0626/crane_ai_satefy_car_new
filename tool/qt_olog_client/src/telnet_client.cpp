#include "telnet_client.h"

#include <QTimer>

#include <QDebug>

TelnetClient::TelnetClient(QObject *parent)
    : QObject(parent)
{
    socket_ = new QTcpSocket(this);
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);

    connect(socket_, &QTcpSocket::connected,
            this, &TelnetClient::onConnected);
    connect(socket_, &QTcpSocket::disconnected,
            this, &TelnetClient::onDisconnected);
    connect(socket_, &QTcpSocket::readyRead,
            this, &TelnetClient::onReadyRead);
    connect(timer_, &QTimer::timeout, this, &TelnetClient::onTimeout);
}

bool TelnetClient::isConnected() const
{
    return socket_->state() == QAbstractSocket::ConnectedState;
}

QString TelnetClient::deviceKey() const
{
    return deviceKey_;
}

void TelnetClient::openConnection(const QString &host, quint16 port)
{
    if (isConnected()) {
        return;
    }

    deviceKey_ = QString("%1:%2").arg(host).arg(port);
    decoded_.clear();
    cmdStart_ = 0;
    awaiting_ = false;
    targetPrompts_ = -1;
    escapeState_ = 0;
    socket_->connectToHost(host, port);
}

void TelnetClient::closeConnection()
{
    timer_->stop();
    if (socket_->state() != QAbstractSocket::UnconnectedState) {
        socket_->disconnectFromHost();
    }
}

void TelnetClient::sendCommand(const QString &command, int timeoutMs)
{
    if (!isConnected()) {
        emit errorMessage("Telnet 未连接");
        return;
    }
    if (awaiting_) {
        emit errorMessage("上一条命令仍在等待输出，请稍后重试");
        return;
    }

    timer_->stop();
    cmdStart_ = decoded_.length();
    targetPrompts_ = promptCount();
    awaiting_ = true;

    socket_->write(command.toUtf8());
    socket_->write("\r");
    timer_->start(timeoutMs);
}

void TelnetClient::onConnected()
{
    emit connectionChanged(true);
}

void TelnetClient::onDisconnected()
{
    timer_->stop();
    awaiting_ = false;
    emit connectionChanged(false);
}

void TelnetClient::onReadyRead()
{
    appendDecoded(socket_->readAll());

    if (awaiting_ && promptCount() > targetPrompts_) {
        QString out = decoded_.mid(cmdStart_);
        awaiting_ = false;
        timer_->stop();
        emit commandOutput(out, false);
    }
}

void TelnetClient::onTimeout()
{
    if (!awaiting_) {
        return;
    }
    awaiting_ = false;
    QString out = decoded_.mid(cmdStart_);
    emit commandOutput(out, true);
}

void TelnetClient::appendDecoded(const QByteArray &raw)
{
    for (int i = 0; i < raw.size(); ++i) {
        unsigned char b = static_cast<unsigned char>(raw.at(i));

        /* ANSI/VT escape sequences (Zephyr shell colours the prompt, e.g.
         * "\x1b[1;32mmcu> \x1b[m"). Strip them so the GUI shows plain text. */
        if (escapeState_ != 0) {
            if (escapeState_ == 1) { /* just saw ESC */
                if (b == '[') {
                    escapeState_ = 2;
                } else if (b == ']') {
                    escapeState_ = 3;
                } else if (b == '(' || b == ')') {
                    escapeState_ = 4; /* charset select: one more byte */
                } else {
                    escapeState_ = 0;
                }
                continue;
            }
            if (escapeState_ == 2) { /* CSI ... final byte 0x40..0x7E */
                if (b >= 0x40U && b <= 0x7EU) {
                    escapeState_ = 0;
                }
                continue;
            }
            if (escapeState_ == 3) { /* OSC ... BEL ends */
                if (b == 0x07U) {
                    escapeState_ = 0;
                }
                continue;
            }
            if (escapeState_ == 4) {
                escapeState_ = 0;
                continue;
            }
        }

        if (b == 0x1BU) {
            escapeState_ = 1;
            continue;
        }

        if (b == 0xFFU) { /* IAC */
            if (i + 1 >= raw.size()) {
                break;
            }
            unsigned char cmd = static_cast<unsigned char>(raw.at(++i));
            if (cmd == 0xFAU) { /* SB ... SE */
                while (i + 1 < raw.size() &&
                       static_cast<unsigned char>(raw.at(i + 1)) != 0xF0U) {
                    ++i;
                }
                if (i + 1 < raw.size()) {
                    ++i; /* skip SE */
                }
            }
            continue;
        }
        if (b == '\r') {
            decoded_.append('\n');
        } else {
            decoded_.append(QChar(b));
        }
    }
}

int TelnetClient::promptCount() const
{
    int count = 0;
    int idx = 0;

    while ((idx = decoded_.indexOf(QStringLiteral("mcu>"), idx)) >= 0) {
        ++count;
        idx += 4;
    }
    return count;
}
