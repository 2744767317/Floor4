#ifndef imgproess_src
#define imgproess_src

#include "imgprocess.h"
#include "displaytransform.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>
#include <QImage>
#include <QFileInfo>
#include <QDateTime>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QtEndian>

namespace cv
{
	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		Binary2Image(PixelType* pointer, itk::SizeValueType size[D],
			const itk::SpacePrecisionType spacing[D], bool manageMemory)
	{
		using ImageType = itk::Image<PixelType, D>;

		using ImportFilterType = itk::ImportImageFilter<PixelType, D>;
		auto importFilter = ImportFilterType::New();

		ImportFilterType::SizeType ssize;
		for (int i = 0; i < D; i++)
			ssize[i] = size[i];
		ImportFilterType::IndexType start;
		start.Fill(0);
		ImportFilterType::RegionType region;
		region.SetIndex(start);
		region.SetSize(ssize);
		importFilter->SetRegion(region);
		importFilter->SetSpacing(spacing);

		itk::SizeValueType size_prod{ 1 };
		for (int i = 0; i < D; i++)
			size_prod *= size[i];
		importFilter->SetImportPointer(pointer, size_prod, manageMemory);
		importFilter->Update();
		return importFilter->GetOutput();
	}


	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		ReadBinaryImage(const std::string& path, itk::SizeValueType size[D],
			const itk::SpacePrecisionType spacing[D])
	{
		using ImageType = itk::Image<PixelType, D>;

		auto rawIO = itk::RawImageIO<PixelType, D>::New();
		rawIO->SetFileTypeToBinary();
		rawIO->SetByteOrderToLittleEndian();
		rawIO->SetNumberOfComponents(1);
		rawIO->SetFileDimensionality(D);
		for (int i = 0; i < D; i++)
			rawIO->SetDimensions(i, size[i]);
		for (int i = 0; i < D; i++)
			rawIO->SetSpacing(i, spacing[i]);

		auto reader = itk::ImageFileReader<ImageType>::New();
		reader->SetImageIO(rawIO);
		reader->SetFileName(path);
		reader->Update();
		return reader->GetOutput();
	}

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		ReadMhdImage(const std::string& path)
	{
		using ImageType = itk::Image<PixelType, D>;
		auto reader = itk::ImageFileReader<ImageType>::New();
		reader->SetImageIO(itk::MetaImageIO::New());
		reader->SetFileName(path);
		reader->Update();
		return reader->GetOutput();
	}

	template<typename PixelType, DimType D = 2>
	itk::SmartPointer<itk::Image<PixelType, 3>>
		ReadMhdSeriesImage(const std::string& path)
	{
		using ImageType = itk::Image<PixelType, D>;
		// read mhd files from a directory
		FileTool filesys(path.c_str());
		std::vector<std::string> file_names = filesys.ListFiles("*.mhd");
		auto reader = itk::ImageSeriesReader<ImageType>::New();
		reader->SetImageIO(itk::MetaImageIO::New());
		reader->SetFileNames(file_names);
		reader->Update();
		return reader->GetOutput();
	}

	template<typename PixelType, DimType D>
	void WriteImage(itk::SmartPointer<itk::Image<PixelType, D>> image, const std::string& path)
	{
		using ImageType = itk::Image<PixelType, D>;
		auto writer = itk::ImageFileWriter<ImageType>::New();
		auto io = itk::MetaImageIO::New();
		io->SetMetaDataDictionary(image->GetMetaDataDictionary());
		writer->SetFileName(path);
		writer->SetImageIO(io);
		writer->SetInput(image);
		writer->Update();
	}

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		Crop(itk::SmartPointer<itk::Image<PixelType, D>>image, itk::Size<D> upper, itk::Size<D> lower)
	{
		using ImageType = itk::Image<PixelType, D>;
		auto crop = itk::CropImageFilter<ImageType, ImageType>::New();
		crop->SetUpperBoundaryCropSize(upper);
		crop->SetLowerBoundaryCropSize(lower);
		crop->SetInput(image);
		crop->Update();
		return crop->GetOutput();
	}

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, 3>>
		StackAlongZ(std::vector<itk::SmartPointer<itk::Image<PixelType, D>>> images)
	{
		using ImageType = itk::Image<PixelType, D>;
		itk::FixedArray<unsigned int, 3> layout;
		layout[0] = 1;
		layout[1] = 1;
		layout[2] = 0;

		using TileImageType = itk::Image<PixelType, 3>;
		auto cat_img = TileImageType::New();
		auto tile = itk::TileImageFilter<ImageType, TileImageType>::New();
		tile->SetLayout(layout);
		tile->SetDefaultPixelValue(0);
		for (int i = 0; i < images.size(); i++)
			tile->SetInput(i, images[i]);
		tile->Update();
		return tile->GetOutput();
	}

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::StatisticsImageFilter<itk::Image<PixelType, D>>>
		CalculateStatistics(itk::SmartPointer<itk::Image<PixelType, D>> image)
	{
		using ImageType = itk::Image<PixelType, D>;
		using CalculatorType = itk::StatisticsImageFilter<ImageType>;
		auto calculator = CalculatorType::New();
		calculator->SetInput(image);
		calculator->Update();
		return calculator;
	}

