#ifndef MCUMGR_DOWNLOADER_H
#define MCUMGR_DOWNLOADER_H

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

/* Thin wrapper that runs one `mcumgr` CLI command and reports the result.
 * The caller keeps a queue of downloads and starts the next one after this
 * object emits finished(). mcumgr must be installed/available on PATH or
 * configured in the UI.
 */
class McumgrDownloader : public QObject
{
    Q_OBJECT
public:
    explicit McumgrDownloader(QObject *parent = nullptr);

    void run(const QString &executable, const QStringList &arguments);
    void stop();
    bool isRunning() const;

signals:
    void finished(int exitCode, const QString &stdoutText,
                  const QString &stderrText);
    void progressLine(const QString &line);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);
    void onStdout();
    void onStderr();

private:
    QProcess *process_;
    QByteArray stdout_;
    QByteArray stderr_;
    QByteArray pendingLine_;
    bool done_ = false;
};

#endif /* MCUMGR_DOWNLOADER_H */
