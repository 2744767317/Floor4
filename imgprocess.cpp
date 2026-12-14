#ifndef imgproess_src
#define imgproess_src

#include "imgprocess.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <QFileInfo>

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




class SaveRawImageTask : public QRunnable
{
public:
	SaveRawImageTask(ushort* data, int source_width, int source_height,
		itk::MetaDataDictionary dict, QString path,
		std::shared_ptr<std::atomic<int>> save_status = nullptr)
		: data(data), source_width(source_width), source_height(source_height), dict(dict),
		save_path(path), save_status(std::move(save_status))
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
			itk::SmartPointer<ImageType1> image = cv::Binary2Image<ushort, 2>(transpose_data.get(), size, spacing, false);
			auto cast_image = cv::Cast<ImageType1, ImageType2>(image);
			cast_image->SetOrigin(origin);
			cast_image->SetMetaDataDictionary(dict);
			cv::WriteImage<float, 2>(cast_image, save_path.toStdString());

			QString raw_path = save_path;
			raw_path.chop(4);
			raw_path.append(".raw");
			const QFileInfo header_info(save_path);
			const QFileInfo raw_info(raw_path);
			const qint64 expectedRawBytes = expectedPixelCount * static_cast<qint64>(sizeof(float));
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
};



#endif
