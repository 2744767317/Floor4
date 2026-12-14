#include "xray.h"
#include <QDebug>
#include <QMessageBox>
#include <QThread>
#include <QDateTime>
#include <QElapsedTimer>
#include <cmath>
#include <limits>

namespace
{
	const int smallXRayFocusValue = 0;

	bool IsXRayAcknowledgement(const QString& response)
	{
		const QString normalized = response.trimmed();
		return !normalized.isEmpty() && !normalized.startsWith("ERR", Qt::CaseInsensitive);
	}

	bool ShouldLogXRayCommand(const QString& command)
	{
		return command == STS || command == XON || command == XOF || command == HIV || command == CUR ||
			command == WUP || command == TSF || command == RST || command == CFS ||
			command == SER || command == SBT || command == SWS || command == ZTR ||
			command == SIN || command == SWE || command == ZTB || command == SFC ||
			command == SVI || command == SPV || command == SPC;
	}

	bool IsReadOnlyXRayQuery(const QString& command)
	{
		return command == STS || command == SER || command == SBT || command == SWS ||
			command == ZTR || command == SIN || command == SWE || command == ZTB ||
			command == SFC || command == SVI || command == SPV || command == SPC ||
			command == SPH || command == SAR || command == SHV || command == SCU ||
			command == ZTE || command == STM;
	}

	QString TubeStatusDescription(int value)
	{
		switch (value)
		{
		case 0: return "Waiting for warm-up";
		case 1: return "Warm-up in progress";
		case 2: return "Ready to emit X-rays";
		case 3: return "X-rays are being emitted";
		case 4: return "Overload protection is activated";
		case 5: return "X-ray emission is prohibited";
		case 6: return "Self-test in progress";
		default: return QString("Unknown tube status (%1)").arg(value);
		}
	}
}

const int tube_status_monitor_sec = 777;
const int check_tube_vc_sec = 665;


XRay::XRay(QObject *parent)
	: QObject(parent)
	, SubThread()
{}

XRay::~XRay()
{
	if (rs232)
		Destroy();
}

QStringList XRay::GetEnableCommPort()
{
	QStringList CommPortList;

	for(const QSerialPortInfo& info : QSerialPortInfo::availablePorts())
	{
		QSerialPort serial;
		qDebug() << info.portName();
		serial.setPort(info);
		if (serial.open(QIODevice::ReadWrite))
		{
			CommPortList.append(serial.portName());
			serial.close();
		}
	}

	return CommPortList;
}


void XRay::Initialize(QString port)
{
	qInfo("[XRAY][CONNECT] Initialization requested on serial port '%s'", qPrintable(port));
	initialized = 0;
	initialization_error.clear();
	if (!rs232)
	{
		rs232 = new QSerialPort;
		tube_status_monitor = new QTimer;
		common_monitor = new QTimer;
		connect(rs232, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error)
		{
			// waitForReadyRead() reports TimeoutError through this signal; it is an expected
			// result of polling and is logged with the active command by the caller instead.
			if (error != QSerialPort::NoError && error != QSerialPort::TimeoutError)
				qWarning("[XRAY][SERIAL] Port error=%d text='%s' port='%s'",
					static_cast<int>(error), qPrintable(rs232 ? rs232->errorString() : QString("port unavailable")),
					qPrintable(rs232 ? rs232->portName() : QString()));
		});
		//connect(rs232, SIGNAL(readyRead()), this, SLOT(Read()));
	}
	if (rs232->isOpen())
	{
		rs232->clear();
		rs232->close();
	}

	rs232->setPortName(port);
	const bool baudConfigured = rs232->setBaudRate(QSerialPort::Baud38400, QSerialPort::AllDirections);
	const bool dataBitsConfigured = rs232->setDataBits(QSerialPort::Data8);
	const bool stopBitsConfigured = rs232->setStopBits(QSerialPort::OneStop);
	const bool flowControlConfigured = rs232->setFlowControl(QSerialPort::NoFlowControl);
	const bool parityConfigured = rs232->setParity(QSerialPort::NoParity);
	if (!baudConfigured || !dataBitsConfigured || !stopBitsConfigured || !flowControlConfigured || !parityConfigured)
	{
		qCritical("[XRAY][CONNECT] Could not apply serial settings: baud=%d data8=%d stop1=%d no-flow=%d no-parity=%d error='%s'",
			baudConfigured, dataBitsConfigured, stopBitsConfigured, flowControlConfigured, parityConfigured,
			qPrintable(rs232->errorString()));
		emit XRayInitializedSignal(1);
		return;
	}
	qInfo("[XRAY][CONNECT] Serial parameters configured: baud=38400 data=8 parity=none stop=1 flow=none");
	if (!rs232->open(QIODevice::ReadWrite))
	{
		initialization_error = QString("Could not open serial port %1: %2").arg(port, rs232->errorString());
		qCritical("[XRAY][CONNECT] Failed to open port '%s': %s",
			qPrintable(port), qPrintable(rs232->errorString()));
		emit XRayInitializedSignal(1);
		return;
	}
	qInfo("[XRAY][CONNECT] Serial port '%s' opened: baud=38400 data=8 parity=none stop=1 flow=none",
		qPrintable(rs232->portName()));

	const int ret = FirstCheck() ? 0 : 2;
	if (ret == 0 && initialized)
	{
		connect(tube_status_monitor, SIGNAL(timeout()), this, SLOT(UpdateGUITubeVC()));
		tube_status_monitor->start(tube_status_monitor_sec);
		qInfo("[XRAY][CONNECT] Source initialization complete; status=%d (%s), monitor interval=%d ms",
			status, qPrintable(TubeStatusDescription(status)), tube_status_monitor_sec);
		//connect(this, SIGNAL(CheckTubeVCtoTargetSignal(int, int, int)), this, SLOT(CheckTubVCtoTarget(int, int, int)));
		//connect(this, SIGNAL(CheckTubeVCtoTargetSignal(int, int, float, float)), this, SLOT(CheckTubVCtoTarget(int, int, float, float)));
	}
	else
	{
		if (initialization_error.isEmpty())
			initialization_error = "Source protocol/device checks failed; see the XRAY CHECK/SERIAL log entries for the exact command and response.";
		qCritical("[XRAY][CONNECT] Source initialization failed during protocol/device checks");
	}
	emit XRayInitializedSignal(ret);
}

