#pragma once
#include <QThread>

class SubThread
{
public:
	SubThread();
	virtual ~SubThread();
	virtual void Initialize(QString) {};
	virtual void Destroy() {};
	virtual void MoveToThread() {};
	void StartThread();
	QThread subthread;
};

