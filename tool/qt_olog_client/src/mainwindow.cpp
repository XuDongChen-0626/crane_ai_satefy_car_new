#include "mainwindow.h"

#include "log_browser.h"
#include "mcumgr_downloader.h"
#include "ota_dialog.h"
#include "telnet_client.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <QDebug>

static bool allDigits(const QString &s)
{
    if (s.isEmpty()) {
        return false;
    }
    for (const QChar &c : s) {
        if (!c.isDigit()) {
            return false;
        }
    }
    return true;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    telnet_ = new TelnetClient(this);
    downloader_ = new McumgrDownloader(this);

    buildUi();

    QSettings settings;
    restoreGeometry(settings.value("geometry").toByteArray());
    if (settings.contains("host")) {
        hostEdit_->setText(settings.value("host").toString());
    }
    if (settings.contains("shell_port")) {
        shellPortEdit_->setText(settings.value("shell_port").toString());
    }
    if (settings.contains("mcumgr_port")) {
        mcumgrPortEdit_->setText(settings.value("mcumgr_port").toString());
    }
    if (settings.contains("mcumgr_path")) {
        mcumgrPathEdit_->setText(settings.value("mcumgr_path").toString());
    }
    if (settings.contains("local_dir")) {
        localDirEdit_->setText(settings.value("local_dir").toString());
    }
    if (settings.contains("inter_file_delay")) {
        interFileDelaySpin_->setValue(settings.value("inter_file_delay").toInt());
    }
    if (settings.contains("retry_base_delay")) {
        retryBaseDelaySpin_->setValue(settings.value("retry_base_delay").toInt());
    }

    connect(telnet_, &TelnetClient::connectionChanged,
            this, [this](bool connected) {
                connectButton_->setText(connected ? "断开" : "连接");
                connLabel_->setText(connected
                                    ? QString("已连接 %1")
                                      .arg(telnet_->deviceKey())
                                    : "未连接");
                statusBar()->showMessage(connected ? "Shell 已连接"
                                                   : "Shell 未连接", 3000);
            });
    connect(telnet_, &TelnetClient::errorMessage,
            this, [this](const QString &text) { addOpLog("Telnet 错误: " + text); });
    connect(telnet_, &TelnetClient::commandOutput,
            this, &MainWindow::onCommandOutput);
    connect(connectButton_, &QPushButton::clicked,
            this, &MainWindow::onToggleConnection);
    connect(downloader_, &McumgrDownloader::finished,
            this, &MainWindow::onDownloadFinished);
    connect(downloader_, &McumgrDownloader::progressLine,
            this, &MainWindow::onProgressLine);

    statusBar()->showMessage("就绪");
}

