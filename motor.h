#pragma once

/*
* 控制器轴0 旋转轴
* 控制器轴1 平移轴
* 平移台丝杠导程 4 mm
* 转动台传动比 180:1
* 
* 脉冲当量：单个脉冲所产生的位移量（毫米）或旋转量（度）
* 计算： 当前电机细分 × 传动比 （或 / 丝杠导程） / 360 (脉冲数每度)
* 
* 步距 1.8°
*/

#include <QObject>
#include <QTimer>
#include <zmotion.h>
#include <zauxdll2.h>
#include "subthread.h"
#include "utils/winevent.h"

extern HEVENT s_hRotateEvent;

class Motor: public QObject, SubThread
{
	Q_OBJECT

public:
	Motor(QObject *parent = nullptr);
	~Motor();
	void SetIP(const QString& addr);
	QString GetIP() const;
	void MoveToThread() override;
	int SetRunType(int subdivision = 1600);
	void PrintControllerInfo();
	void WaitForStop();

public slots:
	void Initialize(QString addr) override;
	void Destroy() override;

	void SetSpeed(double speed);
	int Rotate(int direction);
	int Rotate(double distance);
	void RotateAcq(double distance);
	int Translate(int direction);

	void Pulse(int exp_time);
	void StopPulse();

signals:
	void MotorInitializedSignal(int);
	void MotorDoneSignal();
	void XRayOffSignal();

private:
	friend class HDCBCT;
	ZMC_HANDLE handle = NULL;
	QString ip = "192.168.0.11";
	int rotation_axis = 0; // CT旋转轴号
	int translation_axis = 1; // 置物台控制轴号
	double units = 0; // 脉冲当量
	QTimer* pulse_control_timer = nullptr;
};