	template<typename ImageType1, typename ImageType2>
	itk::SmartPointer<ImageType2> Cast(itk::SmartPointer<ImageType1> image)
	{
		using CastType = itk::CastImageFilter<ImageType1, ImageType2>;
		auto cast = CastType::New();
		cast->SetInput(image);
		cast->Update();
		return cast->GetOutput();
	}

	template<typename PixelType, DimType D>
	itk::SmartPointer< itk::Image<PixelType, D>>
		PermuteAxis(itk::SmartPointer<itk::Image<PixelType, D>> image, itk::FixedArray<unsigned int, D> order)
	{
		using ImageType = itk::Image<PixelType, D>;
		using PermuteType = itk::PermuteAxesImageFilter<ImageType>;
		auto permute = PermuteType::New();
		permute->SetInput(image);
		permute->SetOrder(order);
		permute->Update();
		return permute->GetOutput();
	}

	template <typename PixelType, DimType D>
	itk::SmartPointer< itk::Image<PixelType, D>>
		Flip(itk::SmartPointer<itk::Image<PixelType, D>> image, itk::FixedArray<unsigned int, D> axes)
	{
		using ImageType = itk::Image<PixelType, D>;
		using FlipType = itk::FlipImageFilter<ImageType>;
		auto flip = FlipType::New();
		flip->SetInput(image);
		flip->SetFlipAxes(axes);
		flip->Update();
		return flip->GetOutput();
	}

	template<typename ValueType>
	ValueType GetMetaData(itk::MetaDataDictionary& dict, const std::string& key)
	{
		itk::MetaDataObjectBase::Pointer obj = dict[key];
		itk::MetaDataObject<ValueType>::Pointer val = dynamic_cast<itk::MetaDataObject<ValueType>*>(obj.GetPointer());
		return val->GetMetaDataObjectValue();
	}

	template<typename ValueType>
	ValueType PopMetaData(itk::MetaDataDictionary& dict, const std::string& key)
	{
		itk::MetaDataObjectBase::Pointer obj = dict[key];
		itk::MetaDataObject<ValueType>::Pointer val = dynamic_cast<itk::MetaDataObject<ValueType>*>(obj.GetPointer());
		auto v = val->GetMetaDataObjectValue();
		dict.Erase(key);
		return v;
	}


	template<typename ValueType>
	void SetMetaData(itk::MetaDataDictionary& dict, const std::string& key, const ValueType& val)
	{
		itk::EncapsulateMetaData<ValueType>(dict, key, val);
	}


	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<float, D>>
		CalculateMeanImage(std::vector<itk::SmartPointer<itk::Image<PixelType, D>>>& images)
	{
		using ImageType = itk::Image<PixelType, D>;
		using MeanImageType = itk::Image<float, D>;
		MeanImageType::Pointer ret = MeanImageType::New();
		MeanImageType::IndexType start;
		start[0] = 0; start[1] = 0;
		MeanImageType::SizeType size;
		ImageType::SizeType raw_size = images[0]->GetLargestPossibleRegion().GetSize();
		size[0] = raw_size[0]; size[1] = raw_size[1];
		MeanImageType::RegionType region;
		region.SetSize(size);
		region.SetIndex(start);
		ret->SetRegions(region);
		ret->Allocate();
		ret->SetMetaDataDictionary(images[0]->GetMetaDataDictionary());
		ret->SetOrigin(images[0]->GetOrigin());
		ret->SetSpacing(images[0]->GetSpacing());
		ret->SetDirection(images[0]->GetDirection());

		using IteratorType = itk::ImageRegionIterator<ImageType>;
		using MeanIteratorType = itk::ImageRegionIterator<MeanImageType>;
		std::vector<IteratorType> iters;
		for (int i = 0; i < images.size(); i++)
		{
			IteratorType it(images[i], images[i]->GetRequestedRegion());
			it.GoToBegin();
			iters.push_back(it);
		}
		IteratorType mean_it(ret, ret->GetRequestedRegion());
		mean_it.GoToBegin();
		while (!mean_it.IsAtEnd())
		{
			float sum = 0;
			for (IteratorType& it : iters)
			{
				sum += it.Get();
				++it;
			}
			mean_it.Set(sum / iters.size());
			++mean_it;
		}
		return ret;
	}

	template<typename PixelType, DimType D>
	void BeamHardenReduction(itk::SmartPointer<itk::Image<PixelType, D>> image, std::vector<double>& coeffs)
	{
		using ImageType = itk::Image<PixelType, D>;
		using IteratorType = itk::ImageRegionIterator<ImageType>;
		IteratorType it(image, image->GetRequestedRegion());
		it.GoToBegin();
		int degree = coeffs.size() - 1;
		while (!it.IsAtEnd())
		{
			float temp = 0;
			for (int i = 0; i <= degree; i++)
				temp += coeffs[i] * std::pow(it.Value(), degree - i);
			it.Set(temp);
			++it;
		}
	}
}




struct LocalGainCorrectionSummary
{
	qint64 offsetCorrectedPixels = 0;
	qint64 defectCorrectedPixels = 0;
	qint64 correctedPixels = 0;
	qint64 unchangedInvalidPixels = 0;
	qint64 unchangedSaturatedPixels = 0;
};

