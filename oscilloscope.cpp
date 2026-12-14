
#include <QDebug>
#include <QMessageBox>
#include <QThread>
#include <cmath>

#include "oscilloscope.h"
Oscilloscope::Oscilloscope(QObject* parent)
	: QObject(parent)
	, SubThread()
{}

Oscilloscope::~Oscilloscope()
{
	if (usb)
		Destroy();
}


QStringList Oscilloscope::GetEnableCommPort()
{
	QStringList CommPortList;

	for (const QSerialPortInfo& info : QSerialPortInfo::availablePorts())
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


void Oscilloscope::Initialize(QString portname,
	int baudrate,
	char parity,
	char databit,
	char stopbit)
{
	if (!usb)
	{
		usb = new QSerialPort;
		//connect(usb, SIGNAL(readyRead()), this, SLOT(Read()));
	}
	if (usb->isOpen())
	{
		usb->clear();
		usb->close();
	}

	usb->setPortName(portname);
	if (!usb->open(QIODevice::ReadWrite)) {
		qDebug() << "Failed to open serial port";
	}
	
	
	if (!usb->setBaudRate(baudrate)) {
		qDebug() << "Failed to set baud rate";
		Destroy();
	}
	

	QSerialPort::Parity qtParity;
	switch (parity) {
	case 0:
		qtParity = QSerialPort::NoParity;
		break;
	case 1:
		qtParity = QSerialPort::OddParity;
		break;
	case 2:
		qtParity = QSerialPort::EvenParity;
		break;
	case 3:
		qtParity = QSerialPort::MarkParity;
		break;
	default:
		qtParity = QSerialPort::NoParity;
		break;
	}

	if (!usb->setParity(qtParity)) {
		qDebug() << "Failed to set parity";
		Destroy();
	}

	QSerialPort::DataBits qtDataBits;
	switch (databit) {
	case 5:
		qtDataBits = QSerialPort::Data5;
		break;
	case 6:
		qtDataBits = QSerialPort::Data6;
		break;
	case 7:
		qtDataBits = QSerialPort::Data7;
		break;
	case 8:
		qtDataBits = QSerialPort::Data8;
		break;
	default:
		qtDataBits = QSerialPort::Data8;
		break;
	}

	if (!usb->setDataBits(qtDataBits)) {
		qDebug() << "Failed to set data bits";
		Destroy();
	}
	
	QSerialPort::StopBits qtStopBits;
	switch (stopbit) {
	case 1:
		qtStopBits = QSerialPort::OneStop;
		break;
	case 2:
		qtStopBits = QSerialPort::TwoStop;
		break;
	case 3:
		qtStopBits = QSerialPort::OneAndHalfStop;
		break;
	default:
		qtStopBits = QSerialPort::OneStop;
		break;
	}

	if (!usb->setStopBits(qtStopBits)) {
		qDebug() << "Failed to set stop bits";
		Destroy();
	}
	usb->setFlowControl(QSerialPort::NoFlowControl);	
}

void Oscilloscope::Destroy()
{
	if (usb)
	{
		usb->clear();
		usb->close();
		delete usb;
		usb = nullptr;
	}
}

void Oscilloscope::Write(const QString& cmd)
{
	if (!usb)
	{
		qDebug() << "Serial port is not initialized";
		return;
	}

	QString sendstr = cmd + "\n";
	qDebug() << "Send: " << sendstr;
	usb->write(sendstr.toStdString().c_str());
}


QString Oscilloscope::Read()
{
	if (!usb)
	{
		qDebug() << "Serial port is not initialized";
		return QString();
	}

	if (!usb->waitForReadyRead(2000)) {
		qDebug() << "Timeout waiting for data to read";
		return QString();
	}

	QString ret = usb->readAll();
	qDebug() << "Return: " << ret;

	// TODO ÐÞ¸Ä×Ö·û´®½âÎö
	auto first_space = ret.indexOf(" ");
	auto size = ret.size();
	return ret.mid(first_space + 1, size - first_space - 1);
}

void Oscilloscope::MoveToThread()
{
	this->moveToThread(&subthread);
}