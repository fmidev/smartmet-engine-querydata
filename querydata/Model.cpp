// ======================================================================
/*!
 * \brief Data associated with a single model
 */
// ======================================================================

#include "Model.h"
#include <array>
#include <macgyver/Exception.h>
#include <macgyver/FileSystem.h>
#include <macgyver/Hash.h>
#include <newbase/NFmiFastQueryInfo.h>
#include <newbase/NFmiGeoTools.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiPoint.h>
#include <newbase/NFmiQueryData.h>
#include <algorithm>
#include <system_error>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
// ----------------------------------------------------------------------
/*!
 * \brief Construct a model
 *
 * Note that we could have ordered itsOriginTime after itsQueryData
 * in the object and then initialized the time in the constructor
 * list. This method is less risky against accidental reorders
 * in the header file.
 */
// ----------------------------------------------------------------------

Model::Model(Private /* unused */,
             const std::filesystem::path& sourcepath,
             const std::filesystem::path& datafile,
             Producer producer,
             std::string levelname,
             bool climatology,
             bool full,
             bool staticgrid,
             bool relativeuv,
             unsigned int update_interval,
             unsigned int minimum_expiration_time,
             bool mmap,
             bool ownsdatafile)
    : itsPath(sourcepath),
      itsScratchFile(ownsdatafile ? datafile : std::filesystem::path()),
      itsProducer(std::move(producer)),
      itsLevelName(std::move(levelname)),
      itsUpdateInterval(update_interval),
      itsMinimumExpirationTime(minimum_expiration_time),
      itsClimatology(climatology),
      itsFullGrid(full),
      itsStaticGrid(staticgrid),
      itsRelativeUV(relativeuv),
      itsValidTimeList(new ValidTimeList()),
      itsQueryData(new NFmiQueryData(datafile.string(), mmap))
{
  try
  {
    if (!itsQueryData)
      throw Fmi::Exception(
          BCP, "Failed to initialize NFmiQueryData object from '" + datafile.string() + "'!");

    itsOriginTime = itsQueryData->OriginTime();
    itsLoadTime = Fmi::SecondClock::universal_time();

    // Identity and modification time come from the source file, not the data
    // file (which may be a decoded scratch .sqd). May throw if file is gone.
    itsModificationTime = Fmi::date_time::from_time_t(Fmi::last_write_time(sourcepath));

    // Unique hash value for this model

    itsHashValue = 0;
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsPath.string()));
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsModificationTime));

    // querydata.conf changes may alter essential model properties
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsClimatology));
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsFullGrid));
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsStaticGrid));
    Fmi::hash_combine(itsHashValue, Fmi::hash_value(itsRelativeUV));

    // We need an info object to initialize some data members

    std::shared_ptr<NFmiFastQueryInfo> qinfo =
        std::make_shared<NFmiFastQueryInfo>(itsQueryData.get());

    // Might as well pool it for subsequent use

    itsQueryInfoPool.push_front(qinfo);

    // Requesting the valid times repeatedly is slow if we have to do
    // a time conversion to Fmi::DateTime every time - hence we optimize

    auto& vt = *itsValidTimeList;
    for (qinfo->ResetTime(); qinfo->NextTime();)
    {
      const NFmiMetTime& t = qinfo->ValidTime();
      vt.push_back(t);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<Model> Model::create(const std::filesystem::path& filename,
                                     const Producer& producer,
                                     const std::string& levelname,
                                     bool climatology,
                                     bool full,
                                     bool staticgrid,
                                     bool relativeuv,
                                     unsigned int update_interval,
                                     unsigned int minimum_expiration_time,
                                     bool mmap)
{
  return std::make_shared<Model>(Private(),
                                 filename,
                                 filename,
                                 producer,
                                 levelname,
                                 climatology,
                                 full,
                                 staticgrid,
                                 relativeuv,
                                 update_interval,
                                 minimum_expiration_time,
                                 mmap,
                                 /*ownsdatafile=*/false);
}

std::shared_ptr<Model> Model::create(const std::filesystem::path& sourcepath,
                                     const std::filesystem::path& datafile,
                                     const Producer& producer,
                                     const std::string& levelname,
                                     bool climatology,
                                     bool full,
                                     bool staticgrid,
                                     bool relativeuv,
                                     unsigned int update_interval,
                                     unsigned int minimum_expiration_time,
                                     bool mmap,
                                     bool ownsdatafile)
{
  return std::make_shared<Model>(Private(),
                                 sourcepath,
                                 datafile,
                                 producer,
                                 levelname,
                                 climatology,
                                 full,
                                 staticgrid,
                                 relativeuv,
                                 update_interval,
                                 minimum_expiration_time,
                                 mmap,
                                 ownsdatafile);
}

// ----------------------------------------------------------------------
/*!
 * \brief Destructor
 *
 * Deletes the decoded scratch .sqd file for radar producers. The file may
 * still be memory-mapped by itsQueryData at this point; on Linux the inode
 * survives until the mapping is released (itsQueryData is destroyed after
 * this body runs), so removing the directory entry here is safe.
 */
// ----------------------------------------------------------------------

Model::~Model()
{
  if (!itsScratchFile.empty())
  {
    std::error_code ec;
    std::filesystem::remove(itsScratchFile, ec);
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Construct a model from a filtered one
 */
// ----------------------------------------------------------------------

Model::Model(Private /* unused */,
             const Model& theModel,
             std::shared_ptr<NFmiQueryData> theData,
             std::size_t theHash)

    : itsHashValue(theHash)  // decided externally on purpose
      ,
      itsOriginTime(theModel.itsOriginTime),
      itsPath(theModel.itsPath),
      itsModificationTime(theModel.itsModificationTime),
      itsProducer(theModel.itsProducer),
      itsLevelName(theModel.itsLevelName),
      itsUpdateInterval(theModel.itsUpdateInterval),
      itsMinimumExpirationTime(theModel.itsMinimumExpirationTime),
      itsClimatology(theModel.itsClimatology),
      itsFullGrid(theModel.itsFullGrid),
      itsStaticGrid(theModel.itsStaticGrid),
      itsRelativeUV(theModel.itsRelativeUV),
      itsValidTimeList(theModel.itsValidTimeList),
      itsQueryData(std::move(theData))
{
}

std::shared_ptr<Model> Model::create(const Model& theModel,
                                     std::shared_ptr<NFmiQueryData> theData,
                                     std::size_t theHash)
{
  return std::make_shared<Model>(Private(), theModel, std::move(theData), theHash);
}

// ----------------------------------------------------------------------
/*!
 * \brief Construct a model without querydata file
 *
 * Note: The hash is given from the outside on purpose
 */
// ----------------------------------------------------------------------

Model::Model(Private /* unused */, std::shared_ptr<NFmiQueryData> theData, std::size_t theHash)

    : itsHashValue(theHash), itsValidTimeList(new ValidTimeList()), itsQueryData(std::move(theData))
{
  try
  {
    // We need an info object to initialize some data members

    std::shared_ptr<NFmiFastQueryInfo> qinfo =
        std::make_shared<NFmiFastQueryInfo>(itsQueryData.get());

    // Might as well pool it for subsequent use

    itsQueryInfoPool.push_front(qinfo);

    // Requesting the valid times repeatedly is slow if we have to do
    // a time conversion to Fmi::DateTime every time - hence we optimize

    auto& vt = *itsValidTimeList;
    for (qinfo->ResetTime(); qinfo->NextTime();)
    {
      const NFmiMetTime& t = qinfo->ValidTime();
      vt.push_back(t);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<Model> Model::create(std::shared_ptr<NFmiQueryData> theData, std::size_t theHash)
{
  return std::make_shared<Model>(Private(), std::move(theData), theHash);
}

// ----------------------------------------------------------------------
/*!
 * \brief Origin time accessor
 */
// ----------------------------------------------------------------------

const Fmi::DateTime& Model::originTime() const
{
  return itsOriginTime;
}

// ----------------------------------------------------------------------
/*!
 * \brief Load time accessor
 */
// ----------------------------------------------------------------------

const Fmi::DateTime& Model::loadTime() const
{
  return itsLoadTime;
}

// ----------------------------------------------------------------------
/*!
 * \brief Modification time accessor
 */
// ----------------------------------------------------------------------

const Fmi::DateTime& Model::modificationTime() const
{
  return itsModificationTime;
}

// ----------------------------------------------------------------------
/*!
 * \brief Estimated expiration time for products generated from this data
 */
// ----------------------------------------------------------------------

Fmi::DateTime Model::expirationTime() const
{
  // Expected time for the next model
  auto t1 = itsModificationTime + Fmi::Seconds(itsUpdateInterval);

  // Minimum expiration time from wall clock
  auto t2 = Fmi::SecondClock::universal_time() + Fmi::Seconds(itsMinimumExpirationTime);

  // Choose the later one. t1 dominates until the next model is overdue, in
  // which case we start waiting for it in smaller minimum expiration time
  // intervals. If the next model is early, too bad. Someone is bound to
  // make a fresh load of the data though, in which case the backend
  // will generate a new product and the frontend cache will be updated.

  return std::max(t1, t2);
}

// ----------------------------------------------------------------------
/*!
 * \brief Path accessor
 */
// ----------------------------------------------------------------------

const std::filesystem::path& Model::path() const
{
  return itsPath;
}
// ----------------------------------------------------------------------
/*!
 * \brief Producer accessor
 */
// ----------------------------------------------------------------------

const Producer& Model::producer() const
{
  return itsProducer;
}

// ----------------------------------------------------------------------
/*!
 * \brief Level type accessor
 */
// ----------------------------------------------------------------------

const std::string& Model::levelName() const
{
  return itsLevelName;
}

// ----------------------------------------------------------------------
/*!
 * \brief Climatology accessor
 */
// ----------------------------------------------------------------------

bool Model::isClimatology() const
{
  return itsClimatology;
}

// ----------------------------------------------------------------------
/*!
 * \brief Return true if grid is full
 */
// ----------------------------------------------------------------------

bool Model::isFullGrid() const
{
  return itsFullGrid;
}

// ----------------------------------------------------------------------
/*!
 * \brief Return true if grid is static, meaningful only if also not full
 */
// ----------------------------------------------------------------------

bool Model::isStaticGrid() const
{
  return itsStaticGrid;
}

// ----------------------------------------------------------------------
/*!
 * \brief Return true if wind U/V components are relative to the grid
 */
// ----------------------------------------------------------------------

bool Model::isRelativeUV() const
{
  return itsRelativeUV;
}

namespace
{
// Test whether any parameter or level has a valid value at the current location and time
bool has_valid_data(NFmiFastQueryInfo& qi)
{
  bool hasdata = false;
  for (qi.ResetParam(); qi.NextParam() && !hasdata;)
    for (qi.ResetLevel(); qi.NextLevel() && !hasdata;)
      if (qi.FloatValue() != kFloatMissing)
        hasdata = true;
  return hasdata;
}
}  // namespace

// ----------------------------------------------------------------------
/*!
 * \brief Find closest valid coordinate point within given radius (km)
 *
 * Returns (kFloatMissing,kFloatMissing) on failure. For full-grid models
 * the nearest grid point is returned if it is within the given distance.
 * For partial grids (e.g. sea-only wave models) the surrounding points
 * are searched in expanding rings until a point with valid data at the
 * given time is found or the distance limit is exceeded.
 */
// ----------------------------------------------------------------------

NFmiPoint Model::validPoint(const NFmiPoint& latlon, double maxdist, const NFmiMetTime& t) const
{
  try
  {
    // First establish the nearest point
    NFmiFastQueryInfo qi(itsQueryData.get());

    if (!qi.NearestPoint(latlon) || !qi.IsGrid())
      return {kFloatMissing, kFloatMissing};

    // If the model covers all grid points, we're done

    if (itsFullGrid)
    {
      NFmiPoint p = qi.LatLon();
      double distance = NFmiGeoTools::GeoDistance(latlon.X(), latlon.Y(), p.X(), p.Y());
      if (distance <= 1000 * maxdist)
        return p;
      return {kFloatMissing, kFloatMissing};
    }

    // The model does not cover the entire grid, but for example only land
    // or sea areas. Search the nearest grid point that has valid data at
    // the given time using an expanding ring pattern.

    if (!qi.FindNearestTime(t))
      return {kFloatMissing, kFloatMissing};

    // Save the origin location so PeekLocation offsets remain consistent
    // throughout the loop (we temporarily move the current index for reads).
    auto origin_idx = qi.LocationIndex();

    NFmiPoint bestpoint;
    bool ok = false;
    double bestdistance = maxdist * 1000;

    // The offsets alternate between the two directions. The search in one direction ends at
    // the first point which is outside the grid or too far, the other direction is still
    // searched since the nearest grid point is not in the middle of its neighbours.

    std::array<bool, 2> yend{false, false};

    for (unsigned int y = 1; !yend[0] || !yend[1]; y++)
    {
      if (yend[y % 2])
        continue;

      int j = (2 * (y % 2) - 1) * (y >> 1);  // 0,-1,1,-2,2,-3,3... NOLINT(hicpp-signed-bitwise)

      NFmiPoint p = qi.PeekLocationLatLon(0, j);
      double distance = NFmiGeoTools::GeoDistance(latlon.X(), latlon.Y(), p.X(), p.Y());

      if (p.X() == kFloatMissing || distance > bestdistance)
      {
        yend[y % 2] = true;
        continue;
      }

      std::array<bool, 2> xend{false, false};

      for (unsigned int x = 1; !xend[0] || !xend[1]; x++)
      {
        if (xend[x % 2])
          continue;

        int i = (2 * (x % 2) - 1) * (x >> 1);  // 0,-1,1,-2,2,-3,3... NOLINT(hicpp-signed-bitwise)

        p = qi.PeekLocationLatLon(i, j);
        distance = NFmiGeoTools::GeoDistance(latlon.X(), latlon.Y(), p.X(), p.Y());

        if (p.X() == kFloatMissing || distance > bestdistance)
        {
          xend[x % 2] = true;
          continue;
        }

        // Check whether this point has any valid data at the given time.
        qi.LocationIndex(qi.PeekLocationIndex(i, j));
        bool hasdata = has_valid_data(qi);
        qi.LocationIndex(origin_idx);  // restore so PeekLocation offsets stay valid

        if (hasdata)
        {
          ok = true;
          bestpoint = p;
          bestdistance = distance;
        }
      }
    }

    // Check if we found any points within the search radius

    if (ok)
      return bestpoint;
    return {kFloatMissing, kFloatMissing};
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 * \brief Return valid times available in the model
 */
// ----------------------------------------------------------------------

std::shared_ptr<ValidTimeList> Model::validTimes() const
{
  return itsValidTimeList;
}

// ----------------------------------------------------------------------
/*!
 * \brief Return a Q for the data
 */
// ----------------------------------------------------------------------

SharedInfo Model::info() const
{
  try
  {
    Spine::WriteLock lock(itsQueryInfoPoolMutex);
    if (itsQueryInfoPool.empty())
    {
      auto qinfo = std::make_shared<NFmiFastQueryInfo>(itsQueryData.get());
      qinfo->First();  // reset for first use
      return qinfo;
    }

    auto qinfo = itsQueryInfoPool.front();
    itsQueryInfoPool.pop_front();
    qinfo->First();  // reset after prior use
    return qinfo;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void Model::release(const std::shared_ptr<NFmiFastQueryInfo>& theInfo) const
{
  try
  {
    Spine::WriteLock lock(itsQueryInfoPoolMutex);
    itsQueryInfoPool.emplace_front(theInfo);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

// ----------------------------------------------------------------------
/*!
 *\ brief Return the hash value for the grid in the querydata
 */
// ----------------------------------------------------------------------

std::size_t Model::gridHashValue() const
{
  return itsQueryData->GridHashValue();
}

// ----------------------------------------------------------------------
/*!
 * \brief Uncache related data
 */
// ----------------------------------------------------------------------

void Model::uncache() const
{
}

// ----------------------------------------------------------------------
/*!
 * \brief Return an unique hash for the object
 */
// ----------------------------------------------------------------------

std::size_t hash_value(const Model& theModel)
{
  return theModel.itsHashValue;
}

// ----------------------------------------------------------------------
/*!
 * \brief Set the LatLonCache for the querydata from external cache
 */
// ----------------------------------------------------------------------

void Model::setLatLonCache(const std::shared_ptr<std::vector<NFmiPoint>>& theCache)
{
  itsQueryData->SetLatLonCache(theCache);
}

// ----------------------------------------------------------------------
/*!
 * \brief Make querydata latlon cache and return it
 */
// ----------------------------------------------------------------------

std::shared_ptr<std::vector<NFmiPoint>> Model::makeLatLonCache()
{
  return itsQueryData->LatLonCache();
}

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet

// ======================================================================
