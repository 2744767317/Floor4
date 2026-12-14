#pragma once

#include <QRunnable>
#include <QString>
#include <QDebug>
#include <QFile>
#include <QDir>

#include <itkImage.h>
#include <itkImportImageFilter.h>
#include <itkImageDuplicator.h>
#include <itkImageFileWriter.h>
#include <itkImageFileReader.h>
#include <itkImageSeriesReader.h>
#include <itkImageSeriesWriter.h>
#include <itkMetaImageIO.h>
#include <itkRawImageIO.h>

#include <itkCastImageFilter.h>
#include <itkCropImageFilter.h>
#include <itkTileImageFilter.h>
#include <itkStatisticsImageFilter.h>
#include <itkMetaDataDictionary.h>
#include <itkAddImageFilter.h>
#include <itkSubtractImageFilter.h>
#include <itkMedianImageFilter.h>
#include <itkPermuteAxesImageFilter.h>
#include <itkLogImageFilter.h>
#include <itkDivideImageFilter.h>
#include <itkFlipImageFilter.h>

#include "filetools.h"

using DimType = unsigned short;

namespace cv
{
	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		Binary2Image(PixelType* pointer, itk::SizeValueType size[D],
			const itk::SpacePrecisionType spacing[D], bool manageMemory = true);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		ReadBinaryImage(const std::string& path, itk::SizeValueType size[D],
			const itk::SpacePrecisionType spacing[D]);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		ReadMhdImage(const std::string& path);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, 3>>
		ReadMhdSeriesImage(const std::string& path);

	template<typename PixelType, DimType D>
	void WriteImage(itk::SmartPointer<itk::Image<PixelType, D>> image, const std::string& path);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, D>>
		Crop(itk::SmartPointer<itk::Image<PixelType, D>> image, itk::Size<D> upper, itk::Size<D> lower);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<PixelType, 3>>
		StackAlongZ(std::vector<itk::SmartPointer<itk::Image<PixelType, D>>> images);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::StatisticsImageFilter<itk::Image<PixelType, D>>>
		CalculateStatistics(itk::SmartPointer<itk::Image<PixelType, D>> image);

	template<typename ImageType1, typename ImageType2>
	itk::SmartPointer<ImageType2> Cast(itk::SmartPointer<ImageType1> image);

	template<typename PixelType, DimType D>
	itk::SmartPointer< itk::Image<PixelType, D>>
		PermuteAxis(itk::SmartPointer<itk::Image<PixelType, D>> image, itk::FixedArray<unsigned int, D> order);

	template <typename PixelType, DimType D>
	itk::SmartPointer< itk::Image<PixelType, D>>
		Flip(itk::SmartPointer<itk::Image<PixelType, D>> image, itk::FixedArray<unsigned int, D> axes);

	template<typename ValueType>
	ValueType GetMetaData(itk::MetaDataDictionary& dict, const std::string& key);
	
	template<typename ValueType>
	ValueType PopMetaData(itk::MetaDataDictionary& dict, const std::string& key);

	template<typename ValueType>
	void SetMetaData(itk::MetaDataDictionary& dict, const std::string& key, const ValueType& val);

	template<typename PixelType, DimType D>
	itk::SmartPointer<itk::Image<float, D>>
		CalculateMeanImage(std::vector<itk::SmartPointer<itk::Image<PixelType, D>>>& images);

	template<typename PixelType, DimType D>
	void BeamHardenReduction(itk::SmartPointer<itk::Image<PixelType, D>> image, std::vector<double>& coeffs);
}

//template<typename T>
//void Reserve(T* data, int front_index, int back_index)
//{
//	while (front_index < back_index)
//	{
//		auto temp = data[front_index];
//		data[front_index] = data[back_index];
//		data[back_index] = temp;
//		front_index++; back_index--;
//	}
//}

