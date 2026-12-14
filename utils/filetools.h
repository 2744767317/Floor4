#pragma once

#include <vector>

#include <QString>
#include <QDebug>
#include <QFile>
#include <QDir>
#include <QFileInfo>

class FileTool : public QDir
{
public:
	FileTool(const char* path);
	std::vector<std::string> ListDir();
	std::vector<std::string> ListFiles(const QString& suffix);
	QFileInfo GetFileInfo(const QString& file_name = "");
};
