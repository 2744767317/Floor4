
#include "motor.h"
#include <QDebug>


Motor::Motor(QObject *parent)
	: QObject(parent)
	, SubThread()
{}

Motor::~Motor()
{
	Destroy();
}

void Motor::SetIP(const QString & addr)
{
	ip = addr;
}

QString Motor::GetIP() const
{
	return ip;
}

void Motor::Initialize(QString addr)
{
	qInfo("[MOTOR][CONNECT] Connecting to controller at '%s'", qPrintable(addr));
	if (handle)
	{
		qWarning("[MOTOR][CONNECT] Existing controller handle found; closing it before reconnect");
		Destroy();
	}
	int ret = ZAux_OpenEth(addr.toLatin1().data(), &handle);
	if (ret)
	{
		handle = NULL;
		qCritical("[MOTOR][CONNECT] Ethernet open failed: address='%s' code=%d", qPrintable(addr), ret);
		emit MotorInitializedSignal(ret);
		return;
	}
	ip = addr;
	qInfo("[MOTOR][CONNECT] Ethernet connection opened to '%s'", qPrintable(ip));
	PrintControllerInfo();
	ret = SetRunType();
	if (ret)
	{
		qCritical("[MOTOR][CONNECT] Controller connected but motion configuration failed: code=%d; closing handle", ret);
		ZAux_Close(handle);
		handle = NULL;
		emit MotorInitializedSignal(ret);
		return;
	}
	pulse_control_timer = new QTimer;
	qInfo("[MOTOR][CONNECT] Controller initialization complete");
	emit MotorInitializedSignal(ret);
}

void Motor::Destroy()
{
	if (handle)
	{
		if (pulse_control_timer && pulse_control_timer->isActive())
		{
			qWarning("[MOTOR][SHUTDOWN] Stopping active X-ray pulse timer before closing controller");
			pulse_control_timer->stop();
			pulse_control_timer->disconnect();
		}
		qInfo("[MOTOR][SHUTDOWN] Requesting controller output 1 low and closing controller connection");
		const int outputRet = ZAux_Direct_SetOp(handle, 1, 0);
		if (outputRet)
			qWarning("[MOTOR][SHUTDOWN] Failed to set output 1 low: code=%d", outputRet);
		const int closeRet = ZAux_Close(handle);
		if (closeRet)
			qWarning("[MOTOR][SHUTDOWN] Controller close returned code=%d", closeRet);
		handle = NULL;
		if (pulse_control_timer)
		{
			pulse_control_timer->stop();
			delete pulse_control_timer;
			pulse_control_timer = nullptr;
		}
		units = 0;
		qInfo("[MOTOR][SHUTDOWN] Controller connection closed");
	}
}

void Motor::MoveToThread()
{
	this->moveToThread(&subthread);
}

// TODO
int Motor::SetRunType(int subdivision)
{
	double Units = (200. * subdivision * 6 / 7 * 756 / 720) / (360 * 180);
	this->units = Units;
	double speed = 180 * 2; // 2 deg/s
	double accel = speed * 10; // 100 deg/s2  0.1s 加速成功
	double decel = speed * 10; // 100 deg/s2  0.1s 减速为零
	double sramp = 20;

	if (!handle)
	{
		qCritical("[MOTOR][CONFIG] Cannot configure motion: controller handle is null");
		return -1;
	}
	qInfo("[MOTOR][CONFIG] Applying axis units/speed/acceleration settings (subdivision=%d)", subdivision);
	const struct { const char* name; int result; } operations[] = {
		{"rotation units", ZAux_Direct_SetUnits(handle, rotation_axis, Units)},
		{"rotation speed", ZAux_Direct_SetSpeed(handle, rotation_axis, speed)},
		{"rotation acceleration", ZAux_Direct_SetAccel(handle, rotation_axis, accel)},
		{"rotation deceleration", ZAux_Direct_SetDecel(handle, rotation_axis, decel)},
		{"rotation S-curve", ZAux_Direct_SetSramp(handle, rotation_axis, sramp)},
		{"translation units", ZAux_Direct_SetUnits(handle, translation_axis, 10)},
		{"translation speed", ZAux_Direct_SetSpeed(handle, translation_axis, 1000.000)},
		{"translation acceleration", ZAux_Direct_SetAccel(handle, translation_axis, 10000.000)},
		{"translation deceleration", ZAux_Direct_SetDecel(handle, translation_axis, 10000.000)},
		{"translation S-curve", ZAux_Direct_SetSramp(handle, translation_axis, 20)}
	};
	int firstError = 0;
	for (const auto& operation : operations)
	{
		if (operation.result)
		{
			qWarning("[MOTOR][CONFIG] Failed to set %s: code=%d", operation.name, operation.result);
			if (!firstError)
				firstError = operation.result;
		}
	}
	if (!firstError)
		qInfo("[MOTOR][CONFIG] Motion settings applied successfully");
	return firstError;
}

