#pragma once

#include <QtWidgets/QMainWindow>
#include <QImage>
#include "ui_hdcbct.h"

#include "utils/workdirmanager.h"

#include "detector.h"
#include "xray.h"
#include "motor.h"
#include "oscilloscope.h"

QT_BEGIN_NAMESPACE
namespace Ui { class HDCBCTClass; };
QT_END_NAMESPACE

class HDCBCT : public QMainWindow
{
    Q_OBJECT

public:
    HDCBCT(QWidget *parent = nullptr);
    ~HDCBCT();

    void ControllerDestroy();
    void GetCurrectAppMode();
    void SetAppModeTable();
    void UpdateAcquisitionControls();
    void SetupHomeAndCorrectPageLayoutAndStyle();
    void SetupAcquirePageLayoutAndStyle();
    int CheckExpMode();
    bool HasManualAcquisitionMode(QString& errorMessage);

signals:
    // init
    void DetInitSignal(QString);
    void XRayInitSignal(QString);
    void MotorInitSignal(QString);
    void InitCompleteSignal();
    void XRayMonitorStopSignal();
    void XRayDestroySignal();
    void DetDestroySignal();
    void MotorDestroySignal();
    void MotorPulseStopSignal();

    // application and correct 
    void CheckTmplValiditySignal();
    void DetGenerateOffsetTmplSignal();
    void DetGenerateDefectTmplSignal(QString ini);
    void DetGenerateGainTmplSignal(QString ini);
    void DetGenerateSingleGainTmplSignal(QString ini);

    // motor control 
    void MotorRotateSignal(int);
    void MotorRotateSignal(double);
    void MotorTranslateSignal(int);

    // xray control
    void XRayWarmUpSignal();
    void XRayAbortSignal();

    // acquisition signal
    void SignalAcqSignal(int v, int c, int exp_time, int frames, int tmpl_checked);
    void ContinousAcqSignal(int v, int c, int exp_time, int frames, int projs, int tmpl_checked);

public slots:
    void btnScram_clicked();
    void ShowMessage(int type, QString msg);
    void SetImageOnMainwindow(ushort* data, int w, int h, int bytes);
    // init
    void btnGetWorkDir_clicked();
    void btnInit_clicked();
    void CheckDetInitStatus(int);
    void CheckXRayInitStatus(int);
    void CheckMotorInitStatus(int);
    void CheckInitStatus();

    // application mode and correction
    void btnModeActivate_clicked();
    void tabWidget_changed(int); // when change to correct page, check template validity
    void TmplValidity_changed(int*);
    void btnGetCorrectFile_clicked();
    void btnGenerateOffset_clicked();
    void btnGenerateDefect_clicked();
    void btnGenerateGain_clicked();
    void btnGenerateSingleGain_clicked();
    void TmplGenerationStage_updated(int type, QString msg);
    void TmplGenerationExpTime_updated(int type, QString msg);
    void TmplGenerationFrameNumber_updated(int type, QString msg);
    void TmplGeneration_completed(int type, int ret);

    // motor control 
    void btnRotate_pressed();
    void btnMoveIn_pressed();
    void btnMoveOut_pressed();
    void btnRotate_released();
    void btnMoveIn_released();
    void btnMoveOut_released();

    //xray control
    void TubeStatus_changed(int status, double v, double c);
    void btnXRayWarm_clicked();
    bool HasActiveAppMode(QString& errorMessage);

    // acquisition control
    void btnSingleAcq_clicked();
    void btnContinousAcq_clicked();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void RefreshAcquisitionPreview();

    Ui::HDCBCTClass *ui;
    QImage acquisitionPreviewImage;
    
    QString workdir = "";
    WorkdirManager* workdir_manager = nullptr;
    int active_appmode_row = -1;

    Detector* det = nullptr;
    Motor* motor = nullptr;
    XRay* xsource = nullptr;
    int init_completed = 0;

    QLabel* tmpl_validity[4];
    QLineEdit* tmpl_stage[3];
    QLineEdit* tmpl_exp_time[3];
    QLineEdit* tmpl_frame_number[3];

    QPalette status_on;
    QPalette status_run;
    QPalette status_off;
    int last_ui_tube_status = -1;
};
