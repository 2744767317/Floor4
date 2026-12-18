#include "hdcbct.h"
#include "displaytransform.h"

#include <QFileDialog>
#include <QMessageBox>
#include <QImage>
#include <QPixmap>
#include <QByteArray>
#include <QElapsedTimer>
#include <QStringList>
#include <QThread>
#include <QEvent>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QTimer>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileInfo>
#include <QDateTime>
#include <QProcess>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QTableWidget>
#include <QHeaderView>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QSettings>
#include <QScrollArea>
#include <QFrame>
#include <QTextStream>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>


static QMap<int, QString> binning_map{
    {0, "1x1"}, {1, "2x2"}
};

static QMap<int, QString> appmode_name_map{
    {0, "Contact (0)"},
    {1, "Magnification (1)"},
    {2, "Stereo (2)"},
    {3, "Tomo (3)"}
};

static QMap<int, QString> expmode_name_map{
    {0, "Normal (0)"},
    {1, "Manual (1)"},
    {2, "AEC (2)"},
    {3, "Tomo manual (3)"},
    {4, "Tomo AEC (4)"}
};

static QMap<int, QString> tube_status_map{
    {0, "Waiting for warm-up"},
    {1, "Warm-up in progress"},
    {2, "Ready (X-rays off)"},
    {3, "X-Rays are being emitted"},
    {4, "Oberload protection is activated"},
    {5, "X-Ray cannot be emitted"},
    {6, "Self-test in progress"}
};

static QMap<int, int> detector_mode_map{
    {0, Detector::Mode_Contact_Normal_Bin1},
    {1, Detector::Mode_Magnification_Normal_Bin1},
    {2, Detector::Mode_Stereo_Normal_Bin1},
    {3, Detector::Mode_Tomo_Normal_Bin2},
    {4, Detector::Mode_Contact_Manual_Bin1},
    {5, Detector::Mode_Contact_AEC_Bin2},
    {6, Detector::Mode_Magnification_Manual_Bin1},
    {7, Detector::Mode_Magnification_AEC_Bin2},
    {8, Detector::Mode_Stereo_Manual_Bin1},
    {9, Detector::Mode_Tomo_Manual_Bin2},
    {10, Detector::Mode_Tomo_AEC_Bin2},
};

int scram = 0;
static const int activity_column = 4;
static constexpr int kLocalGainCorrectionFlag = 0x40000000;
static constexpr int kLocalOffsetCorrectionFlag = 0x10000000;
static constexpr int kLocalDefectCorrectionFlag = 0x08000000;
static constexpr int kLocalGainCalibrationFlag = 0x20000000;
static const QList<int> localGainDefaultExposureMs{ 100, 200, 300, 400, 500, 700, 900, 1100, 1500, 2000 };

struct DefectPlanSummary
{
	int stageCount = 0;
	int exposureMs = 0;
	int framesPerStage = 0;
	QStringList stageDescriptions;
};

struct GainPlanSummary
{
	int pointCount = 0;
	qint64 configuredFrames = 0;
	QStringList pointDescriptions;
};

static bool ReadDefectPlan(const QString& path, const QString& sdkWorkdir,
	DefectPlanSummary& summary, QString& error)
{
	if (path.trimmed().isEmpty() || !QFileInfo(path).isFile())
	{
		error = QStringLiteral("请先选择存在的 Defect 采集计划 INI 文件。");
		return false;
	}
	const QString sdkConfigPath = QDir(sdkWorkdir).filePath(QStringLiteral("iDetectorConfig.ini"));
	if (sdkWorkdir.trimmed().isEmpty() || !QFileInfo(sdkConfigPath).isFile())
	{
		error = QStringLiteral("当前 SDK 工作目录缺少 iDetectorConfig.ini；Defect 计划无法与 SDK 参数核对。");
		return false;
	}

	QSettings settings(path, QSettings::IniFormat);
	settings.beginGroup(QStringLiteral("Defect"));
	bool stageCountOk = false;
	bool exposureOk = false;
	bool framesOk = false;
	summary.stageCount = settings.value(QStringLiteral("Number")).toInt(&stageCountOk);
	summary.exposureMs = settings.value(QStringLiteral("MainExpTime")).toInt(&exposureOk);
	summary.framesPerStage = settings.value(QStringLiteral("FrameNumber")).toInt(&framesOk);
	if (!stageCountOk || !exposureOk || !framesOk || summary.stageCount <= 0 ||
		summary.exposureMs <= 0 || summary.framesPerStage <= 0)
	{
		error = QStringLiteral("INI 的 [Defect] 段必须包含大于 0 的 Number、MainExpTime 和 FrameNumber。");
		return false;
	}
	if (summary.framesPerStage != 1)
	{
		error = QStringLiteral("当前 Defect SDK 图像选择流程按每阶段一帧实现；FrameNumber 必须为 1。其他帧数尚未接入对应的图像选择逻辑。");
		return false;
	}
	if (summary.stageCount > 3)
	{
		error = QStringLiteral("当前 SDK Defect 参数只定义了 3 个曝光点；采集计划 Number 不能超过 3。");
		return false;
	}

	QSettings sdkSettings(sdkConfigPath, QSettings::IniFormat);
	sdkSettings.beginGroup(QStringLiteral("Defect"));
	bool sdkExposureOk = false;
	bool sdkFramesOk = false;
	const int sdkExposureMs = sdkSettings.value(QStringLiteral("MainExpTime")).toInt(&sdkExposureOk);
	const int sdkFramesPerStage = sdkSettings.value(QStringLiteral("FrameNumber")).toInt(&sdkFramesOk);
	if (!sdkExposureOk || !sdkFramesOk || sdkExposureMs != summary.exposureMs ||
		sdkFramesPerStage != summary.framesPerStage)
	{
		error = QStringLiteral("Defect 的 CBCTcalib.ini 与 SDK iDetectorConfig.ini 必须使用相同的 MainExpTime 和 FrameNumber。当前采集计划为 %1 ms / %2 帧，SDK 配置为 %3 ms / %4 帧。")
			.arg(summary.exposureMs).arg(summary.framesPerStage)
			.arg(sdkExposureOk ? QString::number(sdkExposureMs) : QStringLiteral("缺失"))
			.arg(sdkFramesOk ? QString::number(sdkFramesPerStage) : QStringLiteral("缺失"));
		return false;
	}

	for (int index = 1; index <= summary.stageCount; ++index)
	{
		bool voltageOk = false;
		bool currentOk = false;
		bool sdkVoltageOk = false;
		const int voltage = settings.value(QStringLiteral("Voltage_%1").arg(index)).toInt(&voltageOk);
		const int current = settings.value(QStringLiteral("Current_%1").arg(index)).toInt(&currentOk);
		const int sdkVoltage = sdkSettings.value(QStringLiteral("KV%1").arg(index)).toInt(&sdkVoltageOk);
		const int gray = sdkSettings.value(QStringLiteral("Gray%1").arg(index)).toInt();
		if (!voltageOk || !currentOk || !sdkVoltageOk || voltage <= 0 || current <= 0 || gray <= 0)
		{
			error = QStringLiteral("CBCTcalib.ini 或 SDK iDetectorConfig.ini 的 Defect 第 %1 点缺少有效电压、电流或灰度目标。").arg(index);
			return false;
		}
		if (voltage != sdkVoltage)
		{
			error = QStringLiteral("Defect 第 %1 点电压不一致：CBCTcalib.ini 为 %2 kV，SDK iDetectorConfig.ini 的 KV%1 为 %3 kV。请先统一这两份计划。")
				.arg(index).arg(voltage).arg(sdkVoltage);
			return false;
		}
		summary.stageDescriptions.append(QStringLiteral("P%1 %2 kV / %3 µA / %4 ms / %5 帧，目标灰度 %6")
			.arg(index).arg(voltage).arg(current).arg(summary.exposureMs)
			.arg(summary.framesPerStage).arg(gray));
	}

	return true;
}

static bool ReadGainPlan(const QString& path, const QString& sdkWorkdir,
	GainPlanSummary& summary, QString& error)
{
	if (path.trimmed().isEmpty() || !QFileInfo(path).isFile())
	{
		error = QStringLiteral("请先选择存在的 Gain 采集计划 INI 文件。");
		return false;
	}
	const QString sdkConfigPath = QDir(sdkWorkdir).filePath(QStringLiteral("iDetectorConfig.ini"));
	if (sdkWorkdir.trimmed().isEmpty() || !QFileInfo(sdkConfigPath).isFile())
	{
		error = QStringLiteral("当前 SDK 工作目录缺少 iDetectorConfig.ini；Gain 计划无法与 SDK 参数核对。");
		return false;
	}

	QSettings plan(path, QSettings::IniFormat);
	plan.beginGroup(QStringLiteral("Gain"));
	bool countOk = false;
	summary.pointCount = plan.value(QStringLiteral("Number")).toInt(&countOk);
	if (!countOk || summary.pointCount <= 0 || summary.pointCount > 64)
	{
		error = QStringLiteral("INI 的 [Gain] 段必须包含 1 到 64 个曝光点。");
		return false;
	}

	QSettings sdk(sdkConfigPath, QSettings::IniFormat);
	sdk.beginGroup(QStringLiteral("Gain2x2"));
	bool sdkCountOk = false;
	const int sdkPointCount = sdk.value(QStringLiteral("Number")).toInt(&sdkCountOk);
	if (!sdkCountOk || sdkPointCount != summary.pointCount)
	{
		error = QStringLiteral("Gain 点数不一致：CBCTcalib.ini 为 %1 点，SDK iDetectorConfig.ini 的 Gain2x2 为 %2 点。")
			.arg(summary.pointCount).arg(sdkCountOk ? QString::number(sdkPointCount) : QStringLiteral("缺失"));
		return false;
	}

	int lastTargetGray = 0;
	for (int index = 1; index <= summary.pointCount; ++index)
	{
		bool voltageOk = false;
		bool currentOk = false;
		bool exposureOk = false;
		bool framesOk = false;
		bool targetExposureOk = false;
		bool targetFramesOk = false;
		bool targetGrayOk = false;
		const int voltage = plan.value(QStringLiteral("Voltage_%1").arg(index)).toInt(&voltageOk);
		const int current = plan.value(QStringLiteral("Current_%1").arg(index)).toInt(&currentOk);
		const int exposure = plan.value(QStringLiteral("MainExpTime_%1").arg(index)).toInt(&exposureOk);
		const int frames = plan.value(QStringLiteral("FrameNumber_%1").arg(index)).toInt(&framesOk);
		const int sdkExposure = sdk.value(QStringLiteral("MainExpTime_%1").arg(index)).toInt(&targetExposureOk);
		const int sdkFrames = sdk.value(QStringLiteral("FrameNumber_%1").arg(index)).toInt(&targetFramesOk);
		const int targetGray = sdk.value(QStringLiteral("Gain_%1").arg(index)).toInt(&targetGrayOk);
		if (!voltageOk || !currentOk || !exposureOk || !framesOk ||
			!targetExposureOk || !targetFramesOk || !targetGrayOk || voltage <= 0 || current <= 0 ||
			exposure <= 0 || frames <= 0 || targetGray <= lastTargetGray || targetGray > 65535)
		{
			error = QStringLiteral("Gain 第 %1 点在 CBCTcalib.ini 或 SDK iDetectorConfig.ini 中缺少有效的电压、电流、曝光、帧数或递增灰度目标。")
				.arg(index);
			return false;
		}
		if (exposure != sdkExposure || frames != sdkFrames)
		{
			error = QStringLiteral("Gain 第 %1 点参数不一致：CBCTcalib.ini 为 %2 ms / %3 帧，SDK iDetectorConfig.ini 为 %4 ms / %5 帧。请先统一两份计划。")
				.arg(index).arg(exposure).arg(frames).arg(sdkExposure).arg(sdkFrames);
			return false;
		}
		lastTargetGray = targetGray;
		summary.configuredFrames += frames;
		summary.pointDescriptions.append(QStringLiteral("P%1 %2 kV / %3 µA / %4 ms / %5 帧 → 灰度 %6")
			.arg(index).arg(voltage).arg(current).arg(exposure).arg(frames).arg(targetGray));
	}
	return true;
}

struct LocalGainCaptureState
{
	bool active = false;
	bool abortRequested = false;
	bool stageDispatched = false;
	int nextStage = 0;
	int voltage = 60;
	int current = 50;
	int framesPerStage = 4;
	int tomoFrames = 2;
	QDateTime stageStarted;
	QStringList directoriesBeforeStage;
	QString currentDirectory;
	QStringList stageDirectories;
	QString sessionDirectory;
	QString modelDirectory;
	int stableFilePolls = 0;
	QList<QWidget*> guardedControls;
	QList<bool> guardedControlsWereEnabled;
};

static QString FindHdcBctProjectRoot()
{
	QDir directory(QCoreApplication::applicationDirPath());
	for (int depth = 0; depth < 6; ++depth)
	{
		if (QFileInfo::exists(directory.filePath("template/test/gain/multipoint_gain.py")))
			return directory.absolutePath();
		if (!directory.cdUp())
			break;
	}
	return QString();
}

static QString FindLatestLocalGainModelDirectory()
{
	const QString projectRoot = FindHdcBctProjectRoot();
	if (projectRoot.isEmpty())
		return QString();
	const QDir sessions(QDir(projectRoot).filePath("template/test/gain/sessions"));
	const QFileInfoList sessionDirectories = sessions.entryInfoList(
		QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
	for (const QFileInfo& session : sessionDirectories)
	{
		const QString candidate = QDir(session.absoluteFilePath()).filePath("gainmodel");
		if (QFileInfo(QDir(candidate).filePath("metadata.json")).isFile() &&
			QFileInfo(QDir(candidate).filePath("level_images.npy")).isFile() &&
			QFileInfo(QDir(candidate).filePath("valid_mask.npy")).isFile())
			return candidate;
	}
	return QString();
}

static QString QuoteCsvField(QString value)
{
	value.replace('"', "\"\"");
	return QString("\"%1\"").arg(value);
}

static bool ResolveLocalGainPython(const QString& configuredPath, QString& pythonPath, QString& diagnostic)
{
	pythonPath = configuredPath.trimmed();
	if (pythonPath.isEmpty())
	{
		const QString bundledRuntime = QDir(QDir::homePath()).filePath(
			QStringLiteral(".cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe"));
		if (QFileInfo(bundledRuntime).isFile())
			pythonPath = bundledRuntime;
		else
			pythonPath = QStandardPaths::findExecutable("python.exe");
		if (pythonPath.isEmpty())
			pythonPath = QStandardPaths::findExecutable("python");
		if (pythonPath.isEmpty())
		{
			diagnostic = QStringLiteral("没有自动找到 Python；请选择已安装 NumPy 的 python.exe。程序会在出束前检查。" );
			return false;
		}
	}
	if (!QFileInfo(pythonPath).isFile())
		pythonPath = QStandardPaths::findExecutable(pythonPath);
	if (pythonPath.isEmpty() || !QFileInfo(pythonPath).isFile())
	{
		diagnostic = QStringLiteral("找不到所选 Python 程序，请重新选择 python.exe。" );
		return false;
	}

	QProcess probe;
	probe.start(pythonPath, { "-c", "import numpy; print(numpy.__version__)" });
	if (!probe.waitForStarted(5000))
	{
		diagnostic = QStringLiteral("无法启动 Python：%1").arg(probe.errorString());
		return false;
	}
	if (!probe.waitForFinished(15000))
	{
		probe.kill();
		probe.waitForFinished();
		diagnostic = QStringLiteral("Python/NumPy 检查超时；尚未开始采集。" );
		return false;
	}
	const QByteArray standardError = probe.readAllStandardError().trimmed();
	if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
	{
		const QString details = QString::fromLocal8Bit(standardError);
		diagnostic = QStringLiteral("所选 Python 无法导入 NumPy；尚未开始采集。%1")
			.arg(details.isEmpty() ? QString() : QStringLiteral("\n") + details);
		return false;
	}
	const QString version = QString::fromLocal8Bit(probe.readAllStandardOutput()).trimmed();
	diagnostic = QStringLiteral("Python 与 NumPy 可用（NumPy %1）。").arg(version);
	return true;
}

static void SetScramRequested(int value)
{
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&scram), value);
}

static int GetOffsetCorrectionOption(Detector* detector, int appmode)
{
    AttrResult expModeAttr{};
    detector->instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);

    const bool preOffset = (appmode == 3);
    if (expModeAttr.nVal == Enm_ExpMode_Null)
    {
        qInfo("Normal exposure mode: selecting software %s-offset correction",
            preOffset ? "pre" : "post");
        return preOffset ? Enm_CorrectOp_SW_PreOffset : Enm_CorrectOp_SW_PostOffset;
    }

    return preOffset ? Enm_CorrectOp_HW_PreOffset : Enm_CorrectOp_HW_PostOffset;
}


HDCBCT::HDCBCT(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::HDCBCTClass)
    , det(new Detector)
    , xsource(new XRay)
    , motor(new Motor)
{
    ui->setupUi(this);
	qInfo("[APP][STARTUP] Home/Correct UI setup started");
    SetupHomeAndCorrectPageLayoutAndStyle();
	qInfo("[APP][STARTUP] Home/Correct UI setup completed");
	qInfo("[APP][STARTUP] Acquire UI setup started");
    SetupAcquirePageLayoutAndStyle();
	qInfo("[APP][STARTUP] Acquire UI setup completed");
    UpdateCorrectionTemplateSourceHint();
    ui->tabWidget->setCurrentIndex(0);
	// Initialize Acquire-page targets without sending commands to the source.
	ui->sbTubeV->setRange(0, 130);
	ui->sbTubeV->setValue(60);
	ui->sbTubeV->setToolTip("X-ray acquisition targets: 1-130 kV. Select Dark-field mode to lock both targets at zero.");
	ui->sbExpTime->setValue(500);
	ui->sbTubeC->setRange(0, 300);
	ui->sbTubeC->setSingleStep(1);
	ui->sbTubeC->setValue(50);
	ui->sbTubeC->setToolTip("X-ray acquisition targets: 1-300 uA. Select Dark-field mode to lock both targets at zero.");
	lastTubeVoltage = ui->sbTubeV->value();
	lastTubeCurrent = ui->sbTubeC->value();
	if (darkFieldModeCheckBox)
	{
		connect(darkFieldModeCheckBox, &QCheckBox::toggled, this, [this](bool enabled)
		{
			if (enabled)
			{
				if (ui->sbTubeV->value() > 0 && ui->sbTubeC->value() > 0)
				{
					lastTubeVoltage = ui->sbTubeV->value();
					lastTubeCurrent = ui->sbTubeC->value();
				}
				ui->sbTubeV->setValue(0);
				ui->sbTubeC->setValue(0);
				ui->sbTubeV->setEnabled(false);
				ui->sbTubeC->setEnabled(false);
				ui->btnSingleAcq->setText(QStringLiteral("采集暗场"));
				if (darkFieldModeHint)
					darkFieldModeHint->setText(QStringLiteral("暗场模式：只请求探测器暗图流，不发 X 射线曝光脉冲；保存未校正 float32 原始帧。请先确认光源面板显示输出关闭，并先用少量帧现场验证 SDK 流程。"));
			}
			else
			{
				ui->sbTubeV->setEnabled(true);
				ui->sbTubeC->setEnabled(true);
				ui->sbTubeV->setValue(qBound(1, lastTubeVoltage, ui->sbTubeV->maximum()));
				ui->sbTubeC->setValue(qBound(1, lastTubeCurrent, ui->sbTubeC->maximum()));
				ui->btnSingleAcq->setText(QStringLiteral("Single Acquire"));
			}
			UpdateAcquisitionControls();
		});
	}
	auto updateDarkFieldHint = [this]()
	{
		if (!darkFieldModeHint || !darkFieldModeCheckBox)
			return;
		if (darkFieldModeCheckBox->isChecked())
		{
			darkFieldModeHint->setText(QStringLiteral("暗场模式：只请求探测器暗图流，不发 X 射线曝光脉冲；保存未校正 float32 原始帧。请先确认光源面板显示输出关闭，并先用少量帧现场验证 SDK 流程。"));
			return;
		}
		const bool hasZeroTarget = ui->sbTubeV->value() == 0 || ui->sbTubeC->value() == 0;
		if (hasZeroTarget)
			darkFieldModeHint->setText(QStringLiteral("当前有目标值为 0：请显式选择暗场模式，或将电压和电流都设为正值。"));
		else
			darkFieldModeHint->setText(QStringLiteral("普通采集使用正电压和正电流；暗场请显式选择“暗场采集”，只支持 Single Acquire。"));
	};
	connect(ui->sbTubeV, QOverload<int>::of(&QSpinBox::valueChanged), this, [updateDarkFieldHint](int) { updateDarkFieldHint(); });
	connect(ui->sbTubeC, QOverload<int>::of(&QSpinBox::valueChanged), this, [updateDarkFieldHint](int) { updateDarkFieldHint(); });
	connect(darkFieldModeCheckBox, &QCheckBox::toggled, this, [updateDarkFieldHint](bool) { updateDarkFieldHint(); });
	ui->lbXRayVoltage_2->setText("Measured: -- kV");
	ui->lbXRayCurrent_2->setText("Measured: -- uA");
	qInfo("[APP][ACQ] Initial UI targets: %d kV / %d uA, exposure=%d ms",
		ui->sbTubeV->value(), ui->sbTubeC->value(), ui->sbExpTime->value());
    
    this->tmpl_validity[0] = ui->lbOffsetStatus;
    this->tmpl_validity[1] = ui->lbDefectStatus;
    this->tmpl_validity[2] = ui->lbGainStatus;
    this->tmpl_validity[3] = ui->lbSingleGainStatus;

    this->tmpl_stage[0] = ui->leDefectStage;
    this->tmpl_stage[1] = ui->leGainStage;
    this->tmpl_stage[2] = ui->leDefectStage;

    this->tmpl_exp_time[0] = ui->leDefectExpTime;
    this->tmpl_exp_time[1] = ui->leGainExpTime;
    this->tmpl_exp_time[2] = ui->leSingleGainExpTime;

    this->tmpl_frame_number[0] = ui->leDetectFrameNum;
    this->tmpl_frame_number[1] = ui->leGainFrameNum;
    this->tmpl_frame_number[2] = ui->leSingleGainFrameNum;

    connect(ui->btnGetCorrectFile, &QPushButton::clicked, this, &HDCBCT::btnGetCorrectFile_clicked);
    if (QPushButton* sdkGainButton = ui->groupBox_6->findChild<QPushButton*>(QStringLiteral("btnGenerateSdkGain")))
        connect(sdkGainButton, &QPushButton::clicked, this, &HDCBCT::btnGenerateGain_clicked);

    connect(this, &HDCBCT::DetGenerateOffsetTmplSignal, det, &Detector::GenerateOffsetTmpl);
    connect(this, &HDCBCT::DetGenerateDefectTmplSignal, det, &Detector::GenerateDefectTmpl);
    connect(this, &HDCBCT::DetGenerateGainTmplSignal, det, &Detector::GenerateGainTmpl);
    connect(det, &Detector::TmplGenerationStageUpdateSignal, this, &HDCBCT::TmplGenerationStage_updated);
    connect(det, &Detector::TmplGenerationExpTimeUpdateSignal, this, &HDCBCT::TmplGenerationExpTime_updated);
    connect(det, &Detector::TmplGenerationFrameNumberUpdateSignal, this, &HDCBCT::TmplGenerationFrameNumber_updated);
    connect(det, &Detector::TmplGeneratedSignal, this, &HDCBCT::TmplGeneration_completed);

    status_on.setColor(QPalette::Background, QColor(0, 255, 0));
    status_run.setColor(QPalette::Background, QColor(255, 255, 0));
    status_off.setColor(QPalette::Background, QColor(255, 0, 0));
    ui->lbDetectorStatus->setText("Initialize first");
    ui->lbDetectorStatusColor->setPalette(status_off);
    ui->lbMotorStatus->setText("Initialize first");
    ui->lbMotorStatusColor->setPalette(status_off);
    ui->lbXRayStatus->setText("Initialize first");
    ui->lbXRayStatusColor->setPalette(status_off);
    ui->btnXRayWarm->setEnabled(false);
    ui->btnXRaySelfTest->setEnabled(false);
    
    det->MoveToThread();
    xsource->MoveToThread();
    motor->MoveToThread();

    // UI signal
    connect(ui->btnGetWorkdir, SIGNAL(clicked()), this, SLOT(btnGetWorkDir_clicked()));

    // Init signal
    connect(ui->btnInit, SIGNAL(clicked()), this, SLOT(btnInit_clicked()));
    connect(this, SIGNAL(XRayInitSignal(QString)), xsource, SLOT(Initialize(QString)));
    connect(xsource, SIGNAL(XRayInitializedSignal(int)), this, SLOT(CheckXRayInitStatus(int)));
    connect(this, SIGNAL(DetInitSignal(QString)), det, SLOT(Initialize(QString)));
    connect(det, SIGNAL(DetInitializedSignal(int)), this, SLOT(CheckDetInitStatus(int)));
    connect(this, SIGNAL(MotorInitSignal(QString)), motor, SLOT(Initialize(QString)));
    connect(motor, SIGNAL(MotorInitializedSignal(int)), this, SLOT(CheckMotorInitStatus(int)));
    connect(this, SIGNAL(InitCompleteSignal()), this, SLOT(CheckInitStatus()));
    // Destroy signal
    connect(this, SIGNAL(XRayDestroySignal()), xsource, SLOT(Destroy()), Qt::BlockingQueuedConnection);
    connect(this, SIGNAL(XRayMonitorStopSignal()), xsource, SLOT(StopTubeMonitor()));
    connect(this, SIGNAL(MotorDestroySignal()), motor, SLOT(Destroy()), Qt::BlockingQueuedConnection);
    connect(this, SIGNAL(DetDestroySignal()), det, SLOT(Destroy()), Qt::BlockingQueuedConnection);
    // message signal 
    connect(det, SIGNAL(ShowMessageSignal(int, QString)), this, SLOT(ShowMessage(int, QString)));
    connect(xsource, SIGNAL(ShowMessageSignal(int, QString)), this, SLOT(ShowMessage(int, QString)));

    det->StartThread();
    xsource->StartThread();
    motor->StartThread();
}