//template<typename T>
//class Image
//{
//public:
//
//	Image()
//		: w(0), h(0), bytes(sizeof(T)), img_size(0)
//	{}
//
//	Image(int w, int h)
//		: w(w), h(h), bytes(sizeof(T)), img_size(w * h * bytes)
//	{
//		img_data = new T[w * h]{ 0 };
//	}
//
//	Image(int w, int h, T* img_ptr)
//		: w(w), h(h), bytes(sizeof(T)), img_size(w * h * bytes)
//	{
//		img_data = new T[w * h];
//		::memcpy(img_data, img_ptr, img_size);
//	}
//
//	Image(const Image& another)
//	{
//		w = another.GetWidth();
//		h = another.GetHeight();
//		bytes = sizeof(T);
//		img_size = w * h * bytes;
//
//		img_data = new T[w * h];
//		for (int i = 0; i < w * h; i++)
//			img_data[i] = another(i);
//	}
//
//	~Image()
//	{
//		delete[] img_data;
//	}
//
//	void Open(const char* path)
//	{
//		FILE* fl;
//		fopen_s(&fl, path, "rb");
//		fread(img_data, img_size, 1, fl);
//		fclose(fl);
//	}
//
//	void Save(const char* path)
//	{
//		FILE* fl;
//		fopen_s(&fl, path, "wb");
//		fwrite(img_data, img_size, 1, fl);
//		fclose(fl);
//	}
//
//	void Clear()
//	{
//		::memset(img_data, 0, img_size);
//	}
//
//	template<typename new_T>
//	void Cast(Image<new_T>& new_img)
//	{
//		for (int i = 0; i < w * h; i++)
//			new_img(i) = img_data[i];
//	}
//
//	int GetWidth() const { return w; }
//	int GetHeight() const { return h; }
//	T* GetData() const { return img_data; }
//	void SetData(T* data) { ::memcpy(img_data, data, img_size); }
//	int GetLength() const { return w * h; }
//	int GetSize() const { return img_size; }
//
//	T& operator()(size_t i) const
//	{
//		return img_data[i];
//	}
//
//	T& operator()(size_t i, size_t j) const
//	{
//		return img_data[j + i * w];
//	}
//
//	Image& operator=(const Image& another)
//	{
//		for (int i = 0; i < w * h; i++)
//			img_data[i] = another(i);
//		return *this;
//	}
//
//	Image& operator-()
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] = -img_data[i];
//		return *this
//	}
//
//	Image& operator+=(const Image& another)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] += another(i);
//		return *this;
//	}
//
//	Image& operator+=(T val)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] += val;
//		return *this;
//	}
//
//	Image& operator+(const Image& another)
//	{
//		*this += another;
//		return *this;
//	}
//
//	Image& operator+(T val)
//	{
//		*this += val;
//		return *this;
//	}
//
//	Image& operator-=(const Image& another)
//	{
//		for (size_t i = 0; i < w * h; i++)
//		{
//			if (img_data[i] >= another(i))
//				img_data[i] -= another(i);
//			else
//				img_data[i] = another(i) - img_data[i];
//		}
//		return *this;
//	}
//
//	Image& operator-=(T val)
//	{
//		for (size_t i = 0; i < w * h; i++)
//		{
//			if(img_data[i] >= val)
//				img_data[i] -= val;
//			else
//				img_data[i] = val - img_data[i];
//		}
//			
//		return *this;
//	}
//
//	Image& operator-(const Image& another)
//	{
//		*this -= another;
//		return *this;
//	}
//
//	Image& operator-(T val)
//	{
//		*this -= val;
//		return *this;
//	}
//
//	Image& operator*=(const Image& another)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] *= another(i);
//		return *this;
//	}
//
//	Image& operator*=(T val)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] *= val;
//		return *this;
//	}
//
//	Image& operator*(const Image& another)
//	{
//		*this *= another;
//		return *this;
//	}
//
//	Image& operator*(T val)
//	{
//		*this *= val;
//		return *this;
//	}
//
//	Image& operator/=(const Image& another)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] /= another(i);
//		return *this;
//	}
//
//	Image& operator/=(T val)
//	{
//		for (size_t i = 0; i < w * h; i++)
//			img_data[i] /= val;
//		return *this;
//	}
//
//	Image& operator/(const Image& another) // only for double or float type image
//	{
//		*this /= another;
//		return *this;
//	}
//
//	Image& operator/(T val)
//	{
//		*this /= val;
//		return *this;
//	}
//
//	void GetMinMax(T& min, T& max)
//	{
//		min = img_data[0]; max = img_data[0];
//		for (size_t i = 1; i < w * h; i++)
//		{
//			if (img_data[i] < min)
//				min = img_data[i];
//			if (img_data[i] > max)
//				max = img_data[i];
//		}
//	}
//
//	float GetMean()
//	{
//		float sum = 0;
//		size_t length = w * h;
//		for (size_t i = 0; i < length; i++)
//			sum += img_data[i];
//		float mean = sum / length;
//		return mean;
//	}
//
//	void Transpose(Image& new_img)
//	{
//		for (int i = 0; i < h; i++)
//			for (int j = 0; j < w; j++)
//				new_img(j, i) = this->operator()(i, j);
//	}
//
//	void Crop(int x, int y, Image& new_img)
//	{
//		for (int i = x; i < x + new_img.GetHeight(); i++)
//			for (int j = y; j < y + new_img.GetWidth(); j++)
//				new_img(i - x, j - y) = this->operator()(i, j);
//	}
//
//	void RightCycleShift(int shift)
//	{
//		int front, back;
//		for (int i = 0; i < h; i++)
//		{
//			front = i * w;
//			back = i * w + w - shift - 2;
//			::Reserve<T>(img_data, front, back);
//
//			front = i * w + w - shift - 1;
//			back = i * w + w - 1;
//			::Reserve<T>(img_data, front, back);
//
//			front = i * w;
//			back = i * w + w - 1;
//			::Reserve<T>(img_data, front, back);
//		}
//	}
//
//	void ToRadon(const Image& flood_field, Image& new_img) // only for double or float type image
//	{
//		new_img = *this;
//		new_img /= flood_field;
//		for (size_t i = 0; i < new_img.GetLength(); i++)
//		{
//			float pixel = new_img(i);
//			if (pixel > 1)
//				pixel = 1.;
//			new_img(i) = -std::log(pixel);
//		}
//			
//	}
//
//	void ApplyMedianFilter(Image& new_img, int kw, int kh)
//	{
//		int half_kw = kw / 2;
//		int half_kh = kh / 2;
//		T* temp = new T[w * h];
//
//		for (int y = 0; y < h; y++)
//		{
//			for (int x = 0; x < w; x++)
//			{
//				T* values = new T[kw * kh];
//				int index = 0;
//
//				for (int wy = -half_kh; wy <= half_kh; wy++) 
//				{
//					for (int wx = -half_kw; wx <= half_kw; wx++) 
//					{
//						int newX = x + wx;
//						int newY = y + wy;
//
//						// Ensure the pixel coordinates are within bounds
//						if (newX >= 0 && newX < w && newY >= 0 && newY < h) {
//							values[index++] = img_data[newY * w + newX];
//						}
//					}
//				}
//
//				if (index > 0) 
//				{
//					// Sort the values to find the median if there are values to sort
//					std::sort(values, values + index);
//					if (index % 2 == 0)
//						temp[y * w + x] = (values[index / 2] + values[index / 2 + 1]) / 2;
//					else
//						temp[y * w + x] = values[index / 2];
//				}
//				else {
//					// If there are no values in the window, set a default value or handle this case accordingly
//					temp[y * w + x] = img_data[y * w + x]; // For example, raw pixel value
//				}
//				delete[] values;
//			}
//		}
//
//		new_img.SetData(temp);
//		delete[] temp;
//	}
//
//	void ApplyGaussianFilter(Image<float>& new_img, int kw, int kh, float sigma)
//	{
//		int half_kw = kw / 2;
//		int half_kh = kh / 2;
//		float* temp = new float[w * h];
//
//		// Create a 1D Gaussian kernel using a float pointer
//		float* kernel = new float[kw * kh];
//		float sum = 0.0;
//
//		for (int y = -half_kh; y <= half_kh; y++) {
//			for (int x = -half_kw; x <= half_kw; x++) {
//				float exponent = -(y * y + x * x) / (2 * sigma * sigma);
//				kernel[(y + half_kh) * kw + (x + half_kw)] = exp(exponent) / (2 * M_PI * sigma * sigma);
//				sum += kernel[(y + half_kh) * kw + (x + half_kw)];
//			}
//		}
//
//		// Normalize the kernel
//		for (int i = 0; i < kw * kh; i++) {
//			kernel[i] /= sum;
//		}
//
//		// Convolve the image with the 2D Gaussian kernel
//		for (int y = 0; y < h; y++) {
//			for (int x = 0; x < w; x++) {
//				float sum = 0.0;
//
//				for (int ky = -half_kh; ky <= half_kh; ky++) 
//				{
//					for (int kx = -half_kw; kx <= half_kw; kx++) 
//					{
//						int newX = x + kx;
//						int newY = y + ky;
//
//						if (newX >= 0 && newX < w && newY >= 0 && newY < h) 
//						{
//							sum += kernel[(ky + half_kh) * kw + (kx + half_kw)] * img_data[newY * w + newX];
//						}
//					}
//				}
//
//				if (sum > 1e-5)
//					temp[y * w + x] = sum;
//				else
//					temp[y * w + x] = img_data[y * w + x];
//
//			}
//		}
//
//		// Copy the filtered image back to the original image
//		new_img.SetData(temp);
//
//		// Clean up dynamically allocated memory
//		delete[] kernel;
//		delete[] temp;
//	}
//
//	Image CartesianToPolar()
//	{
//		int dx = 1, dr = 1;
//		int cx = (w + 1) / 2, cy = (h + 1) / 2;
//		double rMax = w * dx / 2.0;
//		double dtheta = dr / rMax;
//		int nr = ceil(rMax / dr);
//		int ntheta = ceil(2 * M_PI / dtheta);
//		Image new_img(nr, ntheta);
//		//T* temp = new T[w * h];
//
//		for (int j = 1; j < ntheta; j++)
//		{
//			for (int i = 1; i < nr; i++)
//			{
//				double r = (i - 1) * dr;
//				double theta = (j - 1) * dtheta;
//				double x = r * cos(theta) + cx;
//				double y = r * sin(theta) + cy;
//				x = round(x / dx + 1);
//				y = round(y / dx + 1);
//				if (x <= w && y < h)
//				{
//					new_img(j, i) = this->operator()((int)y, (int)x);
//				}
//			}
//		}
//		return new_img;
//	}
//
//	Image PolarToCartesian(int w, int h)
//	{
//		int dx = 1, dr = 1;
//		int cx = (w + 1) / 2, cy = (h + 1) / 2;
//		double rMax = w * dx / 2.0;
//		double dtheta = dr / rMax;
//		int nr = ceil(rMax / dr);
//		int ntheta = ceil(2 * M_PI / dtheta);
//		Image new_img(w, h);
//
//		for (int j = h-1; j > 0; j--)
//		{
//			for (int i = w-1; i > 0; i--)
//			{
//				int x = i * dx - cx;
//				int y = j * dx - cy;
//				double r = sqrt(x * x + y * y);
//				double theta = atan2(y, x);
//				if (theta < 0)
//					theta += 2 * M_PI;
//				r = round(r / dr + 1);
//				theta = round(theta / dtheta + 1);
//				if (r < nr)
//					new_img(j, i) = this->operator()((int)theta, (int)r);
//			}
//		}
//		return new_img;
//	}
//	
//private:
//	T* img_data = nullptr;
//	int w; int h; int bytes;
//	size_t img_size;
//};

