#include "mainwindow.h"

#include "mqtt_client.h"

#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QFont>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QTextCursor>
#include <QVBoxLayout>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , mqtt_(new MqttClient(this))
{
    buildUi();
    loadSettings();

    connect(mqtt_, &MqttClient::connected, this, &MainWindow::onMqttConnected);
    connect(mqtt_, &MqttClient::disconnected, this, &MainWindow::onMqttDisconnected);
    connect(mqtt_, &MqttClient::subscribed, this, &MainWindow::onMqttSubscribed);
    connect(mqtt_, &MqttClient::messageReceived, this, &MainWindow::onMqttMessage);
    connect(mqtt_, &MqttClient::errorOccurred, this, &MainWindow::onMqttError);

    statusBar()->showMessage(QStringLiteral("就绪"));
}

void MainWindow::buildUi()
{
    setWindowTitle(QStringLiteral("Craner 小车 MQTT 远程调试终端 v0.3"));
    resize(1120, 760);

    QWidget *central = new QWidget(this);
    QVBoxLayout *root = new QVBoxLayout(central);

    QGroupBox *connBox = new QGroupBox(QStringLiteral("MQTT 与设备会话"), central);
    QGridLayout *grid = new QGridLayout(connBox);

    hostEdit_ = new QLineEdit(connBox);
    portSpin_ = new QSpinBox(connBox);
    portSpin_->setRange(1, 65535);
    portSpin_->setValue(1883);
    brokerUserEdit_ = new QLineEdit(connBox);
    brokerPasswordEdit_ = new QLineEdit(connBox);
    brokerPasswordEdit_->setEchoMode(QLineEdit::Password);
    brokerPasswordEdit_->setPlaceholderText(QStringLiteral("Broker 密码"));

    deviceNoEdit_ = new QLineEdit(QStringLiteral("001"), connBox);
    accountEdit_ = new QLineEdit(connBox);
    accountEdit_->setReadOnly(true);
    debugPasswordEdit_ = new QLineEdit(QStringLiteral("emb123456"), connBox);
    debugPasswordEdit_->setEchoMode(QLineEdit::Password);
    ttlSpin_ = new QSpinBox(connBox);
    ttlSpin_->setRange(60, 3600);
    ttlSpin_->setValue(1800);
    ttlSpin_->setSuffix(QStringLiteral(" s"));

    grid->addWidget(new QLabel(QStringLiteral("Broker:")), 0, 0);
    grid->addWidget(hostEdit_, 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("端口:")), 0, 2);
    grid->addWidget(portSpin_, 0, 3);
    grid->addWidget(new QLabel(QStringLiteral("MQTT 用户:")), 0, 4);
    grid->addWidget(brokerUserEdit_, 0, 5);
    grid->addWidget(new QLabel(QStringLiteral("MQTT 密码:")), 0, 6);
    grid->addWidget(brokerPasswordEdit_, 0, 7);

    grid->addWidget(new QLabel(QStringLiteral("设备编号:")), 1, 0);
    grid->addWidget(deviceNoEdit_, 1, 1);
    grid->addWidget(new QLabel(QStringLiteral("调试账号:")), 1, 2);
    grid->addWidget(accountEdit_, 1, 3, 1, 2);
    grid->addWidget(new QLabel(QStringLiteral("调试密码:")), 1, 5);
    grid->addWidget(debugPasswordEdit_, 1, 6);
    grid->addWidget(new QLabel(QStringLiteral("会话时长:")), 2, 0);
    grid->addWidget(ttlSpin_, 2, 1);

    connectButton_ = new QPushButton(QStringLiteral("连接并登录"), connBox);
    logoutButton_ = new QPushButton(QStringLiteral("注销会话"), connBox);
    disconnectButton_ = new QPushButton(QStringLiteral("断开"), connBox);
    logoutButton_->setEnabled(false);
    disconnectButton_->setEnabled(false);
    grid->addWidget(connectButton_, 2, 3);
    grid->addWidget(logoutButton_, 2, 4);
    grid->addWidget(disconnectButton_, 2, 5);

    statusLabel_ = new QLabel(QStringLiteral("未连接"), connBox);
    grid->addWidget(statusLabel_, 2, 6, 1, 2);
    grid->setColumnStretch(1, 2);
    grid->setColumnStretch(3, 2);
    grid->setColumnStretch(5, 2);
    grid->setColumnStretch(7, 2);
    root->addWidget(connBox);

    terminal_ = new QPlainTextEdit(central);
    terminal_->setReadOnly(true);
    terminal_->setMaximumBlockCount(20000);
    terminal_->setPlaceholderText(QStringLiteral("远程 Shell 输出..."));
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    mono.setPointSize(10);
    terminal_->setFont(mono);
    terminal_->setStyleSheet(QStringLiteral(
        "QPlainTextEdit { background-color: #101418; color: #d8f3dc; "
        "border: 1px solid #2b3a42; padding: 8px; }"));
    root->addWidget(terminal_, 1);

    QHBoxLayout *inputLayout = new QHBoxLayout();
    QLabel *promptLabel = new QLabel(QStringLiteral("car-debug>"), central);
    promptLabel->setFont(mono);
    commandEdit_ = new QLineEdit(central);
    commandEdit_->setFont(mono);
    commandEdit_->setPlaceholderText(QStringLiteral("输入 Shell 命令并按 Enter（↑/↓ 浏览历史）"));
    commandEdit_->setEnabled(false);
    commandEdit_->installEventFilter(this);
    sendButton_ = new QPushButton(QStringLiteral("发送"), central);
    sendButton_->setEnabled(false);
    stopButton_ = new QPushButton(QStringLiteral("停止 (Ctrl-C)"), central);
    stopButton_->setEnabled(false);
    QPushButton *clearButton = new QPushButton(QStringLiteral("清屏"), central);
    inputLayout->addWidget(promptLabel);
    inputLayout->addWidget(commandEdit_, 1);
    inputLayout->addWidget(sendButton_);
    inputLayout->addWidget(stopButton_);
    inputLayout->addWidget(clearButton);
    root->addLayout(inputLayout);
    setCentralWidget(central);

    connect(connectButton_, &QPushButton::clicked,
            this, &MainWindow::onConnectButton);
    connect(logoutButton_, &QPushButton::clicked,
            this, &MainWindow::onLogoutButton);
    connect(disconnectButton_, &QPushButton::clicked,
            this, &MainWindow::onDisconnectButton);
    connect(sendButton_, &QPushButton::clicked,
            this, &MainWindow::onSendCommand);
    connect(commandEdit_, &QLineEdit::returnPressed,
            this, &MainWindow::onSendCommand);
    connect(stopButton_, &QPushButton::clicked,
            this, &MainWindow::onStopCommand);
    connect(clearButton, &QPushButton::clicked,
            this, &MainWindow::onClearTerminal);
    connect(deviceNoEdit_, &QLineEdit::textChanged,
            this, &MainWindow::onDeviceNoChanged);
}

