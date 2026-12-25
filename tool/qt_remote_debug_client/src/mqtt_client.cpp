#include "mqtt_client.h"

#include <QAbstractSocket>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>

MqttClient::MqttClient(QObject *parent)
    : QObject(parent)
    , socket_(new QTcpSocket(this))
    , pingTimer_(new QTimer(this))
    , pongTimer_(new QTimer(this))
{
    pingTimer_->setInterval(30000);
    pongTimer_->setSingleShot(true);
    pongTimer_->setInterval(10000);

    connect(socket_, &QTcpSocket::connected, this, &MqttClient::onTcpConnected);
    connect(socket_, &QTcpSocket::disconnected, this, &MqttClient::onTcpDisconnected);
    connect(socket_, &QTcpSocket::readyRead, this, &MqttClient::onReadyRead);
    connect(socket_, &QTcpSocket::errorOccurred, this, &MqttClient::onSocketError);
    connect(pingTimer_, &QTimer::timeout, this, &MqttClient::onPingTimer);
    connect(pongTimer_, &QTimer::timeout, this, &MqttClient::onPongTimeout);
}

bool MqttClient::isConnected() const
{
    return mqttConnected_;
}

void MqttClient::connectToBroker(const QString &host, quint16 port,
                                 const QString &username,
                                 const QString &password,
                                 const QString &clientId)
{
    pingTimer_->stop();
    pongTimer_->stop();
    mqttConnected_ = false;
    rxBuffer_.clear();
    username_ = username.toUtf8();
    password_ = password.toUtf8();
    clientId_ = clientId.toUtf8();

    if (socket_->state() != QAbstractSocket::UnconnectedState) {
        socket_->abort();
    }
    socket_->connectToHost(host.trimmed(), port);
}

void MqttClient::disconnectFromBroker()
{
    pingTimer_->stop();
    pongTimer_->stop();

    if (socket_->state() == QAbstractSocket::ConnectedState) {
        if (mqttConnected_) {
            sendPacket(0xE0, QByteArray());
        }
        socket_->disconnectFromHost();
    } else {
        socket_->abort();
        mqttConnected_ = false;
        emit disconnected();
    }
}

quint16 MqttClient::subscribe(const QString &topic, int qos)
{
    if (!mqttConnected_) {
        return 0;
    }

    const quint16 packetId = nextPacketId();
    QByteArray body;
    body.append(char(packetId >> 8));
    body.append(char(packetId & 0xff));
    appendUtf8(body, topic.toUtf8());
    body.append(char(qos & 0x03));
    sendPacket(0x82, body);
    return packetId;
}

quint16 MqttClient::publish(const QString &topic, const QByteArray &payload, int qos)
{
    if (!mqttConnected_) {
        return 0;
    }

    const QByteArray topicBytes = topic.toUtf8();
    if (topicBytes.size() > 65535 || payload.size() > 65535) {
        return 0;
    }

    QByteArray body;
    appendUtf8(body, topicBytes);
    quint16 packetId = 0;
    if (qos > 0) {
        packetId = nextPacketId();
        body.append(char(packetId >> 8));
        body.append(char(packetId & 0xff));
    }
    body.append(payload);

    quint8 header = 0x30;
    if (qos == 1) {
        header |= 0x02;
    } else if (qos == 2) {
        header |= 0x04;
    }
    sendPacket(header, body);
    return (qos > 0) ? packetId : 1;
}

void MqttClient::appendUtf8(QByteArray &out, const QByteArray &value)
{
    const int length = value.size() > 65535 ? 65535 : value.size();
    out.append(char((length >> 8) & 0xff));
    out.append(char(length & 0xff));
    out.append(value.constData(), length);
}

QByteArray MqttClient::encodeRemainingLength(quint32 value)
{
    QByteArray out;
    do {
        quint8 encoded = quint8(value % 128U);
        value /= 128U;
        if (value > 0U) {
            encoded |= 0x80U;
        }
        out.append(char(encoded));
    } while (value > 0U);
    return out;
}

bool MqttClient::decodeRemainingLength(const QByteArray &buffer,
                                       int &headerLength, int &remainingLength)
{
    quint32 multiplier = 1U;
    quint32 value = 0U;
    int pos = 1;

    while (pos < buffer.size() && pos <= 4) {
        const quint8 encoded = quint8(buffer.at(pos));
        value += quint32(encoded & 0x7fU) * multiplier;
        if ((encoded & 0x80U) == 0U) {
            headerLength = pos + 1;
            remainingLength = int(value);
            return true;
        }
        multiplier *= 128U;
        ++pos;
    }
    return false;
}

void MqttClient::sendPacket(quint8 firstByte, const QByteArray &body)
{
    if (socket_->state() != QAbstractSocket::ConnectedState) {
        return;
    }

    QByteArray packet;
    packet.append(char(firstByte));
    packet.append(encodeRemainingLength(quint32(body.size())));
    packet.append(body);
    socket_->write(packet);
    socket_->flush();
}

