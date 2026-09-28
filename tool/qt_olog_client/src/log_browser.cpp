#include "log_browser.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

LogBrowserDialog::LogBrowserDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle("离线日志解析浏览器");
    resize(1100, 650);

    QVBoxLayout *root = new QVBoxLayout(this);

    QHBoxLayout *top = new QHBoxLayout;
    top->addWidget(new QLabel("日志下载目录:"));
    dirEdit_ = new QLineEdit(this);
    dirEdit_->setPlaceholderText("例如 C:/Users/curry/olog_downloads");
    top->addWidget(dirEdit_, 1);
    QPushButton *browse = new QPushButton("浏览...", this);
    QPushButton *load = new QPushButton("解析目录", this);
    top->addWidget(browse);
    top->addWidget(load);
    root->addLayout(top);

    statusLabel_ = new QLabel("尚未解析", this);
    root->addWidget(statusLabel_);

    QHBoxLayout *filters = new QHBoxLayout;
    filters->addWidget(new QLabel("类别:"));
    classCombo_ = new QComboBox(this);
    classCombo_->addItem("有信任时间", "trusted");
    classCombo_->addItem("pending", "pending");
    filters->addWidget(classCombo_);
    filters->addWidget(new QLabel("日期:"));
    dateCombo_ = new QComboBox(this);
    filters->addWidget(dateCombo_, 1);
    filters->addWidget(new QLabel("内容类型:"));
    categoryCombo_ = new QComboBox(this);
    filters->addWidget(categoryCombo_);
    root->addLayout(filters);

    table_ = new QTableWidget(this);
    table_->setColumnCount(4);
    table_->setHorizontalHeaderLabels({"时间", "级别", "类型", "内容"});
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    root->addWidget(table_, 1);

    connect(browse, &QPushButton::clicked, this, &LogBrowserDialog::browseDirectory);
    connect(load, &QPushButton::clicked, this, &LogBrowserDialog::loadDirectory);
    connect(classCombo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &LogBrowserDialog::onClassChanged);
    connect(dateCombo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &LogBrowserDialog::onDateChanged);
    connect(categoryCombo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &LogBrowserDialog::onCategoryChanged);
}

void LogBrowserDialog::browseDirectory()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, "选择离线日志下载目录", dirEdit_->text());
    if (!dir.isEmpty()) {
        dirEdit_->setText(dir);
    }
}

QString LogBrowserDialog::classifyDate(const QString &root,
                                       const QString &path) const
{
    const QString rel = QDir(root).relativeFilePath(path);
    static const QRegularExpression dateRe("(\\d{4}-\\d{2}-\\d{2})");
    const QStringList parts = rel.split('/');
    for (const QString &part : parts) {
        const QRegularExpressionMatch m = dateRe.match(part);
        if (m.hasMatch()) {
            return m.captured(1);
        }
    }
    return QStringLiteral("(无日期)");
}

void LogBrowserDialog::scanFiles(const QString &root)
{
    files_.clear();

    QDirIterator it(root, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        if (info.suffix().compare("log", Qt::CaseInsensitive) != 0) {
            continue;
        }

        LogFile entry;
        entry.path = path;
        entry.name = info.fileName();
        entry.date = classifyDate(root, path);
        const bool inPendingDir = path.contains("/pending/");
        /* Pending files are named <variant>_pending_boot_<seq>.log, and a
         * file migrated out of the pending directory keeps that name, so
         * match the marker anywhere in the name. */
        const bool pendingName = entry.name.contains("pending_boot");
        entry.kind = (inPendingDir || pendingName) ? "pending" : "trusted";

        QString error;
        if (OLogParser::parseFile(path, entry.records, &error)) {
            files_.append(entry);
        }
    }
}

void LogBrowserDialog::loadDirectory()
{
    const QString dir = dirEdit_->text().trimmed();
    if (dir.isEmpty() || !QDir(dir).exists()) {
        statusLabel_->setText("目录不存在或为空");
        return;
    }

    scanFiles(dir);
    int total = 0;
    for (const LogFile &f : files_) {
        total += f.records.size();
    }
    statusLabel_->setText(QString("解析完成: %1 个文件, %2 条日志记录")
                          .arg(files_.size()).arg(total));
    rebuildFilters();
}

void LogBrowserDialog::rebuildFilters()
{
    const QString kind = classCombo_->currentData().toString();
    QStringList dates;
    for (const LogFile &f : files_) {
        if (f.kind != kind) {
            continue;
        }
        if (!dates.contains(f.date)) {
            dates.append(f.date);
        }
    }
    std::sort(dates.begin(), dates.end(),
              [](const QString &a, const QString &b) {
                  return a > b; /* newest first; "(无日期)" sorts last */
              });
    dateCombo_->clear();
    for (const QString &d : dates) {
        dateCombo_->addItem(d);
    }
    onDateChanged();
}

void LogBrowserDialog::onClassChanged()
{
    rebuildFilters();
}

void LogBrowserDialog::onDateChanged()
{
    const QString kind = classCombo_->currentData().toString();
    const QString date = dateCombo_->currentText();
    QStringList cats;
    for (const LogFile &f : files_) {
        if (f.kind != kind || f.date != date) {
            continue;
        }
        for (const OLogRecord &r : f.records) {
            if (!cats.contains(r.category)) {
                cats.append(r.category);
            }
        }
    }
    std::sort(cats.begin(), cats.end());
    categoryCombo_->clear();
    categoryCombo_->addItems(cats);
    onCategoryChanged();
}

void LogBrowserDialog::onCategoryChanged()
{
    fillTable();
}

void LogBrowserDialog::fillTable()
{
    const QString kind = classCombo_->currentData().toString();
    const QString date = dateCombo_->currentText();
    const QString cat = categoryCombo_->currentText();

    QVector<OLogRecord> rows;
    for (const LogFile &f : files_) {
        if (f.kind != kind || f.date != date) {
            continue;
        }
        for (const OLogRecord &r : f.records) {
            if (cat.isEmpty() || r.category == cat) {
                rows.append(r);
            }
        }
    }
    std::sort(rows.begin(), rows.end(),
              [](const OLogRecord &a, const OLogRecord &b) {
                  return a.sortMs < b.sortMs;
              });

    table_->setRowCount(rows.size());
    for (int i = 0; i < rows.size(); ++i) {
        const OLogRecord &r = rows.at(i);
        QString timeText = r.time;
        if (!r.uptime) {
            /* ISO "2026-09-09T14:22:12.345+08:00" ->
             * "2026-09-09 14:22:12.345" (keep the original local time). */
            if (timeText.length() >= 23 && timeText.at(10) == 'T') {
                timeText = timeText.left(23);
            }
            timeText.replace('T', ' ');
        }
        table_->setItem(i, 0, new QTableWidgetItem(timeText));
        table_->setItem(i, 1, new QTableWidgetItem(r.level.toUpper()));
        table_->setItem(i, 2, new QTableWidgetItem(r.category));
        table_->setItem(i, 3, new QTableWidgetItem(r.message));
    }
}
