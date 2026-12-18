// ======================================================================
/*!
 * \brief A proxy NFmiFastQueryInfo iterator to QEngine model data
 *
 * Engine users are provided access to data only through Q objects,
 * not through public NFmiQueryInfo, NFmiFastQueryInfo or NFmiQueryData
 * instances. This ensures memory management is handled correctly
 * and that clients cannot mess things up by doing something they're
 * not supposed to.
 */
// ======================================================================

#pragma once

#include "MetaData.h"
#include "Model.h"
#include "ValidTimeList.h"
#include <gis/CoordinateMatrix.h>
#include <macgyver/DateTime.h>
#include <macgyver/LocalDateTime.h>
#include <newbase/NFmiDataMatrix.h>
#include <newbase/NFmiGlobals.h>
#include <newbase/NFmiGrid.h>
#include <newbase/NFmiLevelType.h>
#include <newbase/NFmiParameterName.h>
#include <spine/Location.h>
#include <timeseries/TimeSeries.h>
#include <timeseries/TimeSeriesGenerator.h>
#include <timeseries/TimeSeriesInclude.h>
#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <vector>

class NFmiArea;
class NFmiDataIdent;
class NFmiFastQueryInfo;
class NFmiIndexMask;
class NFmiLevel;
class NFmiMetTime;
class NFmiPoint;
class NFmiQueryInfo;
namespace SmartMet::Engine::Querydata
{
struct ParameterOptions;
}  // namespace SmartMet::Engine::Querydata
namespace SmartMet::Spine
{
class Parameter;
class ParameterTranslations;
}  // namespace SmartMet::Spine

namespace Fmi
{
class SpatialReference;
}  // namespace Fmi

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
class QImpl : public std::enable_shared_from_this<QImpl>
{
 public:
  ~QImpl();
  explicit QImpl(const SharedModel& theModel);
  explicit QImpl(const std::vector<SharedModel>& theModels);

  QImpl() = delete;
  QImpl(const QImpl& other) = delete;
  QImpl& operator=(const QImpl& other) = delete;
  QImpl(QImpl&& other) = delete;
  QImpl& operator=(QImpl&& other) = delete;

  // Avoid using this as much as possible
  std::shared_ptr<NFmiFastQueryInfo> info();

  std::shared_ptr<ValidTimeList> validTimes() const;

  const std::string& levelName() const;
  FmiLevelType levelType() const;
  bool isClimatology() const;
  bool isFullGrid() const;
  bool isRelativeUV() const;

  std::size_t hashValue() const;
  std::size_t gridHashValue() const;

  // Hash value of the model providing the given valid time, the newest one if several
  // models have it, or zero if none does. The value equals the hash of a DataEvent of the
  // model, and the hashValue() of a Q of the model alone. Unlike hashValue() it does not
  // depend on which other models a view over several models contains.
  std::size_t modelHashValue(const Fmi::DateTime& theTime) const;

  NFmiPoint validPoint(const NFmiPoint& theLatLon,
                       double theMaxDist,
                       const NFmiMetTime& theTime) const;

  // API correspondence with NFmiFastQueryInfo

  const NFmiMetTime& originTime() const;
  Fmi::DateTime modificationTime() const;
  Fmi::DateTime expirationTime() const;
  double infoVersion() const;

  void resetTime();
  bool firstTime();
  bool lastTime();
  bool nextTime();
  bool previousTime();
  bool isTimeUsable() const;
  bool time(const NFmiMetTime& theTime);
  const NFmiMetTime& validTime() const;

  bool param(FmiParameterName theParam);
  void resetParam();
  bool nextParam(bool ignoreSubParams = true);

  void resetLevel();
  bool firstLevel();
  bool nextLevel();
  float levelValue() const;

  void resetLocation();
  bool firstLocation();
  bool nextLocation();
  NFmiPoint worldXY() const;
  NFmiPoint latLon() const;

  const Fmi::SpatialReference& SpatialReference() const;

