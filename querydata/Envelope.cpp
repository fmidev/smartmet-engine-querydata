#include "Envelope.h"
#include <newbase/NFmiArea.h>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiPoint.h>
#include <newbase/NFmiRect.h>
#include <newbase/NFmiSaveBaseFactory.h>
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
namespace
{
// Is the pole of the given latitude inside the grid? A pole on an edge of the grid is not inside
// it: all the points of the top or the bottom edge of a latlon grid may be at a pole.

bool poleInside(const NFmiArea& area, double latitude)
{
  if (area.ClassId() == kNFmiLatLonArea)
    return false;

  const NFmiPoint xy = area.ToXY(NFmiPoint(0, latitude));
  if (!std::isfinite(xy.X()) || !std::isfinite(xy.Y()))
    return false;

  const NFmiRect& rect = area.XYArea();
  if (xy.X() <= std::min(rect.Left(), rect.Right()) ||
      xy.X() >= std::max(rect.Left(), rect.Right()) ||
      xy.Y() <= std::min(rect.Top(), rect.Bottom()) ||
      xy.Y() >= std::max(rect.Top(), rect.Bottom()))
    return false;

  // A projection which cannot express the pole may still give coordinates for it: the pole is
  // in the grid only if the coordinates are those of the pole
  const NFmiPoint latlon = area.ToLatLon(xy);
  return (std::abs(latlon.Y() - latitude) < 0.001);
}
}  // namespace

WGS84Envelope::WGS84Envelope() : mRangeLon(-180.0, 180.0), mRangeLat(-90.0, 90.0) {}

WGS84Envelope::WGS84Envelope(const WGS84Envelope& other)
    : mRangeLon(other.getRangeLon()), mRangeLat(other.getRangeLat())
{
}

WGS84Envelope::WGS84Envelope(const std::shared_ptr<NFmiFastQueryInfo>& info)
    : mRangeLon(-180.0, 180.0), mRangeLat(-90.0, 90.0)
{
  // Calculate latlon boundary
  info->FirstParam();

  if (info->Area() != nullptr)
  {
    // Gridded data
    const NFmiPoint& point = info->LatLon(0);
    mRangeLon.set(point.X(), point.X());
    mRangeLat.set(point.Y(), point.Y());
    const auto nX = info->GridXNumber();
    const auto nY = info->GridYNumber();
    for (std::size_t yId = 0; yId < nY; yId++)
    {
      auto baseId = yId * nX;
      for (std::size_t id = baseId; id < baseId + nX; id++)
      {
        const NFmiPoint& p = info->LatLon(id);
        mRangeLon.set(std::min(mRangeLon.getMin(), p.X()), std::max(mRangeLon.getMax(), p.X()));
        mRangeLat.set(std::min(mRangeLat.getMin(), p.Y()), std::max(mRangeLat.getMax(), p.Y()));
        // Only the first and the last index in the lines [1,nY-1]
        if (id == baseId and yId != 0 and yId != nY - 1)
          id += nX - 2;
      }
    }

    // The edges of a grid around a pole do not reach the pole, where all the longitudes meet

    const bool north = poleInside(*info->Area(), 90);
    const bool south = poleInside(*info->Area(), -90);
    if (north || south)
    {
      mRangeLon.set(-180, 180);
      mRangeLat.set(south ? -90 : mRangeLat.getMin(), north ? 90 : mRangeLat.getMax());
    }
  }
  else
  {
    // Point data
    bool first = true;
    for (info->ResetLocation(); info->NextLocation();)
    {
      NFmiPoint point = info->LatLon();
      // Stations with invalid coordinates (e.g. a longitude 7145 instead of 71.45) are not
      // included in the envelope
      if (point.X() != kFloatMissing && point.Y() != kFloatMissing && point.X() >= -180 &&
          point.X() <= 180 && point.Y() >= -90 && point.Y() <= 90)
      {
        if (first)
        {
          mRangeLon.set(point.X(), point.X());
          mRangeLat.set(point.Y(), point.Y());
          first = false;
        }
        else
        {
          mRangeLon.set(std::min(mRangeLon.getMin(), point.X()),
                        std::max(mRangeLon.getMax(), point.X()));
          mRangeLat.set(std::min(mRangeLat.getMin(), point.Y()),
                        std::max(mRangeLat.getMax(), point.Y()));
        }
      }
    }
  }
}

WGS84Envelope& WGS84Envelope::operator=(const WGS84Envelope& other)
{
  if (this != &other)
  {
    mRangeLon = other.getRangeLon();
    mRangeLat = other.getRangeLat();
  }
  return *this;
}

const WGS84Envelope::RangeLon& WGS84Envelope::getRangeLon() const
{
  return mRangeLon;
}

const WGS84Envelope::RangeLat& WGS84Envelope::getRangeLat() const
{
  return mRangeLat;
}
}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet
