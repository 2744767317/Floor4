#include "filetools.h"


FileTool::FileTool(const char* path)
	: QDir(path)
{
	makeAbsolute();
}


std::vector<std::string> FileTool::ListDir()
{
	if (this->exists())
	{
		auto dirs = this->entryList(QDir::Dirs, QDir::Name);
		std::vector<std::string> ret;
		ret.reserve(dirs.size());
		for (auto start = dirs.begin(), end = dirs.end(); start != end; start++)
			ret.push_back(this->absoluteFilePath(*start).toStdString());
		return ret;
	}
}


std::vector<std::string> FileTool::ListFiles(const QString& suffix)
{
	if (this->exists())
	{
		auto files = this->entryList(QStringList() << suffix, QDir::Files, QDir::Name).toVector().toStdVector();
		std::vector<std::string> ret;
		ret.reserve(files.size());
		for (auto start = files.begin(), end = files.end(); start != end; start++)
			ret.push_back(this->absoluteFilePath(*start).toStdString());
		return ret;
	}
}

QFileInfo FileTool::GetFileInfo(const QString& file_name)
{
	if (file_name.isEmpty())
		return QFileInfo(this->absolutePath());
	else
		return QFileInfo(this->absoluteFilePath(file_name));
}