void MainWindow::loadSettings()
{
    QSettings settings;
    restoreGeometry(settings.value(QStringLiteral("geometry")).toByteArray());
    hostEdit_->setText(settings.value(QStringLiteral("broker_host"),
                                      QStringLiteral("mqtt.craner.hk")).toString());
    portSpin_->setValue(settings.value(QStringLiteral("broker_port"), 1883).toInt());
    brokerUserEdit_->setText(settings.value(QStringLiteral("broker_user"),
                                            QStringLiteral("hkcrctest")).toString());
    deviceNoEdit_->setText(settings.value(QStringLiteral("device_no"),
                                          QStringLiteral("001")).toString());
    ttlSpin_->setValue(settings.value(QStringLiteral("session_ttl"), 1800).toInt());
    updateAccountName();
}

void MainWindow::saveSettings()
{
    QSettings settings;
    settings.setValue(QStringLiteral("geometry"), saveGeometry());
    settings.setValue(QStringLiteral("broker_host"), hostEdit_->text().trimmed());
    settings.setValue(QStringLiteral("broker_port"), portSpin_->value());
    settings.setValue(QStringLiteral("broker_user"), brokerUserEdit_->text().trimmed());
    settings.setValue(QStringLiteral("device_no"), deviceNoEdit_->text().trimmed());
    settings.setValue(QStringLiteral("session_ttl"), ttlSpin_->value());
}

QString MainWindow::deviceTag() const
{
    QString value = deviceNoEdit_->text().trimmed();
    if (value.isEmpty()) {
        return QStringLiteral("ais");
    }
    if (value.startsWith(QStringLiteral("ais"), Qt::CaseInsensitive)) {
        return value.toLower();
    }
    return QStringLiteral("ais") + value;
}

void MainWindow::updateAccountName()
{
    accountEdit_->setText(QStringLiteral("ai_safety_car_") + deviceTag());
}

QString MainWindow::commandTopic() const
{
    return QStringLiteral("ai_safety/%1/car/debug/server/car").arg(deviceTag());
}

QString MainWindow::replyTopic() const
{
    return QStringLiteral("ai_safety/%1/car/debug/car/server").arg(deviceTag());
}

