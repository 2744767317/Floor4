#pragma once

#include <QObject>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QTimer>
#include <QHash>
#include "subthread.h"

const QString XON = "XON";
const QString XOF = "XOF";
const QString HIV = "HIV";
const QString CUR = "CUR";
const QString WUP = "WUP";
const QString TSF = "TSF";
const QString RST = "RST";

const QString CFS = "CFS";
const QString SFC = "SFC";
const QString STS = "STS";
const QString SAR = "SAR";
const QString SVI = "SVI";
const QString SER = "SER";
const QString SPH = "SPH";
const QString SWS = "SWS";
const QString SWE = "SWE";
const QString SIN = "SIN";
const QString SHV = "SHV";
const QString SCU = "SCU";
const QString SPV = "SPV";
const QString SPC = "SPC";
const QString ZTE = "ZTE";
const QString ZTB = "ZTB";
const QString ZTR = "ZTR";
const QString STM = "STM";
const QString SBT = "SBT";


class XRay: public QObject, SubThread
{
	Q_OBJECT

public:
	XRay(QObject *parent = nullptr);
	~XRay();

	static QStringList GetEnableCommPort();
	void MoveToThread() override;
	bool FirstCheck();
	void Resume();

	void Write(const QString& cmd);
	void Write(const QString& cmd, const short& param);
	QString Read();

public slots:
	void Initialize (QString port) override;
	void Destroy() override;
	void StopTubeMonitor();
	void AbortAcquisition();

	void UpdateGUITubeVC();
	void CheckTubVCtoTarget(int exp_time);
	void WarmUP();
	int GetWarmStatus();
	int GetWarmPattern();
	void StopWarmUP();
	void SelfTest();
	void StopSelfTest();
	bool XRayOn();
	void XRayOff();
	double GetTubeVoltage();
	double GetTubeCurrent();
	double GetTubeVoltageSetting();
	double GetTubeCurrentSetting();
	bool GetTubeVCSettings();
	int GetTubeStatus();
	int GetSelfTestStatus();
	bool SetTubeVoltage(int v);
	bool SetTubeCurrent(int c);
	int GetFocus();
	void SetFocus(int focus);

	void XRayOn_PulseMode(int v, int c, int exp_time, quint64 requestId);

signals:
	void ShowMessageSignal(int type, QString msg);
	void XRayInitializedSignal(int);
	void UpdateTubeStatusSignal(int status, double v, double c);
	//void UpdateWarmStatusSignal();
	//void UpdateSelfTestStatusSignal();
	void CheckTubeVCtoTargetSignal();
	void AcqSignal();
	void ControllerOpLevelModulateSignal(int exp_time);
	void PulseFailed(quint64 requestId, const QString& reason);

private:
	friend class HDCBCT;
	QString BeginCheckTubeVC(int exp_time);
	void ReportPulseFailure(quint64 requestId, const QString& reason);
	void LogCurrentRejectionSnapshot(quint64 requestId);
	QSerialPort* rs232 = nullptr;
	QString current_cmd;
	QString initialization_error;
	QString last_setting_response;
	double v = 0; double vs = 0;
	double c = 0; double cs = 0;
	int initialized = 0; // 0 error; 1 yes
	int status = -1; // STS  return value
	int warm_status = -1; // 0 complete; 1 run; 2 ready
	bool warmup_active = false; // this application started/attached to the controller warm-up sequence
	int warm_pattern = -1;
	int self_test_status = -1; // 0 complete; 1 not run
	int interlock_status = -1; // 0 close; 1 open
	int focus_mode = -1; // supplier-confirmed generic adaptation: this source uses the small focus, CFS/SFC 0
	int x_ray_emit = 0; // 0 off; 1 emit
	int begin_acq = 0; // 0 off; 1 on
	int last_logged_tube_status = -1;
	int last_logged_warm_status = -1;
	int last_logged_self_test_status = -1;
	QHash<QString, qint64> last_read_timeout_log_ms;

	QTimer* tube_status_monitor = nullptr;
	QTimer* common_monitor = nullptr;
};