void XRay::Destroy()
{
	if (rs232)
	{
		qInfo("[XRAY][SHUTDOWN] Cleanup requested; source-open-flag=%d begin-acquisition-flag=%d voltage=%.3f kV current=%.3f uA",
			x_ray_emit, begin_acq, v, c);
		if (x_ray_emit)
			qCritical("[XRAY][SHUTDOWN] Software still marked source output ON at cleanup entry; verify source output is OFF after closing");
		if (tube_status_monitor && tube_status_monitor->isActive())
		{
			tube_status_monitor->stop();
			tube_status_monitor->disconnect();
		}
		if (common_monitor && common_monitor->isActive())
		{
			common_monitor->stop();
			common_monitor->disconnect();
		}
		if (rs232->isOpen())
		{
			qWarning("[XRAY][SHUTDOWN] Requesting XOF before closing the source connection");
			Write(XOF);
			const QString offResponse = Read();
			if (IsXRayAcknowledgement(offResponse))
			{
				x_ray_emit = 0;
				qInfo("[XRAY][SHUTDOWN] XOF acknowledged: '%s'; source output requested OFF", qPrintable(offResponse.trimmed()));
			}
			else
				qCritical("[XRAY][SHUTDOWN] XOF was not acknowledged (response='%s'); output state is unverified and must be checked at the source", qPrintable(offResponse.trimmed()));

			qInfo("[XRAY][SHUTDOWN] Requesting tube voltage/current settings to zero before closing serial port");
			Write(HIV, 0); Read();
			Write(CUR, 0); Read();
		}
		rs232->clear();
		rs232->close();
		qInfo("[XRAY][SHUTDOWN] Serial port closed");
		delete rs232;
		rs232 = nullptr;
		delete tube_status_monitor;
		tube_status_monitor = nullptr;
		delete common_monitor;
		common_monitor = nullptr;
		Resume();
	}
}