void MainWindow::buildUi()
{
    setWindowTitle("Craner 离线日志工具 (Telnet + mcumgr)");
    resize(1100, 760);

    QWidget *central = new QWidget(this);
    QVBoxLayout *rootLayout = new QVBoxLayout(central);

    /* ----- 连接 ----- */
    QGroupBox *connBox = new QGroupBox("设备连接", central);
    QHBoxLayout *connLayout = new QHBoxLayout(connBox);
    connLayout->addWidget(new QLabel("设备 IP:"));
    hostEdit_ = new QLineEdit("192.168.61.36", connBox);
    connLayout->addWidget(hostEdit_);
    connLayout->addWidget(new QLabel("Telnet 端口:"));
    shellPortEdit_ = new QLineEdit("23", connBox);
    shellPortEdit_->setFixedWidth(70);
    connLayout->addWidget(shellPortEdit_);
    connectButton_ = new QPushButton("连接", connBox);
    connLayout->addWidget(connectButton_);
    connLabel_ = new QLabel("未连接", connBox);
    connLayout->addWidget(connLabel_);
    connLayout->addStretch();
    rootLayout->addWidget(connBox);

    /* ----- olog 命令 ----- */
    QGroupBox *cmdBox = new QGroupBox("olog 终端命令", central);
    QHBoxLayout *cmdLayout = new QHBoxLayout(cmdBox);
    QPushButton *statusBtn = new QPushButton("查看状态 (olog status)", cmdBox);
    QPushButton *listBtn = new QPushButton("刷新文件列表 (olog list)", cmdBox);
    cmdLayout->addWidget(statusBtn);
    cmdLayout->addWidget(listBtn);
    cmdLayout->addWidget(new QLabel("清理日期:"));
    dateEdit_ = new QLineEdit(cmdBox);
    dateEdit_->setPlaceholderText("YYYY-MM-DD，留空=自动清理");
    dateEdit_->setFixedWidth(180);
    cmdLayout->addWidget(dateEdit_);
    QPushButton *cleanupBtn = new QPushButton("执行清理", cmdBox);
    cmdLayout->addWidget(cleanupBtn);
    cmdLayout->addWidget(new QLabel("自定义命令:"));
    commandEdit_ = new QLineEdit("olog status", cmdBox);
    cmdLayout->addWidget(commandEdit_, 1);
    QPushButton *sendBtn = new QPushButton("发送", cmdBox);
    cmdLayout->addWidget(sendBtn);
    QPushButton *clearConsoleBtn = new QPushButton("清空控制台", cmdBox);
    cmdLayout->addWidget(clearConsoleBtn);
    rootLayout->addWidget(cmdBox);

    /* ----- 文件列表 + 控制台 ----- */
    QSplitter *midSplit = new QSplitter(Qt::Horizontal, central);

    tree_ = new QTreeWidget(midSplit);
    tree_->setHeaderLabels({"名称", "大小"});
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);

    console_ = new QPlainTextEdit(midSplit);
    console_->setReadOnly(true);
    console_->setMaximumBlockCount(5000);
    console_->setPlaceholderText("Telnet 输出（olog 命令结果）...");

    midSplit->addWidget(tree_);
    midSplit->addWidget(console_);
    midSplit->setStretchFactor(0, 3);
    midSplit->setStretchFactor(1, 2);
    rootLayout->addWidget(midSplit, 1);

    /* ----- 下载 ----- */
    QGroupBox *dlBox = new QGroupBox("mcumgr 下载", central);
    QGridLayout *dlLayout = new QGridLayout(dlBox);
    dlLayout->addWidget(new QLabel("mcumgr 程序:"), 0, 0);
    mcumgrPathEdit_ = new QLineEdit("mcumgr", dlBox);
    dlLayout->addWidget(mcumgrPathEdit_, 0, 1);
    QPushButton *browseMcumgr = new QPushButton("浏览...", dlBox);
    dlLayout->addWidget(browseMcumgr, 0, 2);

    dlLayout->addWidget(new QLabel("mcumgr UDP 端口:"), 0, 3);
    mcumgrPortEdit_ = new QLineEdit("1337", dlBox);
    mcumgrPortEdit_->setFixedWidth(70);
    dlLayout->addWidget(mcumgrPortEdit_, 0, 4);

    dlLayout->addWidget(new QLabel("保存目录:"), 1, 0);
    localDirEdit_ = new QLineEdit(QDir::homePath() + "/olog_downloads", dlBox);
    dlLayout->addWidget(localDirEdit_, 1, 1);
    QPushButton *browseDir = new QPushButton("浏览...", dlBox);
    dlLayout->addWidget(browseDir, 1, 2);

    QPushButton *clearSel = new QPushButton("全不选", dlBox);
    QPushButton *selectAll = new QPushButton("全选", dlBox);
    QPushButton *dlSel = new QPushButton("下载选中文件", dlBox);
    QPushButton *dlAll = new QPushButton("下载全部文件", dlBox);
    QPushButton *delSel = new QPushButton("删除选中文件", dlBox);
    stopDownloadButton_ = new QPushButton("停止下载", dlBox);
    dlLayout->addWidget(selectAll, 1, 3);
    dlLayout->addWidget(clearSel, 1, 4);
    dlLayout->addWidget(dlSel, 1, 5);
    dlLayout->addWidget(dlAll, 1, 6);
    dlLayout->addWidget(delSel, 1, 7);
    dlLayout->addWidget(stopDownloadButton_, 2, 3, 1, 2);

    dlLayout->addWidget(new QLabel("文件间等待(ms):"), 2, 0);
    interFileDelaySpin_ = new QSpinBox(dlBox);
    interFileDelaySpin_->setRange(0, 60000);
    interFileDelaySpin_->setSingleStep(500);
    interFileDelaySpin_->setValue(3000);
    interFileDelaySpin_->setSuffix(" ms");
    dlLayout->addWidget(interFileDelaySpin_, 2, 1);

    dlLayout->addWidget(new QLabel("失败重试基数(ms):"), 2, 5);
    retryBaseDelaySpin_ = new QSpinBox(dlBox);
    retryBaseDelaySpin_->setRange(0, 60000);
    retryBaseDelaySpin_->setSingleStep(500);
    retryBaseDelaySpin_->setValue(2000);
    retryBaseDelaySpin_->setSuffix(" ms");
    dlLayout->addWidget(retryBaseDelaySpin_, 2, 6);
    dlLayout->setColumnStretch(1, 1);
    rootLayout->addWidget(dlBox);

    /* ----- 进度与操作日志 ----- */
    progress_ = new QProgressBar(central);
    progress_->setRange(0, 1);
    progress_->setValue(0);
    rootLayout->addWidget(progress_);

    opLog_ = new QPlainTextEdit(central);
    opLog_->setReadOnly(true);
    opLog_->setMaximumBlockCount(2000);
    opLog_->setFixedHeight(130);
    opLog_->setPlaceholderText("操作日志（下载进度 / mcumgr 输出）...");
    rootLayout->addWidget(opLog_);

    setCentralWidget(central);

    QMenu *toolsMenu = menuBar()->addMenu("工具(&T)");
    QAction *browserAction = toolsMenu->addAction("离线日志解析浏览器...");
    QAction *otaAction = toolsMenu->addAction("OTA 固件管理...");

    connect(statusBtn, &QPushButton::clicked,
            this, &MainWindow::onStatusCommand);
    connect(listBtn, &QPushButton::clicked,
            this, &MainWindow::onListCommand);
    connect(cleanupBtn, &QPushButton::clicked,
            this, &MainWindow::onCleanupCommand);
    connect(sendBtn, &QPushButton::clicked,
            this, &MainWindow::onSendCustomCommand);
    connect(browseMcumgr, &QPushButton::clicked,
            this, &MainWindow::onSelectMcumgr);
    connect(browseDir, &QPushButton::clicked,
            this, &MainWindow::onSelectLocalDir);
    connect(selectAll, &QPushButton::clicked,
            this, [this]() {
                for (int t = 0; t < tree_->topLevelItemCount(); ++t) {
                    QTreeWidgetItem *top = tree_->topLevelItem(t);
                    for (int i = 0; i < top->childCount(); ++i) {
                        top->child(i)->setCheckState(0, Qt::Checked);
                    }
                }
            });
    connect(clearSel, &QPushButton::clicked,
            this, &MainWindow::onClearSelection);
    connect(dlSel, &QPushButton::clicked,
            this, &MainWindow::onDownloadSelected);
    connect(dlAll, &QPushButton::clicked,
            this, &MainWindow::onDownloadAll);
    connect(delSel, &QPushButton::clicked,
            this, &MainWindow::onDeleteSelectedFiles);
    connect(stopDownloadButton_, &QPushButton::clicked,
            this, &MainWindow::onStopDownload);
    connect(clearConsoleBtn, &QPushButton::clicked,
            this, &MainWindow::onClearConsole);
    connect(browserAction, &QAction::triggered, this, [this]() {
        LogBrowserDialog *dlg = new LogBrowserDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
    });
    connect(otaAction, &QAction::triggered, this, [this]() {
        OtaDialog *dlg = new OtaDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked,
            this, &MainWindow::onDownloadItem);

    connect(tree_, &QTreeWidget::customContextMenuRequested,
            this, [this](const QPoint &pos) {
                QTreeWidgetItem *item = tree_->itemAt(pos);
                if (item == nullptr) {
                    return;
                }
                QMenu menu(this);
                QAction *copy = menu.addAction("复制远程路径");
                connect(copy, &QAction::triggered,
                        this, &MainWindow::onCopyPath);
                const QString path =
                    item->data(0, Qt::UserRole).toString();
                if (item->childCount() == 0 && !path.isEmpty()) {
                    QAction *del = menu.addAction("删除该文件 (olog rm)");
                    connect(del, &QAction::triggered,
                            this, &MainWindow::onDeleteFile);
                } else if (item->childCount() > 0) {
                    QAction *del = menu.addAction("删除该日期目录 (olog cleanup)");
                    connect(del, &QAction::triggered,
                            this, &MainWindow::onDeleteDateDir);
                }
                menu.exec(tree_->viewport()->mapToGlobal(pos));
            });
}

