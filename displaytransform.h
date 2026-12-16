#pragma once

#include <algorithm>
#include <cmath>

namespace DisplayTransform
{
	static constexpr double WindowLevel = 4879.822;
	static constexpr double WindowWidth = 3629.285;

	// The MHD view after callback-axis transposition is 2952 x 2340.
	static constexpr int MhdWidth = 2952;
	static constexpr int MhdHeight = 2340;
	static constexpr int ValidColumnBegin = 61;
	static constexpr int ValidColumnEnd = MhdWidth - 61; // exclusive
	static constexpr int ValidRowBegin = 0;
	static constexpr int ValidRowEnd = MhdHeight - 96; // exclusive
	static constexpr int LeftPaddingWidth = ValidColumnBegin;
	static constexpr int RightPaddingWidth = MhdWidth - ValidColumnEnd;
	static constexpr int BottomPaddingHeight = MhdHeight - ValidRowEnd;
	static constexpr int LeftReferenceColumn = ValidColumnBegin + LeftPaddingWidth;
	static constexpr int RightReferenceColumn = ValidColumnEnd - 1 - RightPaddingWidth;
	static constexpr int BottomReferenceRow = ValidRowEnd - 1 - BottomPaddingHeight;

	inline unsigned char ToGray8(double value) noexcept
	{
		const double low = WindowLevel - WindowWidth / 2.0;
		const double mapped = (value - low) * (255.0 / WindowWidth);
		if (!std::isfinite(mapped) || mapped <= 0.0)
			return 0;
		if (mapped >= 255.0)
			return 255;
		return static_cast<unsigned char>(mapped + 0.5);
	}

	inline bool IsMammo1012P2x2Callback(int width, int height) noexcept
	{
		return width == MhdHeight && height == MhdWidth;
	}

	inline int ClampMhdColumn(int column) noexcept
	{
		return std::max(ValidColumnBegin, std::min(column, ValidColumnEnd - 1));
	}

	inline int ClampMhdRow(int row) noexcept
	{
		return std::max(ValidRowBegin, std::min(row, ValidRowEnd - 1));
	}

	template <typename PixelAt>
	inline double ExtendMhdDisplayPixel(int column, int row, PixelAt pixelAt)
	{
		const auto extendColumnAtRow = [&](int sourceRow) -> double
		{
			if (column < ValidColumnBegin)
			{
				const int distance = ValidColumnBegin - column;
				const double t = std::min(1.0, static_cast<double>(distance) / LeftPaddingWidth);
				const double edge = pixelAt(ValidColumnBegin, sourceRow);
				const double inward = pixelAt(LeftReferenceColumn, sourceRow);
				return edge + (inward - edge) * t;
			}
			if (column >= ValidColumnEnd)
			{
				const int edgeColumn = ValidColumnEnd - 1;
				const int distance = column - edgeColumn;
				const double t = std::min(1.0, static_cast<double>(distance) / RightPaddingWidth);
				const double edge = pixelAt(edgeColumn, sourceRow);
				const double inward = pixelAt(RightReferenceColumn, sourceRow);
				return edge + (inward - edge) * t;
			}
			return pixelAt(column, sourceRow);
		};

		if (row < ValidRowEnd)
			return extendColumnAtRow(std::max(ValidRowBegin, row));

		const int edgeRow = ValidRowEnd - 1;
		const int distance = std::min(row, MhdHeight - 1) - edgeRow;
		const double t = std::min(1.0, static_cast<double>(distance) / BottomPaddingHeight);
		const double edge = extendColumnAtRow(edgeRow);
		const double inward = extendColumnAtRow(BottomReferenceRow);
		return edge + (inward - edge) * t;
	}
}