void HDCBCT::SetupHomeAndCorrectPageLayoutAndStyle()
{
    if (!ui || !ui->tabHome || !ui->tabCorrect)
        return;

    const QString pageStyle = QString::fromLatin1(R"(
        QWidget#tabHome, QWidget#tabCorrect {
            background-color: #f3f6fb;
            font-family: "Segoe UI";
            font-size: 10pt;
        }
        QWidget#tabHome QWidget, QWidget#tabCorrect QWidget {
            font-family: "Segoe UI";
            font-size: 10pt;
        }
        QWidget#tabHome QGroupBox, QWidget#tabCorrect QGroupBox {
            background-color: #ffffff;
            border: 1px solid #d8e1ec;
            border-radius: 10px;
            margin-top: 20px;
            padding-top: 9px;
            color: #1f2937;
            font-weight: 600;
        }
        QWidget#tabHome QGroupBox::title, QWidget#tabCorrect QGroupBox::title {
            subcontrol-origin: margin;
            subcontrol-position: top left;
            left: 14px;
            padding: 0 6px;
            color: #334155;
        }
        QWidget#tabHome QLabel, QWidget#tabCorrect QLabel {
            color: #334155;
        }
        QWidget#tabHome QLineEdit, QWidget#tabCorrect QLineEdit,
        QWidget#tabHome QSpinBox, QWidget#tabCorrect QSpinBox {
            min-height: 32px;
            max-height: 36px;
            padding: 2px 8px;
            border: 1px solid #cbd5e1;
            border-radius: 6px;
            background: #ffffff;
            selection-background-color: #2563eb;
        }
        QWidget#tabHome QLineEdit:focus, QWidget#tabCorrect QLineEdit:focus,
        QWidget#tabHome QSpinBox:focus, QWidget#tabCorrect QSpinBox:focus {
            border: 1px solid #3b82f6;
        }
        QWidget#tabHome QPushButton, QWidget#tabCorrect QPushButton {
            min-height: 40px;
            max-height: 42px;
            padding: 0 12px;
            border: 1px solid #cbd5e1;
            border-radius: 7px;
            background: #ffffff;
            color: #1f2937;
        }
        QWidget#tabHome QPushButton:hover, QWidget#tabCorrect QPushButton:hover {
            background: #eff6ff;
            border-color: #93c5fd;
        }
        QWidget#tabHome QTableWidget {
            border: 1px solid #d8e1ec;
            border-radius: 7px;
            background: #ffffff;
            alternate-background-color: #f8fafc;
            selection-background-color: #dbeafe;
            selection-color: #1e3a8a;
        }
        QWidget#tabHome QHeaderView::section {
            min-height: 32px;
            padding: 4px 8px;
            border: none;
            border-bottom: 1px solid #d8e1ec;
            background: #f8fafc;
            color: #334155;
            font-weight: 600;
        }
        QWidget#tabCorrect QLabel#lbOffsetStatus,
        QWidget#tabCorrect QLabel#lbDefectStatus,
        QWidget#tabCorrect QLabel#lbGainStatus,
        QWidget#tabCorrect QLabel#lbSingleGainStatus {
            min-width: 90px;
            padding: 5px 8px;
            border: 1px solid #dbeafe;
            border-radius: 6px;
            background: #eff6ff;
            color: #1e40af;
            font-weight: 600;
        }
    )");
    ui->tabHome->setStyleSheet(pageStyle);
    ui->tabCorrect->setStyleSheet(pageStyle);

    ui->groupBox->setTitle("Application mode");
    ui->groupBox_3->setTitle("Device status");
    ui->groupBox_2->setTitle("Stage control");
    ui->groupBox_4->setTitle("X-ray status");
    ui->groupBox_5->setTitle(QStringLiteral("1. Offset：本地模型待重做 / SDK兼容参考"));
    ui->groupBox_6->setTitle(QStringLiteral("3. Gain：本地优先 / SDK兼容参考"));
    ui->groupBox_7->setTitle(QStringLiteral("2. Defect：本地模型待重做 / SDK兼容参考"));
    ui->groupBox_8->setTitle("4. Single gain template");
    ui->label_2->setText("Work directory");
    ui->label_6->setText("Template plan INI");
    ui->btnGetWorkdir->setText("Browse...");
    ui->btnGetCorrectFile->setText("Browse...");
	ui->btnGenerateOffset->setText(QStringLiteral("生成 SDK兼容 Offset (.off)"));
	ui->btnGenerateDefect->setText(QStringLiteral("生成 SDK兼容 Defect (.dft)"));

    QVBoxLayout* homeLayout = new QVBoxLayout(ui->tabHome);
    homeLayout->setContentsMargins(18, 18, 18, 18);
    homeLayout->setSpacing(14);
    homeLayout->addWidget(ui->layoutWidget_4);

    QHBoxLayout* homeTopRow = new QHBoxLayout();
    homeTopRow->setContentsMargins(0, 0, 0, 0);
    homeTopRow->setSpacing(12);
    homeTopRow->addWidget(ui->groupBox_3, 5);
    homeTopRow->addWidget(ui->groupBox_2, 3);
    homeTopRow->addWidget(ui->groupBox_4, 2);
    homeLayout->addLayout(homeTopRow);
    homeLayout->addWidget(ui->groupBox);
    homeLayout->addStretch(1);

    QHBoxLayout* workdirLayout = qobject_cast<QHBoxLayout*>(ui->layoutWidget_4->layout());
    if (workdirLayout)
    {
        workdirLayout->setContentsMargins(0, 0, 0, 0);
        workdirLayout->setSpacing(10);
        workdirLayout->setAlignment(ui->btnGetWorkdir, Qt::AlignRight | Qt::AlignVCenter);
        workdirLayout->setAlignment(ui->btnInit, Qt::AlignRight | Qt::AlignVCenter);
    }
    ui->leWorkdir->setMinimumWidth(160);
    ui->leWorkdir->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ui->btnGetWorkdir->setMinimumWidth(110);
    ui->btnInit->setMinimumWidth(130);

    QGridLayout* deviceLayout = new QGridLayout(ui->groupBox_3);
    deviceLayout->setContentsMargins(14, 24, 14, 12);
    deviceLayout->setHorizontalSpacing(12);
    deviceLayout->setVerticalSpacing(6);
    deviceLayout->addWidget(ui->layoutWidget_5, 0, 0);
    deviceLayout->addWidget(ui->layoutWidget_6, 0, 1);
    deviceLayout->addWidget(ui->layoutWidget_7, 1, 0, 1, 2);
    deviceLayout->addWidget(ui->layoutWidget_8, 2, 0, 1, 2);
    deviceLayout->addWidget(ui->btnXRayWarm, 3, 0);
    deviceLayout->addWidget(ui->btnXRaySelfTest, 3, 1);
    deviceLayout->setColumnStretch(0, 1);
    deviceLayout->setColumnStretch(1, 1);
    deviceLayout->setRowStretch(0, 1);
    deviceLayout->setRowStretch(1, 1);
    deviceLayout->setRowStretch(2, 1);
    ui->groupBox_3->setMinimumHeight(250);
    ui->groupBox_3->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    ui->btnXRayWarm->setMinimumWidth(150);
    ui->btnXRaySelfTest->setMinimumWidth(150);

    ui->layoutWidget_5->layout()->setContentsMargins(0, 0, 0, 0);
    ui->layoutWidget_6->layout()->setContentsMargins(0, 0, 0, 0);
    ui->layoutWidget_7->layout()->setContentsMargins(0, 0, 0, 0);
    ui->layoutWidget_8->layout()->setContentsMargins(0, 0, 0, 0);
    ui->gridLayout->setContentsMargins(12, 22, 12, 12);
    ui->gridLayout->setHorizontalSpacing(8);
    ui->gridLayout->setVerticalSpacing(8);
    ui->groupBox_2->setMinimumWidth(260);
    ui->groupBox_2->setMinimumHeight(170);
    ui->groupBox_4->setMinimumWidth(210);
    ui->groupBox_4->setMinimumHeight(170);
    ui->formLayout->setContentsMargins(14, 24, 14, 12);
    ui->formLayout->setHorizontalSpacing(12);
    ui->formLayout->setVerticalSpacing(10);

    QHBoxLayout* appModeRow = qobject_cast<QHBoxLayout*>(ui->groupBox->layout());
    if (appModeRow)
    {
        appModeRow->setContentsMargins(14, 24, 14, 14);
        appModeRow->setSpacing(12);
    }
    ui->groupBox->setMinimumHeight(280);
    ui->groupBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    ui->AppModeTable->setAlternatingRowColors(true);
    ui->AppModeTable->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ui->AppModeTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    for (int column = 1; column < ui->AppModeTable->columnCount(); ++column)
        ui->AppModeTable->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Stretch);
    ui->btnModeActivate->setMinimumWidth(150);
    ui->btnEditAppMode2->setMinimumWidth(150);

    auto* correctionPageLayout = new QVBoxLayout(ui->tabCorrect);
    correctionPageLayout->setContentsMargins(18, 18, 18, 18);
    correctionPageLayout->setSpacing(10);
    correctionPageLayout->addWidget(ui->layoutWidget_9);
    auto* correctionScroll = new QScrollArea(ui->tabCorrect);
    correctionScroll->setObjectName(QStringLiteral("correctionTemplateScroll"));
    correctionScroll->setWidgetResizable(true);
    correctionScroll->setFrameShape(QFrame::NoFrame);
    correctionScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* correctionContents = new QWidget(correctionScroll);
    auto* correctionLayout = new QVBoxLayout(correctionContents);
    correctionLayout->setContentsMargins(0, 0, 0, 0);
    correctionLayout->setSpacing(14);
    correctionScroll->setWidget(correctionContents);

    // Keep the SDK Gain workflow as an explicitly separate compatibility path;
    // the local JSON/NPY model is the primary Gain workflow on this page.
    for (QWidget* oldGainWidget : {
        static_cast<QWidget*>(ui->label_7), static_cast<QWidget*>(ui->label_8),
        static_cast<QWidget*>(ui->label_9), static_cast<QWidget*>(ui->label_16),
        static_cast<QWidget*>(ui->leGainStage), static_cast<QWidget*>(ui->leGainExpTime),
        static_cast<QWidget*>(ui->leGainFrameNum), static_cast<QWidget*>(ui->lbGainStatus),
        static_cast<QWidget*>(ui->btnGenerateGain) })
        oldGainWidget->hide();
    if (QLayout* oldGainLayout = ui->groupBox_6->layout())
        delete oldGainLayout;
    ui->groupBox_6->setTitle(QStringLiteral("3. Gain：本地模型优先"));
    ui->groupBox_8->hide(); // Legacy SDK SingleGain is not part of this workflow.

    auto* localGainLayout = new QVBoxLayout(ui->groupBox_6);
    localGainLayout->setContentsMargins(16, 25, 16, 12);
    localGainLayout->setSpacing(8);

    auto* sdkGainPanel = new QWidget(ui->groupBox_6);
    sdkGainPanel->setObjectName(QStringLiteral("sdkGainGenerationPanel"));
    auto* sdkGainLayout = new QVBoxLayout(sdkGainPanel);
    sdkGainLayout->setContentsMargins(0, 0, 0, 0);
    sdkGainLayout->setSpacing(6);
    auto* sdkGainDescription = new QLabel(
        QStringLiteral("兼容参考：此流程由 iRay SDK 生成原生 .gn，不会生成本地 JSON/NPY 模型。HDCBCT 读取 CBCTcalib.ini 的光源计划并控制 X-ray；SDK Gain2x2 灰度目标和帧数来自当前工作目录的 iDetectorConfig.ini。当前目标以本地模型为主。"),
        sdkGainPanel);
    sdkGainDescription->setWordWrap(true);
    sdkGainDescription->setStyleSheet(QStringLiteral("color:#334155;"));
    sdkGainLayout->addWidget(sdkGainDescription);

    auto* sdkGainPlanHint = new QLabel(QStringLiteral("先选择模板计划 INI；生成前会校验两份配置并显示曝光计划。"), sdkGainPanel);
    sdkGainPlanHint->setObjectName(QStringLiteral("lbSdkGainPlanHint"));
    sdkGainPlanHint->setWordWrap(true);
    sdkGainPlanHint->setStyleSheet(QStringLiteral("color:#475569;"));
    sdkGainLayout->addWidget(sdkGainPlanHint);

    auto* sdkGainAction = new QWidget(sdkGainPanel);
    auto* sdkGainActionLayout = new QHBoxLayout(sdkGainAction);
    sdkGainActionLayout->setContentsMargins(0, 0, 0, 0);
    sdkGainActionLayout->setSpacing(8);
    auto* sdkGainStatusLabel = new QLabel(QStringLiteral("SDK validity"), sdkGainAction);
    ui->lbGainStatus->setParent(sdkGainAction);
    ui->lbGainStatus->show();
    ui->lbGainStatus->setMinimumWidth(70);
    auto* sdkGainButton = new QPushButton(QStringLiteral("生成 SDK兼容 Gain (.gn)…"), sdkGainAction);
    sdkGainButton->setObjectName(QStringLiteral("btnGenerateSdkGain"));
    sdkGainButton->setMinimumWidth(210);
    auto* sdkGainProgress = new QWidget(sdkGainAction);
    auto* sdkGainProgressLayout = new QHBoxLayout(sdkGainProgress);
    sdkGainProgressLayout->setContentsMargins(0, 0, 0, 0);
    sdkGainProgressLayout->setSpacing(4);
    ui->leGainStage->setParent(sdkGainProgress);
    ui->leGainExpTime->setParent(sdkGainProgress);
    ui->leGainFrameNum->setParent(sdkGainProgress);
    for (QLineEdit* progressField : { ui->leGainStage, ui->leGainExpTime, ui->leGainFrameNum })
    {
        progressField->setReadOnly(true);
        progressField->show();
        progressField->setMaximumWidth(110);
    }
    sdkGainProgressLayout->addWidget(new QLabel(QStringLiteral("进度"), sdkGainProgress));
    sdkGainProgressLayout->addWidget(ui->leGainStage);
    sdkGainProgressLayout->addWidget(new QLabel(QStringLiteral("曝光"), sdkGainProgress));
    sdkGainProgressLayout->addWidget(ui->leGainExpTime);
    sdkGainProgressLayout->addWidget(new QLabel(QStringLiteral("帧数"), sdkGainProgress));
    sdkGainProgressLayout->addWidget(ui->leGainFrameNum);
    sdkGainActionLayout->addWidget(sdkGainStatusLabel);
    sdkGainActionLayout->addWidget(ui->lbGainStatus);
    sdkGainActionLayout->addWidget(sdkGainProgress, 1);
    sdkGainActionLayout->addWidget(sdkGainButton);
    sdkGainLayout->addWidget(sdkGainAction);

    auto* localGainConfig = new QWidget(ui->groupBox_6);
    auto* localGainConfigLayout = new QGridLayout(localGainConfig);
    localGainConfigLayout->setContentsMargins(0, 0, 0, 0);
    localGainConfigLayout->setHorizontalSpacing(8);
    localGainConfigLayout->setVerticalSpacing(4);
    auto* localGainVoltageLabel = new QLabel(QStringLiteral("管电压"), localGainConfig);
    auto* localGainVoltage = new QSpinBox(localGainConfig);
    localGainVoltage->setObjectName("localGainVoltage");
    localGainVoltage->setRange(60, 90);
    localGainVoltage->setValue(60);
    localGainVoltage->setSuffix(" kV");
    auto* localGainCurrentLabel = new QLabel(QStringLiteral("管电流"), localGainConfig);
    auto* localGainCurrent = new QSpinBox(localGainConfig);
    localGainCurrent->setObjectName("localGainCurrent");
    localGainCurrent->setRange(40, 50);
    localGainCurrent->setSingleStep(10);
    localGainCurrent->setValue(50);
    localGainCurrent->setSuffix(" uA");
    auto* localGainFramesLabel = new QLabel(QStringLiteral("每档帧数"), localGainConfig);
    auto* localGainFrames = new QSpinBox(localGainConfig);
    localGainFrames->setObjectName("localGainFrames");
    localGainFrames->setRange(2, 16);
    localGainFrames->setSingleStep(2);
    localGainFrames->setValue(4);
    localGainConfigLayout->addWidget(localGainVoltageLabel, 0, 0);
    localGainConfigLayout->addWidget(localGainVoltage, 0, 1);
    localGainConfigLayout->addWidget(localGainCurrentLabel, 0, 2);
    localGainConfigLayout->addWidget(localGainCurrent, 0, 3);
    localGainConfigLayout->addWidget(localGainFramesLabel, 0, 4);
    localGainConfigLayout->addWidget(localGainFrames, 0, 5);
    localGainConfigLayout->setColumnStretch(6, 1);
    localGainConfig->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    localGainLayout->addWidget(localGainConfig);

    auto* localGainInstructions = new QLabel(
		QStringLiteral("本地实验路径：每档多帧取平均，再做逐像素分段线性校正；只生成 JSON/NPY 模型，不是 SDK .gn。\n"
			"采集：无遮挡平场；固定 Filter1Mode4-1 / Tomo_Manual / 2×2、几何、电压和电流，只递增曝光。下表曝光是可编辑起始值，须按现场批准方案确认。\n"
			"应用：本地模型需单独选择；因为训练时关闭了 SDK 校正，不能与 SDK Offset/Defect/Gain 同时启用。"), ui->groupBox_6);
    localGainInstructions->setWordWrap(true);
    localGainInstructions->setMaximumHeight(60);
    localGainInstructions->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    localGainLayout->addWidget(localGainInstructions);

    auto* localGainTable = new QTableWidget(10, 4, ui->groupBox_6);
    localGainTable->setObjectName("localGainStages");
    localGainTable->setHorizontalHeaderLabels({ QStringLiteral("档位"), QStringLiteral("曝光时间（ms）"), QStringLiteral("状态"), QStringLiteral("原始图像目录") });
    localGainTable->verticalHeader()->setVisible(false);
    localGainTable->setAlternatingRowColors(true);
    localGainTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    localGainTable->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    localGainTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    localGainTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    localGainTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    localGainTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    for (int row = 0; row < localGainDefaultExposureMs.size(); ++row)
    {
        auto* stageItem = new QTableWidgetItem(QString("D%1").arg(row + 1, 2, 10, QChar('0')));
        auto* exposureItem = new QTableWidgetItem(QString::number(localGainDefaultExposureMs[row]));
        auto* statusItem = new QTableWidgetItem(QStringLiteral("待采集"));
        auto* directoryItem = new QTableWidgetItem("-");
        stageItem->setFlags(stageItem->flags() & ~Qt::ItemIsEditable);
        statusItem->setFlags(statusItem->flags() & ~Qt::ItemIsEditable);
        directoryItem->setFlags(directoryItem->flags() & ~Qt::ItemIsEditable);
        localGainTable->setItem(row, 0, stageItem);
        localGainTable->setItem(row, 1, exposureItem);
        localGainTable->setItem(row, 2, statusItem);
        localGainTable->setItem(row, 3, directoryItem);
        localGainTable->setRowHeight(row, 24);
    }
    localGainTable->setMinimumHeight(270);
    localGainTable->setMaximumHeight(290);
    localGainLayout->addWidget(localGainTable, 1);

    auto* localGainButtons = new QWidget(ui->groupBox_6);
    localGainButtons->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* localGainButtonsLayout = new QHBoxLayout(localGainButtons);
    localGainButtonsLayout->setContentsMargins(0, 0, 0, 0);
    auto* captureGainButton = new QPushButton(QStringLiteral("采集 10 档"), localGainButtons);
    captureGainButton->setObjectName("btnCaptureLocalGain");
    auto* fitGainButton = new QPushButton(QStringLiteral("生成本地模板"), localGainButtons);
    fitGainButton->setObjectName("btnBuildLocalGain");
    fitGainButton->setEnabled(false);
    auto* applyGainButton = new QPushButton(QStringLiteral("校正一张 MHD 并另存…"), localGainButtons);
    applyGainButton->setObjectName("btnApplyLocalGain");
    applyGainButton->setEnabled(false);
    localGainButtonsLayout->addWidget(captureGainButton);
    localGainButtonsLayout->addWidget(fitGainButton);
    localGainButtonsLayout->addWidget(applyGainButton);
    localGainLayout->addWidget(localGainButtons);

    auto* localGainPythonRow = new QWidget(ui->groupBox_6);
    localGainPythonRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* localGainPythonLayout = new QHBoxLayout(localGainPythonRow);
    localGainPythonLayout->setContentsMargins(0, 0, 0, 0);
    auto* localGainPythonLabel = new QLabel(QStringLiteral("Python 程序"), localGainPythonRow);
    auto* localGainPython = new QLineEdit(localGainPythonRow);
    localGainPython->setObjectName("localGainPythonPath");
    localGainPython->setPlaceholderText(QStringLiteral("首次使用：选择已安装 NumPy 的 python.exe"));
    QSettings localGainSettings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
    localGainPython->setText(localGainSettings.value(QStringLiteral("LocalGain/PythonExecutable")).toString());
    if (localGainPython->text().trimmed().isEmpty())
    {
        const QString bundledRuntime = QDir(QDir::homePath()).filePath(
            QStringLiteral(".cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe"));
        QString detectedPython = QFileInfo(bundledRuntime).isFile()
            ? bundledRuntime : QStandardPaths::findExecutable("python.exe");
        if (detectedPython.isEmpty())
            detectedPython = QStandardPaths::findExecutable("python");
        localGainPython->setText(detectedPython);
    }
    auto* browsePythonButton = new QPushButton(QStringLiteral("选择 Python…"), localGainPythonRow);
    browsePythonButton->setObjectName("btnBrowseLocalGainPython");
    localGainPythonLayout->addWidget(localGainPythonLabel);
    localGainPythonLayout->addWidget(localGainPython, 1);
    localGainPythonLayout->addWidget(browsePythonButton);
    localGainLayout->addWidget(localGainPythonRow);

    auto* localGainStatus = new QLabel(QStringLiteral("十档采集前会检查 Python/NumPy；只有完成真实采集后才能拟合。"), ui->groupBox_6);
    localGainStatus->setObjectName("lbLocalGainStatus");
    localGainStatus->setWordWrap(true);
    localGainStatus->setMinimumHeight(34);
    localGainStatus->setMaximumHeight(40);
    localGainStatus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    localGainLayout->addWidget(localGainStatus);

    auto* localGainLog = new QPlainTextEdit(ui->groupBox_6);
    localGainLog->setObjectName("localGainLog");
    localGainLog->setReadOnly(true);
    localGainLog->setMaximumHeight(48);
    localGainLog->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    localGainLog->setPlaceholderText(QStringLiteral("这里显示拟合结果、有效像素比例和前后均匀性指标。"));
    localGainLayout->addWidget(localGainLog);
	// The Correct page exposes the local JSON/NPY workflow only. SDK-native
	// templates remain an explicit compatibility choice on the Acquire page.
	sdkGainPanel->hide();

    auto localGainState = std::make_shared<LocalGainCaptureState>();
    auto* localGainTimer = new QTimer(ui->groupBox_6);
    localGainTimer->setInterval(500);
    auto* localGainProcess = new QProcess(ui->groupBox_6);

	// Replace the legacy SDK Offset controls with the local JSON/NPY workflow.
	for (QWidget* child : ui->groupBox_5->findChildren<QWidget*>()) child->hide();
	if (QLayout* oldOffsetLayout = ui->groupBox_5->layout()) delete oldOffsetLayout;
	ui->groupBox_5->setTitle(QStringLiteral("1. Offset：本地 JSON/NPY"));
	auto* localOffsetLayout = new QVBoxLayout(ui->groupBox_5);
	localOffsetLayout->setContentsMargins(16, 25, 16, 12);
	auto* localOffsetInfo = new QLabel(QStringLiteral("至少 16 帧、确认 X 射线关闭、同几何的未映射暗场。输出逐像素暗电平残差与 JSON 来源清单。"), ui->groupBox_5);
	localOffsetInfo->setWordWrap(true);
	auto* localOffsetBuild = new QPushButton(QStringLiteral("从暗场清单生成本地 Offset…"), ui->groupBox_5);
	localOffsetBuild->setObjectName(QStringLiteral("btnBuildLocalOffset"));
	auto* localOffsetStatus = new QLabel(QStringLiteral("未设置本地 Offset 模型"), ui->groupBox_5);
	localOffsetStatus->setObjectName(QStringLiteral("lbLocalOffsetModelStatus"));
	localOffsetStatus->setWordWrap(true);
	localOffsetLayout->addWidget(localOffsetInfo);
	localOffsetLayout->addWidget(localOffsetBuild);
	localOffsetLayout->addWidget(localOffsetStatus);
	ui->groupBox_5->setMinimumHeight(170);
	ui->groupBox_5->setMaximumHeight(210);

	// Rebuild the legacy Defect card into a compact local JSON/NPY workflow.
	if (QLayout* oldDefectLayout = ui->groupBox_7->layout())
		delete oldDefectLayout;
	ui->groupBox_7->setTitle(QStringLiteral("2. Defect：本地 JSON/NPY"));
	auto* defectLayout = new QVBoxLayout(ui->groupBox_7);
	defectLayout->setContentsMargins(16, 25, 16, 12);
	defectLayout->setSpacing(8);

	auto* defectDescription = new QLabel(
		QStringLiteral("使用上方选择的校正 INI，按 SDK DefectInit → 逐帧采集 → 选择 → DefectGeneration 生成。\n"
			"这里仅显示计划和进度；不会修改现有 DFT 文件。"), ui->groupBox_7);
	defectDescription->setWordWrap(true);
	defectDescription->setObjectName(QStringLiteral("lbDefectDescription"));
	defectDescription->setStyleSheet(QStringLiteral("color:#64748b; font-size:9pt;"));
	defectLayout->addWidget(defectDescription);

	auto* defectPlan = new QWidget(ui->groupBox_7);
	auto* defectPlanLayout = new QGridLayout(defectPlan);
	defectPlanLayout->setContentsMargins(0, 0, 0, 0);
	defectPlanLayout->setHorizontalSpacing(8);
	defectPlanLayout->setVerticalSpacing(5);
	ui->label_13->setText(QStringLiteral("进度"));
	ui->label_14->setText(QStringLiteral("曝光时间"));
	ui->label_15->setText(QStringLiteral("每组帧数"));
	ui->label_19->setText(QStringLiteral("SDK 状态"));
	ui->leDefectStage->setReadOnly(true);
	ui->leDefectExpTime->setReadOnly(true);
	ui->leDetectFrameNum->setReadOnly(true);
	ui->leDefectStage->setPlaceholderText(QStringLiteral("选择 INI 后显示"));
	ui->leDefectExpTime->setPlaceholderText(QStringLiteral("由 INI 提供"));
	ui->leDetectFrameNum->setPlaceholderText(QStringLiteral("由 INI 提供"));
	ui->leDefectStage->setText(QString());
	ui->leDefectExpTime->setText(QString());
	ui->leDetectFrameNum->setText(QString());
	defectPlanLayout->addWidget(ui->label_13, 0, 0);
	defectPlanLayout->addWidget(ui->leDefectStage, 0, 1);
	defectPlanLayout->addWidget(ui->label_14, 0, 2);
	defectPlanLayout->addWidget(ui->leDefectExpTime, 0, 3);
	defectPlanLayout->addWidget(ui->label_15, 0, 4);
	defectPlanLayout->addWidget(ui->leDetectFrameNum, 0, 5);
	defectPlanLayout->setColumnStretch(6, 1);
	defectLayout->addWidget(defectPlan);

	auto* defectPlanHint = new QLabel(QStringLiteral("尚未选择 Defect 采集 INI"), ui->groupBox_7);
	defectPlanHint->setObjectName(QStringLiteral("lbDefectPlanHint"));
	defectPlanHint->setWordWrap(true);
	defectPlanHint->setStyleSheet(QStringLiteral("color:#475569;"));
	defectLayout->addWidget(defectPlanHint);

	auto* defectAction = new QWidget(ui->groupBox_7);
	auto* defectActionLayout = new QHBoxLayout(defectAction);
	defectActionLayout->setContentsMargins(0, 0, 0, 0);
	defectActionLayout->addWidget(ui->label_19);
	defectActionLayout->addWidget(ui->lbDefectStatus);
	defectActionLayout->addStretch(1);
	defectActionLayout->addWidget(ui->btnGenerateDefect);
	ui->btnGenerateDefect->setText(QStringLiteral("生成 SDK Defect"));
	ui->btnGenerateDefect->setMinimumWidth(150);
	ui->btnGenerateDefect->setEnabled(false);
	defectLayout->addWidget(defectAction);

	ui->groupBox_7->setMinimumHeight(210);
	ui->groupBox_7->setMaximumHeight(240);
	defectDescription->setText(QStringLiteral("使用同几何的重复暗场和平场拟合持续缺陷掩膜。生成结果是候选；必须审阅掩膜和修复效果。"));
	defectPlan->hide();
	defectPlanHint->hide();
	defectAction->hide();
	ui->btnGenerateDefect->hide();
	auto* localDefectBuild = new QPushButton(QStringLiteral("从暗场/平场清单生成本地 Defect…"), ui->groupBox_7);
	localDefectBuild->setObjectName(QStringLiteral("btnBuildLocalDefect"));
	auto* localDefectStatus = new QLabel(QStringLiteral("未设置本地 Defect 模型"), ui->groupBox_7);
	localDefectStatus->setObjectName(QStringLiteral("lbLocalDefectModelStatus"));
	localDefectStatus->setWordWrap(true);
	defectLayout->insertWidget(1, localDefectBuild);
	defectLayout->insertWidget(2, localDefectStatus);
	ui->groupBox_7->setMinimumHeight(170);
	ui->groupBox_7->setMaximumHeight(210);

	auto runLocalModelFit = [this, localGainPython](const QString& scriptRelative,
		const QStringList& args, const QString& settingsKey, QLabel* status)
	{
		const QString root = FindHdcBctProjectRoot();
		if (root.isEmpty() || !QFileInfo(localGainPython->text().trimmed()).isFile())
		{
			ShowMessage(2, QStringLiteral("请先选择有效的 Python 程序，并从工程目录启动软件。"));
			return;
		}
		QProcess process;
		process.setProgram(localGainPython->text().trimmed());
		process.setArguments(QStringList{ QDir(root).filePath(scriptRelative) } + args);
		process.setWorkingDirectory(root);
		status->setText(QStringLiteral("正在检查数据并生成本地模板候选…"));
		process.start();
		if (!process.waitForStarted(5000) || !process.waitForFinished(-1))
		{
			if (process.state() != QProcess::NotRunning) process.kill();
			ShowMessage(2, process.errorString());
			status->setText(QStringLiteral("拟合未完成；模型没有启用。"));
			return;
		}
		const QString output = QString::fromLocal8Bit(process.readAllStandardOutput() + process.readAllStandardError()).trimmed();
		if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
		{
			status->setText(QStringLiteral("拟合失败；模型没有启用。"));
			ShowMessage(2, output);
			return;
		}
		const auto match = QRegularExpression(QStringLiteral("(?:model created|candidate created):\\s*(.+?)(?:;|$)"), QRegularExpression::CaseInsensitiveOption).match(output);
		if (!match.hasMatch())
		{
			status->setText(QStringLiteral("脚本结束，但未找到模型目录；模型没有启用。"));
			ShowMessage(2, output);
			return;
		}
		const QString modelDirectory = match.captured(1).trimmed();
		QSettings settings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
		settings.setValue(settingsKey, modelDirectory);
		status->setText(QStringLiteral("本机模型目录：%1").arg(modelDirectory));
		if (settingsKey == QStringLiteral("LocalOffset/ModelDirectory") && localOffsetCorrectionCheckBox)
		{
			if (localGainCorrectionCheckBox) localGainCorrectionCheckBox->setChecked(false);
			localOffsetCorrectionCheckBox->setEnabled(true);
			localOffsetCorrectionCheckBox->setChecked(true);
		}
		if (settingsKey == QStringLiteral("LocalDefect/ModelDirectory") && localDefectCorrectionCheckBox)
		{
			localDefectCorrectionCheckBox->setEnabled(true);
			localDefectCorrectionCheckBox->setChecked(false);
		}
		ShowMessage(0, output);
	};
	connect(localOffsetBuild, &QPushButton::clicked, this,
		[this, localOffsetStatus, runLocalModelFit]()
	{
		if (QMessageBox::question(this, QStringLiteral("确认暗场来源"),
			QStringLiteral("请确认清单中的每一帧均在 X 射线输出关闭时采集，且属于相同探测器模式和几何。未确认无出束的帧不能用于 Offset。\n\n继续选择清单？"),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
			return;
		const QString manifest = QFileDialog::getOpenFileName(this, QStringLiteral("选择暗场 MHD 清单"),
			QDir(workdir).filePath("save"), QStringLiteral("CSV 清单 (*.csv)"));
		if (manifest.isEmpty()) return;
		const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz");
		const QString output = QDir(FindHdcBctProjectRoot()).filePath(QStringLiteral("template/test/offset/sessions/%1/offsetmodel").arg(stamp));
		runLocalModelFit(QStringLiteral("template/test/offset/local_offset.py"),
			{ "--manifest", manifest, "--output", output, "--confirmed-no-xray" },
			QStringLiteral("LocalOffset/ModelDirectory"), localOffsetStatus);
	});
	connect(localDefectBuild, &QPushButton::clicked, this,
		[this, localDefectStatus, runLocalModelFit]()
	{
		const QString dark = QFileDialog::getOpenFileName(this, QStringLiteral("选择重复暗场 MHD 清单"),
			QDir(workdir).filePath("save"), QStringLiteral("CSV 清单 (*.csv)"));
		if (dark.isEmpty()) return;
		const QString flat = QFileDialog::getOpenFileName(this, QStringLiteral("选择重复无遮挡平场 MHD 清单"),
			QFileInfo(dark).absolutePath(), QStringLiteral("CSV 清单 (*.csv)"));
		if (flat.isEmpty()) return;
		const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz");
		const QString output = QDir(FindHdcBctProjectRoot()).filePath(QStringLiteral("template/test/defect/sessions/%1/defectmodel").arg(stamp));
		runLocalModelFit(QStringLiteral("template/test/defect/local_defect.py"),
			{ "--dark-manifest", dark, "--flat-manifest", flat, "--output", output },
			QStringLiteral("LocalDefect/ModelDirectory"), localDefectStatus);
	});

    QGridLayout* templateGrid = new QGridLayout();
    templateGrid->setContentsMargins(0, 0, 0, 0);
    templateGrid->setHorizontalSpacing(14);
    templateGrid->setVerticalSpacing(14);
    templateGrid->addWidget(ui->groupBox_5, 0, 0);
    templateGrid->addWidget(ui->groupBox_7, 0, 1);
    templateGrid->addWidget(ui->groupBox_6, 1, 0, 1, 2);
    templateGrid->setColumnStretch(0, 1);
    templateGrid->setColumnStretch(1, 1);
    templateGrid->setRowStretch(0, 0);
    templateGrid->setRowStretch(1, 1);
    correctionLayout->addLayout(templateGrid, 1);
    correctionPageLayout->addWidget(correctionScroll, 1);

    QHBoxLayout* correctionFileLayout = qobject_cast<QHBoxLayout*>(ui->layoutWidget_9->layout());
    if (correctionFileLayout)
    {
        correctionFileLayout->setContentsMargins(0, 0, 0, 0);
        correctionFileLayout->setSpacing(10);
    }
    ui->leCorrectIni->setMinimumWidth(160);
    ui->leCorrectIni->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ui->btnGetCorrectFile->setMinimumWidth(110);

    const QList<QGroupBox*> templateCards = { ui->groupBox_5, ui->groupBox_7 };
    for (QGroupBox* card : templateCards)
    {
        card->setMinimumSize(360, 170);
        card->setMaximumHeight(198);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
        if (auto* form = qobject_cast<QFormLayout*>(card->layout()))
        {
            form->setContentsMargins(12, 22, 12, 10);
            form->setHorizontalSpacing(10);
            form->setVerticalSpacing(5);
            form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
            if (QPushButton* generateButton = card->findChild<QPushButton*>())
                form->setAlignment(generateButton, Qt::AlignRight | Qt::AlignVCenter);
        }
    }
	// The rebuilt Defect card has a short description and a plan summary row.
	// Keep enough vertical room after the generic card sizing above.
	ui->groupBox_7->setMinimumHeight(210);
	ui->groupBox_7->setMaximumHeight(240);
	ui->groupBox_6->setMinimumHeight(820);
	ui->groupBox_6->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    const QList<QPushButton*> correctionButtons = { ui->btnGenerateOffset, ui->btnGenerateDefect };
    for (QPushButton* button : correctionButtons)
    {
        button->setMinimumWidth(140);
        button->setMaximumWidth(190);
        button->setDefault(false);
    }

	auto setGainPlanControlsEnabled = [localGainTable, localGainVoltage, localGainCurrent,
		localGainFrames](bool enabled)
	{
		localGainTable->setEnabled(enabled);
		localGainVoltage->setEnabled(enabled);
		localGainCurrent->setEnabled(enabled);
		localGainFrames->setEnabled(enabled);
	};
	auto setGainHardwareControlsEnabled = [localGainState, ui = this->ui](bool enabled)
	{
		if (!enabled)
		{
			localGainState->guardedControls = {
				ui->btnInit, ui->btnGetWorkdir, ui->AppModeTable, ui->btnEditAppMode2, ui->btnModeActivate,
				ui->btnXRayWarm, ui->btnXRaySelfTest, ui->btnMoveOut, ui->btnMoveIn, ui->btnRotate,
				ui->sbRotateAngle, ui->btnMoveOut_2, ui->btnMoveIn_2, ui->btnRotate_2, ui->sbRotateAngle_2,
				ui->sbTubeC, ui->sbTubeV, ui->sbExpTime, ui->sbFrames, ui->sbAcqProjNum,
				ui->btnSingleAcq, ui->btnContinousAcq, ui->btnGenerateOffset, ui->btnGenerateDefect
				};
			localGainState->guardedControlsWereEnabled.clear();
			for (QWidget* control : localGainState->guardedControls)
			{
				localGainState->guardedControlsWereEnabled.append(control && control->isEnabled());
				if (control)
					control->setEnabled(false);
			}
			return;
		}
		for (int index = 0; index < localGainState->guardedControls.size(); ++index)
		{
			QWidget* control = localGainState->guardedControls[index];
			if (control && index < localGainState->guardedControlsWereEnabled.size())
				control->setEnabled(localGainState->guardedControlsWereEnabled[index]);
		}
		localGainState->guardedControls.clear();
		localGainState->guardedControlsWereEnabled.clear();
	};

	auto finishGainCapture = [localGainState, localGainTimer, captureGainButton, fitGainButton,
		applyGainButton, localGainStatus, setGainPlanControlsEnabled,
		setGainHardwareControlsEnabled](bool success, const QString& message)
	{
		localGainState->active = false;
		localGainTimer->stop();
		setGainPlanControlsEnabled(true);
		captureGainButton->setEnabled(true);
		fitGainButton->setEnabled(success);
		applyGainButton->setEnabled(!localGainState->modelDirectory.isEmpty());
		setGainHardwareControlsEnabled(true);
		localGainStatus->setText(message);
	};

	connect(browsePythonButton, &QPushButton::clicked, this, [this, localGainPython]()
	{
		const QString selected = QFileDialog::getOpenFileName(
			this, QStringLiteral("选择已安装 NumPy 的 Python 程序"), localGainPython->text().trimmed(), QStringLiteral("Python 程序 (python.exe);;所有文件 (*.*)"));
		if (!selected.isEmpty())
		{
			localGainPython->setText(selected);
			QSettings settings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
			settings.setValue(QStringLiteral("LocalGain/PythonExecutable"), selected);
		}
	});

	auto invalidateCapturedGainPlan = [localGainState, localGainTable, fitGainButton,
		applyGainButton, localGainStatus]()
	{
		if (localGainState->active ||
			(localGainState->stageDirectories.isEmpty() && localGainState->modelDirectory.isEmpty()))
			return;
		localGainState->stageDirectories.clear();
		localGainState->modelDirectory.clear();
		for (int row = 0; row < localGainTable->rowCount(); ++row)
		{
			localGainTable->item(row, 2)->setText(QStringLiteral("计划已变，需重采"));
			localGainTable->item(row, 3)->setText("-");
			localGainTable->item(row, 3)->setToolTip(QString());
		}
		fitGainButton->setEnabled(false);
		applyGainButton->setEnabled(false);
		localGainStatus->setText(QStringLiteral("采集参数已变更；请重新采完 10 档后再生成模板。"));
	};
	connect(localGainTable, &QTableWidget::cellChanged, this,
		[localGainTable, invalidateCapturedGainPlan](int, int column)
	{
		if (column == 1)
			invalidateCapturedGainPlan();
	});
	connect(localGainVoltage, QOverload<int>::of(&QSpinBox::valueChanged), this,
		[invalidateCapturedGainPlan](int) { invalidateCapturedGainPlan(); });
	connect(localGainCurrent, QOverload<int>::of(&QSpinBox::valueChanged), this,
		[invalidateCapturedGainPlan](int) { invalidateCapturedGainPlan(); });
	connect(localGainFrames, QOverload<int>::of(&QSpinBox::valueChanged), this,
		[invalidateCapturedGainPlan](int) { invalidateCapturedGainPlan(); });

	connect(captureGainButton, &QPushButton::clicked, this,
		[this, localGainState, localGainTimer, localGainTable, localGainVoltage, localGainCurrent,
		localGainFrames, localGainPython, captureGainButton, fitGainButton, applyGainButton, localGainStatus,
		setGainPlanControlsEnabled, setGainHardwareControlsEnabled,
		finishGainCapture]()
	{
		if (localGainState->active || localGainTimer->isActive())
			return;
		if (!det || !det->instance || !xsource || !xsource->initialized || !workdir_manager || workdir.isEmpty())
		{
			ShowMessage(2, QStringLiteral("请先连接探测器和光源，并在 Home 页选择工作目录，再采集 Gain。"));
			return;
		}
		if (livePreviewActive || livePreviewTransitionPending)
		{
			ShowMessage(2, QStringLiteral("请先停止实时预览，再开始 Gain 十档采集。"));
			return;
		}

		AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{}, tomoFramesAttr{};
		det->instance->GetAttr(Attr_State, stateAttr);
		det->instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
		det->instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
		det->instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
		det->instance->GetAttr(Attr_CurrentSubset, subsetAttr);
		det->instance->GetAttr(Cfg_TomoFrames, tomoFramesAttr);
		const QString subset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
		if (stateAttr.nVal != Enm_State_Ready || appModeAttr.nVal != Enm_Tomo ||
			expModeAttr.nVal != Enm_ExpMode_Tomo_Manual || binningAttr.nVal != Enm_Binning_2x2 ||
			subset != "Filter1Mode4-1" || active_appmode_row < 0)
		{
			ShowMessage(2, QStringLiteral("本地多点 Gain 使用软件的手动曝光握手链路，要求探测器就绪，并处于 Tomo_Manual / 2×2 / Filter1Mode4-1。当前：state=%1 AppMode=%2 ExpMode=%3 Binning=%4 Subset='%5'。未出束。")
				.arg(stateAttr.nVal).arg(appModeAttr.nVal).arg(expModeAttr.nVal).arg(binningAttr.nVal).arg(subset));
			return;
		}
		const int frames = localGainFrames->value();
		const int tomoFrames = tomoFramesAttr.nVal;
		if (tomoFrames <= 0 || frames < tomoFrames || frames % tomoFrames != 0)
		{
			ShowMessage(2, QStringLiteral("每档帧数（%1）必须是 Cfg_TomoFrames（%2）的整数倍。未出束。")
				.arg(frames).arg(tomoFrames));
			return;
		}
		const QString saveRoot = QDir(workdir).filePath("save");
		if (!QFileInfo(saveRoot).isDir())
		{
			ShowMessage(2, QStringLiteral("所选工作目录中找不到 save 文件夹：%1").arg(saveRoot));
			return;
		}

		QList<int> exposureTimes;
		QStringList exposureLabels;
		for (int row = 0; row < localGainTable->rowCount(); ++row)
		{
			bool ok = false;
			const int exposure = localGainTable->item(row, 1)->text().toInt(&ok);
			if (!ok || exposure <= 0 || exposure > 4000 || (!exposureTimes.isEmpty() && exposure <= exposureTimes.last()))
			{
				ShowMessage(2, QStringLiteral("曝光时间必须为正数、严格递增且不超过 4000 ms；D%1 不符合要求。")
					.arg(row + 1));
				return;
			}
			exposureTimes.append(exposure);
			exposureLabels.append(QString("D%1: %2 ms").arg(row + 1).arg(exposure));
		}

		const int voltage = localGainVoltage->value();
		const int current = localGainCurrent->value();
		const int totalPulses = frames * localGainTable->rowCount();
		QString python;
		QString pythonDiagnostic;
		if (!ResolveLocalGainPython(localGainPython->text(), python, pythonDiagnostic))
		{
			localGainStatus->setText(pythonDiagnostic);
			ShowMessage(2, pythonDiagnostic + QStringLiteral("\n请选择正确的 Python 后重试；没有启动任何曝光。"));
			return;
		}
		localGainPython->setText(python);
		QSettings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"))
			.setValue(QStringLiteral("LocalGain/PythonExecutable"), python);
		localGainStatus->setText(pythonDiagnostic);

		const QString projectRoot = FindHdcBctProjectRoot();
		const QString script = QDir(projectRoot).filePath("template/test/gain/multipoint_gain.py");
		if (projectRoot.isEmpty() || !QFileInfo(script).isFile())
		{
			ShowMessage(2, QStringLiteral("找不到本地 Gain 拟合脚本 template/test/gain/multipoint_gain.py。尚未出束。"));
			return;
		}

		const QString confirmation = QStringLiteral(
			"即将采集 10 档无遮挡平场，会实际发射 X 射线。\n\n"
			"探测器配置：%1 / Tomo_Manual / 2×2\n固定管电压/电流：%2 kV / %3 µA\n"
			"每档平均帧数：%4\n曝光计划：%5\n预计曝光次数：%6\n"
			"SDK Offset/Defect/Gain 校正均关闭；原始 MHD/RAW 保存到当前 WORKDIR\\save。\n\n"
			"请确认视野无遮挡、曝光参数符合现场流程、光源周边安全后再继续。")
			.arg(subset).arg(voltage).arg(current).arg(frames)
			.arg(exposureLabels.join(", ")).arg(totalPulses);
		if (QMessageBox::question(this, QStringLiteral("确认开始 Gain 十档曝光"), confirmation,
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
			return;

		const QString sessionsRoot = QDir(projectRoot).filePath("template/test/gain/sessions");
		QString sessionDirectory;
		for (int attempt = 0; attempt < 100; ++attempt)
		{
			const QString sessionName = QString("gain_%1").arg(
				QDateTime::currentDateTime().addMSecs(attempt).toString("yyyyMMdd_HHmmss_zzz"));
			sessionDirectory = QDir(sessionsRoot).filePath(sessionName);
			if (!QFileInfo::exists(sessionDirectory))
				break;
			sessionDirectory.clear();
		}
		if (sessionDirectory.isEmpty() || !QDir().mkpath(sessionDirectory))
		{
			ShowMessage(2, QStringLiteral("无法创建独立的 Gain 采集记录目录；没有启动曝光。"));
			return;
		}

		localGainState->active = true;
		localGainState->abortRequested = false;
		localGainState->stageDispatched = false;
		localGainState->nextStage = 0;
		localGainState->voltage = voltage;
		localGainState->current = current;
		localGainState->framesPerStage = frames;
		localGainState->tomoFrames = tomoFrames;
		localGainState->stageDirectories.clear();
		localGainState->sessionDirectory = sessionDirectory;
		localGainState->modelDirectory.clear();
		for (int row = 0; row < localGainTable->rowCount(); ++row)
		{
			localGainTable->item(row, 2)->setText(QStringLiteral("排队中"));
			localGainTable->item(row, 3)->setText("-");
			localGainTable->item(row, 3)->setToolTip(QString());
		}
		setGainPlanControlsEnabled(false);
		setGainHardwareControlsEnabled(false);
		captureGainButton->setEnabled(false);
		fitGainButton->setEnabled(false);
		applyGainButton->setEnabled(false);
		localGainStatus->setText(QStringLiteral("已确认采集计划，D01 即将开始。可随时按急停取消剩余档位。"));
		localGainTimer->start();
	});
	connect(ui->btnScram, &QPushButton::clicked, this, [localGainState, localGainStatus]()
	{
		if (!localGainState->active)
			return;
		localGainState->abortRequested = true;
		localGainStatus->setText(QStringLiteral("已请求急停；取消后续档位，正在等待探测器回到就绪状态。"));
	});

	connect(localGainTimer, &QTimer::timeout, this,
		[this, localGainState, localGainTimer, localGainTable, captureGainButton, fitGainButton,
		applyGainButton, localGainStatus, finishGainCapture]()
	{
		if (!localGainState->active)
		{
			localGainTimer->stop();
			return;
		}
		if (localGainState->abortRequested)
		{
			if (!det || !det->instance)
			{
				localGainStatus->setText(QStringLiteral("已请求急停，但暂时无法读取探测器状态；Gain 控件保持锁定。"));
				return;
			}
			AttrResult stoppedState{};
			det->instance->GetAttr(Attr_State, stoppedState);
			if (stoppedState.nVal != Enm_State_Ready)
			{
				localGainStatus->setText(QStringLiteral("急停已生效，正在等待探测器就绪；不会再启动后续档位。"));
				return;
			}
			if (localGainState->nextStage < localGainTable->rowCount())
				localGainTable->item(localGainState->nextStage, 2)->setText(QStringLiteral("已取消"));
			finishGainCapture(false, QStringLiteral("探测器已回到就绪状态，剩余档位已取消。重新开始前请确认光源已关闭。"));
			return;
		}
		if (localGainState->nextStage >= localGainTable->rowCount())
		{
			finishGainCapture(true, QStringLiteral("10 档原始图像已保存。请检查采集记录后点“生成本地模板”。记录目录：%1")
				.arg(localGainState->sessionDirectory));
			return;
		}
		const int row = localGainState->nextStage;
		if (!localGainState->stageDispatched)
		{
			const QString saveRoot = QDir(workdir).filePath("save");
			localGainState->directoriesBeforeStage = QDir(saveRoot).entryList(
				QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
			localGainState->stageStarted = QDateTime::currentDateTime();
			localGainState->currentDirectory.clear();
			localGainState->stableFilePolls = 0;
			localGainTable->item(row, 2)->setText(QStringLiteral("采集中"));
			localGainStatus->setText(QStringLiteral("正在采集 D%1/10，曝光 %2 ms；SDK 模板校正已关闭。")
				.arg(row + 1).arg(localGainTable->item(row, 1)->text()));
			const int exposure = localGainTable->item(row, 1)->text().toInt();
			localGainState->stageDispatched = true;
			SetScramRequested(0);
			emit SignalAcqSignal(localGainState->voltage, localGainState->current,
				exposure, localGainState->framesPerStage, kLocalGainCalibrationFlag);
			return;
		}

		const qint64 elapsedMs = localGainState->stageStarted.msecsTo(QDateTime::currentDateTime());
		const QString saveRoot = QDir(workdir).filePath("save");
		if (localGainState->currentDirectory.isEmpty())
		{
			const QStringList directoryNames = QDir(saveRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
			for (const QString& name : directoryNames)
			{
				if (localGainState->directoriesBeforeStage.contains(name))
					continue;
				const QString candidate = QDir(saveRoot).filePath(name);
				if (QFileInfo(candidate).lastModified() >= localGainState->stageStarted.addSecs(-1))
				{
					localGainState->currentDirectory = candidate;
					break;
				}
			}
			if (localGainState->currentDirectory.isEmpty() && elapsedMs > 30000)
			{
				localGainTable->item(row, 2)->setText(QStringLiteral("失败"));
				finishGainCapture(false, QStringLiteral("D%1 在 30 秒内未生成采集目录，已停止后续档位。请检查设备状态和日志。")
					.arg(row + 1));
				return;
			}
		}

		if (!localGainState->currentDirectory.isEmpty())
		{
			QDir folder(localGainState->currentDirectory);
			const QStringList headers = folder.entryList({ "*.mhd" }, QDir::Files, QDir::Name);
			const QStringList rawFiles = folder.entryList({ "*.raw" }, QDir::Files, QDir::Name);
			bool complete = headers.size() == localGainState->framesPerStage &&
				rawFiles.size() == localGainState->framesPerStage;
			const qint64 expectedBytes = 2340LL * 2952LL * sizeof(float);
			if (complete)
			{
				for (const QString& rawName : rawFiles)
				{
					if (QFileInfo(folder.filePath(rawName)).size() != expectedBytes)
					{
						complete = false;
						break;
					}
				}
			}
			localGainState->stableFilePolls = complete ? localGainState->stableFilePolls + 1 : 0;
			if (localGainState->stableFilePolls >= 2)
			{
				localGainState->stageDirectories.append(localGainState->currentDirectory);
				localGainTable->item(row, 2)->setText(QStringLiteral("已采集（%1 帧）").arg(headers.size()));
				localGainTable->item(row, 3)->setText(QFileInfo(localGainState->currentDirectory).fileName());
				localGainTable->item(row, 3)->setToolTip(localGainState->currentDirectory);
				++localGainState->nextStage;
				localGainState->stageDispatched = false;
				if (localGainState->nextStage == localGainTable->rowCount())
				{
					finishGainCapture(true, QStringLiteral("10 档均已保存，每档 %1 帧。生成模板时会逐档求平均，并按实测平场均值排序。记录目录：%2")
						.arg(localGainState->framesPerStage).arg(localGainState->sessionDirectory));
					return;
				}
				return; // Keep a short gap between intensity levels.
			}
			if (elapsedMs > 90000)
			{
				localGainTable->item(row, 2)->setText(QStringLiteral("RAW 未完整保存"));
				finishGainCapture(false, QStringLiteral("D%1 在 90 秒内未保存完整的 %2 组 MHD/RAW，已停止后续档位。")
					.arg(row + 1).arg(localGainState->framesPerStage));
				return;
			}
		}
	});

	connect(fitGainButton, &QPushButton::clicked, this,
		[this, localGainState, localGainTable, captureGainButton, fitGainButton, applyGainButton,
		localGainPython, localGainStatus, localGainLog, localGainProcess,
		setGainPlanControlsEnabled]()
	{
		if (localGainState->active || localGainState->stageDirectories.size() != localGainTable->rowCount())
		{
			ShowMessage(2, QStringLiteral("请先完成并保存全部 10 档，再生成模板。"));
			return;
		}
		const QString projectRoot = FindHdcBctProjectRoot();
		const QString script = QDir(projectRoot).filePath("template/test/gain/multipoint_gain.py");
		if (projectRoot.isEmpty() || !QFileInfo(script).isFile())
		{
			ShowMessage(2, QStringLiteral("找不到本地拟合脚本 template/test/gain/multipoint_gain.py。"));
			return;
		}
		QString python;
		QString pythonDiagnostic;
		if (!ResolveLocalGainPython(localGainPython->text(), python, pythonDiagnostic))
		{
			ShowMessage(2, pythonDiagnostic);
			return;
		}
		localGainPython->setText(python);
		const QString manifestPath = QDir(localGainState->sessionDirectory).filePath("flat_manifest.csv");
		QFile manifest(manifestPath);
		if (!manifest.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::NewOnly))
		{
			ShowMessage(2, QStringLiteral("无法创建 Gain 输入清单：%1").arg(manifestPath));
			return;
		}
		QTextStream stream(&manifest);
		stream.setCodec("UTF-8");
		stream << "stage,mhd\n";
		for (int stage = 0; stage < localGainState->stageDirectories.size(); ++stage)
		{
			const QDir folder(localGainState->stageDirectories[stage]);
			const QStringList headers = folder.entryList({ "*.mhd" }, QDir::Files, QDir::Name);
			if (headers.size() != localGainState->framesPerStage)
			{
				manifest.close();
				ShowMessage(2, QStringLiteral("D%1 采集帧数与记录不一致：应有 %2 个 MHD，实际找到 %3 个。")
					.arg(stage + 1).arg(localGainState->framesPerStage).arg(headers.size()));
				return;
			}
			for (const QString& header : headers)
				stream << QuoteCsvField(QString("D%1").arg(stage + 1, 2, 10, QChar('0'))) << ','
					<< QuoteCsvField(QDir::toNativeSeparators(folder.absoluteFilePath(header))) << '\n';
		}
		manifest.close();

		const QString modelDirectory = QDir(localGainState->sessionDirectory).filePath("gainmodel");
		if (QFileInfo::exists(modelDirectory))
		{
			ShowMessage(2, QStringLiteral("模板输出目录已存在，请重新采集一个批次：%1").arg(modelDirectory));
			return;
		}
		const QStringList arguments{
			script, "fit", "--manifest", manifestPath, "--output", modelDirectory,
			"--expected-levels", "10", "--saturation-value", "65535",
			"--min-valid-fraction", "0.90", "--chunk-rows", "16"
		};
		QSettings localModelSettings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
		QStringList fitArguments = arguments;
		const QString offsetModel = localModelSettings.value(QStringLiteral("LocalOffset/ModelDirectory")).toString().trimmed();
		const QString defectModel = localModelSettings.value(QStringLiteral("LocalDefect/ModelDirectory")).toString().trimmed();
		if (QFileInfo(QDir(offsetModel).filePath(QStringLiteral("offset_residual.npy"))).isFile())
			fitArguments << "--offset-model" << offsetModel;
		if (QFileInfo(QDir(defectModel).filePath(QStringLiteral("defect_mask.npy"))).isFile())
			fitArguments << "--defect-model" << defectModel;
		localGainLog->clear();
		localGainStatus->setText(QStringLiteral("正在拟合 10 档平场：检查尺寸、饱和像素和灰度递增性…"));
		setGainPlanControlsEnabled(false);
		captureGainButton->setEnabled(false);
		fitGainButton->setEnabled(false);
		applyGainButton->setEnabled(false);
		localGainProcess->setProperty("localGainOperation", "fit");
		localGainProcess->setProgram(python);
		localGainProcess->setArguments(fitArguments);
		localGainProcess->setWorkingDirectory(projectRoot);
		localGainProcess->start();
	});

	connect(applyGainButton, &QPushButton::clicked, this,
		[this, localGainState, localGainPython, localGainStatus, localGainLog, localGainProcess,
		captureGainButton, fitGainButton, applyGainButton, setGainPlanControlsEnabled]()
	{
		if (localGainState->modelDirectory.isEmpty() || localGainProcess->state() != QProcess::NotRunning)
			return;
		const QString input = QFileDialog::getOpenFileName(this, QStringLiteral("选择一张未参与拟合的对比图"), workdir, QStringLiteral("MHD 图像 (*.mhd)"));
		if (input.isEmpty())
			return;
		const QFileInfo inputInfo(input);
		const QString suggested = inputInfo.dir().filePath(inputInfo.completeBaseName() + "_local_gain.mhd");
		const QString output = QFileDialog::getSaveFileName(this, QStringLiteral("选择校正后图像的保存位置"), suggested, QStringLiteral("MHD 图像 (*.mhd)"));
		if (output.isEmpty())
			return;
		QString python;
		QString pythonDiagnostic;
		if (!ResolveLocalGainPython(localGainPython->text(), python, pythonDiagnostic))
		{
			ShowMessage(2, pythonDiagnostic);
			return;
		}
		localGainPython->setText(python);
		const QString projectRoot = FindHdcBctProjectRoot();
		const QString script = QDir(projectRoot).filePath("template/test/gain/multipoint_gain.py");
		localGainLog->clear();
		localGainStatus->setText(QStringLiteral("正在生成独立的校正后 MHD/RAW 副本…"));
		setGainPlanControlsEnabled(false);
		captureGainButton->setEnabled(false);
		fitGainButton->setEnabled(false);
		applyGainButton->setEnabled(false);
		localGainProcess->setProperty("localGainOperation", "apply");
		localGainProcess->setProgram(python);
		localGainProcess->setArguments({ script, "apply", "--model", localGainState->modelDirectory,
			"--input", input, "--output", output, "--chunk-rows", "16" });
		localGainProcess->setWorkingDirectory(projectRoot);
		localGainProcess->start();
	});

	connect(localGainProcess, &QProcess::readyReadStandardOutput, this,
		[localGainProcess, localGainLog]()
	{
		const QString output = QString::fromLocal8Bit(localGainProcess->readAllStandardOutput()).trimmed();
		if (!output.isEmpty())
			localGainLog->appendPlainText(output);
	});
	connect(localGainProcess, &QProcess::readyReadStandardError, this,
		[localGainProcess, localGainLog]()
	{
		const QString output = QString::fromLocal8Bit(localGainProcess->readAllStandardError()).trimmed();
		if (!output.isEmpty())
			localGainLog->appendPlainText(output);
	});
	connect(localGainProcess, &QProcess::errorOccurred, this,
		[this, localGainState, localGainProcess, localGainStatus, captureGainButton, fitGainButton,
		applyGainButton, setGainPlanControlsEnabled](QProcess::ProcessError error)
	{
		if (error != QProcess::FailedToStart)
			return;
		localGainStatus->setText(QStringLiteral("无法启动 Python：%1").arg(localGainProcess->errorString()));
		setGainPlanControlsEnabled(true);
		captureGainButton->setEnabled(true);
		fitGainButton->setEnabled(localGainState->stageDirectories.size() == 10);
		applyGainButton->setEnabled(!localGainState->modelDirectory.isEmpty());
	});
	connect(localGainProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
		[this, localGainState, localGainProcess, localGainStatus, captureGainButton, fitGainButton,
		applyGainButton, setGainPlanControlsEnabled](int exitCode, QProcess::ExitStatus exitStatus)
	{
		const bool succeeded = exitStatus == QProcess::NormalExit && exitCode == 0;
		const QString operation = localGainProcess->property("localGainOperation").toString();
		setGainPlanControlsEnabled(true);
		captureGainButton->setEnabled(true);
		fitGainButton->setEnabled(localGainState->stageDirectories.size() == 10 && !(succeeded && operation == "fit"));
		if (succeeded && operation == "fit")
		{
				localGainState->modelDirectory = QDir(localGainState->sessionDirectory).filePath("gainmodel");
			QSettings settings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
			settings.setValue(QStringLiteral("LocalGain/ModelDirectory"), localGainState->modelDirectory);
			if (localGainCorrectionCheckBox)
			{
				localGainCorrectionCheckBox->setEnabled(true);
				localGainCorrectionCheckBox->setChecked(false);
				localGainCorrectionCheckBox->setToolTip(
					QStringLiteral("本地实验模型：%1\n单帧/连续采集的每张图像会在本地处理后保存为 MHD/RAW，并写入 JSON 记录。训练时关闭了 SDK 校正，因此需单独启用，不能与 SDK Offset/Defect/Gain 组合。")
						.arg(localGainState->modelDirectory));
			}
			applyGainButton->setEnabled(true);
			localGainStatus->setText(QStringLiteral("本地实验模型已生成，可在 Acquire 页单独选择：%1。它不是 SDK .gn，也不会自动启用。")
				.arg(localGainState->modelDirectory));
		}
		else if (succeeded && operation == "apply")
		{
			applyGainButton->setEnabled(true);
			localGainStatus->setText(QStringLiteral("已生成校正后的独立 MHD/RAW 文件，并写入 JSON 指标报告。"));
		}
		else
		{
			applyGainButton->setEnabled(!localGainState->modelDirectory.isEmpty());
			localGainStatus->setText(QStringLiteral("Gain %1 失败（退出码 %2），请查看下方诊断信息。")
				.arg(operation).arg(exitCode));
		}
	});
}


void HDCBCT::SetupAcquirePageLayoutAndStyle()
{
    if (!ui || !ui->tabAcquire)
        return;

    ui->tabAcquire->setStyleSheet(QString::fromLatin1(R"(
        QWidget#tabAcquire {
            background-color: #f3f6fb;
            font-family: "Segoe UI";
            font-size: 10pt;
        }
        QWidget#tabAcquire QWidget {
            font-family: "Segoe UI";
            font-size: 10pt;
        }
        QWidget#tabAcquire QGroupBox {
            background-color: #ffffff;
            border: 1px solid #d8e1ec;
            border-radius: 10px;
            margin-top: 20px;
            padding-top: 9px;
            color: #1f2937;
            font-weight: 600;
        }
        QWidget#tabAcquire QGroupBox::title {
            subcontrol-origin: margin;
            subcontrol-position: top left;
            left: 14px;
            padding: 0 6px;
            color: #334155;
        }
        QWidget#tabAcquire QLabel {
            color: #334155;
            font-size: 10pt;
        }
        QWidget#tabAcquire QSpinBox {
            min-height: 32px;
            max-height: 36px;
            padding: 2px 8px;
            border: 1px solid #cbd5e1;
            border-radius: 6px;
            background: #ffffff;
            selection-background-color: #2563eb;
        }
        QWidget#tabAcquire QSpinBox:focus {
            border: 1px solid #3b82f6;
        }
        QWidget#tabAcquire QPushButton {
            min-height: 40px;
            max-height: 42px;
            padding: 0 12px;
            border: 1px solid #cbd5e1;
            border-radius: 7px;
            background: #ffffff;
            color: #1f2937;
            font-size: 10pt;
        }
        QWidget#tabAcquire QPushButton:hover {
            background: #eff6ff;
            border-color: #93c5fd;
        }
        QWidget#tabAcquire QPushButton#btnLivePreview:checked {
            border: 1px solid #1d4ed8;
            background: #2563eb;
            color: #ffffff;
            font-weight: 600;
        }
        QWidget#tabAcquire QPushButton#btnSingleAcq {
            min-height: 42px;
            max-height: 42px;
            min-width: 180px;
            max-width: 210px;
            border: 1px solid #1d4ed8;
            background: #2563eb;
            color: #ffffff;
            font-weight: 600;
        }
        QWidget#tabAcquire QPushButton#btnSingleAcq:hover {
            background: #1d4ed8;
        }
        QWidget#tabAcquire QPushButton#btnContinousAcq {
            min-height: 42px;
            max-height: 42px;
            min-width: 180px;
            max-width: 210px;
            border: 1px solid #bfdbfe;
            background: #eff6ff;
            color: #1d4ed8;
            font-weight: 600;
        }
        QWidget#tabAcquire QPushButton#btnScram {
            min-height: 42px;
            max-height: 42px;
            min-width: 180px;
            max-width: 210px;
            border: 1px solid #b91c1c;
            background: #dc2626;
            color: #ffffff;
            font-weight: 700;
        }
        QWidget#tabAcquire QPushButton#btnScram:hover {
            background: #b91c1c;
        }
        QWidget#tabAcquire QCheckBox {
            spacing: 8px;
            padding: 2px;
            color: #334155;
        }
        QWidget#tabAcquire QLabel#lbXRayVoltage_2,
        QWidget#tabAcquire QLabel#lbXRayCurrent_2 {
            padding: 5px 8px;
            border: 1px solid #dbeafe;
            border-radius: 6px;
            background: #eff6ff;
            color: #1e40af;
            font-weight: 600;
        }
        QWidget#tabAcquire QLabel#lbAcqImg {
            border: 1px solid #334155;
            border-radius: 7px;
            background: #0f172a;
            color: #94a3b8;
            padding: 0;
            font-size: 12pt;
        }
    )"));

    ui->groupBox_9->setTitle("X-ray settings");
    ui->groupBox_10->setTitle("Acquisition");
    ui->groupBox_11->setTitle("Image preview");
    ui->groupBox_12->setTitle("Stage control");
    ui->groupBox_13->setTitle(QStringLiteral("本地模型优先（SDK兼容项单独选择）"));
    ui->label_30->setText("Exposure time");
    ui->label_28->setText("Frames per run");
    ui->label_29->setText("Projection count");
    ui->btnContinousAcq->setText("Continuous Acquire");
    ui->btnScram->setText("Stop acquisition");
	ui->rbOffset->setText(QStringLiteral("SDK兼容 Offset（.off）"));
	ui->rbDefect->setText(QStringLiteral("SDK兼容 Defect（.dft）"));
	ui->rbGain->setText(QStringLiteral("SDK兼容 Gain（.gn）"));
	ui->rbOffset->setChecked(false);
	ui->rbDefect->setChecked(false);
	ui->rbGain->setChecked(false);
    ui->rbGain->setEnabled(true);
	ui->rbOffset->setToolTip(QStringLiteral("兼容入口：将当前 SDK 工作目录中的原生 .off 交由 iRay SDK 使用。当前模板只作参考/兼容验证，不属于已验收的本地 Offset 模型。"));
	ui->rbDefect->setToolTip(QStringLiteral("兼容入口：将当前 SDK 工作目录中的原生 .dft 交由 iRay SDK 使用。当前模板只作参考/兼容验证，不属于已验收的本地 Defect 模型。"));
	ui->rbGain->setToolTip(QStringLiteral("兼容入口：将当前 SDK 工作目录中的原生 .gn 交由 iRay SDK 使用。默认关闭；当前模板只作参考/兼容验证，不属于已验收的本地 Gain 模型。"));
    ui->lbGainStatus->setToolTip(QStringLiteral("此状态是 SDK 对当前已激活探测器模式的返回值，不等同于磁盘上是否存在 .gn 文件。请确认当前模式和模板目录。"));
	QSettings localGainModelSettings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
	QString localGainModelDirectory = localGainModelSettings.value(QStringLiteral("LocalGain/ModelDirectory")).toString();
	if (!QFileInfo(QDir(localGainModelDirectory).filePath("metadata.json")).isFile() ||
		!QFileInfo(QDir(localGainModelDirectory).filePath("level_images.npy")).isFile() ||
		!QFileInfo(QDir(localGainModelDirectory).filePath("valid_mask.npy")).isFile())
	{
		localGainModelDirectory = FindLatestLocalGainModelDirectory();
		if (!localGainModelDirectory.isEmpty())
			localGainModelSettings.setValue(QStringLiteral("LocalGain/ModelDirectory"), localGainModelDirectory);
	}
	const bool localGainModelAvailable = !localGainModelDirectory.isEmpty();
	const QString configuredOffsetDirectory = localGainModelSettings.value(QStringLiteral("LocalOffset/ModelDirectory")).toString().trimmed();
	const QString configuredDefectDirectory = localGainModelSettings.value(QStringLiteral("LocalDefect/ModelDirectory")).toString().trimmed();
	const bool configuredOffsetAvailable = QFileInfo(QDir(configuredOffsetDirectory).filePath("metadata.json")).isFile() &&
		QFileInfo(QDir(configuredOffsetDirectory).filePath("offset_residual.npy")).isFile();
	const bool configuredDefectAvailable = QFileInfo(QDir(configuredDefectDirectory).filePath("metadata.json")).isFile() &&
		QFileInfo(QDir(configuredDefectDirectory).filePath("defect_mask.npy")).isFile();
	localGainCorrectionCheckBox = new QCheckBox(
		QStringLiteral("本地实验 Gain（JSON/NPY）"), ui->groupBox_13);
	localGainCorrectionCheckBox->setObjectName("cbLocalGainAcquisition");
	localGainCorrectionCheckBox->setChecked(localGainModelAvailable && !configuredOffsetAvailable && !configuredDefectAvailable);
	localGainCorrectionCheckBox->setEnabled(localGainModelAvailable);
	localGainCorrectionCheckBox->setToolTip(localGainModelAvailable
		? QStringLiteral("本地实验 Gain：%1\n默认使用该 JSON/NPY 模型。每张普通采集帧先做本地 Gain，再按软件预览的窗宽窗位和边缘处理保存为同一显示效果的 MHD/RAW；Gain校正计数写入 MHD。模板标定帧仍保存未映射的 float32 测量值。当前模型要求 Tomo_Manual / Filter1Mode4-1 / 2×2 / 2340×2952 / 60 kV / 50 µA。SDK兼容项不能与它同时使用。")
			.arg(localGainModelDirectory)
		: QStringLiteral("尚未找到本地 Gain 模型。当前本地 Offset/Defect 模型也尚未生成；上方三个 SDK兼容项默认关闭，仅保留给明确的兼容验证。"));
	QSettings localCorrectionSettings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
	const QString localOffsetDirectory = localCorrectionSettings.value(QStringLiteral("LocalOffset/ModelDirectory")).toString().trimmed();
	const QString localDefectDirectory = localCorrectionSettings.value(QStringLiteral("LocalDefect/ModelDirectory")).toString().trimmed();
	const bool localOffsetAvailable = QFileInfo(QDir(localOffsetDirectory).filePath("metadata.json")).isFile() &&
		QFileInfo(QDir(localOffsetDirectory).filePath("offset_residual.npy")).isFile();
	const bool localDefectAvailable = QFileInfo(QDir(localDefectDirectory).filePath("metadata.json")).isFile() &&
		QFileInfo(QDir(localDefectDirectory).filePath("defect_mask.npy")).isFile();
	localOffsetCorrectionCheckBox = new QCheckBox(QStringLiteral("本地 Offset（JSON/NPY）"), ui->groupBox_13);
	localOffsetCorrectionCheckBox->setObjectName(QStringLiteral("cbLocalOffsetAcquisition"));
	localOffsetCorrectionCheckBox->setEnabled(localOffsetAvailable);
	localOffsetCorrectionCheckBox->setChecked(localOffsetAvailable);
	localOffsetCorrectionCheckBox->setToolTip(localOffsetAvailable
		? QStringLiteral("使用 Correct 页生成的本地暗场残差模型：%1").arg(localOffsetDirectory)
		: QStringLiteral("尚未生成 Offset 本地模板；SDK .off 兼容项默认关闭。"));
	localDefectCorrectionCheckBox = new QCheckBox(QStringLiteral("本地 Defect（JSON/NPY）"), ui->groupBox_13);
	localDefectCorrectionCheckBox->setObjectName(QStringLiteral("cbLocalDefectAcquisition"));
	localDefectCorrectionCheckBox->setEnabled(localDefectAvailable);
	localDefectCorrectionCheckBox->setChecked(false);
	localDefectCorrectionCheckBox->setToolTip(localDefectAvailable
		? QStringLiteral("使用 Correct 页生成的本地缺陷掩膜模型：%1；必须先审阅候选掩膜。").arg(localDefectDirectory)
		: QStringLiteral("尚未生成 Defect 本地模板；SDK .dft 兼容项默认关闭。"));
	if (QVBoxLayout* correctionLayout = qobject_cast<QVBoxLayout*>(ui->groupBox_13->layout()))
	{
		correctionTemplateSourceHint = new QLabel(ui->groupBox_13);
		correctionTemplateSourceHint->setObjectName(QStringLiteral("lbCorrectionTemplateSourceHint"));
		correctionTemplateSourceHint->setWordWrap(true);
		correctionTemplateSourceHint->setStyleSheet(QStringLiteral("color:#475569; font-size:9pt;"));
		correctionTemplateSourceHint->setMaximumHeight(64);
		correctionLayout->insertWidget(0, correctionTemplateSourceHint);
		correctionLayout->addWidget(localOffsetCorrectionCheckBox);
		correctionLayout->addWidget(localDefectCorrectionCheckBox);
		correctionLayout->addWidget(localGainCorrectionCheckBox);
	}
	auto clearLocalGainForSdkCorrection = [this](bool checked)
	{
		if (checked && localGainCorrectionCheckBox)
			localGainCorrectionCheckBox->setChecked(false);
		if (checked && localOffsetCorrectionCheckBox)
			localOffsetCorrectionCheckBox->setChecked(false);
		if (checked && localDefectCorrectionCheckBox)
			localDefectCorrectionCheckBox->setChecked(false);
	};
	connect(ui->rbOffset, &QCheckBox::toggled, this, clearLocalGainForSdkCorrection);
	connect(ui->rbDefect, &QCheckBox::toggled, this, clearLocalGainForSdkCorrection);
	connect(ui->rbGain, &QCheckBox::toggled, this, clearLocalGainForSdkCorrection);
	auto clearSdkCorrectionsForLocal = [this](bool checked)
	{
		if (checked && ui)
		{
			ui->rbOffset->setChecked(false);
			ui->rbDefect->setChecked(false);
			ui->rbGain->setChecked(false);
		}
	};
	connect(localGainCorrectionCheckBox, &QCheckBox::toggled, this, clearSdkCorrectionsForLocal);
	connect(localOffsetCorrectionCheckBox, &QCheckBox::toggled, this, clearSdkCorrectionsForLocal);
	connect(localDefectCorrectionCheckBox, &QCheckBox::toggled, this, clearSdkCorrectionsForLocal);
	connect(localDefectCorrectionCheckBox, &QCheckBox::toggled, this, [this, localDefectDirectory](bool checked)
	{
		if (!checked) return;
		const QString maskPreview = QDir(localDefectDirectory).filePath(QStringLiteral("defect_mask.pgm"));
		if (QMessageBox::question(this, QStringLiteral("审核本地 Defect 候选"),
			QStringLiteral("启用前请先在图像查看器中审阅此掩膜：\n%1\n\n白色像素会被邻域中位数替换。仅在确认候选位置正确后继续。").arg(maskPreview),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		{
			const QSignalBlocker blocker(localDefectCorrectionCheckBox);
			localDefectCorrectionCheckBox->setChecked(false);
			return;
		}
		QFile metadataFile(QDir(localDefectDirectory).filePath(QStringLiteral("metadata.json")));
		if (!metadataFile.open(QIODevice::ReadOnly))
		{
			ShowMessage(2, QStringLiteral("无法读取 Defect metadata.json；模板保持未启用。"));
			const QSignalBlocker blocker(localDefectCorrectionCheckBox);
			localDefectCorrectionCheckBox->setChecked(false);
			return;
		}
		QJsonParseError parseError{};
		QJsonDocument document = QJsonDocument::fromJson(metadataFile.readAll(), &parseError);
		metadataFile.close();
		if (parseError.error != QJsonParseError::NoError || !document.isObject())
		{
			ShowMessage(2, QStringLiteral("Defect metadata 无效；模板保持未启用。"));
			const QSignalBlocker blocker(localDefectCorrectionCheckBox);
			localDefectCorrectionCheckBox->setChecked(false);
			return;
		}
		QJsonObject metadata = document.object();
		metadata.insert(QStringLiteral("review_approved"), true);
		QSaveFile approvedFile(QDir(localDefectDirectory).filePath(QStringLiteral("metadata.json")));
		if (!approvedFile.open(QIODevice::WriteOnly) || approvedFile.write(QJsonDocument(metadata).toJson(QJsonDocument::Indented)) < 0 || !approvedFile.commit())
		{
			ShowMessage(2, QStringLiteral("无法写入 Defect 审阅状态；模板保持未启用。"));
			const QSignalBlocker blocker(localDefectCorrectionCheckBox);
			localDefectCorrectionCheckBox->setChecked(false);
		}
	});

    QWidget* controlsPanel = new QWidget(ui->tabAcquire);
    controlsPanel->setObjectName("acquireControlsPanel");
    controlsPanel->setMinimumWidth(500);
    controlsPanel->setMaximumWidth(720);
    controlsPanel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    QVBoxLayout* controlsLayout = new QVBoxLayout(controlsPanel);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(10);
    controlsLayout->addWidget(ui->groupBox_9, 3);
    controlsLayout->addWidget(ui->groupBox_10, 2);

    QWidget* movementAndCorrection = new QWidget(controlsPanel);
    QHBoxLayout* lowerRowLayout = new QHBoxLayout(movementAndCorrection);
    lowerRowLayout->setContentsMargins(0, 0, 0, 0);
    lowerRowLayout->setSpacing(10);
    lowerRowLayout->addWidget(ui->groupBox_12, 3);
    lowerRowLayout->addWidget(ui->groupBox_13, 2);
    controlsLayout->addWidget(movementAndCorrection, 2);
    QHBoxLayout* stopRowLayout = new QHBoxLayout();
    stopRowLayout->setContentsMargins(0, 0, 0, 0);
    stopRowLayout->addStretch(1);
    stopRowLayout->addWidget(ui->btnScram);
    stopRowLayout->addStretch(1);
    controlsLayout->addLayout(stopRowLayout);

    // The original .ui uses fixed-position child widgets inside this group.
    // Put those existing widgets under a real layout so the labels and live
    // readouts resize with the card instead of overflowing its new width.
    QVBoxLayout* xraySettingsLayout = new QVBoxLayout(ui->groupBox_9);
    xraySettingsLayout->setContentsMargins(14, 24, 14, 12);
    xraySettingsLayout->setSpacing(6);
    xraySettingsLayout->setAlignment(Qt::AlignVCenter);
    xraySettingsLayout->addWidget(ui->gridLayoutWidget);
    xraySettingsLayout->addWidget(ui->layoutWidget);
	darkFieldModeCheckBox = new QCheckBox(QStringLiteral("暗场采集（先确认光源关闭）"), ui->groupBox_9);
	darkFieldModeCheckBox->setObjectName(QStringLiteral("cbDarkFieldAcquisition"));
	darkFieldModeCheckBox->setToolTip(QStringLiteral("启用后将目标电压/电流置零并锁定；采集不发送 X-ray 曝光脉冲。开始前请确认光源面板输出已关闭。"));
	darkFieldModeHint = new QLabel(QStringLiteral("普通采集使用正电压和正电流；暗场请显式选择“暗场采集”，只支持 Single Acquire。"), ui->groupBox_9);
	darkFieldModeHint->setObjectName(QStringLiteral("lbDarkFieldAcquisitionHint"));
	darkFieldModeHint->setWordWrap(true);
	darkFieldModeHint->setStyleSheet(QStringLiteral("color:#475569; font-size:9pt;"));
	xraySettingsLayout->addWidget(darkFieldModeCheckBox);
	xraySettingsLayout->addWidget(darkFieldModeHint);

    ui->gridLayout_5->setContentsMargins(0, 0, 0, 0);
    ui->gridLayout_5->setHorizontalSpacing(10);
    ui->gridLayout_5->setVerticalSpacing(8);
    ui->gridLayout_5->setColumnStretch(0, 0);
    ui->gridLayout_5->setColumnStretch(1, 0);
    ui->gridLayout_5->setColumnMinimumWidth(0, 110);
    ui->gridLayout_5->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    ui->gridLayout_2->setContentsMargins(0, 0, 0, 0);
    ui->gridLayout_2->setHorizontalSpacing(10);
    ui->gridLayout_2->setVerticalSpacing(8);
    ui->gridLayout_4->setContentsMargins(12, 20, 12, 12);
    ui->gridLayout_4->setHorizontalSpacing(10);
    ui->gridLayout_4->setVerticalSpacing(8);
    ui->gridLayout_3->setContentsMargins(12, 20, 12, 12);
    ui->gridLayout_3->setHorizontalSpacing(8);
    ui->gridLayout_3->setVerticalSpacing(8);
    ui->gridLayout_3->setAlignment(Qt::AlignVCenter);
    ui->gridLayout_4->setAlignment(Qt::AlignVCenter);
    ui->verticalLayout_2->setAlignment(Qt::AlignVCenter);

	ui->groupBox_9->setMinimumHeight(255);
    ui->groupBox_10->setMinimumHeight(148);
    ui->groupBox_12->setMinimumHeight(170);
    ui->groupBox_13->setMinimumHeight(170);
    ui->groupBox_11->setMinimumWidth(420);

    ui->sbExpTime->setMinimumWidth(130);
    ui->sbExpTime->setMaximumWidth(180);
    ui->sbTubeV->setMinimumWidth(130);
    ui->sbTubeV->setMaximumWidth(180);
    ui->sbTubeC->setMinimumWidth(130);
    ui->sbTubeC->setMaximumWidth(180);
    ui->sbFrames->setMinimumWidth(110);
    ui->sbFrames->setMaximumWidth(150);
    ui->sbAcqProjNum->setMinimumWidth(110);
    ui->sbAcqProjNum->setMaximumWidth(150);
    ui->btnSingleAcq->setMinimumWidth(180);
    ui->btnSingleAcq->setMaximumWidth(210);
    ui->btnContinousAcq->setMinimumWidth(180);
    ui->btnContinousAcq->setMaximumWidth(210);
    ui->btnScram->setMinimumWidth(180);
    ui->btnScram->setMaximumWidth(210);
    ui->gridLayout_4->setAlignment(ui->btnSingleAcq, Qt::AlignCenter);
    ui->gridLayout_4->setAlignment(ui->btnContinousAcq, Qt::AlignCenter);

    QVBoxLayout* previewLayout = new QVBoxLayout(ui->groupBox_11);
    previewLayout->setContentsMargins(10, 22, 10, 10);
    ui->lbAcqImg->setMinimumSize(0, 0);
    // The displayed pixmap is resized to the label's contents rect. If the
    // label's size hint follows that pixmap, the layout feeds the new pixmap
    // size back into the window's minimum size on every resize. Ignore the
    // pixmap-derived size hint so the preview remains bounded by its container.
    ui->lbAcqImg->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    ui->lbAcqImg->setAlignment(Qt::AlignCenter);
    ui->lbAcqImg->setWordWrap(true);
    ui->lbAcqImg->setText("No image yet\nA detector frame will appear here after acquisition.");
    ui->lbAcqImg->setToolTip("Live preview of the most recently received detector frame.");
    ui->lbAcqImg->installEventFilter(this);

    livePreviewButton = new QPushButton(
        QString::fromUtf8("\xE5\xAE\x9E\xE6\x97\xB6\xE9\xA2\x84\xE8\xA7\x88"), ui->groupBox_11);
    livePreviewButton->setObjectName("btnLivePreview");
    livePreviewButton->setCheckable(true);
    livePreviewButton->setEnabled(false);
    livePreviewButton->setMinimumWidth(150);
    livePreviewButton->setToolTip(
		"Starts the detector image stream in a matching Normal profile and restores the previous profile when stopped. No X-ray control or exposure parameters are sent. The stream is stopped automatically if no frame arrives within 15 seconds.");
    livePreviewStatus = new QLabel("Preview is off.", ui->groupBox_11);
    livePreviewStatus->setObjectName("lbLivePreviewStatus");
    livePreviewStatus->setWordWrap(true);
    livePreviewStatus->setStyleSheet("color: #64748b; font-size: 9pt;");

    QHBoxLayout* previewToolbar = new QHBoxLayout();
    previewToolbar->setContentsMargins(0, 0, 0, 0);
    previewToolbar->setSpacing(10);
    previewToolbar->addWidget(livePreviewButton);
    previewToolbar->addWidget(livePreviewStatus, 1);
    previewLayout->addLayout(previewToolbar);
    previewLayout->addWidget(ui->lbAcqImg, 1);

    QHBoxLayout* acquireLayout = new QHBoxLayout(ui->tabAcquire);
    acquireLayout->setContentsMargins(18, 18, 18, 18);
    acquireLayout->setSpacing(12);
    acquireLayout->addWidget(controlsPanel, 0);
    acquireLayout->addWidget(ui->groupBox_11, 1);
}


HDCBCT::~HDCBCT()
{
    ControllerDestroy();
    delete ui;
    delete workdir_manager;
}


void HDCBCT::ControllerDestroy()
{
	qInfo("[APP][CONNECTION] Disconnect/cleanup requested");
	livePreviewActive = false;
	livePreviewTransitionPending = false;
	if (livePreviewButton)
	{
		const QSignalBlocker blocker(livePreviewButton);
		livePreviewButton->setChecked(false);
		livePreviewButton->setEnabled(false);
	}
	if (livePreviewStatus)
		livePreviewStatus->setText("Detector disconnected.");
	SetScramRequested(1);
	emit MotorPulseStopSignal();
	emit XRayAbortSignal();
    emit XRayMonitorStopSignal();
    emit DetDestroySignal();
    emit MotorDestroySignal();
    emit XRayDestroySignal();

    ui->lbDetectorStatus->setText("Initialize first");
    ui->lbDetectorStatusColor->setPalette(status_off);
    ui->lbMotorStatus->setText("Initialize first");
    ui->lbMotorStatusColor->setPalette(status_off);
    ui->lbXRayStatus->setText("Initialize first");
    ui->lbXRayStatusColor->setPalette(status_off);
    ui->btnInit->setText("Initialize");
    ui->btnXRayWarm->setEnabled(false);
    ui->btnXRaySelfTest->setEnabled(false);

    init_completed = 0;
    last_ui_tube_status = -1;
    SetScramRequested(0);
}


void HDCBCT::ShowMessage(int type, QString msg)
{
    switch (type)
    {
    case 0:
        QMessageBox::information(this, "Information", msg);
        break;
    case 1:
        QMessageBox::warning(this, "Warning", msg);
        break;
    case 2:
        QMessageBox::critical(this, "Error", msg);
        break;
    default:
        break;
    }
}

void HDCBCT::SetImageOnMainwindow(ushort* data, int w, int h, int bytes)
{
    std::unique_ptr<ushort[]> ownedData(data);
    if (!data || w <= 0 || h <= 0)
        return;
	if (livePreviewActive)
	{
		livePreviewFrameReceived = true;
		if (livePreviewStatus)
			livePreviewStatus->setText("Detector preview frame received (Level 4879.822 / Window 3629.285).");
	}
	if (bytes == 0)
	{
		if (w != DisplayTransform::MhdWidth || h != DisplayTransform::MhdHeight)
		{
			qWarning("Rejected pre-rendered preview with unexpected MHD dimensions %dx%d", w, h);
			return;
		}
		QImage previewImage(w, h, QImage::Format_Grayscale8);
		if (previewImage.isNull())
			return;
		for (int row = 0; row < h; ++row)
		{
			uchar* destination = previewImage.scanLine(row);
			for (int column = 0; column < w; ++column)
				destination[column] = static_cast<uchar>(std::min<ushort>(data[static_cast<qint64>(row) * w + column], 255));
		}
		acquisitionPreviewImage = std::move(previewImage);
		RefreshAcquisitionPreview();
		return;
	}
	if (bytes != static_cast<int>(sizeof(ushort)))
		return;

    // This ROI is empirical and currently shared by the preview and display-ready
    // acquisition output. Its detector geometry still needs iRay confirmation.
    const bool fillKnown2x2Border = DisplayTransform::IsMammo1012P2x2Callback(w, h);

    if (fillKnown2x2Border && ui && ui->lbAcqImg)
    {
        ui->lbAcqImg->setToolTip(QString::fromLatin1(
			"The preview and standard acquisition MHD/RAW use Level 4879.822 / Window 3629.285 and the same linear edge extension. Local Gain is applied before display. Template calibration captures keep float measurement values."));
    }

    const qint64 pixelCount64 = static_cast<qint64>(w) * h;
    if (pixelCount64 > std::numeric_limits<int>::max())
        return;

    QImage previewImage(h, w, QImage::Format_Grayscale8);
    if (previewImage.isNull())
        return;

    for (int sourceY = 0; sourceY < h; ++sourceY)
    {
        for (int sourceX = 0; sourceX < w; ++sourceX)
        {
            const double displaySource = fillKnown2x2Border
                ? DisplayTransform::ExtendMhdDisplayPixel(
                    sourceY, sourceX, [&](int column, int row)
                    {
                        const qint64 callbackIndex = static_cast<qint64>(column) * w + row;
                        return static_cast<double>(data[callbackIndex]);
                    })
				: static_cast<double>(data[static_cast<qint64>(sourceY) * w + sourceX]);
            const uchar gray = DisplayTransform::ToGray8(displaySource);

            // Match SaveRawImageTask: the SDK callback axes are transposed
            // when written to MHD/RAW, so transpose the preview as well.
            previewImage.scanLine(sourceX)[sourceY] = gray;
        }
    }

    acquisitionPreviewImage = std::move(previewImage);
    RefreshAcquisitionPreview();
}


void HDCBCT::ResetAcquisitionPreview(const QString& placeholder)
{
    acquisitionPreviewImage = QImage();
    if (ui && ui->lbAcqImg)
    {
        ui->lbAcqImg->clear();
        ui->lbAcqImg->setText(placeholder);
    }
}


void HDCBCT::RefreshAcquisitionPreview()
{
    if (!ui || !ui->lbAcqImg || acquisitionPreviewImage.isNull())
        return;

    const QSize targetSize = ui->lbAcqImg->contentsRect().size();
    if (targetSize.width() <= 0 || targetSize.height() <= 0)
        return;

    const QImage scaledImage = acquisitionPreviewImage.scaled(
        targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    ui->lbAcqImg->setPixmap(QPixmap::fromImage(scaledImage));
}


void HDCBCT::UpdateCorrectionTemplateSourceHint()
{
	if (!correctionTemplateSourceHint)
		return;
	const QString localCorrectDirectory = workdir.trimmed().isEmpty()
		? QStringLiteral("尚未选择 SDK 工作目录")
		: QDir(workdir).filePath(QStringLiteral("Correct"));
	QString activeSubset = QStringLiteral("尚未激活模式");
	QString correctionSubset = QStringLiteral("未确定");
	if (workdir_manager && active_appmode_row >= 0 &&
		active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size()))
	{
		const ApplicationMode& activeMode = workdir_manager->appmode_info[active_appmode_row];
		activeSubset = activeMode.subset;
		for (const ApplicationMode& mode : workdir_manager->appmode_info)
		{
			if (mode.AppMode == activeMode.AppMode && mode.ExpMode == Enm_ExpMode_Null)
			{
				correctionSubset = mode.subset;
				break;
			}
		}
	}
	correctionTemplateSourceHint->setText(QStringLiteral(
		"当前实验 Gain：%1；Offset/Defect 尚未生成。SDK 兼容项默认关闭。采集预览与 MHD/RAW 共用同一显示处理。")
		.arg(localGainCorrectionCheckBox && localGainCorrectionCheckBox->isChecked()
			? QStringLiteral("已选中") : QStringLiteral("未选中")));
	correctionTemplateSourceHint->setToolTip(QStringLiteral(
		"本地模型优先。采集模式：%1 → 校正 subset：%2。SDK兼容项会将 %3 下的原生 .off/.dft/.gn 交给 iRay SDK，仅供明确的兼容验证；不代表本地模板或质量验收通过。")
		.arg(activeSubset, correctionSubset, localCorrectDirectory));
}


bool HDCBCT::eventFilter(QObject *watched, QEvent *event)
{
    if (ui && ui->lbAcqImg && watched == ui->lbAcqImg && event && event->type() == QEvent::Resize)
        RefreshAcquisitionPreview();

    return QMainWindow::eventFilter(watched, event);
}


void HDCBCT::GetCurrectAppMode()
{
	active_appmode_row = -1;
    if (!det || !det->instance || !workdir_manager)
		return;

	AttrResult subsetAttr{};
	AttrResult appModeAttr{};
	AttrResult expModeAttr{};
	det->instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	det->instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	det->instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	const QString currentSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();

	for (const auto& mode : workdir_manager->appmode_info)
	{
		if (mode.subset.trimmed() == currentSubset &&
			mode.AppMode == appModeAttr.nVal && mode.ExpMode == expModeAttr.nVal)
		{
			active_appmode_row = mode.Index;
			break;
		}
	}
	if (active_appmode_row < 0)
	{
		qWarning("[APP][MODE] Detector mode is not confirmed: subset='%s' AppMode=%d ExpMode=%d; select a supported row and click Activate before acquisition",
			qPrintable(currentSubset), appModeAttr.nVal, expModeAttr.nVal);
	}
	else
		qInfo("[APP][MODE] Active subset='%s' AppMode=%d ExpMode=%d row=%d",
			qPrintable(currentSubset), appModeAttr.nVal, expModeAttr.nVal, active_appmode_row);
}


void HDCBCT::UpdateAcquisitionControls()
{
	if (!ui || !ui->sbFrames || !ui->sbExpTime)
		return;
	UpdateCorrectionTemplateSourceHint();

	const int configuredMaximum = 999;
	int minimum = 1;
	int maximum = configuredMaximum;
	int step = 1;
	QString toolTip;

	const bool darkFieldSelected = darkFieldModeCheckBox && darkFieldModeCheckBox->isChecked();
	if (!darkFieldSelected && det && det->instance && workdir_manager &&
		active_appmode_row >= 0 && active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size()) &&
		workdir_manager->appmode_info[active_appmode_row].AppMode == 3)
	{
		AttrResult tomoFramesAttr{};
		det->instance->GetAttr(Cfg_TomoFrames, tomoFramesAttr);
		const int tomoFrames = tomoFramesAttr.nVal;
		if (tomoFrames > 0 && tomoFrames <= configuredMaximum)
		{
			minimum = tomoFrames;
			step = tomoFrames;
			maximum = configuredMaximum - (configuredMaximum % tomoFrames);
			toolTip = QString("Tomo mode requires a multiple of Cfg_TomoFrames (%1); one complete acquisition group contains at least %1 frames.")
				.arg(tomoFrames);
		}
		else
			qWarning("[APP][MODE] Cannot apply Tomo frame controls: Cfg_TomoFrames=%d", tomoFrames);
	}
	if (det && det->instance && workdir_manager && active_appmode_row >= 0 &&
		active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size()) && ui->sbExpTime->value() == 0)
	{
		AttrResult exposureWindowAttr{};
		det->instance->GetAttr(Attr_UROM_ExpWindowTime, exposureWindowAttr);
		const int configuredExposureWindow = exposureWindowAttr.nVal;
		if (configuredExposureWindow > 0 && configuredExposureWindow <= ui->sbExpTime->maximum())
		{
			ui->sbExpTime->setValue(configuredExposureWindow);
			qInfo("[APP][MODE] Exposure Time was 0; loaded active detector profile's configured window of %d ms (X-ray target voltage/current remain operator-controlled)",
				configuredExposureWindow);
		}
		else
			qWarning("[APP][MODE] Exposure Time remains 0: active detector profile reports invalid Attr_UROM_ExpWindowTime=%d",
				configuredExposureWindow);
	}

	const int oldValue = ui->sbFrames->value();
	ui->sbFrames->setRange(minimum, maximum);
	ui->sbFrames->setSingleStep(step);
	ui->sbFrames->setToolTip(toolTip);

	const int currentValue = ui->sbFrames->value();
	if (step > 1 && currentValue % step != 0)
	{
		int alignedValue = ((currentValue + step - 1) / step) * step;
		if (alignedValue > maximum)
			alignedValue = maximum;
		if (alignedValue >= minimum)
			ui->sbFrames->setValue(alignedValue);
	}
	if (ui->sbFrames->value() != oldValue)
		qInfo("[APP][MODE] Adjusted frame count for active AppMode=%d: %d -> %d (minimum/step=%d)",
			workdir_manager && active_appmode_row >= 0 && active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size())
				? workdir_manager->appmode_info[active_appmode_row].AppMode : -1,
			oldValue, ui->sbFrames->value(), step);
}


