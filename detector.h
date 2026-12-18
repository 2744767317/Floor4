/**
* 曝光模式仅支持：
*	Normal(0): 做模板
*	Manual(1)/Tomo_Manual(3): 手动
* 应用模式支持：
*	Contact(0): 接触
*	Magnification(1): 放大
*   Stereo(2): 穿刺
*	Tomo(3)
* 
* 注: Cfg_TomoFrames 更改会影响校正模板，目前仅选择 1/2/4，并分为三个 Tomo 模式
*	单个角度采集，总张数均根据GUI读取
*	连续采集模式下，0/1/2 支持单个角度采集张数，binning 均为 1x1
*				   Tomo模式默认单个角度采集 Cfg_TomoFrames 张，binning 为 2x2
*/


#pragma once

#include <QObject>
#include <QMap>
#include <QMutex>
#include <QTimer>
#include <IRayFpdSys_MAM.h>

#include "subthread.h"
#include "IRayDetector.h"
#include "imgprocess.cpp"

extern int scram;

struct AcqIndex
{
	int step_frame_index; // 单次采集张数，最大值 step_total_frames
	int frame_index; // 单个角度下采集次数，最大值 total_frames
	int proj_index; // 角度计数
	int count_index; // 总数计数
};

struct AcqFrame
{
	int frames; // 用户设置的单角度下采集的总张数
	int step_total_frames; // 单次采集最大张数
	int total_frames; // 单个角度下采集次数 total_frames = frames / step_total_frames;
	int projs; // 角度数
};


class Detector: public QObject, SubThread
{
	Q_OBJECT

public:
	enum {
		Mode_Contact_Normal_Bin1,
		Mode_Magnification_Normal_Bin1,
		Mode_Stereo_Normal_Bin1,
		Mode_Tomo_Normal_Bin2,
		Mode_Contact_Manual_Bin1,
		Mode_Contact_AEC_Bin2,
		Mode_Magnification_Manual_Bin1,
		Mode_Magnification_AEC_Bin2,
		Mode_Stereo_Manual_Bin1,
		Mode_Tomo_Manual_Bin2,
		Mode_Tomo_AEC_Bin2,
	} ApplicationMode;

	Detector(QObject *parent = nullptr);
	~Detector();
	static CDetector* instance;
	static void SDKCallbackHandler(int nDetectorID, int nEventID, int nEventLevel,
				const char* pszMsg, int nParam1, int nParam2, int nPtrParamLen, void* pParam);
	void MoveToThread() override;
	int GetAppMode();
	int SendApplicationInfo(HEVENT* hEvents, int exp_time, int frame = 1);
	void OnXRayPulseFailed(quint64 requestId, const QString& reason);

public slots:
	void Initialize(QString workdir) override;
	void Destroy() override;
	void CheckTmplValidity();
	void GenerateOffsetTmpl();
	void GenerateGainTmpl(QString ini);
	void GenerateDefectTmpl(QString ini);
	void GenerateSingleGainTmpl(QString ini);
	void SingleAcq(int v, int c, int exp_time, int frames, int tmpl_checked);
	void DarkFieldAcq(int frames);
	void ContinousAcq(int v, int c, int exp_time, int frames, int projs, int tmpl_checked);
	void SetLivePreviewEnabled(bool enabled);
	void OnImageGot(ushort* data, int w, int h, int bytes, int stage);

signals:
	// init
	void DetInitializedSignal(int);
	// check validity
	void TmplValidityChangedSignal(int*);
	// gui update 
	void TmplGenerationStageUpdateSignal(int type, QString msg); // type, 0 defect, 1 gain, 2 single gain
	void TmplGenerationExpTimeUpdateSignal(int type, QString msg);
	void TmplGenerationFrameNumberUpdateSignal(int type, QString msg);
	void TmplGeneratedSignal(int type, int ret); // type, 0 offset, 1 defect, 2 gain, 3 single gain
	// xray control 
	void XRayOnSignal(int v, int c, int exp_time, quint64 requestId);
	//void XRayOnSignal(int v, int c, int period, int exp_time); // image acquisition xsource control
	//void XRayOnSignal(int v, int c, int period, int exp_time, int frames, int projs); // image acquisition xsource control
	// motor signal
	void MotorRotateSignal(double distance);
	//util
	void ImageGotSignal(ushort* data, int w, int h, int bytes, int stage);
	void SetImageOnMainwindowSignal(ushort* data, int w, int h, int bytes);
	void LivePreviewStateSignal(bool enabled, QString message);
	void ShowMessageSignal(int type, QString msg); // 0 info, 1 warning, 2 error
	
private:
	friend class HDCBCT;
	quint64 RequestExposure(int voltage, int current, int exposureMs);
	int WaitForExposureImage(HEVENT* events, int timeoutMs, quint64 requestId, QString& sourceFailure);
	QMutex exposureFailureMutex;
	quint64 exposureRequestId = 0;
	QString exposureFailure;
	// use for img acquisition
	QString img_save_dir;
	itk::MetaDataDictionary image_metadata;
	int evt_image_stage = -1; // -1 None(template generation), 0 single acq, 1 continous acq

	static Detector* pthis;
};