  // Using different names to locate uses cases more easily
  Fmi::CoordinateMatrix CoordinateMatrix() const;
  Fmi::CoordinateMatrix FullCoordinateMatrix() const;

  FmiParameterName parameterName() const;  // Param().GetParamIdent()

  bool isGrid() const;
  bool isArea() const;
  const NFmiDataIdent& param() const;
  const NFmiArea& area() const;
  const NFmiGrid& grid() const;
  const NFmiLevel& level() const;

  bool isInside(double theLon, double theLat, double theMaxDist);  // in km

  MetaData metaData();

  float interpolate(const NFmiPoint& theLatLon,
                    const NFmiMetTime& theTime,
                    int theMaxMinuteGap = 0);
  float interpolateAtPressure(const NFmiPoint& theLatLon,
                              const NFmiMetTime& theTime,
                              float thePressure,
                              int theMaxMinuteGap = 0);
  float interpolateAtHeight(const NFmiPoint& theLatLon,
                            const NFmiMetTime& theTime,
                            float theHeight,
                            int theMaxMinuteGap = 0);

  NFmiPoint latLon(long theIndex) const;

  bool isSubParamUsed() const;
  void setIsSubParamUsed(bool theState);

  unsigned long paramIndex() const;
  bool paramIndex(unsigned long theIndex);
  unsigned long levelIndex() const;
  bool levelIndex(unsigned long theIndex);
  unsigned long timeIndex() const;
  bool timeIndex(unsigned long theIndex);
  unsigned long locationIndex() const;
  bool locationIndex(unsigned long theIndex);

  bool calcTimeCache(NFmiQueryInfo& theTargetInfo, std::vector<NFmiTimeCache>& theTimeCache);
  NFmiTimeCache calcTimeCache(const NFmiMetTime& theTime);
  float cachedInterpolation(const NFmiTimeCache& theTimeCache);
  float cachedInterpolation(const NFmiLocationCache& theLocationCache);
  float cachedInterpolation(const NFmiLocationCache& theLocationCache,
                            const NFmiTimeCache& theTimeCache);
  bool calcLatlonCachePoints(NFmiQueryInfo& theTargetInfo,
                             NFmiDataMatrix<NFmiLocationCache>& theLocationCache);

  // Generic access to grid values:
  NFmiDataMatrix<float> values();
  NFmiDataMatrix<float> values(const NFmiMetTime& theInterpolatedTime);

  // Needed for metaparameters:
  NFmiDataMatrix<float> values(const Spine::Parameter& theParam,
                               const Fmi::DateTime& theInterpolatedTime);

  // For arbitrary coordinates:

  NFmiDataMatrix<float> values(const Fmi::CoordinateMatrix& theLatlonMatrix,
                               const NFmiMetTime& theTime,
                               float P = kFloatMissing,
                               float H = kFloatMissing);

  NFmiDataMatrix<float> croppedValues(int x1, int y1, int x2, int y2) const;

  NFmiDataMatrix<float> pressureValues(const NFmiMetTime& theInterpolatedTime,
                                       float wantedPressureLevel);

  NFmiDataMatrix<float> pressureValues(const NFmiGrid& theWantedGrid,
                                       const NFmiMetTime& theInterpolatedTime,
                                       float wantedPressureLevel);

  NFmiDataMatrix<float> pressureValues(const NFmiGrid& theWantedGrid,
                                       const NFmiMetTime& theInterpolatedTime,
                                       float wantedPressureLevel,
                                       bool relative_uv);

  NFmiDataMatrix<float> gridValues(const NFmiGrid& theWantedGrid,
                                   const NFmiMetTime& theInterpolatedTime,
                                   bool relative_uv);

  NFmiDataMatrix<float> heightValues(const NFmiGrid& theWantedGrid,
                                     const NFmiMetTime& theInterpolatedTime,
                                     float wantedHeightLevel,
                                     bool relative_uv);

  // sample data into a new projection

  std::shared_ptr<QImpl> sample(const Spine::Parameter& theParameter,
                                const Fmi::DateTime& theTime,
                                const Fmi::SpatialReference& theCrs,
                                double theXmin,
                                double theYmin,
                                double theXmax,
                                double theYmax,
                                double theResolution);

