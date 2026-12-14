#include "subthread.h"

SubThread::SubThread()
{}

SubThread::~SubThread()
{
	subthread.quit(); subthread.wait();
}

void SubThread::StartThread()
{
	subthread.start();
}