class LocalGainModel
{
public:
	static std::shared_ptr<const LocalGainModel> LoadBundle(
		const QString& offsetDirectory, const QString& defectDirectory,
		const QString& gainDirectory, QString& error)
	{
		try
		{
			std::shared_ptr<LocalGainModel> model;
			if (!gainDirectory.trimmed().isEmpty())
			{
				model = std::const_pointer_cast<LocalGainModel>(Load(gainDirectory, error));
				if (!model)
					return nullptr;
			}
			else
				model = std::shared_ptr<LocalGainModel>(new LocalGainModel());

			QJsonObject referenceGeometry;
			auto validateGeometry = [&model, &referenceGeometry](const QJsonObject& metadata, const QString& kind)
			{
				const QJsonArray shape = metadata.value("shape_rows_cols").toArray();
				if (shape.size() != 2 || shape[0].toInt() <= 0 || shape[1].toInt() <= 0)
					throw std::runtime_error((kind + " model has invalid shape_rows_cols").toStdString());
				const int rows = shape[0].toInt(), columns = shape[1].toInt();
				if (model->rows == 0)
				{
					model->rows = rows;
					model->columns = columns;
				}
				const QJsonObject geometry = metadata.value("geometry").toObject();
				if (referenceGeometry.isEmpty())
					referenceGeometry = geometry;
				for (const QString& key : { QStringLiteral("DimSize"), QStringLiteral("ElementSpacing"),
					QStringLiteral("TransformMatrix"), QStringLiteral("Offset"), QStringLiteral("CenterOfRotation"),
					QStringLiteral("AppMode"), QStringLiteral("ExpMode") })
					if (referenceGeometry.value(key).toString() != geometry.value(key).toString())
						throw std::runtime_error((kind + " model geometry differs from the other selected local models").toStdString());
				if (model->rows != rows || model->columns != columns ||
					geometry.value("AppMode").toString() != "Tomo" ||
					geometry.value("ExpMode").toString() != "Tomo_Manual" ||
					geometry.value("DimSize").toString() !=
					QString("%1 %2").arg(model->columns).arg(model->rows))
					throw std::runtime_error((kind + " model geometry does not match the active local profile").toStdString());
			};
			auto readMetadata = [](const QString& directory, const QString& kind)
			{
				QFile file(QDir(directory).filePath("metadata.json"));
				if (!file.open(QIODevice::ReadOnly))
					throw std::runtime_error(("Cannot open " + kind + " metadata.json").toStdString());
				QJsonParseError parseError{};
				const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
				if (parseError.error != QJsonParseError::NoError || !document.isObject())
					throw std::runtime_error((kind + " metadata.json is invalid").toStdString());
				return document.object();
			};
			if (!gainDirectory.trimmed().isEmpty())
				referenceGeometry = readMetadata(gainDirectory, "Gain").value("geometry").toObject();
		auto validateHash = [&readMetadata](const QString& directory, const QJsonObject& metadata,
			const QString& filename, const QString& kind)
		{
			const QString expected = metadata.value("sha256").toObject().value(filename).toString();
			if (expected.size() != 64)
				throw std::runtime_error((kind + " metadata is missing the SHA-256 for " + filename).toStdString());
			QFile file(QDir(directory).filePath(filename));
			if (!file.open(QIODevice::ReadOnly))
				throw std::runtime_error(("Cannot read " + kind + " array " + filename).toStdString());
			const QString actual = QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
			if (actual.compare(expected, Qt::CaseInsensitive) != 0)
				throw std::runtime_error((kind + " array SHA-256 mismatch for " + filename).toStdString());
		};
			if (!offsetDirectory.trimmed().isEmpty())
			{
				const auto metadata = readMetadata(offsetDirectory, "Offset");
				if (metadata.value("schema_version").toInt() != 1 ||
					metadata.value("algorithm").toString() != "per-pixel_dark_residual_v1")
					throw std::runtime_error("Unsupported local Offset schema or algorithm");
				validateGeometry(metadata, "Offset");
				validateHash(offsetDirectory, metadata, "offset_residual.npy", "Offset");
				const qint64 count = static_cast<qint64>(model->rows) * model->columns;
				model->offsetResidual.resize(static_cast<size_t>(count));
				QVector<int> shape; QString descriptor;
				if (!ReadNpyArray(QDir(offsetDirectory).filePath("offset_residual.npy"), "<f4", shape, descriptor,
					model->offsetResidual.data(), count, count * sizeof(float), error) ||
					shape != QVector<int>{ model->rows, model->columns })
					throw std::runtime_error(error.isEmpty() ? "Offset array shape mismatch" : error.toStdString());
				model->offsetReference = metadata.value("reference_level").toDouble(0.0);
				if (!std::isfinite(model->offsetReference))
					throw std::runtime_error("Offset reference_level is invalid");
				model->offsetDirectory = QFileInfo(offsetDirectory).absoluteFilePath();
			}
			if (!defectDirectory.trimmed().isEmpty())
			{
				const auto metadata = readMetadata(defectDirectory, "Defect");
				if (metadata.value("schema_version").toInt() != 1 ||
					metadata.value("algorithm").toString() != "persistent_spatial_outlier_mask_v1")
					throw std::runtime_error("Unsupported local Defect schema or algorithm");
				if (!metadata.value("review_approved").toBool(false))
					throw std::runtime_error("Local Defect candidate has not been reviewed and approved in Acquire; inspect defect_mask.pgm first.");
				validateGeometry(metadata, "Defect");
				validateHash(defectDirectory, metadata, "defect_mask.npy", "Defect");
				const qint64 count = static_cast<qint64>(model->rows) * model->columns;
				model->defectMask.resize(static_cast<size_t>(count));
				QVector<int> shape; QString descriptor;
				if (!ReadNpyArray(QDir(defectDirectory).filePath("defect_mask.npy"), "|b1", shape, descriptor,
					model->defectMask.data(), count, count, error) ||
					shape != QVector<int>{ model->rows, model->columns })
					throw std::runtime_error(error.isEmpty() ? "Defect mask shape mismatch" : error.toStdString());
				for (quint8 marked : model->defectMask)
					if (marked > 1) throw std::runtime_error("Defect mask contains invalid boolean values");
				model->defectDirectory = QFileInfo(defectDirectory).absoluteFilePath();
			}
			if (model->rows <= 0 || (model->offsetResidual.empty() && model->defectMask.empty() && model->levels <= 0))
				throw std::runtime_error("No local correction model was selected");
			if (model->levels > 0 && (!model->offsetResidual.empty() || !model->defectMask.empty()))
			{
				QFile gainMetadataFile(QDir(model->gainDirectory).filePath("metadata.json"));
				if (!gainMetadataFile.open(QIODevice::ReadOnly))
					throw std::runtime_error("Cannot verify Gain training correction provenance");
				QJsonParseError gainJsonError{};
				const auto gainDocument = QJsonDocument::fromJson(gainMetadataFile.readAll(), &gainJsonError);
				const QJsonObject training = gainDocument.object().value("training_corrections").toObject();
				if (gainJsonError.error != QJsonParseError::NoError || training.isEmpty())
					throw std::runtime_error("This Gain model was not fitted with the selected local Offset/Defect chain. Refit Gain after Offset/Defect are frozen before combining them.");
				if (!model->offsetResidual.empty() && training.value("offset_model_directory").toString() != model->offsetDirectory)
					throw std::runtime_error("Selected Offset differs from the Offset used to fit Gain; refit Gain for this model set.");
				if (!model->defectMask.empty() && training.value("defect_model_directory").toString() != model->defectDirectory)
					throw std::runtime_error("Selected Defect differs from the Defect used to fit Gain; refit Gain for this model set.");
			}
			model->directory = model->gainDirectory;
			return model;
		}
		catch (const std::exception& exception)
		{
			error = QString::fromLocal8Bit(exception.what());
			return nullptr;
		}
	}

