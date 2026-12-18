#include <QtDebug>
#include <QThreadPool>
#include <QDir>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSettings>
#include <QThread>
#include <QCoreApplication>
#include <chrono>
#include <cmath>
#include <iostream>
#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include "detector.h"

#include <limits>
#include <QFileInfo>
#include "motor.h"
#include "filetools.h"

#define MIN(a, b) (((a) < (b)) ? (a) : (b))

const int raw_image_width = 4681;
const int raw_image_hight = 5905;
static constexpr int kLocalGainCorrectionFlag = 0x40000000;
static constexpr int kLocalGainCalibrationFlag = 0x20000000;
static constexpr int kLocalOffsetCorrectionFlag = 0x10000000;
static constexpr int kLocalDefectCorrectionFlag = 0x08000000;
static std::shared_ptr<const LocalGainModel> s_activeLocalGainModel;
static std::atomic<bool> s_activeLocalGainCalibration{ false };

static QString FindProjectRootForLocalGain()
{
	QDir directory(QCoreApplication::applicationDirPath());
	for (int depth = 0; depth < 7; ++depth)
	{
		if (QFileInfo::exists(directory.filePath("template/test/gain/multipoint_gain.py")))
			return directory.absolutePath();
		if (!directory.cdUp())
			break;
	}
	return QString();
}

static std::shared_ptr<const LocalGainModel> LoadConfiguredLocalGainModel(
	bool useOffset, bool useDefect, bool useGain, QString& error)
{
	QSettings settings(QStringLiteral("HDCBCT"), QStringLiteral("HDCBCT"));
	QString gainDirectory = useGain ? settings.value(QStringLiteral("LocalGain/ModelDirectory")).toString().trimmed() : QString();
	QString offsetDirectory = useOffset ? settings.value(QStringLiteral("LocalOffset/ModelDirectory")).toString().trimmed() : QString();
	QString defectDirectory = useDefect ? settings.value(QStringLiteral("LocalDefect/ModelDirectory")).toString().trimmed() : QString();
	auto hasModelFiles = [](const QString& directory)
	{
		return QFileInfo(QDir(directory).filePath("metadata.json")).isFile() &&
			QFileInfo(QDir(directory).filePath("level_images.npy")).isFile() &&
			QFileInfo(QDir(directory).filePath("valid_mask.npy")).isFile();
	};
	if (useGain && !hasModelFiles(gainDirectory))
	{
		const QString projectRoot = FindProjectRootForLocalGain();
		if (!projectRoot.isEmpty())
		{
			const QDir sessions(QDir(projectRoot).filePath("template/test/gain/sessions"));
			const QFileInfoList sessionDirectories = sessions.entryInfoList(
				QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
			for (const QFileInfo& session : sessionDirectories)
			{
				const QString candidate = QDir(session.absoluteFilePath()).filePath("gainmodel");
				if (hasModelFiles(candidate))
				{
					gainDirectory = candidate;
					settings.setValue(QStringLiteral("LocalGain/ModelDirectory"), gainDirectory);
					break;
				}
			}
		}
	}
	if (useGain && !hasModelFiles(gainDirectory))
	{
		error = QStringLiteral("未找到可用的本地 Gain 模型（metadata.json、level_images.npy、valid_mask.npy）。请先在 Correct 页生成模板。");
		return nullptr;
	}
	if (useOffset && (!QFileInfo(QDir(offsetDirectory).filePath("metadata.json")).isFile() || !QFileInfo(QDir(offsetDirectory).filePath("offset_residual.npy")).isFile()))
	{
		error = QStringLiteral("未找到本地 Offset 模型文件；请先在 Correct 页生成 JSON/NPY 模型。");
		return nullptr;
	}
	if (useDefect && (!QFileInfo(QDir(defectDirectory).filePath("metadata.json")).isFile() || !QFileInfo(QDir(defectDirectory).filePath("defect_mask.npy")).isFile()))
	{
		error = QStringLiteral("未找到本地 Defect 模型文件；请先在 Correct 页生成 JSON/NPY 模型。");
		return nullptr;
	}
	const QString modelDirectory = QStringList{ offsetDirectory, defectDirectory, gainDirectory }.join('|');
	static std::mutex modelCacheMutex;
	static QString cachedDirectory;
	static std::shared_ptr<const LocalGainModel> cachedModel;
	std::lock_guard<std::mutex> lock(modelCacheMutex);
	if (cachedModel && cachedDirectory.compare(modelDirectory, Qt::CaseInsensitive) == 0)
		return cachedModel;
	auto loadedModel = LocalGainModel::LoadBundle(offsetDirectory, defectDirectory, gainDirectory, error);
	if (loadedModel)
	{
		cachedDirectory = modelDirectory;
		cachedModel = loadedModel;
	}
	return loadedModel;
}

class ActiveLocalGainModelScope
{
public:
	explicit ActiveLocalGainModelScope(std::shared_ptr<const LocalGainModel> model,
		bool calibrationCapture = false)
	{
		std::atomic_store_explicit(&s_activeLocalGainModel, std::move(model), std::memory_order_release);
		s_activeLocalGainCalibration.store(calibrationCapture, std::memory_order_release);
	}
	~ActiveLocalGainModelScope()
	{
		s_activeLocalGainCalibration.store(false, std::memory_order_release);
		std::atomic_store_explicit(&s_activeLocalGainModel, std::shared_ptr<const LocalGainModel>(), std::memory_order_release);
	}
};

static bool BuildLocalGainPreviewPixels(const ushort* callbackPixels, int sourceWidth, int sourceHeight,
	const std::shared_ptr<const LocalGainModel>& model, std::vector<ushort>& displayPixels, QString& error)
{
	if (!model || !callbackPixels || sourceWidth <= 0 || sourceHeight <= 0 ||
		model->rows != sourceWidth || model->columns != sourceHeight)
	{
		error = QStringLiteral("Local Gain model dimensions do not match the preview frame");
		return false;
	}

	const size_t pixelCount = static_cast<size_t>(sourceWidth) * sourceHeight;
	std::vector<ushort> transposed(pixelCount);
	for (int callbackRow = 0; callbackRow < sourceHeight; ++callbackRow)
		for (int callbackColumn = 0; callbackColumn < sourceWidth; ++callbackColumn)
			transposed[static_cast<size_t>(callbackRow) +
				static_cast<size_t>(callbackColumn) * sourceHeight] =
				callbackPixels[static_cast<size_t>(callbackRow) * sourceWidth + callbackColumn];

	std::vector<float> correctedMhdPixels;
	LocalGainCorrectionSummary summary;
	if (!model->Apply(transposed.data(), correctedMhdPixels, summary, error))
		return false;

	const int outputWidth = sourceHeight;
	const int outputHeight = sourceWidth;
	const bool fillKnown2x2Border = DisplayTransform::IsMammo1012P2x2Callback(sourceWidth, sourceHeight);
	displayPixels.resize(pixelCount);
	const auto sourcePixel = [&](int column, int row) -> double
	{
		return static_cast<double>(correctedMhdPixels[static_cast<size_t>(row) * outputWidth + column]);
	};
	for (int row = 0; row < outputHeight; ++row)
	{
		for (int column = 0; column < outputWidth; ++column)
		{
			const double value = fillKnown2x2Border
				? DisplayTransform::ExtendMhdDisplayPixel(column, row, sourcePixel)
				: sourcePixel(column, row);
			displayPixels[static_cast<size_t>(row) * outputWidth + column] =
				static_cast<ushort>(DisplayTransform::ToGray8(value));
		}
	}
	return true;
}

QMap<int, QString> appmode_map{
	{0, "Contact"},
	{1, "Magnification"},
	{2, "Stereo"},
	{3, "Tomo"},
};

QMap<int, QString> expmode_map{
	{0, "Normal"},
	{1, "Manual"},
	{2, "AEC"},
	{3, "Tomo_Manual"},
	{4, "Tomo_AEC"},
};



static FileTool workdir(""); 
static FileTool savedir(""); 
static HEVENT s_hNextStep = NULL;
static HEVENT s_hErrorEvent = NULL;
static HEVENT s_hExposureWindowEvent = NULL;
static HEVENT s_hAppModeInfoEvent = NULL;
HEVENT s_hRotateEvent = NULL;

CDetector* Detector::instance = nullptr;
Detector* Detector::pthis = nullptr;
static AcqIndex s_index{ 0 };
static AcqFrame s_frame{ 0 };
static const int s_acquisitionStageStopping = 2;
static std::atomic<int> s_acquisitionStage{ -1 };
enum SingleExposureState
{
	SingleExposureIdle,
	SingleExposureReadyForTrigger,
	SingleExposureTriggerPending,
	SingleExposureImageAccepted,
	SingleExposureStopping,
	SingleExposureError
};
static std::atomic<int> s_singleExposureState{ SingleExposureIdle };
static std::atomic<int> s_singleCallbackSequence{ 0 };
static std::atomic<int> s_singleExpectedImageCount{ 0 };
static std::atomic<bool> s_darkFieldAcquisition{ false };
static std::atomic<long long> s_lastContinuousPreviewMs{ 0 };
static constexpr long long s_continuousPreviewIntervalMs = 500;
static std::atomic<bool> s_livePreviewActive{ false };
static std::atomic<long long> s_lastLivePreviewMs{ 0 };
static std::atomic<unsigned int> s_previewSdkEventCount{ 0 };
static bool s_previewModeNeedsReset = false;
static bool s_previewCallbackEnabled = false;
struct LivePreviewProfileSnapshot
{
	QString subset;
	int appMode = -1;
	int expMode = -1;
	bool valid = false;
	bool changed = false;
};
static LivePreviewProfileSnapshot s_livePreviewProfile;
static bool s_livePreviewStreamStarted = false;
static int s_singleExpectedWidth = 0;
static int s_singleExpectedHeight = 0;
static int s_activeImageWidth = 0;
static int s_activeImageHeight = 0;
static std::atomic<bool> s_unexpectedSingleImage{ false };
static std::atomic<bool> s_invalidSingleImage{ false };
static std::atomic<bool> s_invalidImageGeometry{ false };
static std::atomic<bool> s_templateGenerationActive{ false };
static std::atomic<int> s_templateCenterValue{ -1 };
static std::atomic<bool> s_templateCenterValueAvailable{ false };
static std::atomic<bool> s_templateImageQualityNg{ false };
static std::mutex s_singleExposureMutex;
static std::vector<std::shared_ptr<std::atomic<int>>> s_singleSaveResults;
static std::vector<std::shared_ptr<std::atomic<int>>> s_continuousSaveResults;

class TemplateGenerationCallbackScope
{
public:
	TemplateGenerationCallbackScope()
	{
		s_acquisitionStage.store(-1, std::memory_order_release);
		s_templateGenerationActive.store(true, std::memory_order_release);
	}

	~TemplateGenerationCallbackScope()
	{
		s_templateGenerationActive.store(false, std::memory_order_release);
		s_acquisitionStage.store(-1, std::memory_order_release);
	}
};

static bool IsScramRequested()
{
	return InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&scram), 0, 0) != 0;
}

static void SetScramRequested(int value)
{
	InterlockedExchange(reinterpret_cast<volatile LONG*>(&scram), value);
}

static bool TryGetImageIntTag(const IRayImage* image, int tag, int& value)
{
	if (!image || image->propList.nItemCount <= 0 || !image->propList.pItems)
		return false;

	for (int i = 0; i < image->propList.nItemCount; ++i)
	{
		const IRayVariantMapItem& item = image->propList.pItems[i];
		if (item.nMapKey == tag)
		{
			value = item.varMapVal.val.nVal;
			return true;
		}
	}
	return false;
}

static int ReadPreviewSdkAttribute(CDetector* detector, int attributeId, AttrResult& result)
{
	memset(&result, 0, sizeof(result));
	if (!detector)
		return Err_NotInitialized;

	HMODULE sdkModule = GetModuleHandleW(L"FpdSys_MAM.dll");
	if (!sdkModule)
		return Err_LoadDllFailed;

	auto getAttr = reinterpret_cast<FnGetAttr>(GetProcAddress(sdkModule, IRAY_FPD_PROC_NAME_GETATTR));
	if (!getAttr)
		return Err_NotImplemented;

	IRayVariant value{};
	const int resultCode = getAttr(detector->DetectorID(), attributeId, &value);
	if (resultCode != Err_OK)
		return resultCode;

	if (value.vt == IVT_INT)
		result.nVal = value.val.nVal;
	else if (value.vt == IVT_FLT)
		result.fVal = value.val.fVal;
	else if (value.vt == IVT_STR)
		memcpy(result.strVal, value.val.strVal, IRAY_MAX_STR_LEN);
	else
		return Err_InvalidParamType;

	return Err_OK;
}

static bool WritePreviewModeToUserRam(
	CDetector* detector,
	int targetMode,
	QString& diagnostic,
	AttrResult& modeAttr,
	int& modeGetRet)
{
	memset(&modeAttr, 0, sizeof(modeAttr));
	modeGetRet = Err_NotInitialized;
	if (!detector)
	{
		diagnostic = "Preview mode change skipped because the detector is not initialized.";
		return false;
	}

	AttrResult stateAttr{};
	const int stateGetRet = ReadPreviewSdkAttribute(detector, Attr_State, stateAttr);
	if (stateGetRet != Err_OK)
	{
		diagnostic = QString("Could not read detector state before writing preview mode: code=%1, %2.")
			.arg(stateGetRet)
			.arg(QString::fromStdString(detector->GetErrorInfo(stateGetRet)));
		return false;
	}
	if (stateAttr.nVal != Enm_State_Ready)
	{
		diagnostic = QString("Detector is not Ready for a User RAM write (state=%1).")
			.arg(stateAttr.nVal);
		return false;
	}

	const int setRet = detector->SetAttr(Attr_UROM_PreviewImgMode_W, targetMode);
	if (setRet != Err_OK)
	{
		diagnostic = QString("SetAttr code=%1, %2; Cmd_WriteUserRAM was not sent.")
			.arg(setRet)
			.arg(QString::fromStdString(detector->GetErrorInfo(setRet)));
		return false;
	}

	// UROM write attributes are staged values. WriteUserRAM applies them for this
	// session; WriteUserROM would persist them across detector restarts.
	const int writeRet = detector->SyncInvoke(Cmd_WriteUserRAM, 10000);
	if (writeRet != Err_OK)
	{
		diagnostic = QString("SetAttr code=%1; Cmd_WriteUserRAM code=%2, %3.")
			.arg(setRet)
			.arg(writeRet)
			.arg(QString::fromStdString(detector->GetErrorInfo(writeRet)));
		return false;
	}

	modeGetRet = ReadPreviewSdkAttribute(detector, Attr_UROM_PreviewImgMode, modeAttr);
	diagnostic = QString("SetAttr code=%1; Cmd_WriteUserRAM code=%2; mode readback code=%3 value=%4.")
		.arg(setRet).arg(writeRet).arg(modeGetRet).arg(modeAttr.nVal);
	return modeGetRet == Err_OK && modeAttr.nVal == targetMode;
}

static bool RequestPreviewModeOff(CDetector* detector, QString& diagnostic)
{
	AttrResult modeAttr{};
	int modeGetRet = Err_NotInitialized;
	return WritePreviewModeToUserRam(detector, Enm_Off, diagnostic, modeAttr, modeGetRet);
}

static bool SetPreviewApplicationSubset(
	CDetector* detector,
	const QString& subset,
	int expectedAppMode,
	int expectedExpMode,
	QString& diagnostic)
{
	if (!detector || subset.trimmed().isEmpty())
	{
		diagnostic = "The detector or requested preview subset is unavailable.";
		return false;
	}

	const QByteArray subsetBytes = subset.trimmed().toLocal8Bit();
	const int setRet = detector->SyncInvoke(Cmd_SetCaliSubset, subsetBytes.constData(), 10000);
	if (setRet != Err_OK)
	{
		diagnostic = QString("Cmd_SetCaliSubset failed for '%1': code=%2, %3.")
			.arg(QString::fromLocal8Bit(subsetBytes)).arg(setRet)
			.arg(QString::fromStdString(detector->GetErrorInfo(setRet)));
		return false;
	}

	QElapsedTimer timer;
	timer.start();
	QString actualSubset;
	int actualAppMode = -1;
	int actualExpMode = -1;
	do
	{
		AttrResult subsetAttr{};
		AttrResult appModeAttr{};
		AttrResult expModeAttr{};
		const int subsetRet = ReadPreviewSdkAttribute(detector, Attr_CurrentSubset, subsetAttr);
		const int appModeRet = ReadPreviewSdkAttribute(detector, Attr_UROM_AppMode, appModeAttr);
		const int expModeRet = ReadPreviewSdkAttribute(detector, Attr_UROM_ExpMode, expModeAttr);
		if (subsetRet != Err_OK || appModeRet != Err_OK || expModeRet != Err_OK)
		{
			const int errorCode = subsetRet != Err_OK ? subsetRet : (appModeRet != Err_OK ? appModeRet : expModeRet);
			diagnostic = QString("Could not read back detector preview profile: code=%1, %2.")
				.arg(errorCode).arg(QString::fromStdString(detector->GetErrorInfo(errorCode)));
			return false;
		}
		actualSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
		actualAppMode = appModeAttr.nVal;
		actualExpMode = expModeAttr.nVal;
		if (actualSubset == subset.trimmed() && actualAppMode == expectedAppMode && actualExpMode == expectedExpMode)
		{
			diagnostic = QString("Detector profile confirmed: subset='%1' AppMode=%2 ExpMode=%3.")
				.arg(actualSubset).arg(actualAppMode).arg(actualExpMode);
			return true;
		}
		if (timer.elapsed() < 3000)
			QThread::msleep(100);
	} while (timer.elapsed() < 3000);

	diagnostic = QString("Detector did not confirm requested subset='%1' AppMode=%2 ExpMode=%3; actual subset='%4' AppMode=%5 ExpMode=%6.")
		.arg(subset.trimmed()).arg(expectedAppMode).arg(expectedExpMode)
		.arg(actualSubset).arg(actualAppMode).arg(actualExpMode);
	return false;
}

static bool RestoreLivePreviewProfile(CDetector* detector, QString& diagnostic)
{
	if (!s_livePreviewProfile.valid)
		return true;

	if (!s_livePreviewProfile.changed)
	{
		diagnostic = "The original detector profile was already a Normal profile; no profile change needed restoration.";
		s_livePreviewProfile = LivePreviewProfileSnapshot{};
		return true;
	}

	const bool restored = SetPreviewApplicationSubset(
		detector,
		s_livePreviewProfile.subset,
		s_livePreviewProfile.appMode,
		s_livePreviewProfile.expMode,
		diagnostic);
	if (restored)
		s_livePreviewProfile = LivePreviewProfileSnapshot{};
	return restored;
}

