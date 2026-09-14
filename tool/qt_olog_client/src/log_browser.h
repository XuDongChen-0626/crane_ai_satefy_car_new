#ifndef LOG_BROWSER_H
#define LOG_BROWSER_H

#include <QDialog>
#include <QVector>

#include "log_parser.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

/* Local offline-log browser:
 *   directory -> trusted/pending -> date -> category -> records (by time).
 */
class LogBrowserDialog : public QDialog
{
    Q_OBJECT
public:
    explicit LogBrowserDialog(QWidget *parent = nullptr);

private slots:
    void browseDirectory();
    void loadDirectory();
    void onClassChanged();
    void onDateChanged();
    void onCategoryChanged();

private:
    struct LogFile {
        QString path;
        QString kind;      /* "trusted" or "pending" */
        QString date;      /* YYYY-MM-DD or "(pending no date)" */
        QString name;
        QVector<OLogRecord> records;
    };

    void scanFiles(const QString &root);
    QString classifyDate(const QString &root, const QString &path) const;
    void rebuildFilters();
    void fillTable();

    QLineEdit *dirEdit_;
    QLabel *statusLabel_;
    QComboBox *classCombo_;
    QComboBox *dateCombo_;
    QComboBox *categoryCombo_;
    QTableWidget *table_;
    QVector<LogFile> files_;
};

#endif /* LOG_BROWSER_H */
