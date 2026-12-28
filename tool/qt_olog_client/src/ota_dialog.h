#ifndef OTA_DIALOG_H
#define OTA_DIALOG_H

#include <QDialog>

class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class McumgrDownloader;

/* OTA operations over mcumgr UDP: upload -> image list -> image test ->
 * reset (matching tool/zephyr-dev-workflow ota.ps1), plus image list,
 * confirm active image and reset. */
class OtaDialog : public QDialog
{
    Q_OBJECT
public:
    explicit OtaDialog(QWidget *parent = nullptr);

private slots:
    void browseImage();
    void browseMcumgr();
    void startOta();
    void listImages();
    void confirmActive();
    void resetDevice();
    void stopRun();
    void onFinished(int exitCode, const QString &stdoutText,
                    const QString &stderrText);
    void onProgressLine(const QString &line);

private:
    enum Step {
        StepIdle,
        StepUpload,
        StepListAfterUpload,
        StepTest,
        StepResetAfterOta,
        StepListForConfirm,
        StepConfirm
    };

    void runMcumgr(const QStringList &args);
    QStringList baseArgs() const;
    void appendLog(const QString &text);
    bool parseSlotHash(const QString &output, int slot, QString *hash) const;

    QLineEdit *hostEdit_;
    QLineEdit *portEdit_;
    QLineEdit *mcumgrPathEdit_;
    QLineEdit *imageEdit_;
    QPlainTextEdit *log_;
    McumgrDownloader *runner_;
    Step step_ = StepIdle;
};

#endif /* OTA_DIALOG_H */
