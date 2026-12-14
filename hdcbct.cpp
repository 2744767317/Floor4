#include "hdcbct.h"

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
    SetupHomeAndCorrectPageLayoutAndStyle();
    SetupAcquirePageLayoutAndStyle();
    ui->tabWidget->setCurrentIndex(0);
	// Initialize Acquire-page targets without sending commands to the source.
	ui->sbTubeV->setRange(60, 90);
	ui->sbTubeV->setValue(60);
	ui->sbTubeV->setToolTip("Default target voltage: 60 kV.");
	ui->sbExpTime->setValue(500);
	ui->sbTubeC->setRange(40, 50);
	ui->sbTubeC->setSingleStep(10);
	ui->sbTubeC->setValue(50);
	ui->sbTubeC->setToolTip("Default target current: 50 uA.");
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
    ui->groupBox_5->setTitle("1. Offset template");
    ui->groupBox_6->setTitle("3. Gain template");
    ui->groupBox_7->setTitle("2. Defect template");
    ui->groupBox_8->setTitle("4. Single gain template");
    ui->label_2->setText("Work directory");
    ui->label_6->setText("Correction file");
    ui->btnGetWorkdir->setText("Browse...");
    ui->btnGetCorrectFile->setText("Browse...");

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

    QVBoxLayout* correctionLayout = new QVBoxLayout(ui->tabCorrect);
    correctionLayout->setContentsMargins(18, 18, 18, 18);
    correctionLayout->setSpacing(14);
    correctionLayout->addWidget(ui->layoutWidget_9);

    QGridLayout* templateGrid = new QGridLayout();
    templateGrid->setContentsMargins(0, 0, 0, 0);
    templateGrid->setHorizontalSpacing(14);
    templateGrid->setVerticalSpacing(14);
    templateGrid->addWidget(ui->groupBox_5, 0, 0);
    templateGrid->addWidget(ui->groupBox_7, 0, 1);
    templateGrid->addWidget(ui->groupBox_6, 1, 0);
    templateGrid->addWidget(ui->groupBox_8, 1, 1);
    templateGrid->setColumnStretch(0, 1);
    templateGrid->setColumnStretch(1, 1);
    templateGrid->setRowStretch(0, 1);
    templateGrid->setRowStretch(1, 1);
    correctionLayout->addLayout(templateGrid, 1);

    QHBoxLayout* correctionFileLayout = qobject_cast<QHBoxLayout*>(ui->layoutWidget_9->layout());
    if (correctionFileLayout)
    {
        correctionFileLayout->setContentsMargins(0, 0, 0, 0);
        correctionFileLayout->setSpacing(10);
    }
    ui->leCorrectIni->setMinimumWidth(160);
    ui->leCorrectIni->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ui->btnGetCorrectFile->setMinimumWidth(110);

    const QList<QGroupBox*> templateCards = { ui->groupBox_5, ui->groupBox_6, ui->groupBox_7, ui->groupBox_8 };
    for (QGroupBox* card : templateCards)
    {
        card->setMinimumSize(360, 220);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        if (auto* form = qobject_cast<QFormLayout*>(card->layout()))
        {
            form->setContentsMargins(16, 26, 16, 14);
            form->setHorizontalSpacing(14);
            form->setVerticalSpacing(10);
            form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
            if (QPushButton* generateButton = card->findChild<QPushButton*>())
                form->setAlignment(generateButton, Qt::AlignRight | Qt::AlignVCenter);
        }
    }

    const QList<QPushButton*> correctionButtons = {
        ui->btnGenerateOffset, ui->btnGenerateDefect, ui->btnGenerateGain, ui->btnGenerateSingleGain
    };
    for (QPushButton* button : correctionButtons)
    {
        button->setMinimumWidth(140);
        button->setMaximumWidth(190);
        button->setDefault(false);
    }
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
        QWidget#tabAcquire QRadioButton {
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
    ui->groupBox_13->setTitle("Detector correction");
    ui->label_30->setText("Exposure time");
    ui->label_28->setText("Frames per run");
    ui->label_29->setText("Projection count");
    ui->btnContinousAcq->setText("Continuous Acquire");
    ui->btnScram->setText("Stop acquisition");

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

    ui->groupBox_9->setMinimumHeight(220);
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
    previewLayout->addWidget(ui->lbAcqImg, 1);
    ui->lbAcqImg->setMinimumSize(0, 0);
    ui->lbAcqImg->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    ui->lbAcqImg->setAlignment(Qt::AlignCenter);
    ui->lbAcqImg->setWordWrap(true);
    ui->lbAcqImg->setText("No image yet\nA detector frame will appear here after acquisition.");
    ui->lbAcqImg->setToolTip("Live preview of the most recently received detector frame.");
    ui->lbAcqImg->installEventFilter(this);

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
    if (!data || w <= 0 || h <= 0 || bytes != static_cast<int>(sizeof(ushort)))
        return;

    const qint64 pixelCount64 = static_cast<qint64>(w) * h;
    if (pixelCount64 > std::numeric_limits<int>::max())
        return;

    const int pixelCount = static_cast<int>(pixelCount64);

    // Estimate the display range from the central half of the detector image.
    // Percentiles suppress isolated hot/dead pixels while the whole image is
    // still rendered with a single, stable window.
    const int xBegin = w / 4;
    const int xEnd = w - xBegin;
    const int yBegin = h / 4;
    const int yEnd = h - yBegin;
    std::vector<std::uint32_t> histogram(65536, 0);
    const std::uint64_t roiPixelCount = static_cast<std::uint64_t>(xEnd - xBegin) * (yEnd - yBegin);

    for (int y = yBegin; y < yEnd; ++y)
    {
        const int rowOffset = y * w;
        for (int x = xBegin; x < xEnd; ++x)
            ++histogram[data[rowOffset + x]];
    }

    const std::uint64_t lowRank = (roiPixelCount - 1) / 100;
    const std::uint64_t highRank = ((roiPixelCount - 1) * 99) / 100;
    std::uint64_t cumulative = 0;
    int windowLow = 0;
    int windowHigh = 65535;
    bool foundLow = false;
    for (int value = 0; value < static_cast<int>(histogram.size()); ++value)
    {
        cumulative += histogram[value];
        if (!foundLow && cumulative > lowRank)
        {
            windowLow = value;
            foundLow = true;
        }
        if (cumulative > highRank)
        {
            windowHigh = value;
            break;
        }
    }

    // A nearly uniform center region has no useful percentile window. Fall
    // back to the full image range, and handle a completely flat image safely.
    if (!foundLow || windowHigh <= windowLow)
    {
        const auto bounds = std::minmax_element(data, data + pixelCount);
        windowLow = *bounds.first;
        windowHigh = *bounds.second;
    }

    QImage previewImage(h, w, QImage::Format_Grayscale8);
    if (previewImage.isNull())
        return;

    const double scale = windowHigh > windowLow ? 255.0 / (windowHigh - windowLow) : 0.0;
    for (int sourceY = 0; sourceY < h; ++sourceY)
    {
        const int sourceRowOffset = sourceY * w;
        for (int sourceX = 0; sourceX < w; ++sourceX)
        {
            uchar gray = 127;
            if (windowHigh > windowLow)
            {
                const int value = std::max(windowLow, std::min(static_cast<int>(data[sourceRowOffset + sourceX]), windowHigh));
                gray = static_cast<uchar>((value - windowLow) * scale + 0.5);
            }

            // Match SaveRawImageTask: the SDK callback axes are transposed
            // when written to MHD/RAW, so transpose the preview as well.
            previewImage.scanLine(sourceX)[sourceY] = gray;
        }
    }

    acquisitionPreviewImage = std::move(previewImage);
    RefreshAcquisitionPreview();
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

	const int configuredMaximum = 999;
	int minimum = 1;
	int maximum = configuredMaximum;
	int step = 1;
	QString toolTip;

	if (det && det->instance && workdir_manager &&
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
    connect(ui->btnGetCorrectFile, SIGNAL(clicked()), this, SLOT(btnGetCorrectFile_clicked()), Qt::UniqueConnection);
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
    connect(this, SIGNAL(ContinousAcqSignal(int, int, int, int, int, int)), det, SLOT(ContinousAcq(int, int, int, int, int, int)), Qt::UniqueConnection);
    connect(det, SIGNAL(SetImageOnMainwindowSignal(ushort*, int, int, int)), this, SLOT(SetImageOnMainwindow(ushort*, int, int, int)), Qt::UniqueConnection);
    connect(ui->btnScram, SIGNAL(clicked()), this, SLOT(btnScram_clicked()), Qt::UniqueConnection);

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
            this->tmpl_validity[i]->setText("absence");
            break;
        case Enm_CaliDataState_Valid:
            this->tmpl_validity[i]->setText("valid");
            break;
        default:
            this->tmpl_validity[i]->setText("invalid");
            break;
        }
    }
}