static bool IsLivePreviewFrameDue()
{
	const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	auto lastPreviewMs = s_lastLivePreviewMs.load(std::memory_order_relaxed);
	while (nowMs - lastPreviewMs >= s_continuousPreviewIntervalMs)
	{
		if (s_lastLivePreviewMs.compare_exchange_weak(
			lastPreviewMs, nowMs, std::memory_order_relaxed, std::memory_order_relaxed))
			return true;
	}
	return false;
}

static void ForwardLivePreviewImage(Detector* receiver, const IRayImage* image, const char* sourceEvent)
{
	if (!image || !image->pData || image->nWidth <= 0 || image->nHeight <= 0 ||
		image->nBytesPerPixel != static_cast<int>(sizeof(ushort)))
	{
		qWarning("[DETECTOR][PREVIEW] Invalid %s image buffer", sourceEvent);
		return;
	}
	if (!IsLivePreviewFrameDue())
		return;

	const qint64 pixelCount = static_cast<qint64>(image->nWidth) * image->nHeight;
	const qint64 byteCount = pixelCount * static_cast<qint64>(sizeof(ushort));
	if (pixelCount <= 0 || pixelCount > std::numeric_limits<int>::max() ||
		byteCount <= 0 || byteCount > std::numeric_limits<int>::max())
	{
		qWarning("[DETECTOR][PREVIEW] %s dimensions exceed the supported buffer size: %dx%d",
			sourceEvent, image->nWidth, image->nHeight);
		return;
	}

	auto* previewData = new (std::nothrow) ushort[static_cast<size_t>(pixelCount)];
	if (!previewData)
	{
		qWarning("[DETECTOR][PREVIEW] Cannot allocate %s image buffer", sourceEvent);
		return;
	}
	memcpy(previewData, image->pData, static_cast<size_t>(byteCount));
	if (receiver)
	{
		qInfo("[DETECTOR][PREVIEW] Received %s frame %dx%d",
			sourceEvent, image->nWidth, image->nHeight);
		emit receiver->SetImageOnMainwindowSignal(
			previewData, image->nWidth, image->nHeight, image->nBytesPerPixel);
	}
	else
		delete[] previewData;
}

static bool ValidateManualAcquisitionProfile(CDetector* detector, int appmode, int expmode,
	QString& currentSubset, QString& errorMessage)
{
	if (!detector)
	{
		errorMessage = "The detector is not initialized; no acquisition or X-ray pulse was started.";
		return false;
	}

	const int requiredExpMode = appmode == 3 ? Enm_ExpMode_Tomo_Manual : Enm_ExpMode_Manual;
	if ((appmode < 0 || appmode > 3) || expmode != requiredExpMode)
	{
		qWarning("Manual acquisition requires ExpMode=%d for AppMode=%d; active ExpMode=%d",
			requiredExpMode, appmode, expmode);
		errorMessage = QString("Manual acquisition is unavailable for the active mode pair (AppMode=%1, ExpMode=%2). This path requires ExpMode=%3; no detector acquisition or X-ray pulse was started. Select a matching, vendor-supported Manual/Tomo_Manual mode profile first.")
			.arg(appmode).arg(expmode).arg(requiredExpMode);
		return false;
	}

	AttrResult currentSubsetAttr{};
	detector->GetAttr(Attr_CurrentSubset, currentSubsetAttr);
	currentSubset = QString::fromLocal8Bit(currentSubsetAttr.strVal);

	QSettings appModeConfig(workdir.absoluteFilePath("MammoApplicationMode.ini"), QSettings::IniFormat);
	QString requiredSubset;
	for (const QString& group : appModeConfig.childGroups())
	{
		appModeConfig.beginGroup(group);
		const bool matches = appModeConfig.value("AppMode", -1).toInt() == appmode &&
			appModeConfig.value("ExpMode", -1).toInt() == expmode;
		if (matches)
			requiredSubset = appModeConfig.value("Subset").toString().trimmed();
		appModeConfig.endGroup();
		if (!requiredSubset.isEmpty())
			break;
	}

	// Manual acquisition subsets use their matching Normal profile's correction
	// directory. The detector SDK's own log records e.g. switching to
	// Filter1Mode4-1 while loading correction files from Correct/Filter1Mode4.
	QString correctionSubset;
	for (const QString& group : appModeConfig.childGroups())
	{
		appModeConfig.beginGroup(group);
		const bool matches = appModeConfig.value("AppMode", -1).toInt() == appmode &&
			appModeConfig.value("ExpMode", -1).toInt() == Enm_ExpMode_Null;
		if (matches)
			correctionSubset = appModeConfig.value("Subset").toString().trimmed();
		appModeConfig.endGroup();
		if (!correctionSubset.isEmpty())
			break;
	}
	const QString requiredSubsetPath = QDir(workdir.absoluteFilePath("Correct")).filePath(correctionSubset);
	if (requiredSubset.isEmpty() || currentSubset != requiredSubset || correctionSubset.isEmpty() ||
		!QFileInfo(requiredSubsetPath).isDir())
	{
		qWarning("Manual acquisition profile mismatch: AppMode=%d ExpMode=%d active subset='%s' required subset='%s' correction subset='%s' required directory='%s'",
			appmode, expmode, qPrintable(currentSubset), qPrintable(requiredSubset),
			qPrintable(correctionSubset), qPrintable(requiredSubsetPath));
		errorMessage = QString("The active detector subset does not match the configured Manual profile, or its matching Normal-profile Correct directory is missing. Active='%1'; required Manual subset='%2'; correction subset='%3'; path='%4'. No detector acquisition or X-ray pulse was started.")
			.arg(currentSubset, requiredSubset, correctionSubset.isEmpty() ? QString("(no matching Normal profile)") : correctionSubset,
				requiredSubsetPath);
		return false;
	}
	qInfo("Manual profile '%s' uses correction directory '%s'", qPrintable(requiredSubset), qPrintable(correctionSubset));

	return true;
}


void DeleteEvents();

bool CreateEvents()
{
	if (!s_hNextStep)
		s_hNextStep = CreateEvent(NULL, false, false, NULL);
	if (!s_hErrorEvent)
		s_hErrorEvent = CreateEvent(NULL, false, false, NULL);
	if (!s_hExposureWindowEvent)
		s_hExposureWindowEvent = CreateEvent(NULL, false, false, NULL);
	if (!s_hAppModeInfoEvent)
		s_hAppModeInfoEvent = CreateEvent(NULL, false, false, NULL);

	if (!s_hNextStep || !s_hErrorEvent || !s_hExposureWindowEvent || !s_hAppModeInfoEvent)
	{
		qWarning("Failed to create one or more detector synchronization events");
		DeleteEvents();
		return false;
	}
	return true;
}

void DeleteEvents()
{
	if (s_hNextStep)
	{
		CloseHandle(s_hNextStep);
		s_hNextStep = NULL;
	}
	if (s_hErrorEvent)
	{
		CloseHandle(s_hErrorEvent);
		s_hErrorEvent = NULL;
	}
	if (s_hExposureWindowEvent)
	{
		CloseHandle(s_hExposureWindowEvent);
		s_hExposureWindowEvent = NULL;
	}
	if (s_hAppModeInfoEvent)
	{
		CloseHandle(s_hAppModeInfoEvent);
		s_hAppModeInfoEvent = NULL;
	}
}

int WaitForMultObjects(HEVENT* hEvents, DWORD timeout = WAIT_FOREVER)
{
	return WaitForMultipleObjects(2, hEvents, false, timeout);
}

quint64 Detector::RequestExposure(int voltage, int current, int exposureMs)
{
	quint64 requestId;
	{
		QMutexLocker lock(&exposureFailureMutex);
		requestId = ++exposureRequestId;
		exposureFailure.clear();
	}
	emit XRayOnSignal(voltage, current, exposureMs, requestId);
	return requestId;
}

void Detector::OnXRayPulseFailed(quint64 requestId, const QString& reason)
{
	QMutexLocker lock(&exposureFailureMutex);
	if (requestId != 0 && requestId == exposureRequestId)
		exposureFailure = reason;
}

int Detector::WaitForExposureImage(HEVENT* hEvents, int timeoutMs, quint64 requestId, QString& sourceFailure)
{
	sourceFailure.clear();
	const auto sourceFailed = [&] {
		QMutexLocker lock(&exposureFailureMutex);
		if (requestId == exposureRequestId)
			sourceFailure = exposureFailure;
		return !sourceFailure.isEmpty();
	};
	QElapsedTimer timer;
	timer.start();
	for (;;)
	{
		if (IsScramRequested())
			return Err_StateErr;
		if (sourceFailed())
			return Err_Unknown;
		const int remainingMs = timeoutMs - static_cast<int>(timer.elapsed());
		if (remainingMs <= 0)
			return Err_TaskTimeOut;
		const DWORD waitSlice = static_cast<DWORD>(std::min(remainingMs, 100));
		const DWORD waitResult = WaitForMultObjects(hEvents, waitSlice);
		if (sourceFailed())
			return Err_Unknown;
		if (waitResult == WAIT_OBJECT_0)
			return Err_OK;
		if (waitResult == WAIT_OBJECT_0 + 1)
			return Err_Unknown;
		if (waitResult != WAIT_TIMEOUT)
			return Err_Unknown;
	}
}

int WaitForAcquisitionSignal(HEVENT signalEvent, int timeoutMs)
{
	QElapsedTimer timer;
	timer.start();
	HEVENT hEvents[2]{ signalEvent, s_hErrorEvent };
	while (timer.elapsed() < timeoutMs)
	{
		if (IsScramRequested())
			return Err_StateErr;

		const int remainingMs = timeoutMs - static_cast<int>(timer.elapsed());
		const DWORD waitSlice = static_cast<DWORD>(std::min(remainingMs, 100));
		const DWORD waitResult = WaitForMultipleObjects(2, hEvents, false, waitSlice);
		if (waitResult == WAIT_OBJECT_0)
			return Err_OK;
		if (waitResult == WAIT_OBJECT_0 + 1)
			return Err_Unknown;
		if (waitResult != WAIT_TIMEOUT)
			return Err_Unknown;
	}
	return Err_TaskTimeOut;
}

int WaitForDetectorReady(CDetector* detector, int timeoutMs)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < timeoutMs)
	{
		AttrResult attr;
		detector->GetAttr(Attr_State, attr);
		if (attr.nVal == Enm_State_Ready)
			return Err_OK;
		if (attr.nVal != Enm_State_Busy)
			return Err_StateErr;
		QThread::msleep(50);
	}
	return Err_TaskTimeOut;
}

int WaitForRotationEvent(HEVENT event, int timeoutMs)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < timeoutMs)
	{
		if (IsScramRequested())
			return Err_StateErr;

		const int remainingMs = timeoutMs - static_cast<int>(timer.elapsed());
		const DWORD waitSlice = static_cast<DWORD>(std::min(remainingMs, 100));
		const DWORD waitResult = WaitForSingleObject(event, waitSlice);
		if (waitResult == WAIT_OBJECT_0)
			return Err_OK;
		if (waitResult != WAIT_TIMEOUT)
			return Err_Unknown;
	}
	return Err_TaskTimeOut;
}

int StopAcquisitionIfBusy(CDetector* detector, int timeoutMs)
{
	AttrResult attr;
	detector->GetAttr(Attr_State, attr);
	int ret = Err_OK;

	if (attr.nVal == Enm_State_Busy)
	{
		ret = detector->SyncInvoke(Cmd_StopAcq, timeoutMs);
		if (ret != Err_OK)
		{
			// The acquisition can finish between GetAttr and Cmd_StopAcq.
			detector->GetAttr(Attr_State, attr);
			if (attr.nVal != Enm_State_Ready)
				return ret;
		}
	}
	else if (attr.nVal != Enm_State_Ready)
	{
		return Err_StateErr;
	}

	return WaitForDetectorReady(detector, timeoutMs);
}

void ResetAcquisitionEvents()
{
	if (s_hNextStep)
		ResetEvent(s_hNextStep);
	if (s_hErrorEvent)
		ResetEvent(s_hErrorEvent);
	if (s_hExposureWindowEvent)
		ResetEvent(s_hExposureWindowEvent);
	if (s_hAppModeInfoEvent)
		ResetEvent(s_hAppModeInfoEvent);
}

QString GetCurrentTimeAsStr()
{
	return QDateTime::currentDateTime().toString("yyyy-MM-dd_hh-mm-ss-zzz");
}

QString GetFormatImgName(int evt_image_stage, int single_image_index = -1) // use for single(0)/continous(1) acquire
{
	if (evt_image_stage == 0)
	{
		const int image_index = single_image_index >= 0 ? single_image_index : s_index.count_index;
		return QString("%1").arg(image_index, 4, 10, QChar('0')).append(".mhd");
	}
	else if (evt_image_stage == 1)
	{
		return QString("%1-%2")
			.arg(s_index.proj_index, 4, 10, QChar('0'))
			.arg(s_index.step_frame_index + s_index.frame_index * s_frame.step_total_frames, 
				2, 10, QChar('0'))
			.append(".mhd");
	}
	return QString();
}



Detector::Detector(QObject *parent)
	: QObject(parent)
	, SubThread()
{}


Detector::~Detector()
{
	if (instance)
	{
		Destroy();
		qInfo() << "\nDelete Detector Instance\t\t\t[Yes]";
	}
}