bool XRay::FirstCheck()
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][CHECK] Cannot run source checks: serial port is not open");
		return false;
	}

	QString ret;
	const int baudCandidates[] = { 38400, 9600, 19200, 57600, 115200 };
	bool statusResponseReceived = false;
	for (const int baud : baudCandidates)
	{
		if (rs232->baudRate() != baud && !rs232->setBaudRate(baud, QSerialPort::AllDirections))
		{
			qWarning("[XRAY][CHECK] Could not probe baud=%d: %s", baud, qPrintable(rs232->errorString()));
			continue;
		}

		qInfo("[XRAY][CHECK] Probing source status at %d baud (read-only STS)", baud);
		rs232->clear(QSerialPort::AllDirections);
		current_cmd = STS;
		const QByteArray request("sts\r", 4); // Match the vendor GUI's lowercase STS query.
		const qint64 written = rs232->write(request);
		if (written != request.size())
		{
			qWarning("[XRAY][SERIAL][TX] STS write rejected/incomplete at %d baud (%lld/%lld bytes): %s",
				baud, written, static_cast<qint64>(request.size()), qPrintable(rs232->errorString()));
			continue;
		}

		const bool flushed = rs232->flush();
		if (!flushed || (rs232->bytesToWrite() > 0 && !rs232->waitForBytesWritten(500)))
		{
			qWarning("[XRAY][SERIAL][TX] STS could not be fully flushed at %d baud (flushed=%d queued=%lld): %s",
				baud, flushed, static_cast<qint64>(rs232->bytesToWrite()), qPrintable(rs232->errorString()));
			continue;
		}
		qInfo("[XRAY][SERIAL][TX] STS probe baud=%d bytes=%s", baud, request.toHex(' ').constData());

		QByteArray rawResponse;
		QElapsedTimer responseTimer;
		responseTimer.start();
		while (responseTimer.elapsed() < 1200)
		{
			if (rs232->bytesAvailable() > 0)
				rawResponse += rs232->readAll();
			if (rawResponse.contains('\r') || rawResponse.contains('\n'))
				break;

			const int remainingMs = 1200 - static_cast<int>(responseTimer.elapsed());
			const int waitMs = rawResponse.isEmpty() ? remainingMs : qMin(remainingMs, 50);
			if (waitMs <= 0 || !rs232->waitForReadyRead(waitMs))
				break;
		}
		if (rs232->bytesAvailable() > 0)
			rawResponse += rs232->readAll();
		ret = QString::fromLocal8Bit(rawResponse).trimmed();
		qInfo("[XRAY][SERIAL][RX] STS probe baud=%d bytes=%s response='%s'",
			baud, rawResponse.toHex(' ').constData(), qPrintable(ret));

		const QString responseCode = ret.section(' ', 0, 0).trimmed();
		if (ret == "ERR 0 NOC" || responseCode.compare(STS, Qt::CaseInsensitive) == 0)
		{
			if (baud != QSerialPort::Baud38400)
				qWarning("[XRAY][CONNECT] Source responded at %d baud rather than the previous fixed 38400 baud; using the responding rate",
					baud);
			statusResponseReceived = true;
			break;
		}
		if (rawResponse.isEmpty())
			qWarning("[XRAY][CHECK] No STS reply within 1200 ms at %d baud; trying next read-only probe rate", baud);
		else
			qWarning("[XRAY][CHECK] Unrecognized STS reply at %d baud: bytes=%s text='%s'",
				baud, rawResponse.toHex(' ').constData(), qPrintable(ret));
	}
	if (!statusResponseReceived)
	{
		initialization_error = QString("Port %1 opened, but the source did not return a valid STS status response at 38400/9600/19200/57600/115200 baud. This is a serial protocol/parameter/reply problem, not a warm-up check.").arg(rs232->portName());
		qCritical("[XRAY][CHECK] No valid STS response on '%s' at baud rates 38400/9600/19200/57600/115200; port opened but source communication is not established",
			qPrintable(rs232->portName()));
		return false;
	}
	qInfo("[XRAY][CHECK] STS connection probe response='%s' at baud=%d", qPrintable(ret), rs232->baudRate());

	Write(SER);
	ret = Read();
	bool valueOk = false;
	const int serError = ret.trimmed().toInt(&valueOk);
	if (!valueOk)
	{
		initialization_error = ret.trimmed().isEmpty()
			? QString("Source answered STS at %1 baud, but did not return an SER hardware-check response.").arg(rs232->baudRate())
			: QString("Source answered STS, but returned an invalid SER hardware-check response: '%1'.").arg(ret.trimmed());
		qCritical("[XRAY][CHECK] SER hardware-check response missing/invalid: '%s'", qPrintable(ret.trimmed()));
		return false;
	}
	if (serError != 0)
	{
		initialization_error = QString("Source communication is established, but the SER hardware-check status is %1.").arg(serError);
		qCritical("[XRAY][CHECK] SER hardware check reported status=%d", serError);
		return false;
	}
	qInfo("[XRAY][CHECK] SER hardware check passed (status=0)");

	Write(SBT);
	ret = Read();
	const int batteryStatus = ret.trimmed().toInt(&valueOk);
	if (!valueOk)
	{
		qCritical("[XRAY][CHECK] SBT coin-battery status response is not numeric: '%s'", qPrintable(ret.trimmed()));
		return false;
	}
	if (batteryStatus == 0)
		qInfo("[XRAY][CHECK] SBT coin-battery status=0");
	else
		qWarning("[XRAY][CHECK] SBT coin-battery status=%d; retaining this as a device-status warning rather than treating it as a serial communication failure",
			batteryStatus);
	
	Write(ZTR);
	ret = Read();
	qInfo("[XRAY][CHECK] ZTR tube readiness response='%s'", qPrintable(ret.trimmed()));

	const int warmPattern = GetWarmPattern();
	const int initialWarmStatus = GetWarmStatus();
	const int initialSelfTestStatus = GetSelfTestStatus();
	qInfo("[XRAY][CHECK] Initial state: warm-pattern=%d warm-status=%d self-test-status=%d",
		warmPattern, initialWarmStatus, initialSelfTestStatus);
	SetFocus(smallXRayFocusValue);
	focus_mode = GetFocus();
	if (focus_mode != smallXRayFocusValue)
	{
		initialization_error = QString("Could not set/verify small focus (CFS=%1); source reports SFC=%2.")
			.arg(smallXRayFocusValue).arg(focus_mode);
		qCritical("[XRAY][CHECK] Could not set/verify small focus (CFS=%d); source reports focus=%d",
			smallXRayFocusValue, focus_mode);
		return false;
	}
	qInfo("[XRAY][CHECK] Small focus verified (SFC/CFS=%d)", focus_mode);

	Write(SIN);
	ret = Read();
	interlock_status = ret.trimmed().toInt(&valueOk);
	if (!valueOk)
	{
		qCritical("[XRAY][CHECK] Could not parse interlock response: '%s'", qPrintable(ret.trimmed()));
		return false;
	}
	qInfo("[XRAY][CHECK] Interlock state=%d", interlock_status);

	GetTubeStatus();
	if (status == 0 || status == 2)
	{
		initialized = 1;
		qInfo("[XRAY][CHECK] Tube accepted for initialization: status=%d (%s), voltage=%.3f kV, current=%.3f uA",
			status, qPrintable(TubeStatusDescription(status)), v, c);
		return true;
	}
	qCritical("[XRAY][CHECK] Tube is not in an initialization-ready state: status=%d (%s)",
		status, qPrintable(TubeStatusDescription(status)));
	return false;
}

void XRay::Resume()
{
	current_cmd = "";
	v = 0; vs = 0;
	c = 0; cs = 0;
	initialized = 0; // 0 error; 1 yes
	status = -1; // STS  return value
	warm_status = -1; // 0 complete; 1 run; 2 ready
	warm_pattern = -1;
	warmup_active = false;
	self_test_status = -1; // 0 complete; 1 not run
	interlock_status = -1; // 0 close; 1 open
	x_ray_emit = 0; // 0 off; 1 emit
	begin_acq = 0; // 0 off; 1 on
	last_logged_tube_status = -1;
	last_logged_warm_status = -1;
	last_logged_self_test_status = -1;
	last_read_timeout_log_ms.clear();
}


void XRay::StopTubeMonitor()
{
	if (tube_status_monitor)
	{
		if (tube_status_monitor->isActive())
		{
			tube_status_monitor->stop();
			tube_status_monitor->disconnect();
		}
		if (common_monitor && common_monitor->isActive())
		{
			common_monitor->stop();
			common_monitor->disconnect();
		}
	}
}

void XRay::AbortAcquisition()
{
	qWarning("[XRAY][OUTPUT] Acquisition stop requested; stopping ramp monitor and requesting XOF");
	if (common_monitor)
	{
		common_monitor->stop();
		common_monitor->disconnect();
	}
	XRayOff();
}