void MqttClient::sendConnect()
{
    QByteArray body;
    appendUtf8(body, QByteArrayLiteral("MQTT"));
    body.append(char(0x04)); // MQTT 3.1.1

    quint8 flags = 0x02; // clean session
    if (!username_.isEmpty()) {
        flags |= 0x80;
    }
    if (!password_.isEmpty()) {
        flags |= 0x40;
    }
    body.append(char(flags));
    body.append(char(0x00));
    body.append(char(0x3c)); // keepalive = 60 s
    appendUtf8(body, clientId_);
    if (!username_.isEmpty()) {
        appendUtf8(body, username_);
    }
    if (!password_.isEmpty()) {
        appendUtf8(body, password_);
    }
    sendPacket(0x10, body);
}

void MqttClient::sendPubAck(quint16 packetId)
{
    QByteArray body;
    body.append(char(packetId >> 8));
    body.append(char(packetId & 0xff));
    sendPacket(0x40, body);
}

void MqttClient::onTcpConnected()
{
    sendConnect();
}

void MqttClient::onTcpDisconnected()
{
    mqttConnected_ = false;
    pingTimer_->stop();
    pongTimer_->stop();
    rxBuffer_.clear();
    emit disconnected();
}

void MqttClient::onReadyRead()
{
    rxBuffer_.append(socket_->readAll());
    processBuffer();
}

void MqttClient::onSocketError()
{
    emit errorOccurred(socket_->errorString());
}

void MqttClient::onPingTimer()
{
    if (!mqttConnected_) {
        return;
    }
    sendPacket(0xC0, QByteArray());
    pongTimer_->start();
}

void MqttClient::onPongTimeout()
{
    if (!mqttConnected_) {
        return;
    }
    emit errorOccurred(QStringLiteral("MQTT PINGRESP 超时"));
    socket_->abort();
}

void MqttClient::processBuffer()
{
    while (rxBuffer_.size() >= 2) {
        int headerLength = 0;
        int remainingLength = 0;
        if (!decodeRemainingLength(rxBuffer_, headerLength, remainingLength)) {
            break;
        }
        const int totalLength = headerLength + remainingLength;
        if (remainingLength < 0 || rxBuffer_.size() < totalLength) {
            break;
        }

        const quint8 header = quint8(rxBuffer_.at(0));
        const QByteArray body = rxBuffer_.mid(headerLength, remainingLength);
        rxBuffer_.remove(0, totalLength);
        handlePacket(header, body);
    }
}

void MqttClient::handlePacket(quint8 header, const QByteArray &body)
{
    const quint8 type = header >> 4;

    if (type == 2) { // CONNACK
        if (body.size() < 2) {
            emit errorOccurred(QStringLiteral("MQTT CONNACK 格式错误"));
            return;
        }
        const quint8 rc = quint8(body.at(1));
        if (rc != 0U) {
            emit errorOccurred(QStringLiteral("MQTT Broker 拒绝连接，返回码 %1").arg(rc));
            socket_->abort();
            return;
        }
        mqttConnected_ = true;
        pingTimer_->start();
        emit connected();
        return;
    }

    if (type == 3) { // PUBLISH
        if (body.size() < 2) {
            return;
        }
        const quint16 topicLength = (quint16(quint8(body.at(0))) << 8)
                                    | quint16(quint8(body.at(1)));
        int pos = 2;
        if (topicLength > body.size() - pos) {
            emit errorOccurred(QStringLiteral("MQTT PUBLISH Topic 格式错误"));
            return;
        }
        const QString topic = QString::fromUtf8(body.constData() + pos, topicLength);
        pos += topicLength;

        const int qos = (header >> 1) & 0x03;
        quint16 packetId = 0;
        if (qos > 0) {
            if (pos + 2 > body.size()) {
                emit errorOccurred(QStringLiteral("MQTT PUBLISH Packet ID 缺失"));
                return;
            }
            packetId = (quint16(quint8(body.at(pos))) << 8)
                       | quint16(quint8(body.at(pos + 1)));
            pos += 2;
            if (qos == 1) {
                sendPubAck(packetId);
            }
        }
        const QByteArray payload = body.mid(pos);
        emit messageReceived(topic, payload);
        return;
    }

    if (type == 4) { // PUBACK
        if (body.size() >= 2) {
            const quint16 packetId = (quint16(quint8(body.at(0))) << 8)
                                     | quint16(quint8(body.at(1)));
            emit published(packetId);
        }
        return;
    }

    if (type == 9) { // SUBACK
        if (body.size() < 3) {
            emit errorOccurred(QStringLiteral("MQTT SUBACK 格式错误"));
            return;
        }
        const quint16 packetId = (quint16(quint8(body.at(0))) << 8)
                                 | quint16(quint8(body.at(1)));
        bool allOk = true;
        for (int i = 2; i < body.size(); ++i) {
            if (quint8(body.at(i)) >= 0x80U) {
                allOk = false;
            }
        }
        if (allOk) {
            emit subscribed(packetId);
        } else {
            emit errorOccurred(QStringLiteral("MQTT 订阅被 Broker 拒绝"));
        }
        return;
    }

    if (type == 13) { // PINGRESP
        pongTimer_->stop();
        return;
    }
}

quint16 MqttClient::nextPacketId()
{
    ++nextPacketId_;
    if (nextPacketId_ == 0) {
        ++nextPacketId_;
    }
    return nextPacketId_;
}