void Detector::SDKCallbackHandler(int nDetectorID, int nEventID, int nEventLevel,
	const char* pszMsg, int nParam1, int nParam2, int nPtrParamLen, void* pParam)
{
	instance->SDKCallback(nDetectorID, nEventID, nEventLevel, pszMsg, nParam1, nParam2, nPtrParamLen, pParam);
	if (s_livePreviewActive.load(std::memory_order_acquire) || nEventID == Evt_Prev_Image)
	{
		const unsigned int eventCount = s_previewSdkEventCount.fetch_add(1, std::memory_order_relaxed) + 1;
		if (eventCount <= 12 || eventCount % 100 == 0)
		{
			qInfo("[DETECTOR][PREVIEW][SDK_EVENT] count=%u id=%d level=%d param1=%d param2=%d msg='%s'",
				eventCount, nEventID, nEventLevel, nParam1, nParam2, pszMsg ? pszMsg : "");
		}
	}
	switch (nEventID)
	{
	case Evt_Exp_Window_Info:
		if (s_hExposureWindowEvent)
			SetEvent(s_hExposureWindowEvent);
		break;
	case Evt_App_Mode_Info:
		if (s_acquisitionStage.load(std::memory_order_acquire) >= 0 && s_hAppModeInfoEvent)
			SetEvent(s_hAppModeInfoEvent);
		break;
	case Evt_App_Mode_Info_Cmd:
		if (s_acquisitionStage.load(std::memory_order_acquire) >= 0 && s_hAppModeInfoEvent)
			SetEvent(s_hAppModeInfoEvent);
		break;
	case Evt_Prev_Image:
	{
		if (!s_livePreviewActive.load(std::memory_order_acquire))
		{
			qWarning("[DETECTOR][PREVIEW] Evt_Prev_Image arrived while preview mode is not confirmed; frame was not displayed");
			break;
		}
		ForwardLivePreviewImage(pthis, static_cast<const IRayImage*>(pParam), "Evt_Prev_Image");
		break;
	}
	case Evt_Image:
	{
		if (s_livePreviewActive.load(std::memory_order_acquire))
		{
			ForwardLivePreviewImage(pthis, static_cast<const IRayImage*>(pParam), "Evt_Image");
			break;
		}
		std::lock_guard<std::mutex> callbackLock(s_singleExposureMutex);
		const int imageStage = s_acquisitionStage.load(std::memory_order_acquire);
		if (imageStage == 0 || imageStage == 1)
		{
			//must make deep copies of pParam
			IRayImage* pImg = (IRayImage*)pParam;
			if (pImg && pImg->pData)
			{
				int w = pImg->nWidth, h = pImg->nHeight, bytes = pImg->nBytesPerPixel;
				const bool validDimensions = w > 0 && h > 0 && bytes == static_cast<int>(sizeof(ushort));
				const qint64 pixelCount = validDimensions ? static_cast<qint64>(w) * h : 0;
				const qint64 byteCount = pixelCount * static_cast<qint64>(sizeof(ushort));
				const bool validBuffer = validDimensions &&
					pixelCount > 0 && pixelCount <= std::numeric_limits<int>::max() &&
					byteCount > 0 && byteCount <= std::numeric_limits<int>::max();
				if (validBuffer)
				{
					if (s_activeImageWidth == 0 && s_activeImageHeight == 0)
					{
						s_activeImageWidth = w;
						s_activeImageHeight = h;
						if (imageStage == 0)
						{
							s_singleExpectedWidth = w;
							s_singleExpectedHeight = h;
						}
					}
					else if (w != s_activeImageWidth || h != s_activeImageHeight)
					{
						s_invalidImageGeometry.store(true, std::memory_order_release);
						qWarning("Detector image geometry changed during acquisition: first=%dx%d current=%dx%d",
							s_activeImageWidth, s_activeImageHeight, w, h);
						if (imageStage == 0)
						{
							s_invalidSingleImage.store(true, std::memory_order_release);
							s_singleExposureState.store(SingleExposureError, std::memory_order_release);
						}
						if (s_hErrorEvent)
							SetEvent(s_hErrorEvent);
						break;
					}

					int singleImageIndex = -1;
					std::shared_ptr<std::atomic<int>> saveStatus;
					if (imageStage == 0)
					{
						singleImageIndex = s_singleCallbackSequence.load(std::memory_order_relaxed);
						if (singleImageIndex >= s_singleExpectedImageCount.load(std::memory_order_acquire) ||
							singleImageIndex >= static_cast<int>(s_singleSaveResults.size()))
						{
							s_invalidSingleImage.store(true, std::memory_order_release);
							s_singleExposureState.store(SingleExposureError, std::memory_order_release);
							qWarning("Detector returned more single-acquisition images than requested or save tracking is unavailable");
							if (s_hErrorEvent)
								SetEvent(s_hErrorEvent);
							break;
						}

						if (s_darkFieldAcquisition.load(std::memory_order_acquire))
						{
							s_singleCallbackSequence.store(singleImageIndex + 1, std::memory_order_release);
							saveStatus = s_singleSaveResults[singleImageIndex];
							qInfo("Dark-field image callback accepted: index=%d source=%dx%d", singleImageIndex, w, h);
						}
						else
						{
							int expectedState = SingleExposureTriggerPending;
							if (!s_singleExposureState.compare_exchange_strong(expectedState, SingleExposureImageAccepted,
								std::memory_order_acq_rel, std::memory_order_acquire))
							{
								if (expectedState == SingleExposureIdle || expectedState == SingleExposureReadyForTrigger ||
									expectedState == SingleExposureImageAccepted || expectedState == SingleExposureStopping)
									s_unexpectedSingleImage.store(true, std::memory_order_release);
								else
									s_invalidSingleImage.store(true, std::memory_order_release);
								s_singleExposureState.store(SingleExposureError, std::memory_order_release);
								qWarning("Detector returned an image outside the active single-acquisition exposure step");
								if (s_hErrorEvent)
									SetEvent(s_hErrorEvent);
								break;
							}

							s_singleCallbackSequence.store(singleImageIndex + 1, std::memory_order_release);
							saveStatus = s_singleSaveResults[singleImageIndex];
							qInfo("Single image callback accepted: index=%d source=%dx%d", singleImageIndex, w, h);
						}
					}
					else
					{
						saveStatus = std::make_shared<std::atomic<int>>(0);
						s_continuousSaveResults.push_back(saveStatus);
					}

					const int imageBytes = static_cast<int>(byteCount);
					const size_t imagePixels = static_cast<size_t>(pixelCount);
					// Keep single-acquisition feedback immediate. During continuous
					// acquisition, limit preview work to 2 Hz to reduce GUI pressure;
					// every callback still follows the save path.
					bool updatePreview = imageStage == 0;
					if (imageStage == 1)
					{
						const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
							std::chrono::steady_clock::now().time_since_epoch()).count();
						auto lastPreviewMs = s_lastContinuousPreviewMs.load(std::memory_order_relaxed);
						while (nowMs - lastPreviewMs >= s_continuousPreviewIntervalMs)
						{
							if (s_lastContinuousPreviewMs.compare_exchange_weak(
								lastPreviewMs, nowMs, std::memory_order_relaxed, std::memory_order_relaxed))
							{
								updatePreview = true;
								break;
							}
						}
					}

					auto gainModel = std::atomic_load_explicit(&s_activeLocalGainModel, std::memory_order_acquire);
					if (updatePreview)
					{
						// The SDK may recycle pData when this callback returns. The
						// queued GUI signal therefore needs its own owned buffer. Local
						// Gain frames are fully rendered here so UI state cannot change
						// which model is used for an already captured frame.
						if (gainModel)
						{
							std::vector<ushort> displayPixels;
						QString previewError;
						if (BuildLocalGainPreviewPixels(pImg->pData, w, h, gainModel, displayPixels, previewError))
							{
								auto* previewData = new ushort[imagePixels];
								memcpy(previewData, displayPixels.data(), imagePixels * sizeof(ushort));
								emit pthis->SetImageOnMainwindowSignal(previewData, h, w, 0);
							}
							else
							{
								qWarning("Could not render local Gain preview: %s", qPrintable(previewError));
								auto* previewData = new ushort[imagePixels];
								memcpy(previewData, pImg->pData, imageBytes);
								emit pthis->SetImageOnMainwindowSignal(previewData, w, h, bytes);
							}
						}
						else
						{
							auto* previewData = new ushort[imagePixels];
							memcpy(previewData, pImg->pData, imageBytes);
							emit pthis->SetImageOnMainwindowSignal(previewData, w, h, bytes);
						}
					}

					auto* img_data = new ushort[imagePixels];
					memcpy(img_data, pImg->pData, imageBytes);
					QString save_path = savedir.absoluteFilePath(pthis->img_save_dir) + "/" + GetFormatImgName(imageStage, singleImageIndex);
					itk::MetaDataDictionary frameMetadata = pthis->image_metadata;
					cv::SetMetaData<std::vector<int>>(frameMetadata, "image_size", std::vector<int>{w, h});
					QThreadPool::globalInstance()->start(new SaveRawImageTask(
						img_data, w, h, frameMetadata, save_path, saveStatus, std::move(gainModel),
						s_activeLocalGainCalibration.load(std::memory_order_acquire)));
					if (s_darkFieldAcquisition.load(std::memory_order_acquire) &&
						singleImageIndex + 1 >= s_singleExpectedImageCount.load(std::memory_order_acquire))
						s_acquisitionStage.store(s_acquisitionStageStopping, std::memory_order_release);
					if (s_hNextStep)
						SetEvent(s_hNextStep);
				}
				else if (imageStage == 0)
				{
					s_invalidSingleImage.store(true, std::memory_order_release);
					s_singleExposureState.store(SingleExposureError, std::memory_order_release);
					qWarning("Detector returned an invalid single-acquisition image buffer");
					if (s_hErrorEvent)
						SetEvent(s_hErrorEvent);
				}
				else if (s_hNextStep)
					SetEvent(s_hNextStep);
			}
			else if (imageStage == 0)
			{
				s_invalidSingleImage.store(true, std::memory_order_release);
				s_singleExposureState.store(SingleExposureError, std::memory_order_release);
				qWarning("Detector returned an empty single-acquisition image buffer");
				if (s_hErrorEvent)
					SetEvent(s_hErrorEvent);
			}
			else if (s_hNextStep)
				SetEvent(s_hNextStep);
		}
		else if (imageStage == -1 && s_templateGenerationActive.load(std::memory_order_acquire) && s_hNextStep)
		{
			// Template-generation flows wait for Evt_Image even when normal saving is disabled.
			// Mammo1012P's SDK sample uses CenterValue to assess each multi-Gain point.
			IRayImage* image = static_cast<IRayImage*>(pParam);
			int centerValue = -1;
			if (TryGetImageIntTag(image, Enm_ImageTag_CenterValue, centerValue))
			{
				s_templateCenterValue.store(centerValue, std::memory_order_release);
				s_templateCenterValueAvailable.store(true, std::memory_order_release);
			}
			int imageQualityNg = 0;
			if (TryGetImageIntTag(image, Enm_ImageTag_ImageQualityNG, imageQualityNg))
				s_templateImageQualityNg.store(imageQualityNg != 0, std::memory_order_release);
			SetEvent(s_hNextStep);
		}
		break;
	}
	case Evt_WaitImage_Timeout:
		if (s_hErrorEvent)
			SetEvent(s_hErrorEvent);
		break;
	case Evt_TaskResult_Failed:
	case Evt_TaskResult_Canceled:
		if (nParam1 == Cmd_ForceDarkContinuousAcq && s_hErrorEvent)
		{
			qWarning("Dark-field acquisition command failed or was canceled: event=%d", nEventID);
			SetEvent(s_hErrorEvent);
		}
		break;
	case Evt_AutoTask_Started:
		if (Cmd_StartAcq == nParam1)
		{
			qInfo("Acquiring image...\n");
		}
		break;
	default:
		break;
	}
}

void Detector::Initialize(QString dir)
{
	if (instance)
	{
		qWarning("[DETECTOR][CONNECT] Initialization rejected: an SDK instance is already active");
		emit DetInitializedSignal(Err_StateErr);
		return;
	}
	pthis = this;
	s_darkFieldAcquisition.store(false, std::memory_order_release);
	s_livePreviewActive.store(false, std::memory_order_release);
	s_previewCallbackEnabled = false;
	s_previewModeNeedsReset = false;
	s_livePreviewStreamStarted = false;
	s_livePreviewProfile = LivePreviewProfileSnapshot{};
	qInfo("[DETECTOR][CONNECT] Initialization requested; workdir='%s'", qPrintable(dir));

	workdir.setPath(dir);
	if (!workdir.exists("save"))
		workdir.mkdir("save");
	savedir.setPath(workdir.absoluteFilePath("save"));
	//savedir.setPath("D:/save");
	
	instance = new CDetector;
	auto releaseFailedInstance = [this]()
	{
		CDetector* failedInstance = instance;
		instance = nullptr;
		s_livePreviewActive.store(false, std::memory_order_release);
		s_previewModeNeedsReset = false;
		s_previewCallbackEnabled = false;
		s_livePreviewStreamStarted = false;
		s_livePreviewProfile = LivePreviewProfileSnapshot{};
		if (pthis == this)
			pthis = nullptr;
		delete failedInstance;
	};
	int ret = instance->LoadIRayLibrary();
	if (Err_OK != ret)
	{
		qCritical("[DETECTOR][CONNECT] Load SDK library failed: code=%d", ret);
		releaseFailedInstance();
		emit DetInitializedSignal(ret);
		return;
	}
	qInfo("[DETECTOR][CONNECT] SDK library loaded");

	ret = instance->Create(workdir.path().toStdString().c_str(), SDKCallbackHandler);
	if (Err_OK != ret)
	{
		qCritical("[DETECTOR][CONNECT] Create SDK instance failed: code=%d info='%s'",
			ret, instance->GetErrorInfo(ret).c_str());
		releaseFailedInstance();
		emit DetInitializedSignal(ret);
		return;
	}
	qInfo("[DETECTOR][CONNECT] SDK instance created");
	// The SDK guide marks Cfg_PreviewImage_Enable as write-only. Do not call
	// GetAttr for it or reject preview because a readback is unavailable.
	ret = instance->SetAttr(Cfg_PreviewImage_Enable, Enm_On);
	s_previewCallbackEnabled = ret == Err_OK;
	if (!s_previewCallbackEnabled)
		qWarning("[DETECTOR][PREVIEW] Could not enable preview image callbacks: code=%d info='%s'",
			ret, instance->GetErrorInfo(ret).c_str());
	else
		qInfo("[DETECTOR][PREVIEW] Preview image callback enabled through the SDK write-only configuration attribute");

	qInfo("[DETECTOR][CONNECT] Connecting to detector (timeout=30000 ms)");
	ret = instance->SyncInvoke(Cmd_Connect, 30000);
	if (Err_OK != ret)
	{
		qCritical("[DETECTOR][CONNECT] Device connection failed: code=%d info='%s'",
			ret, instance->GetErrorInfo(ret).c_str());
		releaseFailedInstance();
		emit DetInitializedSignal(ret);
		return;
	}
	qInfo("[DETECTOR][CONNECT] Cmd_Connect completed successfully");
	AttrResult previewModeAttr{};
	const int previewModeGetRet = ReadPreviewSdkAttribute(
		instance, Attr_UROM_PreviewImgMode, previewModeAttr);
	if (previewModeGetRet == Err_OK)
	{
		s_previewModeNeedsReset = previewModeAttr.nVal != Enm_Off;
		if (previewModeAttr.nVal != Enm_Off)
		{
			QString diagnostic;
			AttrResult offModeAttr{};
			int offModeGetRet = Err_NotInitialized;
			if (WritePreviewModeToUserRam(
				instance, Enm_Off, diagnostic, offModeAttr, offModeGetRet))
			{
				s_previewModeNeedsReset = false;
				qInfo("[DETECTOR][PREVIEW] Cleared an active preview mode in User RAM on connect: %s",
					qPrintable(diagnostic));
			}
			else
				qWarning("[DETECTOR][PREVIEW] Could not clear the initial preview mode on connect: %s",
					qPrintable(diagnostic));
		}
		qInfo("[DETECTOR][PREVIEW] Initial device preview mode=%d",
			previewModeAttr.nVal);
	}
	else
		qWarning("[DETECTOR][PREVIEW] Could not read the initial device preview mode: code=%d info='%s'",
			previewModeGetRet, instance->GetErrorInfo(previewModeGetRet).c_str());

	AttrResult connectionState{};
	AttrResult commandChannelState{};
	AttrResult imageChannelState{};
	AttrResult detectorState{};
	AttrResult imageWidth{};
	AttrResult imageHeight{};
	AttrResult currentSubset{};
	instance->GetAttr(Attr_ConnState, connectionState);
	instance->GetAttr(Attr_ConnState_CmdCh, commandChannelState);
	instance->GetAttr(Attr_ConnState_ImgCh, imageChannelState);
	instance->GetAttr(Attr_State, detectorState);
	instance->GetAttr(Attr_Width, imageWidth);
	instance->GetAttr(Attr_Height, imageHeight);
	instance->GetAttr(Attr_CurrentSubset, currentSubset);
	qInfo("[DETECTOR][STATUS] connection=%d command-channel=%d image-channel=%d detector-state=%d dimensions=%dx%d subset='%s'",
		connectionState.nVal, commandChannelState.nVal, imageChannelState.nVal, detectorState.nVal,
		imageWidth.nVal, imageHeight.nVal, currentSubset.strVal);
	if (imageChannelState.nVal != Enm_ConnState_OK)
		qWarning("[DETECTOR][STATUS] Image channel is not confirmed connected after Cmd_Connect (state=%d); this is a read-only status snapshot, not yet proof of the acquisition failure",
			imageChannelState.nVal);

	AttrResult attr;
	QSettings sdkConfig(workdir.absoluteFilePath("config.ini"), QSettings::IniFormat);
	sdkConfig.beginGroup("System");
	int sdkLogLevel = sdkConfig.value("Cfg_LogLevel", Enm_LogLevel_Info).toInt();
	if (sdkLogLevel < Enm_LogLevel_Debug || sdkLogLevel > Enm_LogLevel_Always)
	{
		sdkLogLevel = Enm_LogLevel_Info;
		qWarning("Invalid SDK Cfg_LogLevel; using Info logging");
	}
	ret = instance->SyncInvoke(Cmd_SetLogLevel, sdkLogLevel, 3000);
	if (Err_OK != ret)
		qWarning("[DETECTOR][LOG] Set SDK log level=%d failed: code=%d info='%s'",
			sdkLogLevel, ret, instance->GetErrorInfo(ret).c_str());
	else
		qInfo("[DETECTOR][LOG] SDK log level set to %d", sdkLogLevel);

	instance->GetAttr(Cfg_TomoFrames, attr);
	qInfo("[DETECTOR][STATUS] Tomo frame count=%d", attr.nVal);

	emit DetInitializedSignal(Err_OK);
}


void Detector::SetLivePreviewEnabled(bool enabled)
{
	if (!instance)
	{
		s_livePreviewActive.store(false, std::memory_order_release);
		emit LivePreviewStateSignal(false, "The detector is not initialized.");
		return;
	}

	const bool currentlyEnabled = s_livePreviewActive.load(std::memory_order_acquire);
	if (enabled == currentlyEnabled)
	{
		emit LivePreviewStateSignal(currentlyEnabled, QString());
		return;
	}

	if (enabled)
	{
		if (s_livePreviewProfile.valid)
		{
			QString restoreDiagnostic;
			if (!RestoreLivePreviewProfile(instance, restoreDiagnostic))
			{
				const QString message = QString("Could not restore the previous detector profile before preview: %1")
					.arg(restoreDiagnostic);
				qWarning("[DETECTOR][PREVIEW] %s", qPrintable(message));
				emit LivePreviewStateSignal(false, message);
				return;
			}
		}

		if (s_acquisitionStage.load(std::memory_order_acquire) >= 0 ||
			s_templateGenerationActive.load(std::memory_order_acquire))
		{
			emit LivePreviewStateSignal(false,
				"Stop acquisition or template generation before enabling real-time preview.");
			return;
		}

		AttrResult stateAttr{};
		const int stateGetRet = ReadPreviewSdkAttribute(instance, Attr_State, stateAttr);
		if (stateGetRet != Err_OK)
		{
			const QString message = QString("Could not read detector state before preview: code=%1, %2")
				.arg(stateGetRet)
				.arg(QString::fromStdString(instance->GetErrorInfo(stateGetRet)));
			emit LivePreviewStateSignal(false, message);
			return;
		}
		if (stateAttr.nVal != Enm_State_Ready)
		{
			emit LivePreviewStateSignal(false,
				QString("The detector is not Ready (state=%1); real-time preview was not enabled.")
					.arg(stateAttr.nVal));
			return;
		}

		AttrResult subsetAttr{};
		AttrResult appModeAttr{};
		AttrResult expModeAttr{};
		AttrResult binningAttr{};
		const int subsetRet = ReadPreviewSdkAttribute(instance, Attr_CurrentSubset, subsetAttr);
		const int appModeRet = ReadPreviewSdkAttribute(instance, Attr_UROM_AppMode, appModeAttr);
		const int expModeRet = ReadPreviewSdkAttribute(instance, Attr_UROM_ExpMode, expModeAttr);
		const int binningRet = ReadPreviewSdkAttribute(instance, Attr_UROM_BinningMode, binningAttr);
		if (subsetRet != Err_OK || appModeRet != Err_OK || expModeRet != Err_OK || binningRet != Err_OK)
		{
			const int errorCode = subsetRet != Err_OK ? subsetRet :
				(appModeRet != Err_OK ? appModeRet : (expModeRet != Err_OK ? expModeRet : binningRet));
			const QString message = QString("Could not read the current detector profile before preview: code=%1, %2")
				.arg(errorCode).arg(QString::fromStdString(instance->GetErrorInfo(errorCode)));
			qWarning("[DETECTOR][PREVIEW] %s", qPrintable(message));
			emit LivePreviewStateSignal(false, message);
			return;
		}

		const QString currentSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
		const int currentAppMode = appModeAttr.nVal;
		const int currentExpMode = expModeAttr.nVal;
		const int currentBinning = binningAttr.nVal;
		if (currentSubset.isEmpty())
		{
			emit LivePreviewStateSignal(false, "The SDK returned an empty active subset; preview did not change detector mode.");
			return;
		}

		s_livePreviewProfile.subset = currentSubset;
		s_livePreviewProfile.appMode = currentAppMode;
		s_livePreviewProfile.expMode = currentExpMode;
		s_livePreviewProfile.valid = true;
		s_livePreviewProfile.changed = currentExpMode != Enm_ExpMode_Null;

		QString previewSubset = currentSubset;
		if (currentExpMode != Enm_ExpMode_Null)
		{
			QSettings modeSettings(workdir.absoluteFilePath("MammoApplicationMode.ini"), QSettings::IniFormat);
			int bestScore = -1;
			int previewAppMode = -1;
			int previewExpMode = -1;
			const QString currentFilter = currentSubset.section("Mode", 0, 0);
			for (int row = 1; row <= 128; ++row)
			{
				const QString group = QString("ApplicationMode%1").arg(row);
				modeSettings.beginGroup(group);
				const int candidateAppMode = modeSettings.value("AppMode", -1).toInt();
				const int candidateExpMode = modeSettings.value("ExpMode", -1).toInt();
				const int candidateBinning = modeSettings.value("Binning", -1).toInt();
				const QString candidateSubset = modeSettings.value("Subset").toString().trimmed();
				modeSettings.endGroup();
				if (candidateAppMode != currentAppMode || candidateExpMode != Enm_ExpMode_Null || candidateSubset.isEmpty())
					continue;

				int score = candidateBinning == currentBinning ? 2 : 0;
				if (!currentFilter.isEmpty() && candidateSubset.startsWith(currentFilter, Qt::CaseInsensitive))
					++score;
				if (score > bestScore)
				{
					bestScore = score;
					previewSubset = candidateSubset;
					previewAppMode = candidateAppMode;
					previewExpMode = candidateExpMode;
				}
			}

			if (bestScore < 0)
			{
				s_livePreviewProfile = LivePreviewProfileSnapshot{};
				const QString message = QString("No Normal detector profile for AppMode=%1 was found in MammoApplicationMode.ini; preview did not start.")
					.arg(currentAppMode);
				qWarning("[DETECTOR][PREVIEW] %s", qPrintable(message));
				emit LivePreviewStateSignal(false, message);
				return;
			}

			QString switchDiagnostic;
			if (!SetPreviewApplicationSubset(instance, previewSubset, previewAppMode, previewExpMode, switchDiagnostic))
			{
				QString restoreDiagnostic;
				const bool restored = RestoreLivePreviewProfile(instance, restoreDiagnostic);
				const QString message = QString("Could not activate a Normal detector profile for preview. %1 %2")
					.arg(switchDiagnostic)
					.arg(restored ? restoreDiagnostic : QString("Original-profile restoration also failed: %1").arg(restoreDiagnostic));
				qWarning("[DETECTOR][PREVIEW] %s", qPrintable(message));
				emit LivePreviewStateSignal(false, message);
				return;
			}
			qInfo("[DETECTOR][PREVIEW] Temporarily selected Normal profile '%s' for image streaming; previous subset='%s' AppMode=%d ExpMode=%d",
				qPrintable(previewSubset), qPrintable(currentSubset), currentAppMode, currentExpMode);
		}

		s_previewSdkEventCount.store(0, std::memory_order_relaxed);
		s_previewModeNeedsReset = false;
		s_livePreviewActive.store(true, std::memory_order_release);
		const int startRet = instance->SyncInvoke(Cmd_StartAcq, 10000);
		if (startRet != Err_OK)
		{
			const QString startError = QString("Cmd_StartAcq failed: code=%1, %2")
				.arg(startRet).arg(QString::fromStdString(instance->GetErrorInfo(startRet)));
			const int stopRet = StopAcquisitionIfBusy(instance, 8000);
			if (stopRet != Err_OK)
			{
				s_livePreviewStreamStarted = true;
				const QString message = QString("Preview start failed and the detector did not confirm a stopped/Ready state. %1 Stop result=%2, %3")
					.arg(startError).arg(stopRet).arg(QString::fromStdString(instance->GetErrorInfo(stopRet)));
				qCritical("[DETECTOR][PREVIEW] %s", qPrintable(message));
				emit LivePreviewStateSignal(true, message);
				return;
			}

			s_livePreviewStreamStarted = false;
			s_livePreviewActive.store(false, std::memory_order_release);
			QString restoreDiagnostic;
			const bool restored = RestoreLivePreviewProfile(instance, restoreDiagnostic);
			const QString message = QString("Could not start the detector image stream. %1 %2")
				.arg(startError).arg(restored ? restoreDiagnostic : QString("Original-profile restoration failed: %1").arg(restoreDiagnostic));
			qWarning("[DETECTOR][PREVIEW] %s", qPrintable(message));
			emit LivePreviewStateSignal(false, message);
			return;
		}

		s_livePreviewStreamStarted = true;
		s_lastLivePreviewMs.store(0, std::memory_order_relaxed);
		qInfo("[DETECTOR][PREVIEW] Cmd_StartAcq completed in Normal profile '%s'; waiting for Evt_Image/Evt_Prev_Image",
			qPrintable(previewSubset));
		emit LivePreviewStateSignal(true, QString());
		return;
	}

	const int stopRet = s_livePreviewStreamStarted
		? StopAcquisitionIfBusy(instance, 8000)
		: Err_OK;
	if (stopRet != Err_OK)
	{
		const QString message = QString("Could not stop the detector image stream; it remains active. code=%1, %2")
			.arg(stopRet).arg(QString::fromStdString(instance->GetErrorInfo(stopRet)));
		qCritical("[DETECTOR][PREVIEW] %s", qPrintable(message));
		emit LivePreviewStateSignal(true, message);
		return;
	}

	s_livePreviewStreamStarted = false;
	s_livePreviewActive.store(false, std::memory_order_release);
	QString restoreDiagnostic;
	const bool restored = RestoreLivePreviewProfile(instance, restoreDiagnostic);
	qInfo("[DETECTOR][PREVIEW] Detector image stream stopped; callbacks observed=%u; %s",
		s_previewSdkEventCount.load(std::memory_order_relaxed), qPrintable(restoreDiagnostic));
	if (!restored)
	{
		const QString message = QString("Preview stream stopped, but the previous detector profile could not be restored. %1")
			.arg(restoreDiagnostic);
		qCritical("[DETECTOR][PREVIEW] %s", qPrintable(message));
		emit LivePreviewStateSignal(false, message);
		return;
	}
	emit LivePreviewStateSignal(false, QString());
}

