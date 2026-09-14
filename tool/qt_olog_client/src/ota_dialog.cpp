#include "ota_dialog.h"

#include "mcumgr_downloader.h"

#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QLabel>

OtaDialog::OtaDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle("OTA 固件管理 (mcumgr UDP)");
    resize(860, 560);

    runner_ = new McumgrDownloader(this);
    connect(runner_, &McumgrDownloader::finished,
            this, &OtaDialog::onFinished);
    connect(runner_, &McumgrDownloader::progressLine,
            this, &OtaDialog::onProgressLine);

    QVBoxLayout *root = new QVBoxLayout(this);
    QGridLayout *grid = new QGridLayout;

    hostEdit_ = new QLineEdit("192.168.61.36", this);
    portEdit_ = new QLineEdit("1337", this);
    mcumgrPathEdit_ = new QLineEdit("mcumgr", this);
    imageEdit_ = new QLineEdit(this);
    imageEdit_->setPlaceholderText("签名的固件文件（.bin/.hex）");

    QPushButton *browseMcumgr = new QPushButton("选择 mcumgr...", this);
    QPushButton *browseImg = new QPushButton("选择固件...", this);

    grid->addWidget(new QLabel("设备 IP:"), 0, 0);
    grid->addWidget(hostEdit_, 0, 1);
    grid->addWidget(new QLabel("mcumgr UDP 端口:"), 0, 2);
    grid->addWidget(portEdit_, 0, 3);

    grid->addWidget(new QLabel("mcumgr 程序:"), 1, 0);
    grid->addWidget(mcumgrPathEdit_, 1, 1);
    grid->addWidget(browseMcumgr, 1, 2);

    grid->addWidget(new QLabel("固件文件:"), 2, 0);
    grid->addWidget(imageEdit_, 2, 1);
    grid->addWidget(browseImg, 2, 2);
    grid->setColumnStretch(1, 1);
    root->addLayout(grid);

    QHBoxLayout *buttons = new QHBoxLayout;
    QPushButton *ota = new QPushButton("上传并OTA(自动test+reset)", this);
    QPushButton *list = new QPushButton("固件列表", this);
    QPushButton *confirm = new QPushButton("确认当前固件 (image confirm)", this);
    QPushButton *reset = new QPushButton("设备复位", this);
    QPushButton *stop = new QPushButton("停止", this);
    buttons->addWidget(ota);
    buttons->addWidget(list);
    buttons->addWidget(confirm);
    buttons->addWidget(reset);
    buttons->addWidget(stop);
    root->addLayout(buttons);

    log_ = new QPlainTextEdit(this);
    log_->setReadOnly(true);
    log_->setPlaceholderText("OTA 输出...");
    root->addWidget(log_, 1);

    connect(browseImg, &QPushButton::clicked,
            this, &OtaDialog::browseImage);
    connect(browseMcumgr, &QPushButton::clicked,
            this, &OtaDialog::browseMcumgr);
    connect(ota, &QPushButton::clicked, this, &OtaDialog::startOta);
    connect(list, &QPushButton::clicked, this, &OtaDialog::listImages);
    connect(confirm, &QPushButton::clicked, this, &OtaDialog::confirmActive);
    connect(reset, &QPushButton::clicked, this, &OtaDialog::resetDevice);
    connect(stop, &QPushButton::clicked, this, &OtaDialog::stopRun);
}

void OtaDialog::browseImage()
{
    const QString file = QFileDialog::getOpenFileName(
        this, "选择固件", QString(),
        "固件文件 (*.bin *.hex);;所有文件 (*)");
    if (!file.isEmpty()) {
        imageEdit_->setText(file);
    }
}

void OtaDialog::browseMcumgr()
{
    const QString file = QFileDialog::getOpenFileName(
        this, "选择 mcumgr", mcumgrPathEdit_->text());
    if (!file.isEmpty()) {
        mcumgrPathEdit_->setText(file);
    }
}

void OtaDialog::runMcumgr(const QStringList &args)
{
    appendLog("> mcumgr " + args.join(' '));
    runner_->run(mcumgrPathEdit_->text().trimmed(), args);
}

