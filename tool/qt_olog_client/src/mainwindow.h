#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QList>
#include <QPair>
#include <QStringList>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;
class QCloseEvent;

class TelnetClient;
class McumgrDownloader;

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onToggleConnection();
    void onCommandOutput(const QString &text, bool timedOut);
    void onStatusCommand();
    void onListCommand();
    void onCleanupCommand();
    void onSendCustomCommand();
    void onSelectLocalDir();
    void onSelectMcumgr();
    void onDownloadSelected();
    void onDownloadAll();
    void onDownloadItem(QTreeWidgetItem *item, int column);
    void onClearSelection();
    void onDeleteSelectedFiles();
    void onDownloadFinished(int exitCode, const QString &stdoutText,
                            const QString &stderrText);
    void onProgressLine(const QString &line);
    void onStopDownload();
    void onClearConsole();
    void onCopyPath();
    void onDeleteFile();
    void onDeleteDateDir();

private:
    void buildUi();
    void sendShell(const QString &command);
    void shellSendNext();
    void queueDownloads(const QList<QTreeWidgetItem *> &leaves);
    void parseFileList(const QString &output);
    void addOpLog(const QString &text);
    void startNextDownload();
    void collectLeaves(const QList<QTreeWidgetItem *> &parents,
                       bool checkedOnly,
                       QList<QTreeWidgetItem *> &out) const;
    QString connString() const;
    QString localFilePath(const QString &remotePath) const;

    TelnetClient *telnet_;
    McumgrDownloader *downloader_;

    QLineEdit *hostEdit_;
    QLineEdit *shellPortEdit_;
    QLineEdit *mcumgrPortEdit_;
    QLineEdit *mcumgrPathEdit_;
    QLineEdit *localDirEdit_;
    QLineEdit *dateEdit_;
    QLineEdit *commandEdit_;
    QPushButton *connectButton_;
    QPushButton *stopDownloadButton_;
    QSpinBox *interFileDelaySpin_;
    QSpinBox *retryBaseDelaySpin_;
    QLabel *connLabel_;
    QTreeWidget *tree_;
    QPlainTextEdit *console_;
    QPlainTextEdit *opLog_;
    QProgressBar *progress_;

    QList<QPair<QString, QString> > downloadQueue_; /* remote, local */
    bool downloading_ = false;
    bool waitingBetween_ = false;
    bool syncThenDownload_ = false;
    bool stopRequested_ = false;
    int completed_ = 0;
    int currentAttempts_ = 0;
    bool listRefreshPending_ = false;
    QString currentRemote_;
    QString currentLocal_;
    QStringList shellQueue_;
    QString lastShellCommand_;
    bool shellBusy_ = false;
};

#endif /* MAINWINDOW_H */