void HDCBCT::SetAppModeTable()
{
    auto mode_count = workdir_manager->appmode_info.size();
    auto col_count = ui->AppModeTable->columnCount();
    ui->AppModeTable->setRowCount(mode_count);
    for (int j = 0; j < col_count; j++)
    {
        for (int i = 0; i < mode_count; i++)
        {
            switch (j)
            {
            case 0:
                ui->AppModeTable->setItem(i, j, new QTableWidgetItem(workdir_manager->appmode_info[i].subset));
                break;
            case 1:
                ui->AppModeTable->setItem(i, j, new QTableWidgetItem(
                    appmode_name_map.value(workdir_manager->appmode_info[i].AppMode,
                        QString("Unknown (%1)").arg(workdir_manager->appmode_info[i].AppMode))
                ));
                break;
            case 2:
                ui->AppModeTable->setItem(i, j, new QTableWidgetItem(
                    expmode_name_map.value(workdir_manager->appmode_info[i].ExpMode,
                        QString("Unknown (%1)").arg(workdir_manager->appmode_info[i].ExpMode))
                ));
                break;
            case 3:
                ui->AppModeTable->setItem(i, j, new QTableWidgetItem(
                    binning_map[workdir_manager->appmode_info[i].Binning]
                ));
                break;
            default:
                break;
            }
        }
    }

    if (active_appmode_row >= 0 && active_appmode_row < ui->AppModeTable->rowCount())
        ui->AppModeTable->setItem(active_appmode_row, activity_column, new QTableWidgetItem("enable"));

    ui->AppModeTable->resizeRowsToContents();
    int tableHeight = ui->AppModeTable->horizontalHeader()->height() + 2 * ui->AppModeTable->frameWidth();
    for (int row = 0; row < ui->AppModeTable->rowCount(); ++row)
        tableHeight += ui->AppModeTable->rowHeight(row);
    ui->AppModeTable->setFixedHeight(tableHeight + 2);
}