void Motor::PrintControllerInfo()
{
	char SoftTypes[20];
	char SoftVersions[20];
	char ControllerIDs[20];

	int ret = ZAux_GetControllerInfo(handle, SoftTypes, SoftVersions, ControllerIDs); //控制卡信息获取
	if (!ret)
		qInfo("[MOTOR][STATUS] Controller identity: type='%s' version='%s' id='%s'", SoftTypes, SoftVersions, ControllerIDs);
	else
		qWarning("[MOTOR][STATUS] Controller identity query failed: code=%d", ret);

	uint16 Max_VirtuAxises1;
	uint8 Max_motor1;
	uint8 Max_io1[4];
	ret = ZAux_GetSysSpecification(handle, &Max_VirtuAxises1, &Max_motor1, Max_io1); //获取控制卡最大规格数
	if (!ret)
	{
		qInfo("[MOTOR][STATUS] Controller capacity: virtual-axes=%u motor-axes=%u inputs=%u outputs=%u analog-inputs=%u analog-outputs=%u",
			static_cast<unsigned>(Max_VirtuAxises1), static_cast<unsigned>(Max_motor1),
			static_cast<unsigned>(Max_io1[0]), static_cast<unsigned>(Max_io1[1]),
			static_cast<unsigned>(Max_io1[2]), static_cast<unsigned>(Max_io1[3]));
	}
	else
		qWarning("[MOTOR][STATUS] Controller capacity query failed: code=%d", ret);
}

void Motor::WaitForStop()
{
	float IDLE;
	while (1)//等待轴 0 运动完成
	{
		QThread::msleep(100);
		ZAux_Direct_GetParam(handle, "IDLE", rotation_axis, &IDLE);
		if (IDLE < 0)
		{
			qInfo("Rotate done!");
			break;
		}
	}
}

void Motor::SetSpeed(double speed)
{
	ZAux_Direct_SetSpeed(handle, rotation_axis, speed);
}

int Motor::Rotate(int direction)
{
	qInfo("[MOTOR][ROTATE] Continuous motion request: direction=%d", direction);
	int ret;
	if (direction)
		ret = ZAux_Direct_Single_Vmove(handle, rotation_axis, direction);
	else
		ret = ZAux_Direct_Single_Cancel(handle, rotation_axis, 2);
	if (ret)
		qWarning("[MOTOR][ROTATE] Continuous motion command failed: code=%d", ret);
	else
		qInfo("[MOTOR][ROTATE] Continuous motion command accepted");
	return ret;
}

int Motor::Rotate(double distance)
{ 
	qInfo("[MOTOR][ROTATE] Single rotation request: distance=%.6f degrees", distance * 180.);
	int ret = ZAux_Direct_Single_Move(handle, rotation_axis, distance * 180.);
	if (ret)
	{
		qWarning("[MOTOR][ROTATE] Single move command failed before motion wait: code=%d", ret);
		return ret;
	}
	WaitForStop();
	qInfo("[MOTOR][ROTATE] Single move completed");
	return ret;
}

void Motor::RotateAcq(double distance)
{
	if (!Rotate(distance))
	{
		qInfo("[MOTOR][ROTATE] Acquisition rotation complete; signaling detector sequence");
		SetEvent(s_hRotateEvent);
	}
	else {
		qCritical("[MOTOR][ROTATE] Acquisition rotation failed; detector wait will time out");
	}
}