void XRay::WarmUP()
{
	if (warmup_active)
	{
		qWarning("[XRAY][WARMUP] Operator requested warm-up stop");
		StopWarmUP();
		return;
	}
	if (!initialized || !rs232 || !rs232->isOpen() || !tube_status_monitor || !common_monitor)
	{
		qWarning("[XRAY][WARMUP] Start rejected: source/serial connection is not initialized");
		emit ShowMessageSignal(1, "Connect and initialize the X-ray source before starting warm-up.");
		return;
	}
	if (x_ray_emit)
	{
		qWarning("[XRAY][WARMUP] Start rejected: source is already marked as emitting");
		emit ShowMessageSignal(1, "The source is already marked as emitting. Stop here and verify its state at the source.");
		return;
	}
	const int previousTubeStatus = status;
	status = -1;
	const int freshTubeStatus = GetTubeStatus();
	const bool tubeStatusFresh = freshTubeStatus >= 0;
	if (!tubeStatusFresh)
		status = previousTubeStatus;
	if (tubeStatusFresh && freshTubeStatus == 3)
	{
		qWarning("[XRAY][WARMUP] Start rejected: SAR reports active X-ray emission (status 3)");
		emit ShowMessageSignal(1, "The source reports X-rays are being emitted (SAR 3). No warm-up command was sent; stop and verify the source state using the approved procedure.");
		return;
	}

	// The tested DEMO workflow delegates the stepped seasoning curve to the source:
	// SWE=2 means start with XON; SWE=1 means attach to an already-running cycle.
	const int freshWarmStatus = GetWarmStatus();
	if (freshWarmStatus != 1 && freshWarmStatus != 2)
	{
		qWarning("[XRAY][WARMUP] Start rejected: fresh SWE status=%d", freshWarmStatus);
		if (freshWarmStatus == 0 && tubeStatusFresh && freshTubeStatus == 2)
			emit ShowMessageSignal(0, "Warm-up is not required: the source reports SWE 0 (warm-up complete/not needed) and SAR 2 (Ready to emit X-rays). Output remains off; Warm Up does not set acquisition targets. To acquire, use Acquire with the approved positive kV, uA, and exposure time.");
		else if (freshWarmStatus == 0 && tubeStatusFresh && freshTubeStatus == 0)
			emit ShowMessageSignal(1, "The source status needs checking: SWE reports 0 (warm-up complete/not needed), while SAR reports 0 (Waiting for warm-up). No output command was sent. Verify the selected warm-up plan and status mapping with the supplier.");
		else if (freshWarmStatus == 0)
			emit ShowMessageSignal(1, QString("SWE reports 0, but the fresh tube status could not be verified (SAR %1). No output command was sent.").arg(freshTubeStatus));
		else
			emit ShowMessageSignal(1, QString("The source warm-up status could not be verified (SWE %1). No output command was sent.").arg(freshWarmStatus));
		return;
	}
	if (!tubeStatusFresh || freshTubeStatus < 0 || freshTubeStatus > 2)
	{
		qWarning("[XRAY][WARMUP] Start/monitor rejected: SWE=%d, fresh SAR=%d", freshWarmStatus, freshTubeStatus);
		emit ShowMessageSignal(1, QString("The source reports SWE %1, but tube status SAR %2 is unknown or not a warm-up state. No output command was sent.").arg(freshWarmStatus).arg(freshTubeStatus));
		return;
	}

	tube_status_monitor->stop();
	if (freshWarmStatus == 2)
	{
		qWarning("[XRAY][WARMUP] Starting source-managed warm-up via XON; no HIV/CUR/WUP parameters are sent");
		if (!XRayOn())
		{
			qCritical("[XRAY][WARMUP] XON was not acknowledged; monitoring not started and no retry will be made");
			tube_status_monitor->start(tube_status_monitor_sec);
			emit ShowMessageSignal(1, "The source did not acknowledge XON. Warm-up was not started by this application; do not retry until the source state has been checked.");
			return;
		}
	}
	else
		qWarning("[XRAY][WARMUP] Source reports warm-up already in progress; attaching status monitor without another XON");

	warmup_active = true;
	if (common_monitor)
	{
		common_monitor->stop();
		common_monitor->disconnect(this);
		connect(common_monitor, SIGNAL(timeout()), this, SLOT(GetWarmStatus()), Qt::UniqueConnection);
		common_monitor->start(977);
	}
	tube_status_monitor->start(tube_status_monitor_sec);
}

int XRay::GetWarmStatus()
{
	const auto handleReadFailure = [this](const QString& reason)
	{
		qWarning("[XRAY][WARMUP] SWE status read failed: %s", qPrintable(reason));
		if (warmup_active)
		{
			qCritical("[XRAY][WARMUP] Status was lost during warm-up monitoring; stopping and requesting XOF");
			StopWarmUP();
			emit ShowMessageSignal(1, "Warm-up status could not be read. XOF was requested to stop source output; verify the source panel before proceeding.");
		}
		return -1;
	};
	if (!rs232 || !rs232->isOpen())
		return handleReadFailure("serial port is closed");
	Write(SWE);
	const QString response = Read().trimmed();
	if (response.isEmpty())
		return handleReadFailure("empty response");
	bool ok = false;
	const int newStatus = response.toInt(&ok);
	if (!ok)
		return handleReadFailure(QString("invalid response '%1'").arg(response));
	warm_status = newStatus;
	if (warm_status != last_logged_warm_status)
	{
		qInfo("[XRAY][WARMUP] Status changed: %d", warm_status);
		last_logged_warm_status = warm_status;
	}
	if (warmup_active && warm_status == 0)
	{
		qInfo("[XRAY][WARMUP] Source reports warm-up complete; requesting XOF");
		StopWarmUP();
		emit ShowMessageSignal(0, "The source reports warm-up complete. XOF was requested to turn output off; verify the source panel. Warm Up does not set acquisition targets; use Acquire with the approved positive kV, uA, and exposure time.");
	}
	//emit UpdateWarmStatusSignal();	
	return warm_status;
}