bool HDCBCT::HasActiveAppMode(QString& errorMessage)
{
	if (!det || !det->instance || !workdir_manager)
	{
		errorMessage = "Initialize and connect the detector before selecting an acquisition mode.";
		return false;
	}
	if (active_appmode_row < 0 || active_appmode_row >= static_cast<int>(workdir_manager->appmode_info.size()))
	{
		errorMessage = "No detector application mode is active. On the Home page, select the row that matches the planned acquisition and click Activate before acquiring.";
		return false;
	}

	const auto& selectedMode = workdir_manager->appmode_info[active_appmode_row];
	AttrResult subsetAttr{};
	det->instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	const QString currentSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
	if (currentSubset.isEmpty() || currentSubset != selectedMode.subset)
	{
		qWarning("[APP][MODE] Active subset check failed: selected='%s' detector='%s'",
			qPrintable(selectedMode.subset), qPrintable(currentSubset));
		errorMessage = QString("The detector has not activated the selected subset. Selected='%1'; detector reports='%2'. Return to Home and click Activate again; no acquisition or X-ray command was started.")
			.arg(selectedMode.subset, currentSubset.isEmpty() ? QString("(empty)") : currentSubset);
		return false;
	}

	AttrResult appModeAttr{};
	AttrResult expModeAttr{};
	det->instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	det->instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	if (appModeAttr.nVal != selectedMode.AppMode || expModeAttr.nVal != selectedMode.ExpMode)
	{
		qWarning("[APP][MODE] Active mode mismatch: subset='%s' configured=(%d,%d) detector=(%d,%d)",
			qPrintable(currentSubset), selectedMode.AppMode, selectedMode.ExpMode, appModeAttr.nVal, expModeAttr.nVal);
		errorMessage = QString("The active detector mode does not match the selected profile '%1'. Profile AppMode/ExpMode=(%2,%3); detector=(%4,%5). No acquisition or X-ray command was started.")
			.arg(currentSubset).arg(selectedMode.AppMode).arg(selectedMode.ExpMode).arg(appModeAttr.nVal).arg(expModeAttr.nVal);
		return false;
	}
	return true;
}