	static std::shared_ptr<const LocalGainModel> Load(const QString& directory, QString& error)
	{
		try
		{
			auto model = std::shared_ptr<LocalGainModel>(new LocalGainModel());
			model->directory = QFileInfo(directory).absoluteFilePath();
			model->gainDirectory = model->directory;

			QFile metadataFile(QDir(directory).filePath("metadata.json"));
			if (!metadataFile.open(QIODevice::ReadOnly))
				throw std::runtime_error("Cannot open Gain metadata.json");
			QJsonParseError jsonError{};
			const QJsonDocument document = QJsonDocument::fromJson(metadataFile.readAll(), &jsonError);
			if (jsonError.error != QJsonParseError::NoError || !document.isObject())
				throw std::runtime_error("Gain metadata.json is invalid");
			const QJsonObject metadata = document.object();
			if (metadata.value("schema_version").toInt() != 1 ||
				metadata.value("algorithm").toString() != "per-pixel_piecewise_linear_flat_field")
				throw std::runtime_error("Unsupported local Gain model schema or algorithm");

			const QJsonArray shape = metadata.value("shape_rows_cols").toArray();
			if (shape.size() != 2 || shape[0].toInt() <= 0 || shape[1].toInt() <= 0)
				throw std::runtime_error("Gain model has an invalid rows/columns shape");
			model->rows = shape[0].toInt();
			model->columns = shape[1].toInt();
			const qint64 pixelCount = static_cast<qint64>(model->rows) * model->columns;
			if (pixelCount <= 0 || pixelCount > std::numeric_limits<int>::max())
				throw std::runtime_error("Gain model dimensions are too large");

			const QJsonObject geometry = metadata.value("geometry").toObject();
			model->appMode = geometry.value("AppMode").toString();
			model->expMode = geometry.value("ExpMode").toString();
			bool voltageOk = false;
			bool currentOk = false;
			model->tubeVoltage = geometry.value("Tube Voltage").toString().toInt(&voltageOk);
			model->tubeCurrent = geometry.value("Tube Current").toString().toInt(&currentOk);
			if (model->appMode != "Tomo" || model->expMode != "Tomo_Manual" ||
				!voltageOk || !currentOk || model->tubeVoltage <= 0 || model->tubeCurrent <= 0 ||
				geometry.value("DimSize").toString() != QString("%1 %2").arg(model->columns).arg(model->rows) ||
				metadata.value("input_element_type").toString() != "MET_FLOAT" ||
				metadata.value("input_dtype").toString() != "float32")
				throw std::runtime_error("Gain model is not compatible with the supported Tomo_Manual float32 profile");

			const QJsonArray means = metadata.value("reference_means").toArray();
			if (means.size() < 2 || means.size() > 64)
				throw std::runtime_error("Gain model has an invalid number of levels");
			model->levels = means.size();
			model->referenceMeans.reserve(static_cast<size_t>(model->levels));
			for (const QJsonValue& value : means)
			{
				const double mean = value.toDouble(std::numeric_limits<double>::quiet_NaN());
				if (!std::isfinite(mean) ||
					(!model->referenceMeans.empty() && mean <= model->referenceMeans.back()))
					throw std::runtime_error("Gain reference means must be finite and strictly increasing");
				model->referenceMeans.push_back(mean);
			}
			model->minimumDelta = metadata.value("min_delta").toDouble(0.0);
			if (!std::isfinite(model->minimumDelta) || model->minimumDelta < 0.0)
				throw std::runtime_error("Gain model min_delta is invalid");
			if (!metadata.value("saturation_value_exclusive").isNull())
			{
				model->saturationValue = metadata.value("saturation_value_exclusive").toDouble(
					std::numeric_limits<double>::quiet_NaN());
				if (!std::isfinite(model->saturationValue))
					throw std::runtime_error("Gain model saturation value is invalid");
				model->hasSaturationValue = true;
			}
			const double validFraction = metadata.value("valid_fraction_in_reference_roi").toDouble(0.0);
			const double requiredFraction = metadata.value("minimum_valid_fraction_in_reference_roi").toDouble(0.90);
			if (!std::isfinite(validFraction) || !std::isfinite(requiredFraction) ||
				validFraction < requiredFraction || requiredFraction <= 0.0 || requiredFraction > 1.0)
				throw std::runtime_error("Gain model does not meet its recorded valid-pixel coverage requirement");

			QVector<int> levelsShape;
			QString levelsDescriptor;
			model->levelImages.resize(static_cast<size_t>(model->levels) * pixelCount);
			if (!ReadNpyArray(QDir(directory).filePath("level_images.npy"), "<f4",
				levelsShape, levelsDescriptor, model->levelImages.data(),
				static_cast<qint64>(model->levels) * pixelCount,
				static_cast<qint64>(model->levels) * pixelCount * sizeof(float), error))
				throw std::runtime_error(error.toStdString());
			if (levelsShape != QVector<int>{ model->levels, model->rows, model->columns })
				throw std::runtime_error("level_images.npy shape does not match Gain metadata");

			QVector<int> maskShape;
			QString maskDescriptor;
			model->validMask.resize(static_cast<size_t>(pixelCount));
			if (!ReadNpyArray(QDir(directory).filePath("valid_mask.npy"), "|b1",
				maskShape, maskDescriptor, model->validMask.data(), pixelCount, pixelCount, error))
				throw std::runtime_error(error.toStdString());
			if (maskShape != QVector<int>{ model->rows, model->columns })
				throw std::runtime_error("valid_mask.npy shape does not match Gain metadata");
			for (quint8 valid : model->validMask)
				if (valid > 1)
					throw std::runtime_error("valid_mask.npy contains invalid boolean values");

			return model;
		}
		catch (const std::exception& exception)
		{
			error = QString::fromLocal8Bit(exception.what());
			return nullptr;
		}
	}