void MainWindow::onToggleConnection()
{
    if (telnet_->isConnected()) {
        telnet_->closeConnection();
        return;
    }

    bool okPort = false;
    const quint16 port = shellPortEdit_->text().toUShort(&okPort);
    const QString host = hostEdit_->text().trimmed();
    if (host.isEmpty() || !okPort) {
        QMessageBox::warning(this, "连接", "请输入正确的设备 IP 和 Telnet 端口");
        return;
    }
    telnet_->openConnection(host, port);
    statusBar()->showMessage(QString("正在连接 %1:%2 ...").arg(host).arg(port));
}

void MainWindow::onCommandOutput(const QString &text, bool timedOut)
{
    const QString finishedCommand = lastShellCommand_;
    lastShellCommand_.clear();
    shellBusy_ = false;

    console_->appendPlainText(text.trimmed());
    if (listRefreshPending_) {
        listRefreshPending_ = false;
        parseFileList(text);
    }
    if (timedOut) {
        addOpLog("命令等待超时，已显示已收到的输出");
    }

    if (finishedCommand == "olog sync" && syncThenDownload_) {
        syncThenDownload_ = false;
        addOpLog("olog sync 完成，开始下载队列");
        startNextDownload();
        return;
    }

    /* 删除/清理完成后自动刷新一次列表；有多条命令则先执行完再刷新。 */
    const bool wantRefresh = finishedCommand.startsWith("olog rm ") ||
                             finishedCommand.startsWith("olog cleanup");
    if (wantRefresh && shellQueue_.isEmpty()) {
        sendShell("olog list");
    } else {
        shellSendNext();
    }
}