bool HDCBCT::CheckSdkTemplateOutputTarget(QString& errorMessage) const
{
	if (workdir.trimmed().isEmpty() || !QFileInfo(workdir).isDir())
	{
		errorMessage = QStringLiteral("请先在 Home 页选择一个存在的隔离 SDK 工作目录，再初始化探测器。模板不会写入当前配置不明的路径。");
		return false;
	}

	const QString projectRoot = FindHdcBctProjectRoot();
	if (projectRoot.isEmpty())
		return true;
	const QString activeWorkdir = QDir::cleanPath(QFileInfo(workdir).canonicalFilePath());
	const QString productionWorkdir = QDir::cleanPath(QFileInfo(QDir(projectRoot).filePath(QStringLiteral("workdir"))).canonicalFilePath());
	if (!activeWorkdir.isEmpty() && !productionWorkdir.isEmpty() &&
		activeWorkdir.compare(productionWorkdir, Qt::CaseInsensitive) == 0)
	{
		errorMessage = QStringLiteral("当前 SDK 工作目录是正式 workdir，生成会覆盖其活动模板。请先在 Home 页选择 template/test/workdir 或其他隔离目录；验收通过后再单独部署模板。\n\n当前路径：%1")
			.arg(activeWorkdir);
		return false;
	}
	return true;
}