void MainWindow::onDeviceNoChanged(const QString &)
{
    updateAccountName();
}

void MainWindow::appendTerminal(const QString &text)
{
    QTextCursor cursor = terminal_->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
    terminal_->setTextCursor(cursor);
    terminal_->ensureCursorVisible();
}

void MainWindow::appendStatusLine(const QString &text)
{
    if (!terminal_->toPlainText().isEmpty() &&
        !terminal_->toPlainText().endsWith(QLatin1Char('\n'))) {
        appendTerminal(QStringLiteral("\n"));
    }
    appendTerminal(QStringLiteral("[%1]\n").arg(text));
}
void MainWindow::appendCommandLine(const QString &command)
{
    const QString current = terminal_->toPlainText();
    if (!current.isEmpty() && !current.endsWith(QLatin1Char('\n'))) {
        appendTerminal(QStringLiteral("\n"));
    }
    appendTerminal(QStringLiteral("car-debug> %1\n").arg(command));
}

QString MainWindow::makeReqId(const QString &role)
{
    ++reqCounter_;
    return QStringLiteral("pc-%1-%2-%3")
        .arg(role)
        .arg(QDateTime::currentMSecsSinceEpoch())
        .arg(reqCounter_);
}

void MainWindow::setLoggedIn(bool loggedIn)
{
    loggedIn_ = loggedIn;
    commandEdit_->setEnabled(loggedIn);
    sendButton_->setEnabled(loggedIn);
    stopButton_->setEnabled(loggedIn);
    logoutButton_->setEnabled(loggedIn);
    if (loggedIn) {
        commandEdit_->setFocus();
    }
}

void MainWindow::resetSessionUi()
{
    loggedIn_ = false;
    sessionId_.clear();
    loginReqId_.clear();
    nextChunk_ = 1;
    lastChunk_ = 0;
    logoutReqId_.clear();
    setLoggedIn(false);
}

void MainWindow::onConnectButton()
{
    if (mqtt_->isConnected()) {
        sendLogin();
        return;
    }

    const QString host = hostEdit_->text().trimmed();
    if (host.isEmpty() || deviceNoEdit_->text().trimmed().isEmpty()) {
        appendStatusLine(QStringLiteral("请填写 Broker 地址和设备编号"));
        return;
    }

    saveSettings();
    resetSessionUi();
    connectButton_->setEnabled(false);
    disconnectButton_->setEnabled(true);
    statusLabel_->setText(QStringLiteral("连接 Broker 中..."));
    statusBar()->showMessage(QStringLiteral("连接 Broker..."));
    appendStatusLine(QStringLiteral("连接 MQTT Broker %1:%2")
                         .arg(host).arg(portSpin_->value()));

    const QString clientId = QStringLiteral("craner-debug-%1-%2-%3")
        .arg(deviceTag())
        .arg(QCoreApplication::applicationPid())
        .arg(QRandomGenerator::global()->generate() & 0xffffU);
    mqtt_->connectToBroker(host, quint16(portSpin_->value()),
                           brokerUserEdit_->text().trimmed(),
                           brokerPasswordEdit_->text(), clientId);
}

void MainWindow::onMqttConnected()
{
    statusLabel_->setText(QStringLiteral("已连接 Broker，订阅中..."));
    appendStatusLine(QStringLiteral("MQTT 已连接，订阅 %1").arg(replyTopic()));
    if (mqtt_->subscribe(replyTopic(), 1) == 0) {
        onMqttError(QStringLiteral("发送 SUBSCRIBE 失败"));
    }
}

void MainWindow::onMqttSubscribed(quint16)
{
    statusLabel_->setText(QStringLiteral("登录远程调试会话中..."));
    connectButton_->setEnabled(true);
    sendLogin();
}

void MainWindow::sendLogin()
{
    resetSessionUi();
    loginReqId_ = makeReqId(QStringLiteral("login"));
    statusLabel_->setText(QStringLiteral("登录中..."));
    statusBar()->showMessage(QStringLiteral("登录远程调试会话..."));

    QJsonObject obj;
    obj.insert(QStringLiteral("type"), QStringLiteral("session"));
    obj.insert(QStringLiteral("event"), QStringLiteral("login"));
    obj.insert(QStringLiteral("reqId"), loginReqId_);
    obj.insert(QStringLiteral("username"), accountEdit_->text());
    obj.insert(QStringLiteral("password"), debugPasswordEdit_->text());
    obj.insert(QStringLiteral("ttlSeconds"), ttlSpin_->value());

    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (mqtt_->publish(commandTopic(), payload, 1) == 0) {
        onMqttError(QStringLiteral("发送登录请求失败"));
    }
}

