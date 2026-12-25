#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <QByteArray>
#include <QObject>
#include <QString>

class QTcpSocket;
class QTimer;

// Small MQTT 3.1.1 client for the plain TCP broker used by the car.
class MqttClient : public QObject
{
    Q_OBJECT
public:
    explicit MqttClient(QObject *parent = nullptr);

    bool isConnected() const;
    void connectToBroker(const QString &host, quint16 port,
                         const QString &username, const QString &password,
                         const QString &clientId);
    void disconnectFromBroker();

    quint16 subscribe(const QString &topic, int qos = 1);
    quint16 publish(const QString &topic, const QByteArray &payload, int qos = 1);

signals:
    void connected();
    void disconnected();
    void subscribed(quint16 packetId);
    void messageReceived(const QString &topic, const QByteArray &payload);
    void published(quint16 packetId);
    void errorOccurred(const QString &message);

private slots:
    void onTcpConnected();
    void onTcpDisconnected();
    void onReadyRead();
    void onSocketError();
    void onPingTimer();
    void onPongTimeout();

private:
    static void appendUtf8(QByteArray &out, const QByteArray &value);
    static QByteArray encodeRemainingLength(quint32 value);
    static bool decodeRemainingLength(const QByteArray &buffer,
                                      int &headerLength, int &remainingLength);
    void sendPacket(quint8 firstByte, const QByteArray &body);
    void sendConnect();
    void sendPubAck(quint16 packetId);
    void processBuffer();
    void handlePacket(quint8 header, const QByteArray &body);
    quint16 nextPacketId();

    QTcpSocket *socket_;
    QTimer *pingTimer_;
    QTimer *pongTimer_;
    QByteArray rxBuffer_;
    QByteArray username_;
    QByteArray password_;
    QByteArray clientId_;
    quint16 nextPacketId_ = 0;
    bool mqttConnected_ = false;
};

#endif // MQTT_CLIENT_H