bool HDCBCT::ValidateAcquisitionCorrections(QString& errorMessage) const
{
	const bool offsetSelected = ui->rbOffset->isChecked();
	const bool defectSelected = ui->rbDefect->isChecked();
	const bool gainSelected = ui->rbGain->isChecked();
	const bool localGainSelected = localGainCorrectionCheckBox && localGainCorrectionCheckBox->isChecked();
	const bool localOffsetSelected = localOffsetCorrectionCheckBox && localOffsetCorrectionCheckBox->isChecked();
	const bool localDefectSelected = localDefectCorrectionCheckBox && localDefectCorrectionCheckBox->isChecked();
	if ((localGainSelected || localOffsetSelected || localDefectSelected) && (offsetSelected || defectSelected || gainSelected))
	{
		errorMessage = QStringLiteral("本地 JSON/NPY 校正链不能与 SDK .off/.dft/.gn 兼容校正叠加。请只选择本地模型，或仅选择 SDK 兼容项。");
		return false;
	}
	const struct SelectedTemplate
	{
		bool selected;
		int validityIndex;
		const char* name;
	} selectedTemplates[] = {
		{ offsetSelected, 0, "Offset" },
		{ defectSelected, 1, "Defect" },
		{ gainSelected, 2, "Gain" }
	};
	for (const SelectedTemplate& selected : selectedTemplates)
	{
		if (!selected.selected)
			continue;
		if (!tmpl_validity[selected.validityIndex] ||
			tmpl_validity[selected.validityIndex]->text() != QStringLiteral("有效"))
		{
			errorMessage = QStringLiteral("已选 SDK %1 模板，但 SDK 对当前活动模式的状态不是“有效”。请在 Correct 页刷新 validity，确认目标 subset 和模板路径后再采集。")
				.arg(QString::fromLatin1(selected.name));
			return false;
		}
	}
	return true;
}


bool HDCBCT::HasManualAcquisitionMode(QString& errorMessage)
{
	if (!HasActiveAppMode(errorMessage))
		return false;
	const auto& mode = workdir_manager->appmode_info[active_appmode_row];
	const int requiredExpMode = mode.AppMode == 3 ? 3 : 1;
	if (mode.ExpMode != requiredExpMode)
	{
		qWarning("[APP][MODE] Manual acquisition requires AppMode=%d ExpMode=%d; active subset='%s' has ExpMode=%d",
			mode.AppMode, requiredExpMode, qPrintable(mode.subset), mode.ExpMode);
		errorMessage = QString("The active subset '%1' is not the Manual profile for this acquisition path (AppMode=%2, ExpMode=%3). Activate a matching Manual/Tomo_Manual profile first. No detector or X-ray command was sent.")
			.arg(mode.subset).arg(mode.AppMode).arg(requiredExpMode);
		return false;
	}
	return true;
}


int HDCBCT::CheckExpMode()
{
    int ret;
    AttrResult attr;

    det->instance->GetAttr(Attr_UROM_ExpMode, attr);
    int expmode = attr.nVal;
    if (expmode != 0)
    {
        qInfo("ExpMode should be Normal!");
        QMessageBox::critical(this, "Error", "ExpMode should be Normal!");
    }
    return expmode;
}


bool HDCBCT::CheckOffsetGenerationMode()
{
    if (!det || !det->instance)
    {
        ShowMessage(2, "Initialize and connect the detector before generating an Offset template.");
        return false;
    }

    AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{};
    det->instance->GetAttr(Attr_State, stateAttr);
    det->instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
    det->instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
    det->instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
    det->instance->GetAttr(Attr_CurrentSubset, subsetAttr);

    const QString subset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
    const bool normalMode = expModeAttr.nVal == Enm_ExpMode_Null;
    const bool tomoManualMode =
        appModeAttr.nVal == Enm_Tomo &&
        expModeAttr.nVal == Enm_ExpMode_Tomo_Manual &&
        binningAttr.nVal == Enm_Binning_2x2 &&
        subset == "Filter1Mode4-1";

    if (stateAttr.nVal != Enm_State_Ready)
    {
        ShowMessage(2, QString("Offset generation requires detector Ready (state=%1). No template command was sent.")
            .arg(stateAttr.nVal));
        return false;
    }

    if (!normalMode && !tomoManualMode)
    {
        ShowMessage(2, QString("Offset generation supports Normal mode, or the 4-1 profile (Tomo_Manual / 2x2 / Filter1Mode4-1). Current: AppMode=%1 ExpMode=%2 Binning=%3 Subset=%4.")
            .arg(appModeAttr.nVal).arg(expModeAttr.nVal).arg(binningAttr.nVal).arg(subset));
        return false;
    }

    qInfo("Offset generation preflight passed: AppMode=%d ExpMode=%d Binning=%d Subset=%s",
        appModeAttr.nVal, expModeAttr.nVal, binningAttr.nVal, qPrintable(subset));
    return true;
}