void MainWindow::onMqttMessage(const QString &topic, const QByteArray &payload)
{
    if (topic != replyTopic()) {
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        appendStatusLine(QStringLiteral("收到无效 JSON: %1").arg(parseError.errorString()));
        return;
    }

    const QJsonObject obj = doc.object();
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("session")) {
        handleSessionResponse(obj);
    } else if (type == QStringLiteral("debug")) {
        handleDebugFrame(obj);
    } else {
        appendStatusLine(QStringLiteral("收到未知远程调试消息类型: %1").arg(type));
    }
}

void MainWindow::handleSessionResponse(const QJsonObject &obj)
{
    const QString event = obj.value(QStringLiteral("event")).toString();
    const QString reqId = obj.value(QStringLiteral("reqId")).toString();

    if (event == QStringLiteral("login")) {
        if (reqId != loginReqId_) {
            return;
        }
        if (obj.value(QStringLiteral("result")).toString() == QStringLiteral("ok")) {
            sessionId_ = obj.value(QStringLiteral("sessionId")).toString();
            const int ttl = obj.value(QStringLiteral("ttlSeconds")).toInt();
            setLoggedIn(true);
            connectButton_->setText(QStringLiteral("重新登录"));
            statusLabel_->setText(QStringLiteral("调试会话已登录"));
            statusBar()->showMessage(QStringLiteral("远程调试已登录"), 4000);
            appendStatusLine(QStringLiteral("远程调试会话已建立，账号 %1，有效期 %2 秒")
                                 .arg(accountEdit_->text()).arg(ttl));
        } else {
            const QString error = obj.value(QStringLiteral("error")).toString();
            const QString message = obj.value(QStringLiteral("message")).toString();
            statusLabel_->setText(QStringLiteral("登录失败"));
            connectButton_->setText(QStringLiteral("重试登录"));
            appendStatusLine(QStringLiteral("登录失败: %1 - %2").arg(error, message));
        }
        return;
    }

    if (event == QStringLiteral("logout")) {
        if (reqId != logoutReqId_) {
            return;
        }
        const bool ok = obj.value(QStringLiteral("result")).toString() == QStringLiteral("ok");
        resetSessionUi();
        connectButton_->setText(QStringLiteral("重新登录"));
        statusLabel_->setText(ok ? QStringLiteral("已注销") : QStringLiteral("注销失败"));
        appendStatusLine(ok ? QStringLiteral("远程调试会话已注销")
                            : QStringLiteral("注销失败: %1")
                                  .arg(obj.value(QStringLiteral("message")).toString()));
        return;
    }

    if (event == QStringLiteral("expired")) {
        const QString sid = obj.value(QStringLiteral("sessionId")).toString();
        if (!sessionId_.isEmpty() && sid != sessionId_) {
            return;
        }
        resetSessionUi();
        connectButton_->setText(QStringLiteral("重新登录"));
        statusLabel_->setText(QStringLiteral("会话已结束"));
        appendStatusLine(QStringLiteral("远程调试会话已过期或失效，请重新登录"));
        return;
    }

    const QString error = obj.value(QStringLiteral("error")).toString();
    const QString message = obj.value(QStringLiteral("message")).toString();
    appendStatusLine(QStringLiteral("会话错误: %1 - %2").arg(error, message));
}

void MainWindow::handleDebugFrame(const QJsonObject &obj)
{
    if (!loggedIn_) {
        return;
    }

    const QString sid = obj.value(QStringLiteral("sessionId")).toString();
    if (sid != sessionId_) {
        return;
    }

    if (obj.contains(QStringLiteral("chunk"))) {
        const quint32 chunk = obj.value(QStringLiteral("chunk")).toVariant().toUInt();
        if (chunk <= lastChunk_) {
            return;
        }
        if (chunk != nextChunk_) {
            appendStatusLine(QStringLiteral("终端流分片不连续: 期望 %1，收到 %2")
                                 .arg(nextChunk_).arg(chunk));
        }

        QString text = obj.value(QStringLiteral("data")).toString();
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        text.remove(QLatin1Char('\r'));
        appendTerminal(text);
        lastChunk_ = chunk;
        nextChunk_ = chunk + 1U;
        return;
    }

    const QString result = obj.value(QStringLiteral("result")).toString();
    if (result == QStringLiteral("accepted")) {
        return;
    }

    const QString reqId = obj.value(QStringLiteral("reqId")).toString();
    const QString error = obj.value(QStringLiteral("error")).toString();
    const QString message = obj.value(QStringLiteral("message")).toString();
    appendStatusLine(QStringLiteral("调试请求失败 [%1]: %2 - %3")
                         .arg(reqId, error, message));
}