void XRay::StopWarmUP()
{
	qInfo("[XRAY][WARMUP] Warm-up stop requested; disabling source output");
	warmup_active = false;
	if (common_monitor)
	{
		common_monitor->stop();
		common_monitor->disconnect(this);
	}
	XRayOff();
}

int XRay::GetWarmPattern()
{
	Write(SWS);
	const QString response = Read().simplified();
	bool ok = false;
	warm_pattern = response.section(' ', 0, 0).toInt(&ok);
	if (!ok)
		qWarning("[XRAY][WARMUP] Invalid SWS warm-pattern response='%s'", qPrintable(response));
	else
		qInfo("[XRAY][WARMUP] Pattern=%d", warm_pattern);
	return warm_pattern;
}

void XRay::SelfTest()
{
	if (!initialized || !tube_status_monitor || !common_monitor)
	{
		qWarning("[XRAY][SELFTEST] Request rejected: source is not initialized");
		return;
	}
	tube_status_monitor->stop();
	qInfo("[XRAY][SELFTEST] Self-test monitoring requested; previous status=%d", self_test_status);
	connect(common_monitor, SIGNAL(timeout()), this, SLOT(GetSelfTestStatus()));
	if (!self_test_status)
	{
		qInfo("[XRAY][SELFTEST] Sending TSF self-test start command");
		Write(TSF);
		Read();
	}
	common_monitor->start(23999);
	tube_status_monitor->start(tube_status_monitor_sec);
}

int XRay::GetSelfTestStatus()
{
	Write(ZTB);
	const QString response = Read().trimmed();
	if (response.isEmpty())
		return self_test_status;
	bool ok = false;
	const int newStatus = response.toInt(&ok);
	if (!ok)
	{
		qWarning("[XRAY][SELFTEST] Invalid ZTB response='%s'", qPrintable(response));
		return self_test_status;
	}
	self_test_status = newStatus;
	if (self_test_status != last_logged_self_test_status)
	{
		qInfo("[XRAY][SELFTEST] Status changed: %d", self_test_status);
		last_logged_self_test_status = self_test_status;
	}
	//emit UpdateSelfTestStatusSignal();
	return self_test_status;
}

void XRay::StopSelfTest()
{
	qInfo("[XRAY][SELFTEST] Self-test monitoring stopped; requesting X-ray output off");
	if (common_monitor)
	{
		common_monitor->stop();
		common_monitor->disconnect();
	}
	XRayOff();
}

bool XRay::XRayOn()
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][OUTPUT] XON rejected: serial port is not open");
		return false;
	}
	if (tube_status_monitor)
		tube_status_monitor->stop();
	qInfo("[XRAY][OUTPUT] Requesting X-ray output ON");
	Write(XON);
	const QString response = Read();
	if (!IsXRayAcknowledgement(response))
		qWarning("[XRAY][OUTPUT] XON was not acknowledged (response='%s'); source-open flag remains %d",
			qPrintable(response.trimmed()), x_ray_emit);
	else
	{
		x_ray_emit = 1;
		qInfo("[XRAY][OUTPUT] XON acknowledged: '%s'", qPrintable(response.trimmed()));
	}
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
	return IsXRayAcknowledgement(response);
}

void XRay::XRayOff()
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][OUTPUT] XOF could not be sent: serial port is not open; source-open-flag remains %d", x_ray_emit);
		return;
	}
	qInfo("[XRAY][OUTPUT] Requesting X-ray output OFF (current source-open-flag=%d)", x_ray_emit);
	if (tube_status_monitor)
		tube_status_monitor->stop();
	Write(XOF);
	const QString response = Read();
	if (!IsXRayAcknowledgement(response))
		qCritical("[XRAY][OUTPUT] XOF was not acknowledged (response='%s'); source-open-flag remains %d and must be verified at the source",
			qPrintable(response.trimmed()), x_ray_emit);
	else
	{
		x_ray_emit = 0;
		qInfo("[XRAY][OUTPUT] XOF acknowledged: '%s'; software source-open-flag=0", qPrintable(response.trimmed()));
	}
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
}

double XRay::GetTubeVoltage()
{
	Write(SHV);
	const QString response = Read().trimmed();
	bool ok = false;
	const double value = response.toDouble(&ok);
	if (ok && std::isfinite(value))
		v = value;
	else
		qWarning("[XRAY][STATUS] Invalid SHV voltage response='%s'", qPrintable(response));
	return v;
}

double XRay::GetTubeCurrent()
{
	Write(SCU);
	const QString response = Read().trimmed();
	bool ok = false;
	const double value = response.toDouble(&ok);
	if (ok && std::isfinite(value))
		c = value;
	else
		qWarning("[XRAY][STATUS] Invalid SCU current response='%s'", qPrintable(response));
	return c;
}

QString XRay::BeginCheckTubeVC(int exp_time)
{
	if (!tube_status_monitor || !common_monitor)
	{
		qCritical("[XRAY][SETTINGS] Cannot wait for tube targets: status timers are unavailable");
		XRayOff();
		return "Cannot monitor measured voltage and current. X-ray output OFF was requested.";
	}
	tube_status_monitor->stop();
	if (!GetTubeVCSettings())
	{
		qCritical("[XRAY][SETTINGS] Could not verify target voltage/current; cancelling exposure preparation and requesting XOF");
		XRayOff();
		return "SVI target readback failed after XON. X-ray output OFF was requested.";
	}
	qInfo("[XRAY][SETTINGS] Waiting for measured tube values to reach target %.3f kV / %.3f uA", vs, cs);
	connect(common_monitor, &QTimer::timeout, [this, exp_time] { CheckTubVCtoTarget(exp_time); });
	tube_status_monitor->start(tube_status_monitor_sec);
	common_monitor->start(check_tube_vc_sec);
	return {};
}