	bool MatchesAcquisition(int requestedRows, int requestedColumns, int voltage, int current) const
	{
		return rows == requestedRows && columns == requestedColumns &&
			tubeVoltage == voltage && tubeCurrent == current;
	}

	bool Apply(const ushort* source, std::vector<float>& corrected,
		LocalGainCorrectionSummary& summary, QString& error) const
	{
		const size_t pixelCount = static_cast<size_t>(rows) * columns;
		if (!source || rows <= 0 || columns <= 0 ||
			(!levelImages.empty() && (levelImages.size() != static_cast<size_t>(levels) * pixelCount || validMask.size() != pixelCount)) ||
			(!offsetResidual.empty() && offsetResidual.size() != pixelCount) ||
			(!defectMask.empty() && defectMask.size() != pixelCount))
		{
			error = QStringLiteral("Local correction model arrays are incomplete");
			return false;
		}

		corrected.resize(pixelCount);
		for (size_t pixel = 0; pixel < pixelCount; ++pixel)
		{
			float input = static_cast<float>(source[pixel]);
			if (!offsetResidual.empty())
			{
				input -= offsetResidual[pixel];
				++summary.offsetCorrectedPixels;
			}
			corrected[pixel] = input;
		}
		if (!defectMask.empty())
		{
			const std::vector<float> beforeRepair = corrected;
			for (int row = 0; row < rows; ++row)
				for (int column = 0; column < columns; ++column)
				{
					const size_t pixel = static_cast<size_t>(row) * columns + column;
					if (!defectMask[pixel]) continue;
					float neighbors[8]; int used = 0;
					for (int dy = -1; dy <= 1; ++dy)
						for (int dx = -1; dx <= 1; ++dx)
						{
							if (dx == 0 && dy == 0) continue;
						const int y = row + dy, x = column + dx;
						if (y < 0 || y >= rows || x < 0 || x >= columns) continue;
						const size_t neighbor = static_cast<size_t>(y) * columns + x;
						if (!defectMask[neighbor] && std::isfinite(beforeRepair[neighbor]))
							neighbors[used++] = beforeRepair[neighbor];
						}
					if (used)
					{
						std::sort(neighbors, neighbors + used);
						corrected[pixel] = neighbors[used / 2];
						++summary.defectCorrectedPixels;
					}
				}
		}
		for (size_t pixel = 0; pixel < pixelCount; ++pixel)
		{
			const float input = corrected[pixel];
			float output = input;
			if (levels <= 0)
			{
				corrected[pixel] = output;
				continue;
			}
			if (hasSaturationValue && input >= saturationValue)
			{
				++summary.unchangedSaturatedPixels;
			}
			else if (!validMask[pixel])
			{
				++summary.unchangedInvalidPixels;
			}
			else
			{
				int lower = 0;
				int upper = levels - 1;
				while (lower < upper - 1)
				{
					const int middle = lower + (upper - lower) / 2;
					if (input >= levelImages[static_cast<size_t>(middle) * pixelCount + pixel])
						lower = middle;
					else
						upper = middle;
				}
				const int segment = lower;
				const double left = levelImages[static_cast<size_t>(segment) * pixelCount + pixel];
				const double right = levelImages[static_cast<size_t>(segment + 1) * pixelCount + pixel];
				const double denominator = right - left;
				if (std::isfinite(denominator) && denominator > minimumDelta)
				{
					const double gain = (referenceMeans[segment + 1] - referenceMeans[segment]) / denominator;
					const double offset = referenceMeans[segment + 1] - gain * right;
					const double value = static_cast<double>(input) * gain + offset;
					if (!std::isfinite(value))
					{
						error = QStringLiteral("Local Gain produced a non-finite output value");
						return false;
					}
					output = static_cast<float>(value);
					++summary.correctedPixels;
				}
				else
					++summary.unchangedInvalidPixels;
			}
			corrected[pixel] = output;
		}
		return true;
	}