void HDCBCT::btnGetWorkDir_clicked()
{
    workdir = QFileDialog::getExistingDirectory(
        this, QString("Select Detector's Work Directory"), ""
    );
    if (workdir.isEmpty())
        return;

    workdir_manager = new WorkdirManager(workdir);
    if (workdir_manager->CheckWorkdir() < 0)
    {
        QMessageBox::critical(this, "Error", "Work Directory should contain Detector's config and Application Mode!");
        return;
    }

    ui->leWorkdir->setText(workdir);
    UpdateCorrectionTemplateSourceHint();
}


void HDCBCT::btnInit_clicked()
{
    if (workdir.isEmpty())
        return;

    if (!QString::compare(ui->btnInit->text(), "Initialize"))
    {
        const QString detectorWorkdir = workdir;
        const QString motorAddress = workdir_manager
            ? workdir_manager->config_file->value("Connection/Cfg_MotorIP").toString()
            : QString();
        const QString xrayPort = workdir_manager
            ? workdir_manager->config_file->value("Connection/Cfg_XRaySerialPort").toString()
            : QString();
        init_completed = 0;
        qInfo("[APP][CONNECTION] Initialization requested: workdir='%s' motor='%s' xray-port='%s'",
            qPrintable(detectorWorkdir), qPrintable(motorAddress), qPrintable(xrayPort));

        ui->lbDetectorStatus->setText("Initializing...");
        ui->lbMotorStatus->setText("Initializing...");
        ui->lbXRayStatus->setText("Initializing...");
        ui->lbDetectorStatusColor->setPalette(status_run);
        ui->lbMotorStatusColor->setPalette(status_run);
        ui->lbXRayStatusColor->setPalette(status_run);
        emit DetInitSignal(detectorWorkdir);
        emit MotorInitSignal(motorAddress);
        emit XRayInitSignal(xrayPort);
    }
    else {
        qInfo("[APP][CONNECTION] User requested disconnect");
        ControllerDestroy();
        ui->btnInit->setText("Initialize");
    }
}


void HDCBCT::CheckXRayInitStatus(int ret)
{
    init_completed++;
    if (ret || !xsource->initialized)
    {
        qCritical("[APP][CONNECTION] X-ray initialization failed: result=%d initialized=%d", ret, xsource->initialized);
        ui->lbXRayStatus->setText("Failed");
        ui->lbXRayStatusColor->setPalette(status_off);
        const QString detail = xsource->initialization_error.isEmpty()
            ? QString("X-ray source initialization failed (result=%1). See Qlog.txt for the exact check.").arg(ret)
            : xsource->initialization_error;
        QMessageBox::critical(this, "X-ray communication error", detail);
        return;
    }
    const QString statusText = tube_status_map.value(xsource->status,
        QString("Unknown (%1)").arg(xsource->status));
    ui->lbXRayStatus->setText(statusText);
    ui->lbXRayStatusColor->setPalette(xsource->status == 2 || xsource->status == 3
        ? status_on : xsource->status == 1 || xsource->status == 6
            ? status_run : status_off);
    qInfo("[APP][CONNECTION] X-ray source ready: status=%d '%s'", xsource->status, qPrintable(statusText));

    if (init_completed == 3)
        emit InitCompleteSignal();
}

void HDCBCT::CheckMotorInitStatus(int ret)
{
    init_completed++;
    if (ret)
    {
        qCritical("[APP][CONNECTION] Motor initialization failed: result=%d", ret);
        ui->lbMotorStatus->setText("Failed");
        ui->lbMotorStatusColor->setPalette(status_off);
        QMessageBox::critical(this, "Error", "ERROR in X-Ray Motor Initialization!");
        return;
    }
    ui->lbMotorStatusColor->setPalette(status_on);
    ui->lbMotorStatus->setText("OK");
    qInfo("[APP][CONNECTION] Motor connection ready");

    if (init_completed == 3)
        emit InitCompleteSignal();
}

void HDCBCT::CheckDetInitStatus(int ret)
{
    init_completed++;
    if (ret)
    {
        qCritical("[APP][CONNECTION] Detector initialization failed: result=%d", ret);
        ui->lbDetectorStatus->setText("Failed");
        ui->lbDetectorStatusColor->setPalette(status_off);
        if (livePreviewButton)
            livePreviewButton->setEnabled(false);
        QMessageBox::critical(this, "Error", "ERROR in Detector Initialization!");
        return;
    }
    ui->lbDetectorStatusColor->setPalette(status_on);
    ui->lbDetectorStatus->setText("OK");
    qInfo("[APP][CONNECTION] Detector connection ready");

    if (init_completed == 3)
        emit InitCompleteSignal();
}


void HDCBCT::CheckInitStatus()
{
    if (!det->instance || !motor->handle || !xsource->initialized)
    {
        qCritical("[APP][CONNECTION] Overall initialization incomplete: detector=%d motor=%d xray=%d",
            det->instance != nullptr, motor->handle != nullptr, xsource->initialized);
        ControllerDestroy();
        return;
    }

    qInfo("[APP][CONNECTION] Detector, motor, and X-ray source are connected");

	GetCurrectAppMode();
	SetAppModeTable();
	const QString configuredDefaultSubset = workdir_manager && workdir_manager->config_file
		? workdir_manager->config_file->value("Calibration/Cfg_DefaultSubset").toString().trimmed()
		: QString();
	if (!configuredDefaultSubset.isEmpty())
	{
		int defaultModeRow = -1;
		for (int row = 0; row < static_cast<int>(workdir_manager->appmode_info.size()); ++row)
		{
			if (workdir_manager->appmode_info[row].subset.trimmed() == configuredDefaultSubset)
			{
				defaultModeRow = row;
				break;
			}
		}
		if (defaultModeRow < 0)
			qWarning("[APP][MODE] Configured default subset '%s' is not listed in MammoApplicationMode.ini; no mode was changed",
				qPrintable(configuredDefaultSubset));
		else if (active_appmode_row != defaultModeRow)
		{
			qInfo("[APP][MODE] Applying configured default subset '%s' row=%d",
				qPrintable(configuredDefaultSubset), defaultModeRow);
			ui->AppModeTable->setCurrentCell(defaultModeRow, 0);
			btnModeActivate_clicked();
		}
	}
	UpdateAcquisitionControls();
    ui->btnInit->setText("Close");

    // motor control
    connect(ui->btnRotate, SIGNAL(pressed()), this, SLOT(btnRotate_pressed()));
    connect(ui->btnRotate_2, SIGNAL(pressed()), this, SLOT(btnRotate_pressed()));
    connect(ui->btnRotate, SIGNAL(released()), this, SLOT(btnRotate_released()));
    connect(ui->btnRotate_2, SIGNAL(released()), this, SLOT(btnRotate_released()));
    connect(ui->btnMoveIn, SIGNAL(pressed()), this, SLOT(btnMoveIn_pressed()));
    connect(ui->btnMoveIn_2, SIGNAL(pressed()), this, SLOT(btnMoveIn_pressed()));
    connect(ui->btnMoveIn, SIGNAL(released()), this, SLOT(btnMoveIn_released()));
    connect(ui->btnMoveIn_2, SIGNAL(released()), this, SLOT(btnMoveIn_released()));
    connect(ui->btnMoveOut, SIGNAL(pressed()), this, SLOT(btnMoveOut_pressed()));
    connect(ui->btnMoveOut_2, SIGNAL(pressed()), this, SLOT(btnMoveOut_pressed()));
    connect(ui->btnMoveOut, SIGNAL(released()), this, SLOT(btnMoveOut_released()));
    connect(ui->btnMoveOut_2, SIGNAL(released()), this, SLOT(btnMoveOut_released()));
    connect(this, SIGNAL(MotorRotateSignal(int)), motor, SLOT(Rotate(int)));
    connect(this, SIGNAL(MotorRotateSignal(double)), motor, SLOT(Rotate(double)));
    connect(this, SIGNAL(MotorTranslateSignal(int)), motor, SLOT(Translate(int)));
    connect(motor, SIGNAL(XRayOffSignal()), xsource, SLOT(XRayOff()), Qt::UniqueConnection);
	connect(this, SIGNAL(MotorPulseStopSignal()), motor, SLOT(StopPulse()),
		static_cast<Qt::ConnectionType>(Qt::BlockingQueuedConnection | Qt::UniqueConnection));
	connect(this, SIGNAL(XRayAbortSignal()), xsource, SLOT(AbortAcquisition()),
		static_cast<Qt::ConnectionType>(Qt::BlockingQueuedConnection | Qt::UniqueConnection));

    // xray 
    connect(ui->btnXRayWarm, SIGNAL(clicked()), this, SLOT(btnXRayWarm_clicked()), Qt::UniqueConnection);
    connect(this, SIGNAL(XRayWarmUpSignal()), xsource, SLOT(WarmUP()), Qt::UniqueConnection);
    connect(ui->btnXRaySelfTest, SIGNAL(clicked()), xsource, SLOT(SelfTest()), Qt::UniqueConnection);
    connect(xsource, SIGNAL(UpdateTubeStatusSignal(int, double, double)), 
            this, SLOT(TubeStatus_changed(int, double, double)), Qt::UniqueConnection);
    connect(xsource, SIGNAL(ControllerOpLevelModulateSignal(int)), motor, SLOT(Pulse(int)), Qt::UniqueConnection);
    
    // correction and application mode
    connect(ui->btnModeActivate, SIGNAL(clicked()), this, SLOT(btnModeActivate_clicked()));
    connect(ui->tabWidget, SIGNAL(currentChanged(int)), this, SLOT(tabWidget_changed(int)));
    connect(this, SIGNAL(CheckTmplValiditySignal()), det, SLOT(CheckTmplValidity()));
    connect(det, SIGNAL(TmplValidityChangedSignal(int*)), this, SLOT(TmplValidity_changed(int*)));
    // Correct-page controls are connected in the constructor so the plan can be
    // selected and reviewed before detector initialization.
    connect(det, &Detector::XRayOnSignal, xsource, &XRay::XRayOn_PulseMode, Qt::UniqueConnection);
    // The detector worker is waiting for the image. This callback only writes
    // request-scoped data under a mutex and does not call the detector SDK.
    connect(xsource, &XRay::PulseFailed, det, &Detector::OnXRayPulseFailed,
        static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::UniqueConnection));
    connect(det, SIGNAL(MotorRotateSignal(double)), motor, SLOT(RotateAcq(double)), Qt::UniqueConnection);
    
    // acqurie
    connect(ui->btnSingleAcq, SIGNAL(clicked()), this, SLOT(btnSingleAcq_clicked()), Qt::UniqueConnection);
    connect(ui->btnContinousAcq, SIGNAL(clicked()), this, SLOT(btnContinousAcq_clicked()), Qt::UniqueConnection);
    connect(this, SIGNAL(SignalAcqSignal(int, int, int, int, int)), det, SLOT(SingleAcq(int, int, int, int, int)), Qt::UniqueConnection);
	connect(this, &HDCBCT::DarkFieldAcqSignal, det, &Detector::DarkFieldAcq, Qt::UniqueConnection);
    connect(this, SIGNAL(ContinousAcqSignal(int, int, int, int, int, int)), det, SLOT(ContinousAcq(int, int, int, int, int, int)), Qt::UniqueConnection);
    connect(det, SIGNAL(SetImageOnMainwindowSignal(ushort*, int, int, int)), this, SLOT(SetImageOnMainwindow(ushort*, int, int, int)), Qt::UniqueConnection);
    connect(livePreviewButton, SIGNAL(toggled(bool)), this, SLOT(btnLivePreview_clicked(bool)), Qt::UniqueConnection);
    connect(this, SIGNAL(LivePreviewRequestSignal(bool)), det, SLOT(SetLivePreviewEnabled(bool)), Qt::UniqueConnection);
    connect(det, SIGNAL(LivePreviewStateSignal(bool, QString)), this, SLOT(LivePreviewState_changed(bool, QString)), Qt::UniqueConnection);
    connect(ui->btnScram, SIGNAL(clicked()), this, SLOT(btnScram_clicked()), Qt::UniqueConnection);

    livePreviewButton->setEnabled(true);
    ui->btnXRayWarm->setEnabled(true);
    ui->btnXRaySelfTest->setEnabled(true);
    qInfo("Initialization successfully");
}


void HDCBCT::btnRotate_pressed()
{
    int v;
    if (sender() == ui->btnRotate)
        v = ui->sbRotateAngle->value();
    else if (sender() == ui->btnRotate_2)
        v = ui->sbRotateAngle_2->value();
    else
        return;
    if (v < 0)
        emit MotorRotateSignal(1);
    else
        emit MotorRotateSignal(double(v));
}

void HDCBCT::btnRotate_released()
{
    int v;
    if (sender() == ui->btnRotate)
        v = ui->sbRotateAngle->value();
    else if (sender() == ui->btnRotate_2)
        v = ui->sbRotateAngle_2->value();
    return;
    if (v < 0)
        emit MotorRotateSignal(0);
}


void HDCBCT::btnMoveIn_pressed()
{
    emit MotorTranslateSignal(1);
}


void HDCBCT::btnMoveIn_released()
{
    emit MotorTranslateSignal(0);
}


void HDCBCT::btnMoveOut_pressed()
{
    emit MotorTranslateSignal(-1);
}


void HDCBCT::btnMoveOut_released()
{
    emit MotorTranslateSignal(0);
}


void HDCBCT::btnXRayWarm_clicked()
{
	if (!init_completed)
	{
		ShowMessage(2, "Initialize and connect the X-ray source before starting warm-up.");
		return;
	}
	qInfo("[APP][XRAY] Warm-up start/stop button pressed");
	QMessageBox confirm(this);
	confirm.setIcon(QMessageBox::Warning);
	confirm.setWindowTitle("Confirm source-managed X-ray warm-up");
	confirm.setText("The source-reported SWE state controls this operation. If SWE=2, the application sends XON once to start the source-managed warm-up; if SWE=1, it only monitors the existing cycle. It does not send HIV/CUR settings or a WUP command.\n\n"
		"This button does not set the Acquire-page targets and does not request a detector image. XON can enable X-ray output. The application polls SWE and requests XOF when SWE=0. Clicking this button again while monitoring requests XOF to stop. Confirm the approved radiation-safety conditions before continuing. If a command is rejected or status cannot be read, the sequence stops without retry.");
	confirm.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
	confirm.setDefaultButton(QMessageBox::No);
	if (confirm.exec() != QMessageBox::Yes)
	{
		qInfo("[APP][XRAY] Warm-up start/stop request cancelled by operator");
		return;
	}
	qWarning("[APP][XRAY] Operator confirmed source-managed warm-up start/stop request");
    emit XRayWarmUpSignal();
}


void HDCBCT::TubeStatus_changed(int status, double v, double c)
{
    ui->lbXRayVoltage->setText(QString::number(v, 'g', 4) + " kV");
	ui->lbXRayVoltage_2->setText("Measured " + QString::number(v, 'g', 4) + " kV");
    ui->lbXRayCurrent->setText(QString::number(c, 'g', 4) + " uA");
	ui->lbXRayCurrent_2->setText("Measured " + QString::number(c, 'g', 4) + " uA");
    const QString statusText = tube_status_map.value(status, QString("Unknown (%1)").arg(status));
    ui->lbXRayStatus->setText(statusText);
    ui->lbXRayStatusColor->setPalette(status == 2 || status == 3
        ? status_on : status == 1 || status == 6
            ? status_run : status_off);
    if (status != last_ui_tube_status)
    {
        qInfo("[APP][XRAY][UI] Displayed state changed: %d '%s' measured=%.3f kV / %.3f uA",
            status, qPrintable(statusText), v, c);
        last_ui_tube_status = status;
    }
}


void HDCBCT::btnModeActivate_clicked()
{
    if (!det || !det->instance || !workdir_manager) return;
    if (livePreviewActive || livePreviewTransitionPending)
    {
        ShowMessage(1, "Stop real-time preview before changing the detector application mode.");
        return;
    }

    auto selected_mode = ui->AppModeTable->selectionModel()->currentIndex();
    if (selected_mode.isValid())
    {
        int index = selected_mode.row();
		if (index < 0 || index >= workdir_manager->appmode_info.size())
		{
			ui->AppModeTable->clearSelection();
			return;
		}
		const auto& requestedMode = workdir_manager->appmode_info[index];
		const QString requestedSubset = requestedMode.subset.trimmed();
		const QByteArray subsetBytes = requestedSubset.toLocal8Bit();
		if (active_appmode_row >= 0 && active_appmode_row < ui->AppModeTable->rowCount())
			delete ui->AppModeTable->takeItem(active_appmode_row, activity_column);
		active_appmode_row = -1;

		qInfo("[APP][MODE] Requesting subset='%s' expected AppMode=%d ExpMode=%d",
			qPrintable(requestedSubset), requestedMode.AppMode, requestedMode.ExpMode);
		int ret = det->instance->SyncInvoke(Cmd_SetCaliSubset, subsetBytes.constData(), 10000);
        if (Err_OK == ret)
            qInfo("Set CaliSubset successfully\n");
        else {
            qInfo("Set CaliSubset failed. Error info: %s\n", det->instance->GetErrorInfo(ret).c_str());
			ui->AppModeTable->clearSelection();
            return;
        }

		// Cmd_SetCaliSubset is the supported mode-switch path for this Mammo1012P SDK.
		// Do not show the row as active until the SDK's subset and mode attributes agree.
		QElapsedTimer readbackTimer;
		readbackTimer.start();
		QString actualSubset;
		int actualAppMode = -1;
		int actualExpMode = -1;
		bool modeConfirmed = false;
		do
		{
			AttrResult activeSubset{};
			AttrResult activeAppMode{};
			AttrResult activeExpMode{};
			det->instance->GetAttr(Attr_CurrentSubset, activeSubset);
			det->instance->GetAttr(Attr_UROM_AppMode, activeAppMode);
			det->instance->GetAttr(Attr_UROM_ExpMode, activeExpMode);
			actualSubset = QString::fromLocal8Bit(activeSubset.strVal).trimmed();
			actualAppMode = activeAppMode.nVal;
			actualExpMode = activeExpMode.nVal;
			modeConfirmed = actualSubset == requestedSubset &&
				actualAppMode == requestedMode.AppMode && actualExpMode == requestedMode.ExpMode;
			if (!modeConfirmed && readbackTimer.elapsed() < 3000)
				QThread::msleep(100);
		} while (!modeConfirmed && readbackTimer.elapsed() < 3000);

		if (!modeConfirmed)
		{
			qCritical("[APP][MODE] SDK accepted subset command but full mode readback did not match: requested='%s' (%d,%d), actual='%s' (%d,%d)",
				qPrintable(requestedSubset), requestedMode.AppMode, requestedMode.ExpMode,
				qPrintable(actualSubset), actualAppMode, actualExpMode);
			ShowMessage(2, QString("The detector accepted the subset command but did not confirm the requested mode. Requested='%1' (AppMode=%2, ExpMode=%3); detector reports='%4' (AppMode=%5, ExpMode=%6). The row was not activated and acquisition remains blocked.")
				.arg(requestedSubset).arg(requestedMode.AppMode).arg(requestedMode.ExpMode)
				.arg(actualSubset.isEmpty() ? QString("(empty)") : actualSubset)
				.arg(actualAppMode).arg(actualExpMode));
			ui->AppModeTable->clearSelection();
			return;
		}
        ui->AppModeTable->setItem(index, activity_column, new QTableWidgetItem("enable"));
		active_appmode_row = index;
		qInfo("[APP][MODE] Activated subset='%s' AppMode=%d ExpMode=%d row=%d",
			qPrintable(requestedSubset), actualAppMode, actualExpMode, index);
		UpdateAcquisitionControls();
		emit CheckTmplValiditySignal();
    }
    ui->AppModeTable->clearSelection();
}


void HDCBCT::tabWidget_changed(int index)
{
    if (index == 1)
    {
        qInfo("Check template validity\n");
        emit CheckTmplValiditySignal();
    }
}


void HDCBCT::TmplValidity_changed(int attr[4])
{
    for (int i = 0; i < 4; i++)
    {
        switch (attr[i])
        {
        case Enm_CaliDataState_NoData:
            this->tmpl_validity[i]->setText(QStringLiteral("无数据"));
            break;
        case Enm_CaliDataState_Valid:
            this->tmpl_validity[i]->setText(QStringLiteral("有效"));
            break;
        default:
            this->tmpl_validity[i]->setText(QStringLiteral("无效"));
            break;
        }
    }
}


void HDCBCT::btnGetCorrectFile_clicked()
{
    auto correct_ini = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择三类模板采集计划 INI"), "", QStringLiteral("INI 文件 (*.ini)")
    );

    if (correct_ini.isEmpty())
        return;
    ui->leCorrectIni->setText(correct_ini);

	DefectPlanSummary defectPlan;
	QString defectPlanError;
	const bool defectPlanValid = ReadDefectPlan(correct_ini, workdir, defectPlan, defectPlanError);
	if (defectPlanValid)
	{
		ui->leDefectStage->setText(QStringLiteral("0/%1").arg(defectPlan.stageCount));
		ui->leDefectExpTime->setText(QStringLiteral("%1 ms").arg(defectPlan.exposureMs));
		ui->leDetectFrameNum->setText(QString::number(defectPlan.framesPerStage));
		ui->leDefectStage->setToolTip(QStringLiteral("SDK 计划：%1 个曝光阶段").arg(defectPlan.stageCount));
		ui->leDefectExpTime->setToolTip(QStringLiteral("来自 [Defect]/MainExpTime"));
		ui->leDetectFrameNum->setToolTip(QStringLiteral("来自 [Defect]/FrameNumber"));
		if (QLabel* planHint = ui->groupBox_7->findChild<QLabel*>(QStringLiteral("lbDefectPlanHint")))
			planHint->setText(QStringLiteral("已核对 %1 个 SDK 阶段：\n%2")
				.arg(defectPlan.stageCount).arg(defectPlan.stageDescriptions.join(QLatin1Char('\n'))));
	}
	else
	{
		ui->leDefectStage->clear();
		ui->leDefectExpTime->clear();
		ui->leDetectFrameNum->clear();
		if (QLabel* planHint = ui->groupBox_7->findChild<QLabel*>(QStringLiteral("lbDefectPlanHint")))
			planHint->setText(QStringLiteral("配置无效：%1").arg(defectPlanError));
	}
	ui->btnGenerateDefect->setEnabled(QFileInfo(correct_ini).isFile());

	GainPlanSummary gainPlan;
	QString gainPlanError;
	const bool gainPlanValid = ReadGainPlan(correct_ini, workdir, gainPlan, gainPlanError);
	if (QLabel* planHint = ui->groupBox_6->findChild<QLabel*>(QStringLiteral("lbSdkGainPlanHint")))
	{
		if (gainPlanValid)
			planHint->setText(QStringLiteral("已核对 %1 个 SDK 曝光点、共 %2 帧配置：\n%3")
				.arg(gainPlan.pointCount).arg(gainPlan.configuredFrames)
				.arg(gainPlan.pointDescriptions.join(QLatin1Char('\n'))));
		else
			planHint->setText(QStringLiteral("Gain 计划尚未通过配置核对：%1").arg(gainPlanError));
	}
	if (QPushButton* sdkGainButton = ui->groupBox_6->findChild<QPushButton*>(QStringLiteral("btnGenerateSdkGain")))
		sdkGainButton->setEnabled(QFileInfo(correct_ini).isFile());
}