void MainWindow::sendShell(const QString &command)
{
    if (!telnet_->isConnected()) {
        QMessageBox::warning(this, "发送命令", "请先连接 Telnet");
        return;
    }
    const QString cmd = command.trimmed();
    if (cmd.isEmpty()) {
        return;
    }

    shellQueue_.append(cmd);
    shellSendNext();
}

void MainWindow::shellSendNext()
{
    if (shellBusy_ || shellQueue_.isEmpty()) {
        return;
    }
    if (!telnet_->isConnected()) {
        shellBusy_ = false;
        shellQueue_.clear();
        lastShellCommand_.clear();
        addOpLog("Telnet 已断开，清空待执行命令队列");
        return;
    }

    const QString cmd = shellQueue_.takeFirst();
    lastShellCommand_ = cmd;
    shellBusy_ = true;
    if (cmd == "olog list") {
        listRefreshPending_ = true;
    }
    console_->appendPlainText(QString("> %1").arg(cmd));
    telnet_->sendCommand(cmd);
}

void MainWindow::onStatusCommand()
{
    sendShell("olog status");
}

void MainWindow::onListCommand()
{
    sendShell("olog list");
}

void MainWindow::onCleanupCommand()
{
    QString cmd = "olog cleanup";
    const QString date = dateEdit_->text().trimmed();
    if (!date.isEmpty()) {
        cmd += " " + date;
    }
    sendShell(cmd);
}

void MainWindow::onSendCustomCommand()
{
    sendShell(commandEdit_->text());
}

void MainWindow::onSelectLocalDir()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, "选择日志保存目录", localDirEdit_->text());
    if (!dir.isEmpty()) {
        localDirEdit_->setText(dir);
    }
}

void MainWindow::onSelectMcumgr()
{
    const QString file = QFileDialog::getOpenFileName(
        this, "选择 mcumgr 可执行文件", mcumgrPathEdit_->text());
    if (!file.isEmpty()) {
        mcumgrPathEdit_->setText(file);
    }
}