void Detector::Destroy()
{
	if (instance)
	{
		const bool previewWasActive = s_livePreviewActive.load(std::memory_order_acquire);
		if (previewWasActive)
			qInfo("[DETECTOR][PREVIEW] SDK callbacks observed before detector shutdown: %u",
				s_previewSdkEventCount.load(std::memory_order_relaxed));
		if (s_livePreviewStreamStarted)
		{
			const int stopRet = StopAcquisitionIfBusy(instance, 8000);
			if (stopRet == Err_OK)
			{
				s_livePreviewStreamStarted = false;
				qInfo("[DETECTOR][PREVIEW] Detector image stream stopped before SDK teardown");
			}
			else
				qWarning("[DETECTOR][PREVIEW] Could not confirm stream stop before SDK teardown: code=%d info='%s'",
					stopRet, instance->GetErrorInfo(stopRet).c_str());
		}
		s_livePreviewActive.store(false, std::memory_order_release);
		if (!s_livePreviewStreamStarted && s_livePreviewProfile.valid)
		{
			QString restoreDiagnostic;
			if (RestoreLivePreviewProfile(instance, restoreDiagnostic))
				qInfo("[DETECTOR][PREVIEW] %s", qPrintable(restoreDiagnostic));
			else
				qWarning("[DETECTOR][PREVIEW] Could not restore the original detector profile before SDK teardown: %s",
					qPrintable(restoreDiagnostic));
		}
		if (s_previewModeNeedsReset)
		{
			QString diagnostic;
			if (RequestPreviewModeOff(instance, diagnostic))
				qInfo("[DETECTOR][PREVIEW] Preview mode set to Off in User RAM before SDK teardown: %s",
					qPrintable(diagnostic));
			else
				qWarning("[DETECTOR][PREVIEW] Could not set preview mode to Off before SDK teardown: %s",
					qPrintable(diagnostic));
			s_previewModeNeedsReset = false;
		}
		s_previewCallbackEnabled = false;
		{
			std::lock_guard<std::mutex> lock(s_singleExposureMutex);
			s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
			s_acquisitionStage.store(-1, std::memory_order_release);
			s_darkFieldAcquisition.store(false, std::memory_order_release);
		}
		if (QThreadPool::globalInstance()->activeThreadCount())
		{
			QThreadPool::globalInstance()->clear();
			QThreadPool::globalInstance()->waitForDone(2000);
		}
		if (s_hNextStep || s_hErrorEvent || s_hExposureWindowEvent || s_hAppModeInfoEvent)
			DeleteEvents();
		if (s_hRotateEvent)
		{
			CloseHandle(s_hRotateEvent);
			s_hRotateEvent = NULL;
		}
		instance->Destroy();
		instance->FreeIRayLibrary();
		delete instance; 
		instance = nullptr;
		pthis = nullptr;
	}
}

void Detector::MoveToThread()
{
	this->moveToThread(&subthread);
	connect(this, SIGNAL(ImageGotSignal(ushort*, int, int, int, int)), this, SLOT(OnImageGot(ushort*, int, int, int, int)));

	//connect(this, SIGNAL(AcquireDoneSignal(int, int, int)), this, SLOT(AcquireDone(int, int, int)));
}

int Detector::GetAppMode()
{
	AttrResult attr;
	instance->GetAttr(Attr_UROM_AppMode, attr);
	return attr.nVal;
}


int Detector::SendApplicationInfo(HEVENT* hEvents, int exp_time, int frame)
{
	if (s_hAppModeInfoEvent)
		ResetEvent(s_hAppModeInfoEvent);
	const int ret = instance->Invoke(Cmd_SendAppModeInfo, 0, exp_time, frame, 0, 0);
	if (ret != Err_OK && ret != Err_TaskPending)
		return ret;
	if (s_acquisitionStage.load(std::memory_order_acquire) < 0)
		return ret;
	Q_UNUSED(hEvents);
	return WaitForAcquisitionSignal(s_hAppModeInfoEvent, 15000);
}


void Detector::CheckTmplValidity()
{
	AttrResult attr;
	int res[4];
	instance->GetAttr(Attr_OffsetValidityState, attr);
	res[0] = attr.nVal;
	instance->GetAttr(Attr_DefectValidityState, attr);
	res[1] = attr.nVal;
	instance->GetAttr(Attr_GainValidityState, attr);
	res[2] = attr.nVal;
	instance->GetAttr(Attr_SingleGainValidityState, attr);
	res[3] = attr.nVal;
	emit TmplValidityChangedSignal(res);
}