//template<typename T1, typename T2 = uchar>
//void Rescale(Image<T1>& img1, Image<T2>& img2)
//{
//	T1 min, max;
//	img1.GetMinMax(min, max);
//	//qInfo() << "Min: " << min << ", Max: " << max;
//	double range = max - min;
//	for (size_t i = 0; i < img1.GetLength(); i++)
//		img2(i) = (img1(i) - min) / range * 255;
//}

//void maximum(Image<float>& img, float min)
//{
//	int w = img.GetWidth();
//	int h = img.GetHeight();
//	Image<float> new_img(w, h);
//	for (int i = 0; i < h; i++) 
//	{
//		for (int j = 0; j < w; j++) 
//		{
//			float pixel_value = img(i * w + j);  
//			new_img(i * w + j) = (pixel_value > min) ? pixel_value : min;
//		}
//	}
//}
//void minimum(Image<float>& img, float max)
//{
//	int w = img.GetWidth();
//	int h = img.GetHeight();
//	Image<float> new_img(w, h);
//	for (int i = 0; i < h; i++)
//	{
//		for (int j = 0; j < w; j++)
//		{
//			float pixel_value = img(i * w + j);
//			new_img(i * w + j) = (pixel_value < max) ? pixel_value : max;
//		}
//	}
//}

//
//inline void PolyVal(float* img, size_t img_size, std::vector<float> coeffs)
//{
//	int degree = coeffs.size() - 1;
//	for (size_t i = 0; i < img_size; i++)
//	{
//		float temp = 0;
//		for (int j = 0; j <= degree; j++) 
//		{
//			temp += coeffs[j] * std::pow(img[i], degree - j);
//		}
//		img[i] = temp;
//	}
//}