void MainWindow::parseFileList(const QString &output)
{
    tree_->clear();

    const QStringList lines = output.split('\n');
    const QRegularExpression dirRe("^DIR\\s+(\\S+)");
    const QRegularExpression fileRe(
        "^FILE\\s+(\\S+)\\s+\\((\\d+)\\s*B\\)");

    QTreeWidgetItem *lastDir = nullptr;
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty()) {
            continue;
        }

        QRegularExpressionMatch m = dirRe.match(line);
        if (m.hasMatch()) {
            const QString path = m.captured(1);
            const int slash = path.lastIndexOf('/');
            const QString name = slash >= 0 ? path.mid(slash + 1) : path;
            {
                const QStringList cols = {name, ""};
                lastDir = new QTreeWidgetItem(tree_, cols);
            }
            lastDir->setData(0, Qt::UserRole, path);
            continue;
        }

        m = fileRe.match(line);
        if (m.hasMatch()) {
            const QString path = m.captured(1);
            const QString size = m.captured(2);
            const int slash = path.lastIndexOf('/');
            const QString name = slash >= 0 ? path.mid(slash + 1) : path;
            QTreeWidgetItem *dir = lastDir;
            QStringList cols = {name, size};
            if (dir == nullptr) {
                const QStringList rootCols = {"(未分组)", ""};
                dir = new QTreeWidgetItem(tree_, rootCols);
            }
            QTreeWidgetItem *leaf = new QTreeWidgetItem(dir, cols);
            leaf->setData(0, Qt::UserRole, path);
            leaf->setFlags(leaf->flags() | Qt::ItemIsUserCheckable);
            leaf->setCheckState(0, Qt::Unchecked);
        }
    }

    tree_->expandAll();
    int fileCount = 0;
    for (int t = 0; t < tree_->topLevelItemCount(); ++t) {
        fileCount += tree_->topLevelItem(t)->childCount();
    }
    addOpLog(QString("文件列表已刷新: %1 个目录, %2 个文件")
             .arg(tree_->topLevelItemCount()).arg(fileCount));
}

void MainWindow::onClearSelection()
{
    for (int t = 0; t < tree_->topLevelItemCount(); ++t) {
        QTreeWidgetItem *top = tree_->topLevelItem(t);
        for (int i = 0; i < top->childCount(); ++i) {
            top->child(i)->setCheckState(0, Qt::Unchecked);
        }
    }
}

QString MainWindow::connString() const
{
    return QString("%1:%2").arg(hostEdit_->text().trimmed(),
                                mcumgrPortEdit_->text().trimmed());
}

QString MainWindow::localFilePath(const QString &remotePath) const
{
    QString rel = remotePath;
    const QString mount = "/SD:";
    if (rel.startsWith(mount)) {
        rel = rel.mid(mount.length());
    }
    return localDirEdit_->text() + rel;
}

void MainWindow::collectLeaves(const QList<QTreeWidgetItem *> &parents,
                               bool checkedOnly,
                               QList<QTreeWidgetItem *> &out) const
{
    for (QTreeWidgetItem *top : parents) {
        for (int i = 0; i < top->childCount(); ++i) {
            QTreeWidgetItem *leaf = top->child(i);
            if (!checkedOnly || leaf->checkState(0) == Qt::Checked) {
                out.append(leaf);
            }
        }
    }
}

void MainWindow::onDownloadSelected()
{
    QList<QTreeWidgetItem *> leaves;
    QList<QTreeWidgetItem *> tops;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        tops.append(tree_->topLevelItem(i));
    }
    collectLeaves(tops, true, leaves);
    if (leaves.isEmpty()) {
        QMessageBox::information(this, "下载", "请先勾选要下载的文件");
        return;
    }
    queueDownloads(leaves);
}

void MainWindow::onDownloadAll()
{
    QList<QTreeWidgetItem *> leaves;
    QList<QTreeWidgetItem *> tops;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        tops.append(tree_->topLevelItem(i));
    }
    collectLeaves(tops, false, leaves);
    if (leaves.isEmpty()) {
        QMessageBox::information(this, "下载", "当前没有可下载的文件");
        return;
    }
    queueDownloads(leaves);
}

void MainWindow::onDownloadItem(QTreeWidgetItem *item, int column)
{
    Q_UNUSED(column);
    if (item == nullptr || item->childCount() != 0) {
        return;
    }
    const QString path = item->data(0, Qt::UserRole).toString();
    if (path.isEmpty()) {
        return;
    }
    QList<QTreeWidgetItem *> leaves{item};
    queueDownloads(leaves);
}

