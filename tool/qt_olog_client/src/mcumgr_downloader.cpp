#include "mcumgr_downloader.h"

#include <QStringList>

McumgrDownloader::McumgrDownloader(QObject *parent)
    : QObject(parent)
{
    process_ = new QProcess(this);
    connect(process_,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &McumgrDownloader::onProcessFinished);
    connect(process_, &QProcess::errorOccurred,
            this, &McumgrDownloader::onProcessError);
    connect(process_, &QProcess::readyReadStandardOutput,
            this, &McumgrDownloader::onStdout);
    connect(process_, &QProcess::readyReadStandardError,
            this, &McumgrDownloader::onStderr);
}

void McumgrDownloader::run(const QString &executable,
                           const QStringList &arguments)
{
    stdout_.clear();
    stderr_.clear();
    pendingLine_.clear();
    done_ = false;
    process_->start(executable, arguments);
}

void McumgrDownloader::stop()
{
    if (isRunning()) {
        process_->kill();
    }
}

bool McumgrDownloader::isRunning() const
{
    return process_->state() != QProcess::NotRunning;
}

void McumgrDownloader::onProcessFinished(int exitCode,
                                         QProcess::ExitStatus exitStatus)
{
    Q_UNUSED(exitStatus);
    if (done_) {
        return;
    }
    done_ = true;
    if (!pendingLine_.isEmpty()) {
        const QString rest = QString::fromLocal8Bit(pendingLine_).trimmed();
        pendingLine_.clear();
        if (!rest.isEmpty()) {
            emit progressLine(rest);
        }
    }
    QString out = QString::fromLocal8Bit(stdout_);
    QString err = QString::fromLocal8Bit(stderr_);
    emit finished(exitCode, out, err);
}

void McumgrDownloader::onProcessError(QProcess::ProcessError error)
{
    if (done_) {
        return;
    }
    done_ = true;
    emit finished(-1, QString(), process_->errorString());
    Q_UNUSED(error);
}

void McumgrDownloader::onStdout()
{
    QByteArray chunk = process_->readAllStandardOutput();
    stdout_.append(chunk);
    pendingLine_.append(chunk);

    int idx;
    while ((idx = pendingLine_.indexOf('\n')) >= 0) {
        const QByteArray raw = pendingLine_.left(idx);
        pendingLine_.remove(0, idx + 1);
        const QString line = QString::fromLocal8Bit(raw).trimmed();
        if (!line.isEmpty()) {
            emit progressLine(line);
        }
    }
}

void McumgrDownloader::onStderr()
{
    stderr_.append(process_->readAllStandardError());
}