void MainWindow::onSendCommand()
{
    if (!loggedIn_ || sessionId_.isEmpty()) {
        return;
    }

    const QString command = commandEdit_->text().trimmed();
    if (command.isEmpty()) {
        return;
    }

    if (commandHistory_.isEmpty() || commandHistory_.last() != command) {
        commandHistory_.append(command);
    }
    historyIndex_ = commandHistory_.size();

    const QString reqId = makeReqId(QStringLiteral("cmd"));
    QJsonObject obj;
    obj.insert(QStringLiteral("type"), QStringLiteral("debug"));
    obj.insert(QStringLiteral("reqId"), reqId);
    obj.insert(QStringLiteral("sessionId"), sessionId_);
    obj.insert(QStringLiteral("cmd"), command);
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    if (mqtt_->publish(commandTopic(), payload, 1) == 0) {
        appendStatusLine(QStringLiteral("发送命令失败"));
        return;
    }

    appendCommandLine(command);
    commandEdit_->clear();
    commandEdit_->setFocus();
    statusBar()->showMessage(QStringLiteral("已发送: %1").arg(command), 3000);
}

void MainWindow::onStopCommand()
{
    if (!loggedIn_ || sessionId_.isEmpty()) {
        return;
    }

    const QString reqId = makeReqId(QStringLiteral("ctrl-c"));
    QJsonObject obj;
    obj.insert(QStringLiteral("type"), QStringLiteral("debug"));
    obj.insert(QStringLiteral("reqId"), reqId);
    obj.insert(QStringLiteral("sessionId"), sessionId_);
    obj.insert(QStringLiteral("control"), QStringLiteral("ctrl_c"));
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    if (mqtt_->publish(commandTopic(), payload, 1) == 0) {
        appendStatusLine(QStringLiteral("发送 Ctrl-C 失败"));
    } else {
        appendCommandLine(QStringLiteral("^C"));
        statusBar()->showMessage(QStringLiteral("已发送 Ctrl-C"), 2000);
    }
}
void MainWindow::onLogoutButton()
{
    if (!loggedIn_ || sessionId_.isEmpty()) {
        return;
    }

    logoutReqId_ = makeReqId(QStringLiteral("logout"));
    statusLabel_->setText(QStringLiteral("注销中..."));
    QJsonObject obj;
    obj.insert(QStringLiteral("type"), QStringLiteral("session"));
    obj.insert(QStringLiteral("event"), QStringLiteral("logout"));
    obj.insert(QStringLiteral("reqId"), logoutReqId_);
    obj.insert(QStringLiteral("sessionId"), sessionId_);
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (mqtt_->publish(commandTopic(), payload, 1) == 0) {
        appendStatusLine(QStringLiteral("发送注销请求失败"));
    }
}

void MainWindow::onDisconnectButton()
{
    mqtt_->disconnectFromBroker();
    resetSessionUi();
    connectButton_->setEnabled(true);
    connectButton_->setText(QStringLiteral("连接并登录"));
    disconnectButton_->setEnabled(false);
    statusLabel_->setText(QStringLiteral("未连接"));
}

void MainWindow::onMqttDisconnected()
{
    resetSessionUi();
    connectButton_->setEnabled(true);
    connectButton_->setText(QStringLiteral("连接并登录"));
    disconnectButton_->setEnabled(false);
    statusLabel_->setText(QStringLiteral("MQTT 已断开"));
    appendStatusLine(QStringLiteral("MQTT 连接已断开"));
}

void MainWindow::onMqttError(const QString &message)
{
    statusLabel_->setText(QStringLiteral("MQTT 连接异常"));
    connectButton_->setEnabled(true);
    appendStatusLine(QStringLiteral("MQTT 错误: %1").arg(message));
}

void MainWindow::onClearTerminal()
{
    terminal_->clear();
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == commandEdit_ && event->type() == QEvent::KeyPress) {
        QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Up && !commandHistory_.isEmpty()) {
            if (historyIndex_ > 0) {
                --historyIndex_;
            }
            commandEdit_->setText(commandHistory_.at(historyIndex_));
            return true;
        }
        if (keyEvent->key() == Qt::Key_Down && !commandHistory_.isEmpty()) {
            if (historyIndex_ < commandHistory_.size()) {
                ++historyIndex_;
            }
            commandEdit_->setText(historyIndex_ < commandHistory_.size()
                                      ? commandHistory_.at(historyIndex_)
                                      : QString());
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveSettings();
    mqtt_->disconnectFromBroker();
    event->accept();
}