void Detector::GenerateOffsetTmpl()
{
	if (!instance || s_livePreviewActive.load(std::memory_order_acquire) ||
		s_acquisitionStage.load(std::memory_order_acquire) >= 0)
	{
		emit ShowMessageSignal(QtCriticalMsg,
			"Stop real-time preview and acquisition before generating the Offset template.");
		emit TmplGeneratedSignal(0, Err_StateErr);
		return;
	}
	AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{};
	instance->GetAttr(Attr_State, stateAttr);
	instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
	instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	const QString subset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
	const bool tomoManualMode =
		appModeAttr.nVal == Enm_Tomo &&
		expModeAttr.nVal == Enm_ExpMode_Tomo_Manual &&
		binningAttr.nVal == Enm_Binning_2x2 &&
		subset == "Filter1Mode4-1";
	if (stateAttr.nVal != Enm_State_Ready ||
		(expModeAttr.nVal != Enm_ExpMode_Null && !tomoManualMode))
	{
		qWarning("Offset generation rejected: state=%d AppMode=%d ExpMode=%d Binning=%d Subset='%s'",
			stateAttr.nVal, appModeAttr.nVal, expModeAttr.nVal, binningAttr.nVal, qPrintable(subset));
		emit ShowMessageSignal(QtCriticalMsg,
			"Offset generation requires detector Ready in Normal mode, or the 4-1 Tomo_Manual profile. No template command was sent.");
		emit TmplGeneratedSignal(0, Err_StateErr);
		return;
	}

	AttrResult attr{};
	instance->GetAttr(Attr_OffsetTotalFrames, attr);
	const int offset_total_frames = attr.nVal;
	instance->GetAttr(Attr_UROM_ExpWindowTime, attr);
	const int exp_window_time = attr.nVal;
	if (offset_total_frames <= 0 || exp_window_time <= 0)
	{
		qWarning("Offset generation rejected invalid SDK attributes: frames=%d expWindow=%d",
			offset_total_frames, exp_window_time);
		emit ShowMessageSignal(QtCriticalMsg, "The SDK returned invalid Offset frame or exposure-window settings. No template command was sent.");
		emit TmplGeneratedSignal(0, Err_StateErr);
		return;
	}
	const int timeout = (offset_total_frames + 11) * exp_window_time + 5000;
	qInfo("Begin generating detector-only Offset template: AppMode=%d ExpMode=%d Binning=%d Subset=%s frames=%d timeout=%.1f s; keep X-ray output off",
		appModeAttr.nVal, expModeAttr.nVal, binningAttr.nVal, qPrintable(subset),
		offset_total_frames, timeout / 1000.);
	int ret = instance->SyncInvoke(Cmd_OffsetGeneration, timeout);
	if (ret)
	{
		qWarning("Offset template generation failed: code=%d info=%s", ret, instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(QtCriticalMsg,
			QString("Offset template generation failed: %1").arg(instance->GetErrorInfo(ret).c_str()));
		emit TmplGeneratedSignal(0, ret);
		return;
	}
	else
		qInfo("Offset template generate successfully!");
	if (ret == Err_OK)
		CheckTmplValidity();
	emit TmplGeneratedSignal(0, ret);
}


void Detector::GenerateDefectTmpl(QString ini)
{
	auto rejectBeforeGeneration = [this](const QString& message)
	{
		emit ShowMessageSignal(QtCriticalMsg, message);
		emit TmplGeneratedSignal(1, Err_StateErr);
	};
	if (!instance || s_acquisitionStage.load(std::memory_order_acquire) >= 0 ||
		s_livePreviewActive.load(std::memory_order_acquire))
	{
		rejectBeforeGeneration("Defect generation requires an initialized, idle detector. Stop real-time preview first; no exposure was requested.");
		return;
	}
	AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{};
	instance->GetAttr(Attr_State, stateAttr);
	instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
	instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	const QString subset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
	if (stateAttr.nVal != Enm_State_Ready || appModeAttr.nVal != Enm_Tomo ||
		expModeAttr.nVal != Enm_ExpMode_Null || binningAttr.nVal != Enm_Binning_2x2 ||
		subset != "Filter1Mode4")
	{
		rejectBeforeGeneration(QString("SDK Defect generation requires Ready, Tomo Normal, 2x2 binning, and Filter1Mode4. Current: state=%1 AppMode=%2 ExpMode=%3 Binning=%4 Subset='%5'. No exposure was requested.")
			.arg(stateAttr.nVal).arg(appModeAttr.nVal).arg(expModeAttr.nVal).arg(binningAttr.nVal).arg(subset));
		return;
	}
	QSettings config(ini, QSettings::IniFormat);
	config.beginGroup("Defect");
	bool pointCountOk = false;
	bool exposureOk = false;
	bool frameCountOk = false;
	const int configuredPoints = config.value("Number").toInt(&pointCountOk);
	const int exp_time = config.value("MainExpTime").toInt(&exposureOk);
	const int frame_number = config.value("FrameNumber").toInt(&frameCountOk);
	if (!pointCountOk || !exposureOk || !frameCountOk || configuredPoints <= 0 ||
		configuredPoints > 3 || exp_time <= 0 || frame_number != 1)
	{
		rejectBeforeGeneration("The Defect plan must define 1-3 points, a positive MainExpTime, and FrameNumber=1 for the supported SDK image-selection workflow. No exposure was requested.");
		return;
	}
	std::vector<int> voltages;
	std::vector<int> currents;
	for (int index = 1; index <= configuredPoints; ++index)
	{
		bool voltageOk = false;
		bool currentOk = false;
		const int voltage = config.value(QString("Voltage_%1").arg(index)).toInt(&voltageOk);
		const int current = config.value(QString("Current_%1").arg(index)).toInt(&currentOk);
		if (!voltageOk || !currentOk || voltage <= 0 || current <= 0)
		{
			rejectBeforeGeneration(QString("Defect point %1 has an invalid source voltage or current. No exposure was requested.").arg(index));
			return;
		}
		voltages.push_back(voltage);
		currents.push_back(current);
	}
	QSettings sdkConfig(workdir.absoluteFilePath("iDetectorConfig.ini"), QSettings::IniFormat);
	sdkConfig.beginGroup("Defect");
	bool sdkExposureOk = false;
	bool sdkFramesOk = false;
	const int sdkExposureMs = sdkConfig.value("MainExpTime").toInt(&sdkExposureOk);
	const int sdkFrameCount = sdkConfig.value("FrameNumber").toInt(&sdkFramesOk);
	if (!sdkExposureOk || !sdkFramesOk || sdkExposureMs != exp_time || sdkFrameCount != frame_number)
	{
		rejectBeforeGeneration(QString("Defect capture plan and SDK iDetectorConfig.ini must agree on MainExpTime/FrameNumber. CBCTcalib.ini=%1 ms/%2 frames; iDetectorConfig.ini=%3 ms/%4 frames. No exposure was requested.")
			.arg(exp_time).arg(frame_number)
			.arg(sdkExposureOk ? QString::number(sdkExposureMs) : QStringLiteral("missing"))
			.arg(sdkFramesOk ? QString::number(sdkFrameCount) : QStringLiteral("missing")));
		return;
	}
	for (int index = 1; index <= configuredPoints; ++index)
	{
		bool sdkVoltageOk = false;
		const int sdkVoltage = sdkConfig.value(QString("KV%1").arg(index)).toInt(&sdkVoltageOk);
		const int sdkGray = sdkConfig.value(QString("Gray%1").arg(index)).toInt();
		if (!sdkVoltageOk || sdkVoltage != voltages[index - 1] || sdkGray <= 0)
		{
			rejectBeforeGeneration(QString("Defect point %1 source voltage does not match the SDK KV%1 target or its SDK Gray%1 target is invalid. Align the two INI plans before exposure.")
				.arg(index));
			return;
		}
	}
	if (!CreateEvents())
	{
		rejectBeforeGeneration("Cannot create detector synchronization events; template generation was not started.");
		return;
	}
	TemplateGenerationCallbackScope generationScope;
	HEVENT hEvents[2] = { s_hNextStep, s_hErrorEvent };

	int ret = instance->SyncInvoke(Cmd_DefectInit, 10000);
	if (ret != Err_OK)
	{
		qWarning("DefectInit failed: code=%d info=%s", ret, instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(QtCriticalMsg, QString("DefectInit failed: %1; no X-ray exposure was requested.").arg(instance->GetErrorInfo(ret).c_str()));
		instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
		DeleteEvents();
		emit TmplGeneratedSignal(1, ret);
		return;
	}

	AttrResult attr;
	instance->GetAttr(Attr_DefectTotalFrames, attr);
	const int total_frames = attr.nVal;
	if (total_frames != configuredPoints)
	{
		qWarning("Defect plan mismatch after Init: SDK points=%d configured points=%d", total_frames, configuredPoints);
		emit ShowMessageSignal(QtCriticalMsg, QString("SDK DefectInit expects %1 points, but CBCTcalib.ini defines %2. No X-ray exposure was requested.")
			.arg(total_frames).arg(configuredPoints));
		const int finishRet = instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
		if (finishRet != Err_OK)
			qWarning("FinishGenerationProcess after Defect plan mismatch returned %d", finishRet);
		DeleteEvents();
		emit TmplGeneratedSignal(1, Err_StateErr);
		return;
	}
	emit TmplGenerationExpTimeUpdateSignal(0, QString::number(exp_time));
	emit TmplGenerationFrameNumberUpdateSignal(0, QString::number(frame_number));
	bool canGenerate = true;
	for (int frameIndex = 0; frameIndex < total_frames; ++frameIndex)
	{
		ResetEvent(s_hNextStep);
		ResetEvent(s_hErrorEvent);
		ret = SendApplicationInfo(hEvents, exp_time, frame_number);
		if (ret != Err_OK && ret != Err_TaskPending)
		{
			qWarning("Defect point %d SendApplicationInfo failed: code=%d", frameIndex + 1, ret);
			emit ShowMessageSignal(QtCriticalMsg, QString("Defect point %1: SDK rejected the exposure plan. Generation stopped before X-ray exposure.")
				.arg(frameIndex + 1));
			canGenerate = false;
			break;
		}
		if (WaitForSingleObject(s_hErrorEvent, 0) == WAIT_OBJECT_0)
		{
			qWarning("Defect point %d SDK exposure-plan handshake failed", frameIndex + 1);
			emit ShowMessageSignal(QtCriticalMsg, QString("Defect point %1: SDK exposure-plan handshake failed. No X-ray exposure was issued.")
				.arg(frameIndex + 1));
			ret = Err_Unknown;
			canGenerate = false;
			break;
		}
		const quint64 requestId = RequestExposure(voltages[frameIndex], currents[frameIndex], exp_time);
		QString sourceFailure;
		ret = WaitForExposureImage(hEvents, std::max(30000, exp_time + 15000), requestId, sourceFailure);
		if (!sourceFailure.isEmpty() || ret != Err_OK)
		{
			const QString reason = !sourceFailure.isEmpty() ? sourceFailure
				: QStringLiteral("no valid detector image arrived before the timeout");
			qWarning("Defect point %d stopped: %s", frameIndex + 1, qPrintable(reason));
			emit TmplGenerationStageUpdateSignal(0, QString("%1/%2  STOP").arg(frameIndex + 1).arg(total_frames));
			emit ShowMessageSignal(QtCriticalMsg, QString("Defect point %1 stopped: %2. No later exposure or template generation was issued.")
				.arg(frameIndex + 1).arg(reason));
			if (ret == Err_OK)
				ret = Err_StateErr;
			canGenerate = false;
			break;
		}

		ret = instance->SyncInvoke(Cmd_DefectSelectCurrent, frameIndex, 10000);
		if (Err_OK != ret)
		{
			qWarning("Defect point %d selection failed: %s", frameIndex + 1, instance->GetErrorInfo(ret).c_str());
			emit ShowMessageSignal(QtCriticalMsg, QString("Defect point %1 image selection failed. Generation stopped without retrying the exposure.")
				.arg(frameIndex + 1));
			canGenerate = false;
			break;
		}
		emit TmplGenerationStageUpdateSignal(0, QString("%1/%2").arg(frameIndex + 1).arg(total_frames));
	}
	if (canGenerate)
		ret = instance->SyncInvoke(Cmd_DefectGeneration, 60000);
	else if (ret == Err_OK || ret == Err_TaskPending)
		ret = Err_StateErr;
	if (ret != Err_OK)
		qWarning("Defect template generation failed: code=%d info=%s", ret, instance->GetErrorInfo(ret).c_str());
	const int finishRet = instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
	if (finishRet != Err_OK)
	{
		qWarning("FinishGenerationProcess after Defect returned %d: %s", finishRet, instance->GetErrorInfo(finishRet).c_str());
		if (ret == Err_OK)
			ret = finishRet;
	}

	DeleteEvents();
	if (ret == Err_OK)
		CheckTmplValidity();
	emit TmplGeneratedSignal(1, ret);
}


void Detector::GenerateGainTmpl(QString ini)
{
	auto rejectBeforeGeneration = [this](const QString& message)
	{
		emit ShowMessageSignal(QtCriticalMsg, message);
		emit TmplGeneratedSignal(2, Err_StateErr);
	};
	if (!instance || s_acquisitionStage.load(std::memory_order_acquire) >= 0)
	{
		rejectBeforeGeneration("Gain generation requires an initialized, idle detector; no exposure was requested.");
		return;
	}
	if (s_livePreviewActive.load(std::memory_order_acquire))
	{
		rejectBeforeGeneration("Stop real-time preview before generating the Gain template; no exposure was requested.");
		return;
	}
	AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{};
	instance->GetAttr(Attr_State, stateAttr);
	instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
	instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	const QString currentSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
	if (stateAttr.nVal != Enm_State_Ready ||
		expModeAttr.nVal != Enm_ExpMode_Null || appModeAttr.nVal != 3 ||
		binningAttr.nVal != 1 || currentSubset != "Filter1Mode4")
	{
		qWarning("Gain generation rejected: state=%d AppMode=%d ExpMode=%d Binning=%d Subset='%s'",
			stateAttr.nVal, appModeAttr.nVal, expModeAttr.nVal, binningAttr.nVal, qPrintable(currentSubset));
		rejectBeforeGeneration(QString("Gain generation requires Ready, Tomo Normal, 2x2 binning, and Filter1Mode4. Current: state=%1 AppMode=%2 ExpMode=%3 Binning=%4 Subset='%5'. No exposure was requested.")
			.arg(stateAttr.nVal).arg(appModeAttr.nVal).arg(expModeAttr.nVal).arg(binningAttr.nVal).arg(currentSubset));
		return;
	}
	QSettings config(ini, QSettings::IniFormat);
	config.beginGroup("Gain");
	bool pointCountOk = false;
	const int pointCount = config.value("Number").toInt(&pointCountOk);
	if (!pointCountOk || pointCount <= 0 || pointCount > 64)
	{
		qWarning("Gain configuration has an invalid point count: %s", qPrintable(ini));
		rejectBeforeGeneration(QString("Gain configuration must contain 1-64 points: %1").arg(ini));
		return;
	}

	QSettings targetConfig(workdir.absoluteFilePath("iDetectorConfig.ini"), QSettings::IniFormat);
	const QString targetGroup = binningAttr.nVal == 0 ? "Gain1x1" : "Gain2x2";
	targetConfig.beginGroup(targetGroup);
	bool targetCountOk = false;
	const int targetCount = targetConfig.value("Number").toInt(&targetCountOk);
	if (!targetCountOk || targetCount != pointCount)
	{
		rejectBeforeGeneration(QString("The %1 section of %2 must contain the same Number as the Gain exposure plan (%3). No exposure was requested.")
			.arg(targetGroup, targetConfig.fileName()).arg(pointCount));
		return;
	}

	struct GainPoint
	{
		int voltage;
		int current;
		int exposureMs;
		int frameCount;
		int expectedGray;
	};
	std::vector<GainPoint> points;
	points.reserve(pointCount);
	int lastExpectedGray = 0;
	qint64 plannedFrameCount = 0;
	for (int i = 1; i <= pointCount; ++i)
	{
		bool voltageOk = false;
		bool currentOk = false;
		bool exposureOk = false;
		bool frameCountOk = false;
		bool expectedGrayOk = false;
		bool sdkExposureOk = false;
		bool sdkFrameCountOk = false;
		GainPoint point{};
		point.voltage = config.value(QString("Voltage_%1").arg(i)).toInt(&voltageOk);
		point.current = config.value(QString("Current_%1").arg(i)).toInt(&currentOk);
		point.exposureMs = config.value(QString("MainExpTime_%1").arg(i)).toInt(&exposureOk);
		point.frameCount = config.value(QString("FrameNumber_%1").arg(i)).toInt(&frameCountOk);
		point.expectedGray = targetConfig.value(QString("Gain_%1").arg(i)).toInt(&expectedGrayOk);
		const int sdkExposureMs = targetConfig.value(QString("MainExpTime_%1").arg(i)).toInt(&sdkExposureOk);
		const int sdkFrameCount = targetConfig.value(QString("FrameNumber_%1").arg(i)).toInt(&sdkFrameCountOk);
		if (!voltageOk || !currentOk || !exposureOk || !frameCountOk || !expectedGrayOk ||
			!sdkExposureOk || !sdkFrameCountOk || sdkExposureMs != point.exposureMs || sdkFrameCount != point.frameCount ||
			point.voltage <= 0 || point.current <= 0 || point.exposureMs <= 0 ||
			point.frameCount <= 0 || point.expectedGray <= lastExpectedGray || point.expectedGray > 65535)
		{
			rejectBeforeGeneration(QString("Gain point %1 is invalid: kV/uA/exposure/frame count and strictly increasing expected gray values are required. No exposure was requested.").arg(i));
			return;
		}
		lastExpectedGray = point.expectedGray;
		plannedFrameCount += point.frameCount;
		if (plannedFrameCount > std::numeric_limits<int>::max())
		{
			rejectBeforeGeneration("The planned Gain frame count exceeds the SDK's supported integer range. No exposure was requested.");
			return;
		}
		points.push_back(point);
	}

	if (!CreateEvents())
	{
		rejectBeforeGeneration("Cannot create detector synchronization events; template generation was not started.");
		return;
	}
	// Enter the template callback path only after detector, mode, and plan
	// preflight pass. This prevents rejected requests from resetting acquisition state.
	TemplateGenerationCallbackScope generationScope;
	HEVENT hEvents[2] = { s_hNextStep, s_hErrorEvent };

	int ret = instance->SyncInvoke(Cmd_GainInit, 10000);
	if (ret != Err_OK)
	{
		qWarning("GainInit failed: code=%d info=%s", ret, instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(2, QString("GainInit failed: code=%1, info=%2").arg(ret).arg(instance->GetErrorInfo(ret).c_str()));
		instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
		DeleteEvents();
		emit TmplGeneratedSignal(2, ret);
		return;
	}

	qInfo("GainInit succeeded; points=%d plannedFrames=%d targetGroup=%s",
		pointCount, static_cast<int>(plannedFrameCount), qPrintable(targetGroup));
	AttrResult gainTotalFramesAttr{};
	instance->GetAttr(Attr_GainTotalFrames, gainTotalFramesAttr);
	// The Mammo SDK reports the number of Gain points here (13 for the
	// standard 2x2 plan), not the sum of the per-point acquisition frames.
	// FrameNumber_n is still passed separately in SendApplicationInfo below.
	if (gainTotalFramesAttr.nVal != pointCount)
	{
		qWarning("Gain plan rejected before exposure: SDK Gain points=%d configured points=%d (planned acquisition frames=%d)",
			gainTotalFramesAttr.nVal, pointCount, static_cast<int>(plannedFrameCount));
		emit ShowMessageSignal(2, QString("Gain plan mismatch: SDK expects %1 Gain points but the configuration requests %2 points. No X-ray exposure was issued.")
			.arg(gainTotalFramesAttr.nVal).arg(pointCount));
		const int finishRet = instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
		if (finishRet != Err_OK)
			qWarning("FinishGenerationProcess after Gain plan mismatch returned %d", finishRet);
		DeleteEvents();
		emit TmplGeneratedSignal(2, Err_StateErr);
		return;
	}
	bool canGenerate = true;
	for (int pointIndex = 0; pointIndex < pointCount; ++pointIndex)
	{
		const GainPoint& point = points[pointIndex];
		emit TmplGenerationExpTimeUpdateSignal(1, QString::number(point.exposureMs));
		emit TmplGenerationFrameNumberUpdateSignal(1, QString::number(point.frameCount));
		ResetEvent(s_hNextStep);
		ResetEvent(s_hErrorEvent);
		s_templateCenterValue.store(-1, std::memory_order_release);
		s_templateCenterValueAvailable.store(false, std::memory_order_release);
		s_templateImageQualityNg.store(false, std::memory_order_release);

		// Mammo1012P's SDK sample sends FrameNumber_n for every dose point.
		ret = SendApplicationInfo(hEvents, point.exposureMs, point.frameCount);
		if (ret != Err_OK && ret != Err_TaskPending)
		{
			qWarning("Gain point %d SendApplicationInfo failed: code=%d", pointIndex + 1, ret);
			emit ShowMessageSignal(2, QString("Gain point %1: SendExpInfo failed (code %2). Generation stopped before another exposure.")
				.arg(pointIndex + 1).arg(ret));
			canGenerate = false;
			break;
		}
		if (WaitForSingleObject(s_hErrorEvent, 0) == WAIT_OBJECT_0)
		{
			qWarning("Gain point %d SendApplicationInfo reported an asynchronous SDK error", pointIndex + 1);
			emit ShowMessageSignal(2, QString("Gain point %1: SDK rejected SendExpInfo. Generation stopped before X-ray exposure.")
				.arg(pointIndex + 1));
			ret = Err_Unknown;
			canGenerate = false;
			break;
		}
		const quint64 requestId = RequestExposure(point.voltage, point.current, point.exposureMs);

		const int imageTimeoutMs = std::max(30000, point.exposureMs + 15000);
		QString sourceFailure;
		ret = WaitForExposureImage(hEvents, imageTimeoutMs, requestId, sourceFailure);
		if (!sourceFailure.isEmpty())
		{
			qWarning("Gain point %d stopped: %s", pointIndex + 1, qPrintable(sourceFailure));
			emit TmplGenerationStageUpdateSignal(1, QString("%1/%2  X-ray source error; STOP")
				.arg(pointIndex + 1).arg(pointCount));
			emit ShowMessageSignal(2, QString("Gain point %1 stopped. %2").arg(pointIndex + 1).arg(sourceFailure));
			canGenerate = false;
			break;
		}
		if (ret != Err_OK)
		{
			qWarning("Gain point %d image wait failed: code=%d timeout=%d ms", pointIndex + 1, ret, imageTimeoutMs);
			emit TmplGenerationStageUpdateSignal(1, QString("%1/%2  Current Value unavailable; STOP")
				.arg(pointIndex + 1).arg(pointCount));
			emit ShowMessageSignal(2, QString("Gain point %1: no valid image arrived within %2 ms. Generation stopped; no automatic re-exposure was issued.")
				.arg(pointIndex + 1).arg(imageTimeoutMs));
			canGenerate = false;
			break;
		}

		const bool centerAvailable = s_templateCenterValueAvailable.load(std::memory_order_acquire);
		const int centerValue = s_templateCenterValue.load(std::memory_order_acquire);
		if (!centerAvailable || centerValue <= 0 || s_templateImageQualityNg.load(std::memory_order_acquire))
		{
			qWarning("Gain point %d rejected: centerAvailable=%d centerValue=%d imageQualityNG=%d",
				pointIndex + 1, centerAvailable ? 1 : 0, centerValue,
				s_templateImageQualityNg.load(std::memory_order_acquire) ? 1 : 0);
			emit TmplGenerationStageUpdateSignal(1, QString("%1/%2  Current Value invalid; STOP")
				.arg(pointIndex + 1).arg(pointCount));
			emit ShowMessageSignal(2, QString("Gain point %1 was rejected because CenterValue is missing/invalid or SDK marked the image quality NG. No further exposure or GainGeneration was issued.")
				.arg(pointIndex + 1));
			ret = Err_StateErr;
			canGenerate = false;
			break;
		}

		const qint64 difference = static_cast<qint64>(centerValue) - point.expectedGray;
		const qint64 absoluteDifference = difference < 0 ? -difference : difference;
		const bool centerValueAccepted = absoluteDifference * 10 <= point.expectedGray;
		const QString pointStatus = QString("%1/%2  Current Value=%3 target=%4  %5")
			.arg(pointIndex + 1).arg(pointCount).arg(centerValue).arg(point.expectedGray)
			.arg(centerValueAccepted ? "PASS" : "FAIL");
		emit TmplGenerationStageUpdateSignal(1, pointStatus);
		qInfo("Gain point %d Current Value=%d target=%d tolerance=10%% result=%s",
			pointIndex + 1, centerValue, point.expectedGray, centerValueAccepted ? "PASS" : "FAIL");
		if (!centerValueAccepted)
		{
			emit ShowMessageSignal(2, QString("Gain point %1 Current Value %2 is outside the SDK sample's +/-10%% target band around %3. Adjust and review this point before restarting; no later exposure or GainGeneration was issued.")
				.arg(pointIndex + 1).arg(centerValue).arg(point.expectedGray));
			ret = Err_StateErr;
			canGenerate = false;
			break;
		}

		ret = instance->SyncInvoke(Cmd_GainSelectCurrent, pointIndex, 0, 10000);
		if (ret != Err_OK)
		{
			qWarning("Gain point %d select failed: code=%d info=%s",
				pointIndex + 1, ret, instance->GetErrorInfo(ret).c_str());
			emit ShowMessageSignal(2, QString("Gain point %1 image selection failed (code %2). Generation stopped without retrying the exposure.")
				.arg(pointIndex + 1).arg(ret));
			canGenerate = false;
			break;
		}
	}

	if (canGenerate)
	{
		ret = instance->SyncInvoke(Cmd_GainGeneration, 60000);
		if (ret == Err_OK)
			qInfo("Generate gain succeed");
		else
			qWarning("Generate gain failed: code=%d info=%s", ret, instance->GetErrorInfo(ret).c_str());
	}
	else if (ret == Err_OK || ret == Err_TaskPending)
	{
		ret = Err_StateErr;
	}

	const int finishRet = instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
	if (finishRet != Err_OK)
	{
		qWarning("FinishGenerationProcess after Gain returned %d: %s", finishRet, instance->GetErrorInfo(finishRet).c_str());
		if (ret == Err_OK)
			ret = finishRet;
	}

	DeleteEvents();
	if (ret == Err_OK)
		CheckTmplValidity();
	emit TmplGeneratedSignal(2, ret);
}


void Detector::GenerateSingleGainTmpl(QString ini)
{
	if (!instance || s_acquisitionStage.load(std::memory_order_acquire) >= 0 ||
		s_livePreviewActive.load(std::memory_order_acquire))
	{
		emit ShowMessageSignal(QtCriticalMsg,
			"SingleGain generation requires an initialized, idle detector. Stop real-time preview first; no exposure was requested.");
		emit TmplGeneratedSignal(3, Err_StateErr);
		return;
	}
	AttrResult stateAttr{};
	instance->GetAttr(Attr_State, stateAttr);
	if (stateAttr.nVal != Enm_State_Ready)
	{
		emit ShowMessageSignal(QtCriticalMsg, QString("SingleGain generation requires detector Ready (state=%1); no exposure was requested.").arg(stateAttr.nVal));
		emit TmplGeneratedSignal(3, Err_StateErr);
		return;
	}
	if (!CreateEvents())
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create detector synchronization events; template generation was not started.");
		emit TmplGeneratedSignal(3, Err_StateErr);
		return;
	}
	// Keep the template-generation callback path active while waiting for the
	// single-gain image, just as for multi-point Gain and Defect generation.
	TemplateGenerationCallbackScope generationScope;
	HEVENT hEvents[2] = { s_hNextStep, s_hErrorEvent };

	int ret;
	ret = instance->SyncInvoke(Cmd_SingleGainInit, 30000);
	if (ret > 1)
	{
		qInfo("SingleGainInit failed! Error code: %d, info=%s", ret, instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(2, QString("SingleGainInit failed! Error code: %1, info=%2\n").arg(ret).arg(instance->GetErrorInfo(ret).c_str()));
		instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);
		DeleteEvents();
		return;
	}
	else {
		qInfo("SingleGainInit successfully");
	}

	AttrResult attr;
	//instance->GetAttr(Attr_SingleGainTotalFrames, attr);
	//int total_frames = attr.nVal;

	QSettings config(ini, QSettings::IniFormat);
	config.beginGroup("SingleGain");
	int v = config.value("Voltage").toInt();
	int c = config.value("Current").toInt();
	int exp_time = config.value("MainExpTime").toInt();
	emit TmplGenerationExpTimeUpdateSignal(2, QString::number(exp_time));
	int frame_number = config.value("FrameNumber").toInt();
	emit TmplGenerationFrameNumberUpdateSignal(2, QString::number(frame_number));

	int tomo_frames;
	instance->GetAttr(Attr_UROM_AppMode, attr);
	int appmode = attr.nVal;
	if (appmode == 3)
	{
		if (config.contains("TomoFrames"))
		{
			tomo_frames = config.value("TomoFrames").toInt();
			instance->SetAttr(Cfg_TomoFrames, tomo_frames);
		}
		else {
			instance->GetAttr(Cfg_TomoFrames, attr);
			tomo_frames = attr.nVal;
		}
	}
	else if (appmode == 2)
	{
		tomo_frames = 2;
	}
	else {
		tomo_frames = 1;
	}

	int frame_index = 0;
	while (frame_index < tomo_frames)
	{
		ret = SendApplicationInfo(hEvents, exp_time);
		if (ret > 1)
		{
			qInfo("Error in SendApplicationInfo, Try again\n");
			continue;
		}

		// xray on 
		emit XRayOnSignal(v, c, exp_time, 0);

		if (WaitForMultObjects(hEvents))
		{
			qInfo("Wait time out, try again\n");
			continue;
		}

		//TRACE("Press [Enter] to accept the image");
		//getchar();
		ret = instance->SyncInvoke(Cmd_SingleGainSelectCurrent, 0, frame_index, 10000);
		if (Err_OK != ret)
		{
			qInfo("Single Gain Select failed! error=%s, Try again\n", instance->GetErrorInfo(ret).c_str());
			continue;
		}
		frame_index += 1;
		emit TmplGenerationStageUpdateSignal(2, QString("%1/%2").arg(frame_index).arg(tomo_frames));
	}

	ret = instance->SyncInvoke(Cmd_SingleGainGeneration, 10000);
	if (Err_OK == ret)
		qInfo("Generate single gain succeed\n");
	else
		qInfo("Generate single gain failed\n");

	instance->SyncInvoke(Cmd_FinishGenerationProcess, 10000);

	DeleteEvents();
	emit TmplGeneratedSignal(3, ret);
}

void Detector::SingleAcq(int v, int c, int exp_time, int frames, int tmpl_checked)
{
	const bool localGainCorrection = (tmpl_checked & kLocalGainCorrectionFlag) != 0;
	const bool localOffsetCorrection = (tmpl_checked & kLocalOffsetCorrectionFlag) != 0;
	const bool localDefectCorrection = (tmpl_checked & kLocalDefectCorrectionFlag) != 0;
	const bool localGainCalibration = (tmpl_checked & kLocalGainCalibrationFlag) != 0;
	tmpl_checked &= ~(kLocalGainCorrectionFlag | kLocalOffsetCorrectionFlag | kLocalDefectCorrectionFlag | kLocalGainCalibrationFlag);
	if (localGainCalibration)
		tmpl_checked = 0; // Calibration frames must remain uncorrected.

	if (!instance)
	{
		qWarning("Single acquisition rejected because the detector is not initialized");
		emit ShowMessageSignal(QtCriticalMsg, "The detector is not initialized; initialize and connect it before acquiring.");
		return;
	}
	if (localGainCorrection && localGainCalibration)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Local Gain correction and flat-field calibration cannot be selected for the same acquisition.");
		return;
	}
	if ((localGainCorrection || localOffsetCorrection || localDefectCorrection) && tmpl_checked != 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Local JSON/NPY corrections cannot be combined with SDK .off/.dft/.gn correction options.");
		return;
	}
	std::shared_ptr<const LocalGainModel> localGainModel;
	if (localGainCorrection || localOffsetCorrection || localDefectCorrection)
	{
		QString modelError;
		localGainModel = LoadConfiguredLocalGainModel(localOffsetCorrection, localDefectCorrection, localGainCorrection, modelError);
		if (!localGainModel)
		{
			emit ShowMessageSignal(QtCriticalMsg, QString("Local correction is unavailable: %1").arg(modelError));
			return;
		}
	}
	if (s_livePreviewActive.load(std::memory_order_acquire))
	{
		qWarning("[DETECTOR][ACQ] Single acquisition rejected while real-time preview is active");
		emit ShowMessageSignal(QtCriticalMsg, "Stop real-time preview before starting a single acquisition.");
		return;
	}
	if (s_acquisitionStage.load(std::memory_order_acquire) >= 0)
	{
		qWarning("Single acquisition rejected because a previous detector sequence has not been confirmed stopped");
		emit ShowMessageSignal(QtCriticalMsg, "The previous detector sequence has not been confirmed stopped. Do not start another acquisition; recover the detector and verify Ready first.");
		return;
	}
	{
		std::lock_guard<std::mutex> lock(s_singleExposureMutex);
		s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
		s_acquisitionStage.store(-1, std::memory_order_release);
		s_darkFieldAcquisition.store(false, std::memory_order_release);
	}
	s_singleCallbackSequence.store(0);
	s_singleExpectedImageCount.store(0);
	s_singleExpectedWidth = 0;
	s_singleExpectedHeight = 0;
	s_activeImageWidth = 0;
	s_activeImageHeight = 0;
	s_singleSaveResults.clear();
	s_continuousSaveResults.clear();
	s_unexpectedSingleImage.store(false);
	s_invalidSingleImage.store(false);
	s_invalidImageGeometry.store(false);
	memset(&s_index, 0, sizeof(s_index));
	memset(&s_frame, 0, sizeof(s_frame));
	s_frame.frames = frames;

	if (v <= 0 || c <= 0 || exp_time <= 0)
	{
		qWarning("Single acquisition rejected: tube voltage, tube current, and exposure time must all be positive");
		emit ShowMessageSignal(QtCriticalMsg, "Tube voltage, tube current, and exposure time must be greater than zero.");
		return;
	}

	AttrResult attr{};
	instance->GetAttr(Cfg_TomoFrames, attr);
	int tomo_frames = attr.nVal;
	const int appmode = GetAppMode();
	AttrResult expModeAttr{};
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	const int expmode = expModeAttr.nVal;
	QString currentSubset;
	qInfo("Single acquisition request: AppMode=%d ExpMode=%d Frames=%d TomoFrames=%d kV=%d uA=%d ExpTime=%d ms",
		appmode, expmode, frames, tomo_frames, v, c, exp_time);

	if (frames <= 0 || (appmode == 3 && tomo_frames <= 0))
	{
		emit ShowMessageSignal(QtCriticalMsg, "Frame count must be greater than zero; Tomo mode also requires Cfg_TomoFrames > 0.");
		return;
	}

	QString profileError;
	bool profileValid = false;
	if (localGainCalibration || localGainCorrection)
	{
		AttrResult stateAttr{}, binningAttr{}, subsetAttr{};
		instance->GetAttr(Attr_State, stateAttr);
		instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
		instance->GetAttr(Attr_CurrentSubset, subsetAttr);
		currentSubset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
		profileValid = stateAttr.nVal == Enm_State_Ready &&
			appmode == Enm_Tomo && expmode == Enm_ExpMode_Tomo_Manual &&
			binningAttr.nVal == Enm_Binning_2x2 && currentSubset == "Filter1Mode4-1";
		if (!profileValid)
			profileError = QString("Local Gain processing requires detector Ready in Tomo_Manual / 2x2 / Filter1Mode4-1 for the manual exposure handshake. Current: state=%1 AppMode=%2 ExpMode=%3 Binning=%4 Subset='%5'. No exposure was requested.")
				.arg(stateAttr.nVal).arg(appmode).arg(expmode).arg(binningAttr.nVal).arg(currentSubset);
		if (profileValid && localGainCorrection &&
			!localGainModel->MatchesAcquisition(raw_image_width / 2, raw_image_hight / 2, v, c))
		{
			profileValid = false;
			profileError = QString("The selected local Gain model matches %1x%2 pixels at %3 kV / %4 uA; this acquisition requests %5x%6 at %7 kV / %8 uA. No exposure was requested.")
				.arg(localGainModel->rows).arg(localGainModel->columns)
				.arg(localGainModel->tubeVoltage).arg(localGainModel->tubeCurrent)
				.arg(raw_image_width / 2).arg(raw_image_hight / 2).arg(v).arg(c);
		}
	}
	else
		profileValid = ValidateManualAcquisitionProfile(instance, appmode, expmode, currentSubset, profileError);
	if (!profileValid)
	{
		qWarning("%s acquisition profile validation failed: %s",
			(localGainCalibration || localGainCorrection) ? "Local Gain" : "Single", qPrintable(profileError));
		emit ShowMessageSignal(QtCriticalMsg, profileError);
		return;
	}
	qInfo("Single acquisition profile validated: AppMode=%d ExpMode=%d Subset=%s",
		appmode, expmode, qPrintable(currentSubset));

	if (appmode == 0 || appmode == 1)
	{
		s_frame.total_frames = frames;
		s_frame.step_total_frames = 1;
	}
	else if (appmode == 2)
	{
		if (frames % 2 != 0)
		{
			emit ShowMessageSignal(QtCriticalMsg, "Stereo acquisition requires an even frame count.");
			return;
		}
		s_frame.total_frames = frames / 2;
		s_frame.step_total_frames = 2;
	}
	else if (appmode == 3)
	{
		if (frames % tomo_frames != 0)
		{
			emit ShowMessageSignal(QtCriticalMsg, "Tomo frame count must be a multiple of Cfg_TomoFrames.");
			return;
		}
		s_frame.total_frames = frames / tomo_frames;
		s_frame.step_total_frames = tomo_frames;
	}
	else
	{
		emit ShowMessageSignal(QtCriticalMsg, QString("Unsupported detector application mode: %1").arg(appmode));
		return;
	}
	qInfo("Total frames: %d, step total frames: %d", s_frame.total_frames, s_frame.step_total_frames);
	s_singleExpectedImageCount.store(frames);

	qInfo("Single Acquire start, correction option %d", tmpl_checked);
	int ret = instance->SyncInvoke(Cmd_SetCorrectOption, tmpl_checked, 5000);
	if (ret != Err_OK)
	{
		qInfo("Set correction option failed! error=%s\n", instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(QtCriticalMsg, QString("Set correction option failed! error=%1\n")
			.arg(instance->GetErrorInfo(ret).c_str()));
		return;
	}
	qInfo("Set correction option successfully!\n");
	ActiveLocalGainModelScope activeGainModelScope(localGainModel, localGainCalibration);

	bool exposurePending = false;
	bool cancelled = false;
	int acquisitionError = Err_OK;
	QString errorContext;
	QString sourceFailure;
	image_metadata.Clear();
	QString outputValidationError;
	int binning;
	if (appmode > 2)
		binning = 2;
	else
		binning = 1;
	qInfo("Nominal detector image geometry for this mode: %dx%d; output will preserve the validated callback dimensions",
		raw_image_width / binning, raw_image_hight / binning);

	cv::SetMetaData<std::vector<int>>(image_metadata, "image_size", std::vector<int>{raw_image_width / binning, raw_image_hight / binning});
	cv::SetMetaData<std::vector<double>>(image_metadata, "pixel_size", std::vector<double>{0.0498 * binning, 0.0498 * binning});
	cv::SetMetaData<int>(image_metadata, "Tube Voltage", v);
	cv::SetMetaData<int>(image_metadata, "Tube Current", c);
	cv::SetMetaData<std::string>(image_metadata, "AcquisitionMode", "SingleAcquisition");
	cv::SetMetaData<std::string>(image_metadata, "AppMode", appmode_map[appmode].toStdString());
	cv::SetMetaData<std::string>(image_metadata, "ExpMode", expmode_map.value(expmode, "Unknown").toStdString());
	cv::SetMetaData<int>(image_metadata, "ExposureTime(ms)", exp_time);
	cv::SetMetaData<int>(image_metadata, "Frames", frames);

	img_save_dir = GetCurrentTimeAsStr();
	if (!savedir.mkdir(img_save_dir))
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create the acquisition output directory under workdir/save.");
		return;
	}

	if (!CreateEvents())
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create detector synchronization events; acquisition was not started.");
		return;
	}
	bool eventsCreated = true;
	HEVENT hEvents[2]{ s_hNextStep, s_hErrorEvent };
	s_singleSaveResults.reserve(static_cast<size_t>(frames));
	for (int imageIndex = 0; imageIndex < frames; ++imageIndex)
		s_singleSaveResults.push_back(std::make_shared<std::atomic<int>>(0));
	s_singleExpectedImageCount.store(frames, std::memory_order_release);

	const int imageTimeoutMs = std::max(30000, std::max(exp_time, 0) + 15000);
	auto cleanup = [&]()
	{
		int cleanupRet = Err_OK;
		if (exposurePending)
		{
			{
				std::lock_guard<std::mutex> lock(s_singleExposureMutex);
				if (s_singleExposureState.load(std::memory_order_acquire) == SingleExposureImageAccepted)
					s_singleExposureState.store(SingleExposureStopping, std::memory_order_release);
			}
			cleanupRet = StopAcquisitionIfBusy(instance, 8000);
			if (cleanupRet == Err_OK)
				exposurePending = false;
		}
		if (cleanupRet == Err_OK && !exposurePending)
		{
			{
				std::lock_guard<std::mutex> lock(s_singleExposureMutex);
				s_acquisitionStage.store(-1, std::memory_order_release);
				s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
			}
			if (eventsCreated)
			{
				DeleteEvents();
				eventsCreated = false;
			}
		}
		else if (cleanupRet != Err_OK)
			qWarning("Detector remains active; retaining callback events for safety");
		return cleanupRet;
	};

	while (s_index.frame_index < s_frame.total_frames && Err_OK == acquisitionError)
	{
		s_unexpectedSingleImage.store(false, std::memory_order_release);
		s_invalidSingleImage.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(s_singleExposureMutex);
			s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
			s_acquisitionStage.store(0, std::memory_order_release);
		}
		s_index.step_frame_index = 0;
		exposurePending = true;
		ResetAcquisitionEvents();
		ret = instance->SyncInvoke(Cmd_StartAcq, 5000);
		if (ret == Err_OK)
			ret = WaitForAcquisitionSignal(s_hExposureWindowEvent, 10000);
		if (ret != Err_OK)
		{
			acquisitionError = ret;
			errorContext = s_unexpectedSingleImage.load()
				? "The detector returned an image before the manual exposure handshake; it was rejected and no X-ray pulse was issued"
				: "Opening the detector acquisition window failed (no exposure-window event received; check the active ExpMode/profile)";
			break;
		}

		ret = SendApplicationInfo(hEvents, exp_time, s_frame.step_total_frames);
		if (ret != Err_OK)
		{
			if (IsScramRequested() && ret == Err_StateErr)
				cancelled = true;
			else
			{
				acquisitionError = ret;
				errorContext = s_unexpectedSingleImage.load()
					? "The detector returned an image before the manual exposure handshake; it was rejected and no X-ray pulse was issued"
					: "Sending detector application-mode information failed";
			}
		}
		if (acquisitionError == Err_OK && !cancelled)
		{
			std::lock_guard<std::mutex> lock(s_singleExposureMutex);
			int expectedState = SingleExposureIdle;
			if (!s_singleExposureState.compare_exchange_strong(expectedState, SingleExposureReadyForTrigger,
				std::memory_order_acq_rel, std::memory_order_acquire))
			{
				acquisitionError = Err_Unknown;
				errorContext = "The detector returned an image before the manual exposure trigger";
			}
		}

		while (s_index.step_frame_index < s_frame.step_total_frames)
		{
			if (acquisitionError != Err_OK || cancelled)
				break;
			if (IsScramRequested())
			{
				cancelled = true;
				break;
			}

			ResetAcquisitionEvents();
			bool triggerIssued = false;
			quint64 requestId = 0;
			{
				std::lock_guard<std::mutex> lock(s_singleExposureMutex);
				const int requiredState = s_index.step_frame_index == 0
					? SingleExposureReadyForTrigger
					: SingleExposureImageAccepted;
				int expectedState = requiredState;
				if (!IsScramRequested() && !s_unexpectedSingleImage.load(std::memory_order_acquire) &&
					!s_invalidSingleImage.load(std::memory_order_acquire) &&
					s_singleExposureState.compare_exchange_strong(expectedState, SingleExposureTriggerPending,
						std::memory_order_acq_rel, std::memory_order_acquire))
				{
					// Publish the expected-image state before asking the X-ray worker to pulse.
					requestId = RequestExposure(v, c, exp_time);
					triggerIssued = true;
				}
			}
			if (!triggerIssued)
			{
				acquisitionError = Err_Unknown;
				errorContext = s_unexpectedSingleImage.load(std::memory_order_acquire)
					? "The detector returned an image before the manual exposure trigger; no additional X-ray pulse was issued"
					: s_invalidSingleImage.load(std::memory_order_acquire)
						? "The detector returned an invalid or unexpected image callback; no additional X-ray pulse was issued"
						: "The single-exposure state was not ready; no X-ray pulse was issued";
				break;
			}

			ret = WaitForExposureImage(hEvents, imageTimeoutMs, requestId, sourceFailure);
			if (ret != Err_OK || s_singleExposureState.load(std::memory_order_acquire) != SingleExposureImageAccepted)
			{
				if (IsScramRequested() && ret == Err_StateErr)
					cancelled = true;
				else
				{
					acquisitionError = ret == Err_OK ? Err_Unknown : ret;
					errorContext = s_invalidImageGeometry.load(std::memory_order_acquire)
						? "The detector changed image dimensions during acquisition; the sequence was stopped to preserve geometry"
						: s_unexpectedSingleImage.load(std::memory_order_acquire)
						? "The detector returned an image outside the expected exposure step; it was not counted as an acquired frame"
						: s_invalidSingleImage.load(std::memory_order_acquire)
							? "The detector returned an invalid or extra image; it was not counted as an acquired frame"
							: "Timed out or failed while waiting for an acquired image";
				}
				break;
			}
			const int savedImageIndex = s_singleCallbackSequence.load(std::memory_order_acquire) - 1;
			if (savedImageIndex < 0 || savedImageIndex >= static_cast<int>(s_singleSaveResults.size()) ||
				!s_singleSaveResults[savedImageIndex])
			{
				acquisitionError = Err_Unknown;
				errorContext = "The detector image arrived without a corresponding save task";
				break;
			}
			QElapsedTimer saveTimer;
			saveTimer.start();
			while (s_singleSaveResults[savedImageIndex]->load(std::memory_order_acquire) == 0 &&
				saveTimer.elapsed() < 30000 && !IsScramRequested())
				QThread::msleep(10);
			const int saveResult = s_singleSaveResults[savedImageIndex]->load(std::memory_order_acquire);
			if (IsScramRequested())
			{
				cancelled = true;
				break;
			}
			if (saveResult != 1)
			{
				acquisitionError = saveResult == 0 ? Err_TaskTimeOut : Err_Unknown;
				errorContext = saveResult == 0
					? QString("Timed out saving detector image %1").arg(savedImageIndex)
					: QString("Detector image %1 could not be saved; no further X-ray pulse was issued")
						.arg(savedImageIndex);
				break;
			}
			++s_index.step_frame_index;
			++s_index.count_index;
		}

		{
			std::lock_guard<std::mutex> lock(s_singleExposureMutex);
			if (s_singleExposureState.load(std::memory_order_acquire) == SingleExposureImageAccepted)
				s_singleExposureState.store(SingleExposureStopping, std::memory_order_release);
		}
		ret = StopAcquisitionIfBusy(instance, 8000);
		if (ret != Err_OK)
		{
			if (acquisitionError == Err_OK)
			{
				acquisitionError = ret;
				errorContext = "Stopping the completed detector sequence failed";
			}
			break;
		}
		{
			std::lock_guard<std::mutex> lock(s_singleExposureMutex);
			if (s_singleExposureState.load(std::memory_order_acquire) == SingleExposureError ||
				s_unexpectedSingleImage.load(std::memory_order_acquire) ||
				s_invalidSingleImage.load(std::memory_order_acquire))
			{
				if (acquisitionError == Err_OK)
				{
					acquisitionError = Err_Unknown;
					errorContext = "The detector returned an unexpected image during sequence shutdown";
				}
			}
			s_acquisitionStage.store(-1, std::memory_order_release);
			s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
		}
		ResetAcquisitionEvents();
		exposurePending = false;
		if (cancelled || acquisitionError != Err_OK)
			break;

		++s_index.frame_index;
	}

	const int cleanupRet = cleanup();
	if (acquisitionError == Err_OK && cleanupRet != Err_OK)
	{
		acquisitionError = cleanupRet;
		errorContext = "Detector recovery after incomplete exposure failed";
	}
	if (acquisitionError == Err_OK && s_unexpectedSingleImage.load())
	{
		acquisitionError = Err_Unknown;
		errorContext = "The detector returned an image outside the expected manual-exposure sequence";
	}
	if (acquisitionError == Err_OK && s_invalidSingleImage.load())
	{
		acquisitionError = Err_Unknown;
		errorContext = "The detector returned an invalid or extra image callback";
	}
	if (!QThreadPool::globalInstance()->waitForDone(30000) && acquisitionError == Err_OK)
	{
		acquisitionError = Err_TaskTimeOut;
		errorContext = "Timed out while waiting for acquired image files to finish saving";
	}
	if (acquisitionError == Err_OK && !cancelled)
	{
		const QString outputDir = savedir.absoluteFilePath(img_save_dir);
		const qint64 expectedElementBytes = SaveRawImageTask::OutputElementBytes(localGainCalibration);
		const qint64 expectedRawBytes = static_cast<qint64>(s_singleExpectedWidth) *
			s_singleExpectedHeight * expectedElementBytes;
		for (int imageIndex = 0; imageIndex < frames; ++imageIndex)
		{
			if (imageIndex >= static_cast<int>(s_singleSaveResults.size()) ||
				!s_singleSaveResults[imageIndex] ||
				s_singleSaveResults[imageIndex]->load(std::memory_order_acquire) != 1)
			{
				acquisitionError = Err_Unknown;
				errorContext = QString("Image %1 did not complete its asynchronous save task successfully").arg(imageIndex);
				break;
			}

			const QString imageName = GetFormatImgName(0, imageIndex);
			QString rawName = imageName;
			rawName.chop(4);
			rawName.append(".raw");
			const QFileInfo headerInfo(QDir(outputDir).filePath(imageName));
			const QFileInfo rawInfo(QDir(outputDir).filePath(rawName));
			if (!headerInfo.isFile() || headerInfo.size() <= 0)
			{
				acquisitionError = Err_Unknown;
				outputValidationError = QString("Image %1 MHD header is missing or empty: %2")
					.arg(imageIndex).arg(headerInfo.absoluteFilePath());
				break;
			}
			if (!rawInfo.isFile() || rawInfo.size() != expectedRawBytes)
			{
				acquisitionError = Err_Unknown;
				outputValidationError = QString("Image %1 RAW payload size mismatch: expected %2 bytes (%3 bytes/pixel), actual %4. File: %5")
					.arg(imageIndex).arg(expectedRawBytes).arg(expectedElementBytes)
					.arg(rawInfo.isFile() ? QString::number(rawInfo.size()) : QStringLiteral("missing"))
					.arg(rawInfo.absoluteFilePath());
				break;
			}
		}
	}
	SetScramRequested(0);
	if (cancelled)
		qInfo("Single acquisition stopped by user; detector returned to Ready");
	else if (!sourceFailure.isEmpty())
		emit ShowMessageSignal(QtCriticalMsg, sourceFailure);
	else if (!outputValidationError.isEmpty())
	{
		// This is an application file check, not an SDK error. Do not append
		// the unrelated Err_Unknown SDK text to a concrete file diagnostic.
		qWarning("%s", qPrintable(outputValidationError));
		emit ShowMessageSignal(QtCriticalMsg, outputValidationError);
	}
	else if (acquisitionError != Err_OK)
	{
		QString detail;
		if (s_invalidImageGeometry.load())
			detail = "Image dimensions changed during this acquisition";
		else if (s_unexpectedSingleImage.load())
			detail = "An image arrived before the manual exposure trigger and was not accepted";
		else if (s_invalidSingleImage.load())
			detail = "The image callback was invalid or exceeded the requested frame count";
		else
			detail = instance->GetErrorInfo(acquisitionError).c_str();
		qWarning("%s: %s", qPrintable(errorContext), qPrintable(detail));
		emit ShowMessageSignal(QtCriticalMsg, QString("%1: %2").arg(errorContext, detail));
	}
	else
		qInfo("Single acquisition completed: %d images; detector returned to Ready", s_index.count_index);
}