void XRay::CheckTubVCtoTarget(int exp_time)
{
	if (std::abs(v - vs) < 0.1 && std::abs(c - cs) < 0.1)
	{
		qInfo("[XRAY][SETTINGS] Target reached: measured=%.3f kV / %.3f uA; source status=%d (%s)",
			v, c, status, qPrintable(TubeStatusDescription(status)));
		common_monitor->stop();
		common_monitor->disconnect();
		emit ControllerOpLevelModulateSignal(exp_time);
	}
}

double XRay::GetTubeVoltageSetting()
{
	Write(SPV);
	vs = Read().toDouble();
	return vs;
}

double XRay::GetTubeCurrentSetting()
{
	Write(SPC);
	cs = Read().toDouble();
	return cs;
}

bool XRay::GetTubeVCSettings()
{
	Write(SVI);
	const QString response = Read().simplified();
	if (!IsXRayAcknowledgement(response))
	{
		qWarning("[XRAY][SETTINGS] SVI target query was not acknowledged (response='%s')", qPrintable(response));
		return false;
	}
	const QStringList batch = response.split(' ', Qt::SkipEmptyParts);
	bool voltageOk = false;
	bool currentOk = false;
	if (batch.size() < 2)
	{
		qWarning("[XRAY][SETTINGS] Invalid SVI target response='%s'", qPrintable(response));
		return false;
	}
	const double newVoltage = batch[0].toDouble(&voltageOk);
	const double newCurrent = batch[1].toDouble(&currentOk);
	if (!voltageOk || !currentOk || !std::isfinite(newVoltage) || !std::isfinite(newCurrent))
	{
		qWarning("[XRAY][SETTINGS] Cannot parse SVI voltage/current response='%s'", qPrintable(response));
		return false;
	}
	vs = newVoltage;
	cs = newCurrent;
	qInfo("[XRAY][SETTINGS] Current targets: %.3f kV, %.3f uA", vs, cs);
	return true;
}

int XRay::GetTubeStatus()
{
	Write(SAR);
	const QString response = Read().simplified();
	if (response.isEmpty())
		return status;
	const QStringList batch = response.split(' ', Qt::SkipEmptyParts);
	bool statusOk = false;
	bool voltageOk = false;
	bool currentOk = false;
	if (batch.size() < 3)
	{
		qWarning("[XRAY][STATUS] Invalid SAR response='%s'", qPrintable(response));
		return status;
	}
	const int newStatus = batch[0].toInt(&statusOk);
	const double newVoltage = batch[1].toDouble(&voltageOk);
	const double newCurrent = batch[2].toDouble(&currentOk);
	if (!statusOk || !voltageOk || !currentOk || !std::isfinite(newVoltage) || !std::isfinite(newCurrent))
	{
		qWarning("[XRAY][STATUS] Cannot parse SAR status/voltage/current response='%s'", qPrintable(response));
		return status;
	}
	const int previousStatus = status;
	const double previousVoltage = v;
	const double previousCurrent = c;
	status = newStatus;
	v = newVoltage;
	c = newCurrent;
	if (status != previousStatus || status != last_logged_tube_status ||
		std::abs(v - previousVoltage) >= 0.5 || std::abs(c - previousCurrent) >= 0.5)
	{
		qInfo("[XRAY][STATUS] Tube status=%d (%s), measured=%.3f kV / %.3f uA, target=%.3f kV / %.3f uA, interlock=%d, source-open-flag=%d",
			status, qPrintable(TubeStatusDescription(status)), v, c, vs, cs, interlock_status, x_ray_emit);
		last_logged_tube_status = status;
	}
	return status;
}

void XRay::UpdateGUITubeVC()
{
	/*if (x_ray_emit)
	{
		Write(XON); Read();
	}*/
	GetTubeStatus();
	//qInfo() << "Check Tube: " << v << " " << c;
	if (abs(v - vs) > 0.1 || abs(c - cs) > 0.1)
		emit UpdateTubeStatusSignal(status, v, c);
	else
		emit UpdateTubeStatusSignal(status, vs, cs);

}

bool XRay::SetTubeVoltage(int v)
{
	if (tube_status_monitor)
		tube_status_monitor->stop();
	qInfo("[XRAY][SETTINGS] Requesting voltage target %.3f kV", static_cast<double>(v));
	Write(HIV, v);
	const QString response = Read();
	last_setting_response = response;
	const bool acknowledged = IsXRayAcknowledgement(response);
	if (acknowledged)
	{
		vs = v;
		qInfo("[XRAY][SETTINGS] Voltage target acknowledged: '%s'", qPrintable(response.trimmed()));
	}
	else
		qWarning("[XRAY][SETTINGS] Voltage target was not acknowledged (response='%s'); cached target remains %.3f kV",
			qPrintable(response.trimmed()), vs);
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
	return acknowledged;
}

bool XRay::SetTubeCurrent(int c)
{
	if (tube_status_monitor)
		tube_status_monitor->stop();
	qInfo("[XRAY][SETTINGS] Requesting current target %.3f uA", static_cast<double>(c));
	Write(CUR, c);
	const QString response = Read();
	last_setting_response = response;
	const bool acknowledged = IsXRayAcknowledgement(response);
	if (acknowledged)
	{
		cs = c;
		qInfo("[XRAY][SETTINGS] Current target acknowledged: '%s'", qPrintable(response.trimmed()));
	}
	else
		qWarning("[XRAY][SETTINGS] Current target was not acknowledged (response='%s'); cached target remains %.3f uA",
			qPrintable(response.trimmed()), cs);
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
	return acknowledged;
}