	QString directory;
	QString offsetDirectory;
	QString defectDirectory;
	QString gainDirectory;
	int rows = 0;
	int columns = 0;
	int levels = 0;
	int tubeVoltage = 0;
	int tubeCurrent = 0;
	QString appMode;
	QString expMode;
	std::vector<float> levelImages;
	std::vector<quint8> validMask;
	std::vector<float> offsetResidual;
	std::vector<quint8> defectMask;
	double offsetReference = 0.0;
	std::vector<double> referenceMeans;
	double minimumDelta = 0.0;
	double saturationValue = 0.0;
	bool hasSaturationValue = false;

private:
	static bool ReadNpyArray(const QString& path, const QString& expectedDescriptor,
		QVector<int>& shape, QString& descriptor, void* destination,
		qint64 elementCount, qint64 payloadBytes, QString& error)
	{
		QFile file(path);
		if (!file.open(QIODevice::ReadOnly))
		{
			error = QStringLiteral("Cannot open NumPy model file: %1").arg(path);
			return false;
		}
		const QByteArray prefix = file.read(8);
		if (prefix.size() != 8 || prefix.left(6) != QByteArray("\x93NUMPY", 6))
		{
			error = QStringLiteral("Invalid NumPy file header: %1").arg(path);
			return false;
		}

		const unsigned char major = static_cast<unsigned char>(prefix[6]);
		quint32 headerLength = 0;
		if (major == 1)
		{
			const QByteArray lengthBytes = file.read(2);
			if (lengthBytes.size() != 2)
				return false;
			headerLength = qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(lengthBytes.constData()));
		}
		else if (major == 2 || major == 3)
		{
			const QByteArray lengthBytes = file.read(4);
			if (lengthBytes.size() != 4)
				return false;
			headerLength = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(lengthBytes.constData()));
		}
		else
		{
			error = QStringLiteral("Unsupported NumPy file version in %1").arg(path);
			return false;
		}
		if (headerLength == 0 || headerLength > 1024 * 1024)
		{
			error = QStringLiteral("Invalid NumPy header length in %1").arg(path);
			return false;
		}
		const QByteArray headerBytes = file.read(headerLength);
		if (headerBytes.size() != static_cast<int>(headerLength))
		{
			error = QStringLiteral("Truncated NumPy header in %1").arg(path);
			return false;
		}
		const QString header = QString::fromLatin1(headerBytes);
		const QRegularExpression descriptorExpression(QStringLiteral("'descr'\\s*:\\s*'([^']+)'"));
		const QRegularExpression shapeExpression(QStringLiteral("'shape'\\s*:\\s*\\(([^)]*)\\)"));
		const QRegularExpression fortranExpression(QStringLiteral("'fortran_order'\\s*:\\s*(True|False)"));
		const auto descriptorMatch = descriptorExpression.match(header);
		const auto shapeMatch = shapeExpression.match(header);
		const auto fortranMatch = fortranExpression.match(header);
		if (!descriptorMatch.hasMatch() || !shapeMatch.hasMatch() || !fortranMatch.hasMatch() ||
			fortranMatch.captured(1) != "False")
		{
			error = QStringLiteral("Unsupported NumPy model array layout in %1").arg(path);
			return false;
		}
		descriptor = descriptorMatch.captured(1);
		if (descriptor != expectedDescriptor)
		{
			error = QStringLiteral("Unexpected NumPy dtype in %1: %2").arg(path, descriptor);
			return false;
		}
		const QStringList dimensions = shapeMatch.captured(1).split(',', Qt::SkipEmptyParts);
		shape.clear();
		qint64 parsedElements = 1;
		for (const QString& dimension : dimensions)
		{
			bool ok = false;
			const int value = dimension.trimmed().toInt(&ok);
			if (!ok || value <= 0 || parsedElements > std::numeric_limits<qint64>::max() / value)
			{
				error = QStringLiteral("Invalid NumPy dimensions in %1").arg(path);
				return false;
			}
			shape.append(value);
			parsedElements *= value;
		}
		if (parsedElements != elementCount || file.size() - file.pos() != payloadBytes)
		{
			error = QStringLiteral("NumPy payload size does not match the declared shape in %1").arg(path);
			return false;
		}

		qint64 bytesRead = 0;
		auto* output = static_cast<char*>(destination);
		while (bytesRead < payloadBytes)
		{
			const qint64 count = file.read(output + bytesRead, payloadBytes - bytesRead);
			if (count <= 0)
			{
				error = QStringLiteral("Truncated NumPy payload in %1").arg(path);
				return false;
			}
			bytesRead += count;
		}
		return true;
	}
};