  // one location, one timestep
  TS::Value value(const ParameterOptions& opt, const Fmi::LocalDateTime& ldt);
  TS::Value valueAtPressure(const ParameterOptions& opt,
                            const Fmi::LocalDateTime& ldt,
                            float pressure);
  TS::Value valueAtHeight(const ParameterOptions& opt, const Fmi::LocalDateTime& ldt, float height);
  // one location, many timesteps
  TS::TimeSeriesPtr values(const ParameterOptions& param,
                           const TS::TimeSeriesGenerator::LocalTimeList& tlist);
  TS::TimeSeriesPtr valuesAtPressure(const ParameterOptions& param,
                                     const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                     float pressure);
  TS::TimeSeriesPtr valuesAtHeight(const ParameterOptions& param,
                                   const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                   float height);
  // many locations (indexmask), many timesteps
  TS::TimeSeriesGroupPtr values(const ParameterOptions& param,
                                const NFmiIndexMask& indexmask,
                                const TS::TimeSeriesGenerator::LocalTimeList& tlist);
  TS::TimeSeriesGroupPtr valuesAtPressure(const ParameterOptions& param,
                                          const NFmiIndexMask& indexmask,
                                          const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                          float pressure);
  TS::TimeSeriesGroupPtr valuesAtHeight(const ParameterOptions& param,
                                        const NFmiIndexMask& indexmask,
                                        const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                        float height);
  // many locations (llist), many timesteps
  TS::TimeSeriesGroupPtr values(const ParameterOptions& param,
                                const Spine::LocationList& llist,
                                const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                const double& maxdistance);
  TS::TimeSeriesGroupPtr valuesAtPressure(const ParameterOptions& param,
                                          const Spine::LocationList& llist,
                                          const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                          const double& maxdistance,
                                          float pressure);
  TS::TimeSeriesGroupPtr valuesAtHeight(const ParameterOptions& param,
                                        const Spine::LocationList& llist,
                                        const TS::TimeSeriesGenerator::LocalTimeList& tlist,
                                        const double& maxdistance,
                                        float height);

  bool selectLevel(double theLevel);

  bool needsGlobeWrap() const;

  void setParameterTranslations(const std::shared_ptr<Spine::ParameterTranslations>& translations);

 private:
  NFmiDataMatrix<float> calculatedValues(const Spine::Parameter& theParam,
                                         const Fmi::DateTime& theInterpolatedTime);

  TS::Value dataIndependentValue(const ParameterOptions& opt,
                                 const Fmi::LocalDateTime& ldt,
                                 double levelResult);

  TS::Value dataValue(const ParameterOptions& opt,
                      const NFmiPoint& latlon,
                      const Fmi::LocalDateTime& ldt);
  TS::Value dataValueAtPressure(const ParameterOptions& opt,
                                const NFmiPoint& latlon,
                                const Fmi::LocalDateTime& ldt,
                                float pressure);
  TS::Value dataValueAtHeight(const ParameterOptions& opt,
                              const NFmiPoint& latlon,
                              const Fmi::LocalDateTime& ldt,
                              float height);

  std::vector<SharedModel> itsModels;
  std::vector<SharedInfo> itsInfos;            // used only in destructor and MultiInfo constructor
  std::shared_ptr<NFmiFastQueryInfo> itsInfo;  // or NFmiMultiQueryInfo
  std::shared_ptr<ValidTimeList> itsValidTimes;  // collective over all datas
  std::size_t itsHashValue;

  std::shared_ptr<Spine::ParameterTranslations> itsParameterTranslations;

};  // class QImpl

using Q = std::shared_ptr<QImpl>;
using QList = std::list<Q>;

std::size_t hash_value(const Q& theQ);

// Hash value of a view over the given models, as calculated by the corresponding
// constructor of QImpl
std::size_t hash_value(const std::vector<SharedModel>& theModels);

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet
