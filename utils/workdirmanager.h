#pragma once

#include <QList>
#include <QString>
#include <QMap>
#include <QSettings>
#include <QProcess>
#include "filetools.h"

struct ApplicationMode
{
	int Index;
	int AppMode;
	int ExpMode;
	int Binning;
	QString subset;
};

class WorkdirManager: public QObject
{
	Q_OBJECT

public:
	WorkdirManager(QString dir = "./work_dir");
	~WorkdirManager();

	void ParseApplicationModeInfo();
	int CheckWorkdir();
	void SetModeTable();

	QList<ApplicationMode> appmode_info;

private:
	friend class HDCBCT;
	FileTool workdir;
	
	QSettings* config_file = nullptr;
	QSettings* appmode_file = nullptr;
};