class SaveRawImageTask : public QRunnable
{
public:
	// Ordinary frames are display-mapped uint16; calibration keeps float measurements.
	// The writer and acquisition completion checks must use the same format policy.
	static constexpr qint64 OutputElementBytes(bool preserveMeasurementValues)
	{
		return preserveMeasurementValues ? sizeof(float) : sizeof(ushort);
	}

	SaveRawImageTask(ushort* data, int source_width, int source_height,
		itk::MetaDataDictionary dict, QString path,
		std::shared_ptr<std::atomic<int>> save_status = nullptr,
		std::shared_ptr<const LocalGainModel> gain_model = nullptr,
		bool preserve_measurement_values = false)
		: data(data), source_width(source_width), source_height(source_height), dict(dict),
		save_path(path), save_status(std::move(save_status)), gain_model(std::move(gain_model)),
		preserve_measurement_values(preserve_measurement_values)
	{}

	~SaveRawImageTask() override
	{
		delete[] data;
		data = nullptr;
		if (save_status && save_status->load(std::memory_order_acquire) == 0)
			save_status->store(-1, std::memory_order_release);
	}

	void run() override
	{
		std::unique_ptr<ushort[]> source_data(data);
		data = nullptr;
		if (!source_data || source_width <= 0 || source_height <= 0)
		{
			MarkSaveFailed();
			qWarning("Image save rejected due to invalid source dimensions: %s", qPrintable(save_path));
			return;
		}

		using ImageType1 = itk::Image<ushort, 2>;
		using ImageType2 = itk::Image<float, 2>;
		try
		{
			std::vector<int> image_size = cv::PopMetaData<std::vector<int>>(dict, "image_size");
			std::vector<double> pixel_size = cv::PopMetaData<std::vector<double>>(dict, "pixel_size");
			const qint64 expectedPixelCount = image_size.size() == 2
				? static_cast<qint64>(image_size[0]) * image_size[1]
				: 0;
			if (image_size.size() != 2 || pixel_size.size() != 2 ||
				image_size[0] <= 0 || image_size[1] <= 0 ||
				!std::isfinite(pixel_size[0]) || !std::isfinite(pixel_size[1]) ||
				pixel_size[0] <= 0.0 || pixel_size[1] <= 0.0 ||
				source_width != image_size[0] || source_height != image_size[1] ||
				expectedPixelCount <= 0 || expectedPixelCount > std::numeric_limits<int>::max())
			{
				const int expectedWidth = image_size.size() == 2 ? image_size[0] : 0;
				const int expectedHeight = image_size.size() == 2 ? image_size[1] : 0;
				qWarning("Image save rejected: source %d x %d, output metadata %d x %d: %s",
					source_width, source_height, expectedWidth, expectedHeight, qPrintable(save_path));
				MarkSaveFailed();
				return;
			}

			std::unique_ptr<ushort[]> transpose_data(new ushort[static_cast<size_t>(expectedPixelCount)]);
			for (int i = 0; i < image_size[1]; i++)
				for (int j = 0; j < image_size[0]; j++)
					transpose_data[i + j * image_size[1]] = source_data[j + i * source_width];

			itk::SizeValueType size[2];
			itk::SpacePrecisionType spacing[2];
			itk::SpacePrecisionType origin[2];
			size[0] = image_size[1];
			size[1] = image_size[0];
			spacing[0] = pixel_size[1];
			spacing[1] = pixel_size[0];
			origin[0] = -(size[0] / 2.) * spacing[0];
			origin[1] = -(size[1] / 2.) * spacing[1];
			std::vector<float> correctedPixels;
			LocalGainCorrectionSummary gainSummary;
			itk::SmartPointer<ImageType2> outputImage;
			if (gain_model)
			{
				if (gain_model->rows != image_size[0] || gain_model->columns != image_size[1])
					throw std::runtime_error("Local Gain model dimensions do not match the acquired image");
				QString gainError;
				if (!gain_model->Apply(transpose_data.get(), correctedPixels, gainSummary, gainError))
					throw std::runtime_error(gainError.toLocal8Bit().constData());
				if (preserve_measurement_values)
					throw std::runtime_error("A calibration capture cannot also apply a local Gain model");
				cv::SetMetaData<int>(dict, "LocalOffsetCorrectionApplied", gain_model->offsetResidual.empty() ? 0 : 1);
				cv::SetMetaData<int>(dict, "LocalDefectCorrectionApplied", gain_model->defectMask.empty() ? 0 : 1);
				cv::SetMetaData<int>(dict, "GainCorrectionApplied", gain_model->levels > 0 ? 1 : 0);
				if (!gain_model->offsetResidual.empty())
				{
					cv::SetMetaData<std::string>(dict, "LocalOffsetCorrectionAlgorithm", "per-pixel_dark_residual_v1");
					cv::SetMetaData<std::string>(dict, "LocalOffsetCorrectionModel", gain_model->offsetDirectory.toStdString());
					cv::SetMetaData<int>(dict, "LocalOffsetCorrectedPixels", static_cast<int>(gainSummary.offsetCorrectedPixels));
				}
				if (!gain_model->defectMask.empty())
				{
					cv::SetMetaData<std::string>(dict, "LocalDefectCorrectionAlgorithm", "persistent_spatial_outlier_mask_v1");
					cv::SetMetaData<std::string>(dict, "LocalDefectCorrectionModel", gain_model->defectDirectory.toStdString());
					cv::SetMetaData<int>(dict, "LocalDefectCorrectedPixels", static_cast<int>(gainSummary.defectCorrectedPixels));
				}
				if (gain_model->levels > 0)
				{
					cv::SetMetaData<std::string>(dict, "GainCorrectionAlgorithm", "per-pixel_piecewise_linear_flat_field");
					cv::SetMetaData<std::string>(dict, "GainCorrectionModel", gain_model->gainDirectory.toStdString());
				}
				cv::SetMetaData<int>(dict, "GainCorrectedPixels", static_cast<int>(gainSummary.correctedPixels));
				cv::SetMetaData<int>(dict, "GainUnchangedInvalidPixels", static_cast<int>(gainSummary.unchangedInvalidPixels));
				cv::SetMetaData<int>(dict, "GainUnchangedSaturatedPixels", static_cast<int>(gainSummary.unchangedSaturatedPixels));
			}

			if (preserve_measurement_values)
			{
				itk::SmartPointer<ImageType1> image = cv::Binary2Image<ushort, 2>(transpose_data.get(), size, spacing, false);
				outputImage = cv::Cast<ImageType1, ImageType2>(image);
				cv::SetMetaData<int>(dict, "DisplayOnly", 0);
				outputImage->SetOrigin(origin);
				outputImage->SetMetaDataDictionary(dict);
				cv::WriteImage<float, 2>(outputImage, save_path.toStdString());
			}
			else
			{
				std::vector<ushort> displayPixels(static_cast<size_t>(expectedPixelCount));
				const bool fillKnown2x2Border = DisplayTransform::IsMammo1012P2x2Callback(source_width, source_height);
				const int outputWidth = static_cast<int>(size[0]);
				const auto sourcePixel = [&](int column, int row) -> double
				{
					const size_t index = static_cast<size_t>(row) * outputWidth + column;
					return gain_model ? static_cast<double>(correctedPixels[index]) :
						static_cast<double>(transpose_data[index]);
				};
				for (int row = 0; row < static_cast<int>(size[1]); ++row)
				{
					for (int column = 0; column < outputWidth; ++column)
					{
						const double value = fillKnown2x2Border
							? DisplayTransform::ExtendMhdDisplayPixel(column, row, sourcePixel)
							: sourcePixel(column, row);
						displayPixels[static_cast<size_t>(row) * outputWidth + column] =
							static_cast<ushort>(DisplayTransform::ToGray8(value) * 257u);
					}
				}

				cv::SetMetaData<int>(dict, "DisplayOnly", 1);
				cv::SetMetaData<std::string>(dict, "DisplayMapping", "WindowLevelToUInt16");
				cv::SetMetaData<std::string>(dict, "DisplayWindowLevel", "4879.822");
				cv::SetMetaData<std::string>(dict, "DisplayWindowWidth", "3629.285");
				cv::SetMetaData<std::string>(dict, "BorderFillMethod", fillKnown2x2Border ?
					"LinearEdgeProfileExtension" : "None");
				cv::SetMetaData<std::string>(dict, "ReconstructionUse", "DoNotUseWithoutValidation");
				auto displayImage = cv::Binary2Image<ushort, 2>(displayPixels.data(), size, spacing, false);
				displayImage->SetOrigin(origin);
				displayImage->SetMetaDataDictionary(dict);
				cv::WriteImage<ushort, 2>(displayImage, save_path.toStdString());
			}

			QString raw_path = save_path;
			raw_path.chop(4);
			raw_path.append(".raw");
			const QFileInfo header_info(save_path);
			const QFileInfo raw_info(raw_path);
			const qint64 outputElementBytes = OutputElementBytes(preserve_measurement_values);
			const qint64 expectedRawBytes = expectedPixelCount * outputElementBytes;
			if (!header_info.isFile() || header_info.size() <= 0 ||
				!raw_info.isFile() || raw_info.size() != expectedRawBytes)
				throw std::runtime_error("MetaImage header or RAW payload is incomplete");

			if (save_status)
				save_status->store(1, std::memory_order_release);
		}
		catch (const std::exception& error)
		{
			MarkSaveFailed();
			qWarning("Failed to save acquired image %s: %s", qPrintable(save_path), error.what());
		}
		catch (...)
		{
			MarkSaveFailed();
			qWarning("Failed to save acquired image: %s", qPrintable(save_path));
		}
	}

private:
	void MarkSaveFailed()
	{
		if (save_status)
			save_status->store(-1, std::memory_order_release);
	}

	ushort* data;
	int source_width;
	int source_height;
	itk::MetaDataDictionary dict;
	QString save_path;
	std::shared_ptr<std::atomic<int>> save_status;
	std::shared_ptr<const LocalGainModel> gain_model;
	bool preserve_measurement_values;
};



#endif