void MainWindow::queueDownloads(const QList<QTreeWidgetItem *> &leaves)
{
    if (leaves.isEmpty()) {
        return;
    }

    downloadQueue_.clear();
    completed_ = 0;
    currentAttempts_ = 0;
    stopRequested_ = false;
    progress_->setValue(0);
    for (QTreeWidgetItem *leaf : leaves) {
        downloadQueue_.append(qMakePair(leaf->data(0, Qt::UserRole).toString(),
                                        localFilePath(leaf->data(0, Qt::UserRole).toString())));
    }

    /* 下载前先让设备把 RAM 队列排空到 SD，减少下载期间与 writer 抢 SD。 */
    syncThenDownload_ = true;
    if (telnet_->isConnected()) {
        sendShell("olog sync");
    } else {
        syncThenDownload_ = false;
        startNextDownload();
    }
}

void MainWindow::startNextDownload()
{
    if (downloading_ || waitingBetween_) {
        return;
    }
    if (downloadQueue_.isEmpty()) {
        progress_->setRange(0, 1);
        progress_->setValue(1);
        addOpLog("下载队列已全部完成");
        return;
    }

    const QPair<QString, QString> job = downloadQueue_.takeFirst();
    const QString remote = job.first;
    const QString local = job.second;

    QFileInfo info(local);
    QDir().mkpath(info.absolutePath());

    const QStringList args = {
        "--conntype", "udp",
        "--connstring", connString(),
        "fs", "download",
        remote,
        local
    };

    addOpLog(QString("开始下载 [%1/%2]: %3")
             .arg(completed_ + 1)
             .arg(completed_ + downloadQueue_.size() + 1)
             .arg(remote));
    currentRemote_ = remote;
    currentLocal_ = local;
    progress_->setRange(0, completed_ + downloadQueue_.size() + 1);
    progress_->setValue(completed_);
    downloading_ = true;
    downloader_->run(mcumgrPathEdit_->text().trimmed(), args);
}

void MainWindow::onDownloadFinished(int exitCode, const QString &stdoutText,
                                    const QString &stderrText)
{
    downloading_ = false;
    const bool serverError = stdoutText.contains("Error:") ||
                             stderrText.contains("Error:");
    const bool ok = (exitCode == 0) && !serverError;

    if (!ok && currentAttempts_ < 3 && !stopRequested_) {
        ++currentAttempts_;
        const int retryBase = retryBaseDelaySpin_->value();
        const int retryDelayMs = retryBase *
                                 (currentAttempts_ == 1 ? 1 : 2);
        addOpLog(QString("下载失败 (%1)，%2 秒后自动重试 (第 %3 次)...")
                 .arg(currentRemote_)
                 .arg(retryDelayMs / 1000.0)
                 .arg(currentAttempts_));
        QFile::remove(currentLocal_); /* 删除半截文件，避免下次读到残缺内容 */
        downloadQueue_.prepend(qMakePair(currentRemote_, currentLocal_));
        QTimer::singleShot(retryDelayMs, this, [this]() {
            startNextDownload();
        });
        return;
    }

    ++completed_;
    progress_->setValue(completed_);

    if (ok) {
        addOpLog(QString("下载完成 (%1): %2 -> %3")
                 .arg(completed_)
                 .arg(currentRemote_, currentLocal_));
        quint64 maxBytes = 0;
        const QStringList lines = stdoutText.split('\n');
        for (const QString &line : lines) {
            const QString t = line.trimmed();
            if (!allDigits(t)) {
                continue;
            }
            bool ok = false;
            const quint64 n = t.toULongLong(&ok);
            if (ok && n > maxBytes) {
                maxBytes = n;
            }
        }
        if (maxBytes > 0) {
            addOpLog(QString("  mcumgr 合计: %1 字节").arg(maxBytes));
        }
    } else {
        addOpLog(QString("%1 (exit=%2): %3")
                 .arg(stopRequested_ ? "下载已手动停止" : "下载失败")
                 .arg(exitCode)
                 .arg(stderrText.trimmed()));
        QFile::remove(currentLocal_);
    }

    stopRequested_ = false;
    if (downloadQueue_.isEmpty()) {
        startNextDownload();
        return;
    }
    /* 文件之间留出间隔，避免设备端 SD/FAT 在短时间内被持续读写。 */
    waitingBetween_ = true;
    const int gapMs = interFileDelaySpin_->value();
    QTimer::singleShot(gapMs, this, [this]() {
        waitingBetween_ = false;
        startNextDownload();
    });
}