void HDCBCT::btnGenerateOffset_clicked()
{
    if (livePreviewActive || livePreviewTransitionPending)
    {
        ShowMessage(1, "Stop real-time preview before generating detector templates.");
        return;
    }
    if (!det->instance) return;
    if (!CheckOffsetGenerationMode()) return;
	QString targetError;
	if (!CheckSdkTemplateOutputTarget(targetError))
	{
		ShowMessage(2, targetError);
		return;
	}
	const QString targetDirectory = QDir(workdir).filePath(QStringLiteral("Correct"));
	if (QMessageBox::question(this, QStringLiteral("生成 SDK Offset"),
		QStringLiteral("SDK 将在当前工作目录生成 Offset 暗场模板，不会请求 X-ray 曝光。\n\n输出位置：%1\n\n请确认球管输出已关闭、探测器处于目标模式，并且此工作目录用于隔离模板生成。继续吗？")
			.arg(targetDirectory), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;

	this->tmpl_validity[0]->setText(QStringLiteral("生成中"));
	ui->btnGenerateOffset->setEnabled(false);
    emit DetGenerateOffsetTmplSignal();
}


void HDCBCT::btnGenerateDefect_clicked()
{
    if (livePreviewActive || livePreviewTransitionPending)
    {
        ShowMessage(1, "Stop real-time preview before generating detector templates.");
        return;
    }
	if (!det->instance)
	{
		ShowMessage(2, QStringLiteral("请先连接探测器，再生成 SDK Defect。"));
		return;
	}
	if (!xsource || !xsource->initialized)
	{
		ShowMessage(2, QStringLiteral("Defect 各点需要本软件控制 X-ray；光源未连接，尚未开始曝光。"));
		return;
	}
    if (CheckExpMode()) return;
	DefectPlanSummary defectPlan;
	QString defectPlanError;
	if (!ReadDefectPlan(ui->leCorrectIni->text(), workdir, defectPlan, defectPlanError))
	{
		ShowMessage(2, defectPlanError);
		return;
	}
	QString targetError;
	if (!CheckSdkTemplateOutputTarget(targetError))
	{
		ShowMessage(2, targetError);
		return;
	}
	const QString confirmation = QStringLiteral(
		"即将使用 SDK 生成 Defect 模板。流程会按当前计划调用 HDCBCT 光源控制，实际发射 X-ray。\n\n"
		"工作目录：%1\n输出位置：%2\n计划：\n%3\n\n"
		"确认平场/采集条件和现场光源安全已复核后再继续。")
		.arg(workdir, QDir(workdir).filePath(QStringLiteral("Correct")),
			defectPlan.stageDescriptions.join(QLatin1Char('\n')));
	if (QMessageBox::question(this, QStringLiteral("确认生成 SDK Defect"), confirmation,
		QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;

	this->tmpl_validity[1]->setText(QStringLiteral("生成中"));
	ui->btnGenerateDefect->setEnabled(false);
    emit DetGenerateDefectTmplSignal(ui->leCorrectIni->text());
}


void HDCBCT::btnGenerateGain_clicked()
{
	if (livePreviewActive || livePreviewTransitionPending)
	{
		ShowMessage(1, QStringLiteral("请先停止实时预览，再生成 SDK Gain 模板。"));
		return;
	}
	if (!det || !det->instance)
	{
		ShowMessage(2, QStringLiteral("请先连接探测器，并在 Home 页选择隔离的 SDK 工作目录。"));
		return;
	}
	if (!xsource || !xsource->initialized)
	{
		ShowMessage(2, QStringLiteral("SDK Gain 需要本软件的 X-ray 控制器已连接；尚未开始生成或曝光。"));
		return;
	}
	if (CheckExpMode())
		return;

	GainPlanSummary gainPlan;
	QString gainPlanError;
	if (!ReadGainPlan(ui->leCorrectIni->text(), workdir, gainPlan, gainPlanError))
	{
		ShowMessage(2, gainPlanError);
		return;
	}
	QString targetError;
	if (!CheckSdkTemplateOutputTarget(targetError))
	{
		ShowMessage(2, targetError);
		return;
	}
	const QString confirmation = QStringLiteral(
		"即将使用 iRay SDK 生成原生 .gn。HDCBCT 将按下面的计划逐点请求光源曝光；共 %1 个点、SDK 帧数配置合计 %2。\n\n"
		"工作目录：%3\n输出位置：%4\n计划：\n%5\n\n"
		"当前历史记录中，旧计划首点曾测得 CenterValue 296，而 SDK 目标为 1000，未生成 .gn。请确认本次计划和每点目标灰度已经重新复核。继续吗？")
		.arg(gainPlan.pointCount).arg(gainPlan.configuredFrames).arg(workdir)
		.arg(QDir(workdir).filePath(QStringLiteral("Correct")))
		.arg(gainPlan.pointDescriptions.join(QLatin1Char('\n')));
	if (QMessageBox::question(this, QStringLiteral("确认生成 SDK Gain"), confirmation,
		QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;

	if (QPushButton* sdkGainButton = ui->groupBox_6->findChild<QPushButton*>(QStringLiteral("btnGenerateSdkGain")))
		sdkGainButton->setEnabled(false);
	this->tmpl_validity[2]->setText(QStringLiteral("生成中"));
	emit DetGenerateGainTmplSignal(ui->leCorrectIni->text());
}


void HDCBCT::btnGenerateSingleGain_clicked()
{
	ShowMessage(1, "Vendor SDK SingleGain generation is not part of the local multi-point workflow.");
}


void HDCBCT::TmplGenerationStage_updated(int type, QString msg)
{
    this->tmpl_stage[type]->setText(msg);
}


void HDCBCT::TmplGenerationExpTime_updated(int type, QString msg)
{
    this->tmpl_exp_time[type]->setText(msg);
}


void HDCBCT::TmplGenerationFrameNumber_updated(int type, QString msg)
{
    this->tmpl_frame_number[type]->setText(msg);
}


void HDCBCT::TmplGeneration_completed(int type, int ret)
{
	if (type < 0 || type >= 4)
		return;
	if (ret)
		this->tmpl_validity[type]->setText(QStringLiteral("生成失败"));
	else
		this->tmpl_validity[type]->setText(QStringLiteral("生成完成，刷新状态…"));
	if (type == 0)
		ui->btnGenerateOffset->setEnabled(true);
	else if (type == 1)
		ui->btnGenerateDefect->setEnabled(true);
	else if (type == 2)
	{
		if (QPushButton* sdkGainButton = ui->groupBox_6->findChild<QPushButton*>(QStringLiteral("btnGenerateSdkGain")))
			sdkGainButton->setEnabled(true);
	}
	if (!ret && init_completed)
		emit CheckTmplValiditySignal();
}


void HDCBCT::btnLivePreview_clicked(bool enabled)
{
    if (livePreviewTransitionPending)
        return;

    if (!enabled && !livePreviewActive)
    {
        if (livePreviewButton)
        {
            const QSignalBlocker blocker(livePreviewButton);
            livePreviewButton->setChecked(false);
        }
        return;
    }

    if (!det || !det->instance)
    {
        if (livePreviewButton)
        {
            const QSignalBlocker blocker(livePreviewButton);
            livePreviewButton->setChecked(false);
        }
        if (livePreviewStatus)
            livePreviewStatus->setText("Initialize the detector first.");
        ShowMessage(1, "Initialize and connect the detector before starting real-time preview.");
        return;
    }

    livePreviewTransitionPending = true;
    if (enabled)
    {
        livePreviewFrameReceived = false;
        ResetAcquisitionPreview("Waiting for a live detector frame...");
    }
    if (livePreviewButton)
        livePreviewButton->setEnabled(false);
    if (livePreviewStatus)
        livePreviewStatus->setText(enabled
            ? "Starting detector image stream (Level 4879.822 / Window 3629.285)..."
            : "Stopping detector image stream and restoring the previous profile...");
    emit LivePreviewRequestSignal(enabled);
}


void HDCBCT::LivePreviewState_changed(bool enabled, QString message)
{
    if (!det || !det->instance)
    {
        livePreviewActive = false;
        livePreviewTransitionPending = false;
        if (livePreviewButton)
        {
            const QSignalBlocker blocker(livePreviewButton);
            livePreviewButton->setChecked(false);
            livePreviewButton->setEnabled(false);
        }
        if (livePreviewStatus)
            livePreviewStatus->setText("Detector disconnected.");
        ResetAcquisitionPreview("Detector disconnected.");
        return;
    }

    const bool frameWasReceived = livePreviewFrameReceived;
    livePreviewActive = enabled;
    livePreviewTransitionPending = false;
    if (!enabled)
        livePreviewFrameReceived = false;
    if (livePreviewButton)
    {
        const QSignalBlocker blocker(livePreviewButton);
        livePreviewButton->setChecked(enabled);
        livePreviewButton->setEnabled(det && det->instance);
    }

    if (livePreviewStatus)
    {
        if (!message.isEmpty())
            livePreviewStatus->setText(message);
        else
            livePreviewStatus->setText(enabled
                ? "Detector image stream started; waiting for a frame (Level 4879.822 / Window 3629.285)..."
                : "Preview is off.");
    }

    if (enabled && message.isEmpty())
    {
        QTimer::singleShot(15000, this, [this]()
        {
            if (livePreviewActive && !livePreviewFrameReceived && livePreviewStatus)
            {
                qWarning("[APP][PREVIEW] No detector image frame arrived within 15000 ms; requesting stream stop and profile restoration");
                livePreviewTransitionPending = true;
                if (livePreviewButton)
                    livePreviewButton->setEnabled(false);
                livePreviewStatus->setText("No detector frame received; stopping the image stream...");
                ResetAcquisitionPreview("No detector frame received.\nStopping image stream...");
                emit LivePreviewRequestSignal(false);
            }
        });
    }

    if (!enabled && !message.isEmpty() && !livePreviewFrameReceived)
        ResetAcquisitionPreview("Live preview did not start.\nNo live detector frame is available.");
    else if (!enabled && message.isEmpty() && !frameWasReceived)
        ResetAcquisitionPreview("Preview stopped.\nNo detector frame was received.");

    if (!message.isEmpty())
        ShowMessage(1, message);
}


void HDCBCT::btnSingleAcq_clicked()
{
	const int frames = ui->sbFrames->value();
	const int v = ui->sbTubeV->value();
	const int c = ui->sbTubeC->value();
	const int exp_time = ui->sbExpTime->value();
	const bool darkField = darkFieldModeCheckBox && darkFieldModeCheckBox->isChecked();
	qInfo("[APP][ACQ] Single Acquire clicked: detector-ready=%d active-mode-row=%d frames=%d target=%d kV/%d uA exposure=%d ms",
		det && det->instance, active_appmode_row, frames, v, c, exp_time);
    if (!det || !det->instance)
    {
        ShowMessage(2, "Initialize and connect the detector before starting single acquisition.");
        return;
    }
    if (livePreviewActive || livePreviewTransitionPending)
    {
        ShowMessage(1, "Stop real-time preview before starting a single acquisition.");
        return;
    }
	QString modeError;
	if (!HasManualAcquisitionMode(modeError))
	{
		qWarning("[APP][ACQ] Single acquisition stopped before detector/X-ray commands: %s", qPrintable(modeError));
		ShowMessage(2, modeError);
		return;
	}
    
    if (frames <= 0)
    {
		qWarning("[APP][ACQ] Single acquisition stopped before detector/X-ray commands: frame count must be positive (frames=%d)", frames);
        ShowMessage(2, "Frame count must be greater than zero.");
        return;
    }
	if (darkField && frames > 255)
	{
		qWarning("[APP][ACQ] Dark-field acquisition stopped before detector commands: SDK nFrames limit is 255 (frames=%d)", frames);
		ShowMessage(2, QStringLiteral("暗场帧数不能超过 255（iRay SDK 的 nFrames 参数上限）。"));
		return;
	}

    const int appmode = det->GetAppMode();
	const QString activeSubset = active_appmode_row >= 0 && workdir_manager &&
		active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size())
		? workdir_manager->appmode_info[active_appmode_row].subset : QString("(unconfirmed)");
	qInfo("[APP][ACQ] Single acquisition request: mode='%s' AppMode=%d frames=%d target=%d kV/%d uA exposure=%d ms",
		qPrintable(activeSubset), appmode, frames, v, c, exp_time);
    if (appmode == 3 && !darkField)
    {
        AttrResult attr{};
        det->instance->GetAttr(Cfg_TomoFrames, attr);
        const int tomoFrames = attr.nVal;
        if (tomoFrames <= 0 || frames % tomoFrames != 0)
        {
			qWarning("[APP][ACQ] Single acquisition stopped before detector/X-ray commands: Tomo frames=%d must be a multiple of Cfg_TomoFrames=%d",
				frames, tomoFrames);
           ShowMessage(2, QString("Tomo mode requires the frame count to be a multiple of Cfg_TomoFrames (%1).").arg(tomoFrames));
           return;
        }
    }

	QStringList missingParameters;
	if (!darkField && v <= 0)
		missingParameters << "Target Voltage must be positive";
	if (!darkField && c <= 0)
		missingParameters << "Target Current must be positive";
	if (!darkField && exp_time <= 0)
		missingParameters << "Exposure Time must be positive";
	if (!missingParameters.isEmpty())
    {
		const QString reason = missingParameters.join("; ");
		qWarning("[APP][ACQ] Single acquisition stopped before detector/X-ray commands: %s (frames=%d target=%d kV/%d uA exposure=%d ms)",
			qPrintable(reason), frames, v, c, exp_time);
		ShowMessage(2, QString("Cannot start single acquisition: %1. No detector or X-ray command was sent.")
			.arg(reason));
        return;
    }
	QString correctionError;
	if (!darkField && !ValidateAcquisitionCorrections(correctionError))
	{
		ShowMessage(2, correctionError);
		return;
	}
	const auto& activeMode = workdir_manager->appmode_info[active_appmode_row];
	const QString confirmText = darkField
		? QString("This will request %1 detector dark frame(s). HDCBCT will not send an X-ray exposure pulse. The SDK guide documents this dark-image command as part of its dynamic Defect workflow; validate standalone dark capture on the detector with a small frame count first.\n\nSubset: %2\nAppMode / ExpMode: %3 / %4\nTarget: 0 kV / 0 uA\nDetector exposure window: read from active detector profile\n\nConfirm at the source panel that X-ray output is OFF and the imaging field is clear.")
			.arg(frames).arg(activeMode.subset).arg(activeMode.AppMode).arg(activeMode.ExpMode)
		: QString("This will request detector acquisition and X-ray output.\n\nSubset: %1\nAppMode / ExpMode: %2 / %3\nFrames (and possible X-ray pulses): %4\nTarget: %5 kV / %6 uA\nExposure window: %7 ms\n\nContinue only if these settings and the source state have been confirmed under your approved procedure.")
			.arg(activeMode.subset).arg(activeMode.AppMode).arg(activeMode.ExpMode).arg(frames)
			.arg(v).arg(c).arg(exp_time);
	if (QMessageBox::question(this, darkField ? QStringLiteral("Confirm dark-field acquisition") : QStringLiteral("Confirm X-ray acquisition"), confirmText,
		QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
	{
		qInfo("[APP][ACQ] Operator cancelled single acquisition at the pre-exposure confirmation");
		return;
	}
	if (darkField)
	{
		SetScramRequested(0);
		emit DarkFieldAcqSignal(frames);
		return;
	}

    int tmpl_checked = 0;
    if (ui->rbOffset->isChecked())
    {
        tmpl_checked |= GetOffsetCorrectionOption(det, appmode);
    }
    if (ui->rbDefect->isChecked())
        tmpl_checked |= Enm_CorrectOp_SW_Defect;
    if (ui->rbGain->isChecked())
        tmpl_checked |= Enm_CorrectOp_SW_Gain;
    else if (localGainCorrectionCheckBox && localGainCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalGainCorrectionFlag;
    if (localOffsetCorrectionCheckBox && localOffsetCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalOffsetCorrectionFlag;
    if (localDefectCorrectionCheckBox && localDefectCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalDefectCorrectionFlag;
    SetScramRequested(0);
    emit SignalAcqSignal(v, c, exp_time, frames, tmpl_checked);
}


void HDCBCT::btnContinousAcq_clicked()
{
    if (!det || !det->instance)
    {
        ShowMessage(2, "Initialize and connect the detector before starting continuous acquisition.");
        return;
    }
    if (livePreviewActive || livePreviewTransitionPending)
    {
        ShowMessage(1, "Stop real-time preview before starting a continuous acquisition.");
        return;
    }
	QString modeError;
	if (!HasManualAcquisitionMode(modeError))
	{
		qWarning("[APP][ACQ] Continuous acquisition stopped before detector/X-ray commands: %s", qPrintable(modeError));
		ShowMessage(2, modeError);
		return;
	}

    int frames = ui->sbFrames->value(), projs = ui->sbAcqProjNum->value();
    if (frames <= 0 || projs <= 0)
    {
        ShowMessage(2, "Frame and projection counts must be greater than zero.");
        return;
    }

    const int appmode = det->GetAppMode();
    if (appmode == 2 && frames % 2 != 0)
    {
        ShowMessage(2, "Stereo acquisition requires an even frame count.");
        return;
    }
    if (appmode == 3)
    {
        AttrResult attr{};
        det->instance->GetAttr(Cfg_TomoFrames, attr);
        const int tomoFrames = attr.nVal;
        if (tomoFrames <= 0 || frames % tomoFrames != 0)
        {
            ShowMessage(2, QString("Tomo mode requires the frame count to be a multiple of Cfg_TomoFrames (%1).")
                .arg(tomoFrames));
            return;
        }
    }

    int v = ui->sbTubeV->value(), c = ui->sbTubeC->value();
    int exp_time = ui->sbExpTime->value();
	if ((darkFieldModeCheckBox && darkFieldModeCheckBox->isChecked()) || v <= 0 || c <= 0)
	{
		ShowMessage(1, QStringLiteral("暗场只支持 Single Acquire。若进行普通连续扫描，请先取消暗场并设置正电压、正电流。"));
		return;
	}
    qInfo("[APP][ACQ] Continuous acquisition parameters: mode='%s' frames=%d projections=%d target=%d kV/%d uA exposure=%d ms",
		qPrintable(workdir_manager->appmode_info[active_appmode_row].subset), frames, projs, v, c, exp_time);
	QStringList missingParameters;
	if (v <= 0)
		missingParameters << "Target Voltage must be positive";
	if (c <= 0)
		missingParameters << "Target Current must be positive";
	if (exp_time <= 0)
		missingParameters << "Exposure Time must be positive";
	if (!missingParameters.isEmpty())
    {
		const QString reason = missingParameters.join("; ");
		qWarning("[APP][ACQ] Continuous acquisition stopped before detector/X-ray commands: %s (frames=%d projections=%d target=%d kV/%d uA exposure=%d ms)",
			qPrintable(reason), frames, projs, v, c, exp_time);
		ShowMessage(2, QString("Cannot start continuous acquisition: %1. No detector or X-ray command was sent.")
			.arg(reason));
        return;
    }
	QString correctionError;
	if (!ValidateAcquisitionCorrections(correctionError))
	{
		ShowMessage(2, correctionError);
		return;
	}
	const auto& activeMode = workdir_manager->appmode_info[active_appmode_row];
	const qint64 plannedPulses = static_cast<qint64>(frames) * projs;
	const QString confirmText = QString("This will request a continuous detector acquisition and may issue up to %1 X-ray pulses.\n\nSubset: %2\nAppMode / ExpMode: %3 / %4\nFrames per acquisition: %5\nProjection count: %6\nTarget: %7 kV / %8 uA\nExposure window: %9 ms\n\nContinue only if these settings and the source state have been confirmed under your approved procedure.")
		.arg(plannedPulses).arg(activeMode.subset).arg(activeMode.AppMode).arg(activeMode.ExpMode)
		.arg(frames).arg(projs).arg(v).arg(c).arg(exp_time);
	if (QMessageBox::question(this, "Confirm continuous X-ray acquisition", confirmText,
		QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
	{
		qInfo("[APP][ACQ] Operator cancelled continuous acquisition at the pre-exposure confirmation");
		return;
	}
    int tmpl_checked = 0;
    if (ui->rbOffset->isChecked())
    {
        tmpl_checked |= GetOffsetCorrectionOption(det, appmode);
    }
    if (ui->rbDefect->isChecked())
        tmpl_checked |= Enm_CorrectOp_SW_Defect;
    if (ui->rbGain->isChecked())
        tmpl_checked |= Enm_CorrectOp_SW_Gain;
    else if (localGainCorrectionCheckBox && localGainCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalGainCorrectionFlag;
    if (localOffsetCorrectionCheckBox && localOffsetCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalOffsetCorrectionFlag;
    if (localDefectCorrectionCheckBox && localDefectCorrectionCheckBox->isChecked())
        tmpl_checked |= kLocalDefectCorrectionFlag;
    SetScramRequested(0);
    emit ContinousAcqSignal(v, c, exp_time, frames, projs, tmpl_checked);
}


void HDCBCT::btnScram_clicked()
{
    qInfo("Acquisition stop requested by user");
    SetScramRequested(1);
	emit MotorPulseStopSignal();
	emit XRayAbortSignal();
}
