#ifndef LOG_PARSER_H
#define LOG_PARSER_H

#include <QString>
#include <QVector>

struct OLogRecord {
    QString time;      /* original timestamp, e.g. ISO or "[uptime N ms]" */
    QString level;     /* inf / wrn / err / dbg */
    QString category;  /* system / power / network / ... */
    QString message;
    qint64  sortMs = 0;
    bool    uptime = false;
};

/* Parse one offline log file produced by offline_log_service. */
class OLogParser
{
public:
    static bool parseFile(const QString &path, QVector<OLogRecord> &out,
                          QString *errorText = nullptr);
};

#endif /* LOG_PARSER_H */