void Detector::DarkFieldAcq(int frames)
{
	if (!instance)
	{
		emit ShowMessageSignal(QtCriticalMsg, "The detector is not initialized; dark-field acquisition was not started.");
		return;
	}
	if (frames <= 0 || frames > 255)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Dark-field frame count must be between 1 and 255; the SDK nFrames parameter is limited to 255.");
		return;
	}
	if (s_livePreviewActive.load(std::memory_order_acquire) || s_acquisitionStage.load(std::memory_order_acquire) >= 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Stop real-time preview and wait for any previous detector acquisition before collecting dark frames.");
		return;
	}

	AttrResult stateAttr{}, appModeAttr{}, expModeAttr{}, binningAttr{}, subsetAttr{}, windowAttr{};
	instance->GetAttr(Attr_State, stateAttr);
	instance->GetAttr(Attr_UROM_AppMode, appModeAttr);
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	instance->GetAttr(Attr_UROM_BinningMode, binningAttr);
	instance->GetAttr(Attr_CurrentSubset, subsetAttr);
	instance->GetAttr(Attr_UROM_ExpWindowTime, windowAttr);
	const QString subset = QString::fromLocal8Bit(subsetAttr.strVal).trimmed();
	const bool supportedProfile = appModeAttr.nVal == Enm_Tomo &&
		expModeAttr.nVal == Enm_ExpMode_Tomo_Manual &&
		binningAttr.nVal == Enm_Binning_2x2 && subset == "Filter1Mode4-1";
	if (stateAttr.nVal != Enm_State_Ready || !supportedProfile || windowAttr.nVal <= 0)
	{
		const QString message = QString("Dark-field acquisition requires detector Ready in Tomo_Manual / 2x2 / Filter1Mode4-1 with a valid exposure window. Current: state=%1 AppMode=%2 ExpMode=%3 Binning=%4 Subset='%5' window=%6 ms. No X-ray command was sent.")
			.arg(stateAttr.nVal).arg(appModeAttr.nVal).arg(expModeAttr.nVal)
			.arg(binningAttr.nVal).arg(subset).arg(windowAttr.nVal);
		qWarning("%s", qPrintable(message));
		emit ShowMessageSignal(QtCriticalMsg, message);
		return;
	}
	AttrResult originalCorrectionOption{};
	instance->GetAttr(Attr_CurrentCorrectOption, originalCorrectionOption);
	qInfo("Dark-field acquisition will preserve detector correction option 0x%x", originalCorrectionOption.nVal);

	memset(&s_index, 0, sizeof(s_index));
	memset(&s_frame, 0, sizeof(s_frame));
	s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
	s_singleCallbackSequence.store(0, std::memory_order_release);
	s_singleExpectedImageCount.store(frames, std::memory_order_release);
	s_singleExpectedWidth = 0;
	s_singleExpectedHeight = 0;
	s_activeImageWidth = 0;
	s_activeImageHeight = 0;
	s_singleSaveResults.clear();
	s_singleSaveResults.reserve(static_cast<size_t>(frames));
	for (int index = 0; index < frames; ++index)
		s_singleSaveResults.push_back(std::make_shared<std::atomic<int>>(0));
	s_unexpectedSingleImage.store(false, std::memory_order_release);
	s_invalidSingleImage.store(false, std::memory_order_release);
	s_invalidImageGeometry.store(false, std::memory_order_release);
	s_continuousSaveResults.clear();
	SetScramRequested(0);
	image_metadata.Clear();
	const int appMode = appModeAttr.nVal;
	const int expMode = expModeAttr.nVal;
	const int imageBinning = appMode > 2 ? 2 : 1;
	cv::SetMetaData<std::vector<int>>(image_metadata, "image_size", std::vector<int>{ raw_image_width / imageBinning, raw_image_hight / imageBinning });
	cv::SetMetaData<std::vector<double>>(image_metadata, "pixel_size", std::vector<double>{ 0.0498 * imageBinning, 0.0498 * imageBinning });
	cv::SetMetaData<int>(image_metadata, "Tube Voltage", 0);
	cv::SetMetaData<int>(image_metadata, "Tube Current", 0);
	cv::SetMetaData<int>(image_metadata, "ExposureTime(ms)", windowAttr.nVal);
	cv::SetMetaData<int>(image_metadata, "Frames", frames);
	cv::SetMetaData<int>(image_metadata, "DarkField", 1);
	cv::SetMetaData<int>(image_metadata, "XRayPulseRequested", 0);
	cv::SetMetaData<std::string>(image_metadata, "XRayOutputState", "OperatorConfirmedOff");
	cv::SetMetaData<std::string>(image_metadata, "AcquisitionMode", "DarkFieldAcquisition");
	cv::SetMetaData<std::string>(image_metadata, "DetectorCommand", "Cmd_ForceDarkContinuousAcq");
	cv::SetMetaData<std::string>(image_metadata, "AppMode", appmode_map.value(appMode, "Unknown").toStdString());
	cv::SetMetaData<std::string>(image_metadata, "ExpMode", expmode_map.value(expMode, "Unknown").toStdString());

	img_save_dir = GetCurrentTimeAsStr();
	if (!savedir.mkdir(img_save_dir))
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create the dark-field output directory under workdir/save.");
		return;
	}
	if (!CreateEvents())
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create detector synchronization events; dark-field acquisition was not started.");
		return;
	}
	bool eventsCreated = true;
	bool darkCommandPending = false;
	bool correctionOptionRestoreRequired = false;
	bool cancelled = false;
	int acquisitionError = Err_OK;
	QString errorContext;
	QString correctionRestoreError;
	const int timeoutMs = std::max(30000, windowAttr.nVal + 15000);
	const QString outputDirectory = savedir.absoluteFilePath(img_save_dir);
	ActiveLocalGainModelScope rawCalibrationScope(nullptr, true);
	HEVENT acquisitionEvents[2]{ s_hNextStep, s_hErrorEvent };

	auto stopDarkStream = [&]()
	{
		int stopResult = Err_OK;
		if (darkCommandPending)
		{
			s_acquisitionStage.store(s_acquisitionStageStopping, std::memory_order_release);
			stopResult = StopAcquisitionIfBusy(instance, 8000);
			if (stopResult == Err_OK)
				darkCommandPending = false;
		}
		if (stopResult == Err_OK && eventsCreated)
		{
			s_acquisitionStage.store(-1, std::memory_order_release);
			s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
			s_darkFieldAcquisition.store(false, std::memory_order_release);
			DeleteEvents();
			eventsCreated = false;
		}
		else if (stopResult != Err_OK)
			qCritical("Dark-field command could not be confirmed stopped; retaining callback synchronization events");
		return stopResult;
	};

	qInfo("Starting detector-only dark-field capture: frames=%d detector-window=%d ms, voltage=0 kV, current=0 uA; no X-ray controller command will be sent",
		frames, windowAttr.nVal);
	int result = Err_OK;
	if (originalCorrectionOption.nVal != 0)
	{
		correctionOptionRestoreRequired = true;
		result = instance->SyncInvoke(Cmd_SetCorrectOption, 0, 5000);
	}
	if (result != Err_OK)
	{
		acquisitionError = result;
		errorContext = "Disabling detector correction for dark-field acquisition failed";
	}
	else
	{
		ResetAcquisitionEvents();
		s_acquisitionStage.store(0, std::memory_order_release);
		// Mammo1012P uses SendAppModeInfo. SDK command metadata reports one integer
		// parameter named nFrames (0-255) for ForceDarkContinuousAcq.
		result = SendApplicationInfo(acquisitionEvents, windowAttr.nVal, frames);
		if (result != Err_OK)
		{
			acquisitionError = result;
			errorContext = "Sending dark-field frame count and exposure-window information to the detector failed";
		}
		else
		{
			ResetAcquisitionEvents();
			s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
			s_darkFieldAcquisition.store(true, std::memory_order_release);
			s_acquisitionStage.store(0, std::memory_order_release);
			result = instance->Invoke(Cmd_ForceDarkContinuousAcq, frames);
			if (result == Err_OK || result == Err_TaskPending)
				darkCommandPending = true;
			else
			{
				s_darkFieldAcquisition.store(false, std::memory_order_release);
				s_acquisitionStage.store(-1, std::memory_order_release);
				acquisitionError = result;
				errorContext = "Starting SDK dark-image acquisition failed";
			}
		}
	}

	for (int index = 0; index < frames && acquisitionError == Err_OK; ++index)
	{
		QElapsedTimer timer;
		timer.start();
		bool imageReceived = false;
		while (timer.elapsed() < timeoutMs)
		{
			if (s_singleCallbackSequence.load(std::memory_order_acquire) > index)
			{
				imageReceived = true;
				break;
			}
			if (IsScramRequested())
			{
				cancelled = true;
				break;
			}
			const DWORD waitMs = static_cast<DWORD>(std::min(100, timeoutMs - static_cast<int>(timer.elapsed())));
			HEVENT waitEvents[2]{ s_hNextStep, s_hErrorEvent };
			const DWORD waitResult = WaitForMultipleObjects(2, waitEvents, false, waitMs);
			if (waitResult == WAIT_OBJECT_0)
			{
				imageReceived = true;
				break;
			}
			if (waitResult == WAIT_OBJECT_0 + 1 || waitResult == WAIT_FAILED)
			{
				acquisitionError = Err_Unknown;
				errorContext = "The detector reported an error during dark-field acquisition";
				break;
			}
		}
		if (cancelled || acquisitionError != Err_OK)
			break;
		if (!imageReceived)
		{
			acquisitionError = Err_TaskTimeOut;
			errorContext = QString("Timed out waiting for dark-field image %1 of %2").arg(index + 1).arg(frames);
			break;
		}
		if (index >= static_cast<int>(s_singleSaveResults.size()) || !s_singleSaveResults[index])
		{
			acquisitionError = Err_Unknown;
			errorContext = "The dark-field image arrived without a save tracker";
			break;
		}
		QElapsedTimer saveTimer;
		saveTimer.start();
		while (s_singleSaveResults[index]->load(std::memory_order_acquire) == 0 && saveTimer.elapsed() < 30000 && !IsScramRequested())
			QThread::msleep(10);
		if (IsScramRequested())
		{
			cancelled = true;
			break;
		}
		if (s_singleSaveResults[index]->load(std::memory_order_acquire) != 1)
		{
			acquisitionError = Err_TaskTimeOut;
			errorContext = QString("Dark-field image %1 could not be saved").arg(index);
			break;
		}
		qInfo("Dark-field image saved: %d/%d", index + 1, frames);
	}

	if (darkCommandPending)
	{
		const int stopResult = stopDarkStream();
		if (acquisitionError == Err_OK && stopResult != Err_OK)
		{
			acquisitionError = stopResult;
			errorContext = "Stopping the detector dark-image stream failed";
		}
	}
	else if (eventsCreated)
	{
		s_acquisitionStage.store(-1, std::memory_order_release);
		s_singleExposureState.store(SingleExposureIdle, std::memory_order_release);
		s_darkFieldAcquisition.store(false, std::memory_order_release);
		DeleteEvents();
		eventsCreated = false;
	}
	if (correctionOptionRestoreRequired)
	{
		const int restoreResult = instance->SyncInvoke(Cmd_SetCorrectOption, originalCorrectionOption.nVal, 5000);
		if (restoreResult != Err_OK)
		{
			correctionRestoreError = QString("Restoring detector correction option 0x%1 failed: %2")
				.arg(originalCorrectionOption.nVal, 0, 16)
				.arg(QString::fromStdString(instance->GetErrorInfo(restoreResult)));
			qCritical("%s", qPrintable(correctionRestoreError));
			if (acquisitionError == Err_OK)
			{
				acquisitionError = restoreResult;
				errorContext = "Restoring the detector correction option after dark-field acquisition failed";
			}
		}
	}

	if (!QThreadPool::globalInstance()->waitForDone(30000) && acquisitionError == Err_OK)
	{
		acquisitionError = Err_TaskTimeOut;
		errorContext = "Timed out while waiting for dark-field files to finish saving";
	}
	if (acquisitionError == Err_OK && !cancelled)
	{
		const qint64 expectedBytes = static_cast<qint64>(s_singleExpectedWidth) * s_singleExpectedHeight * sizeof(float);
		for (int index = 0; index < frames; ++index)
		{
			const QString headerName = GetFormatImgName(0, index);
			QString rawName = headerName;
			rawName.chop(4);
			rawName.append(".raw");
			const QFileInfo headerInfo(QDir(outputDirectory).filePath(headerName));
			const QFileInfo rawInfo(QDir(outputDirectory).filePath(rawName));
			if (index >= static_cast<int>(s_singleSaveResults.size()) || !s_singleSaveResults[index] ||
				s_singleSaveResults[index]->load(std::memory_order_acquire) != 1 || !headerInfo.isFile() ||
				!rawInfo.isFile() || rawInfo.size() != expectedBytes)
			{
				acquisitionError = Err_Unknown;
				errorContext = QString("Dark-field frame %1 is missing or is not a complete float32 MHD/RAW pair").arg(index);
				break;
			}
		}
	}
	SetScramRequested(0);
	if (cancelled)
		emit ShowMessageSignal(0, QString("Dark-field capture stopped after %1 frame(s); X-ray output was not requested.").arg(s_singleCallbackSequence.load()));
	else if (acquisitionError != Err_OK)
	{
		const QString detail = instance->GetErrorInfo(acquisitionError).c_str();
		qWarning("%s: %s", qPrintable(errorContext), qPrintable(detail));
		QString message = QString("%1: %2").arg(errorContext, detail);
		if (!correctionRestoreError.isEmpty() && !errorContext.startsWith("Restoring the detector correction option"))
			message += QString("\n%1").arg(correctionRestoreError);
		emit ShowMessageSignal(QtCriticalMsg, message);
	}
	else
		emit ShowMessageSignal(0, QString("Dark-field capture completed: %1 float32 raw frames saved to %2. X-ray output was not requested.").arg(frames).arg(outputDirectory));
}