int Motor::Translate(int direction)
{
	int ret;
	//if (direction)
	//	ret = ZAux_Direct_Single_Vmove(handle, translation_axis, direction);
	//else
	//	ret = ZAux_Direct_Single_Cancel(handle, translation_axis, 2);
	//ret = ZAux_Direct_Single_Vmove(handle, translation_axis, -1);
	//Sleep(5000);
	//ret = ZAux_Direct_Single_Cancel(handle, translation_axis, 2);
	ret = ZAux_Direct_Single_Move(handle, translation_axis, float(direction)*1000.0f/24.1);
	
	return ret;
}

void Motor::Pulse(int exp_time)
{
	if (!handle || exp_time <= 0 || !pulse_control_timer)
	{
		qCritical("[MOTOR][XRAY-PULSE] Pulse rejected: handle=%d duration=%d ms timer=%d",
			handle != NULL, exp_time, pulse_control_timer != nullptr);
		return;
	}
	if (pulse_control_timer->isActive())
	{
		qCritical("[MOTOR][XRAY-PULSE] Pulse rejected: previous output pulse is still active");
		return;
	}
	qInfo("[MOTOR][XRAY-PULSE] Starting controller output-1 pulse for %d ms", exp_time);
	connect(pulse_control_timer, &QTimer::timeout, [this] {
		qInfo("[MOTOR][XRAY-PULSE] Pulse timer elapsed; requesting controller output 1 low");
		const int ret = ZAux_Direct_SetOp(handle, 1, 0);
		if (ret)
			qCritical("[MOTOR][XRAY-PULSE] Failed to lower output 1 at pulse end: code=%d", ret);
		else
			qInfo("[MOTOR][XRAY-PULSE] Controller accepted output-1-low command");
		pulse_control_timer->stop();
		pulse_control_timer->disconnect();
		qInfo("[MOTOR][XRAY-PULSE] Requesting X-ray source output OFF");
		emit XRayOffSignal();
	});
	uint32 level;
	const int getRet = ZAux_Direct_GetOp(handle, 1, &level);
	if (getRet)
	{
		qCritical("[MOTOR][XRAY-PULSE] Could not read controller output 1 state: code=%d; pulse not issued", getRet);
		pulse_control_timer->disconnect();
		return;
	}
	qInfo("[MOTOR][XRAY-PULSE] Controller output 1 prior-state=%u", level);
	if (level)
	{
		const int lowRet = ZAux_Direct_SetOp(handle, 1, 0);
		if (lowRet)
		{
			qCritical("[MOTOR][XRAY-PULSE] Could not lower output 1 before pulse: code=%d", lowRet);
			pulse_control_timer->disconnect();
			emit XRayOffSignal();
			return;
		}
	}
	const int highRet = ZAux_Direct_SetOp(handle, 1, 1);
	if (highRet)
	{
		qCritical("[MOTOR][XRAY-PULSE] Failed to raise output 1: code=%d; source pulse not confirmed", highRet);
		pulse_control_timer->disconnect();
		emit XRayOffSignal();
		return;
	}
	qInfo("[MOTOR][XRAY-PULSE] Controller accepted output-1-high command; starting pulse timer");
	pulse_control_timer->start(exp_time);
}

void Motor::StopPulse()
{
	if (!handle)
	{
		qCritical("[MOTOR][XRAY-PULSE] Cannot force controller output 1 low: controller is disconnected");
		return;
	}
	const bool pulseWasActive = pulse_control_timer && pulse_control_timer->isActive();
	if (pulse_control_timer)
	{
		pulse_control_timer->stop();
		pulse_control_timer->disconnect();
	}
	qWarning("[MOTOR][XRAY-PULSE] Stop requested (pulse timer active=%d); forcing controller output 1 low", pulseWasActive);
	const int ret = ZAux_Direct_SetOp(handle, 1, 0);
	if (ret)
		qCritical("[MOTOR][XRAY-PULSE] Failed to force controller output 1 low: code=%d", ret);
	else
		qInfo("[MOTOR][XRAY-PULSE] Controller output 1 confirmed low");
}
