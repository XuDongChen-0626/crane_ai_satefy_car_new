#include "log_parser.h"

#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QTextStream>

bool OLogParser::parseFile(const QString &path, QVector<OLogRecord> &out,
                           QString *errorText)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorText != nullptr) {
            *errorText = file.errorString();
        }
        return false;
    }

    static const QRegularExpression lineRe(
        "^\\[(.*?)\\]\\s+<(inf|wrn|err|dbg)>\\s+\\[([^\\]]+)\\](.*)$");
    static const QRegularExpression uptimeRe(
        "^uptime\\s+(\\d+)\\s+ms$");

    QTextStream stream(&file);
    int lineNo = 0;
    while (!stream.atEnd()) {
        const QString raw = stream.readLine();
        ++lineNo;
        const QString line = raw.trimmed();
        if (line.isEmpty()) {
            continue;
        }

        const QRegularExpressionMatch m = lineRe.match(line);
        if (!m.hasMatch()) {
            continue; /* header/banner lines are not events */
        }

        OLogRecord rec;
        rec.time = m.captured(1).trimmed();
        rec.level = m.captured(2).toLower();
        rec.category = m.captured(3).trimmed().toLower();
        rec.message = m.captured(4).trimmed();

        const QRegularExpressionMatch u = uptimeRe.match(rec.time);
        if (u.hasMatch()) {
            rec.uptime = true;
            rec.sortMs = u.captured(1).toLongLong();
        } else {
            const QDateTime dt = QDateTime::fromString(rec.time, Qt::ISODate);
            if (dt.isValid()) {
                rec.sortMs = dt.toMSecsSinceEpoch();
            }
        }
        out.append(rec);
    }
    file.close();

    if (errorText != nullptr) {
        errorText->clear();
    }
    return true;
}