void Detector::ContinousAcq(int v, int c, int exp_time, int frames, int projs, int tmpl_checked)
{
	const bool localGainCorrection = (tmpl_checked & kLocalGainCorrectionFlag) != 0;
	const bool localOffsetCorrection = (tmpl_checked & kLocalOffsetCorrectionFlag) != 0;
	const bool localDefectCorrection = (tmpl_checked & kLocalDefectCorrectionFlag) != 0;
	const bool localGainCalibration = (tmpl_checked & kLocalGainCalibrationFlag) != 0;
	tmpl_checked &= ~(kLocalGainCorrectionFlag | kLocalOffsetCorrectionFlag | kLocalDefectCorrectionFlag | kLocalGainCalibrationFlag);
	if (localGainCalibration)
		tmpl_checked = 0;
	if (!instance)
	{
		qWarning("Continuous acquisition rejected because the detector is not initialized");
		emit ShowMessageSignal(QtCriticalMsg, "The detector is not initialized; initialize and connect it before acquiring.");
		return;
	}
	if (localGainCalibration)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Local Gain flat-field calibration uses the single-acquisition workflow and cannot run as a continuous scan.");
		return;
	}
	if ((localGainCorrection || localOffsetCorrection || localDefectCorrection) && tmpl_checked != 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Local JSON/NPY corrections cannot be combined with SDK .off/.dft/.gn correction options.");
		return;
	}
	std::shared_ptr<const LocalGainModel> localGainModel;
	if (localGainCorrection || localOffsetCorrection || localDefectCorrection)
	{
		QString modelError;
		localGainModel = LoadConfiguredLocalGainModel(localOffsetCorrection, localDefectCorrection, localGainCorrection, modelError);
		if (!localGainModel)
		{
			emit ShowMessageSignal(QtCriticalMsg, QString("Local correction is unavailable: %1").arg(modelError));
			return;
		}
	}
	if (s_livePreviewActive.load(std::memory_order_acquire))
	{
		emit ShowMessageSignal(QtCriticalMsg, "Stop real-time preview before starting a continuous acquisition.");
		return;
	}
	if (s_acquisitionStage.load(std::memory_order_acquire) >= 0)
	{
		qWarning("Continuous acquisition rejected because a previous detector sequence has not been confirmed stopped");
		emit ShowMessageSignal(QtCriticalMsg, "The previous detector sequence has not been confirmed stopped. Do not start another acquisition; recover the detector and verify Ready first.");
		return;
	}
	if (v <= 0 || c <= 0 || exp_time <= 0)
	{
		qWarning("Continuous acquisition rejected: tube voltage, tube current, and exposure time must all be positive");
		emit ShowMessageSignal(QtCriticalMsg, "Tube voltage, tube current, and exposure time must be greater than zero.");
		return;
	}
	if (frames <= 0 || projs <= 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Frame and projection counts must be greater than zero.");
		return;
	}

	AttrResult attr{};
	instance->GetAttr(Cfg_TomoFrames, attr);
	const int tomo_frames = attr.nVal;
	const int appmode = GetAppMode();
	AttrResult expModeAttr{};
	instance->GetAttr(Attr_UROM_ExpMode, expModeAttr);
	const int expmode = expModeAttr.nVal;
	QString currentSubset;
	QString profileError;
	if (!ValidateManualAcquisitionProfile(instance, appmode, expmode, currentSubset, profileError))
	{
		qWarning("Continuous acquisition profile validation failed: %s", qPrintable(profileError));
		emit ShowMessageSignal(QtCriticalMsg, profileError);
		return;
	}
	if (localGainCorrection &&
		(appmode != Enm_Tomo || expmode != Enm_ExpMode_Tomo_Manual ||
			currentSubset != "Filter1Mode4-1" ||
			!localGainModel->MatchesAcquisition(raw_image_width / 2, raw_image_hight / 2, v, c)))
	{
		const QString mismatch = QString("Local Gain is trained for Tomo_Manual / Filter1Mode4-1, %1x%2 pixels, %3 kV / %4 uA. Current acquisition is mode=%5 expMode=%6 subset='%7', %8x%9 pixels, %10 kV / %11 uA. No exposure was requested.")
			.arg(localGainModel->rows).arg(localGainModel->columns)
			.arg(localGainModel->tubeVoltage).arg(localGainModel->tubeCurrent)
			.arg(appmode).arg(expmode).arg(currentSubset)
			.arg(raw_image_width / 2).arg(raw_image_hight / 2).arg(v).arg(c);
		qWarning("Continuous local Gain profile mismatch: %s", qPrintable(mismatch));
		emit ShowMessageSignal(QtCriticalMsg, mismatch);
		return;
	}
	if (appmode == 3 && tomo_frames <= 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cfg_TomoFrames must be greater than zero.");
		return;
	}
	if (appmode == 2 && frames % 2 != 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Stereo acquisition requires an even frame count.");
		return;
	}
	if (appmode == 3 && frames % tomo_frames != 0)
	{
		emit ShowMessageSignal(QtCriticalMsg, "Tomo frame count must be a multiple of Cfg_TomoFrames.");
		return;
	}
	if (appmode < 0 || appmode > 3)
	{
		emit ShowMessageSignal(QtCriticalMsg, QString("Unsupported detector application mode: %1").arg(appmode));
		return;
	}
	qInfo("Continuous acquisition request validated: AppMode=%d ExpMode=%d Subset=%s Frames=%d TomoFrames=%d Projections=%d kV=%d uA=%d ExpTime=%d ms",
		appmode, expmode, qPrintable(currentSubset), frames, tomo_frames, projs, v, c, exp_time);

	memset(&s_index, 0, sizeof(s_index));
	memset(&s_frame, 0, sizeof(s_frame));
	s_continuousSaveResults.clear();
	s_frame.frames = frames;
	s_frame.projs = projs;

	qInfo("Continous Acquire start, first set correction option");
	int ret = instance->SyncInvoke(Cmd_SetCorrectOption, tmpl_checked, 5000);
	if (ret != Err_OK)
	{
		qInfo("Set correction option failed! error=%s\n", instance->GetErrorInfo(ret).c_str());
		emit ShowMessageSignal(2, QString("Set correction option failed! error=%1\n")
			.arg(instance->GetErrorInfo(ret).c_str()));
		return;
	}
	qInfo("Set correction option successfully!\n");
	ActiveLocalGainModelScope activeGainModelScope(localGainModel);

	if (appmode == 0 || appmode == 1)
	{
		s_frame.total_frames = frames;
		s_frame.step_total_frames = 1;
	}
	else if (appmode == 2)
	{
		if (frames % 2 != 0)
		{
			emit ShowMessageSignal(QtCriticalMsg, "Stereo acquisition requires an even frame count.");
			return;
		}
		s_frame.total_frames = frames / 2;
		s_frame.step_total_frames = 2;
	}
	else if (appmode == 3)
	{
		if (frames % tomo_frames != 0)
		{
			emit ShowMessageSignal(QtCriticalMsg, "Tomo frame count must be a multiple of Cfg_TomoFrames.");
			return;
		}
		s_frame.total_frames = frames / tomo_frames;
		s_frame.step_total_frames = tomo_frames;
	}
	else
	{
		emit ShowMessageSignal(QtCriticalMsg, QString("Unsupported detector application mode: %1").arg(appmode));
		return;
	}

	img_save_dir = GetCurrentTimeAsStr();
	s_lastContinuousPreviewMs.store(0, std::memory_order_relaxed);
	if (!savedir.mkdir(img_save_dir))
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create the continuous-acquisition output directory under workdir/save.");
		return;
	}

	if (!CreateEvents())
	{
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create detector synchronization events; acquisition was not started.");
		return;
	}
	bool eventsCreated = true;
	bool exposurePending = false;
	bool cancelled = false;
	int acquisitionError = Err_OK;
	QString errorContext;
	QString sourceFailure;
	s_hRotateEvent = CreateEvent(NULL, false, false, NULL);
	if (!s_hRotateEvent)
	{
		DeleteEvents();
		emit ShowMessageSignal(QtCriticalMsg, "Cannot create the rotation synchronization event; acquisition was not started.");
		return;
	}
	HEVENT hEvents[2]{ s_hNextStep, s_hErrorEvent };
	image_metadata.Clear();
	s_activeImageWidth = 0;
	s_activeImageHeight = 0;
	s_invalidImageGeometry.store(false, std::memory_order_release);
	int binning;
	if (appmode > 2)
		binning = 2;
	else
		binning = 1;
	qInfo("Nominal detector image geometry for this mode: %dx%d; output will preserve the validated callback dimensions",
		raw_image_width / binning, raw_image_hight / binning);

	cv::SetMetaData<std::vector<int>>(image_metadata, "image_size", std::vector<int>{raw_image_width / binning, raw_image_hight / binning});
	cv::SetMetaData<std::vector<double>>(image_metadata, "pixel_size", std::vector<double>{0.0498 * binning, 0.0498 * binning});
	cv::SetMetaData<int>(image_metadata, "Tube Voltage", v);
	cv::SetMetaData<int>(image_metadata, "Tube Current", c);
	cv::SetMetaData<std::string>(image_metadata, "AcquisitionMode", "ContinousAcquisition");
	cv::SetMetaData<std::string>(image_metadata, "AppMode", appmode_map[appmode].toStdString());
	cv::SetMetaData<std::string>(image_metadata, "ExpMode", expmode_map.value(expmode, "Unknown").toStdString());
	cv::SetMetaData<int>(image_metadata, "ExposureTime(ms)", exp_time);
	cv::SetMetaData<int>(image_metadata, "Frames", frames);
	cv::SetMetaData<int>(image_metadata, "Projections", projs);

	const int imageTimeoutMs = std::max(30000, std::max(exp_time, 0) + 15000);
	auto cleanup = [&]()
	{
		int cleanupRet = Err_OK;
		if (exposurePending)
		{
			s_acquisitionStage.store(s_acquisitionStageStopping, std::memory_order_release);
			cleanupRet = StopAcquisitionIfBusy(instance, 8000);
			if (cleanupRet == Err_OK)
				exposurePending = false;
		}
		if (eventsCreated && cleanupRet == Err_OK && !exposurePending)
		{
			s_acquisitionStage.store(-1, std::memory_order_release);
			DeleteEvents();
			eventsCreated = false;
		}
		else if (cleanupRet != Err_OK)
			qWarning("Detector remains active; retaining callback events for safety");
		if (s_hRotateEvent)
		{
			CloseHandle(s_hRotateEvent);
			s_hRotateEvent = NULL;
		}
		return cleanupRet;
	};

	for (s_index.proj_index = 0; s_index.proj_index < s_frame.projs && Err_OK == acquisitionError && !cancelled; ++s_index.proj_index)
	{
		s_index.frame_index = 0;
		while (s_index.frame_index < s_frame.total_frames && Err_OK == acquisitionError && !cancelled)
		{
			if (IsScramRequested())
			{
				cancelled = true;
				break;
			}

			s_acquisitionStage.store(1, std::memory_order_release);
			s_index.step_frame_index = 0;
			exposurePending = true;
			ResetAcquisitionEvents();
			ret = instance->SyncInvoke(Cmd_StartAcq, 5000);
			if (ret == Err_OK)
				ret = WaitForAcquisitionSignal(s_hExposureWindowEvent, 10000);
			if (ret != Err_OK)
			{
				acquisitionError = ret;
				errorContext = "Opening the detector acquisition window failed (no exposure-window event received; check the active ExpMode/profile)";
				break;
			}

			ret = SendApplicationInfo(hEvents, exp_time);
			if (ret != Err_OK)
			{
				if (IsScramRequested() && ret == Err_StateErr)
					cancelled = true;
				else
				{
					acquisitionError = ret;
					errorContext = "Sending detector application-mode information failed";
				}
			}

			while (s_index.step_frame_index < s_frame.step_total_frames)
			{
				if (acquisitionError != Err_OK || cancelled)
					break;
				if (IsScramRequested())
				{
					cancelled = true;
					break;
				}

				ResetAcquisitionEvents();
				const quint64 requestId = RequestExposure(v, c, exp_time);
				ret = WaitForExposureImage(hEvents, imageTimeoutMs, requestId, sourceFailure);
				if (ret != Err_OK)
				{
					if (IsScramRequested() && ret == Err_StateErr)
						cancelled = true;
					else
					{
						acquisitionError = ret;
						errorContext = s_invalidImageGeometry.load(std::memory_order_acquire)
							? "The detector changed image dimensions during acquisition; the sequence was stopped to preserve geometry"
							: "Timed out or failed while waiting for an acquired image";
					}
					break;
				}
				++s_index.step_frame_index;
				++s_index.count_index;
			}

			s_acquisitionStage.store(s_acquisitionStageStopping, std::memory_order_release);
			ret = StopAcquisitionIfBusy(instance, 8000);
			ResetAcquisitionEvents();
			if (ret != Err_OK)
			{
				if (acquisitionError == Err_OK)
				{
					acquisitionError = ret;
					errorContext = "Stopping the completed detector sequence failed";
				}
				break;
			}
			exposurePending = false;
			s_acquisitionStage.store(-1, std::memory_order_release);
			if (cancelled || acquisitionError != Err_OK)
				break;
			++s_index.frame_index;
		}

		if (acquisitionError != Err_OK || cancelled)
			break;

		if (s_index.proj_index + 1 < s_frame.projs)
		{
			emit MotorRotateSignal(360. / projs);
			const int rotateResult = WaitForRotationEvent(s_hRotateEvent, 60000);
			if (rotateResult != Err_OK)
			{
				if (IsScramRequested() && rotateResult == Err_StateErr)
					cancelled = true;
				else
				{
					acquisitionError = rotateResult;
					errorContext = "Motor rotation timed out or failed";
				}
				break;
			}
		}
	}

	const int cleanupRet = cleanup();
	if (acquisitionError == Err_OK && cleanupRet != Err_OK)
	{
		acquisitionError = cleanupRet;
		errorContext = "Detector recovery after incomplete exposure failed";
	}
	const qint64 requestedImageCount = static_cast<qint64>(frames) * projs;
	const int saveTimeoutMs = static_cast<int>(std::max<qint64>(30000,
		std::min<qint64>(600000, requestedImageCount * 1000)));
	if (!QThreadPool::globalInstance()->waitForDone(saveTimeoutMs) && acquisitionError == Err_OK)
	{
		acquisitionError = Err_TaskTimeOut;
		errorContext = "Timed out while waiting for continuous image files and Gain correction to finish";
	}
	if (acquisitionError == Err_OK)
	{
		for (size_t imageIndex = 0; imageIndex < s_continuousSaveResults.size(); ++imageIndex)
		{
			if (!s_continuousSaveResults[imageIndex] ||
				s_continuousSaveResults[imageIndex]->load(std::memory_order_acquire) != 1)
			{
				acquisitionError = Err_Unknown;
				errorContext = QString("Continuous image %1 did not finish saving and applying Gain successfully").arg(imageIndex);
				break;
			}
		}
		if (acquisitionError == Err_OK && s_continuousSaveResults.empty())
		{
			acquisitionError = Err_Unknown;
			errorContext = "The continuous acquisition returned no image files";
		}
	}
	SetScramRequested(0);
	if (cancelled && acquisitionError == Err_OK)
		emit ShowMessageSignal(0, "Acquisition stopped; detector returned to Ready.");
	else if (!sourceFailure.isEmpty())
		emit ShowMessageSignal(QtCriticalMsg, sourceFailure);
	else if (acquisitionError != Err_OK)
	{
		const QString detail = instance->GetErrorInfo(acquisitionError).c_str();
		qWarning("%s: %s", qPrintable(errorContext), qPrintable(detail));
		emit ShowMessageSignal(QtCriticalMsg, QString("%1: %2").arg(errorContext, detail));
	}
	else
		qInfo("Continuous acquisition completed: %d images; detector returned to Ready", s_index.count_index);
}


void Detector::OnImageGot(ushort* data, int w, int h, int bytes, int stage)
{
	int size = w * h * bytes;
	ushort* img_data = new ushort[w * h];
	memcpy(img_data, data, size);
	QString save_path = savedir.absoluteFilePath(img_save_dir) + "/" + GetFormatImgName(stage);
	itk::MetaDataDictionary frameMetadata = image_metadata;
	cv::SetMetaData<std::vector<int>>(frameMetadata, "image_size", std::vector<int>{w, h});
	auto gainModel = std::atomic_load_explicit(&s_activeLocalGainModel, std::memory_order_acquire);
	QThreadPool::globalInstance()->start(new SaveRawImageTask(
		img_data, w, h, frameMetadata, save_path, nullptr, std::move(gainModel),
		s_activeLocalGainCalibration.load(std::memory_order_acquire)));
	//delete[] qimg_data;
}
