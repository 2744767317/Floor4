#include "hdcbct.h"
#include <QtWidgets/QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <cstdio>
#include <cstdlib>
#include <iostream>

static QFile s_applicationLogFile;
static QMutex s_applicationLogMutex;


void logMessageHandler(QtMsgType type, const QMessageLogContext& context, const QString& msg)
{
    QByteArray txt = qFormatLogMessage(type, context, msg).toLocal8Bit();

    QMutexLocker locker(&s_applicationLogMutex);
    if (s_applicationLogFile.isOpen())
    {
        s_applicationLogFile.write(txt);
        s_applicationLogFile.write("\r\n");
        s_applicationLogFile.flush();
    }

    FILE* stream = (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg) ? stderr : stdout;
    fwrite(txt.constData(), sizeof(txt[0]), static_cast<size_t>(txt.size()), stream);
    fputc('\n', stream);
    fflush(stream);

    if (type == QtFatalMsg)
        std::abort();
}


int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    qSetMessagePattern("%{time yyyy-MM-dd hh:mm:ss.zzz} [%{type}] %{category}: %{message} (%{file}:%{line})");
    const QString logPath = QDir(QCoreApplication::applicationDirPath()).filePath("Qlog.txt");
    s_applicationLogFile.setFileName(logPath);
    if (!s_applicationLogFile.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        std::fprintf(stderr, "Cannot open application log file '%s': %s\n",
            qPrintable(logPath), qPrintable(s_applicationLogFile.errorString()));

    qInstallMessageHandler(logMessageHandler);
    qInfo("=== HDCBCT started ===");
    qInfo("Application log file: %s", qPrintable(logPath));
    HDCBCT window;
    window.showMaximized();
    return app.exec();
}