int XRay::GetFocus()
{
	if (tube_status_monitor)
		tube_status_monitor->stop();
	Write(SFC); 
	const QString response = Read().trimmed();
	bool ok = false;
	const int value = response.toInt(&ok);
	if (ok)
		focus_mode = value;
	else
		qWarning("[XRAY][CHECK] Invalid SFC focus response='%s'", qPrintable(response));
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
	return focus_mode;
}

void XRay::SetFocus(int focus)
{
	if (focus != smallXRayFocusValue)
	{
		qWarning("Only small X-ray focus (CFS %d) is enabled in this application", smallXRayFocusValue);
		return;
	}
	if (tube_status_monitor)
		tube_status_monitor->stop();
	qInfo("[XRAY][CHECK] Requesting focus mode=%d", focus);
	Write(CFS, focus);
	const QString response = Read();
	if (response.trimmed().isEmpty())
		qWarning("[XRAY][CHECK] Focus setting command was not acknowledged");
	else
		qInfo("[XRAY][CHECK] Focus setting acknowledged: '%s'", qPrintable(response.trimmed()));
	if (tube_status_monitor)
		tube_status_monitor->start(tube_status_monitor_sec);
}


void XRay::ReportPulseFailure(quint64 requestId, const QString& reason)
{
	qWarning("[XRAY][PULSE] Request %llu stopped: %s",
		static_cast<unsigned long long>(requestId), qPrintable(reason));
	emit PulseFailed(requestId, reason);
}

void XRay::LogCurrentRejectionSnapshot(quint64 requestId)
{
	if (!rs232 || !rs232->isOpen())
		return;
	qInfo("[XRAY][DIAG] Request %llu: read-only source state after CUR rejection and XOF request",
		static_cast<unsigned long long>(requestId));
	for (const QString& command : { SVI, SIN, SWE, SBT, SER })
	{
		Write(command);
		Read();  // Read() logs raw replies without updating the source settings.
	}
}

void XRay::XRayOn_PulseMode(int v, int c, int exp_time, quint64 requestId)
{
	qInfo("[XRAY][PULSE] Exposure request %llu: target=%d kV / %d uA, duration=%d ms",
		static_cast<unsigned long long>(requestId), v, c, exp_time);
	if (!initialized || !rs232 || !rs232->isOpen() || x_ray_emit)
	{
		ReportPulseFailure(requestId, QString("X-ray source unavailable (initialized=%1, port open=%2, output active=%3).")
			.arg(initialized).arg(rs232 && rs232->isOpen()).arg(x_ray_emit));
		return;
	}

	// Require a fresh controller status before changing targets or requesting output.
	// In particular, serial connectivity alone is not evidence that the source is ready.
	const int previousStatus = status;
	status = -1;
	const int currentStatus = GetTubeStatus();
	if (currentStatus != 2)
	{
		ReportPulseFailure(requestId, currentStatus < 0
			? QString("No valid source status (SAR) was received before exposure.")
			: QString("X-ray source is not Ready (SAR %1: %2).").arg(currentStatus).arg(TubeStatusDescription(currentStatus)));
		if (currentStatus < 0)
			status = previousStatus;
		return;
	}

	// Match the vendor GUI record for this source: set voltage, then current, then XON.
	// The DEMO sends CUR first but ignores the reply, so its order does not prove that
	// the source accepted the current target before the voltage target was applied.
	if (!SetTubeVoltage(v))
	{
		const QString reply = last_setting_response.trimmed();
		XRayOff();
		ReportPulseFailure(requestId, reply.isEmpty()
			? QString("No acknowledgement for HIV %1. Exposure stopped before CUR and XON.").arg(v)
			: QString("The source did not accept HIV %1 (reply: %2). Exposure stopped before CUR and XON.").arg(v).arg(reply));
		return;
	}
	if (!SetTubeCurrent(c))
	{
		const QString reply = last_setting_response.trimmed();
		XRayOff();
		ReportPulseFailure(requestId, reply.isEmpty()
			? QString("No acknowledgement for CUR %1. Exposure stopped before XON.").arg(c)
			: QString("The source did not accept CUR %1 (reply: %2). Exposure stopped before XON.").arg(c).arg(reply));
		if (reply.startsWith("ERR", Qt::CaseInsensitive))
			LogCurrentRejectionSnapshot(requestId);
		return;
	}
	const bool targetsRead = GetTubeVCSettings();
	if (!targetsRead || std::abs(vs - v) > 0.1 || std::abs(cs - c) > 0.1)
	{
		XRayOff();
		ReportPulseFailure(requestId, targetsRead
			? QString("SVI target mismatch (requested %1 kV / %2 uA, read back %3 kV / %4 uA). Exposure stopped before XON.")
				.arg(v).arg(c).arg(vs).arg(cs)
			: QString("SVI target readback failed. Exposure stopped before XON."));
		return;
	}
	if (XRayOn())
	{
		const QString failure = BeginCheckTubeVC(exp_time);
		if (!failure.isEmpty())
			ReportPulseFailure(requestId, failure);
	}
	else
	{
		qCritical("[XRAY][PULSE] XON acknowledgement was missing; requesting fail-safe XOF; motor pulse was not requested");
		AbortAcquisition();
		ReportPulseFailure(requestId, "XON was not acknowledged. X-ray output OFF was requested.");
	}
}


