#include "workdirmanager.h"
#include <QDebug>
#include <windows.h>

WorkdirManager::WorkdirManager(QString dir)
	: QObject(nullptr)
	, workdir(dir.toStdString().c_str())
{}

WorkdirManager::~WorkdirManager()
{
	delete config_file;
	delete appmode_file;
}

int WorkdirManager::CheckWorkdir()
{
	if (!workdir.exists("config.ini") || !workdir.exists("MammoApplicationMode.ini"))
		return -1;
	if (!workdir.exists("Correct"))
		workdir.mkdir("Correct");
	if (!workdir.exists("Others"))
		workdir.mkdir("Others");
	if (!workdir.exists("save"))
		workdir.mkdir("save");

	config_file = new QSettings(workdir.absolutePath() + QDir::separator() + "config.ini", QSettings::IniFormat);
	appmode_file = new QSettings(workdir.absolutePath() + QDir::separator() + "MammoApplicationMode.ini", QSettings::IniFormat);
	ParseApplicationModeInfo();

	return 0;
}


void WorkdirManager::ParseApplicationModeInfo()
{
	if (appmode_file)
	{
		ApplicationMode mode = { 0 };
		QStringList groups = appmode_file->childGroups();
		appmode_info.reserve(groups.size());
		for (int i = 0; i < groups.size(); i++)
		{
			mode.Index = i;
			QString group = QString("ApplicationMode") + QString::number(i + 1);
			appmode_file->beginGroup(group);
			mode.AppMode = appmode_file->value("AppMode").toInt();
			mode.ExpMode = appmode_file->value("ExpMode").toInt();
			mode.Binning = appmode_file->value("Binning").toInt();
			mode.subset = appmode_file->value("Subset").toString();
			appmode_file->endGroup();
			appmode_info.push_back(mode);
		}
	}
}


