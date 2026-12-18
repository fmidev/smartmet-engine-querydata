#pragma once

#include "DataEvent.h"
#include "MetaData.h"
#include "Model.h"
#include "OriginTime.h"
#include "Producer.h"
#include "Q.h"
#include "Repository.h"
#include "ValidTimeList.h"
#include <gis/CoordinateMatrix.h>
#include <gis/SpatialReference.h>
#include <macgyver/DateTime.h>
#include <newbase/NFmiDataMatrix.h>
#include <spine/SmartMetEngine.h>
#include <cstddef>
#include <list>
#include <memory>
#include <optional>
#include <string>

namespace SmartMet::Engine::Querydata
{
class MetaQueryOptions;
}  // namespace SmartMet::Engine::Querydata
namespace SmartMet::Spine
{
class Parameter;
}  // namespace SmartMet::Spine

using CoordinatesPtr = std::shared_ptr<Fmi::CoordinateMatrix>;

using Values = NFmiDataMatrix<float>;
using ValuesPtr = std::shared_ptr<Values>;

namespace SmartMet
{

namespace Engine
{
namespace Querydata
{
struct CacheReportingStruct
{
  std::size_t coordinate_cache_max_size;
  std::size_t coordinate_cache_size;
  std::size_t values_cache_max_size;
  std::size_t values_cache_size;
};

// Decode-free capabilities metadata for a lazy radar producer, built from the
// RadarCatalog (header-only) so GetCapabilities can advertise the full time
// dimension without decoding any frame. valid == false if the producer is not a
// catalogued lazy producer (the caller should then use the normal Q path).
struct RadarLayerMetaData
{
  std::shared_ptr<ValidTimeList> validtimes;
  double west = 0, east = 0, south = 0, north = 0;  // WGS84 bounding box
  Fmi::DateTime modificationTime{Fmi::DateTime::NOT_A_DATE_TIME};
  bool valid = false;
};

class Engine : public Spine::SmartMetEngine
{
 public:
  Engine();

  ~Engine() override;

  Engine(const Engine& other) = delete;
  Engine& operator=(const Engine& other) = delete;
  Engine(Engine&& other) = delete;
  Engine& operator=(Engine&& other) = delete;

  /**
   *   @brief Return available producers
   */
  virtual ProducerList producers() const;

  /**
   *   @brief Return available origintimes
   **/
  virtual OriginTimes origintimes(const Producer& producer) const;

  // Decode-free capabilities metadata for a lazy radar producer (from the
  // catalog). Returns {valid=false} for non-lazy / non-catalogued producers and
  // for the disabled base engine.
  virtual RadarLayerMetaData getRadarLayerMetaData(const Producer& producer) const;

  virtual bool hasProducer(const Producer& producer) const;

  virtual CacheReportingStruct getCacheSizes() const;

  // select producer which has relevant data for the coordinate
  virtual Producer find(double longitude,
                        double latitude,
                        double maxdistance = 60,
                        bool usedatamaxdistance = true,
                        const std::string& leveltype = "") const;

  virtual Producer find(const ProducerList& producerlist,
                        double longitude,
                        double latitude,
                        double maxdistance = 60,
                        bool usedatamaxdistance = true,
                        const std::string& leveltype = "") const;

  /**
   *   @brief data accessor: latest data
   */
  virtual Q get(const Producer& producer) const;

  /**
   *   @brief data accessor: specific origintime
   */
  virtual Q get(const Producer& producer, const OriginTime& origintime) const;

  /**
   *   @brief data accessor: specific valid time period, possibly extracted from a multifile
   */
  virtual Q get(const Producer& producer, const Fmi::TimePeriod& timePeriod) const;

  /**
   *   @brief Hash value and expiration time of the data get() would return
   *
   *   Returns the same hash value as hash_value(get(...)), but constructs no Q.
   *   Constructing one takes an NFmiFastQueryInfo from the pool of the model,
   *   which for large models costs several microseconds of work for a value
   *   which is already known. Used when only the identity of the data matters,
   *   for example while calculating the ETag of a WMS product.
   */
  virtual ModelHashValue getModelHashValue(const Producer& producer) const;

  virtual ModelHashValue getModelHashValue(const Producer& producer,
                                           const OriginTime& origintime) const;