void XRay::Write(const QString& cmd)
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][SERIAL][TX] Command '%s' rejected: serial port is not open", qPrintable(cmd));
		return;
	}
	rs232->clear(QSerialPort::Input);
	current_cmd = cmd;
	const QString wireCommand = IsReadOnlyXRayQuery(cmd) ? cmd.toLower() : cmd;
	const QByteArray sendData = (wireCommand + "\r").toLocal8Bit();
	const qint64 written = rs232->write(sendData);
	if (written != sendData.size())
		qWarning("[XRAY][SERIAL][TX] Command '%s' (wire='%s') write incomplete (%lld/%lld bytes): %s",
			qPrintable(cmd), qPrintable(wireCommand), written, static_cast<qint64>(sendData.size()), qPrintable(rs232->errorString()));
	else
	{
		const bool flushed = rs232->flush();
		const bool drained = rs232->bytesToWrite() == 0 || rs232->waitForBytesWritten(500);
		if (!flushed || !drained)
			qCritical("[XRAY][SERIAL][TX] Command '%s' (wire='%s') was queued but not confirmed sent: flushed=%d drained=%d queued=%lld error='%s'",
				qPrintable(cmd), qPrintable(wireCommand), flushed, drained,
				static_cast<qint64>(rs232->bytesToWrite()), qPrintable(rs232->errorString()));
		else if (ShouldLogXRayCommand(cmd))
			qInfo("[XRAY][SERIAL][TX] %s (wire='%s') bytes=%s", qPrintable(cmd), qPrintable(wireCommand),
				sendData.toHex(' ').constData());
	}
}

void XRay::Write(const QString& cmd, const short& param)
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][SERIAL][TX] Command '%s %d' rejected: serial port is not open", qPrintable(cmd), param);
		return;
	}
	rs232->clear(QSerialPort::Input);
	current_cmd = cmd;
	const QString wireCommand = IsReadOnlyXRayQuery(cmd) ? cmd.toLower() : cmd;
	const QByteArray sendData = QString("%1 %2\r").arg(wireCommand).arg(param).toLocal8Bit();
	const qint64 written = rs232->write(sendData);
	if (written != sendData.size())
		qWarning("[XRAY][SERIAL][TX] Command '%s %d' (wire='%s') write incomplete (%lld/%lld bytes): %s",
			qPrintable(cmd), param, qPrintable(wireCommand), written, static_cast<qint64>(sendData.size()), qPrintable(rs232->errorString()));
	else
	{
		const bool flushed = rs232->flush();
		const bool drained = rs232->bytesToWrite() == 0 || rs232->waitForBytesWritten(500);
		if (!flushed || !drained)
			qCritical("[XRAY][SERIAL][TX] Command '%s %d' (wire='%s %d') was queued but not confirmed sent: flushed=%d drained=%d queued=%lld error='%s'",
				qPrintable(cmd), param, qPrintable(wireCommand), param, flushed, drained,
				static_cast<qint64>(rs232->bytesToWrite()), qPrintable(rs232->errorString()));
		else if (ShouldLogXRayCommand(cmd))
			qInfo("[XRAY][SERIAL][TX] %s %d (wire='%s %d') bytes=%s", qPrintable(cmd), param,
				qPrintable(wireCommand), param, sendData.toHex(' ').constData());
	}
}

QString XRay::Read()
{
	if (!rs232 || !rs232->isOpen())
	{
		qCritical("[XRAY][SERIAL][RX] Cannot read response for '%s': serial port is not open", qPrintable(current_cmd));
		return QString();
	}
	QByteArray responseBytes;
	QElapsedTimer responseTimer;
	responseTimer.start();
	while (responseTimer.elapsed() < 1200)
	{
		if (rs232->bytesAvailable() > 0)
			responseBytes += rs232->readAll();
		if (responseBytes.contains('\r') || responseBytes.contains('\n'))
			break;

		const int remainingMs = 1200 - static_cast<int>(responseTimer.elapsed());
		const int waitMs = qMin(remainingMs, 50);
		if (waitMs <= 0)
			break;
		// Poll in short slices instead of one 1200-ms blocking wait. On some
		// Windows serial drivers waitForReadyRead() can time out while bytes are
		// subsequently buffered; continuing lets the next iteration consume
		// those bytes immediately while preserving the full timeout for silence.
		rs232->waitForReadyRead(waitMs);
	}
	if (rs232->bytesAvailable() > 0)
		responseBytes += rs232->readAll();
	if (responseBytes.isEmpty())
	{
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		const qint64 last = last_read_timeout_log_ms.value(current_cmd, 0);
		if (now - last >= 5000)
		{
			qWarning("[XRAY][SERIAL][RX] No bytes received for '%s' within %lld ms on '%s': %s",
				qPrintable(current_cmd), responseTimer.elapsed(), qPrintable(rs232->portName()), qPrintable(rs232->errorString()));
			last_read_timeout_log_ms.insert(current_cmd, now);
		}
		return QString();
	}
	const QString rawResponse = QString::fromLocal8Bit(responseBytes);
	if (ShouldLogXRayCommand(current_cmd))
		qInfo("[XRAY][SERIAL][RX] %s bytes=%s <- '%s'", qPrintable(current_cmd),
			responseBytes.toHex(' ').constData(), qPrintable(rawResponse.trimmed()));
	const QString normalizedResponse = rawResponse.trimmed();
	if (normalizedResponse.startsWith("ERR", Qt::CaseInsensitive))
		return normalizedResponse;
	const int firstSpace = rawResponse.indexOf(' ');
	return firstSpace >= 0 ? rawResponse.mid(firstSpace + 1) : rawResponse;
}

void XRay::MoveToThread()
{
	this->moveToThread(&subthread);
}