void MainWindow::onProgressLine(const QString &line)
{
    if (!allDigits(line.trimmed())) {
        addOpLog("  mcumgr: " + line.trimmed());
    }
}

void MainWindow::onStopDownload()
{
    if (downloader_->isRunning()) {
        stopRequested_ = true;
        downloadQueue_.clear();
        addOpLog("正在停止当前 mcumgr 下载...");
        downloader_->stop();
        return;
    }
    if (syncThenDownload_) {
        syncThenDownload_ = false;
        downloadQueue_.clear();
        addOpLog("已停止下载，剩余队列已取消");
        return;
    }
    if (waitingBetween_) {
        waitingBetween_ = false;
        downloadQueue_.clear();
        syncThenDownload_ = false;
        addOpLog("已停止下载，剩余队列已取消");
        return;
    }
    addOpLog("当前没有正在执行的下载");
}

void MainWindow::onClearConsole()
{
    console_->clear();
}

void MainWindow::onDeleteSelectedFiles()
{
    QList<QTreeWidgetItem *> leaves;
    QList<QTreeWidgetItem *> tops;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        tops.append(tree_->topLevelItem(i));
    }
    collectLeaves(tops, true, leaves);
    if (leaves.isEmpty()) {
        QMessageBox::information(this, "删除文件", "请先勾选要删除的文件");
        return;
    }

    const QString first = leaves.first()->data(0, Qt::UserRole).toString();
    const auto answer = QMessageBox::question(
        this, "删除文件",
        QString("确定删除设备上勾选的 %1 个日志文件？\n（例如：%2）")
            .arg(leaves.size()).arg(first),
        QMessageBox::Yes | QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    for (QTreeWidgetItem *leaf : leaves) {
        const QString path = leaf->data(0, Qt::UserRole).toString();
        if (!path.isEmpty()) {
            shellQueue_.append(QString("olog rm %1").arg(path));
        }
    }
    addOpLog(QString("已加入 %1 条删除命令").arg(shellQueue_.size()));
    shellSendNext();
}

void MainWindow::onCopyPath()
{
    QTreeWidgetItem *item = tree_->currentItem();
    if (item == nullptr) {
        return;
    }
    const QString path = item->data(0, Qt::UserRole).toString();
    if (!path.isEmpty()) {
        QApplication::clipboard()->setText(path);
        statusBar()->showMessage("已复制: " + path, 3000);
    }
}

void MainWindow::onDeleteFile()
{
    QTreeWidgetItem *item = tree_->currentItem();
    if (item == nullptr) {
        return;
    }
    const QString path = item->data(0, Qt::UserRole).toString();
    if (path.isEmpty()) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, "删除文件",
        QString("确定要删除设备上的该日志文件吗？\n%1").arg(path),
        QMessageBox::Yes | QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }
    addOpLog("发送删除命令: " + path);
    sendShell(QString("olog rm %1").arg(path));
}

void MainWindow::onDeleteDateDir()
{
    QTreeWidgetItem *item = tree_->currentItem();
    if (item == nullptr || item->childCount() == 0) {
        return;
    }
    const QString name = item->text(0);
    if (!name.contains('-')) {
        addOpLog(QString("目录 %1 不是日期目录，无法用 olog cleanup 删除")
                 .arg(name));
        return;
    }
    sendShell(QString("olog cleanup %1").arg(name));
}

void MainWindow::addOpLog(const QString &text)
{
    opLog_->appendPlainText(QString("[%1] %2")
                            .arg(QTime::currentTime().toString("HH:mm:ss"),
                                 text));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    QSettings settings;
    settings.setValue("geometry", saveGeometry());
    settings.setValue("host", hostEdit_->text());
    settings.setValue("shell_port", shellPortEdit_->text());
    settings.setValue("mcumgr_port", mcumgrPortEdit_->text());
    settings.setValue("mcumgr_path", mcumgrPathEdit_->text());
    settings.setValue("local_dir", localDirEdit_->text());
    settings.setValue("inter_file_delay", interFileDelaySpin_->value());
    settings.setValue("retry_base_delay", retryBaseDelaySpin_->value());
    event->accept();
}