  virtual ModelHashValue getModelHashValue(const Producer& producer,
                                           const Fmi::TimePeriod& timePeriod) const;

  /**
   *  @brief Get detailed info of current producers
   */
  virtual Repository::ContentTable getProducerInfo(
      const std::string& timeFormat, const std::optional<std::string>& producer) const;

  /**
   *  @brief Get info of parameters of each producer
   */
  virtual Repository::ContentTable getParameterInfo(
      const std::optional<std::string>& producer) const;

  /**
   *  @brief Get current engine contents
   */
  Repository::ContentTable getEngineContents(const std::string& timeFormat,
                                             const std::string& projectionFormat) const
  {
    return getEngineContentsForAllProducers(timeFormat, projectionFormat);
  }

  Repository::ContentTable getEngineContents(const std::string& producer,
                                             const std::string& timeFormat,
                                             const std::string& projectionFormat) const
  {
    return getEngineContentsForProducer(producer, timeFormat, projectionFormat);
  }

  /**
   *  @brief  Get producer data period
   */
  virtual Fmi::TimePeriod getProducerTimePeriod(const Producer& producer) const;

  /**
   *  @brief Get engine metadata
   */
  std::list<MetaData> getEngineMetadata() const { return getEngineMetadataBasic(); }

  /**
   *  @brief Get engine metadata with options
   */
  std::list<MetaData> getEngineMetadata(const MetaQueryOptions& theOptions) const
  {
    return getEngineMetadataWithOptions(theOptions);
  }

  virtual ProducerConfig getProducerConfig(const std::string& producer) const;

  CoordinatesPtr getWorldCoordinates(const Q& theQ) const
  {
    return getWorldCoordinatesDefault(theQ);
  }

  CoordinatesPtr getWorldCoordinates(const Q& theQ, const Fmi::SpatialReference& theSR) const
  {
    return getWorldCoordinatesForSR(theQ, theSR);
  }

  ValuesPtr getValues(const Q& theQ, std::size_t theValuesHash, const Fmi::DateTime& theTime) const
  {
    return getValuesDefault(theQ, theValuesHash, theTime);
  }

  ValuesPtr getValues(const Q& theQ,
                      const Spine::Parameter& theParam,
                      std::size_t theValuesHash,
                      const Fmi::DateTime& theTime) const
  {
    return getValuesForParam(theQ, theParam, theValuesHash, theTime);
  }

  /**
   *  @brief Register a listener for added and removed data
   *
   *  Returns a token for removeDataListener(). If replay is true, the listener
   *  is first sent an Added event for all data currently loaded. See
   *  DataEvent.h for the rules a listener must follow. The listeners are
   *  removed when the engine shuts down. The disabled engine never calls them.
   */
  std::size_t addDataListener(DataListener theListener, bool theReplay = true);

  void removeDataListener(std::size_t theToken);

 protected:
  virtual Repository::ContentTable getEngineContentsForAllProducers(
      const std::string& timeFormat, const std::string& projectionFormat) const;

  virtual Repository::ContentTable getEngineContentsForProducer(
      const std::string& producer,
      const std::string& timeFormat,
      const std::string& projectionFormat) const;

  virtual std::list<MetaData> getEngineMetadataBasic() const;

  virtual std::list<MetaData> getEngineMetadataWithOptions(
      const MetaQueryOptions& theOptions) const;

  virtual CoordinatesPtr getWorldCoordinatesDefault(const Q& theQ) const;

  virtual CoordinatesPtr getWorldCoordinatesForSR(const Q& theQ,
                                                  const Fmi::SpatialReference& theSR) const;

  virtual ValuesPtr getValuesDefault(const Q& theQ,
                                     std::size_t theValuesHash,
                                     const Fmi::DateTime& theTime) const;

  virtual ValuesPtr getValuesForParam(const Q& theQ,
                                      const Spine::Parameter& theParam,
                                      std::size_t theValuesHash,
                                      const Fmi::DateTime& theTime) const;

  void init() override;

  void shutdown() override;

  // Shared with the repository managers, which outlive configuration reloads
  std::shared_ptr<DataNotifier> itsDataNotifier;
};

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet

// ======================================================================