QStringList OtaDialog::baseArgs() const
{
    return {
        "--conntype", "udp",
        "--connstring",
        QString("%1:%2").arg(hostEdit_->text().trimmed(),
                             portEdit_->text().trimmed())
    };
}

void OtaDialog::startOta()
{
    const QString image = imageEdit_->text().trimmed();
    if (image.isEmpty()) {
        appendLog("请先选择固件文件");
        return;
    }
    step_ = StepUpload;
    runMcumgr(baseArgs() << "image" << "upload" << image);
}

void OtaDialog::listImages()
{
    step_ = StepIdle;
    runMcumgr(baseArgs() << "image" << "list");
}

void OtaDialog::confirmActive()
{
    step_ = StepListForConfirm;
    runMcumgr(baseArgs() << "image" << "list");
}

void OtaDialog::resetDevice()
{
    step_ = StepIdle;
    runMcumgr(baseArgs() << "reset");
}

void OtaDialog::stopRun()
{
    if (runner_->isRunning()) {
        runner_->stop();
        step_ = StepIdle;
        appendLog("已停止 OTA 操作");
    }
}

bool OtaDialog::parseSlotHash(const QString &output, int slot,
                              QString *hash) const
{
    static const QRegularExpression hashRe(
        "hash[:=]\\s*([0-9a-fA-F]{64})");
    bool inSlot = false;
    const QStringList lines = output.split('\n');
    for (const QString &line : lines) {
        const QString t = line.trimmed();
        if (t.contains(QString("slot=%1").arg(slot))) {
            inSlot = true;
        } else if (t.contains("slot=") && !t.contains(QString("slot=%1").arg(slot))) {
            inSlot = false;
        }
        if (inSlot) {
            const QRegularExpressionMatch m = hashRe.match(t);
            if (m.hasMatch()) {
                *hash = m.captured(1);
                return true;
            }
        }
    }
    return false;
}

void OtaDialog::onFinished(int exitCode, const QString &stdoutText,
                           const QString &stderrText)
{
    if (!stderrText.trimmed().isEmpty()) {
        appendLog("STDERR: " + stderrText.trimmed());
    }

    const bool ok = (exitCode == 0) &&
                    !stdoutText.contains("Error:") &&
                    !stderrText.contains("Error:");
    if (!ok) {
        appendLog(QString("操作失败 (exit=%1)，流程已停止").arg(exitCode));
        step_ = StepIdle;
        return;
    }

    switch (step_) {
    case StepUpload:
        appendLog("上传完成，读取 slot1 hash...");
        step_ = StepListAfterUpload;
        runMcumgr(baseArgs() << "image" << "list");
        break;
    case StepListAfterUpload: {
        QString hash;
        if (!parseSlotHash(stdoutText, 1, &hash)) {
            appendLog("未能在 image list 输出中找到 slot1 hash");
            step_ = StepIdle;
            break;
        }
        appendLog("将 slot1 标记为测试镜像: " + hash);
        step_ = StepTest;
        runMcumgr(baseArgs() << "image" << "test" << hash);
        break;
    }
    case StepTest:
        appendLog("镜像已标记 test，复位切换到新固件...");
        step_ = StepResetAfterOta;
        runMcumgr(baseArgs() << "reset");
        break;
    case StepResetAfterOta:
        appendLog("OTA 流程完成。设备启动后请验证并执行 image confirm。");
        step_ = StepIdle;
        break;
    case StepListForConfirm: {
        QString hash;
        if (!parseSlotHash(stdoutText, 0, &hash)) {
            appendLog("未能在 image list 输出中找到 active(slot0) hash");
            step_ = StepIdle;
            break;
        }
        appendLog("确认当前固件: " + hash);
        step_ = StepConfirm;
        runMcumgr(baseArgs() << "image" << "confirm" << hash);
        break;
    }
    case StepConfirm:
        appendLog("image confirm 完成");
        step_ = StepIdle;
        break;
    default:
        step_ = StepIdle;
        break;
    }
}

void OtaDialog::onProgressLine(const QString &line)
{
    if (!line.trimmed().isEmpty()) {
        appendLog("  " + line.trimmed());
    }
}

void OtaDialog::appendLog(const QString &text)
{
    if (!text.trimmed().isEmpty()) {
        log_->appendPlainText(text);
    }
}