void HDCBCT::btnGetCorrectFile_clicked()
{
    auto correct_ini = QFileDialog::getOpenFileName(
        this, QString("Select Correction ini file"), "", "*.ini"
    );

    if (correct_ini.isEmpty())
        return;
    ui->leCorrectIni->setText(correct_ini);

    connect(ui->btnGenerateOffset, SIGNAL(clicked()), this, SLOT(btnGenerateOffset_clicked()));
    connect(this, SIGNAL(DetGenerateOffsetTmplSignal()), det, SLOT(GenerateOffsetTmpl()));
    connect(ui->btnGenerateDefect, SIGNAL(clicked()), this, SLOT(btnGenerateDefect_clicked()));
    connect(this, SIGNAL(DetGenerateDefectTmplSignal(QString)), det, SLOT(GenerateDefectTmpl(QString)));
    connect(ui->btnGenerateGain, SIGNAL(clicked()), this, SLOT(btnGenerateGain_clicked()), Qt::UniqueConnection);
    connect(this, SIGNAL(DetGenerateGainTmplSignal(QString)), det, SLOT(GenerateGainTmpl(QString)), Qt::UniqueConnection);
    connect(ui->btnGenerateSingleGain, SIGNAL(clicked()), this, SLOT(btnGenerateSingleGain_clicked()));
    connect(this, SIGNAL(DetGenerateSingleGainTmplSignal(QString)), det, SLOT(GenerateSingleGainTmpl(QString)));
    connect(det, SIGNAL(TmplGenerationStageUpdateSignal(int, QString)), this, SLOT(TmplGenerationStage_updated(int, QString)), Qt::UniqueConnection);
    connect(det, SIGNAL(TmplGenerationExpTimeUpdateSignal(int, QString)), this, SLOT(TmplGenerationExpTime_updated(int, QString)), Qt::UniqueConnection);
    connect(det, SIGNAL(TmplGenerationFrameNumberUpdateSignal(int, QString)), this, SLOT(TmplGenerationFrameNumber_updated(int, QString)), Qt::UniqueConnection);
    connect(det, SIGNAL(TmplGeneratedSignal(int, int)), this, SLOT(TmplGeneration_completed(int, int)), Qt::UniqueConnection);
}


void HDCBCT::btnGenerateOffset_clicked()
{
    if (!det->instance) return;
    if (!xsource->initialized) return;
    if (CheckExpMode()) return;

    this->tmpl_validity[0]->setText("generating");
    emit DetGenerateOffsetTmplSignal();
}


void HDCBCT::btnGenerateDefect_clicked()
{
    if (!det->instance) return;
    if (!xsource->initialized) return;
    if (CheckExpMode()) return;

    this->tmpl_validity[1]->setText("generating");
    emit DetGenerateDefectTmplSignal(ui->leCorrectIni->text());
}


void HDCBCT::btnGenerateGain_clicked()
{
    if (!det->instance) return;
    if (!xsource->initialized) return;
    if (CheckExpMode()) return;

    this->tmpl_validity[2]->setText("generating");
    emit DetGenerateGainTmplSignal(ui->leCorrectIni->text());
}


void HDCBCT::btnGenerateSingleGain_clicked()
{
    if (!det->instance) return;
    if (!xsource->initialized) return;
    if (CheckExpMode()) return;

    this->tmpl_validity[3]->setText("generating");
    emit DetGenerateSingleGainTmplSignal(ui->leCorrectIni->text());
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
    if (ret)
        this->tmpl_validity[type]->setText("failed");
    else
        this->tmpl_validity[type]->setText("generated");
}


void HDCBCT::btnSingleAcq_clicked()
{
	const int frames = ui->sbFrames->value();
	const int v = ui->sbTubeV->value();
	const int c = ui->sbTubeC->value();
	const int exp_time = ui->sbExpTime->value();
	qInfo("[APP][ACQ] Single Acquire clicked: detector-ready=%d active-mode-row=%d frames=%d target=%d kV/%d uA exposure=%d ms",
		det && det->instance, active_appmode_row, frames, v, c, exp_time);
    if (!det || !det->instance)
    {
        ShowMessage(2, "Initialize and connect the detector before starting single acquisition.");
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

    const int appmode = det->GetAppMode();
	const QString activeSubset = active_appmode_row >= 0 && workdir_manager &&
		active_appmode_row < static_cast<int>(workdir_manager->appmode_info.size())
		? workdir_manager->appmode_info[active_appmode_row].subset : QString("(unconfirmed)");
	qInfo("[APP][ACQ] Single acquisition request: mode='%s' AppMode=%d frames=%d target=%d kV/%d uA exposure=%d ms",
		qPrintable(activeSubset), appmode, frames, v, c, exp_time);
    if (appmode == 3)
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
	if (v <= 0)
		missingParameters << "Target Voltage must be positive";
	if (c <= 0)
		missingParameters << "Target Current must be positive";
	else if (c != 40 && c != 50)
		missingParameters << "Target Current must be 40 or 50 uA in the approved test window";
	if (exp_time <= 0)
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
	const auto& activeMode = workdir_manager->appmode_info[active_appmode_row];
	const QString confirmText = QString("This will request detector acquisition and X-ray output.\n\nSubset: %1\nAppMode / ExpMode: %2 / %3\nFrames (and possible X-ray pulses): %4\nTarget: %5 kV / %6 uA\nExposure window: %7 ms\n\nContinue only if these settings and the source state have been confirmed under your approved procedure.")
		.arg(activeMode.subset).arg(activeMode.AppMode).arg(activeMode.ExpMode).arg(frames)
		.arg(v).arg(c).arg(exp_time);
	if (QMessageBox::question(this, "Confirm X-ray acquisition", confirmText,
		QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
	{
		qInfo("[APP][ACQ] Operator cancelled single acquisition at the pre-exposure confirmation");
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
    qInfo("[APP][ACQ] Continuous acquisition parameters: mode='%s' frames=%d projections=%d target=%d kV/%d uA exposure=%d ms",
		qPrintable(workdir_manager->appmode_info[active_appmode_row].subset), frames, projs, v, c, exp_time);
	QStringList missingParameters;
	if (v <= 0)
		missingParameters << "Target Voltage must be positive";
	if (c <= 0)
		missingParameters << "Target Current must be positive";
	else if (c != 40 && c != 50)
		missingParameters << "Target Current must be 40 or 50 uA in the approved test window";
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
